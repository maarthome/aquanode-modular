#pragma once

#include <JuceHeader.h>
#include <vector>
#include <random>
#include <array>
#include <atomic>

//==============================================================================
struct SlicePoint
{
    int samplePosition = 0;
    float amplitude = 0.0f;
    bool active = true;
    
    SlicePoint() = default;
    SlicePoint(int pos, float amp) : samplePosition(pos), amplitude(amp) {}
};

//==============================================================================
struct Voice
{
    bool isActive = false;
    int sliceIndex = -1;
    double currentSample = 0.0;  // (in the file's samples; Aquanode 7.0.2: double, exact deep into long files)
    int sliceStart = 0;
    int sliceEnd = 0;
    float velocity = 1.0f;
    bool playingReverse = false;
    // (Aquanode 7.0.4) One Slice, Chromatic: the note's pitch against the root, and whether the
    // slice keeps its length at it (two grains) or plays faster / slower (resampled)
    double pitchRatio = 1.0;
    bool keepLength = false;
    ::aquanode::GrainStretch grains;
    
    void reset()
    {
        isActive = false;
        currentSample = 0.0;
        sliceIndex = -1;
        playingReverse = false;
        pitchRatio = 1.0;
        keepLength = false;
    }
};

//==============================================================================
class SlicerAudioProcessor : public juce::AudioProcessor
{
public:
    SlicerAudioProcessor();
    ~SlicerAudioProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;

#ifndef JucePlugin_PreferredChannelConfigurations
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
#endif

    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override;

    const juce::String getName() const override;

    bool acceptsMidi() const override;
    bool producesMidi() const override;
    bool isMidiEffect() const override;
    double getTailLengthSeconds() const override;

    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram(int index) override;
    const juce::String getProgramName(int index) override;
    void changeProgramName(int index, const juce::String& newName) override;

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    // Sample management
    void loadSample(const juce::File& file);
    void loadSample(const void* data, size_t dataSize);
    juce::AudioBuffer<float>& getSampleBuffer() { return sampleBuffer; }
    double getLoadedSampleRate() const { return loadedSampleRate; }
    juce::String getLoadedSamplePath() const { return lastLoadedSamplePath; }

    // Replaces the sample (and re-slices it) safely while audio runs. Used by
    // the loaders, and by hosts that keep the audio themselves (Aquanode
    // Modular embeds it in its patches).
    void setSample(juce::AudioBuffer<float>&& audio, double sourceRate, const juce::String& path = {});

    // the slices as text, for saving and restoring edited slices
    juce::String slicesToString() const;
    void restoreSlices(const juce::String& text);
    bool hasSample() const { return sampleBuffer.getNumSamples() > 0; }

    // Slice management
    // regionOnly (7.1.7): the slices outside the region's bars are kept (Re-Analyze), else all are found anew (a new sample)
    void analyzeAndSlice(bool regionOnly = false);
    const std::vector<SlicePoint>& getSlicePoints() const { return slicePoints; }
    void setSlicePosition(int index, int newPosition);
    void removeSlice(int index);
    void addSliceAtPosition(int samplePosition);
    
    // Apply slice end mode adjustments to slice positions
    void applySliceEndMode();
    
    // Calculate the actual end position for a slice (used only for Mode 1)
    int calculateSliceEnd(int sliceIndex) const;
    
    // Parameter access
    juce::AudioProcessorValueTreeState& getValueTreeState() { return parameters; }
    
    // Get region bounds in samples
    int getRegionStart() const;
    int getRegionEnd() const;
    
    // Export slices to disc
    bool exportSlicesToDisc(const juce::File& outputFolder);
    int getLastExportCount() const { return lastExportCount; }   // (7.1.2) the files the last export wrote
    
    // Check if a slice is currently playing (any voice: a key, a click, the random stream)
    bool isSlicePlaying(int sliceIndex) const;
    // every slice playing now (as the audio thread last left them), for the display
    void getPlayingSlices(std::vector<int>& out) const;
    bool isShowPlayingOn() const
    {
        auto* p = parameters.getRawParameterValue("showPlaying");
        return p == nullptr || p->load() > 0.5f;
    }
    // the slice a voice plays (-1: none), voice by voice
    static constexpr int numShownVoices = 128;
    int shownSliceOfVoice(int v) const { return shownSlice[(size_t) v].load(std::memory_order_relaxed); }

    // Playback control (public so WaveformDisplay can call them directly)
    void triggerSlice(int sliceIndex, float velocity);
    void stopSlice(int sliceIndex);
    // (Aquanode 7.0.4) Keys: Slices on Keys (a slice a key from C2, as always) or One Slice,
    // Chromatic (the chosen slice on every key, pitched against Root: resampled, or keeping
    // its length). The chosen slice: 0-based, one of those there are
    bool isChromatic() const { return parameters.getRawParameterValue("keyMode")->load() > 0.5f; }
    int getChromaticSlice() const;
    void setChromaticSlice(int sliceIndex);
    void triggerChromatic(int note, float velocity);
    void stopChromatic(int note);
    void readSliceAt(const Voice& voice, double x, double step, bool loFi, float& left, float& right) const;

    // Random stream control
    void startRandomStream();
    void stopRandomStream();
    bool isRandomStreamActive() const { return randomStreamActive; }

    // Add-slice mode — reads directly from the persisted APVTS parameter
    // so the choice survives DAW session save/reload.
    // 0 = add-slice, 1 = play-slice, 2 = remove-slice (Aquanode 7.0.1: a tap deletes,
    // for touch screens, where there is no right-click), 3 = move-slice (Aquanode 7.0.2:
    // the only mode in which a press moves a slice or the region's bars)
    int getInteractionMode() const
    {
        auto* p = parameters.getRawParameterValue("interactionMode");
        return p ? juce::jlimit(0, 3, (int) std::lround(p->load())) : 0;
    }
    bool isAddSliceModeActive() const { return getInteractionMode() == 0; }
    bool isPlaySliceModeActive() const { return getInteractionMode() == 1; }
    bool isRemoveSliceModeActive() const { return getInteractionMode() == 2; }
    bool isMoveSliceModeActive() const { return getInteractionMode() == 3; }

    // (Aquanode 7.0.3) the slices as Piano Roll notes: the first maxSlices, each on its own key
    // (C2 up, as it plays), starting where it starts in the loop and as long as it plays (at Speed,
    // in the engine's way), in beats at bpm - the first slice at beat 0
    struct SliceNote { double startBeat = 0.0, lengthBeats = 0.0; int note = 36; };
    std::vector<SliceNote> slicesAsNotes(double bpm, int maxSlices = 48) const;
    // set by Aquanode Modular where a card can add to the patch: the To Piano Roll button
    std::function<void()> requestSlicesToPianoRoll;

    // (Aquanode 7.0.2) the Engine: Clean (0) or Lo-Fi (1), the sound it had before
    bool isLoFi() const
    {
        auto* p = parameters.getRawParameterValue("engine");
        return p != nullptr && p->load() > 0.5f;
    }

private:
    int lastExportCount = 0;

    // Path of the last successfully loaded sample — persisted in the DAW session
    juce::String lastLoadedSamplePath;
    juce::AudioProcessorValueTreeState parameters;
    juce::AudioBuffer<float> sampleBuffer;
    double loadedSampleRate = 44100.0; // Default fallback
    
    std::vector<SlicePoint> slicePoints;
    std::vector<Voice> voices;
    
    // Random stream mode
    std::mt19937 randomEngine;
    int randomStreamVoiceIndex = -1;
    bool randomStreamActive = false;
    bool randomNoteHeld = false;       // B0 held
    bool randomToggleWasOn = false;    // the Random switch, as the last block saw it

    // the slice each voice plays, published once per block for the display (-1: none)
    std::array<std::atomic<int>, numShownVoices> shownSlice;
    void publishPlayingSlices();
    int sliceEndFor(int sliceIndex) const;
    
    void loadFromReader(juce::AudioFormatReader& reader, const juce::String& path);
    juce::String pendingSlices;      // from the saved state, until its sample is loaded
    int pendingSliceLength = -1;

    // Transient detection
    void detectTransients(float threshold, int regionStart, int regionEnd);
    float calculateEnvelopeFollower(int startSample, int windowSize);
    
    // Helper methods for slice end calculation
    int findQuietestPointInTail(int sliceStart, int sliceEnd) const;
    int findDb40EndPoint(int sliceStart, int sliceEnd) const;
    
    // MIDI note to slice mapping (C1 = 36, C9 = 108)
    int getNoteForSlice(int sliceIndex) const;
    int getSliceForNote(int midiNote) const;
    
    // Random stream helpers: a slice picked at random (weighted by Random Bias
    // towards the short or the long slices); false when there is none to play
    bool triggerRandomSlice();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SlicerAudioProcessor)
};
