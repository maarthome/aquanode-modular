#pragma once

#include "../../Core/ModuleCore.h"

// Wavetable - load any audio file and it is read as a stack of single-cycle
// frames laid end to end. Position scans through those frames and crossfades
// between neighbours, so sweeping it morphs the timbre continuously without
// touching the pitch. That morph is the thing the Oscillator's Sample mode
// cannot do: it only ever reads the first cycle.
//
// Frame Size must match how the file was made (2048 is the near-universal
// convention for wavetable files). Warp bends the
// read phase inside each frame - a cheap formant/pulse-width-ish twist.
// A cable onto Position is the first thing to reach for: an ADSR or LFO there
// is what makes a wavetable patch move.
// Inputs: 0 = FM In, 1 = Env In, 2 = Add Midi In (Position moves by a cable onto its knob).
// Output: 0 = Audio Out.
class WavetableModule : public aquanode::SynthModule
{
public:
    enum ParamIndex { pVolume = 0, pFrameSize, pPosition, pWarp, pVoices, pGlide, pLoadSample };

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
        phase[v] = 0.0;
    }

    void blockStart() override;

    void voiceNoteOn (int v, int note, bool retrigger) override
    {
        pool.noteOn (v, voiceLimit());
        glide.noteOn (v, (float) note, isMonoVoice());
        gate.noteOn (v);
        if (! retrigger)
            phase[v] = 0.0;
    }

    void voiceNoteOff (int v) override
    {
        pool.noteOff (v, voiceLimit());
        gate.noteOff (v);
    }

    void voiceVelocity (int v, float velocity01) override { gate.setVelocity (v, velocity01); }
    double voiceTailSeconds() const override { return 0.02; }

    bool usesLoadedSample() const override { return true; }
    void uiButtonClicked (const juce::String& paramId) override
    {
        if (paramId == "loadSample")
        {
            { const juce::SpinLock::ScopedLockType sl (nameLock); builtInName = {}; }   // (a file: its own name)
            openSampleChooser();
        }
        else if (paramId == "builtIn")
            showBuiltInMenu();
    }
    // (6.9.15) a built-in table (Vita's set, Massif's, or one generated - Massif's recipes, Vita's
    // own, Phizmo's): its 2048-sample frames become the table, saved with the patch like a file
    void loadBuiltIn (int group, int index, uint32_t seed);
    // (7.0.3) frames of 2048 samples handed over (the Wavetable Morph's Send to), saved the same way
    void loadFrames (const std::vector<float>& frames, const juce::String& name);
    std::unique_ptr<juce::Component> createExtraContentComponent() override;
    int extraContentHeight() const override { return 56; }
    float getUiPosition() const { return uiPosition.load (std::memory_order_relaxed); }
    juce::String tableName() const { const juce::SpinLock::ScopedLockType sl (nameLock); return builtInName; }
    void loadCustomState (const juce::String& s) override { const juce::SpinLock::ScopedLockType sl (nameLock); builtInName = s; }
    juce::String saveCustomState() const override { return tableName(); }

    void processVoiceSample (int v, const aquanode::StereoFrame* inputs,
                             aquanode::StereoFrame* outputs) override;
    void renderVoice (int v, const aquanode::StereoFrame* inputs,
                      aquanode::StereoFrame* outputs);

private:
    void showBuiltInMenu();
    std::atomic<float> uiPosition { 0.0f };
    bool uiVoiceShown { false };
    juce::String builtInName;
    mutable juce::SpinLock nameLock;
    float readFrame (int frame, double phase01) const;

    aquanode::ModuleVoicePool pool;
    aquanode::ModuleGlide glide;
    aquanode::ModuleVoiceGate gate;
    double phase [aquanode::kMaxVoices] {};

    // latched once per block so the audio thread never races the loader
    std::shared_ptr<const juce::AudioBuffer<float>> latchedSample;
    const float* tableData { nullptr };
    int tableLen { 0 };
};
