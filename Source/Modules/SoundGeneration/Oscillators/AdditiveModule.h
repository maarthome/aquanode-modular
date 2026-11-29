#pragma once

#include "../../Core/ModuleCore.h"
#include <array>

// Additive - build a tone by drawing its harmonics directly, one bar per
// partial. Where a subtractive voice starts rich and carves away, this starts
// silent and adds: whatever you draw IS the spectrum.
//
// The Partials chooser (16/32/64, 7.0.4: 128/256 too) swaps between separate
// sets of bars. Switching never wipes anything - each set keeps its own values
// and is still there when you come back - and only the visible set is sounding.
//
// On top of the drawn shape:
//   Tilt     - a spectral slope in dB per octave (-6 is roughly a sawtooth)
//   Odd/Even - 0% leaves only odd partials (hollow, clarinet-like), 100% only
//              even, 50% both
//   Stretch  - pushes the partials off the harmonic series, so the tone stops
//              being a "note" and turns bell- or gong-like
//
// (7.0.4) Lock to Scale pulls every partial to the nearest note of a scale (by
// Lock Amount), so even the most inharmonic spectrum stays in key; (7.1.0) Lock To
// a chord (Major, 6/9, m11 ... on Root) keeps only the chord's notes, in any octave,
// so whatever key plays it sounds that chord. Engine
// Enhanced moves the partials around, as a spectral synth does:
// a spectral filter (low / high / band pass, peak, notch, comb, vowel formants)
// shaping them by their frequency, Shift (Hz added to every partial), Spread
// (neighbours pulled apart), Drift (each partial wandering on its own), Width
// (partials across the stereo field), and Move - drawn per partial, how far it
// sits off its place. Generate makes a sound of a kind (a new one each time).
// Classic with 16/32/64 partials and no Lock is the engine it always was, to
// the sample; the rest runs a bank of sine rotators, updated every 32 samples.
//
// Cost note: many partials on many voices is real work. The Voices knob is the
// throttle, which is why this one defaults to 8 rather than the full pool.
// Inputs: 0 = Env In, 1 = Add Midi In. Output: 0 = Audio Out.
class AdditiveModule : public aquanode::SynthModule
{
public:
    static constexpr int kMaxPartials = 256;
    static constexpr int kClassicMaxPartials = 64;
    static constexpr int kNumModes = 5;
    static constexpr int kFirstPartialParam = 7;   // index of "a16_0"
    static constexpr int kFirstNewParam = kFirstPartialParam + 16 + 32 + 64 + 1;   // after the bars and the trim

    enum ParamIndex { pVolume = 0, pPartials, pTilt, pOddEven, pStretch, pVoices, pGlide };
    // (7.0.4) appended after the bars and the output trim
    enum NewParam { pEngine = kFirstNewParam, pLockScale, pLockRoot, pLockAmount,
                    pFilterType, pCutoff, pReso, pVowel, pShift, pSpread, pDrift, pDriftRate, pWidth,
                    pDrawMode, pGenerate };
    enum FilterType { fOff = 0, fLowPass, fHighPass, fBandPass, fPeak, fNotch, fComb, fFormant };

    static int partialCount (int mode) { return 16 << juce::jlimit (0, kNumModes - 1, mode); }
    static int partialParamBase (int mode)
    {
        return mode == 0 ? kFirstPartialParam
             : mode == 1 ? kFirstPartialParam + 16
                         : kFirstPartialParam + 16 + 32;
    }
    static juce::String partialParamId (int mode, int index)
    {
        return "a" + juce::String (partialCount (mode)) + "_" + juce::String (index);
    }
    // a decaying series: sounds like a sawtooth straight away
    static float defaultPartial (int index) { return 1.0f / (float) (index + 1); }

    AdditiveModule();

    aquanode::VoiceMode voiceMode() const override { return aquanode::VoiceMode::PerVoice; }

    void prepare (double sr) override { SynthModule::prepare (sr); reset(); }

    void reset() override
    {
        for (int v = 0; v < aquanode::kMaxVoices; ++v)
            voiceReset (v);
    }

    void voiceReset (int v) override
    {
        pool.resetVoice (v);
        glide.resetVoice (v);
        gate.resetVoice (v);
        for (int p = 0; p < kClassicMaxPartials; ++p)
            phase[v][p] = 0.0;
        bank[v].restart();
    }

    void voiceNoteOn (int v, int note, bool retrigger) override
    {
        pool.noteOn (v, voiceLimit());
        glide.noteOn (v, (float) note, isMonoVoice());
        gate.noteOn (v);
        if (! retrigger)
        {
            for (int p = 0; p < kClassicMaxPartials; ++p)
                phase[v][p] = 0.0;
            bank[v].restart();
        }
    }

    void voiceNoteOff (int v) override
    {
        pool.noteOff (v, voiceLimit());
        gate.noteOff (v);
    }

    void voiceVelocity (int v, float velocity01) override { gate.setVelocity (v, velocity01); }
    double voiceTailSeconds() const override { return 0.02; }

    void processVoiceSample (int v, const aquanode::StereoFrame* inputs,
                             aquanode::StereoFrame* outputs) override;
    void renderVoice (int v, const aquanode::StereoFrame* inputs,
                      aquanode::StereoFrame* outputs);

    std::unique_ptr<juce::Component> createExtraContentComponent() override;
    int extraContentHeight() const override { return 96; }
    void uiButtonClicked (const juce::String& paramId) override;

    juce::String saveCustomState() const override;
    void loadCustomState (const juce::String& state) override;

    int currentMode() const { return juce::jlimit (0, kNumModes - 1, (int) getParameter ("partials")); }
    bool isEnhanced() const { return getParameter ("engine") > 0.5f; }

    // a bar's level (a parameter up to 64 partials, the module's own above) and its Move
    // (-1 .. 1: up to a harmonic down .. up, Enhanced)
    float level (int mode, int index) const;
    void setLevel (int mode, int index, float value);
    float move (int mode, int index) const;
    void setMove (int mode, int index, float value);

    // used by the display's double-click: the levels (or, drawing Move, the moves) back
    void resetPartials();

    // (7.0.4) where each partial sits and how loud, for a fundamental f0 (drift: the
    // partials' wandering now, -1 .. 1, or nullptr): the engine's and the display's
    // (live: the knobs with what is cabled into them - the audio thread; else as set)
    struct Partial { double freq; float amp, pan; };
    int layoutPartials (double f0, const float* drift, Partial* out, bool live) const;

    std::atomic<float> lastNote { 48.0f };   // the last note played (the display's strip shows it)

    // Generate: a sound of a kind (0 .. numStyles - 1; the last: anything)
    static juce::StringArray styleNames();
    void generate (int style, juce::uint32 seed);

private:
    // the rotator bank of one voice (Enhanced, Lock, 128 / 256 partials)
    struct Bank
    {
        alignas (16) float c[kMaxPartials] {}, s[kMaxPartials] {}, cr[kMaxPartials] {}, sr[kMaxPartials] {};
        alignas (16) float amp[kMaxPartials] {}, ampStep[kMaxPartials] {}, gl[kMaxPartials] {}, gr[kMaxPartials] {};
        float driftPhase[kMaxPartials] {};
        float inv { 0.0f }, invStep { 0.0f };
        int count { 0 }, untilUpdate { 0 };
        bool fresh { true };
        void restart()
        {
            for (int i = 0; i < kMaxPartials; ++i) { c[i] = 1.0f; s[i] = 0.0f; amp[i] = ampStep[i] = 0.0f; }
            inv = invStep = 0.0f;
            untilUpdate = 0;
            fresh = true;
        }
    };
    void renderClassic (int v, const aquanode::StereoFrame* inputs, aquanode::StereoFrame* outputs);
    void renderBank (int v, const aquanode::StereoFrame* inputs, aquanode::StereoFrame* outputs);
    void updateBank (int v, double f0);
    void stateChanged();

    aquanode::ModuleVoicePool pool;
    aquanode::ModuleGlide glide;
    aquanode::ModuleVoiceGate gate;
    double phase [aquanode::kMaxVoices][kClassicMaxPartials] {};
    std::array<Bank, aquanode::kMaxVoices> bank;

    // the bars above 64 partials, and every mode's moves (atomics: drawn on the message
    // thread, read on the audio thread)
    std::array<std::atomic<float>, 128> levels128;
    std::array<std::atomic<float>, 256> levels256;
    std::array<std::atomic<float>, 16 + 32 + 64 + 128 + 256> moves;
    static int moveBase (int mode) { int b = 0; for (int m = 0; m < mode; ++m) b += partialCount (m); return b; }
    juce::String savedText;
};
