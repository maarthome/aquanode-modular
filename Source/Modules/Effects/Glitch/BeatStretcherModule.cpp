//==============================================================================
// Beat Stretcher (7.0.4) - time and volume bent over a bar.
//
// Everything that comes in is kept for a while; what comes out is read some
// time behind it, and how far behind is a curve over the cycle (Length: a
// quarter bar to two bars, at the patch's tempo). A curve that falls behind
// evenly plays at half speed, one that falls behind faster and faster stops
// the tape, steps hold and repeat a slice (stutters), a curve falling behind
// at twice the speed of time plays backwards. At the end of the cycle it
// jumps back to the sound as it is now - a crossfade (Crossfade ms), as at
// every step. Time chooses a curve, or Drawn (draw it on the card: lower is
// further behind, up to one whole cycle). Volume is a second curve over the
// same cycle (gates, pumps, fades; Smooth rounds its edges), drawn the same
// way.
//
// Engage (above 50 %) lets it work - for an Automation Lane, or a knob on a
// MIDI controller; below, the sound passes as it is. Start With the Beat runs
// the cycle from when the patch starts (a cable into Trig In lines its start
// up with that moment, a Clock keeps it on the song's grid); On Engage starts
// it from the top each time Engage goes on. Mix, Level.
//
// Global. Inputs: 0 = Audio In, 1 = Trig In. Output: 0 = Audio Out.
//==============================================================================
#include "../../Core/ModuleCore.h"

using namespace aquanode;

namespace beatstretch
{
    constexpr int kTimeRes = 256;    // points of the time curve over a cycle (and one more: its end)
    constexpr int kVolRes = 64;      // steps of the volume curve
    const juce::StringArray kLengthNames { "1/4 Bar", "1/2 Bar", "1 Bar", "2 Bars" };
    constexpr double kLengthQuarters[4] = { 1.0, 2.0, 4.0, 8.0 };
    const juce::StringArray kTimeNames { "Live", "Half Speed", "Half Speed x2", "Quarter Speed", "Tape Stop",
                                         "Stop, Last Beat", "Stutter 1/16", "Stutter 1/32", "Repeat Beat",
                                         "Reverse Half", "Reverse Offbeats", "Scratch", "Drawn" };
    const juce::StringArray kVolumeNames { "Open", "1/8 Gate", "1/16 Gate", "Offbeats", "Pump", "Trance Gate",
                                           "Fade In", "Broken", "Drawn" };
    constexpr int kTimeDrawn = 12, kVolumeDrawn = 8;

    using TimeCurve = std::array<float, kTimeRes + 1>;
    using VolumeCurve = std::array<float, kVolRes>;

    // how far behind (in cycles) at phase p, 0 <= p <= 1
    inline double timePreset (int preset, double p)
    {
        auto stutter = [] (double x, double seg, double rep) { const double in = std::fmod (x, seg); return std::floor (in / rep + 1.0e-9) * rep; };
        switch (preset)
        {
            case 1:  return p * 0.5;                                          // half speed
            case 2:  return (p < 0.5 ? p : p - 0.5) * 0.5;                    // half speed, twice
            case 3:  return p * 0.75;                                         // quarter speed
            case 4:  return p * p * 0.5;                                      // tape stop (speed 1 - p)
            case 5:  { if (p < 0.75) return 0.0; const double u = (p - 0.75) / 0.25; return 0.25 * u * u * 0.5; }
            case 6:  return p >= 1.0 ? stutter (0.999999, 0.25, 1.0 / 16.0) : stutter (p, 0.25, 1.0 / 16.0);
            case 7:  return p >= 1.0 ? stutter (0.999999, 0.125, 1.0 / 32.0) : stutter (p, 0.125, 1.0 / 32.0);
            case 8:  return p >= 1.0 ? 0.75 : std::floor (p * 4.0 + 1.0e-9) * 0.25;   // the first beat, four times
            case 9:  return p < 0.5 ? 0.0 : 2.0 * (p - 0.5);                  // the second half backwards
            case 10: { const double x = p >= 1.0 ? 0.25 : std::fmod (p, 0.25); return x < 0.125 ? 0.0 : 2.0 * (x - 0.125); }
            case 11: return 0.06 * (1.0 - std::cos (juce::MathConstants<double>::twoPi * 4.0 * p));
            default: return 0.0;
        }
    }

    inline float volumePreset (int preset, int i)
    {
        const int s16 = i / 4;   // which sixteenth (at 1 Bar)
        switch (preset)
        {
            case 1:  return (i % 8) < 4 ? 1.0f : 0.0f;
            case 2:  return (i % 4) < 2 ? 1.0f : 0.0f;
            case 3:  return (i % 16) >= 8 ? 1.0f : 0.0f;
            case 4:  { const float u = (float) (i % 16) / 16.0f; return std::sin (juce::MathConstants<float>::halfPi * juce::jmin (1.0f, u * 1.3f + 0.05f)); }
            case 5:  { static const int pat[16] = { 1,0,1,1, 0,1,1,0, 1,0,1,1, 0,1,0,1 }; return (float) pat[s16 & 15] * ((i % 4) < 3 ? 1.0f : 0.0f); }
            case 6:  return (float) (i + 1) / (float) kVolRes;
            case 7:  { juce::uint32 h = (juce::uint32) (s16 + 11) * 2654435761u; h ^= h >> 13; return ((h & 0xFF) < 160 && (i % 4) < 3) ? ((h >> 8) & 1 ? 1.0f : 0.6f) : 0.0f; }
            default: return 1.0f;
        }
    }

    inline const TimeCurve& timeTable (int preset)
    {
        static const auto tables = []
        {
            std::array<TimeCurve, kTimeDrawn> t {};
            for (int p = 0; p < kTimeDrawn; ++p)
                for (int k = 0; k <= kTimeRes; ++k)
                    t[(size_t) p][(size_t) k] = (float) timePreset (p, (double) k / kTimeRes);
            return t;
        }();
        return tables[(size_t) juce::jlimit (0, kTimeDrawn - 1, preset)];
    }

    // the curve at phase p: straight between its points, except where it falls (or
    // catches up) too fast to be played - there it holds and jumps at the next point
    template <typename Point>
    inline double timeAt (Point&& point, double p)
    {
        const double x = juce::jlimit (0.0, (double) kTimeRes, p * kTimeRes);
        const int k = juce::jlimit (0, kTimeRes - 1, (int) x);
        const double a = point (k), b = point (k + 1);
        const double slope = (b - a) * kTimeRes;   // 1 - slope: the speed it plays at
        if (slope > 4.0 || slope < -2.0)
            return a;
        return a + (b - a) * (x - k);
    }
}

class BeatStretcherModule final : public SynthModule
{
public:
    enum P { pEngage = 0, pLength, pTime, pVolume, pStart, pXfade, pSmooth, pMix, pLevel };

    BeatStretcherModule()
    {
        // a fresh Drawn curve: the one it was set to when you started drawing
        for (auto& t : drawnTime) t.store (0.0f);
        for (auto& v : drawnVol) v.store (1.0f);
        stateChanged();
    }

    void prepare (double sr) override
    {
        SynthModule::prepare (sr);
        const int need = juce::nextPowerOfTwo ((int) (sr * 9.0));   // two bars at 60 BPM, and a little
        for (auto& b : buf) b.assign ((size_t) need, 0.0f);
        mask = need - 1;
        reset();
    }

    void reset() override
    {
        for (auto& b : buf) std::fill (b.begin(), b.end(), 0.0f);
        writePos = 0; phase = 0.0; head = 0.0; oldHead = 0.0; fade = 1.0;
        vol = 1.0f; lastTrig = 0.0f; wasEngaged = false;
        shownPhase.store (0.0f);
    }

    void processSample (const StereoFrame* inputs, StereoFrame* outputs) override
    {
        const float inL = inputs[0][0], inR = inputs[0][1];
        const double sr = sampleRate;
        buf[0][(size_t) (writePos & mask)] = inL;
        buf[1][(size_t) (writePos & mask)] = inR;

        const double bpm = juce::jlimit (20.0, 400.0, tempoBpm);
        const double cycle = juce::jmax (64.0, beatstretch::kLengthQuarters[juce::jlimit (0, 3, (int) param (pLength))] * 60.0 / bpm * sr);
        const bool engaged = param (pEngage) >= 50.0f;
        const bool onEngage = param (pStart) > 0.5f;

        // the cycle: a trigger lines its start up with now; On Engage starts it with Engage
        const float trig = inputs[1][0];
        if (trig > 0.5f && lastTrig <= 0.5f)
            phase = 0.0;
        lastTrig = trig;
        if (engaged && ! wasEngaged && onEngage)
            phase = 0.0;
        wasEngaged = engaged;

        const int timePreset = juce::jlimit (0, beatstretch::kTimeDrawn, juce::roundToInt (param (pTime)));
        const int volPreset = juce::jlimit (0, beatstretch::kVolumeDrawn, juce::roundToInt (param (pVolume)));

        // how far behind now
        double target = 0.0;
        float volTarget = 1.0f;
        if (engaged)
        {
            if (timePreset == beatstretch::kTimeDrawn)
                target = beatstretch::timeAt ([this] (int k) { return drawnTime[(size_t) k].load (std::memory_order_relaxed); }, phase) * cycle;
            else
            {
                const auto& table = beatstretch::timeTable (timePreset);
                target = beatstretch::timeAt ([&table] (int k) { return table[(size_t) k]; }, phase) * cycle;
            }
            const int step = juce::jlimit (0, beatstretch::kVolRes - 1, (int) (phase * beatstretch::kVolRes));
            volTarget = volPreset == beatstretch::kVolumeDrawn ? drawnVol[(size_t) step].load (std::memory_order_relaxed)
                                                              : beatstretch::volumePreset (volPreset, step);
        }
        target = juce::jlimit (0.0, (double) mask - 8.0, juce::jmin (target, (double) writePos));

        // a jump (a step, the end of the cycle, Engage): crossfade from where it was
        if (std::abs (target - head) > 6.0)
        {
            if (fade < 0.5)
                head = oldHead;   // (still mostly the old one: fade from that)
            oldHead = head;
            fade = 0.0;
        }
        head = target;

        float wl = 0.0f, wr = 0.0f;
        read (head, wl, wr);
        if (fade < 1.0)
        {
            const double xf = juce::jmax (0.5, (double) param (pXfade)) * 0.001 * sr;
            fade = juce::jmin (1.0, fade + 1.0 / xf);
            float ol = 0.0f, orr = 0.0f;
            read (oldHead, ol, orr);   // (the old place keeps playing, at the speed of time)
            const float gIn = (float) std::sin (fade * juce::MathConstants<double>::halfPi);
            const float gOut = (float) std::cos (fade * juce::MathConstants<double>::halfPi);
            wl = wl * gIn + ol * gOut;
            wr = wr * gIn + orr * gOut;
        }

        // the volume curve, its edges rounded
        const float smoothSamples = (float) (juce::jmax (0.1f, param (pSmooth)) * 0.001 * sr);
        vol += (volTarget - vol) * juce::jmin (1.0f, 1.0f / smoothSamples);
        wl *= vol;
        wr *= vol;

        const float mix = juce::jlimit (0.0f, 1.0f, param (pMix) * 0.01f), level = param (pLevel);
        outputs[0] = { (inL * (1.0f - mix) + wl * mix) * level, (inR * (1.0f - mix) + wr * mix) * level };

        phase += 1.0 / cycle;
        if (phase >= 1.0)
            phase -= std::floor (phase);
        shownPhase.store ((float) (engaged ? phase : -1.0), std::memory_order_relaxed);
        ++writePos;
    }

    // it plays up to a cycle (two bars at 60 BPM: 8 s) behind: only after that much silence may it sleep
    double silenceMemorySeconds() const override { return 10.0; }

    //=== the curves (the card draws them) =======================================
    int timePresetNow() const { return juce::jlimit (0, beatstretch::kTimeDrawn, juce::roundToInt (getParameter ("time"))); }
    int volumePresetNow() const { return juce::jlimit (0, beatstretch::kVolumeDrawn, juce::roundToInt (getParameter ("volume"))); }

    float timePoint (int k) const
    {
        const int p = timePresetNow();
        return p == beatstretch::kTimeDrawn ? drawnTime[(size_t) juce::jlimit (0, beatstretch::kTimeRes, k)].load (std::memory_order_relaxed)
                                            : beatstretch::timeTable (p)[(size_t) juce::jlimit (0, beatstretch::kTimeRes, k)];
    }
    float volumeStep (int i) const
    {
        const int p = volumePresetNow();
        return p == beatstretch::kVolumeDrawn ? drawnVol[(size_t) juce::jlimit (0, beatstretch::kVolRes - 1, i)].load (std::memory_order_relaxed)
                                              : beatstretch::volumePreset (p, i);
    }

    // drawing starts from the curve as it was (a preset becomes Drawn)
    void beginDrawingTime()
    {
        if (timePresetNow() != beatstretch::kTimeDrawn)
        {
            for (int k = 0; k <= beatstretch::kTimeRes; ++k)
                drawnTime[(size_t) k].store (timePoint (k));
            setParameter ("time", (float) beatstretch::kTimeDrawn);
        }
    }
    void beginDrawingVolume()
    {
        if (volumePresetNow() != beatstretch::kVolumeDrawn)
        {
            for (int i = 0; i < beatstretch::kVolRes; ++i)
                drawnVol[(size_t) i].store (volumeStep (i));
            setParameter ("volume", (float) beatstretch::kVolumeDrawn);
        }
    }
    void setTimePoint (int k, float v)
    {
        k = juce::jlimit (0, beatstretch::kTimeRes, k);
        drawnTime[(size_t) k].store (juce::jlimit (0.0f, 1.0f, v));
        if (k == beatstretch::kTimeRes - 1)
            drawnTime[(size_t) beatstretch::kTimeRes].store (juce::jlimit (0.0f, 1.0f, v));   // (the end holds)
    }
    void setVolumeStep (int i, float v) { drawnVol[(size_t) juce::jlimit (0, beatstretch::kVolRes - 1, i)].store (juce::jlimit (0.0f, 1.0f, v)); }
    void resetTime() { setParameter ("time", 0.0f); }
    void resetVolume() { setParameter ("volume", 0.0f); }

    void stateChanged()
    {
        juce::String t, v;
        for (int k = 0; k <= beatstretch::kTimeRes; ++k)
            t << (k > 0 ? "," : "") << juce::String (drawnTime[(size_t) k].load(), 4);
        for (int i = 0; i < beatstretch::kVolRes; ++i)
            v << (i > 0 ? "," : "") << juce::String (drawnVol[(size_t) i].load(), 3);
        juce::XmlElement x ("BEATSTRETCH");
        x.setAttribute ("time", t);
        x.setAttribute ("volume", v);
        savedText = x.toString (juce::XmlElement::TextFormat().singleLine().withoutHeader());
    }

    juce::String saveCustomState() const override { return savedText; }

    void loadCustomState (const juce::String& state) override
    {
        auto x = juce::parseXML (state);
        if (x == nullptr || ! x->hasTagName ("BEATSTRETCH"))
            return;
        juce::StringArray t, v;
        t.addTokens (x->getStringAttribute ("time"), ",", {});
        v.addTokens (x->getStringAttribute ("volume"), ",", {});
        for (int k = 0; k < t.size() && k <= beatstretch::kTimeRes; ++k)
            drawnTime[(size_t) k].store (juce::jlimit (0.0f, 1.0f, t[k].getFloatValue()));
        for (int i = 0; i < v.size() && i < beatstretch::kVolRes; ++i)
            drawnVol[(size_t) i].store (juce::jlimit (0.0f, 1.0f, v[i].getFloatValue()));
        stateChanged();
    }

    std::unique_ptr<juce::Component> createExtraContentComponent() override;
    int extraContentHeight() const override { return 120; }

    std::atomic<float> shownPhase { 0.0f };   // where in the cycle it is (-1: not engaged)

    static ModuleDescriptor descriptor()
    {
        ModuleDescriptor d;
        d.typeId = "fx.beatstretcher";
        d.displayName = "Beat Stretcher";
        d.searchKeywords = "time bend stretch half speed tape stop stutter repeat reverse scratch gate pump volume glitch";
        d.description =
            "Time and volume bent over a bar. What comes out is read some way behind what comes in, "
            "and how far behind is a curve over the cycle (Length, at the patch's tempo): falling behind evenly plays at half "
            "speed, faster and faster stops the tape, steps hold and repeat a slice, falling behind at twice the speed of time "
            "plays it backwards - and at the end of the cycle it jumps back to the sound as it is now (Crossfade, as at every "
            "step). Time picks a curve, or draw your own on the card (lower is further behind, up to a whole cycle). Volume is "
            "a second curve over the same cycle - gates, pumps, fades (Smooth rounds its edges) - drawn the same way; "
            "double-click a lane to clear it. Engage (above 50 %) lets it work, for an Automation Lane or a MIDI knob. Start "
            "With the Beat runs the cycle from when the patch starts (Trig In lines it up, a Clock keeps it on the song's "
            "grid); On Engage starts it from the top each time Engage goes on. Mix, Level.";
        d.section = ModuleSection::Effect;
        d.sockets = { audioIn ("audioIn", "Audio In"), modIn ("trigIn", "Trig In"), audioOut ("audioOut", "Audio Out"), tempoIn() };
        d.params = {
            makeRotary ("engage", "Engage", 0.0f, 100.0f, 100.0f, 0, "%", false, 1.0f),
            makeCombo ("length", "Length", beatstretch::kLengthNames, 2, 0, 2).noMod(),
            makeCombo ("time", "Time", beatstretch::kTimeNames, 1, 1, 2).noMod(),
            makeCombo ("volume", "Volume", beatstretch::kVolumeNames, 0, 1, 2).noMod(),
            makeCombo ("start", "Start", { "With the Beat", "On Engage" }, 0, 2, 2).noMod(),
            makeRotary ("xfade", "Crossfade", 0.5f, 40.0f, 6.0f, 2, "ms", true),
            makeRotary ("smooth", "Smooth", 0.1f, 30.0f, 2.0f, 3, "ms", true),
            makeRotary ("mix", "Mix", 0.0f, 100.0f, 100.0f, 3, "%", false, 1.0f),
            makeRotary ("level", "Level", 0.0f, 1.0f, 1.0f, 3)
        };
        return d;
    }

private:
    void read (double delay, float& l, float& r) const
    {
        const double pos = (double) writePos - delay;
        const juce::int64 i0 = (juce::int64) std::floor (pos);
        const float f = (float) (pos - (double) i0);
        auto at = [this] (int c, juce::int64 i) { return buf[(size_t) c][(size_t) (i & mask)]; };
        if (delay < 2.0)
        {
            // (next to now: no sample after it yet)
            const juce::int64 i1 = juce::jmin (i0 + 1, writePos);
            l = at (0, i0) + (at (0, i1) - at (0, i0)) * f;
            r = at (1, i0) + (at (1, i1) - at (1, i0)) * f;
            return;
        }
        auto hermite = [&] (int c)
        {
            const float xm = at (c, i0 - 1), x0 = at (c, i0), x1 = at (c, i0 + 1), x2 = at (c, i0 + 2);
            const float c1 = 0.5f * (x1 - xm), c2 = xm - 2.5f * x0 + 2.0f * x1 - 0.5f * x2, c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1);
            return ((c3 * f + c2) * f + c1) * f + x0;
        };
        l = hermite (0);
        r = hermite (1);
    }

    std::vector<float> buf[2];
    juce::int64 mask { 0 }, writePos { 0 };
    double phase { 0.0 }, head { 0.0 }, oldHead { 0.0 }, fade { 1.0 };
    float vol { 1.0f }, lastTrig { 0.0f };
    bool wasEngaged { false };
    std::array<std::atomic<float>, beatstretch::kTimeRes + 1> drawnTime;
    std::array<std::atomic<float>, beatstretch::kVolRes> drawnVol;
    juce::String savedText;
};

//==============================================================================
// the card: Time above (lower = further behind), Volume below, the cycle's place
//==============================================================================
class BeatStretcherDisplay : public juce::Component,
                             private juce::Timer
{
public:
    explicit BeatStretcherDisplay (BeatStretcherModule& m) : module (&m) { startTimerHz (30); }

    void paint (juce::Graphics& g) override
    {
        auto* m = dynamic_cast<BeatStretcherModule*> (module.get());
        if (m == nullptr)
            return;
        g.setColour (juce::Colours::black.withAlpha (0.55f));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 3.0f);

        const auto ta = timeArea(), va = volumeArea();
        // beats
        g.setColour (juce::Colours::white.withAlpha (0.08f));
        for (int b = 1; b < 16; ++b)
        {
            const float x = ta.getX() + ta.getWidth() * (float) b / 16.0f;
            g.drawVerticalLine ((int) x, ta.getY(), va.getBottom());
        }
        g.setColour (juce::Colours::white.withAlpha (0.18f));
        for (int b = 1; b < 4; ++b)
        {
            const float x = ta.getX() + ta.getWidth() * (float) b / 4.0f;
            g.drawVerticalLine ((int) x, ta.getY(), va.getBottom());
        }

        // time: a line, lower = further behind
        juce::Path p;
        for (int k = 0; k <= beatstretch::kTimeRes; ++k)
        {
            const float x = ta.getX() + ta.getWidth() * (float) k / beatstretch::kTimeRes;
            const float y = ta.getY() + m->timePoint (k) * ta.getHeight();
            if (k == 0) p.startNewSubPath (x, y); else p.lineTo (x, y);
        }
        g.setColour (juce::Colour (0xff7fd8ff));
        g.strokePath (p, juce::PathStrokeType (1.6f));

        // volume: bars
        const float w = va.getWidth() / beatstretch::kVolRes;
        for (int i = 0; i < beatstretch::kVolRes; ++i)
        {
            const float v = m->volumeStep (i);
            g.setColour (juce::Colour (0xffffb04f).withAlpha (v > 0.001f ? 0.85f : 0.2f));
            g.fillRect (va.getX() + i * w + 0.4f, va.getBottom() - v * va.getHeight(), juce::jmax (1.0f, w - 0.8f), juce::jmax (1.0f, v * va.getHeight()));
        }

        const float ph = m->shownPhase.load (std::memory_order_relaxed);
        if (ph >= 0.0f)
        {
            g.setColour (juce::Colours::white.withAlpha (0.8f));
            g.drawVerticalLine ((int) (ta.getX() + ph * ta.getWidth()), ta.getY(), va.getBottom());
        }
        g.setColour (juce::Colours::white.withAlpha (0.45f));
        g.setFont (juce::Font (juce::FontOptions (9.5f)));
        g.drawText ("Time", ta.reduced (3.0f, 1.0f), juce::Justification::topRight);
        g.drawText ("Volume", va.reduced (3.0f, 1.0f), juce::Justification::topRight);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        auto* m = dynamic_cast<BeatStretcherModule*> (module.get());
        if (m == nullptr)
            return;
        lane = timeArea().contains (e.position) ? 0 : volumeArea().contains (e.position) ? 1 : -1;
        if (lane == 0) m->beginDrawingTime();
        else if (lane == 1) m->beginDrawingVolume();
        last = -1;
        drawAt (e);
    }
    void mouseDrag (const juce::MouseEvent& e) override { drawAt (e); }
    void mouseUp (const juce::MouseEvent&) override
    {
        if (auto* m = dynamic_cast<BeatStretcherModule*> (module.get()); m != nullptr && lane >= 0)
            m->stateChanged();
        lane = -1;
    }
    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (auto* m = dynamic_cast<BeatStretcherModule*> (module.get()))
        {
            if (timeArea().contains (e.position)) m->resetTime();
            else m->resetVolume();
            repaint();
        }
    }

private:
    juce::Rectangle<float> timeArea() const { return getLocalBounds().toFloat().reduced (2.0f).withTrimmedBottom (getHeight() * 0.42f); }
    juce::Rectangle<float> volumeArea() const { return getLocalBounds().toFloat().reduced (2.0f).withTrimmedTop (getHeight() * 0.6f); }

    void drawAt (const juce::MouseEvent& e)
    {
        auto* m = dynamic_cast<BeatStretcherModule*> (module.get());
        if (m == nullptr || lane < 0)
            return;
        const auto a = lane == 0 ? timeArea() : volumeArea();
        const int n = lane == 0 ? beatstretch::kTimeRes : beatstretch::kVolRes;
        const int idx = juce::jlimit (0, n - 1, (int) ((e.position.x - a.getX()) / juce::jmax (1.0f, a.getWidth()) * n));
        float v = juce::jlimit (0.0f, 1.0f, (e.position.y - a.getY()) / juce::jmax (1.0f, a.getHeight()));
        if (lane == 1)
            v = 1.0f - v;   // (volume: up is louder)
        auto set = [&] (int i, float value) { if (lane == 0) m->setTimePoint (i, value); else m->setVolumeStep (i, value); };
        if (last < 0 || last == idx)
            set (idx, v);
        else
        {
            const int lo = juce::jmin (last, idx), hi = juce::jmax (last, idx);
            for (int i = lo; i <= hi; ++i)
            {
                const float t = (float) (i - last) / (float) (idx - last);
                set (i, lastValue + (v - lastValue) * t);
            }
        }
        last = idx;
        lastValue = v;
        repaint();
    }

    void timerCallback() override { repaint(); }

    juce::WeakReference<SynthModule> module;
    int lane { -1 }, last { -1 };
    float lastValue { 0.0f };
};

std::unique_ptr<juce::Component> BeatStretcherModule::createExtraContentComponent()
{
    return std::make_unique<BeatStretcherDisplay> (*this);
}

AQUANODE_REGISTER_MODULE (BeatStretcherModule, BeatStretcherModule::descriptor)
