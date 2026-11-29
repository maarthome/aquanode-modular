#pragma once
//==============================================================================
// State Morph (7.0.3) - one knob from a stored state of the whole patch (A) to
// another (B): Store A, change the sound, Store B, then Morph moves every knob
// that differs between them (Engine/StateMorph.h says how each kind moves). Morph
// takes knob cables, so an LFO or an envelope can travel between the two sounds;
// Morph Out sends where it is (0..1). The two states are saved with the patch.
//
// The audio thread only reads Morph (with what is cabled into it); the knobs are
// moved on the message thread, 30 times a second, and only when Morph has moved -
// a knob turned by hand afterwards stays where it was put until Morph moves again.
//==============================================================================
#include "../../Core/ModuleCore.h"
#include "../../../Engine/StateMorph.h"

class StateMorphModule final : public aquanode::SynthModule, private juce::Timer
{
public:
    enum P { pMorph };
    static aquanode::ModuleDescriptor descriptor();

    StateMorphModule() = default;
    ~StateMorphModule() override { stopTimer(); }

    // the patch it morphs, set when it joins one (attachModuleHooks)
    void attachTo (AquanodeModularAudioProcessor* p);

    void store (bool b);          // the patch as it is now becomes A (false) or B (true)
    void recall (bool b);         // the patch to A or B (Morph with it)
    bool has (bool b) const { return b ? hasB : hasA; }
    int differingKnobs() const;   // how many knobs Morph moves
    // the knobs it moves (the undo history does not take them as edits while a cable plays Morph)
    const std::map<int, std::set<juce::String>>& drivenKnobs() const { return driven; }

    aquanode::VoiceMode voiceMode() const override { return aquanode::VoiceMode::Global; }
    void processSample (const aquanode::StereoFrame*, aquanode::StereoFrame* outputs) override;

    juce::String saveCustomState() const override { return savedText; }
    void loadCustomState (const juce::String& state) override;

    std::unique_ptr<juce::Component> createExtraContentComponent() override;
    int extraContentHeight() const override { return 90; }

    float shownPosition() const;   // 0..1, with what is cabled in
    // false between its Morph knob moving and the knobs it moves following (a 30th of a second):
    // the undo history waits, so the two are one step
    bool isSettled() const;

    // bumped when it moved other modules' knobs (its card has the patch's cards follow);
    // crossedMiddle: a choice may have switched (their layouts follow too)
    std::atomic<juce::uint32> movedSerial { 0 };
    std::atomic<bool> crossedMiddle { false };

private:
    void timerCallback() override;
    void stateChanged();           // the saved text and the knobs it moves, again

    AquanodeModularAudioProcessor* patch { nullptr };
    aquanode::statemorph::State a, b;
    bool hasA { false }, hasB { false };
    std::map<int, std::set<juce::String>> driven;
    juce::String savedText;

    std::atomic<float> live { 0.0f };
    std::atomic<juce::uint32> samplesRun { 0 };
    juce::uint32 samplesSeen { 0 };
    float applied { -1.0f };
    float appliedBase { -1.0f };   // the knob (not what is cabled into it) when it last moved them
    bool primed { false };         // the first look after a load or a join only notes where Morph is
};
