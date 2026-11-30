#include "SampleFoundryModule.h"
#include "../../Shared/ResynthDrums.h"
#include "../../../Plugins/AudioStretcher/Code/Rubberband/rubberband/RubberBandStretcher.h"
#include "../../Shared/PhysDrumPresets.h"

using namespace aquanode;
using namespace aquanode::foundry;

//==============================================================================
// the warp map
//==============================================================================
double WarpMap::beatAt (double pos, double tailBpm) const
{
    auto it = std::upper_bound (markers.begin(), markers.end(), pos, [] (double p, const WarpMarker& m) { return p < m.pos; });
    double p0 = 0.0, b0 = 0.0;
    if (it != markers.begin()) { p0 = std::prev (it)->pos; b0 = std::prev (it)->beat; }
    if (it == markers.end())
        return b0 + (pos - p0) / juce::jmax (1.0, rate) * juce::jmax (1.0, tailBpm) / 60.0;
    return b0 + (pos - p0) / juce::jmax (1.0e-9, it->pos - p0) * (it->beat - b0);
}

double WarpMap::posAt (double beat, double tailBpm, double* slope) const
{
    const double tailSlope = juce::jmax (1.0, rate) * 60.0 / juce::jmax (1.0, tailBpm);   // samples per beat
    auto it = std::upper_bound (markers.begin(), markers.end(), beat, [] (double b, const WarpMarker& m) { return b < m.beat; });
    double p0 = 0.0, b0 = 0.0;
    if (it != markers.begin()) { p0 = std::prev (it)->pos; b0 = std::prev (it)->beat; }
    if (it == markers.end())
    {
        if (slope != nullptr) *slope = tailSlope;
        return p0 + (beat - b0) * tailSlope;
    }
    const double s = (it->pos - p0) / juce::jmax (1.0e-9, it->beat - b0);
    if (slope != nullptr) *slope = s;
    return p0 + (beat - b0) * s;
}

//==============================================================================
// the Complex engines: Rubber Band's R3, real time, one per playing voice (four)
//==============================================================================
namespace
{
    constexpr int kFifo = 1 << 15;      // aligned output waiting to be played
    constexpr int kFeed = 256;          // fed this many source samples at a time
    constexpr int kScratch = 4096;
    constexpr int kAhead = 512;         // how far ahead of the time it keeps
    constexpr int kSwitch = 256;        // the crossfade from the grains it starts with

    inline float hermite (const float* d, int n, juce::int64 i0, float f)
    {
        auto at = [d, n] (juce::int64 i) { return (i >= 0 && i < n) ? d[i] : 0.0f; };
        const float xm = at (i0 - 1), x0 = at (i0), x1 = at (i0 + 1), x2 = at (i0 + 2);
        const float c1 = 0.5f * (x1 - xm), c2 = xm - 2.5f * x0 + 2.0f * x1 - 0.5f * x2, c3 = 0.5f * (x2 - xm) + 1.5f * (x0 - x1);
        return ((c3 * f + c2) * f + c1) * f + x0;
    }
}

struct SampleFoundryModule::ComplexEngines
{
    struct Slot
    {
        std::unique_ptr<RubberBand::RubberBandStretcher> rb;
        std::vector<float> fifo[2], in[2], out[2];
        int fifoRead = 0, fifoCount = 0;
        juce::int64 front = 0;          // the time (output samples since the note) of fifo's front
        double feedPos = 0.0;           // the next source sample it is fed
        int feedDir = 1, padLeft = 0, toDiscard = 0;
        bool ready = false;
        float xf = 0.0f;
        int owner = -1;
        double lastRatio = -1.0, lastPitch = -1.0, lastFormant = -1.0;
    };
    std::array<Slot, kComplexVoices> slots[2];   // Complex, Enhanced
    std::atomic<bool> ready[2] { { false }, { false } };
    size_t rateOf[2] { 0, 0 };
};

SampleFoundryModule::SampleFoundryModule()
    : complex (std::make_unique<ComplexEngines>())
{
    map = std::make_shared<WarpMap>();
    seenCounter = getSampleChangeCounter();
    stateChanged();
    startTimerHz (10);
}

SampleFoundryModule::~SampleFoundryModule()
{
    stopTimer();
    recording.store (false);
}

bool SampleFoundryModule::complexReady (int mode) const
{
    return mode >= Complex && complex->ready[(size_t) juce::jmin (1, mode - Complex)].load (std::memory_order_acquire);
}

int SampleFoundryModule::complexVoicesPlaying() const
{
    int n = 0;
    for (int k = 0; k < 2; ++k)
        if (complex->ready[(size_t) k].load (std::memory_order_acquire))
            for (const auto& s : complex->slots[(size_t) k])
                if (s.owner >= 0 && s.ready && voices[(size_t) s.owner].slot >= 0)
                    ++n;
    return n;
}

void SampleFoundryModule::ensureComplexEngines()
{
    if (getParameter ("warp") < 0.5f || sampleRate <= 0.0)
        return;
    const int mode = juce::roundToInt (getParameter ("warpMode"));
    if (mode < Complex)
        return;
    const int k = juce::jmin (1, mode - Complex);
    if (complex->ready[(size_t) k].load (std::memory_order_acquire))
        return;
    using RB = RubberBand::RubberBandStretcher;
    const auto rate = (size_t) juce::roundToInt (sampleRate);
    const auto options = RB::OptionProcessRealTime | RB::OptionThreadingNever | RB::OptionChannelsTogether
                       | RB::OptionPitchHighConsistency | RB::OptionEngineFiner
                       | (k == 0 ? RB::OptionWindowShort : RB::OptionFormantPreserved);
    for (auto& s : complex->slots[(size_t) k])
    {
        s.rb = std::make_unique<RB> (rate, 2, options);
        s.rb->setMaxProcessSize ((size_t) kFeed);
        for (auto& b : s.fifo) b.assign ((size_t) kFifo, 0.0f);
        for (auto& b : s.in) b.assign ((size_t) kFeed, 0.0f);
        for (auto& b : s.out) b.assign ((size_t) kScratch, 0.0f);
        s.owner = -1;
    }
    complex->rateOf[(size_t) k] = rate;
    complex->ready[(size_t) k].store (true, std::memory_order_release);
}

//==============================================================================
// transients and tempo
//==============================================================================
std::vector<double> SampleFoundryModule::detectTransients (const juce::AudioBuffer<float>& audio, double rate)
{
    std::vector<double> out;
    const int n = audio.getNumSamples(), chans = juce::jlimit (1, 2, audio.getNumChannels());
    if (n < 256 || audio.getNumChannels() < 1)
        return out;
    const float* ch0 = audio.getReadPointer (0);
    const float* ch1 = audio.getReadPointer (chans - 1);
    auto mono = [ch0, ch1] (int i) { return 0.5f * (ch0[i] + ch1[i]); };
    // the energy of the sound's changes (its highs), a hop at a time
    const int hop = juce::jmax (64, (int) std::round (rate / 172.0));
    const int frames = n / hop;
    std::vector<float> e ((size_t) frames, 0.0f);
    float prev = 0.0f, peak = 0.0f;
    for (int k = 0; k < frames; ++k)
    {
        double s = 0.0;
        for (int i = k * hop; i < (k + 1) * hop; ++i)
        {
            const float x = mono (i);
            const float d = x - prev;
            prev = x;
            s += (double) d * d + 0.05 * (double) x * x;
        }
        e[(size_t) k] = (float) (s / hop);
        peak = juce::jmax (peak, e[(size_t) k]);
    }
    if (peak <= 0.0f)
        return out;
    const float floor = peak * 1.0e-4f;   // (-40 dB)
    const double minGap = 0.05 * rate;
    double last = -1.0e12;
    for (int k = 0; k < frames; ++k)
    {
        float before = 0.0f;   // (the first hop: after silence - a sound that starts at once starts a piece)
        int nb = 0;
        for (int j = 1; j <= 3 && k - j >= 0; ++j) { before += e[(size_t) (k - j)]; ++nb; }
        before /= (float) juce::jmax (1, nb);
        const float now = e[(size_t) k];
        if (now < floor || now < 4.0f * (before + floor * 0.05f))
            continue;
        // where it starts: the first sample above a fifth of the hit's peak, a little before
        const int a = juce::jmax (0, (k - 1) * hop), b = juce::jmin (n, (k + 2) * hop);
        float pk = 0.0f;
        for (int i = k * hop; i < b; ++i) pk = juce::jmax (pk, std::abs (mono (i)));
        int at = k * hop;
        for (int i = a; i < b; ++i)
            if (std::abs (mono (i)) > pk * 0.2f) { at = i; break; }
        const double pos = juce::jmax (0.0, (double) at - 0.0005 * rate);
        if (pos - last >= minGap)
        {
            out.push_back (pos);
            last = pos;
        }
    }
    return out;
}

double SampleFoundryModule::detectTempo (int numSamples, double rate, const std::vector<double>& transients)
{
    const double len = numSamples / juce::jmax (1.0, rate);
    if (len < 1.0 || transients.size() < 4)
        return 120.0;
    // how well the hits sit on eighths at a tempo, above what chance gives
    auto fit = [&] (double bpm)
    {
        const double step = 60.0 / bpm / 2.0 * rate;
        double s = 0.0;
        for (const double t : transients)
        {
            const double ph = t / step;
            const double d = std::abs (ph - std::round (ph)) * step / rate;
            s += std::exp (-(d / 0.015) * (d / 0.015));
        }
        const double chance = std::sqrt (juce::MathConstants<double>::pi) * 0.015 / (step / rate);
        return s / (double) transients.size() - chance;
    };
    double best = 120.0, bestFit = -1.0e9;
    for (double bpm = 70.0; bpm <= 180.0; bpm += 0.25)
    {
        const double f = fit (bpm) - std::abs (bpm - 120.0) * 0.0004;   // (a nudge toward the middle)
        if (f > bestFit) { bestFit = f; best = bpm; }
    }
    // a loop is a whole number of beats long: such a tempo wins if it fits nearly as well
    double loopBest = 0.0, loopFit = -1.0e9;
    for (int beats = 2; beats <= 512; beats *= 2)
    {
        const double bpm = beats * 60.0 / len;
        if (bpm < 70.0 || bpm > 180.0) continue;
        const double f = fit (bpm);
        if (f > loopFit) { loopFit = f; loopBest = bpm; }
    }
    if (loopBest > 0.0 && loopFit >= bestFit * 0.8)
        best = loopBest;
    return std::round (best * 100.0) / 100.0;
}

//==============================================================================
// the map: made on the message thread, the audio thread takes it whole
//==============================================================================
std::shared_ptr<const WarpMap> SampleFoundryModule::warpMap() const
{
    const juce::SpinLock::ScopedLockType sl (mapLock);
    return map;
}

void SampleFoundryModule::publish (std::shared_ptr<WarpMap> m)
{
    {
        const juce::SpinLock::ScopedLockType sl (mapLock);
        map = std::move (m);
    }
    stateChanged();
}

void SampleFoundryModule::analyseNow (bool fresh)
{
    double rate = 44100.0;
    auto sample = getLoadedSample (&rate);
    seenCounter = getSampleChangeCounter();
    auto m = std::make_shared<WarpMap>();
    m->rate = rate;
    const int n = sample != nullptr ? sample->getNumSamples() : 0;
    if (n > 1)
        m->transients = detectTransients (*sample, rate);
    if (fresh)
    {
        // (7.1.0) a new sample: its tempo, and the whole of it in the window
        setParameter ("sampleBpm", (float) detectTempo (n, rate, m->transients));
        setParameter ("start", 0.0f);
        setParameter ("end", 1.0f);
        setParameter ("loopStart", 0.0f);
        setParameter ("loopEnd", 1.0f);
    }
    else if (auto old = warpMap())
        for (const auto& mk : old->markers)
            if (mk.pos < (double) n)
                m->markers.push_back (mk);
    publish (std::move (m));
}

void SampleFoundryModule::addMarkerAt (double pos)
{
    auto old = warpMap();
    auto m = std::make_shared<WarpMap> (*old);
    if (pos <= 1.0)
        return;
    const double tail = getParameter ("sampleBpm");
    const double here = m->beatAt (pos, tail);
    double beat = std::round (here * 4.0) / 4.0;   // on the nearest sixteenth
    auto it = std::upper_bound (m->markers.begin(), m->markers.end(), pos, [] (double p, const WarpMarker& mk) { return p < mk.pos; });
    const double loBeat = it == m->markers.begin() ? 0.0 : std::prev (it)->beat;
    const double hiBeat = it == m->markers.end() ? 1.0e12 : it->beat;
    if (it != m->markers.begin() && std::abs (std::prev (it)->pos - pos) < 2.0)
        return;   // (one there already)
    if (beat <= loBeat + 1.0e-6 || beat >= hiBeat - 1.0e-6)
        beat = here;   // (no sixteenth free between its neighbours: where it is)
    if (beat <= loBeat + 1.0e-6 || beat >= hiBeat - 1.0e-6)
        return;
    m->markers.insert (it, { pos, beat });
    publish (std::move (m));
}

void SampleFoundryModule::moveMarker (int index, double pos)
{
    auto old = warpMap();
    if (index < 0 || index >= (int) old->markers.size())
        return;
    auto m = std::make_shared<WarpMap> (*old);
    const double lo = index > 0 ? m->markers[(size_t) index - 1].pos + 1.0 : 1.0;
    const double hi = index + 1 < (int) m->markers.size() ? m->markers[(size_t) index + 1].pos - 1.0 : 1.0e15;
    m->markers[(size_t) index].pos = juce::jlimit (lo, juce::jmax (lo, hi), pos);
    publish (std::move (m));
}

void SampleFoundryModule::removeMarker (int index)
{
    auto old = warpMap();
    if (index < 0 || index >= (int) old->markers.size())
        return;
    auto m = std::make_shared<WarpMap> (*old);
    m->markers.erase (m->markers.begin() + index);
    publish (std::move (m));
}

void SampleFoundryModule::markersFromTransients()
{
    auto old = warpMap();
    auto m = std::make_shared<WarpMap> (*old);
    m->markers.clear();
    const double tail = getParameter ("sampleBpm");
    double lastBeat = 0.0;
    for (const double t : old->transients)
    {
        if (t <= 1.0) continue;
        const double beat = std::round (old->beatAt (t, tail) * 4.0) / 4.0;
        if (beat <= lastBeat + 1.0e-6)
            continue;   // (two hits on one sixteenth: the first stays)
        m->markers.push_back ({ t, beat });
        lastBeat = beat;
    }
    publish (std::move (m));
}

void SampleFoundryModule::clearMarkers()
{
    auto m = std::make_shared<WarpMap> (*warpMap());
    m->markers.clear();
    publish (std::move (m));
}

void SampleFoundryModule::stateChanged()
{
    juce::String s;
    if (auto m = warpMap())
        for (const auto& mk : m->markers)
            s << (s.isEmpty() ? "" : ";") << juce::String (mk.pos, 2) << ":" << juce::String (mk.beat, 5);
    juce::XmlElement x ("FOUNDRY");
    x.setAttribute ("markers", s);
    savedText = x.toString (juce::XmlElement::TextFormat().singleLine().withoutHeader());
}

juce::String SampleFoundryModule::saveCustomState() const { return savedText; }

void SampleFoundryModule::loadCustomState (const juce::String& state)
{
    auto x = juce::parseXML (state);
    if (x == nullptr || ! x->hasTagName ("FOUNDRY"))
        return;
    auto m = std::make_shared<WarpMap> (*warpMap());
    m->markers.clear();
    juce::StringArray items;
    items.addTokens (x->getStringAttribute ("markers"), ";", {});
    for (const auto& it : items)
    {
        const double pos = it.upToFirstOccurrenceOf (":", false, false).getDoubleValue();
        const double beat = it.fromFirstOccurrenceOf (":", false, false).getDoubleValue();
        const bool rising = m->markers.empty() || (pos > m->markers.back().pos && beat > m->markers.back().beat);
        if (pos > 0.0 && beat > 0.0 && rising)
            m->markers.push_back ({ pos, beat });
    }
    publish (std::move (m));
}

void SampleFoundryModule::restoreSavedAudio (std::shared_ptr<juce::AudioBuffer<float>> audio, double rate)
{
    SynthModule::restoreSavedAudio (std::move (audio), rate);
    analyseNow (false);   // (a patch: its tempo and markers stay as they were saved)
}

void SampleFoundryModule::timerCallback()
{
    if (takeReady.exchange (false))
        finishRecording();   // (the take reached its two minutes and stopped by itself)
    if (getSampleChangeCounter() != seenCounter)
        analyseNow (true);   // a file loaded: its tempo, and no markers yet
    ensureComplexEngines();
}

//==============================================================================
// (7.1.0) the built-in drums: the fitted kits Cove Groove, the Drum Pads and Drum Morph play
//==============================================================================
const juce::StringArray& SampleFoundryModule::drumKitNames()
{
    static const juce::StringArray n { "808", "909", "Classic", "Electro", "Large Drums", "Metal", "Orchestral", "Orchestral Perc", "World" };
    return n;
}

namespace
{
    const char* const kKitPrefixes[] = { "808/", "909/", "classic/", "electro/", "large/", "metal/", "orch/", "orchperc/", "world/" };
    constexpr int kDrumMenuBase = 1000;
    constexpr int kResynthMenuBase = 20000;   // (7.1.5) + bank * 1000 + sound
}

// (7.1.5) a resynthesized drum: a break slice (Break Kit 1 / 2) or a tabla stroke, as the
// Break Kit and Tabla Kit modules play them
void SampleFoundryModule::loadResynthDrum (int bank, int index)
{
    namespace rd = aquanode::resynthdrums;
    const auto b = bank == 1 ? rd::Bank::Break2 : (bank == 2 ? rd::Bank::Tabla : rd::Bank::Break1);
    if (index < 0 || index >= rd::numSounds (b))
        return;
    const double rate = sampleRate > 0.0 ? sampleRate : 48000.0;
    const auto hit = rd::render (rd::sound (b, index), rd::Mods {}, rate, 1u);
    const int n = (int) hit.l.size();
    if (n < 16)
        return;
    auto buf = std::make_shared<juce::AudioBuffer<float>> (2, n);
    float pk = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        const float l = hit.l[(size_t) i];
        const float r = hit.stereo && (size_t) i < hit.r.size() ? hit.r[(size_t) i] : l;
        buf->setSample (0, i, l);
        buf->setSample (1, i, r);
        pk = juce::jmax (pk, std::abs (l), std::abs (r));
    }
    if (pk > 1.0e-6f)
        buf->applyGain (0.89f / pk);
    newRecording();
    setParameter ("playback", (float) OneShot);
    setParameter ("warp", 0.0f);
    setLoadedSample (std::move (buf), rate);
}

void SampleFoundryModule::loadBuiltInDrum (int presetIndex)
{
    const auto& all = physdrums::allPresets();
    if (presetIndex < 0 || presetIndex >= (int) all.size())
        return;
    const auto& p = all[(size_t) presetIndex];
    const double rate = sampleRate > 0.0 ? sampleRate : 48000.0;
    const auto hit = physdrums::render (p, physdrums::Mods {}, rate, 1.0, (uint64_t) p.seed, true);
    const int n = (int) hit.l.size();
    if (n < 16)
        return;
    auto buf = std::make_shared<juce::AudioBuffer<float>> (2, n);
    float pk = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        const float l = (float) hit.l[(size_t) i];
        const float r = hit.stereo && (size_t) i < hit.r.size() ? (float) hit.r[(size_t) i] : l;
        buf->setSample (0, i, l);
        buf->setSample (1, i, r);
        pk = juce::jmax (pk, std::abs (l), std::abs (r));
    }
    if (pk > 1.0e-6f)
        buf->applyGain (0.89f / pk);   // (-1 dB: the kits differ a lot in level)
    newRecording();
    setParameter ("playback", (float) OneShot);   // a hit: the whole of it, whatever the key does
    setParameter ("warp", 0.0f);
    setLoadedSample (std::move (buf), rate);
}

//==============================================================================
// (7.1.0) recording: Rec In, up to two minutes; each pause makes the take the sample
//==============================================================================
void SampleFoundryModule::globalTapSample (const StereoFrame& frame)
{
    if (! recording.load (std::memory_order_acquire))
        return;
    const int n = recCount.load (std::memory_order_relaxed);
    if (n >= (int) recL.size())
    {
        recording.store (false);
        takeReady.store (true);
        return;
    }
    recL[(size_t) n] = frame[0];
    recR[(size_t) n] = frame[1];
    recCount.store (n + 1, std::memory_order_release);
}

double SampleFoundryModule::recordedSeconds() const
{
    return recRate > 0.0 ? (double) recCount.load (std::memory_order_relaxed) / recRate : 0.0;
}

void SampleFoundryModule::newRecording()
{
    if (recording.load())
    {
        recording.store (false);
        juce::Thread::sleep (5);
    }
    takeCounter = -1;
    recL.clear(); recL.shrink_to_fit();
    recR.clear(); recR.shrink_to_fit();
    recCount.store (0);
}

void SampleFoundryModule::toggleRecording()
{
    if (recording.load())
    {
        recording.store (false);
        juce::Thread::sleep (5);   // the audio thread's last write lands
        finishRecording();
        return;
    }
    // a take of ours still the sample: go on from its end; else a fresh one
    recRate = sampleRate > 0.0 ? sampleRate : 48000.0;
    const auto cap = (size_t) (kMaxRecordSeconds * recRate) + 1;
    recL.assign (cap, 0.0f);   // here, never on the audio thread
    recR.assign (cap, 0.0f);
    int have = 0;
    if (hasTake())
        if (auto take = getLoadedSample())
        {
            have = juce::jmin ((int) cap - 1, take->getNumSamples());
            std::copy (take->getReadPointer (0), take->getReadPointer (0) + have, recL.begin());
            std::copy (take->getReadPointer (take->getNumChannels() > 1 ? 1 : 0), take->getReadPointer (take->getNumChannels() > 1 ? 1 : 0) + have, recR.begin());
        }
    recCount.store (have);
    takeReady.store (false);
    recording.store (true, std::memory_order_release);
}

void SampleFoundryModule::finishRecording()
{
    const int n = juce::jmin (recCount.load(), (int) recL.size());
    if (n >= 64)
    {
        auto take = std::make_shared<juce::AudioBuffer<float>> (2, n);
        take->copyFrom (0, 0, recL.data(), n);
        take->copyFrom (1, 0, recR.data(), n);
        setLoadedSample (std::move (take), recRate);   // saved with the patch like a loaded file
        takeCounter = getSampleChangeCounter();
    }
    recL.clear(); recL.shrink_to_fit();
    recR.clear(); recR.shrink_to_fit();
}

void SampleFoundryModule::uiButtonClicked (const juce::String& paramId)
{
    if (paramId == "record")
    {
        toggleRecording();
        return;
    }
    if (paramId == "loadSample")
    {
        // (7.1.0) a file, a built-in drum, or a fresh recording
        juce::PopupMenu menu;
        menu.addItem (1, "From a File...");
        juce::PopupMenu drums;
        const auto& all = physdrums::allPresets();
        for (int k = 0; k < drumKitNames().size(); ++k)
        {
            std::vector<int> in;
            for (int i = 0; i < (int) all.size(); ++i)
                if (juce::String (all[(size_t) i].key).startsWith (kKitPrefixes[k])) in.push_back (i);
            if (in.empty()) continue;
            juce::PopupMenu kit;
            if (in.size() > 24)
            {
                // a big kit by instrument ("808 Bass Drum", "808 Snare Drum" ...)
                std::map<juce::String, juce::PopupMenu> groups;
                juce::StringArray order;
                for (int i : in)
                {
                    const juce::String name (all[(size_t) i].name);
                    const auto group = name.containsChar (' ') ? name.upToLastOccurrenceOf (" ", false, false) : name;
                    if (! order.contains (group)) order.add (group);
                    groups[group].addItem (kDrumMenuBase + i, name);
                }
                for (const auto& g : order)
                    kit.addSubMenu (g, groups[g]);
            }
            else
                for (int i : in)
                    kit.addItem (kDrumMenuBase + i, all[(size_t) i].name);
            drums.addSubMenu (drumKitNames()[k], kit);
        }
        {
            // (7.1.5) the resynthesized kits: the two breaks' slices and the tabla's strokes (by bol, soft to hard)
            namespace rd = aquanode::resynthdrums;
            drums.addSeparator();
            for (int bank = 0; bank < 2; ++bank)
            {
                juce::PopupMenu kit;
                const auto b = bank == 0 ? rd::Bank::Break1 : rd::Bank::Break2;
                for (int i = 0; i < rd::numSounds (b); ++i)
                    kit.addItem (kResynthMenuBase + bank * 1000 + i, rd::soundName (b, i));
                drums.addSubMenu (bank == 0 ? "Break Kit 1" : "Break Kit 2", kit);
            }
            juce::PopupMenu tabla;
            for (const char* bol : { "Ghe Open", "Ghe Bend", "Na", "Ta", "Tin", "Taka" })
            {
                juce::PopupMenu strokes;
                const auto& g = rd::tablaGroup (bol);
                for (size_t k = 0; k < g.size(); ++k)
                    strokes.addItem (kResynthMenuBase + 2000 + g[k], juce::String (bol) + " " + juce::String ((int) k + 1)
                                                                     + (k == 0 ? " (softest)" : (k + 1 == g.size() ? " (hardest)" : "")));
                tabla.addSubMenu (bol, strokes);
            }
            drums.addSubMenu ("Tabla Kit", tabla);
        }
        menu.addSubMenu ("Built-in Drums", drums);
        menu.addSeparator();
        menu.addItem (2, "New Recording (Rec / Pause starts it)", hasTake() || isRecording());
        juce::WeakReference<SynthModule> weak (this);
        menu.showMenuAsync (juce::PopupMenu::Options(), [weak] (int r)
        {
            auto* self = dynamic_cast<SampleFoundryModule*> (weak.get());
            if (self == nullptr || r <= 0) return;
            if (r == 1) { self->newRecording(); self->openSampleChooser(); }
            else if (r == 2)
            {
                const bool was = self->isRecording();
                self->newRecording();
                if (was) self->toggleRecording();   // (on recording, from nothing)
            }
            else if (r >= kResynthMenuBase) self->loadResynthDrum ((r - kResynthMenuBase) / 1000, (r - kResynthMenuBase) % 1000);
            else if (r >= kDrumMenuBase) self->loadBuiltInDrum (r - kDrumMenuBase);
        });
        return;
    }
    if (paramId != "markers")
        return;
    juce::PopupMenu menu;
    menu.addItem (1, "Markers from Transients");
    menu.addItem (2, "Clear Markers");
    menu.addItem (3, "Find the Tempo Again");
    juce::WeakReference<SynthModule> weak (this);
    menu.showMenuAsync (juce::PopupMenu::Options(), [weak] (int r)
    {
        auto* self = dynamic_cast<SampleFoundryModule*> (weak.get());
        if (self == nullptr) return;
        if (r == 1) self->markersFromTransients();
        else if (r == 2) self->clearMarkers();
        else if (r == 3)
        {
            double rate = 44100.0;
            auto s = self->getLoadedSample (&rate);
            self->setParameter ("sampleBpm", (float) detectTempo (s != nullptr ? s->getNumSamples() : 0, rate, self->warpMap()->transients));
        }
    });
}

//==============================================================================
// the voices
//==============================================================================
void SampleFoundryModule::prepare (double sr)
{
    SynthModule::prepare (sr);
    const auto rate = (size_t) juce::roundToInt (sr);
    for (int k = 0; k < 2; ++k)
        if (complex->ready[(size_t) k].load() && complex->rateOf[(size_t) k] != rate)
        {
            complex->ready[(size_t) k].store (false);
            for (auto& s : complex->slots[(size_t) k]) s.rb.reset();
        }
    ensureComplexEngines();
    reset();
}

void SampleFoundryModule::reset()
{
    for (int v = 0; v < kMaxVoices; ++v)
        voiceReset (v);
    playhead.store (-1.0);
}

void SampleFoundryModule::voiceReset (int v)
{
    pool.resetVoice (v);
    glide.resetVoice (v);
    auto& vc = voices[(size_t) v];
    releaseComplex (vc);
    vc = Voice();
}

void SampleFoundryModule::blockStart()
{
    latchedSample = getLoadedSample (&latchedRate);
    {
        const juce::SpinLock::ScopedLockType sl (mapLock);
        latchedMap = map;
    }
    const double total = latchedSample != nullptr ? (double) latchedSample->getNumSamples() : 0.0;
    windowSeconds.store (total / juce::jmax (1.0, latchedRate)
                         * std::abs ((double) param (pEnd) - (double) param (pStart)), std::memory_order_relaxed);
}

double SampleFoundryModule::voiceTailSeconds() const
{
    const int pb = juce::roundToInt (getParameterBase (pPlayback));
    const double fadeOut = getParameterBase (pFadeOut) * 0.001;
    if (pb != OneShot)
        return juce::jmax (0.02, fadeOut + 0.01);
    double secs = windowSeconds.load (std::memory_order_relaxed);
    if (getParameterBase (pWarp) > 0.5f)
        secs *= juce::jlimit (0.05, 20.0, (double) getParameterBase (pSampleBpm) / juce::jmax (20.0, currentTempo()));
    return juce::jlimit (0.05, 120.0, secs * 2.0 + 0.05);   // (twice: a key an octave down, Re-Pitch or Warp off)
}

void SampleFoundryModule::voiceNoteOn (int v, int note, bool retrigger)
{
    juce::ignoreUnused (retrigger);
    pool.noteOn (v, voiceLimit());
    auto& vc = voices[(size_t) v];
    releaseComplex (vc);
    const float vel = vc.vel;
    vc = Voice();
    vc.vel = vel;
    vc.active = vc.gate = vc.needsStart = true;
    glide.noteOn (v, (float) note, isMonoVoice());
    lastStarted = v;
}

void SampleFoundryModule::voiceNoteOff (int v)
{
    pool.noteOff (v, voiceLimit());
    auto& vc = voices[(size_t) v];
    vc.gate = false;
    if (juce::roundToInt (param (pPlayback)) != OneShot)
        vc.releasing = true;
}

SampleFoundryModule::Window SampleFoundryModule::windowNow (int total) const
{
    Window w;
    const double last = (double) juce::jmax (1, total - 1);
    const double a = juce::jlimit (0.0f, 1.0f, param (pStart)), b = juce::jlimit (0.0f, 1.0f, param (pEnd));
    w.start = juce::jmin (a, b) * last;
    w.end = juce::jmax (w.start + 2.0, juce::jmax (a, b) * last);
    const double la = juce::jlimit (0.0f, 1.0f, param (pLoopStart)), lb = juce::jlimit (0.0f, 1.0f, param (pLoopEnd));
    w.loopA = juce::jlimit (w.start, w.end, juce::jmin (la, lb) * last);
    w.loopB = juce::jlimit (w.start, w.end, juce::jmax (la, lb) * last);
    w.looping = juce::roundToInt (param (pPlayback)) == Loop && w.loopB - w.loopA >= 32.0;
    return w;
}

void SampleFoundryModule::readAt (double pos, float& l, float& r) const
{
    l = r = 0.0f;
    const auto* s = latchedSample.get();
    if (s == nullptr)
        return;
    const int n = s->getNumSamples();
    if (pos <= -2.0 || pos >= (double) n + 1.0)
        return;
    const auto i0 = (juce::int64) std::floor (pos);
    const float f = (float) (pos - (double) i0);
    l = hermite (s->getReadPointer (0), n, i0, f);
    r = s->getNumChannels() > 1 ? hermite (s->getReadPointer (1), n, i0, f) : l;
}

// the loop's seam crossfaded: coming up to its end it fades into what comes up to its start
void SampleFoundryModule::readLooped (double pos, int dir, const Window& w, double fade, float& l, float& r) const
{
    readAt (pos, l, r);
    if (! w.looping || fade < 1.0)
        return;
    const double len = w.loopB - w.loopA;
    fade = juce::jmin (fade, len * 0.5);
    double t = -1.0, other = 0.0;
    if (dir > 0 && pos > w.loopB - fade && pos <= w.loopB)      { t = (pos - (w.loopB - fade)) / fade; other = pos - len; }
    else if (dir < 0 && pos < w.loopA + fade && pos >= w.loopA) { t = ((w.loopA + fade) - pos) / fade; other = pos + len; }
    if (t < 0.0)
        return;
    float ol, orr;
    readAt (other, ol, orr);
    const float ga = (float) std::cos (t * juce::MathConstants<double>::halfPi);
    const float gb = (float) std::sin (t * juce::MathConstants<double>::halfPi);
    l = l * ga + ol * gb;
    r = r * ga + orr * gb;
}

void SampleFoundryModule::processVoiceSample (int v, const StereoFrame* inputs, StereoFrame* outputs)
{
    const float voiceGain = pool.nextGain (v, sampleRate);
    if (pool.isSilent (v))
    {
        outputs[0] = { 0.0f, 0.0f };
        return;
    }
    renderVoice (v, inputs, outputs);
    outputs[0][0] *= voiceGain;
    outputs[0][1] *= voiceGain;
}

//==============================================================================
// Beats: the piece of the sample the time is in, played whole at its own speed from
// its own beat; the piece before fades out under it
float SampleFoundryModule::beatsSegment (Voice& vc, const Window& w, double pitchRate, double timeRate, float& l, float& r)
{
    juce::ignoreUnused (w);
    const auto& m = *latchedMap;
    const int preserve = juce::jlimit (0, 4, juce::roundToInt (param (pPreserve)));
    const double tail = juce::jlimit (20.0, 400.0, (double) param (pSampleBpm));
    int idx = 0;
    double a = 0.0, b = 0.0;
    if (preserve == 0)
    {
        const auto& tr = m.transients;
        auto it = std::upper_bound (tr.begin(), tr.end(), vc.pos);
        idx = (int) (it - tr.begin());
        a = it == tr.begin() ? 0.0 : *std::prev (it);
        b = it == tr.end() ? (double) latchedSample->getNumSamples() : *it;
    }
    else
    {
        static const double divs[] = { 1.0, 1.0, 0.5, 0.25, 0.125 };
        const double div = divs[preserve];
        const double k = std::floor (vc.beat / div + 1.0e-9);
        idx = (int) k;
        a = m.posAt (k * div, tail);
        b = m.posAt ((k + 1.0) * div, tail);
    }
    const double sr = sampleRate;
    if (idx != vc.seg)
    {
        // a new piece: the one before fades out from where it is
        vc.oldHead = vc.segHead;
        vc.oldDir = vc.segDir;
        vc.oldGain = vc.seg >= 0 && ! vc.segStopped ? vc.oldGain : 0.0f;
        vc.oldFade = vc.seg >= 0 ? 0.0f : 1.0f;
        vc.seg = idx;
        vc.segA = a;
        vc.segB = b;
        vc.segDir = vc.dir;
        vc.segHead = vc.pos;
        vc.segAge = 0.0;
        vc.segStopped = false;
        vc.segOutLen = juce::jmax (1.0, (b - a) / juce::jmax (1.0e-9, std::abs (timeRate)));
    }

    // Envelope: each piece fading over its own length (100: not at all)
    const double env = juce::jlimit (0.0, 1.0, (double) param (pTransEnv) * 0.01);
    float eg = (float) juce::jmin (1.0, vc.segAge / (0.0005 * sr));
    if (env < 0.999)
        eg *= (float) std::exp (-vc.segAge / juce::jmax (1.0, vc.segOutLen * (0.06 + 1.5 * env * env)));

    l = r = 0.0f;
    if (! vc.segStopped)
    {
        readAt (vc.segHead, l, r);
        // the piece ends at its far edge; Transient Loop goes on from its middle (its hit
        // is played once): Forward from the middle again, Back and Forth back to the middle
        // and on again
        const int loopMode = juce::roundToInt (param (pTransLoop));
        const double mid = 0.5 * (vc.segA + vc.segB);
        const double farEdge = vc.dir > 0 ? vc.segB : vc.segA;
        const bool onwards = vc.segDir == vc.dir;
        const double left = onwards ? (farEdge - vc.segHead) * vc.dir : (vc.segHead - mid) * vc.dir;
        if (loopMode == 0)
            eg *= (float) juce::jlimit (0.0, 1.0, left / juce::jmax (1.0e-9, std::abs (pitchRate)) / (0.002 * sr));   // (Off: a quick fade into the gap)
        l *= eg;
        r *= eg;
        vc.segHead += pitchRate * vc.segDir;
        // (Forward turns a crossfade before the edge: what fades out is the piece's own end,
        // never the next piece's hit)
        const double xfade = loopMode == 1 ? 0.004 * sr * std::abs (pitchRate) : 0.0;
        if (left <= xfade)
        {
            if (loopMode == 0)
            {
                if (left <= 0.0)
                    vc.segStopped = true;
            }
            else if (loopMode == 1)
            {
                // Forward: from the middle again, the end fading out under it
                vc.oldHead = vc.segHead; vc.oldDir = vc.segDir; vc.oldGain = eg; vc.oldFade = 0.0f;
                vc.segHead = mid;
            }
            else
                vc.segDir = -vc.segDir;   // Back and Forth: turns at the end, and at the middle
        }
    }
    vc.segAge += 1.0;
    vc.oldGain = vc.oldFade >= 1.0f ? eg : vc.oldGain;

    if (vc.oldFade < 1.0f)
    {
        float ol, orr;
        readAt (vc.oldHead, ol, orr);
        const float g = vc.oldGain * (1.0f - vc.oldFade);
        l += ol * g;
        r += orr * g;
        vc.oldHead += pitchRate * vc.oldDir;
        vc.oldFade = juce::jmin (1.0f, vc.oldFade + (float) (1.0 / (0.004 * sr)));
    }
    return eg;
}

//==============================================================================
// Complex: the timeline fed to Rubber Band ahead of the time; it starts with grains
// (they need nothing before them) and crossfades once the engine has caught up
void SampleFoundryModule::startComplex (int v, Voice& vc)
{
    const int mode = juce::roundToInt (param (pWarpMode));
    if (! complexReady (mode))
        return;
    const int k = juce::jmin (1, mode - Complex);
    for (int i = 0; i < kComplexVoices; ++i)
    {
        auto& s = complex->slots[(size_t) k][(size_t) i];
        if (s.owner >= 0 && voices[(size_t) s.owner].active && ! voices[(size_t) s.owner].finished && voices[(size_t) s.owner].slot == k * kComplexVoices + i)
            continue;
        s.owner = v;
        vc.slot = k * kComplexVoices + i;
        s.rb->reset();
        s.lastRatio = s.lastPitch = s.lastFormant = -1.0;
        s.fifoRead = s.fifoCount = 0;
        s.front = 0;
        s.feedPos = vc.pos;
        s.feedDir = vc.dir;
        s.ready = false;
        s.xf = 0.0f;
        s.padLeft = -1;   // (worked out with the first ratios)
        return;
    }
}

void SampleFoundryModule::releaseComplex (Voice& vc)
{
    if (vc.slot < 0)
        return;
    auto& s = complex->slots[(size_t) (vc.slot / kComplexVoices)][(size_t) (vc.slot % kComplexVoices)];
    s.owner = -1;
    vc.slot = -1;
}

bool SampleFoundryModule::renderComplex (Voice& vc, const Window& w, double timeRate, double beatStep, double pitch,
                                         double keyRatio, float& l, float& r, float& weight)
{
    if (vc.slot < 0)
        return false;
    const int k = vc.slot / kComplexVoices;
    auto& s = complex->slots[(size_t) k][(size_t) (vc.slot % kComplexVoices)];
    auto& rb = *s.rb;
    const auto t = (juce::int64) vc.age;

    auto setRatios = [&]
    {
        // the speed where it is being fed (warped: the stretch between the markers there)
        double rate = std::abs (timeRate);
        if (beatStep != 0.0)
        {
            const double tail = juce::jlimit (20.0, 400.0, (double) param (pSampleBpm));
            double slope = 0.0;
            latchedMap->posAt (latchedMap->beatAt (s.feedPos, tail), tail, &slope);
            rate = std::abs (slope * beatStep);
        }
        const double ratio = juce::jlimit (0.05, 20.0, 1.0 / juce::jmax (1.0e-6, rate));
        const double p = juce::jlimit (0.0625, 16.0, pitch);
        if (std::abs (ratio - s.lastRatio) > 1.0e-6) { rb.setTimeRatio (ratio); s.lastRatio = ratio; }
        if (std::abs (p - s.lastPitch) > 1.0e-7) { rb.setPitchScale (p); s.lastPitch = p; }
        if (k == 1)
        {
            // Formants: how far a voice keeps its colour at another key
            const double f = std::pow (keyRatio, -juce::jlimit (0.0, 1.0, (double) param (pFormants) * 0.01));
            if (std::abs (f - s.lastFormant) > 1.0e-7) { rb.setFormantScale (f); s.lastFormant = f; }
        }
    };
    if (s.padLeft < 0)
    {
        setRatios();
        s.padLeft = (int) rb.getPreferredStartPad();
        s.toDiscard = (int) rb.getStartDelay();
    }

    // fed a chunk at a time, every 64 samples while it is not far enough ahead (four times
    // as fast as the time while it catches up)
    if ((t & 63) == 0)
    {
        const double fade = juce::jmax (0.0, (double) param (pLoopFade)) * 0.001 * latchedRate;
        for (int chunk = 0; chunk < 2 && s.front + s.fifoCount < t + kAhead; ++chunk)
        {
            setRatios();
            for (int i = 0; i < kFeed; ++i)
            {
                float a = 0.0f, b = 0.0f;
                if (s.padLeft > 0)
                    --s.padLeft;
                else
                {
                    readLooped (s.feedPos, s.feedDir, w, fade, a, b);
                    s.feedPos += s.feedDir;
                    if (w.looping)
                    {
                        if (s.feedDir > 0 && s.feedPos >= w.loopB) s.feedPos -= w.loopB - w.loopA;
                        else if (s.feedDir < 0 && s.feedPos <= w.loopA) s.feedPos += w.loopB - w.loopA;
                    }
                    else if (s.feedPos > w.end + 1.0 || s.feedPos < w.start - 1.0)
                        a = b = 0.0f;
                }
                s.in[0][(size_t) i] = a;
                s.in[1][(size_t) i] = b;
            }
            const float* ins[2] = { s.in[0].data(), s.in[1].data() };
            rb.process (ins, (size_t) kFeed, false);
            float* outs[2] = { s.out[0].data(), s.out[1].data() };
            for (int avail = rb.available(); avail > 0; avail = rb.available())
            {
                const int n = (int) rb.retrieve (outs, (size_t) juce::jmin (avail, kScratch));
                if (n <= 0) break;
                int from = 0;
                if (s.toDiscard > 0) { from = juce::jmin (n, s.toDiscard); s.toDiscard -= from; }
                for (int i = from; i < n && s.fifoCount < kFifo; ++i)
                {
                    const int wpos = (s.fifoRead + s.fifoCount) & (kFifo - 1);
                    s.fifo[0][(size_t) wpos] = s.out[0][(size_t) i];
                    s.fifo[1][(size_t) wpos] = s.out[1][(size_t) i];
                    ++s.fifoCount;
                }
            }
        }
        if (! s.ready && s.front + s.fifoCount >= t + kSwitch)
            s.ready = true;
    }

    // what it made for now (anything before now has been played by the grains)
    while (s.fifoCount > 0 && s.front < t)
    {
        s.fifoRead = (s.fifoRead + 1) & (kFifo - 1);
        --s.fifoCount;
        ++s.front;
    }
    l = r = 0.0f;
    weight = 0.0f;
    if (s.ready)
    {
        if (s.fifoCount > 0 && s.front == t)
        {
            l = s.fifo[0][(size_t) s.fifoRead];
            r = s.fifo[1][(size_t) s.fifoRead];
            s.fifoRead = (s.fifoRead + 1) & (kFifo - 1);
            --s.fifoCount;
            ++s.front;
        }
        s.xf = juce::jmin (1.0f, s.xf + 1.0f / (float) kSwitch);
        weight = s.xf;
    }
    return true;
}

//==============================================================================
void SampleFoundryModule::renderVoice (int v, const StereoFrame* inputs, StereoFrame* outputs)
{
    outputs[0] = { 0.0f, 0.0f };
    auto& vc = voices[(size_t) v];
    const double note = (double) glide.next (v, glideMillis(), isMonoVoice(), ! pool.isMuted (v), sampleRate) + pitchBendSemitones();
    if (! vc.active || vc.finished || latchedSample == nullptr || latchedSample->getNumSamples() < 4 || latchedMap == nullptr)
    {
        if (v == lastStarted) playhead.store (-1.0, std::memory_order_relaxed);
        return;
    }

    const double sr = sampleRate;
    const Window w = windowNow (latchedSample->getNumSamples());
    const bool warp = param (pWarp) > 0.5f;
    const int mode = warp ? juce::jlimit (0, 5, juce::roundToInt (param (pWarpMode))) : -1;
    const double shift = (double) param (pTranspose) + (double) param (pDetune) * 0.01;
    const double keyRatio = midiNoteToHz (note + shift) / midiNoteToHz ((double) juce::roundToInt (param (pRoot)));
    const double q = latchedRate / sr;   // source samples per output sample, at its own speed
    const double tail = juce::jlimit (20.0, 400.0, (double) param (pSampleBpm));
    const double bpm = juce::jlimit (20.0, 400.0, tempoBpm);
    const auto& m = *latchedMap;
    const int playback = juce::roundToInt (param (pPlayback));

    if (vc.needsStart)
    {
        vc.needsStart = false;
        vc.dir = param (pReverse) > 0.5f ? -1 : 1;
        vc.pos = vc.dir > 0 ? w.start : w.end;
        vc.beat = m.beatAt (vc.pos, tail);
        const double grainMs = mode == Texture ? param (pTexGrain) : mode == Tones ? param (pToneGrain) : 60.0f;
        vc.grains.start (vc.pos, grainMs * 0.001 * sr);
        if (mode >= Complex)
            startComplex (v, vc);
    }

    // the timeline: how fast it moves through the sample now (source samples per output sample)
    double timeRate, beatStep = 0.0;
    if (! warp)
        timeRate = keyRatio * q * vc.dir;
    else
    {
        double slope = 0.0;   // samples per beat
        m.posAt (vc.beat, tail, &slope);
        beatStep = bpm / 60.0 / sr * (mode == RePitch ? keyRatio : 1.0) * vc.dir;
        timeRate = slope * beatStep;
    }
    const double pitchRate = keyRatio * q;   // (unsigned: a head's own direction adds the sign)

    // the sound now
    float l = 0.0f, r = 0.0f;
    const double loopFade = juce::jmax (0.0, (double) param (pLoopFade)) * 0.001 * latchedRate;
    auto grainsNow = [&] (float& gl, float& gr)
    {
        const double grainMs = mode == Texture ? param (pTexGrain) : mode == Tones ? param (pToneGrain) : 60.0f;
        vc.grains.setGrain (grainMs * 0.001 * sr);
        vc.grains.time = vc.pos;
        const double jitter = mode == Texture ? juce::jlimit (0.0, 1.0, (double) param (pFlux) * 0.01) : 0.0;
        vc.grains.next ([this] (double p, float& a, float& b) { readAt (p, a, b); }, timeRate, pitchRate * vc.dir, jitter, gl, gr);
    };
    if (! warp || mode == RePitch)
        readLooped (vc.pos, vc.dir, w, loopFade, l, r);
    else if (mode == Beats)
        beatsSegment (vc, w, pitchRate, timeRate, l, r);
    else if (mode == Tones || mode == Texture)
        grainsNow (l, r);
    else
    {
        float cl = 0.0f, cr = 0.0f, weight = 0.0f;
        const bool has = renderComplex (vc, w, timeRate, beatStep, pitchRate, keyRatio, cl, cr, weight);
        if (! has || weight < 1.0f)
            grainsNow (l, r);
        if (has)
        {
            l = l * (1.0f - weight) + cl * weight;
            r = r * (1.0f - weight) + cr * weight;
        }
    }

    // its level: Fade In, the end coming (One-Shot: Fade Out before it), the release
    const bool envConnected = isInputConnected (0);
    float g = (float) juce::jmin (1.0, vc.age / juce::jmax (0.0005 * sr, (double) param (pFadeIn) * 0.001 * sr));
    if (! w.looping)
    {
        const double left = vc.dir > 0 ? w.end - vc.pos : vc.pos - w.start;
        const double endFade = (playback == OneShot ? juce::jmax (0.003, (double) param (pFadeOut) * 0.001) : 0.003) * sr;
        g *= (float) juce::jlimit (0.0, 1.0, left / juce::jmax (1.0e-9, std::abs (timeRate)) / endFade);
    }
    if (vc.releasing && ! envConnected)
    {
        vc.release -= (float) (1.0 / juce::jmax (0.003 * sr, (double) param (pFadeOut) * 0.001 * sr));
        if (vc.release <= 0.0f) { vc.release = 0.0f; vc.finished = true; }
        g *= vc.release;
    }
    if (envConnected)
        g *= inputs[0][0];
    const float out = g * param (pVolume) * vc.vel;
    outputs[0] = { l * out, r * out };

    // on in time
    vc.age += 1.0;
    if (warp)
    {
        vc.beat += beatStep;
        vc.pos = m.posAt (vc.beat, tail);
    }
    else
        vc.pos += timeRate;
    if (w.looping)
    {
        const double len = w.loopB - w.loopA;
        bool wrapped = false;
        if (vc.dir > 0 && vc.pos >= w.loopB) { vc.pos -= len; wrapped = true; }
        else if (vc.dir < 0 && vc.pos <= w.loopA && vc.pos > w.loopA - len) { vc.pos += len; wrapped = true; }
        if (wrapped && warp)
            vc.beat = m.beatAt (vc.pos, tail);
    }
    if ((vc.dir > 0 && vc.pos >= w.end) || (vc.dir < 0 && vc.pos <= w.start))
        vc.finished = true;
    if (vc.finished)
        releaseComplex (vc);
    if (v == lastStarted)
        playhead.store (vc.finished ? -1.0 : vc.pos, std::memory_order_relaxed);
}

//==============================================================================
// the waveform: Start / End (aqua), the loop (green), the transients it found (grey),
// the warp markers (yellow, in the strip on top: tap to add one on the nearest
// sixteenth, drag to move the audio onto its beat, long-press / right-click to
// remove) and, with Warp on, the beats and bars of the patch's time
//==============================================================================
class FoundryWaveformDisplay : public juce::Component,
                               private juce::Timer
{
public:
    explicit FoundryWaveformDisplay (SampleFoundryModule& m) : module (&m) { startTimerHz (30); }

    void paint (juce::Graphics& g) override
    {
        g.setColour (juce::Colours::black.withAlpha (0.55f));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 3.0f);
        auto* m = foundry();
        if (m == nullptr)
            return;
        if (sample == nullptr || sample->getNumSamples() < 2)
        {
            g.setColour (juce::Colours::white.withAlpha (0.5f));
            g.setFont (juce::Font (juce::FontOptions (11.0f)));
            g.drawText ("Load Sample: a file, a built-in drum - or Rec / Pause what comes into Rec In", getLocalBounds(), juce::Justification::centred);
            return;
        }
        const int w = juce::jmax (1, getWidth());
        const auto wave = waveArea();
        const float midY = wave.getCentreY(), half = wave.getHeight() * 0.5f - 1.0f;
        const double total = (double) sample->getNumSamples();
        const float* data = sample->getReadPointer (0);

        // the warp grid: beats, and the bars brighter
        const bool warp = m->getParameter ("warp") > 0.5f;
        const double tail = m->getParameter ("sampleBpm");
        if (warp && map != nullptr)
        {
            const double b0 = std::floor (map->beatAt (viewStart, tail)), b1 = std::ceil (map->beatAt (viewStart + viewLen, tail));
            const double pxPerBeat = w / juce::jmax (1.0e-9, b1 - b0);
            const int stepBeats = pxPerBeat < 4.0 ? 4 : 1;
            g.setFont (juce::Font (juce::FontOptions (9.0f)));
            for (double b = b0; b <= b1 && b - b0 < 4000.0; b += stepBeats)
            {
                const float x = (float) xOf (map->posAt (b, tail));
                const bool bar = std::fmod (b, 4.0) == 0.0;
                g.setColour (juce::Colours::white.withAlpha (bar ? 0.22f : 0.08f));
                g.drawVerticalLine ((int) x, wave.getY(), wave.getBottom());
                if (bar && pxPerBeat * 4.0 > 22.0)
                {
                    g.setColour (juce::Colours::white.withAlpha (0.4f));
                    g.drawText (juce::String ((int) (b / 4.0) + 1), juce::Rectangle<float> (x + 2.0f, wave.getY(), 30.0f, 10.0f), juce::Justification::topLeft);
                }
            }
        }

        // the waveform
        g.setColour (juce::Colours::white.withAlpha (0.85f));
        for (int x = 0; x < w; ++x)
        {
            const auto s0 = (juce::int64) (viewStart + viewLen * x / w);
            const auto s1 = juce::jmax (s0 + 1, (juce::int64) (viewStart + viewLen * (x + 1) / w));
            float mn = 0.0f, mx = 0.0f;
            if (s1 - s0 >= 2 * kPeakBlock && ! peaks.empty())
            {
                for (auto b = s0 / kPeakBlock; b < juce::jmin ((juce::int64) peaks.size(), s1 / kPeakBlock + 1); ++b)
                { mn = juce::jmin (mn, peaks[(size_t) b].first); mx = juce::jmax (mx, peaks[(size_t) b].second); }
            }
            else
                for (auto i = s0; i < s1 && i < (juce::int64) total; ++i) { mn = juce::jmin (mn, data[i]); mx = juce::jmax (mx, data[i]); }
            g.drawVerticalLine (x, midY - mx * half, midY - mn * half + 1.0f);
        }

        // the transients
        if (map != nullptr)
        {
            g.setColour (juce::Colours::white.withAlpha (0.22f));
            for (const double t : map->transients)
            {
                const double x = xOf (t);
                if (x >= 0.0 && x < w) g.drawVerticalLine ((int) x, wave.getY(), wave.getBottom());
            }
        }

        // the window: dimmed outside, the loop tinted
        const float xs = (float) xOf (startPos()), xe = (float) xOf (endPos());
        g.setColour (juce::Colours::black.withAlpha (0.55f));
        if (xs > 0.0f) g.fillRect (0.0f, wave.getY(), juce::jmin ((float) w, xs), wave.getHeight());
        if (xe < (float) w) g.fillRect (juce::jmax (0.0f, xe), wave.getY(), (float) w - juce::jmax (0.0f, xe), wave.getHeight());
        const bool loop = juce::roundToInt (m->getParameter ("playback")) == SampleFoundryModule::Loop;
        if (loop)
        {
            const float la = (float) xOf (loopA()), lb = (float) xOf (loopB());
            g.setColour (juce::Colour (0xff6fe08a).withAlpha (0.13f));
            g.fillRect (juce::Rectangle<float> (la, wave.getY(), lb - la, wave.getHeight()).getIntersection (wave));
            g.setColour (juce::Colour (0xff6fe08a));
            for (float x : { la, lb })
                if (x >= -1.0f && x <= (float) w + 1.0f) g.fillRect (x - 1.0f, wave.getY(), 2.0f, wave.getHeight());
        }
        g.setColour (juce::Colours::aqua.withAlpha (0.9f));
        for (float x : { xs, xe })
            if (x >= -1.0f && x <= (float) w + 1.0f) g.fillRect (x - 1.0f, wave.getY(), 2.0f, wave.getHeight());

        // the warp markers
        const auto strip = markerStrip();
        g.setColour (juce::Colours::white.withAlpha (0.07f));
        g.fillRect (strip);
        if (map != nullptr)
        {
            g.setFont (juce::Font (juce::FontOptions (8.5f)));
            for (size_t i = 0; i < map->markers.size(); ++i)
            {
                const auto& mk = map->markers[i];
                const float x = (float) xOf (mk.pos);
                if (x < -8.0f || x > (float) w + 8.0f) continue;
                const bool held = (int) i == dragMarker;
                g.setColour (juce::Colour (held ? 0xffffffa0 : 0xfff5d33d));
                juce::Path tri;
                tri.addTriangle (x - 5.0f, strip.getY() + 1.0f, x + 5.0f, strip.getY() + 1.0f, x, strip.getBottom() - 1.0f);
                g.fillPath (tri);
                g.setColour (juce::Colour (0xfff5d33d).withAlpha (0.55f));
                g.drawVerticalLine ((int) x, wave.getY(), wave.getBottom());
                const int bar = (int) std::floor (mk.beat / 4.0) + 1;
                const double inBar = mk.beat - (bar - 1) * 4.0;
                g.setColour (juce::Colours::white.withAlpha (0.7f));
                g.drawText (juce::String (bar) + "." + juce::String (inBar + 1.0, inBar == std::floor (inBar) ? 0 : 2),
                            juce::Rectangle<float> (x + 6.0f, strip.getY(), 40.0f, strip.getHeight()), juce::Justification::centredLeft);
            }
        }
        if (! warp)
        {
            g.setColour (juce::Colours::white.withAlpha (0.35f));
            g.setFont (juce::Font (juce::FontOptions (9.0f)));
            g.drawText ("Warp off: markers and beats wait for Warp", strip.reduced (4.0f, 0.0f), juce::Justification::centredRight);
        }
        else
        {
            // (7.1.0) the Markers menu, at the strip's end (it was a button on the card)
            const auto b = markersButton();
            g.setColour (juce::Colour (0xff2a3038).withAlpha (0.95f));
            g.fillRoundedRectangle (b, 3.0f);
            g.setColour (juce::Colours::white.withAlpha (0.85f));
            g.setFont (juce::Font (juce::FontOptions (9.5f)));
            g.drawText ("Markers", b, juce::Justification::centred);
        }

        // where it plays
        const double ph = m->playhead.load (std::memory_order_relaxed);
        if (ph >= 0.0)
        {
            g.setColour (juce::Colours::white);
            g.drawVerticalLine ((int) xOf (ph), wave.getY(), wave.getBottom());
        }

        // what part is on screen
        g.setColour (juce::Colours::white.withAlpha (0.12f));
        g.fillRect (0, getHeight() - kBarH, w, kBarH);
        g.setColour (juce::Colours::aqua.withAlpha (0.55f));
        g.fillRect ((float) (viewStart / total * w), (float) (getHeight() - kBarH), juce::jmax (3.0f, (float) (viewLen / total * w)), (float) kBarH);
        g.setFont (juce::Font (juce::FontOptions (9.5f)));
        g.setColour (juce::Colours::white.withAlpha (0.5f));
        g.drawText (juce::String (tail, 2) + " BPM" + (map != nullptr ? "  " + juce::String ((int) map->transients.size()) + " hits" : juce::String()),
                    wave.reduced (4.0f, 2.0f), juce::Justification::bottomLeft);
    }

    // (7.1.0) recording: a red frame and how long the take is
    void paintOverChildren (juce::Graphics& g) override
    {
        auto* m = foundry();
        if (m == nullptr || ! m->isRecording())
            return;
        const auto r = getLocalBounds().toFloat().reduced (1.0f);
        g.setColour (juce::Colour (0xffff4b4b));
        g.drawRoundedRectangle (r, 3.0f, 2.0f);
        g.setFont (juce::Font (juce::FontOptions (11.0f, juce::Font::bold)));
        const bool blink = (juce::Time::getMillisecondCounter() / 500) % 2 == 0;
        g.drawText ((blink ? juce::String (juce::CharPointer_UTF8 ("\xe2\x97\x8f")) : juce::String (" ")) + " REC " + juce::String (m->recordedSeconds(), 1) + " s - Rec / Pause keeps it",
                    waveArea().reduced (6.0f, 4.0f), juce::Justification::topRight);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        drag = Drag::None;
        dragMarker = -1;
        pressTime = juce::Time::getMillisecondCounter();
        auto* m = foundry();
        if (m == nullptr || sample == nullptr)
            return;
        if (m->getParameter ("warp") > 0.5f && markersButton().contains (e.position))
        {
            m->uiButtonClicked ("markers");
            return;
        }
        if (markerStrip().contains (e.position) && m->getParameter ("warp") > 0.5f)
        {
            dragMarker = markerNear (e.x);
            if (dragMarker >= 0 && e.mods.isPopupMenu())
            {
                m->removeMarker (dragMarker);
                dragMarker = -1;
                refreshMap();
                return;
            }
            if (dragMarker < 0)
            {
                // a new one, on the nearest sixteenth, held to drag on
                m->addMarkerAt (juce::jlimit (1.0, total() - 1.0, sampleAt (e.x)));
                refreshMap();
                dragMarker = markerNear (e.x);
                added = true;
            }
            else
                added = false;
            drag = dragMarker >= 0 ? Drag::Marker : Drag::None;
            return;
        }
        auto near = [&] (double pos) { return std::abs (e.x - xOf (pos)) <= kGrab; };
        const bool loop = juce::roundToInt (m->getParameter ("playback")) == SampleFoundryModule::Loop;
        if (near (startPos())) drag = Drag::Start;
        else if (near (endPos())) drag = Drag::End;
        else if (loop && near (loopA())) drag = Drag::LoopA;
        else if (loop && near (loopB())) drag = Drag::LoopB;
        else { drag = Drag::Pan; panFrom = viewStart; }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        auto* m = foundry();
        if (m == nullptr || sample == nullptr)
            return;
        const double pos = juce::jlimit (0.0, total() - 1.0, sampleAt (e.x));
        const double frac = pos / juce::jmax (1.0, total() - 1.0);
        switch (drag)
        {
            case Drag::Pan:
                viewStart = panFrom - (double) e.getDistanceFromDragStartX() * viewLen / juce::jmax (1, getWidth());
                clampView(); storeView(); break;
            case Drag::Start: m->setParameter ("start", (float) frac); break;
            case Drag::End:   m->setParameter ("end", (float) frac); break;
            case Drag::LoopA: m->setParameter ("loopStart", (float) frac); break;
            case Drag::LoopB: m->setParameter ("loopEnd", (float) frac); break;
            case Drag::Marker:
                if (e.getDistanceFromDragStart() > 2) { m->moveMarker (dragMarker, pos); refreshMap(); }
                break;
            case Drag::None: break;
        }
        repaint();
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        auto* m = foundry();
        // a long press on a marker (touch has no right button) takes it away
        if (m != nullptr && drag == Drag::Marker && ! added && ! e.mouseWasDraggedSinceMouseDown()
            && juce::Time::getMillisecondCounter() - pressTime > 550)
        {
            m->removeMarker (dragMarker);
            refreshMap();
        }
        drag = Drag::None;
        dragMarker = -1;
        repaint();
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        if (sample == nullptr) return;
        const float dy = wheel.deltaY != 0.0f ? wheel.deltaY : wheel.deltaX;
        if (e.mods.isShiftDown() || std::abs (wheel.deltaX) > std::abs (wheel.deltaY))
            viewStart -= (double) dy * viewLen * 0.5;
        else
        {
            const double anchor = sampleAt (e.x);
            viewLen = juce::jlimit (juce::jmin (64.0, total()), total(), viewLen * std::pow (0.5, (double) dy * 2.0));
            viewStart = anchor - (double) e.x / juce::jmax (1, getWidth()) * viewLen;
        }
        clampView(); storeView(); repaint();
    }

    void mouseMagnify (const juce::MouseEvent& e, float scale) override
    {
        if (sample == nullptr || scale <= 0.0f) return;
        const double anchor = sampleAt (e.x);
        viewLen = juce::jlimit (juce::jmin (64.0, total()), total(), viewLen / (double) scale);
        viewStart = anchor - (double) e.x / juce::jmax (1, getWidth()) * viewLen;
        clampView(); storeView(); repaint();
    }

    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (sample == nullptr || markerStrip().contains (e.position)) return;
        viewStart = 0.0; viewLen = total();
        storeView(); repaint();
    }

private:
    static constexpr int kPeakBlock = 256, kBarH = 4, kGrab = 6, kStrip = 16;
    enum class Drag { None, Start, End, LoopA, LoopB, Pan, Marker };

    SampleFoundryModule* foundry() const { return dynamic_cast<SampleFoundryModule*> (module.get()); }
    juce::Rectangle<float> markerStrip() const { return getLocalBounds().toFloat().removeFromTop ((float) kStrip); }
    juce::Rectangle<float> markersButton() const { return markerStrip().removeFromRight (58.0f).reduced (1.0f, 1.0f); }
    juce::Rectangle<float> waveArea() const { return getLocalBounds().toFloat().withTrimmedTop ((float) kStrip).withTrimmedBottom ((float) kBarH); }
    double total() const { return sample != nullptr ? (double) sample->getNumSamples() : 1.0; }
    double frac (const char* id) const { return juce::jlimit (0.0f, 1.0f, module->getParameter (id)) * (total() - 1.0); }
    double startPos() const { return frac ("start"); }
    double endPos() const { return frac ("end"); }
    double loopA() const { return juce::jlimit (juce::jmin (startPos(), endPos()), juce::jmax (startPos(), endPos()), juce::jmin (frac ("loopStart"), frac ("loopEnd"))); }
    double loopB() const { return juce::jlimit (juce::jmin (startPos(), endPos()), juce::jmax (startPos(), endPos()), juce::jmax (frac ("loopStart"), frac ("loopEnd"))); }
    double xOf (double pos) const { return (pos - viewStart) / juce::jmax (1.0, viewLen) * getWidth(); }
    double sampleAt (int x) const { return viewStart + viewLen * x / juce::jmax (1, getWidth()); }
    void clampView() { viewLen = juce::jlimit (1.0, total(), viewLen); viewStart = juce::jlimit (0.0, juce::jmax (0.0, total() - viewLen), viewStart); }

    int markerNear (int x) const
    {
        if (map == nullptr) return -1;
        int best = -1;
        double bestD = 9.0;
        for (size_t i = 0; i < map->markers.size(); ++i)
        {
            const double d = std::abs (xOf (map->markers[i].pos) - x);
            if (d < bestD) { bestD = d; best = (int) i; }
        }
        return best;
    }

    void refreshMap()
    {
        if (auto* m = foundry()) map = m->warpMap();
        repaint();
    }

    void storeView()
    {
        auto* m = module.get();
        if (m == nullptr || sample == nullptr) return;
        const double room = total() - viewLen;
        lastZoom = (float) juce::jlimit (1.0, 1000.0, total() / juce::jmax (1.0, viewLen));
        lastPos = room > 0.5 ? (float) juce::jlimit (0.0, 1.0, viewStart / room) : 0.0f;
        m->setParameter ("viewZoom", lastZoom);
        m->setParameter ("viewPos", lastPos);
    }
    void loadView()
    {
        auto* m = module.get();
        if (m == nullptr) return;
        lastZoom = juce::jlimit (1.0f, 1000.0f, m->getParameter ("viewZoom"));
        lastPos = juce::jlimit (0.0f, 1.0f, m->getParameter ("viewPos"));
        viewLen = juce::jlimit (juce::jmin (64.0, total()), total(), total() / (double) lastZoom);
        viewStart = (double) lastPos * (total() - viewLen);
        clampView();
    }

    void rebuildPeaks()
    {
        peaks.clear();
        if (sample == nullptr) return;
        const int n = sample->getNumSamples();
        peaks.resize ((size_t) (n / kPeakBlock + 1), { 0.0f, 0.0f });
        const float* d = sample->getReadPointer (0);
        for (int i = 0; i < n; ++i)
        {
            auto& p = peaks[(size_t) (i / kPeakBlock)];
            p.first = juce::jmin (p.first, d[i]);
            p.second = juce::jmax (p.second, d[i]);
        }
    }

    void timerCallback() override
    {
        auto* m = foundry();
        if (m == nullptr) return;
        const int counter = m->getSampleChangeCounter();
        if (counter != lastCounter)
        {
            const bool first = lastCounter < 0;
            lastCounter = counter;
            double rate = 44100.0;
            sample = m->getLoadedSample (&rate);
            rebuildPeaks();
            if (first) loadView();
            else { viewStart = 0.0; viewLen = total(); storeView(); }
        }
        if (m->getParameter ("viewZoom") != lastZoom || m->getParameter ("viewPos") != lastPos)
            loadView();
        if (drag != Drag::Marker)
            map = m->warpMap();
        repaint();
    }

    juce::WeakReference<aquanode::SynthModule> module;
    std::shared_ptr<const juce::AudioBuffer<float>> sample;
    std::shared_ptr<const WarpMap> map;
    std::vector<std::pair<float, float>> peaks;
    double viewStart { 0.0 }, viewLen { 1.0 }, panFrom { 0.0 };
    Drag drag { Drag::None };
    int dragMarker { -1 }, lastCounter { -1 };
    bool added { false };
    juce::uint32 pressTime { 0 };
    float lastZoom { -1.0f }, lastPos { -1.0f };
};

std::unique_ptr<juce::Component> SampleFoundryModule::createExtraContentComponent()
{
    return std::make_unique<FoundryWaveformDisplay> (*this);
}

//==============================================================================
static ModuleDescriptor sampleFoundryDescriptor()
{
    ModuleDescriptor d;
    d.typeId = "osc.samplefoundry";
    d.displayName = "Sample Foundry";
    d.description =
        "A warping sampler: with Warp on the sample plays in time with the patch at any key. Warp markers sit in the "
        "strip above the waveform (tap: one on the nearest sixteenth; drag: the audio moves onto its beat; long-press"
        " or right-click: gone). Modes: Beats (hits kept whole), Tones and Texture (grains), Re-Pitch (tape), Complex"
        " and Enhanced (Rubber Band R3; Enhanced keeps Formants). Warp off: a plain sampler - One-Shot, Gate or Loop,"
        " Reverse, fades, Root, Transpose, Detune. Load Sample takes a file, a built-in drum or a new recording from "
        "Rec In (up to two minutes). The sample and its markers are saved with the patch.";
    d.section = ModuleSection::Oscillator;
    d.sidebarOrder = 2;
    d.searchKeywords = "sample sampler warp time stretch tempo sync beats tones texture repitch complex loop one shot reverse markers record drums";
    d.sockets = {
        modIn ("envIn", "Env In"),
        midiIn ("addMidiIn", "Add MIDI In"),
        audioIn ("recIn", "Rec In"),
        audioOut ("audioOut", "Audio Out")
    };
    auto root = makeRotary ("rootNote", "Root", 0.0f, 127.0f, 60.0f, 1, {}, false, 1.0f).noMod();
    root.textFromValue = [] (double v) { return juce::MidiMessage::getMidiNoteName (juce::roundToInt (v), true, true, 3); };
    auto warpOnly = [] (ParamSpec p, int mode) { return p.visibleWhen ("warpMode", (float) mode).alsoVisibleWhen ("warp", 1.0f); };
    // (7.1.0) four full rows: what to play and how, the key and the warp, the window and its
    // fades and view, and the warp mode's own knobs
    d.params = {
        makeRotary ("volume", "Volume", 0.0f, 1.0f, 0.8f, 0),
        makeButton ("loadSample", "Load Sample", 0, 2),
        makeButton ("record", "Rec / Pause", 0, 2),
        makeCombo ("playback", "Playback", { "One-Shot", "Gate", "Loop" }, 1, 0, 2).noMod(),
        makeCombo ("reverse", "Reverse", { "Off", "On" }, 0, 0, 2).noMod(),
        makeRotary ("voices", "Voices", 1.0f, (float) kMaxVoices, 8.0f, 0, {}, false, 1.0f).noMod(),

        root,
        makeRotary ("transpose", "Transpose", -48.0f, 48.0f, 0.0f, 1, "st", false, 1.0f),
        makeRotary ("detune", "Detune", -50.0f, 50.0f, 0.0f, 1, "ct"),
        makeRotary ("glide", "Glide", 0.0f, 1000.0f, 0.0f, 1, "ms").visibleWhen ("voices", 1.0f),
        makeCombo ("warp", "Warp", { "Off", "On" }, 0, 1, 2).noMod(),
        makeCombo ("warpMode", "Mode", { "Beats", "Tones", "Texture", "Re-Pitch", "Complex", "Enhanced" }, 0, 1, 2).noMod().visibleWhen ("warp", 1.0f),
        // (Seg. BPM: the sample's own tempo)
        makeRotary ("sampleBpm", "Seg. BPM", 20.0f, 400.0f, 120.0f, 1, {}, false, 0.01f).noMod().visibleWhen ("warp", 1.0f),

        makeRotary ("start", "Start", 0.0f, 1.0f, 0.0f, 2),
        makeRotary ("end", "End", 0.0f, 1.0f, 1.0f, 2),
        makeRotary ("loopStart", "Loop Start", 0.0f, 1.0f, 0.0f, 2).visibleWhen ("playback", 2.0f),
        makeRotary ("loopEnd", "Loop End", 0.0f, 1.0f, 1.0f, 2).visibleWhen ("playback", 2.0f),
        makeRotary ("fadeIn", "Fade In", 0.0f, 2000.0f, 0.0f, 2, "ms"),
        makeRotary ("fadeOut", "Fade Out", 1.0f, 4000.0f, 10.0f, 2, "ms", true),
        makeRotary ("loopFade", "Loop Fade", 0.0f, 500.0f, 10.0f, 2, "ms").visibleWhen ("playback", 2.0f),
        // the waveform view (touch screens have no wheel): how far in, and where
        makeRotary ("viewZoom", "Zoom", 1.0f, 1000.0f, 1.0f, 2, "x", true).noMod(),
        makeRotary ("viewPos", "View Pos", 0.0f, 1.0f, 0.0f, 2).noMod(),

        warpOnly (makeCombo ("preserve", "Preserve", { "Transients", "1/4", "1/8", "1/16", "1/32" }, 0, 3, 2).noMod(), SampleFoundryModule::Beats),
        warpOnly (makeCombo ("transLoop", "Transient Loop", { "Off", "Forward", "Back and Forth" }, 1, 3, 2).noMod(), SampleFoundryModule::Beats),
        warpOnly (makeRotary ("transEnv", "Envelope", 0.0f, 100.0f, 100.0f, 3, "%", false, 1.0f), SampleFoundryModule::Beats),
        warpOnly (makeRotary ("toneGrain", "Grain Size", 10.0f, 200.0f, 40.0f, 3, "ms", true), SampleFoundryModule::Tones),
        warpOnly (makeRotary ("texGrain", "Grain Size", 10.0f, 400.0f, 90.0f, 3, "ms", true), SampleFoundryModule::Texture),
        warpOnly (makeRotary ("flux", "Flux", 0.0f, 100.0f, 30.0f, 3, "%", false, 1.0f), SampleFoundryModule::Texture),
        warpOnly (makeRotary ("formants", "Formants", 0.0f, 100.0f, 100.0f, 3, "%", false, 1.0f), SampleFoundryModule::Enhanced)
    };
    return d;
}

AQUANODE_REGISTER_MODULE (SampleFoundryModule, sampleFoundryDescriptor)
