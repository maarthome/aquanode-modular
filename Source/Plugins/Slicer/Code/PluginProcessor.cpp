#include "PluginProcessor.h"
#include "PluginEditor.h"

//==============================================================================
// (Aquanode 7.0.2) High-quality reading: a Kaiser-windowed sinc (12 zero crossings either side,
// beta 9), band-limited to the source's own Nyquist - and, when it is read faster than one file
// sample per output sample, lowered with the step so nothing above the new Nyquist folds back.
// The weights are normalised at every position (unity gain whatever the fraction), and samples
// past the file's ends count as silence. At exactly one sample per sample it reads the file as is.
namespace slicer_hq
{
    constexpr int kHalfWidth = 12;                 // zero crossings either side
    constexpr int kTableResolution = 512;          // table points per zero crossing
    constexpr int kMaxStretch = 16;                // the lowest cutoff: 1/16 of the source's Nyquist
    constexpr int kMaxTaps = 2 * kHalfWidth * kMaxStretch + 2;

    struct Kernel
    {
        std::vector<float> table;
        Kernel()
        {
            constexpr double beta = 9.0;
            auto besselI0 = [](double x)
            {
                double sum = 1.0, term = 1.0;
                for (int k = 1; k < 40; ++k)
                {
                    term *= (x / (2.0 * k)) * (x / (2.0 * k));
                    sum += term;
                }
                return sum;
            };
            const double norm = besselI0(beta);
            table.resize((size_t) kHalfWidth * kTableResolution + 2, 0.0f);
            for (int i = 0; i <= kHalfWidth * kTableResolution; ++i)
            {
                const double t = (double) i / kTableResolution;
                const double sinc = i == 0 ? 1.0 : std::sin(juce::MathConstants<double>::pi * t) / (juce::MathConstants<double>::pi * t);
                const double r = t / kHalfWidth;
                const double window = besselI0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / norm;
                table[(size_t) i] = (float) (sinc * window);
            }
        }
    };

    inline const Kernel& kernel()
    {
        static const Kernel k;
        return k;
    }

    // the kernel t zero crossings from its centre
    inline float kernelAt(double t)
    {
        const double x = std::abs(t) * kTableResolution;
        const int i = (int) x;
        if (i >= kHalfWidth * kTableResolution)
            return 0.0f;
        const auto& table = kernel().table;
        const float f = (float) (x - i);
        return table[(size_t) i] + f * (table[(size_t) i + 1] - table[(size_t) i]);
    }

    // the weights of a read at `position` stepping `step` file samples a sample: from sample `first` on
    inline int weightsFor(double position, double step, int& first, float* weights)
    {
        const double cutoff = step > 1.0 ? 1.0 / std::min(step, (double) kMaxStretch) : 1.0;
        const double reach = kHalfWidth / cutoff;
        first = (int) std::floor(position - reach) + 1;
        const int last = (int) std::floor(position + reach);
        int count = 0;
        float sum = 0.0f;
        for (int k = first; k <= last && count < kMaxTaps; ++k)
        {
            const float w = kernelAt(((double) k - position) * cutoff);
            weights[count++] = w;
            sum += w;
        }
        if (sum > 1.0e-6f)
        {
            const float scale = 1.0f / sum;
            for (int i = 0; i < count; ++i)
                weights[i] *= scale;
        }
        return count;
    }

    inline float apply(const float* data, int numSamples, int first, const float* weights, int count)
    {
        const int from = std::max(0, -first), to = std::min(count, numSamples - first);
        float sum = 0.0f;
        for (int i = from; i < to; ++i)
            sum += weights[i] * data[first + i];
        return sum;
    }

    // a stereo frame of the file (a mono file: the same both sides)
    inline void readFrame(const juce::AudioBuffer<float>& file, double position, double step, float& left, float& right)
    {
        const int n = file.getNumSamples();
        const float* l = file.getReadPointer(0);
        const float* r = file.getNumChannels() > 1 ? file.getReadPointer(1) : l;
        const double whole = std::floor(position);
        if (std::abs(step - 1.0) < 1.0e-12 && position == whole)
        {
            const int i = (int) whole;
            left = i >= 0 && i < n ? l[i] : 0.0f;
            right = i >= 0 && i < n ? r[i] : 0.0f;
            return;
        }
        float weights[kMaxTaps];
        int first = 0;
        const int count = weightsFor(position, step, first, weights);
        left = apply(l, n, first, weights, count);
        right = r == l ? left : apply(r, n, first, weights, count);
    }
}

//==============================================================================
juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    // Region selection (normalized 0-1)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "regionStart", "Region Start", 0.0f, 1.0f, 0.0f));

    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "regionEnd", "Region End", 0.0f, 1.0f, 1.0f));

    // Slice sensitivity (threshold for transient detection)
    // Note: Now properly inverted - 1.0 = most sensitive, 0.01 = least sensitive
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "sliceStrength", "Slice Strength",
        juce::NormalisableRange<float>(0.01f, 1.0f, 0.01f, 0.5f), 0.3f));

    // Master volume
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "volume", "Volume", 0.0f, 1.0f, 0.8f));

    // Slice end mode (3 options)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "sliceEndMode", "Slice End Mode",
        juce::StringArray("Full Length", "Trim at -40dB", "Smart Trim (Quietest)"),
        2)); // Default to smart mode

    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "fadeoutMs", "Fadeout Length (ms)",
        juce::NormalisableRange<float>(0.0f, 200.0f, 1.0f), 5.0f));

    // Reverse play mode
    layout.add(std::make_unique<juce::AudioParameterBool>(
        "reverseMode", "Reverse Mode", false));

    // Loop mode — slice loops continuously while held / until stopped
    layout.add(std::make_unique<juce::AudioParameterBool>(
        "loopMode", "Loop Mode", false));

    // Mono mode — only one slice plays at a time; triggering a new one
    // instantly stops whatever is currently playing
    layout.add(std::make_unique<juce::AudioParameterBool>(
        "monoMode", "Mono Mode", false));

    // Playback speed (0.25x to 4x, default 1.0x)
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "playbackSpeed", "Speed",
        juce::NormalisableRange<float>(0.25f, 4.0f, 0.01f, 0.5f), 1.0f));

    // Interaction mode for waveform mouse clicks
    // 0 = "Add Slice on Click"  1 = "Play Slice on Click"  2 = "Remove Slice on Click"
    // 3 = "Move Slice on Click" (Aquanode 7.0.1: the third, for touch screens; 7.0.2: the
    // fourth, the only one that moves anything - a saved choice keeps its index)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "interactionMode", "Interaction Mode",
        juce::StringArray("Add Slice on Click", "Play Slice on Click", "Remove Slice on Click", "Move Slice on Click"),
        0));  // Default: add-slice mode

    // (Aquanode 7.0.1) Random: random slices one after another, for as long as it
    // is on - as while B0 is held
    layout.add(std::make_unique<juce::AudioParameterBool>(
        "randomPlay", "Random Play", false));

    // (Aquanode 7.0.1) Random Bias: which slices the random stream favours -
    // left the short ones, right the long ones, the middle all alike
    layout.add(std::make_unique<juce::AudioParameterFloat>(
        "lengthBias", "Random Bias",
        juce::NormalisableRange<float>(-1.0f, 1.0f, 0.01f), 0.0f,
        juce::AudioParameterFloatAttributes().withStringFromValueFunction([](float v, int)
        {
            const int pct = juce::roundToInt(std::abs(v) * 100.0f);
            return pct == 0 ? juce::String("Even") : juce::String(v < 0.0f ? "Short " : "Long ") + juce::String(pct) + "%";
        })));

    // (Aquanode 7.0.1) Show: every playing slice lit - its line and its stretch of the waveform
    layout.add(std::make_unique<juce::AudioParameterBool>(
        "showPlaying", "Show Playing", true));

    // (Aquanode 7.0.2) the engine: Clean (stereo, band-limited, the file's own pitch and tempo)
    // or Lo-Fi (the Slicer's sound before: mono, linear, the file's samples at the output's rate)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "engine", "Engine", juce::StringArray("Clean", "Lo-Fi"), 0));

    // (Aquanode 7.0.4) Keys: a slice a key, or the chosen slice on every key, pitched against Root -
    // resampled (faster and higher, as a sampler) or keeping its length (two grains)
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "keyMode", "Keys", juce::StringArray("Slices on Keys", "One Slice, Chromatic"), 0));
    layout.add(std::make_unique<juce::AudioParameterChoice>(
        "chromaPitch", "Pitch", juce::StringArray("Resample", "Keep Length"), 0));
    layout.add(std::make_unique<juce::AudioParameterInt>(
        "chromaSlice", "Slice", 1, 128, 1));
    layout.add(std::make_unique<juce::AudioParameterInt>(
        "rootNote", "Root", 0, 127, 60, juce::AudioParameterIntAttributes().withStringFromValueFunction([](int v, int)
        {
            return juce::MidiMessage::getMidiNoteName(v, true, true, 3);
        })));

    return layout;
}

//==============================================================================
SlicerAudioProcessor::SlicerAudioProcessor()
#ifndef JucePlugin_PreferredChannelConfigurations
    : AudioProcessor(BusesProperties()
#if ! JucePlugin_IsMidiEffect
#if ! JucePlugin_IsSynth
        .withInput("Input", juce::AudioChannelSet::stereo(), true)
#endif
        .withOutput("Output", juce::AudioChannelSet::stereo(), true)
#endif
    ),
#endif
    parameters(*this, nullptr, "PARAMETERS", createParameterLayout())
{
    slicer_hq::kernel();   // (Aquanode 7.0.2: its table made here, never on the audio thread)
    voices.resize(128); // One voice per possible MIDI note
    for (auto& s : shownSlice)
        s.store(-1, std::memory_order_relaxed);

    // Initialize random engine with time-based seed
    randomEngine.seed(static_cast<unsigned int>(juce::Time::currentTimeMillis()));
}

SlicerAudioProcessor::~SlicerAudioProcessor()
{
}

//==============================================================================
const juce::String SlicerAudioProcessor::getName() const
{
    return JucePlugin_Name;
}

bool SlicerAudioProcessor::acceptsMidi() const
{
    return true;
}

bool SlicerAudioProcessor::producesMidi() const
{
    return false;
}

bool SlicerAudioProcessor::isMidiEffect() const
{
    return false;
}

double SlicerAudioProcessor::getTailLengthSeconds() const
{
    return 0.0;
}

int SlicerAudioProcessor::getNumPrograms()
{
    return 1;
}

int SlicerAudioProcessor::getCurrentProgram()
{
    return 0;
}

void SlicerAudioProcessor::setCurrentProgram(int index)
{
}

const juce::String SlicerAudioProcessor::getProgramName(int index)
{
    return {};
}

void SlicerAudioProcessor::changeProgramName(int index, const juce::String& newName)
{
}

//==============================================================================
void SlicerAudioProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    for (auto& voice : voices)
        voice.reset();
    randomStreamActive = false;
    randomNoteHeld = false;
    randomToggleWasOn = false;
    publishPlayingSlices();
}

void SlicerAudioProcessor::releaseResources()
{
}

#ifndef JucePlugin_PreferredChannelConfigurations
bool SlicerAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
#if JucePlugin_IsMidiEffect
    juce::ignoreUnused(layouts);
    return true;
#else
    if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::mono()
        && layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
        return false;

#if ! JucePlugin_IsSynth
    if (layouts.getMainOutputChannelSet() != layouts.getMainInputChannelSet())
        return false;
#endif

    return true;
#endif
}
#endif

//==============================================================================
int SlicerAudioProcessor::getRegionStart() const
{
    if (!hasSample())
        return 0;

    float regionStartNorm = parameters.getRawParameterValue("regionStart")->load();
    return (int)(regionStartNorm * sampleBuffer.getNumSamples());
}

int SlicerAudioProcessor::getRegionEnd() const
{
    if (!hasSample())
        return 0;

    float regionEndNorm = parameters.getRawParameterValue("regionEnd")->load();
    return (int)(regionEndNorm * sampleBuffer.getNumSamples());
}

//==============================================================================
float SlicerAudioProcessor::calculateEnvelopeFollower(int startSample, int windowSize)
{
    if (!hasSample() || startSample < 0 || startSample >= sampleBuffer.getNumSamples())
        return 0.0f;

    float rmsSum = 0.0f;
    int numChannels = sampleBuffer.getNumChannels();
    int endSample = juce::jmin(startSample + windowSize, sampleBuffer.getNumSamples());
    int count = 0;

    for (int ch = 0; ch < numChannels; ++ch)
    {
        const float* channelData = sampleBuffer.getReadPointer(ch);

        for (int i = startSample; i < endSample; ++i)
        {
            float sample = channelData[i];
            rmsSum += sample * sample;
            count++;
        }
    }

    if (count > 0)
        return std::sqrt(rmsSum / count);

    return 0.0f;
}

void SlicerAudioProcessor::detectTransients(float sensitivity, int regionStart, int regionEnd)
{
    slicePoints.clear();

    if (!hasSample() || regionEnd <= regionStart)
        return;

    // IMPROVED TRANSIENT DETECTION ALGORITHM
    // Combines multiple detection methods for better drum/percussion detection

    const int hopSize = 128;        // Smaller hop for better temporal resolution
    const int windowSize = 512;     // Analysis window
    const int numChannels = sampleBuffer.getNumChannels();

    // Calculate multiple detection features
    std::vector<float> energyEnvelope;
    std::vector<float> highFreqContent;
    std::vector<float> spectralFlux;
    std::vector<int> samplePositions;

    // Previous frame for spectral flux calculation
    std::vector<float> prevSpectrum(windowSize / 2, 0.0f);

    for (int i = regionStart; i < regionEnd - windowSize; i += hopSize)
    {
        samplePositions.push_back(i);

        // 1. Energy envelope (RMS with attack weighting)
        float energy = 0.0f;
        float maxPeak = 0.0f;

        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float* data = sampleBuffer.getReadPointer(ch);

            for (int s = 0; s < windowSize; ++s)
            {
                int idx = i + s;
                if (idx >= regionEnd) break;

                float sample = data[idx];
                energy += sample * sample;
                maxPeak = juce::jmax(maxPeak, std::abs(sample));
            }
        }

        energy = std::sqrt(energy / (windowSize * numChannels));
        energyEnvelope.push_back(energy * 0.7f + maxPeak * 0.3f); // Blend RMS and peak

        // 2. High-frequency content (detects attack transients)
        float hfc = 0.0f;
        std::vector<float> currentSpectrum(windowSize / 2, 0.0f);

        // Simple high-frequency energy calculation
        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float* data = sampleBuffer.getReadPointer(ch);

            // Focus on the first quarter of the window (attack portion)
            for (int s = 0; s < windowSize / 4; ++s)
            {
                int idx = i + s;
                if (idx >= regionEnd) break;

                float sample = data[idx];
                float prevSample = (idx > 0) ? data[idx - 1] : 0.0f;
                float diff = sample - prevSample;
                hfc += diff * diff; // High frequency = large sample-to-sample changes
            }

            // Also calculate a simple spectrum for flux
            for (int s = 0; s < windowSize / 2; ++s)
            {
                int idx = i + s;
                if (idx >= regionEnd) break;

                currentSpectrum[s] += std::abs(data[idx]);
            }
        }

        hfc = std::sqrt(hfc);
        highFreqContent.push_back(hfc);

        // 3. Spectral flux (detects sudden changes in frequency content)
        float flux = 0.0f;
        for (int s = 0; s < windowSize / 2; ++s)
        {
            float diff = currentSpectrum[s] - prevSpectrum[s];
            if (diff > 0) // Only positive changes (onset detection)
                flux += diff;
        }

        spectralFlux.push_back(flux);
        prevSpectrum = currentSpectrum;
    }

    if (energyEnvelope.empty())
        return;

    // Normalize all features
    auto normalizeVector = [](std::vector<float>& vec) {
        float maxVal = *std::max_element(vec.begin(), vec.end());
        if (maxVal > 0.0f)
        {
            for (auto& val : vec)
                val /= maxVal;
        }
        };

    normalizeVector(energyEnvelope);
    normalizeVector(highFreqContent);
    normalizeVector(spectralFlux);

    // Combine features into a single onset strength function
    std::vector<float> onsetStrength(energyEnvelope.size());
    for (size_t i = 0; i < onsetStrength.size(); ++i)
    {
        // Weighted combination emphasizing attacks
        onsetStrength[i] = energyEnvelope[i] * 0.4f +
            highFreqContent[i] * 0.35f +
            spectralFlux[i] * 0.25f;
    }

    // INVERT the sensitivity: 1.0 = most sensitive (low threshold), 0.01 = least sensitive (high threshold)
    float threshold = 1.0f - sensitivity;
    threshold = threshold * 0.5f + 0.15f; // Map to range 0.15-0.65

    // Peak picking with adaptive threshold
    const int minDistanceBetweenSlices = 2200 / hopSize; // ~50ms minimum distance at 44.1kHz

    for (size_t i = 2; i < onsetStrength.size() - 2; ++i)
    {
        // Local peak detection with hysteresis
        bool isLocalMax = onsetStrength[i] > onsetStrength[i - 1] &&
            onsetStrength[i] > onsetStrength[i - 2] &&
            onsetStrength[i] >= onsetStrength[i + 1] &&
            onsetStrength[i] >= onsetStrength[i + 2];

        if (!isLocalMax)
            continue;

        // Calculate local adaptive threshold
        float localMax = 0.0f;
        int lookback = juce::jmin(20, (int)i);
        for (int j = 0; j < lookback; ++j)
        {
            localMax = juce::jmax(localMax, onsetStrength[i - j]);
        }

        // Must exceed both global and local thresholds
        bool exceedsThreshold = onsetStrength[i] > threshold &&
            onsetStrength[i] > localMax * 0.6f;

        if (!exceedsThreshold)
            continue;

        // Check minimum distance from previous slices
        bool farEnough = true;
        if (!slicePoints.empty())
        {
            int lastSlicePos = slicePoints.back().samplePosition;
            int currentPos = samplePositions[i];
            int distance = (currentPos - lastSlicePos) / hopSize;

            if (distance < minDistanceBetweenSlices)
                farEnough = false;
        }

        if (farEnough)
        {
            // Find the exact peak within the window for better accuracy
            int basePos = samplePositions[i];
            float maxAmp = 0.0f;
            int peakOffset = 0;

            for (int s = 0; s < hopSize * 2; ++s)
            {
                int checkPos = basePos + s;
                if (checkPos >= regionEnd) break;

                float amp = 0.0f;
                for (int ch = 0; ch < numChannels; ++ch)
                {
                    amp += std::abs(sampleBuffer.getReadPointer(ch)[checkPos]);
                }

                if (amp > maxAmp)
                {
                    maxAmp = amp;
                    peakOffset = s;
                }
            }

            int finalPos = basePos + peakOffset;
            slicePoints.emplace_back(finalPos, onsetStrength[i]);
        }
    }

    // Sort slices by position
    std::sort(slicePoints.begin(), slicePoints.end(),
        [](const SlicePoint& a, const SlicePoint& b) {
            return a.samplePosition < b.samplePosition;
        });
}

void SlicerAudioProcessor::analyzeAndSlice(bool regionOnly)
{
    // the audio thread reads the slices: recompute them while it waits
    const juce::ScopedLock sl(getCallbackLock());
    if (!hasSample())
        return;

    float sensitivity = parameters.getRawParameterValue("sliceStrength")->load();
    int regionStart = getRegionStart();
    int regionEnd = getRegionEnd();

    // (7.1.7) a rescan (Re-Analyze, a new Slice Strength) finds slices again only inside the region the
    // bars select: the slices outside it stay as they are
    std::vector<SlicePoint> outside;
    if (regionOnly)
        for (const auto& sp : slicePoints)
            if (sp.samplePosition < regionStart || sp.samplePosition >= regionEnd)
                outside.push_back(sp);

    detectTransients(sensitivity, regionStart, regionEnd);

    // Apply slice end mode adjustments (modes 2 and 3 will adjust slice positions) - to the new ones only
    applySliceEndMode();

    if (!outside.empty())
    {
        slicePoints.insert(slicePoints.end(), outside.begin(), outside.end());
        std::sort(slicePoints.begin(), slicePoints.end(),
            [](const SlicePoint& a, const SlicePoint& b) { return a.samplePosition < b.samplePosition; });
    }
}

//==============================================================================
int SlicerAudioProcessor::getNoteForSlice(int sliceIndex) const
{
    // Map to C1 (MIDI 36) to C9 (MIDI 108)
    // That's 73 possible notes (9 octaves * 12 semitones + 1)
    const int baseNote = 36; // C1
    const int maxNote = 108; // C9

    int midiNote = baseNote + sliceIndex;
    return juce::jlimit(baseNote, maxNote, midiNote);
}

int SlicerAudioProcessor::getSliceForNote(int midiNote) const
{
    const int baseNote = 36; // C1

    if (midiNote < baseNote)
        return -1;

    int sliceIndex = midiNote - baseNote;

    if (sliceIndex >= (int)slicePoints.size())
        return -1;

    return sliceIndex;
}

//==============================================================================
void SlicerAudioProcessor::triggerSlice(int sliceIndex, float velocity)
{
    if (sliceIndex < 0 || sliceIndex >= (int)slicePoints.size())
        return;

    if (!slicePoints[sliceIndex].active)
        return;

    // Mono mode: silence every active voice before starting the new one
    // so only one slice ever plays at a time.
    bool monoMode = parameters.getRawParameterValue("monoMode")->load() > 0.5f;
    if (monoMode)
    {
        for (auto& v : voices)
            v.reset();
        randomStreamActive = false;
    }

    // Find or create a voice for this slice
    int voiceIndex = getNoteForSlice(sliceIndex);

    if (voiceIndex < 0 || voiceIndex >= (int)voices.size())
        return;

    auto& voice = voices[voiceIndex];

    voice.isActive = true;
    voice.sliceIndex = sliceIndex;
    voice.velocity = velocity;
    voice.sliceStart = slicePoints[sliceIndex].samplePosition;

    // Slice end is simply the next slice start (already adjusted by applySliceEndMode)
    if (sliceIndex + 1 < (int)slicePoints.size())
        voice.sliceEnd = slicePoints[sliceIndex + 1].samplePosition;
    else
        voice.sliceEnd = getRegionEnd();

    // Check if reverse mode is enabled
    bool reverseMode = parameters.getRawParameterValue("reverseMode")->load() > 0.5f;
    voice.playingReverse = reverseMode;

    // Always start currentSample at 0, regardless of direction
    voice.currentSample = 0;
    voice.pitchRatio = 1.0;
    voice.keepLength = false;
}

//==============================================================================
// (Aquanode 7.0.4) One Slice, Chromatic
int SlicerAudioProcessor::getChromaticSlice() const
{
    const int n = (int)slicePoints.size();
    if (n <= 0)
        return -1;
    return juce::jlimit(0, n - 1, (int)parameters.getRawParameterValue("chromaSlice")->load() - 1);
}

void SlicerAudioProcessor::setChromaticSlice(int sliceIndex)
{
    if (auto* p = parameters.getParameter("chromaSlice"))
        p->setValueNotifyingHost(p->convertTo0to1((float)juce::jlimit(1, 128, sliceIndex + 1)));
}

void SlicerAudioProcessor::triggerChromatic(int note, float velocity)
{
    const int sliceIndex = getChromaticSlice();
    if (sliceIndex < 0 || note < 0 || note >= (int)voices.size())
        return;

    if (parameters.getRawParameterValue("monoMode")->load() > 0.5f)
    {
        for (auto& v : voices)
            v.reset();
        randomStreamActive = false;
    }

    auto& voice = voices[(size_t)note];   // (a voice a key: the same slice can sound on many at once)
    voice.isActive = true;
    voice.sliceIndex = sliceIndex;
    voice.velocity = velocity;
    voice.sliceStart = slicePoints[(size_t)sliceIndex].samplePosition;
    voice.sliceEnd = sliceEndFor(sliceIndex);
    voice.playingReverse = parameters.getRawParameterValue("reverseMode")->load() > 0.5f;
    voice.currentSample = 0;
    const int root = (int)parameters.getRawParameterValue("rootNote")->load();
    voice.pitchRatio = std::pow(2.0, (double)(note - root) / 12.0);
    voice.keepLength = parameters.getRawParameterValue("chromaPitch")->load() > 0.5f;
    // grains of about 40 ms of the file (a drum's hit stays one)
    const double rate = loadedSampleRate > 0.0 ? loadedSampleRate : 48000.0;
    voice.grains.start(0.0, 0.04 * (getSampleRate() > 0.0 ? getSampleRate() : rate));
}

void SlicerAudioProcessor::stopChromatic(int note)
{
    if (note >= 0 && note < (int)voices.size())
        voices[(size_t)note].reset();
}

void SlicerAudioProcessor::stopSlice(int sliceIndex)
{
    int voiceIndex = getNoteForSlice(sliceIndex);

    if (voiceIndex >= 0 && voiceIndex < (int)voices.size())
        voices[voiceIndex].reset();
}

//==============================================================================
// where a slice ends: at the next one, the last one at the region's end
std::vector<SlicerAudioProcessor::SliceNote> SlicerAudioProcessor::slicesAsNotes(double bpm, int maxSlices) const
{
    std::vector<SliceNote> out;
    if (slicePoints.empty() || bpm <= 0.0)
        return out;
    // a file sample lasts 1 / (rate x Speed) seconds: the file's own rate (Clean), the output's (Lo-Fi)
    const double speed = juce::jmax(0.01, (double)parameters.getRawParameterValue("playbackSpeed")->load());
    const double deviceRate = getSampleRate() > 0.0 ? getSampleRate() : 48000.0;
    const double rate = isLoFi() ? deviceRate : (loadedSampleRate > 0.0 ? loadedSampleRate : deviceRate);
    const double beatsPerFileSample = bpm / 60.0 / (rate * speed);
    const int first = slicePoints.front().samplePosition;
    const int count = juce::jmin((int)slicePoints.size(), maxSlices);
    for (int i = 0; i < count; ++i)
    {
        const auto& sp = slicePoints[(size_t) i];
        const int end = sliceEndFor(i);
        if (! sp.active || end <= sp.samplePosition)
            continue;
        out.push_back({ (sp.samplePosition - first) * beatsPerFileSample, (end - sp.samplePosition) * beatsPerFileSample,
                        getNoteForSlice(i) });
    }
    return out;
}

int SlicerAudioProcessor::sliceEndFor(int sliceIndex) const
{
    if (sliceIndex + 1 < (int)slicePoints.size())
        return slicePoints[(size_t) sliceIndex + 1].samplePosition;
    return getRegionEnd();
}

bool SlicerAudioProcessor::triggerRandomSlice()
{
    if (slicePoints.empty())
        return false;

    // (Aquanode 7.0.1) every slice that can play gets a weight from its length: Random
    // Bias left favours the short slices, right the long ones (up to its length cubed
    // over the mean's), the middle plays them all alike. (Inactive or empty: never.)
    const int n = (int)slicePoints.size();
    const float bias = juce::jlimit(-1.0f, 1.0f, parameters.getRawParameterValue("lengthBias")->load());
    double sum = 0.0;
    int count = 0;
    for (int i = 0; i < n; ++i)
        if (slicePoints[(size_t) i].active && sliceEndFor(i) > slicePoints[(size_t) i].samplePosition)
        {
            sum += (double)(sliceEndFor(i) - slicePoints[(size_t) i].samplePosition);
            ++count;
        }
    if (count == 0)
        return false;
    const double mean = sum / count;
    const double exponent = 3.0 * (double) bias;
    auto weightOf = [&](int i)
    {
        const int len = sliceEndFor(i) - slicePoints[(size_t) i].samplePosition;
        if (!slicePoints[(size_t) i].active || len <= 0)
            return 0.0;
        return std::abs(exponent) < 1.0e-6 ? 1.0 : std::pow((double) len / mean, exponent);
    };
    double total = 0.0;
    for (int i = 0; i < n; ++i)
        total += weightOf(i);
    if (!(total > 0.0))
        return false;

    double pick = std::uniform_real_distribution<double>(0.0, total)(randomEngine);
    int randomSliceIndex = -1;
    for (int i = 0; i < n; ++i)
    {
        const double w = weightOf(i);
        if (w <= 0.0)
            continue;
        randomSliceIndex = i;
        if ((pick -= w) < 0.0)
            break;
    }
    if (randomSliceIndex < 0)
        return false;

    // Use voice index 35 (MIDI note 35 = B0) for random stream
    randomStreamVoiceIndex = 35;

    // Trigger the random slice with full velocity
    auto& voice = voices[randomStreamVoiceIndex];

    voice.isActive = true;
    voice.sliceIndex = randomSliceIndex;
    voice.velocity = 1.0f;
    voice.sliceStart = slicePoints[randomSliceIndex].samplePosition;
    voice.sliceEnd = sliceEndFor(randomSliceIndex);

    // Check if reverse mode is enabled
    bool reverseMode = parameters.getRawParameterValue("reverseMode")->load() > 0.5f;
    voice.playingReverse = reverseMode;

    // Always start currentSample at 0, regardless of direction
    voice.currentSample = 0;
    voice.pitchRatio = 1.0;   // (Aquanode 7.0.4: at its own pitch, whatever its voice played before)
    voice.keepLength = false;
    return true;
}

void SlicerAudioProcessor::startRandomStream()
{
    if (!randomStreamActive)
        randomStreamActive = triggerRandomSlice();
}

void SlicerAudioProcessor::stopRandomStream()
{
    randomStreamActive = false;
    if (randomStreamVoiceIndex >= 0 && randomStreamVoiceIndex < (int)voices.size())
        voices[randomStreamVoiceIndex].reset();
}

//==============================================================================
// (Aquanode 7.0.4) a voice's slice at position x (its own samples from the start, in the order it
// plays): Clean both sides band-limited for a reading `step` file samples a sample, Lo-Fi as the
// Slicer read before 7.0.2 (linear, the two sides summed). Nothing outside the slice (in Loop, x
// goes round it)
void SlicerAudioProcessor::readSliceAt(const Voice& voice, double x, double step, bool loFi, float& left, float& right) const
{
    left = right = 0.0f;
    const int sliceLength = voice.sliceEnd - voice.sliceStart;
    if (sliceLength <= 0)
        return;
    if (parameters.getRawParameterValue("loopMode")->load() > 0.5f)
    {
        x = std::fmod(x, (double)sliceLength);
        if (x < 0.0) x += (double)sliceLength;
    }
    if (x < 0.0 || x >= (double)sliceLength)
        return;

    // Calculate sample position based on playback direction
    const double filePosition = voice.playingReverse
        ? (double)voice.sliceEnd - 1.0 - x
        : (double)voice.sliceStart + x;

    if (! loFi)
    {
        // (Aquanode 7.0.2) Clean: both sides of the file, read band-limited (slicer_hq
        // above) - a stereo loop stays stereo
        slicer_hq::readFrame(sampleBuffer, filePosition, step, left, right);
        return;
    }

    // Lo-Fi: the reading the Slicer had before 7.0.2 - linear interpolation,
    // the two sides summed to one (the same both sides)
    const float floatSamplePos = (float)filePosition;
    int samplePos = (int)floatSamplePos;
    const float frac = floatSamplePos - (float)samplePos;
    samplePos = juce::jlimit(0, sampleBuffer.getNumSamples() - 2, samplePos);
    float sample = 0.0f;
    if (sampleBuffer.getNumChannels() == 1)
    {
        const float s1 = sampleBuffer.getSample(0, samplePos), s2 = sampleBuffer.getSample(0, samplePos + 1);
        sample = s1 + frac * (s2 - s1);
    }
    else
    {
        const float l1 = sampleBuffer.getSample(0, samplePos), l2 = sampleBuffer.getSample(0, samplePos + 1);
        const float r1 = sampleBuffer.getSample(1, samplePos), r2 = sampleBuffer.getSample(1, samplePos + 1);
        sample = ((l1 + frac * (l2 - l1)) + (r1 + frac * (r2 - r1))) * 0.5f;
    }
    left = right = sample;
}

void SlicerAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
{
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();

    if (!hasSample())
    {
        publishPlayingSlices();
        return;
    }

    float volume = parameters.getRawParameterValue("volume")->load();
    float fadeoutMs = parameters.getRawParameterValue("fadeoutMs")->load();
    float playbackSpeed = parameters.getRawParameterValue("playbackSpeed")->load();
    bool loopMode = parameters.getRawParameterValue("loopMode")->load() > 0.5f;

    // Convert fadeout from ms to samples at current sample rate
    double currentSampleRate = getSampleRate();
    if (currentSampleRate <= 0)
        currentSampleRate = 44100.0;
    int fadeoutSamples = (int)((fadeoutMs / 1000.0) * currentSampleRate);

    // MIDI note 35 (B0) is reserved for random stream mode
    const int randomStreamNote = 35;

    // (Aquanode 7.0.2) a MIDI event, handled at its own sample (below): a slice starts exactly
    // where its note is, not at the start of the block
    auto handleMessage = [&](const juce::MidiMessage& message)
    {

        if (message.isNoteOn())
        {
            if (isChromatic())
            {
                // (Aquanode 7.0.4) One Slice, Chromatic: the chosen slice, at this key's pitch
                triggerChromatic(message.getNoteNumber(), message.getVelocity() / 127.0f);
            }
            else if (message.getNoteNumber() == randomStreamNote)
            {
                // MIDI note 35 triggers random stream mode
                randomNoteHeld = true;
                if (!randomStreamActive)
                    randomStreamActive = triggerRandomSlice();
            }
            else
            {
                // Normal mode: map note to specific slice
                int sliceIndex = getSliceForNote(message.getNoteNumber());
                if (sliceIndex >= 0)
                {
                    float velocity = message.getVelocity() / 127.0f;
                    triggerSlice(sliceIndex, velocity);
                }
            }
        }
        else if (message.isNoteOff())
        {
            if (isChromatic())
            {
                stopChromatic(message.getNoteNumber());
            }
            else if (message.getNoteNumber() == randomStreamNote)
            {
                // Note off on MIDI 35 stops random stream (unless the Random switch keeps it going)
                randomNoteHeld = false;
                if (parameters.getRawParameterValue("randomPlay")->load() < 0.5f)
                    stopRandomStream();
            }
            else
            {
                int sliceIndex = getSliceForNote(message.getNoteNumber());
                if (sliceIndex >= 0)
                    stopSlice(sliceIndex);
            }
        }
    };

    // (Aquanode 7.0.1) the Random switch: the random stream runs for as long as it is on.
    // In Mono a slice played meanwhile cuts it, and it carries on once that slice is over.
    {
        const bool randomOn = parameters.getRawParameterValue("randomPlay")->load() > 0.5f;
        if (randomOn && !randomStreamActive)
        {
            bool othersPlaying = false;
            if (parameters.getRawParameterValue("monoMode")->load() > 0.5f)
                for (int v = 0; v < (int)voices.size(); ++v)
                    othersPlaying = othersPlaying || (voices[(size_t) v].isActive && v != 35);
            if (!othersPlaying)
                randomStreamActive = triggerRandomSlice();
        }
        else if (!randomOn && randomToggleWasOn && !randomNoteHeld)
            stopRandomStream();
        randomToggleWasOn = randomOn;
    }

    // Render audio
    const int numSamples = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();

    // (Aquanode 7.0.2) Clean: the file's own rate - a step of Speed x file rate / output rate file
    // samples a sample, so a 44.1 kHz loop plays at its own pitch and tempo at 48 kHz too.
    // Lo-Fi: as before - Speed file samples a sample, whatever the rates
    const bool loFi = isLoFi();
    const double step = loFi ? (double) playbackSpeed
                             : (double) playbackSpeed * (loadedSampleRate > 0.0 ? loadedSampleRate : currentSampleRate) / currentSampleRate;

    auto renderRange = [&](int from, int to)
    {
        for (int i = from; i < to; ++i)
        {
            float outputLeft = 0.0f;
            float outputRight = 0.0f;

            // Mix all active voices
            for (auto& voice : voices)
            {
                if (!voice.isActive)
                    continue;

                int sliceLength = voice.sliceEnd - voice.sliceStart;

                // Check if we've reached or passed the end of the slice
                if (voice.currentSample >= (double)sliceLength)
                {
                    if (randomStreamActive && randomStreamVoiceIndex >= 0 && &voice == &voices[randomStreamVoiceIndex])
                    {
                        // Trigger next slice immediately so there's no gap
                        const bool next = triggerRandomSlice();

                        // Re-fetch slice length for the NEW slice
                        sliceLength = voice.sliceEnd - voice.sliceStart;

                        // Safety check: if new slice is invalid, stop random stream
                        if (!next || sliceLength <= 0)
                        {
                            voice.reset();
                            randomStreamActive = false;
                            continue;
                        }
                    }
                    else
                    {
                        // Loop mode: wrap currentSample back to the start of the
                        // slice so playback continues seamlessly.
                        if (loopMode)
                        {
                            voice.currentSample = std::fmod(voice.currentSample, (double)sliceLength);
                        }
                        else
                        {
                            voice.reset();
                            continue;
                        }
                    }
                }

                // Clamp currentSample to valid range to prevent overflow
                if (voice.currentSample >= (double)sliceLength)
                    voice.currentSample = (double)(sliceLength - 1);
                if (voice.currentSample < 0.0)
                    voice.currentSample = 0.0;

                // (Aquanode 7.0.4) One Slice, Chromatic: Resample plays it faster / slower at the
                // note's pitch; Keep Length moves through it at the speed of the Speed knob alone
                // while two grains read it at the note's pitch
                const double timeStep = voice.keepLength ? step : step * voice.pitchRatio;
                const double readStep = step * voice.pitchRatio;

                float left = 0.0f, right = 0.0f;
                float gain = voice.velocity;
                if (voice.keepLength)
                {
                    voice.grains.time = voice.currentSample;
                    voice.grains.next([&](double x, float& l, float& r) { readSliceAt(voice, x, readStep, loFi, l, r); },
                                      timeStep, readStep, 0.0, left, right);
                }
                else
                    readSliceAt(voice, voice.currentSample, readStep, loFi, left, right);

                if (! loFi)
                {
                    // Apply fadeout if we're near the end of the slice (measured in output samples:
                    // Fadeout lasts its milliseconds at any Speed)
                    const double samplesFromEnd = ((double)sliceLength - voice.currentSample) / timeStep;
                    if (fadeoutSamples > 0 && samplesFromEnd <= (double)fadeoutSamples)
                        gain *= (float)(samplesFromEnd / (double)fadeoutSamples);
                }
                else
                {
                    // its fadeout counted in the file's samples, as before
                    const int samplesFromEnd = sliceLength - (int)voice.currentSample;
                    if (samplesFromEnd <= fadeoutSamples && fadeoutSamples > 0)
                        gain *= (float)samplesFromEnd / (float)fadeoutSamples;
                }

                outputLeft += left * gain;
                outputRight += right * gain;

                // Advance by playback speed (in the file's samples)
                voice.currentSample += timeStep;
            }

            // Apply volume and write to output
            outputLeft *= volume;
            outputRight *= volume;

            if (numChannels == 1)
                buffer.setSample(0, i, 0.5f * (outputLeft + outputRight));   // (a mono output: both sides)
            else if (numChannels >= 2)
            {
                buffer.setSample(0, i, outputLeft);
                buffer.setSample(1, i, outputRight);
            }
        }
    };

    // every event at its own sample: the voices rendered up to it, then the event
    int renderedUpTo = 0;
    for (const auto metadata : midiMessages)
    {
        const int at = juce::jlimit(0, numSamples, metadata.samplePosition);
        if (at > renderedUpTo)
        {
            renderRange(renderedUpTo, at);
            renderedUpTo = at;
        }
        handleMessage(metadata.getMessage());
    }
    renderRange(renderedUpTo, numSamples);

    publishPlayingSlices();
}

// (Aquanode 7.0.1) the slice of every voice, for the display (a key's, a click's, the random stream's)
void SlicerAudioProcessor::publishPlayingSlices()
{
    for (size_t v = 0; v < shownSlice.size(); ++v)
        shownSlice[v].store(v < voices.size() && voices[v].isActive ? voices[v].sliceIndex : -1, std::memory_order_relaxed);
}

//==============================================================================
void SlicerAudioProcessor::setSlicePosition(int index, int newPosition)
{
    const juce::ScopedLock sl(getCallbackLock());
    if (index >= 0 && index < (int)slicePoints.size())
    {
        slicePoints[index].samplePosition = newPosition;

        // Re-sort slices
        std::sort(slicePoints.begin(), slicePoints.end(),
            [](const SlicePoint& a, const SlicePoint& b) {
                return a.samplePosition < b.samplePosition;
            });
    }
}

void SlicerAudioProcessor::removeSlice(int index)
{
    const juce::ScopedLock sl(getCallbackLock());
    if (index >= 0 && index < (int)slicePoints.size())
        slicePoints.erase(slicePoints.begin() + index);
}

void SlicerAudioProcessor::addSliceAtPosition(int samplePosition)
{
    const juce::ScopedLock sl(getCallbackLock());
    slicePoints.emplace_back(samplePosition, 1.0f);

    // Re-sort slices
    std::sort(slicePoints.begin(), slicePoints.end(),
        [](const SlicePoint& a, const SlicePoint& b) {
            return a.samplePosition < b.samplePosition;
        });
}

//==============================================================================
bool SlicerAudioProcessor::hasEditor() const
{
    return true;
}

juce::AudioProcessorEditor* SlicerAudioProcessor::createEditor()
{
    return new SlicerAudioProcessorEditor(*this);
}

//==============================================================================
void SlicerAudioProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    auto state = parameters.copyState();

    // Persist the last loaded sample path so the DAW can restore it on reload
    if (lastLoadedSamplePath.isNotEmpty())
        state.setProperty("samplePath", lastLoadedSamplePath, nullptr);

    // the slices as they are now (edits included), and the length they belong to
    if (hasSample())
    {
        state.setProperty("slices", slicesToString(), nullptr);
        state.setProperty("sliceSampleLength", sampleBuffer.getNumSamples(), nullptr);
    }

    std::unique_ptr<juce::XmlElement> xml(state.createXml());
    copyXmlToBinary(*xml, destData);
}

void SlicerAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xmlState(getXmlFromBinary(data, sizeInBytes));

    if (xmlState.get() != nullptr && xmlState->hasTagName(parameters.state.getType()))
    {
        auto newState = juce::ValueTree::fromXml(*xmlState);
        // (Aquanode 7.0.4) a state from before the Engine switch (7.0.2) plays as it did then: Lo-Fi
        bool hasEngine = false;
        for (auto* e : xmlState->getChildIterator())
            if (e->getStringAttribute("id") == "engine") { hasEngine = true; break; }
        parameters.replaceState(newState);
        if (!hasEngine)
            if (auto* p = parameters.getParameter("engine"))
                p->setValueNotifyingHost(1.0f);

        // the saved slices wait for the sample they belong to (same length):
        // loaded from the path right below, or handed over by a host later
        pendingSlices = newState.getProperty("slices", "").toString();
        pendingSliceLength = (int) newState.getProperty("sliceSampleLength", -1);

        // Restore the last loaded sample. Silently skip if the file is missing
        // (moved, deleted, different machine).
        const juce::String path = newState.getProperty("samplePath", "").toString();
        if (path.isNotEmpty())
        {
            const juce::File f(path);
            if (f.existsAsFile())
                loadSample(f);
        }

    }
}

void SlicerAudioProcessor::loadSample(const juce::File& file)
{
    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();

    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    if (reader != nullptr)
        loadFromReader(*reader, file.getFullPathName());
}

void SlicerAudioProcessor::loadSample(const void* data, size_t dataSize)
{
    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();

    auto inputStream = std::make_unique<juce::MemoryInputStream>(data, dataSize, false);
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(std::move(inputStream)));
    if (reader != nullptr)
        loadFromReader(*reader, {});
}

// Both loaders end here: the audio is read into a fresh buffer first, and only
// swapped in (with the slices recomputed) while holding the processor's
// callback lock, so the audio thread never plays from a buffer being resized.
void SlicerAudioProcessor::loadFromReader(juce::AudioFormatReader& reader, const juce::String& path)
{
    const double maxDurationSeconds = 10.0 * 60.0;
    const juce::int64 maxSamples = static_cast<juce::int64>(maxDurationSeconds * reader.sampleRate);

    const bool wasTruncated = reader.lengthInSamples > maxSamples;
    const int numSamplesToLoad = static_cast<int>(wasTruncated ? maxSamples : reader.lengthInSamples);

    juce::AudioBuffer<float> fresh(static_cast<int>(juce::jmax(1u, reader.numChannels)), juce::jmax(1, numSamplesToLoad));
    fresh.clear();
    reader.read(&fresh, 0, numSamplesToLoad, 0, true, true);

    setSample(std::move(fresh), reader.sampleRate, path);

    if (wasTruncated)
    {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::InfoIcon,
            "File Truncated",
            "The file you want to load is very long for the purpose of Slicer, for safety we only load the first 10 minutes!",
            "OK");
    }
}

void SlicerAudioProcessor::setSample(juce::AudioBuffer<float>&& audio, double sourceRate, const juce::String& path)
{
    const juce::ScopedLock sl(getCallbackLock());
    sampleBuffer = std::move(audio);
    loadedSampleRate = sourceRate > 0.0 ? sourceRate : 44100.0;
    if (path.isNotEmpty())
        lastLoadedSamplePath = path;

    for (auto& voice : voices)
        voice.reset();
    randomStreamActive = false;
    randomStreamVoiceIndex = -1;

    analyzeAndSlice();

    // slices saved with the state replace the detected ones, once
    if (pendingSliceLength == sampleBuffer.getNumSamples())
        restoreSlices(pendingSlices);
    pendingSlices.clear();
    pendingSliceLength = -1;
}

//==============================================================================
// The slices as text ("position:active,..."), saved with the plugin's state
// so moved, added and deleted slices survive a reload.
juce::String SlicerAudioProcessor::slicesToString() const
{
    juce::StringArray items;
    for (const auto& sp : slicePoints)
        items.add(juce::String(sp.samplePosition) + ":" + (sp.active ? "1" : "0"));
    return items.joinIntoString(",");
}

void SlicerAudioProcessor::restoreSlices(const juce::String& text)
{
    if (text.isEmpty() || !hasSample())
        return;

    std::vector<SlicePoint> restored;
    juce::StringArray items;
    items.addTokens(text, ",", {});
    for (const auto& item : items)
    {
        const int pos = item.upToFirstOccurrenceOf(":", false, false).getIntValue();
        if (pos < 0 || pos >= sampleBuffer.getNumSamples())
            continue;
        SlicePoint sp(pos, 1.0f);
        sp.active = item.fromFirstOccurrenceOf(":", false, false) != "0";
        restored.push_back(sp);
    }
    if (restored.empty())
        return;

    const juce::ScopedLock sl(getCallbackLock());
    slicePoints = std::move(restored);
}

//==============================================================================
// Calculate slice end position based on mode - MODE 1 only (no adjustment)
//==============================================================================

int SlicerAudioProcessor::findQuietestPointInTail(int sliceStart, int sliceEnd) const
{
    if (!hasSample())
        return sliceEnd;

    int sliceLength = sliceEnd - sliceStart;

    // Search in the last 10% of the slice
    int searchStart = sliceStart + (sliceLength * 9 / 10);

    if (searchStart >= sliceEnd - 1)
        return sliceEnd;

    float minRMS = std::numeric_limits<float>::max();
    int quietestPoint = sliceEnd;

    const int windowSize = 128;
    const int numChannels = sampleBuffer.getNumChannels();

    for (int s = searchStart; s < sliceEnd - windowSize; ++s)
    {
        float rmsSum = 0.0f;
        int count = 0;

        for (int w = 0; w < windowSize && (s + w) < sliceEnd; ++w)
        {
            for (int ch = 0; ch < numChannels; ++ch)
            {
                float sample = sampleBuffer.getSample(ch, s + w);
                rmsSum += sample * sample;
                count++;
            }
        }

        if (count > 0)
        {
            float rms = std::sqrt(rmsSum / count);

            if (rms < minRMS)
            {
                minRMS = rms;
                quietestPoint = s;
            }
        }
    }

    // Ensure we keep at least 50% of the slice
    return juce::jmax(quietestPoint, sliceStart + sliceLength / 2);
}

int SlicerAudioProcessor::findDb40EndPoint(int sliceStart, int sliceEnd) const
{
    if (!hasSample())
        return sliceEnd;

    const float threshold = 0.01f; // -40dB
    int sliceLength = sliceEnd - sliceStart;
    const int numChannels = sampleBuffer.getNumChannels();

    // Scan backwards to find where audio drops below -40dB threshold
    for (int s = sliceEnd - 1; s > sliceStart + sliceLength / 2; --s)
    {
        float maxSample = 0.0f;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            maxSample = juce::jmax(maxSample, std::abs(sampleBuffer.getSample(ch, s)));
        }

        if (maxSample > threshold)
        {
            return s + 1;
        }
    }

    return sliceEnd;
}

int SlicerAudioProcessor::calculateSliceEnd(int sliceIndex) const
{
    if (sliceIndex < 0 || sliceIndex >= (int)slicePoints.size())
        return getRegionEnd();

    int sliceStart = slicePoints[sliceIndex].samplePosition;
    int rawSliceEnd;

    // Determine the raw slice end (next slice or region end)
    if (sliceIndex + 1 < (int)slicePoints.size())
        rawSliceEnd = slicePoints[sliceIndex + 1].samplePosition;
    else
        rawSliceEnd = getRegionEnd();

    // Mode 1: Full length - no adjustment, return raw end
    // This is used only for real-time playback in mode 1
    // Modes 2 and 3 adjust slice positions directly in analyzeAndSlice()
    return rawSliceEnd;
}

void SlicerAudioProcessor::applySliceEndMode()
{
    if (!hasSample() || slicePoints.empty())
        return;

    int mode = (int)parameters.getRawParameterValue("sliceEndMode")->load();

    if (mode == 0)
    {
        // Mode 1: Full Length - do nothing, slices stay as detected
        return;
    }

    int regionEnd = getRegionEnd();

    // Process all slices except the last one (last one goes to region end)
    for (size_t i = 0; i < slicePoints.size() - 1; ++i)
    {
        int sliceStart = slicePoints[i].samplePosition;
        int nextSliceStart = slicePoints[i + 1].samplePosition;

        int adjustedEnd;

        if (mode == 1)
        {
            // Mode 2: Trim at -40dB
            adjustedEnd = findDb40EndPoint(sliceStart, nextSliceStart);
        }
        else // mode == 2
        {
            // Mode 3: Smart Trim (quietest point)
            adjustedEnd = findQuietestPointInTail(sliceStart, nextSliceStart);
        }

        // Move the next slice's start position to this adjusted end
        // This effectively shortens the current slice
        if (adjustedEnd < nextSliceStart && adjustedEnd > sliceStart)
        {
            slicePoints[i + 1].samplePosition = adjustedEnd;
        }
    }
}

//==============================================================================
bool SlicerAudioProcessor::isSlicePlaying(int sliceIndex) const
{
    // (Aquanode 7.0.1) any voice playing it - the random stream's too
    if (sliceIndex < 0)
        return false;
    for (const auto& s : shownSlice)
        if (s.load(std::memory_order_relaxed) == sliceIndex)
            return true;
    return false;
}

void SlicerAudioProcessor::getPlayingSlices(std::vector<int>& out) const
{
    out.clear();
    for (const auto& s : shownSlice)
    {
        const int i = s.load(std::memory_order_relaxed);
        if (i >= 0 && std::find(out.begin(), out.end(), i) == out.end())
            out.push_back(i);
    }
}

//==============================================================================
bool SlicerAudioProcessor::exportSlicesToDisc(const juce::File& outputFolder)
{
    if (!hasSample() || slicePoints.empty())
        return false;

    if (!outputFolder.exists())
        outputFolder.createDirectory();

    // Setup FLAC format writer
    juce::FlacAudioFormat flacFormat;

    // Target sample rate
    const double targetSampleRate = 48000.0;

    // Get parameters
    float fadeoutMs = parameters.getRawParameterValue("fadeoutMs")->load();
    bool reverseMode = parameters.getRawParameterValue("reverseMode")->load() > 0.5f;
    float playbackSpeed = parameters.getRawParameterValue("playbackSpeed")->load(); // <--- NEW: Get speed

    int regionEnd = getRegionEnd();
    lastExportCount = 0;   // (7.1.2) how many files were written - a folder that took none is no success

    // Export each slice
    for (size_t i = 0; i < slicePoints.size(); ++i)
    {
        if (!slicePoints[i].active)
            continue;

        int sliceStart = slicePoints[i].samplePosition;
        int sliceEnd;

        // Slice positions are already adjusted by applySliceEndMode
        if (i + 1 < slicePoints.size())
            sliceEnd = slicePoints[i + 1].samplePosition;
        else
            sliceEnd = regionEnd;

        int sourceLength = sliceEnd - sliceStart;

        if (sourceLength <= 0)
            continue;

        // (Aquanode 7.0.2) Clean: one band-limited pass (slicer_hq) from the file's own rate, at
        // Speed, to the 48 kHz written - the slice keeps its pitch, its tempo and its highs. (Speed
        // 2: half as long; 0.5: twice.) Lo-Fi: as before - Speed file samples a sample, linear, then
        // from the output's rate to 48 kHz
        const bool loFi = isLoFi();
        const double exportStep = (double)playbackSpeed * loadedSampleRate / targetSampleRate;
        int outputLength = loFi ? (int)(sourceLength / playbackSpeed) : (int)(sourceLength / exportStep);

        if (outputLength <= 0)
            continue;

        // Create a buffer for this slice with the NEW length
        juce::AudioBuffer<float> sliceBuffer(sampleBuffer.getNumChannels(), outputLength);

        if (loFi)
        {
            for (int ch = 0; ch < sampleBuffer.getNumChannels(); ++ch)
            {
                const float* srcData = sampleBuffer.getReadPointer(ch);
                float* destData = sliceBuffer.getWritePointer(ch);

                for (int s = 0; s < outputLength; ++s)
                {
                    // Calculate position in source buffer
                    double srcPos = sliceStart + (s * playbackSpeed);

                    // Linear Interpolation (consistent with processBlock)
                    int p1 = (int)srcPos;
                    int p2 = p1 + 1;
                    float frac = (float)(srcPos - p1);

                    // Boundary checks
                    if (p1 >= sampleBuffer.getNumSamples()) p1 = sampleBuffer.getNumSamples() - 1;
                    if (p2 >= sampleBuffer.getNumSamples()) p2 = sampleBuffer.getNumSamples() - 1;

                    destData[s] = srcData[p1] + frac * (srcData[p2] - srcData[p1]);
                }
            }
        }
        else
        {
            float weights[slicer_hq::kMaxTaps];
            for (int s = 0; s < outputLength; ++s)
            {
                const double srcPos = sliceStart + s * exportStep;
                int first = 0;
                const int count = slicer_hq::weightsFor(srcPos, exportStep, first, weights);
                for (int ch = 0; ch < sampleBuffer.getNumChannels(); ++ch)
                    sliceBuffer.setSample(ch, s, slicer_hq::apply(sampleBuffer.getReadPointer(ch), sampleBuffer.getNumSamples(),
                                                                  first, weights, count));
            }
        }

        // Reverse the buffer if reverse mode is enabled
        // Note: We now use outputLength instead of sliceLength
        if (reverseMode)
        {
            for (int ch = 0; ch < sliceBuffer.getNumChannels(); ++ch)
            {
                float* channelData = sliceBuffer.getWritePointer(ch);
                std::reverse(channelData, channelData + outputLength);
            }
        }

        // Calculate fadeout length in samples (convert ms to samples at target rate)
        // Use outputLength for bounds check
        int fadeoutSamples = (int)((fadeoutMs / 1000.0f) * targetSampleRate);
        fadeoutSamples = juce::jmin(fadeoutSamples, outputLength / 2);

        // Apply fadeout to prevent clicks
        for (int s = outputLength - fadeoutSamples; s < outputLength; ++s)
        {
            if (s < 0) continue;
            float gain = (float)(outputLength - s) / fadeoutSamples;
            for (int ch = 0; ch < sliceBuffer.getNumChannels(); ++ch)
            {
                sliceBuffer.setSample(ch, s, sliceBuffer.getSample(ch, s) * gain);
            }
        }

        // Calculate MIDI note for filename
        int midiNote = 36 + i; // C2 = 36
        static const char* noteNames[] = { "C", "Cs", "D", "Ds", "E", "F",
                                           "Fs", "G", "Gs", "A", "As", "B" };

        int octave = (midiNote / 12) - 1;
        int noteIndex = midiNote % 12;

        // Create filename
        juce::String filename = juce::String("slice_") +
            juce::String(i + 1).paddedLeft('0', 3) +
            juce::String("_") +
            juce::String(noteNames[noteIndex]) +
            juce::String(octave) +
            juce::String(".flac");

        juce::File outputFile = outputFolder.getChildFile(filename);

        // Delete if exists
        if (outputFile.exists())
            outputFile.deleteFile();

        // Create output stream
        std::unique_ptr<juce::FileOutputStream> outputStream(outputFile.createOutputStream());

        if (outputStream == nullptr)
            continue;

        // Create FLAC writer
        juce::StringPairArray metadataValues;
        std::unique_ptr<juce::AudioFormatWriter> writer;

        writer.reset(flacFormat.createWriterFor(outputStream.get(),
            targetSampleRate,
            sliceBuffer.getNumChannels(),
            24,
            metadataValues,
            8));

        if (writer != nullptr)
        {
            outputStream.release(); // Writer takes ownership

            if (loFi && getSampleRate() > 0.0 && targetSampleRate != getSampleRate())
            {
                // Lo-Fi: resampled from the output's rate to 48 kHz, linear, as before
                double ratio = targetSampleRate / getSampleRate();
                int newResampledLength = (int)(outputLength * ratio);

                juce::AudioBuffer<float> resampledBuffer(sliceBuffer.getNumChannels(), newResampledLength);

                for (int ch = 0; ch < sliceBuffer.getNumChannels(); ++ch)
                {
                    const float* source = sliceBuffer.getReadPointer(ch);
                    float* dest = resampledBuffer.getWritePointer(ch);

                    for (int j = 0; j < newResampledLength; ++j)
                    {
                        double sourcePos = j / ratio;
                        int pos1 = (int)sourcePos;
                        int pos2 = juce::jmin(pos1 + 1, outputLength - 1);
                        float frac = (float)(sourcePos - pos1);

                        dest[j] = source[pos1] * (1.0f - frac) + source[pos2] * frac;
                    }
                }

                writer->writeFromAudioSampleBuffer(resampledBuffer, 0, resampledBuffer.getNumSamples());
            }
            else
            {
                // (Clean: already at 48 kHz - read so above, from the file's own rate)
                writer->writeFromAudioSampleBuffer(sliceBuffer, 0, sliceBuffer.getNumSamples());
            }

            writer.reset();
            ++lastExportCount;
        }
    }

    return lastExportCount > 0;
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SlicerAudioProcessor();
}