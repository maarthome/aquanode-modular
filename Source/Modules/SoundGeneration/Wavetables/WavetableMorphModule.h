#pragma once
//==============================================================================
// Wavetable Morph (7.0.3) - two wavetables in (A and B: a file, one of the
// built-in tables, or a new one from a generator), one made of them out: Blend
// says how - a crossfade, their spectra, a log (formant-friendly) blend, A's
// harmonics through B's spectral envelope (cepstral), the strongest partials
// travelling from where they sit in A to where they sit in B (the Camel Audio
// Cameleon 5000 way, partials with their phases), A minus B, and more. Morph is
// how far towards B; Across runs the morph across the table instead (the first
// frame A, the last B: then Position scans the morph, and a cable onto Position
// moves it). Listen plays the result, A or B. The result can be saved as a WAV,
// or sent to a Wavetable, a Filter Table EQ, another Wavetable Morph (as its A
// or B) or a plugin that takes tables (Vita, Massif, AlphaBeta, PhizmOsc).
//
// The tables are made on the message thread's side (a worker, then handed over);
// the audio thread only reads them - band-limited per note (each frame is kept as
// copies with fewer and fewer harmonics) while CPU > Anti-alias is on.
// Inputs: 0 = FM In, 1 = Env In, 2 = Add Midi In. Output: 0 = Audio Out.
//==============================================================================
#include "../../Core/ModuleCore.h"
#include <memory>
#include <vector>

class AquanodeModularAudioProcessor;

namespace aquanode::tablemorph
{
    constexpr int kFrame = 2048;          // every table's frames are this long
    constexpr int kMaxFrames = 256;
    enum Mode { Crossfade = 0, Spectral, LogSpectral, Cepstral, Partial, Difference, SpectralDifference,
                Ring, SpectralMax, SpectralMin, OddEven, kNumModes };
    const juce::StringArray& modeNames();

    // A and B (frames of kFrame end to end) made into one: as many frames as the longer of the two,
    // frame k Morph of the way to B - or, with Across, between Morph and k / (frames - 1). DC taken
    // out, the whole table brought to a peak of 0.95 (its frames keep their levels between them)
    std::vector<float> morph (const std::vector<float>& a, const std::vector<float>& b, int mode, float morph01, float across01);

    // audio cut into frames of frameSize, each brought to kFrame samples (at most kMaxFrames)
    std::vector<float> framesFrom (const juce::AudioBuffer<float>& audio, int frameSize);

    // a table for playing: each frame with band-limited copies (level L: harmonics up to 1023 >> L)
    struct Playable
    {
        static constexpr int kLevels = 10;
        int numFrames { 0 };
        std::vector<float> data[kLevels];          // frame f of level L at f * sizeOf (L)
        static int sizeOf (int level) { return juce::jmax (64, kFrame >> level); }
        static int harmonicsOf (int level) { return juce::jmax (1, 1023 >> level); }
        const float* frame (int level, int f) const { return data[level].data() + (size_t) f * (size_t) sizeOf (level); }
    };
    std::shared_ptr<const Playable> playable (const std::vector<float>& frames);
}

class WavetableMorphModule final : public aquanode::SynthModule, private juce::Timer
{
public:
    enum ParamIndex { pVolume = 0, pPosition, pMorph, pAcross, pMode, pListen, pFrameSize, pVoices, pGlide,
                      pLoadA, pBuiltInA, pLoadB, pBuiltInB, pSave, pSendTo };
    enum Listen { lResult = 0, lA, lB };
    static aquanode::ModuleDescriptor descriptor();

    WavetableMorphModule();
    ~WavetableMorphModule() override;

    // the patch it is in (Send to lists its modules), set when it joins one (attachModuleHooks)
    void attachTo (AquanodeModularAudioProcessor* p) { patch = p; }

    //=== the sources and the result (message thread) ===========================
    struct Source
    {
        std::shared_ptr<const std::vector<float>> frames;   // kFrame each; nullptr: none
        juce::String name;
        int group { -1 }, index { 0 };                      // a built-in one (group >= 0): rebuilt from these
        juce::uint32 seed { 0 };
    };
    void setBuiltIn (int slot, int group, int index, juce::uint32 seed);
    void setFrames (int slot, std::vector<float> frames, const juce::String& name);   // a file, or one sent here
    const Source& source (int slot) const { return slot == 0 ? srcA : srcB; }
    std::shared_ptr<const std::vector<float>> result() const { return made; }
    int framesShown() const;                 // of what Listen plays
    juce::String shownName() const;
    void rebuildNow();                       // the result made at once (a load, tests)
    bool isBuilding() const { return building; }

    // Send to: the places in the patch the result can go, and sending it there
    struct Target { juce::String label; int moduleId { -1 }; int slot { 0 }; };   // slot: A / B of a Wavetable Morph
    std::vector<Target> sendTargets() const;
    juce::String sendTo (const Target&);     // empty when it worked
    juce::MemoryBlock resultAsWav() const;

    //=== SynthModule ===========================================================
    aquanode::VoiceMode voiceMode() const override { return aquanode::VoiceMode::PerVoice; }
    void prepare (double sr) override { SynthModule::prepare (sr); reset(); }
    void reset() override { for (int v = 0; v < aquanode::kMaxVoices; ++v) voiceReset (v); }
    void voiceReset (int v) override { pool.resetVoice (v); glide.resetVoice (v); gate.resetVoice (v); phase[v] = 0.0; }
    void blockStart() override;
    void voiceNoteOn (int v, int note, bool retrigger) override
    {
        pool.noteOn (v, voiceLimit());
        glide.noteOn (v, (float) note, isMonoVoice());
        gate.noteOn (v);
        if (! retrigger) phase[v] = 0.0;
    }
    void voiceNoteOff (int v) override { pool.noteOff (v, voiceLimit()); gate.noteOff (v); }
    void voiceVelocity (int v, float velocity01) override { gate.setVelocity (v, velocity01); }
    double voiceTailSeconds() const override { return 0.02; }
    void processVoiceSample (int v, const aquanode::StereoFrame* inputs, aquanode::StereoFrame* outputs) override;
    void uiButtonClicked (const juce::String& paramId) override;

    juce::String saveCustomState() const override { return savedText; }
    void loadCustomState (const juce::String& state) override;

    std::unique_ptr<juce::Component> createExtraContentComponent() override;
    int extraContentHeight() const override { return 96; }
    float getUiPosition() const { return uiPosition.load (std::memory_order_relaxed); }

private:
    void timerCallback() override;
    void requestBuild();                     // the result again (after the worker, if one is busy)
    void install (std::shared_ptr<const std::vector<float>> result, std::shared_ptr<const aquanode::tablemorph::Playable> a,
                  std::shared_ptr<const aquanode::tablemorph::Playable> b, std::shared_ptr<const aquanode::tablemorph::Playable> r);
    void choosePlaying();                    // what Listen says, to the audio thread
    void retire (const std::shared_ptr<const aquanode::tablemorph::Playable>&);
    void stateChanged();                     // the saved text again
    void loadFile (int slot);
    void showBuiltInMenu (int slot);
    void saveResult();
    void showSendMenu();
    float readFrame (const aquanode::tablemorph::Playable&, int level, int frame, double phase01) const;

    AquanodeModularAudioProcessor* patch { nullptr };
    Source srcA, srcB;
    std::shared_ptr<const std::vector<float>> made;
    std::shared_ptr<const aquanode::tablemorph::Playable> playA, playB, playR;
    std::shared_ptr<const std::vector<float>> builtA, builtB;   // what playA / playB were made from
    juce::String savedText;
    bool needsDefaults { true }, building { false };
    int wanted { 0 }, builtFor { 0 };
    std::unique_ptr<juce::FileChooser> chooser;

    // the audio thread's table: swapped in at a block's start
    juce::SpinLock swapLock;
    std::shared_ptr<const aquanode::tablemorph::Playable> pending, playing;
    bool pendingSwap { false };
    std::vector<std::shared_ptr<const aquanode::tablemorph::Playable>> retired;   // freed here, not there

    aquanode::ModuleVoicePool pool;
    aquanode::ModuleGlide glide;
    aquanode::ModuleVoiceGate gate;
    double phase [aquanode::kMaxVoices] {};
    std::atomic<float> uiPosition { 0.0f };
    bool uiVoiceShown { false };
    float seenMorph { -1.0f }, seenAcross { -1.0f };   // (the timer notices a knob moved)
    int seenMode { -1 }, seenListen { -1 };
};
