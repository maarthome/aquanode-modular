#include "AdditiveModule.h"
#include "../../Utilities/MIDI/RollScales.h"

using namespace aquanode;

//==============================================================================
// a shared sine table: 64 partials x many voices is far too much work for
// std::sin per partial per sample
//==============================================================================
namespace
{
    struct SineTable
    {
        static constexpr int kSize = 4096;
        float t[kSize + 1];

        SineTable()
        {
            for (int i = 0; i <= kSize; ++i)
                t[i] = (float)std::sin(juce::MathConstants<double>::twoPi * i / kSize);
        }

        inline float get (double p01) const noexcept
        {
            p01 -= std::floor (p01);
            const double x = p01 * kSize;
            const int i = juce::jlimit (0, kSize - 1, (int) x);
            const float f = (float) (x - i);
            return t[i] + (t[i + 1] - t[i]) * f;
        }
    };

    const SineTable sineTable;

    constexpr int kUpdate = 32;   // (7.0.4) the rotator bank's control rate, in samples

    // a partial's own drift speed, 0.6 .. 1.4 of Drift Rate (fixed by its number)
    inline float driftSpeed (int i)
    {
        juce::uint32 h = (juce::uint32) i * 2654435761u;
        h ^= h >> 15;
        return 0.6f + 0.8f * (float) (h & 0xFFFF) / 65535.0f;
    }

    // (7.1.0) Lock To a chord: the partials only on the chord's notes, in any octave - a C major
    // or a C6/9 chord whatever key plays it (after the scales in the Lock To list)
    struct LockChord { const char* name; int size; int steps[7]; };
    const LockChord kChords[] = {
        { "Major",   3, { 0, 4, 7 } },          { "Minor",   3, { 0, 3, 7 } },
        { "5",       2, { 0, 7 } },             { "Sus2",    3, { 0, 2, 7 } },
        { "Sus4",    3, { 0, 5, 7 } },          { "6",       4, { 0, 4, 7, 9 } },
        { "m6",      4, { 0, 3, 7, 9 } },       { "6/9",     5, { 0, 2, 4, 7, 9 } },
        { "m6/9",    5, { 0, 2, 3, 7, 9 } },    { "Maj7",    4, { 0, 4, 7, 11 } },
        { "7",       4, { 0, 4, 7, 10 } },      { "m7",      4, { 0, 3, 7, 10 } },
        { "mMaj7",   4, { 0, 3, 7, 11 } },      { "m7b5",    4, { 0, 3, 6, 10 } },
        { "Dim",     3, { 0, 3, 6 } },          { "Dim7",    4, { 0, 3, 6, 9 } },
        { "Aug",     3, { 0, 4, 8 } },          { "7sus4",   4, { 0, 5, 7, 10 } },
        { "add9",    4, { 0, 2, 4, 7 } },       { "m(add9)", 4, { 0, 2, 3, 7 } },
        { "Maj9",    5, { 0, 2, 4, 7, 11 } },   { "9",       5, { 0, 2, 4, 7, 10 } },
        { "m9",      5, { 0, 2, 3, 7, 10 } },   { "11",      6, { 0, 2, 4, 5, 7, 10 } },
        { "m11",     6, { 0, 2, 3, 5, 7, 10 } }, { "Maj13",  6, { 0, 2, 4, 7, 9, 11 } },
        { "13",      6, { 0, 2, 4, 7, 9, 10 } }, { "7b9",    5, { 0, 1, 4, 7, 10 } },
        { "7#9",     5, { 0, 3, 4, 7, 10 } },   { "Quartal", 4, { 0, 3, 5, 10 } },
        { "Octaves", 1, { 0 } }
    };
    constexpr int kNumChords = (int) (sizeof (kChords) / sizeof (kChords[0]));

    // Off, the scales, then the chords
    juce::StringArray lockChoices()
    {
        auto c = rollscale::typeChoices();
        for (const auto& ch : kChords)
            c.add (juce::String ("Chord ") + ch.name);
        return c;
    }
    inline bool isChordLock (int type) { return type >= rollscale::numTypes() && type < rollscale::numTypes() + kNumChords; }

    // (7.0.4) Lock to Scale: a pitch (MIDI note, any height) to the nearest note of the scale -
    // (7.1.0) or of the chord
    inline double snapToScale (int type, int root, double pitch)
    {
        const int* steps = nullptr;
        int size = 0;
        if (rollscale::isOn (type))
        {
            const auto& sc = rollscale::scales()[(size_t) (type - 1)];
            steps = sc.steps;
            size = sc.size;
        }
        else if (isChordLock (type))
        {
            const auto& ch = kChords[type - rollscale::numTypes()];
            steps = ch.steps;
            size = ch.size;
        }
        else
            return pitch;
        const double rel = pitch - (double) root;
        const double octave = std::floor (rel / 12.0);
        const double pc = rel - octave * 12.0;
        double best = 0.0, bestD = 1.0e9;
        for (int k = 0; k <= size; ++k)
        {
            const double step = k < size ? (double) steps[k] : 12.0;   // (the next octave's root)
            const double d = std::abs (pc - step);
            if (d < bestD - 1.0e-9) { bestD = d; best = step; }
        }
        return (double) root + octave * 12.0 + best;
    }

    // the vowels' first three formants (Hz): A E I O U
    const float kFormants[5][3] = { { 730, 1090, 2440 }, { 530, 1840, 2480 }, { 270, 2290, 3010 },
                                    { 570, 840, 2410 }, { 300, 870, 2240 } };

    inline float lowPass2 (float x, float q) { const float a = 1.0f - x * x; return 1.0f / std::sqrt (a * a + (x / q) * (x / q)); }

    // (7.0.4) Enhanced: the spectral filter's gain at frequency f
    float filterGain (int type, float f, float cutoff, float reso01, float vowel01)
    {
        if (type == AdditiveModule::fOff)
            return 1.0f;
        const float q = 0.7f + reso01 * 11.3f;
        const float x = f / juce::jmax (1.0f, cutoff);
        switch (type)
        {
            case AdditiveModule::fLowPass:  return juce::jmin (16.0f, lowPass2 (x, q) * lowPass2 (x, 0.7071f));
            case AdditiveModule::fHighPass: return juce::jmin (16.0f, x * x * lowPass2 (x, q) * x * x * lowPass2 (x, 0.7071f));
            case AdditiveModule::fBandPass: return (x / q) * lowPass2 (x, q);
            case AdditiveModule::fPeak:     return 1.0f + 3.0f * (x / q) * lowPass2 (x, q);
            case AdditiveModule::fNotch:    return juce::jmax (0.0f, 1.0f - (x / q) * lowPass2 (x, q));
            case AdditiveModule::fComb:
            {
                const float c = 0.5f + 0.5f * std::cos (juce::MathConstants<float>::twoPi * x);
                return std::pow (c, 1.0f + reso01 * 12.0f);
            }
            case AdditiveModule::fFormant:
            default:
            {
                const float pos = juce::jlimit (0.0f, 4.0f, vowel01 * 4.0f);
                const int a = juce::jmin (3, (int) pos);
                const float t = pos - (float) a;
                float g = 0.05f;
                const float width = 0.08f + (1.0f - reso01) * 0.25f;   // (a fraction of the formant's frequency)
                for (int k = 0; k < 3; ++k)
                {
                    const float fk = kFormants[a][k] + (kFormants[a + 1][k] - kFormants[a][k]) * t;
                    const float d = (f - fk) / (fk * width);
                    g += (k == 0 ? 1.0f : k == 1 ? 0.7f : 0.45f) * std::exp (-0.5f * d * d);
                }
                return g;
            }
        }
    }
}

//==============================================================================
AdditiveModule::AdditiveModule()
{
    for (int i = 0; i < 128; ++i) levels128[(size_t) i].store (defaultPartial (i));
    for (int i = 0; i < 256; ++i) levels256[(size_t) i].store (defaultPartial (i));
    for (auto& m : moves) m.store (0.0f);
    stateChanged();
}

float AdditiveModule::level (int mode, int index) const
{
    if (mode <= 2)
        return getParameter (partialParamId (mode, index));
    return mode == 3 ? levels128[(size_t) juce::jlimit (0, 127, index)].load (std::memory_order_relaxed)
                     : levels256[(size_t) juce::jlimit (0, 255, index)].load (std::memory_order_relaxed);
}

void AdditiveModule::setLevel (int mode, int index, float value)
{
    value = juce::jlimit (0.0f, 1.0f, value);
    if (mode <= 2)
    {
        setParameter (partialParamId (mode, index), value);
        return;
    }
    (mode == 3 ? levels128[(size_t) juce::jlimit (0, 127, index)] : levels256[(size_t) juce::jlimit (0, 255, index)]).store (value);
    stateChanged();
}

float AdditiveModule::move (int mode, int index) const
{
    return moves[(size_t) (moveBase (mode) + juce::jlimit (0, partialCount (mode) - 1, index))].load (std::memory_order_relaxed);
}

void AdditiveModule::setMove (int mode, int index, float value)
{
    moves[(size_t) (moveBase (mode) + juce::jlimit (0, partialCount (mode) - 1, index))].store (juce::jlimit (-1.0f, 1.0f, value));
    stateChanged();
}

void AdditiveModule::resetPartials()
{
    const int mode = currentMode();
    const bool drawingMoves = isEnhanced() && getParameter ("drawMode") > 0.5f;
    for (int i = 0; i < partialCount (mode); ++i)
    {
        if (drawingMoves)
            moves[(size_t) (moveBase (mode) + i)].store (0.0f);
        else if (mode <= 2)
            setParameter (partialParamId (mode, i), defaultPartial (i));
        else
            (mode == 3 ? levels128[(size_t) i] : levels256[(size_t) i]).store (defaultPartial (i));
    }
    stateChanged();
}

//==============================================================================
// (7.0.4) every partial's place and level for a fundamental f0: the drawn bars, Tilt,
// Odd/Even and Stretch, then (Enhanced) Move, Spread, Drift, Shift and the filter, then
// Lock to Scale - message thread (the display) and audio thread (the engine) alike
int AdditiveModule::layoutPartials (double f0, const float* drift, Partial* out, bool live) const
{
    auto get = [this, live] (int index) { return live ? param (index) : getParameterBase (index); };
    const int mode = juce::jlimit (0, kNumModes - 1, (int) get (pPartials));
    const int count = partialCount (mode);
    const bool enhanced = get (pEngine) > 0.5f;
    const float tiltDbPerOct = get (pTilt);
    const float oddEven = get (pOddEven) * 0.01f;
    const float stretchExp = 1.0f + get (pStretch) * 0.01f * 0.6f;
    const float evenGain = juce::jlimit (0.0f, 1.0f, oddEven * 2.0f);
    const float oddGain  = juce::jlimit (0.0f, 1.0f, (1.0f - oddEven) * 2.0f);
    const double nyquist = (sampleRate > 0.0 ? sampleRate : 48000.0) * 0.48;

    const int lockType = juce::roundToInt (get (pLockScale));
    const int lockRoot = juce::roundToInt (get (pLockRoot));
    const double lockAmount = juce::jlimit (0.0, 1.0, (double) get (pLockAmount) * 0.01);

    const int filter = enhanced ? juce::roundToInt (get (pFilterType)) : (int) fOff;
    const float cutoff = get (pCutoff), reso = juce::jlimit (0.0f, 1.0f, get (pReso) * 0.01f), vowel = juce::jlimit (0.0f, 1.0f, get (pVowel) * 0.01f);
    const double shift = enhanced ? get (pShift) : 0.0;
    const double spreadCents = enhanced ? get (pSpread) * 0.3 : 0.0;     // (up to 30 cents apart)
    const double driftCents = enhanced ? get (pDrift) * 0.5 : 0.0;       // (up to 50 cents)
    const float width = enhanced ? juce::jlimit (0.0f, 1.0f, get (pWidth) * 0.01f) : 0.0f;
    const int barBase = partialParamBase (juce::jmin (2, mode));

    for (int i = 0; i < count; ++i)
    {
        auto& p = out[i];
        p.amp = 0.0f; p.pan = 0.0f; p.freq = 0.0;
        float amp = mode <= 2 ? get (barBase + i)
                  : (mode == 3 ? levels128[(size_t) i] : levels256[(size_t) i]).load (std::memory_order_relaxed);
        if (amp <= 0.0005f)
            continue;
        const int partialNumber = i + 1;
        if (i > 0 && std::abs (tiltDbPerOct) > 0.01f)
            amp *= std::pow (10.0f, (tiltDbPerOct * std::log2 ((float) partialNumber)) / 20.0f);
        amp *= (partialNumber % 2 == 1) ? oddGain : evenGain;
        if (amp <= 0.0005f)
            continue;

        double ratio = stretchExp == 1.0f ? (double) partialNumber : std::pow ((double) partialNumber, (double) stretchExp);
        if (enhanced)
            ratio += (double) move (mode, i);   // Move: up to one harmonic either way
        double freq = f0 * ratio;
        if (enhanced)
        {
            double cents = 0.0;
            if (i > 0) cents += spreadCents * ((i & 1) ? 1.0 : -1.0);
            if (drift != nullptr) cents += driftCents * (double) drift[i];
            if (cents != 0.0) freq *= std::pow (2.0, cents / 1200.0);
            freq += shift;
        }
        if (freq > 1.0 && lockType > 0 && lockAmount > 0.0)
        {
            const double pitch = 69.0 + 12.0 * std::log2 (freq / 440.0);
            freq = 440.0 * std::pow (2.0, (pitch + (snapToScale (lockType, lockRoot, pitch) - pitch) * lockAmount - 69.0) / 12.0);
        }
        if (freq <= 15.0 || freq >= nyquist)
            continue;
        if (filter != fOff)
            amp *= filterGain (filter, (float) freq, cutoff, reso, vowel);
        p.freq = freq;
        p.amp = amp;
        if (width > 0.0f && i > 0)
            p.pan = juce::jlimit (-1.0f, 1.0f, width * ((i & 1) ? 1.0f : -1.0f) * juce::jmin (1.0f, (float) i / 4.0f));
    }
    return count;
}

//==============================================================================
// the display: the bars you draw (Levels, or - Enhanced - Move: up and down from the middle)
// above, the partials where they sound below (a log scale, 20 Hz .. 20 kHz, the last note)
//==============================================================================
class AdditiveDisplay : public juce::Component,
                        private juce::Timer
{
public:
    explicit AdditiveDisplay (AdditiveModule& m) : module (&m) { startTimerHz (20); }

    void paint (juce::Graphics& g) override
    {
        auto* m = dynamic_cast<AdditiveModule*> (module.get());
        if (m == nullptr)
            return;

        const int mode = m->currentMode();
        const int n = AdditiveModule::partialCount (mode);
        const auto edit = editArea();
        const float w = edit.getWidth() / (float) n;
        const float h = edit.getHeight();
        const bool moves = drawingMoves (*m);

        g.setColour (juce::Colours::black.withAlpha (0.55f));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 3.0f);

        if (moves)
        {
            g.setColour (juce::Colours::white.withAlpha (0.25f));
            g.drawHorizontalLine ((int) edit.getCentreY(), edit.getX(), edit.getRight());
        }
        for (int i = 0; i < n; ++i)
        {
            const bool octave = (i & (i + 1)) == 0;   // i+1 is a power of two
            if (moves)
            {
                const float mv = m->move (mode, i);
                const float y0 = edit.getCentreY(), y1 = edit.getCentreY() - mv * (h * 0.5f - 1.5f);
                g.setColour (juce::Colour (octave ? 0xff9ae5ff : 0xff70c8d9).withAlpha (std::abs (mv) > 0.001f ? 0.95f : 0.3f));
                g.fillRect (edit.getX() + i * w + 0.3f, juce::jmin (y0, y1) - 0.5f, juce::jmax (1.0f, w - 0.6f), std::abs (y1 - y0) + 1.0f);
            }
            else
            {
                const float a = juce::jlimit (0.0f, 1.0f, m->level (mode, i));
                const float barH = a * (h - 3.0f);
                // the fundamental and every octave above it are tinted, so you can
                // still tell where you are at 64 bars wide
                g.setColour (juce::Colour (octave ? 0xffe58ac4 : 0xffd970b0)
                                .withAlpha (a > 0.001f ? 0.95f : 0.25f));
                g.fillRect (edit.getX() + i * w + (n > 64 ? 0.0f : 0.6f), edit.getBottom() - barH - 1.5f,
                            juce::jmax (n > 64 ? 0.8f : 1.0f, w - (n > 64 ? 0.2f : 1.2f)), barH + 1.0f);
            }
        }

        // where they sound: every partial a line, its height its level after everything
        const auto res = resultArea();
        g.setColour (juce::Colours::black.withAlpha (0.35f));
        g.fillRect (res);
        const double f0 = midiNoteToHz ((double) m->lastNote.load (std::memory_order_relaxed));
        const double t = juce::Time::getMillisecondCounterHiRes() * 0.001;
        const float driftRate = m->getParameter ("driftRate");
        float drift[AdditiveModule::kMaxPartials];
        for (int i = 0; i < n; ++i)
            drift[i] = (float) std::sin (juce::MathConstants<double>::twoPi * (t * driftRate * (0.6 + 0.8 * ((juce::uint32) (i * 2654435761u) % 1000) / 1000.0) + i * 0.37));
        AdditiveModule::Partial parts[AdditiveModule::kMaxPartials];
        m->layoutPartials (f0, drift, parts, false);
        float peak = 0.0001f;
        for (int i = 0; i < n; ++i) peak = juce::jmax (peak, parts[i].amp);
        const double lo = std::log (20.0), hi = std::log (20000.0);
        for (int i = 0; i < n; ++i)
        {
            if (parts[i].amp <= 0.0f) continue;
            const float x = res.getX() + (float) ((std::log (parts[i].freq) - lo) / (hi - lo)) * res.getWidth();
            const float a = juce::jlimit (0.0f, 1.0f, parts[i].amp / peak);
            g.setColour (juce::Colour (0xffffd080).withAlpha (0.35f + 0.65f * a));
            g.drawVerticalLine ((int) x, res.getBottom() - a * (res.getHeight() - 2.0f), res.getBottom());
        }
        g.setColour (juce::Colours::white.withAlpha (0.45f));
        g.setFont (juce::Font (juce::FontOptions (9.5f)));
        g.drawText (moves ? "Move" : "Levels", edit.reduced (3.0f, 1.0f), juce::Justification::topRight);
    }

    void mouseDown (const juce::MouseEvent& e) override { lastBar = -1; paintAt (e); }
    void mouseDrag (const juce::MouseEvent& e) override { paintAt (e); }

    void mouseDoubleClick (const juce::MouseEvent&) override
    {
        if (auto* m = dynamic_cast<AdditiveModule*> (module.get()))
        {
            m->resetPartials();
            repaint();
        }
    }

private:
    juce::Rectangle<float> editArea() const { return getLocalBounds().toFloat().withTrimmedBottom (getHeight() * 0.3f); }
    juce::Rectangle<float> resultArea() const { return getLocalBounds().toFloat().withTrimmedTop (getHeight() * 0.7f + 2.0f).reduced (1.0f, 1.0f); }
    static bool drawingMoves (const AdditiveModule& m) { return m.isEnhanced() && m.getParameter ("drawMode") > 0.5f; }

    void paintAt (const juce::MouseEvent& e)
    {
        auto* m = dynamic_cast<AdditiveModule*> (module.get());
        if (m == nullptr)
            return;
        const auto edit = editArea();
        if (lastBar < 0 && ! edit.contains (e.position))
            return;   // (the result strip only shows)

        const int mode = m->currentMode();
        const int n = AdditiveModule::partialCount (mode);
        const bool moves = drawingMoves (*m);
        const int bar = juce::jlimit (0, n - 1, (int) ((e.position.x - edit.getX()) * n / juce::jmax (1.0f, edit.getWidth())));
        const float y01 = juce::jlimit (0.0f, 1.0f, 1.0f - (e.position.y - edit.getY()) / juce::jmax (1.0f, edit.getHeight()));
        const float value = moves ? y01 * 2.0f - 1.0f : y01;
        auto set = [&] (int i, float v) { if (moves) m->setMove (mode, i, v); else m->setLevel (mode, i, v); };

        if (lastBar < 0 || lastBar == bar)
            set (bar, value);
        else
        {
            // fill in bars skipped by a fast drag
            const int lo = juce::jmin (lastBar, bar), hi = juce::jmax (lastBar, bar);
            const float vLo = lastBar < bar ? lastValue : value;
            const float vHi = lastBar < bar ? value : lastValue;
            for (int i = lo; i <= hi; ++i)
            {
                const float t = (float) (i - lo) / (float) juce::jmax (1, hi - lo);
                set (i, vLo + t * (vHi - vLo));
            }
        }

        lastBar = bar;
        lastValue = value;
        repaint();
    }

    void timerCallback() override { repaint(); }   // follows the Partials combo, and the drift

    juce::WeakReference<SynthModule> module;
    int lastBar { -1 };
    float lastValue { 0.0f };
};

std::unique_ptr<juce::Component> AdditiveModule::createExtraContentComponent()
{
    return std::make_unique<AdditiveDisplay> (*this);
}

//==============================================================================
void AdditiveModule::processVoiceSample (int v, const StereoFrame* inputs, StereoFrame* outputs)
{
    const float voiceGain = pool.nextGain (v, sampleRate);
    if (pool.isSilent (v))
    {
        outputs[0][0] = 0.0f;
        outputs[0][1] = 0.0f;
        return;
    }

    renderVoice (v, inputs, outputs);

    outputs[0][0] *= voiceGain;
    outputs[0][1] *= voiceGain;
}

void AdditiveModule::renderVoice (int v, const StereoFrame* inputs, StereoFrame* outputs)
{
    // Classic with up to 64 partials and no Lock: the engine as it always was
    const int mode = juce::jlimit (0, kNumModes - 1, (int) param (pPartials));
    const bool classic = param (pEngine) < 0.5f && mode <= 2
                      && (juce::roundToInt (param (pLockScale)) == 0 || param (pLockAmount) <= 0.0f);
    if (classic)
        renderClassic (v, inputs, outputs);
    else
        renderBank (v, inputs, outputs);
}

void AdditiveModule::renderClassic (int v, const StereoFrame* inputs, StereoFrame* outputs)
{
    const double f0 = midiNoteToHz ((double) (glide.next (v, glideMillis(), isMonoVoice(),
                                                         ! pool.isMuted (v), sampleRate) + pitchBendSemitones()));
    if (v == 0 || gate.isOn (v))
        lastNote.store ((float) (69.0 + 12.0 * std::log2 (juce::jmax (1.0, f0) / 440.0)), std::memory_order_relaxed);

    const int mode = juce::jlimit (0, 2, (int) param (pPartials));
    const int count = partialCount (mode);
    const int base = partialParamBase (mode);

    const float tiltDbPerOct = param (pTilt);
    const float oddEven = param (pOddEven) * 0.01f;
    const float stretchExp = 1.0f + param(pStretch) * 0.01f * 0.6f;
    const double nyquist = sampleRate * 0.48;

    // Odd/Even: 0 keeps only odd partials, 1 only even, 0.5 both at full level
    const float evenGain = juce::jlimit (0.0f, 1.0f, oddEven * 2.0f);
    const float oddGain  = juce::jlimit (0.0f, 1.0f, (1.0f - oddEven) * 2.0f);

    float sum = 0.0f;
    float norm = 0.0f;

    for (int i = 0; i < count; ++i)
    {
        float amp = param (base + i);
        if (amp <= 0.0005f)
            continue;                       // silent bar: skip the work entirely

        const int partialNumber = i + 1;    // 1 = fundamental

        // spectral tilt in dB per octave above the fundamental
        if (i > 0 && std::abs (tiltDbPerOct) > 0.01f)
            amp *= std::pow (10.0f, (tiltDbPerOct * std::log2 ((float) partialNumber)) / 20.0f);

        amp *= (partialNumber % 2 == 1) ? oddGain : evenGain;
        if (amp <= 0.0005f)
            continue;

        const double ratio = stretchExp == 1.0 ? (double) partialNumber
                                               : std::pow ((double) partialNumber, stretchExp);
        const double freq = f0 * ratio;
        if (freq >= nyquist)
            break;                          // everything above this is higher still

        phase[v][i] += freq / sampleRate;
        phase[v][i] -= std::floor (phase[v][i]);

        sum += sineTable.get (phase[v][i]) * amp;
        norm += amp;
    }

    const float inv = norm > 0.0001f ? 1.0f / juce::jmax (1.0f, norm * 0.7f) : 0.0f;

    const bool envConnected = isInputConnected (0);
    const float gain = gate.next (v, envConnected, inputs[0][0], sampleRate);

    const float out = sum * inv * gain * param (pVolume);
    outputs[0][0] = out;
    outputs[0][1] = out;
}

//==============================================================================
// (7.0.4) the rotator bank: every partial a sine turning by its own angle each sample,
// the angles, levels and pans worked out every 32 samples (levels glide between)
void AdditiveModule::updateBank (int v, double f0)
{
    auto& b = bank[(size_t) v];
    const float driftRate = param (pDriftRate);
    float drift[kMaxPartials];
    const int nNow = partialCount (juce::jlimit (0, kNumModes - 1, (int) param (pPartials)));
    for (int i = 0; i < nNow; ++i)
    {
        b.driftPhase[i] += driftRate * driftSpeed (i) * (float) kUpdate / (float) sampleRate;
        b.driftPhase[i] -= std::floor (b.driftPhase[i]);
        drift[i] = std::sin (juce::MathConstants<float>::twoPi * b.driftPhase[i]);
    }
    Partial parts[kMaxPartials];
    const int count = layoutPartials (f0, drift, parts, true);
    float norm = 0.0f;
    const float steps = b.fresh ? 1.0f : (float) kUpdate;
    for (int i = 0; i < count; ++i)
    {
        const float target = parts[i].amp;
        norm += target;
        if (target > 0.0f)
        {
            const double w = juce::MathConstants<double>::twoPi * parts[i].freq / sampleRate;
            b.cr[i] = (float) std::cos (w);
            b.sr[i] = (float) std::sin (w);
            const float th = (parts[i].pan + 1.0f) * juce::MathConstants<float>::pi * 0.25f;
            b.gl[i] = 1.41421356f * std::cos (th);
            b.gr[i] = 1.41421356f * std::sin (th);
        }
        if (b.fresh) b.amp[i] = target;
        b.ampStep[i] = (target - b.amp[i]) / steps;
        // (keep the rotators on the unit circle)
        const float mag = b.c[i] * b.c[i] + b.s[i] * b.s[i];
        const float k = 1.5f - 0.5f * mag;
        b.c[i] *= k; b.s[i] *= k;
    }
    for (int i = count; i < b.count; ++i) { b.ampStep[i] = -b.amp[i] / steps; }   // (fewer bars now: the rest fade)
    const int keep = juce::jmax (count, b.count);
    for (int i = keep; i < kMaxPartials; ++i) b.amp[i] = b.ampStep[i] = 0.0f;
    b.count = keep;
    const float invTarget = norm > 0.0001f ? 1.0f / juce::jmax (1.0f, norm * 0.7f) : 0.0f;
    if (b.fresh) b.inv = invTarget;
    b.invStep = (invTarget - b.inv) / steps;
    b.fresh = false;
    b.untilUpdate = kUpdate;
}

void AdditiveModule::renderBank (int v, const StereoFrame* inputs, StereoFrame* outputs)
{
    const double f0 = midiNoteToHz ((double) (glide.next (v, glideMillis(), isMonoVoice(),
                                                         ! pool.isMuted (v), sampleRate) + pitchBendSemitones()));
    if (v == 0 || gate.isOn (v))
        lastNote.store ((float) (69.0 + 12.0 * std::log2 (juce::jmax (1.0, f0) / 440.0)), std::memory_order_relaxed);

    auto& b = bank[(size_t) v];
    if (b.untilUpdate <= 0)
        updateBank (v, f0);
    --b.untilUpdate;

    float sumL = 0.0f, sumR = 0.0f;
    const int n = b.count;
    for (int i = 0; i < n; ++i)
    {
        const float c = b.c[i] * b.cr[i] - b.s[i] * b.sr[i];
        const float s = b.s[i] * b.cr[i] + b.c[i] * b.sr[i];
        b.c[i] = c; b.s[i] = s;
        const float a = b.amp[i];
        b.amp[i] = juce::jmax (0.0f, a + b.ampStep[i]);
        sumL += s * a * b.gl[i];
        sumR += s * a * b.gr[i];
    }
    const float inv = b.inv;
    b.inv += b.invStep;

    const bool envConnected = isInputConnected (0);
    const float gain = gate.next (v, envConnected, inputs[0][0], sampleRate) * inv * param (pVolume);
    outputs[0][0] = sumL * gain;
    outputs[0][1] = sumR * gain;
}

//==============================================================================
// (7.0.4) Generate: a sound of a kind - bars, engine and movers set together
juce::StringArray AdditiveModule::styleNames()
{
    return { "Bright Saw", "Hollow Square", "Organ", "Bell", "Glass", "Vowel Pad", "Comb Pluck",
             "Edge Bass", "Shimmer", "Inharmonic Metal", "Scale Chord", "Anything" };
}

void AdditiveModule::generate (int style, juce::uint32 seed)
{
    juce::Random r ((juce::int64) seed * 7919 + 17);
    const int numStyles = styleNames().size();
    if (style < 0 || style >= numStyles - 1)
        style = r.nextInt (numStyles - 1);
    auto set = [this] (const char* id, float v) { setParameter (id, v); };
    auto rnd = [&r] (float a, float b) { return a + (b - a) * r.nextFloat(); };

    // a clean slate: Enhanced, no filter, nothing moved
    set ("engine", 1.0f); set ("filterType", 0.0f); set ("shift", 0.0f); set ("spread", 0.0f);
    set ("drift", 0.0f); set ("driftRate", 0.5f); set ("width", 0.0f); set ("stretch", 0.0f);
    set ("tilt", 0.0f); set ("oddEven", 50.0f); set ("lockScale", 0.0f); set ("lockAmount", 100.0f);
    set ("drawMode", 0.0f);
    int mode = 3;
    std::vector<float> lv (256, 0.0f);
    std::vector<float> mv (256, 0.0f);
    auto saw = [&] (int n, float jitter) { for (int i = 0; i < n; ++i) lv[(size_t) i] = juce::jlimit (0.0f, 1.0f, (1.0f / (float) (i + 1)) * (1.0f + jitter * (r.nextFloat() - 0.5f))); };

    switch (style)
    {
        case 0:   // Bright Saw
            mode = 3; saw (128, 0.3f);
            set ("filterType", (float) fLowPass); set ("cutoff", rnd (3000.0f, 9000.0f)); set ("reso", rnd (10.0f, 35.0f));
            set ("spread", rnd (5.0f, 20.0f)); set ("width", rnd (20.0f, 50.0f)); set ("drift", rnd (2.0f, 8.0f));
            break;
        case 1:   // Hollow Square
            mode = 3; saw (128, 0.2f); set ("oddEven", 0.0f);
            set ("filterType", (float) fLowPass); set ("cutoff", rnd (1500.0f, 5000.0f)); set ("reso", rnd (5.0f, 30.0f));
            break;
        case 2:   // Organ
        {
            mode = 2;
            const int bars[] = { 0, 1, 2, 3, 5, 7, 9, 11, 15 };
            for (int b : bars) lv[(size_t) b] = r.nextBool() ? rnd (0.3f, 1.0f) : 0.0f;
            lv[0] = rnd (0.6f, 1.0f);
            set ("width", rnd (10.0f, 40.0f)); set ("drift", rnd (0.0f, 4.0f));
            break;
        }
        case 3:   // Bell
            mode = 2;
            for (int i = 0; i < 40; ++i) lv[(size_t) i] = r.nextFloat() < 0.5f ? rnd (0.1f, 1.0f) / std::sqrt ((float) (i + 1)) : 0.0f;
            lv[0] = 1.0f;
            set ("stretch", rnd (35.0f, 75.0f)); set ("shift", rnd (-20.0f, 20.0f)); set ("drift", rnd (1.0f, 6.0f));
            set ("width", rnd (30.0f, 70.0f));
            break;
        case 4:   // Glass
            mode = 4;
            for (int i = 0; i < 256; ++i) lv[(size_t) i] = r.nextFloat() < 0.06f ? rnd (0.2f, 1.0f) : 0.0f;
            lv[0] = 0.8f;
            for (int i = 1; i < 256; ++i) mv[(size_t) i] = rnd (-0.5f, 0.5f);
            set ("filterType", (float) fComb); set ("cutoff", rnd (400.0f, 1600.0f)); set ("reso", rnd (10.0f, 40.0f));
            set ("width", rnd (50.0f, 100.0f)); set ("drift", rnd (3.0f, 10.0f));
            break;
        case 5:   // Vowel Pad
            mode = 3; saw (128, 0.4f);
            set ("filterType", (float) fFormant); set ("vowel", rnd (0.0f, 100.0f)); set ("reso", rnd (40.0f, 75.0f));
            set ("drift", rnd (10.0f, 30.0f)); set ("driftRate", rnd (0.2f, 1.0f)); set ("spread", rnd (15.0f, 35.0f));
            set ("width", rnd (60.0f, 100.0f));
            break;
        case 6:   // Comb Pluck
            mode = 3; saw (128, 0.2f);
            set ("filterType", (float) fComb); set ("cutoff", rnd (200.0f, 1200.0f)); set ("reso", rnd (30.0f, 70.0f));
            set ("tilt", rnd (-6.0f, -2.0f));
            break;
        case 7:   // Edge Bass
            mode = 2; saw (64, 0.2f);
            set ("filterType", (float) fLowPass); set ("cutoff", rnd (500.0f, 1600.0f)); set ("reso", rnd (40.0f, 75.0f));
            break;
        case 8:   // Shimmer
            mode = 4;
            for (int i = 0; i < 256; ++i) lv[(size_t) i] = juce::jlimit (0.0f, 1.0f, rnd (0.3f, 1.0f) / std::sqrt ((float) (i + 1)));
            set ("filterType", (float) fPeak); set ("cutoff", rnd (3000.0f, 9000.0f)); set ("reso", rnd (30.0f, 70.0f));
            set ("drift", rnd (40.0f, 80.0f)); set ("driftRate", rnd (0.2f, 1.2f)); set ("spread", rnd (20.0f, 50.0f));
            set ("width", 100.0f); set ("tilt", rnd (-4.0f, -1.0f));
            break;
        case 9:   // Inharmonic Metal
            mode = 3;
            for (int i = 0; i < 128; ++i) lv[(size_t) i] = r.nextFloat() < 0.35f ? rnd (0.1f, 1.0f) / std::sqrt ((float) (i + 1)) : 0.0f;
            lv[0] = 1.0f;
            for (int i = 1; i < 128; ++i) mv[(size_t) i] = rnd (-0.5f, 0.5f);
            set ("shift", rnd (-120.0f, 120.0f)); set ("stretch", rnd (5.0f, 30.0f));
            set ("filterType", (float) fBandPass); set ("cutoff", rnd (1500.0f, 6000.0f)); set ("reso", rnd (5.0f, 25.0f));
            set ("width", rnd (20.0f, 60.0f));
            break;
        case 10:  // Scale Chord
        default:
            mode = 3; saw (128, 0.5f);
            // a scale, or (7.1.0) as often a chord
            set ("lockScale", (float) (r.nextBool() ? 1 + r.nextInt (rollscale::numTypes() - 1)
                                                    : rollscale::numTypes() + r.nextInt (kNumChords)));
            set ("lockRoot", (float) r.nextInt (12)); set ("lockAmount", 100.0f);
            set ("filterType", (float) fLowPass); set ("cutoff", rnd (2500.0f, 8000.0f)); set ("reso", rnd (10.0f, 40.0f));
            set ("drift", rnd (3.0f, 12.0f)); set ("width", rnd (40.0f, 90.0f));
            break;
    }

    set ("partials", (float) mode);
    const int n = partialCount (mode);
    for (int i = 0; i < n; ++i)
    {
        const float lvl = juce::jlimit (0.0f, 1.0f, lv[(size_t) i]);
        if (mode <= 2) setParameter (partialParamId (mode, i), lvl);
        else (mode == 3 ? levels128[(size_t) i] : levels256[(size_t) i]).store (lvl);
        moves[(size_t) (moveBase (mode) + i)].store (juce::jlimit (-1.0f, 1.0f, mv[(size_t) i]));
    }
    stateChanged();
}

void AdditiveModule::uiButtonClicked (const juce::String& paramId)
{
    if (paramId != "generate")
        return;
    juce::PopupMenu m;
    const auto names = styleNames();
    for (int i = 0; i < names.size(); ++i)
        m.addItem (i + 1, names[i]);
    juce::WeakReference<SynthModule> weak (this);
    m.showMenuAsync (juce::PopupMenu::Options(), [weak] (int r)
    {
        if (auto* self = dynamic_cast<AdditiveModule*> (weak.get()); self != nullptr && r > 0)
            self->generate (r - 1, (juce::uint32) juce::Random::getSystemRandom().nextInt (1 << 30));
    });
}

//==============================================================================
// the bars above 64 partials and every mode's moves (the rest are parameters)
void AdditiveModule::stateChanged()
{
    auto join = [] (auto begin, auto end)
    {
        juce::String s;
        s.preallocateBytes (4096);
        for (auto it = begin; it != end; ++it)
        {
            if (it != begin) s << ",";
            s << juce::String (it->load (std::memory_order_relaxed), 4);
        }
        return s;
    };
    juce::XmlElement x ("ADDITIVE");
    x.setAttribute ("l128", join (levels128.begin(), levels128.end()));
    x.setAttribute ("l256", join (levels256.begin(), levels256.end()));
    x.setAttribute ("moves", join (moves.begin(), moves.end()));
    savedText = x.toString (juce::XmlElement::TextFormat().singleLine().withoutHeader());
}

juce::String AdditiveModule::saveCustomState() const { return savedText; }

void AdditiveModule::loadCustomState (const juce::String& state)
{
    auto x = juce::parseXML (state);
    if (x == nullptr || ! x->hasTagName ("ADDITIVE"))
        return;
    auto fill = [] (const juce::String& text, auto& arr)
    {
        juce::StringArray parts;
        parts.addTokens (text, ",", {});
        for (int i = 0; i < parts.size() && i < (int) arr.size(); ++i)
            arr[(size_t) i].store (parts[i].getFloatValue());
    };
    fill (x->getStringAttribute ("l128"), levels128);
    fill (x->getStringAttribute ("l256"), levels256);
    fill (x->getStringAttribute ("moves"), moves);
    stateChanged();
}

//==============================================================================
static ModuleDescriptor additiveDescriptor()
{
    ModuleDescriptor d;
    d.typeId = "osc.additive";
    d.displayName = "Additive";
    d.description =
        "Build a tone by drawing its harmonics, one bar per partial: it starts silent and adds, so what you draw is "
        "the spectrum. Env In wants an ADSR. Partials (16 to 256) keeps a set of bars for each; Stretch pushes the "
        "partials toward bells and gongs. Lock To pulls every partial to a scale or a chord on Root (Amount: how "
        "far). Engine Enhanced moves the partials as a spectral synth does: Filter, Shift, Spread, Drift, Width and "
        "Move (with Draw on Move, the bars set each partial's offset). Generate makes a sound of a kind. Classic, up "
        "to 64 partials and no Lock, is the original engine.";
    d.section = ModuleSection::Oscillator;
    d.sidebarOrder = 16;
    d.searchKeywords = "additive partials harmonics spectral scale chord lock drift formant";
    d.sockets = {
        modIn    ("envIn",     "Env In"),
        midiIn   ("addMidiIn", "Add MIDI In"),
        audioOut ("audioOut",  "Audio Out")
    };
    d.params = {
        makeRotary ("volume",   "Volume",   0.0f, 1.0f, 0.8f, 0),
        makeCombo  ("partials", "Partials", { "16", "32", "64", "128", "256" }, 1, 0, 2),
        makeRotary ("tilt",     "Tilt",     -12.0f, 6.0f, 0.0f, 0, "dB/oct"),
        makeRotary ("oddEven",  "Odd/Even", 0.0f, 100.0f, 50.0f, 1, "%"),
        makeRotary ("stretch",  "Stretch",  0.0f, 100.0f, 0.0f, 1, "%"),
        // 64 partials across a full voice pool is heavy, so this one starts modest
        makeRotary ("voices",   "Voices",   1.0f, (float) kMaxVoices, 8.0f, 1, {}, false, 1.0f).noMod(),
        makeRotary ("glide",    "Glide",    0.0f, 1000.0f, 0.0f, 1, "ms").visibleWhen ("voices", 1.0f)
    };

    // three independent banks of bars; switching Partials swaps which one is
    // heard and drawn, and leaves the others untouched in the patch
    for (int mode = 0; mode < 3; ++mode)
        for (int i = 0; i < AdditiveModule::partialCount (mode); ++i)
            d.params.push_back (makeRotary (AdditiveModule::partialParamId (mode, i),
                                            "P" + juce::String (i + 1),
                                            0.0f, 1.0f,
                                            AdditiveModule::defaultPartial (i), 9).hide());
    d.params.push_back (makeOutputTrim (-2.0f));   // brought down to sit with the other sources

    // (7.0.4) Lock to Scale, and the Enhanced engine (after the bars: their places stay)
    d.params.push_back (makeCombo ("engine", "Engine", { "Classic", "Enhanced" }, 0, 1, 2).noMod());   // (7.1.0) up a row: Root has room to show its note
    d.params.push_back (makeCombo ("lockScale", "Lock To", lockChoices(), 0, 2, 2).noMod());
    d.params.push_back (makeCombo ("lockRoot", "Root", rollscale::rootChoices(), 0, 2, 2).noMod());
    d.params.push_back (makeRotary ("lockAmount", "Amount", 0.0f, 100.0f, 100.0f, 2, "%", false, 1.0f));
    d.params.push_back (makeCombo ("filterType", "Filter", { "Off", "Low Pass", "High Pass", "Band Pass", "Peak", "Notch", "Comb", "Formant" }, 0, 3, 2)
                            .noMod().visibleWhen ("engine", 1.0f));
    d.params.push_back (makeRotary ("cutoff", "Cutoff", 20.0f, 20000.0f, 2000.0f, 3, "Hz", true).visibleWhen ("engine", 1.0f));
    d.params.push_back (makeRotary ("reso", "Reso", 0.0f, 100.0f, 20.0f, 3, "%").visibleWhen ("engine", 1.0f));
    d.params.push_back (makeRotary ("vowel", "Vowel", 0.0f, 100.0f, 0.0f, 3, "%").visibleWhen ("filterType", 7.0f));
    d.params.push_back (makeRotary ("shift", "Shift", -500.0f, 500.0f, 0.0f, 4, "Hz").visibleWhen ("engine", 1.0f));
    d.params.push_back (makeRotary ("spread", "Spread", 0.0f, 100.0f, 0.0f, 4, "%").visibleWhen ("engine", 1.0f));
    d.params.push_back (makeRotary ("drift", "Drift", 0.0f, 100.0f, 0.0f, 4, "%").visibleWhen ("engine", 1.0f));
    d.params.push_back (makeRotary ("driftRate", "Drift Rate", 0.02f, 8.0f, 0.5f, 4, "Hz", true).visibleWhen ("engine", 1.0f));
    d.params.push_back (makeRotary ("width", "Width", 0.0f, 100.0f, 0.0f, 5, "%").visibleWhen ("engine", 1.0f));
    d.params.push_back (makeCombo ("drawMode", "Draw", { "Levels", "Move" }, 0, 5, 2).noMod().visibleWhen ("engine", 1.0f));
    d.params.push_back (makeButton ("generate", "Generate", 5, 2));
    return d;
}

AQUANODE_REGISTER_MODULE (AdditiveModule, additiveDescriptor)
