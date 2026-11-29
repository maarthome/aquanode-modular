//==============================================================================
// Live Pitch & Formant (7.0.4) - the sound as it comes in, at another pitch,
// with its formants (the colour of a voice, the body of an instrument) moved
// on their own.
//
// The Rubber Band Library's live shifter (its R3 engine made for this: a fixed
// block in, the same block out, nothing allocated while it plays): Quality
// Live (its short window) or Fine (the medium one, smoother on low and
// sustained sounds). Pitch in semitones and Fine in cents; Formant moves the
// formants from where they were (Formants Keep) or from where the pitch took
// them (Follow Pitch, the tape-speed kind). Mix (the dry sound delayed to
// match), Level.
//
// It comes out a little late (Live about 55 ms, Fine about 65 ms at 48 kHz,
// as Rubber Band works at the plain pitch - big shifts come a little later or
// sooner) and says so: the patch, and a DAW, line everything else up with it.
// The delay is the one at the plain pitch and stays put while the pitch moves,
// so a modulated Pitch never shifts the rest of the patch about.
//
// Global. Input: Audio In. Output: Audio Out.
//==============================================================================
#include "../../Core/ModuleCore.h"
#include "../../../Plugins/AudioStretcher/Code/Rubberband/rubberband/RubberBandLiveShifter.h"

using namespace aquanode;

class LivePitchFormantModule final : public SynthModule
{
public:
    enum P { pPitch = 0, pFine, pFormant, pFormants, pQuality, pMix, pLevel };

    static constexpr int kRing = 1 << 14;   // the dry delay (enough for 192 kHz)

    void prepare (double sr) override
    {
        SynthModule::prepare (sr);
        const auto rate = (size_t) juce::roundToInt (sr);
        if (preparedRate != rate)
        {
            using LS = RubberBand::RubberBandLiveShifter;
            const auto base = LS::OptionChannelsTogether | LS::OptionFormantPreserved;
            shifters[0] = std::make_unique<LS> (rate, 2, base | LS::OptionWindowShort);    // Live
            shifters[1] = std::make_unique<LS> (rate, 2, base | LS::OptionWindowMedium);   // Fine
            preparedRate = rate;
            // each one's delay as it starts out, at the plain pitch (the same from then on, whatever
            // the pitch and whatever came before)
            for (int k = 0; k < 2; ++k)
            {
                shifters[k]->setPitchScale (1.0);
                shifters[k]->setFormantScale (1.0);
                delayOf[k] = (int) shifters[k]->getStartDelay();
            }
        }
        block = 1;
        for (auto& s : shifters)
            block = juce::jmax (block, (int) s->getBlockSize());
        for (auto& b : inBuf) b.assign ((size_t) block, 0.0f);
        for (auto& b : outBuf) b.assign ((size_t) block, 0.0f);
        for (auto& b : dry) b.assign ((size_t) kRing, 0.0f);
        reset();
    }

    void reset() override
    {
        if (shifters[0] == nullptr)
            return;
        restart (qualityNow());
        for (auto& b : dry) std::fill (b.begin(), b.end(), 0.0f);
        dryPos = 0;
    }

    int latencySamples() const override { return latency; }

    void processSample (const StereoFrame* inputs, StereoFrame* outputs) override
    {
        const float inL = inputs[0][0], inR = inputs[0][1];
        if (shifters[0] == nullptr)
        {
            outputs[0] = { inL, inR };
            return;
        }

        // a block out while the next goes in
        const float wl = outBuf[0][(size_t) inCount], wr = outBuf[1][(size_t) inCount];
        inBuf[0][(size_t) inCount] = inL;
        inBuf[1][(size_t) inCount] = inR;
        if (++inCount == block)
        {
            inCount = 0;
            const int q = qualityNow();
            if (q != active)
                restart (q);   // (a moment of silence while the other one starts)
            else
            {
                // (a fresh shifter's first block at the plain pitch: Rubber Band's live shifter
                // overruns its input when it starts out a whole two octaves up)
                if (fresh)
                    fresh = false;
                else
                    updateScales();
                const float* ins[2] = { inBuf[0].data(), inBuf[1].data() };
                float* outs[2] = { outBuf[0].data(), outBuf[1].data() };
                shifters[(size_t) active]->shift (ins, outs);
            }
        }

        dry[0][(size_t) dryPos] = inL;
        dry[1][(size_t) dryPos] = inR;
        const int dr = (dryPos - juce::jlimit (0, kRing - 1, latency)) & (kRing - 1);
        const float dL = dry[0][(size_t) dr], dR = dry[1][(size_t) dr];
        dryPos = (dryPos + 1) & (kRing - 1);

        const float mix = juce::jlimit (0.0f, 1.0f, param (pMix) * 0.01f), level = param (pLevel);
        outputs[0] = { (dL * (1.0f - mix) + wl * mix) * level, (dR * (1.0f - mix) + wr * mix) * level };
    }

    static ModuleDescriptor descriptor()
    {
        ModuleDescriptor d;
        d.typeId = "fx.livepitch";
        d.displayName = "Live Pitch & Formant";
        d.searchKeywords = "pitch formant shift live voice harmonizer rubber band transpose chipmunk monster";
        d.description =
            "The sound as it comes in, at another pitch, its formants - the colour of a voice, the body of an instrument - "
            "moved on their own: a voice an octave up that is still the same voice, or the same notes from a giant. Pitch "
            "(semitones) and Fine (cents); Formant moves the formants from where they were (Formants Keep) or from where the "
            "pitch took them (Follow Pitch, the tape-speed kind). Quality Live is a little sooner, Fine smoother on low and "
            "sustained sounds. The Rubber Band Library's live shifter, the R3 engine of AudioStretcher. It comes out a "
            "little late (about 55 / 65 ms) and says so, so the patch and a DAW line up with it; Mix delays the dry sound "
            "to match. Level.";
        d.section = ModuleSection::Effect;
        d.sidebarOrder = 61;
        d.sockets = { audioIn ("audioIn", "Audio In"), audioOut ("audioOut", "Audio Out") };
        d.params = {
            makeRotary ("pitch", "Pitch", -24.0f, 24.0f, 0.0f, 0, "st", false, 1.0f),   // whole semitones; Fine does the cents
            makeRotary ("fine", "Fine", -100.0f, 100.0f, 0.0f, 0, "ct"),
            makeRotary ("formant", "Formant", -12.0f, 12.0f, 0.0f, 0, "st"),
            makeCombo ("formants", "Formants", { "Keep", "Follow Pitch" }, 0, 1, 2).noMod(),
            makeCombo ("quality", "Quality", { "Live", "Fine" }, 0, 1, 2).noMod(),
            makeRotary ("mix", "Mix", 0.0f, 100.0f, 100.0f, 2, "%", false, 1.0f),
            makeRotary ("level", "Level", 0.0f, 1.0f, 1.0f, 2)
        };
        return d;
    }

private:
    int qualityNow() const { return juce::jlimit (0, 1, juce::roundToInt (param (pQuality))); }

    void updateScales()
    {
        const double semis = juce::jlimit (-24.0, 24.0, (double) param (pPitch) + param (pFine) * 0.01);
        const double pitch = std::pow (2.0, semis / 12.0);
        const double f = std::pow (2.0, juce::jlimit (-12.0, 12.0, (double) param (pFormant)) / 12.0);
        // where the formants end up against the sound that came in; the shifter's own
        // scale counts from where the pitch took them (1 = along with it)
        const double formantsTo = param (pFormants) > 0.5f ? f * pitch : f;
        const double formant = formantsTo / pitch;
        auto& s = *shifters[(size_t) active];
        if (std::abs (pitch - lastPitch) > 1.0e-7) { s.setPitchScale (pitch); lastPitch = pitch; }
        if (std::abs (formant - lastFormant) > 1.0e-7) { s.setFormantScale (formant); lastFormant = formant; }
    }

    void restart (int quality)
    {
        active = quality;
        auto& s = *shifters[(size_t) active];
        s.reset();
        s.setPitchScale (1.0);
        s.setFormantScale (1.0);
        lastPitch = lastFormant = 1.0;
        fresh = true;
        for (auto& b : outBuf) std::fill (b.begin(), b.end(), 0.0f);
        inCount = 0;
        // a block of its own (a block out while the next goes in) and the shifter's delay, at the plain pitch
        latency = block + delayOf[active];
    }

    std::unique_ptr<RubberBand::RubberBandLiveShifter> shifters[2];
    size_t preparedRate { 0 };
    int delayOf[2] { 0, 0 };
    int active { 0 }, block { 512 };
    std::vector<float> inBuf[2], outBuf[2], dry[2];
    int inCount { 0 }, dryPos { 0 }, latency { 0 };
    double lastPitch { -1.0 }, lastFormant { -1.0 };
    bool fresh { true };
};

AQUANODE_REGISTER_MODULE (LivePitchFormantModule, LivePitchFormantModule::descriptor)
