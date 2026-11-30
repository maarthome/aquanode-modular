#pragma once

#include "../../Core/ModuleCore.h"
#include "../../Shared/GrainStretch.h"

//==============================================================================
// Sample Foundry (7.0.4) - a warping sampler: a sample played from the keys,
// and with Warp on, in time with the patch, at any key.
//
// Warp maps the sample onto beats: the sample's own tempo (Seg. BPM, found
// when it loads) and the warp markers you set (each pins a place in the sample
// to a beat, the audio in between stretched to fit). The sample then plays at
// the patch's tempo, its pitch from the keys, the time from the beats - one of
// six ways:
//   Beats       the hits kept whole: each piece between transients (or on a
//               grid, Preserve) starts on its own beat at its own speed;
//               Transient Loop fills the gaps when it is slower, Envelope fades
//               each piece
//   Tones       grains, for things with a clear pitch (Grain Size)
//   Texture     grains with Flux (each starting a little off), for pads, noise
//   Re-Pitch    the tape kind: speed and pitch together (the keys too)
//   Complex     the Rubber Band Library's R3 engine (its short window), for
//               whole mixes - heavy: four voices at a time, the others Tones
//   Enhanced    R3 at its finest, with Formants (how far a voice keeps its
//               colour at another key) - heavier still
// Warp off: the plain sampler, speed and pitch from the keys.
//
// Playback One-Shot (the whole window, whatever the key does), Gate (while the
// key is held) or Loop (Loop Start .. Loop End while held, Loop Fade across
// the seam); Reverse; Fade In / Fade Out; Root (the key that plays it as it
// is), Transpose, Detune. Start / End / Loop Start / Loop End and the warp
// markers are dragged in the waveform; the transients it found are drawn
// there too. Saved with the patch: the sample, its markers.
//
// Load Sample: a file, a built-in drum (one of the kits Cove Groove and the Drum
// Pads play, or - 7.1.5 - a Break Kit slice or a Tabla Kit stroke; a One-Shot), or a fresh recording. Rec / Pause records what comes
// into Rec In (notes or not) and pauses; each pause makes the take so far the
// sample, and recording again goes on from where it paused.
//
// PerVoice. Inputs: 0 = Env In (Mod), 1 = Add MIDI In, 2 = Rec In (heard outside
// the voices). Output: 0 = Audio Out.
//==============================================================================
namespace aquanode::foundry
{
    // a place in the sample (its own samples) and the beat it plays on
    struct WarpMarker { double pos; double beat; };

    // what the message thread found and set, read by the audio thread as a whole
    struct WarpMap
    {
        std::vector<double> transients;     // sample positions, rising
        std::vector<WarpMarker> markers;    // rising in both (an anchor at 0 / beat 0 is always there)
        double rate { 44100.0 };            // the sample's own rate

        // the beat at a sample position, and back (tailBpm: the tempo after the last marker)
        double beatAt (double pos, double tailBpm) const;
        double posAt (double beat, double tailBpm, double* slope = nullptr) const;   // slope: samples per beat there
    };
}

class SampleFoundryModule : public aquanode::SynthModule, private juce::Timer
{
public:
    // (7.1.0) in the order the card lays them out: four full rows rather than seven half-empty ones
    // (the Markers menu moved into the waveform's marker strip)
    enum ParamIndex { pVolume = 0, pLoadSample, pRecord, pPlayback, pReverse, pVoices,
                      pRoot, pTranspose, pDetune, pGlide, pWarp, pWarpMode, pSampleBpm,
                      pStart, pEnd, pLoopStart, pLoopEnd, pFadeIn, pFadeOut, pLoopFade, pViewZoom, pViewPos,
                      pPreserve, pTransLoop, pTransEnv, pToneGrain, pTexGrain, pFlux, pFormants };
    enum Playback { OneShot = 0, Gate, Loop };
    enum WarpMode { Beats = 0, Tones, Texture, RePitch, Complex, Enhanced };
    static constexpr int kComplexVoices = 4;
    static constexpr double kMaxRecordSeconds = 120.0;

    SampleFoundryModule();
    ~SampleFoundryModule() override;

    aquanode::VoiceMode voiceMode() const override { return aquanode::VoiceMode::PerVoice; }
    void prepare (double sr) override;
    void reset() override;
    void blockStart() override;
    void processVoiceSample (int voice, const aquanode::StereoFrame* inputs, aquanode::StereoFrame* outputs) override;
    void voiceNoteOn (int voice, int note, bool retrigger) override;
    void voiceVelocity (int voice, float velocity01) override { voices[(size_t) voice].vel = velocity01; }
    void voiceNoteOff (int voice) override;
    void voiceReset (int voice) override;
    double voiceTailSeconds() const override;

    bool usesLoadedSample() const override { return true; }
    // (7.1.0) Rec In, heard outside the voices (notes or not)
    int globalTapInput() const override { return 2; }
    void globalTapSample (const aquanode::StereoFrame& frame) override;
    void restoreSavedAudio (std::shared_ptr<juce::AudioBuffer<float>> audio, double rate) override;
    void uiButtonClicked (const juce::String& paramId) override;
    juce::String saveCustomState() const override;
    void loadCustomState (const juce::String& state) override;
    std::unique_ptr<juce::Component> createExtraContentComponent() override;
    int extraContentHeight() const override { return 132; }

   #if JUCE_ANDROID
    double maxSampleSeconds() const override { return 600.0; }
   #else
    double maxSampleSeconds() const override { return 1200.0; }
   #endif

    //=== the warp map (message thread) ==========================================
    std::shared_ptr<const aquanode::foundry::WarpMap> warpMap() const;
    // the transients again, and (fresh: a new sample) its tempo and no markers
    void analyseNow (bool fresh);
    void addMarkerAt (double pos);               // on the nearest 1/16 there
    void moveMarker (int index, double pos);     // its beat stays: the audio there moves to it
    void removeMarker (int index);
    void markersFromTransients();
    void clearMarkers();
    // the Complex engines, made when they are wanted (message thread; prepare does it too)
    void ensureComplexEngines();
    bool complexReady (int mode) const;
    // how many voices play through an engine of theirs now (it has caught up with them)
    int complexVoicesPlaying() const;

    // (7.1.0) more to load: a built-in drum (rendered from the kits of Cove Groove and the Drum
    // Pads, played as a One-Shot), or a take from Rec In - Rec / Pause records and pauses, and
    // each pause makes the take so far the sample (recording again goes on from there)
    static const juce::StringArray& drumKitNames();
    void loadBuiltInDrum (int presetIndex);   // an index into physdrums::allPresets()
    void loadResynthDrum (int bank, int index);   // (7.1.5) bank 0 / 1 the Break Kit's, 2 the tabla's: an index of ResynthDrums.h's
    void toggleRecording();
    void newRecording();                       // the next Rec starts a fresh take
    bool isRecording() const { return recording.load (std::memory_order_relaxed); }
    double recordedSeconds() const;
    bool hasTake() const { return takeCounter >= 0 && takeCounter == getSampleChangeCounter(); }

    static std::vector<double> detectTransients (const juce::AudioBuffer<float>& audio, double rate);
    static double detectTempo (int numSamples, double rate, const std::vector<double>& transients);

    // where the last voice that started is (sample position, -1: none) - the waveform shows it
    std::atomic<double> playhead { -1.0 };

private:
    struct Voice
    {
        bool active = false, gate = false, finished = false, releasing = false, needsStart = false;
        float vel = 1.0f, gateLvl = 0.0f, release = 1.0f;
        int dir = 1;
        double beat = 0.0, pos = 0.0, age = 0.0;
        // Beats
        int seg = -1, segDir = 1;
        double segHead = 0.0, segA = 0.0, segB = 0.0, segAge = 0.0, segOutLen = 1.0;
        bool segStopped = false;
        double oldHead = 0.0; int oldDir = 1; float oldFade = 1.0f, oldGain = 0.0f;
        // Tones, Texture (and Complex, until its engine is ready)
        aquanode::GrainStretch grains;
        // Complex
        int slot = -1;
    };

    struct Window { double start, end, loopA, loopB; bool looping; };
    Window windowNow (int total) const;
    void renderVoice (int v, const aquanode::StereoFrame* inputs, aquanode::StereoFrame* outputs);
    void readAt (double pos, float& l, float& r) const;
    void readLooped (double pos, int dir, const Window& w, double fade, float& l, float& r) const;
    float beatsSegment (Voice& vc, const Window& w, double pitchRate, double timeRate, float& l, float& r);
    bool renderComplex (Voice& vc, const Window& w, double timeRate, double beatStep, double pitch,
                        double keyRatio, float& l, float& r, float& weight);
    void startComplex (int v, Voice& vc);
    void releaseComplex (Voice& vc);
    void publish (std::shared_ptr<aquanode::foundry::WarpMap> map);
    void stateChanged();
    void timerCallback() override;

    aquanode::ModuleVoicePool pool;
    aquanode::ModuleGlide glide;
    std::array<Voice, aquanode::kMaxVoices> voices;
    int lastStarted { -1 };

    std::shared_ptr<const juce::AudioBuffer<float>> latchedSample;
    double latchedRate { 44100.0 };
    std::shared_ptr<const aquanode::foundry::WarpMap> latchedMap;
    std::atomic<double> windowSeconds { 0.0 };

    juce::SpinLock mapLock;
    std::shared_ptr<const aquanode::foundry::WarpMap> map;
    juce::String savedText;
    int seenCounter { -1 };

    struct ComplexEngines;
    std::unique_ptr<ComplexEngines> complex;

    // recording (the audio thread writes; Rec / Pause starts and pauses)
    std::vector<float> recL, recR;
    std::atomic<bool> recording { false }, takeReady { false };
    std::atomic<int> recCount { 0 };
    double recRate { 48000.0 };
    int takeCounter { -1 };           // the sample counter when the take became the sample
    void finishRecording();
};
