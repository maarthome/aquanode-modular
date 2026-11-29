//==============================================================================
// Trance Gate (7.1.7) - a step gate in time with the tempo.
//
// Up to 32 steps, each on or off, Rate long each (1/16 by default). An on step
// opens the gate at its start (Attack) and lets it close again (Release) once
// Length of the step has gone by, so three on steps in a row are three gates.
// Depth: how far the gate closes; Mix: the gated sound against the sound as it
// is. It counts steps at the patch's tempo from when it starts; Reset In (a
// Clock, or the kick's trigger) and the host starting to play put it back on
// step 1. Gate Out: the gate itself, for cables.
// The pattern it starts with is the rolling psytrance bass gate: in each beat
// the first sixteenth is shut (where the kick sits) and the three after it open.
// Global. Inputs: 0 = Audio In, 1 = Reset In. Outputs: 0 = Audio Out, 1 = Gate Out.
//==============================================================================
#include "../../Core/ModuleCore.h"

using namespace aquanode;

class TranceGateModule final : public SynthModule
{
public:
    static constexpr int kMaxSteps = 32;
    enum P { pRate = 0, pSteps, pAttack, pRelease, pLength, pDepth, pMix, pStep0 };

    // the pattern it ships with: off, on, on, on in every beat
    static bool psyStep (int i) { return (i % 4) != 0; }

    void reset() override
    {
        phase = 0.0; step = 0; level = 0.0f; from = 0.0f; ramp = 1.0f; open = false;
        lastReset = 0.0f; started = false;
        shownStep.store (0, std::memory_order_relaxed);
    }

    void processSample (const StereoFrame* inputs, StereoFrame* outputs) override
    {
        const int steps = juce::jlimit (1, kMaxSteps, (int) std::lround (param (pSteps)));

        // Reset In, or the host starting to play: back on step 1
        const float r = inputs[1][0];
        const bool playing = hostTransport.isPlaying;
        if ((r > 0.5f && lastReset <= 0.5f) || (playing && ! wasPlaying)) { phase = 0.0; step = 0; started = false; }
        lastReset = r;
        wasPlaying = playing;

        const double bpm = juce::jlimit (20.0, 400.0, tempoBpm > 1.0 ? tempoBpm : 120.0);
        const double stepSamples = juce::jmax (8.0, seqDivisionBeats ((int) std::lround (param (pRate))) * 60.0 / bpm * sampleRate);

        if (step >= steps) step = 0;
        const bool on = param (pStep0 + step) > 0.5f;
        if (! started)
        {
            started = true;
            setOpen (on);
        }
        // the gate: open from the step's start until Length of it has gone by
        const bool want = on && phase < juce::jlimit (0.05, 1.0, (double) param (pLength) * 0.01);
        if (want != open) setOpen (want);

        const float ms = open ? param (pAttack) : param (pRelease);
        const float inc = 1.0f / juce::jmax (1.0f, ms * 0.001f * (float) sampleRate);
        ramp = juce::jmin (1.0f, ramp + inc);
        const float s = ramp * ramp * (3.0f - 2.0f * ramp);            // (no corners: no clicks)
        level = from + ((open ? 1.0f : 0.0f) - from) * s;

        const float gain = 1.0f - param (pDepth) * 0.01f * (1.0f - level);
        const float mix = param (pMix) * 0.01f;
        const float g = 1.0f - mix + mix * gain;
        outputs[0] = { inputs[0][0] * g, inputs[0][1] * g };
        outputs[1] = { level, level };

        phase += 1.0 / stepSamples;
        if (phase >= 1.0)
        {
            phase -= std::floor (phase);
            step = (step + 1) % steps;
            const bool next = param (pStep0 + step) > 0.5f;
            if (next) setOpen (true);   // (a new gate: it opens again even right after the last one)
        }
        shownStep.store (step, std::memory_order_relaxed);
    }

    int currentStep() const { return shownStep.load (std::memory_order_relaxed); }

    std::unique_ptr<juce::Component> createExtraContentComponent() override;
    int extraContentHeight() const override { return 92; }

private:
    double phase { 0.0 };
    int step { 0 };
    float level { 0.0f }, from { 0.0f }, ramp { 1.0f }, lastReset { 0.0f };
    bool open { false }, wasPlaying { false }, started { false };
    std::atomic<int> shownStep { 0 };

    void setOpen (bool o)
    {
        // each ramp starts from where the gate is now
        from = level; ramp = 0.0f; open = o;
    }
};

//==============================================================================
// the steps, two rows of 16: tap to switch one, drag to paint a row of them;
// under them a few quick patterns and the pattern moved a step either way
class TranceGatePanel : public juce::Component, private juce::Timer
{
public:
    explicit TranceGatePanel (TranceGateModule& m) : module (&m) { startTimerHz (20); }

    void paint (juce::Graphics& g) override
    {
        auto* m = dynamic_cast<TranceGateModule*> (module.get());
        if (m == nullptr) return;
        const int steps = juce::jlimit (1, TranceGateModule::kMaxSteps, (int) std::lround (m->getParameter ("steps")));
        const int now = m->currentStep();
        g.setColour (juce::Colours::black.withAlpha (0.55f));
        g.fillRoundedRectangle (gridArea().toFloat(), 4.0f);
        for (int i = 0; i < TranceGateModule::kMaxSteps; ++i)
        {
            const auto c = cell (i).reduced (1.5f);
            const bool inUse = i < steps, on = m->getParameter ("st" + juce::String (i)) > 0.5f;
            auto col = on ? juce::Colour (0xff4fc3d9) : juce::Colours::white.withAlpha (0.10f);
            if (! inUse) col = col.withMultipliedAlpha (0.3f);
            g.setColour (col);
            g.fillRoundedRectangle (c, 2.5f);
            if (i % 4 == 0)
            {
                g.setColour (juce::Colours::white.withAlpha (inUse ? 0.35f : 0.12f));
                g.fillRect (c.getX(), c.getBottom() - 2.0f, c.getWidth(), 2.0f);
            }
            if (i == now && inUse)
            {
                g.setColour (juce::Colours::white.withAlpha (0.9f));
                g.drawRoundedRectangle (c, 2.5f, 1.5f);
            }
        }
        g.setFont (juce::FontOptions (11.0f));
        for (int b = 0; b < kButtons; ++b)
        {
            const auto r = button (b).toFloat().reduced (1.5f);
            g.setColour (juce::Colours::white.withAlpha (0.12f));
            g.fillRoundedRectangle (r, 3.0f);
            g.setColour (juce::Colours::white.withAlpha (0.8f));
            g.drawText (kButtonNames[b], r, juce::Justification::centred);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        for (int b = 0; b < kButtons; ++b)
            if (button (b).contains (e.getPosition())) { press (b); return; }
        const int i = stepAt (e.position);
        if (i < 0) return;
        auto* m = module.get();
        if (m == nullptr) return;
        paintValue = m->getParameter ("st" + juce::String (i)) > 0.5f ? 0.0f : 1.0f;
        m->setParameter ("st" + juce::String (i), paintValue);
        lastPainted = i;
        repaint();
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        const int i = stepAt (e.position);
        if (i < 0 || i == lastPainted || lastPainted < 0) return;
        if (auto* m = module.get()) m->setParameter ("st" + juce::String (i), paintValue);
        lastPainted = i;
        repaint();
    }

    void mouseUp (const juce::MouseEvent&) override { lastPainted = -1; }

private:
    static constexpr int kButtons = 6;
    static constexpr const char* kButtonNames[kButtons] = { "Psy", "All", "Clear", "Invert", "<", ">" };
    static constexpr int kButtonsH = 22;

    juce::WeakReference<SynthModule> module;
    float paintValue { 1.0f };
    int lastPainted { -1 };

    juce::Rectangle<int> gridArea() const { return getLocalBounds().withTrimmedBottom (kButtonsH + 4); }
    juce::Rectangle<float> cell (int i) const
    {
        const auto a = gridArea().toFloat().reduced (3.0f);
        const float w = a.getWidth() / 16.0f, h = a.getHeight() / 2.0f;
        return { a.getX() + (float) (i % 16) * w, a.getY() + (float) (i / 16) * h, w, h };
    }
    int stepAt (juce::Point<float> p) const
    {
        for (int i = 0; i < TranceGateModule::kMaxSteps; ++i)
            if (cell (i).contains (p)) return i;
        return -1;
    }
    juce::Rectangle<int> button (int b) const
    {
        const auto row = getLocalBounds().removeFromBottom (kButtonsH);
        const int w = row.getWidth() / kButtons;
        return { row.getX() + b * w, row.getY(), w, row.getHeight() };
    }

    void press (int b)
    {
        auto* m = module.get();
        if (m == nullptr) return;
        constexpr int n = TranceGateModule::kMaxSteps;
        bool cur[n];
        for (int i = 0; i < n; ++i) cur[i] = m->getParameter ("st" + juce::String (i)) > 0.5f;
        bool next[n];
        const int steps = juce::jlimit (1, n, (int) std::lround (m->getParameter ("steps")));
        for (int i = 0; i < n; ++i)
        {
            switch (b)
            {
                case 0:  next[i] = TranceGateModule::psyStep (i); break;
                case 1:  next[i] = true; break;
                case 2:  next[i] = false; break;
                case 3:  next[i] = ! cur[i]; break;
                // the pattern moved a step earlier or later, round the steps in use
                case 4:  next[i] = i < steps ? cur[(i + 1) % steps] : cur[i]; break;
                default: next[i] = i < steps ? cur[(i + steps - 1) % steps] : cur[i]; break;
            }
        }
        for (int i = 0; i < n; ++i)
            if (next[i] != cur[i]) m->setParameter ("st" + juce::String (i), next[i] ? 1.0f : 0.0f);
        repaint();
    }

    void timerCallback() override { repaint(); }
};

std::unique_ptr<juce::Component> TranceGateModule::createExtraContentComponent()
{
    return std::make_unique<TranceGatePanel> (*this);
}

static ModuleDescriptor tranceGateDescriptor()
{
    ModuleDescriptor d;
    d.typeId = "fx.trancegate";
    d.displayName = "Trance Gate";
    d.searchKeywords = "trance gate step gate rhythmic chop psytrance bass sidechain pattern tremolo";
    d.description =
        "A step gate in time with the tempo: up to 32 steps, each on or off (tap a step; drag to paint). "
        "An on step opens the gate (Attack) and closes it after Length of the step (Release). It starts with the "
        "psytrance bass gate: in each beat the kick's sixteenth shut, the next three open. Reset In and the host "
        "starting put it back on step 1; Gate Out carries the gate.";
    d.section = ModuleSection::Effect;
    d.sockets = { audioIn ("audioIn", "Audio In"), modIn ("resetIn", "Reset In"), audioOut ("audioOut", "Audio Out"),
                  unipolarOut ("gateOut", "Gate Out"), tempoIn() };
    d.params = {
        makeSteppedList ("rate", "Rate", seqDivisionChoices(), 8, 0),
        makeRotary ("steps", "Steps", 1.0f, 32.0f, 16.0f, 0, {}, false, 1.0f),
        makeRotary ("attack", "Attack", 0.1f, 100.0f, 1.0f, 0, "ms", true),
        makeRotary ("release", "Release", 1.0f, 500.0f, 15.0f, 0, "ms", true),
        makeRotary ("length", "Length", 5.0f, 100.0f, 65.0f, 1, "%", false, 1.0f),
        makeRotary ("depth", "Depth", 0.0f, 100.0f, 100.0f, 1, "%", false, 1.0f),
        makeRotary ("mix", "Mix", 0.0f, 100.0f, 100.0f, 1, "%", false, 1.0f)
    };
    for (int i = 0; i < TranceGateModule::kMaxSteps; ++i)
        d.params.push_back (makeRotary ("st" + juce::String (i), "Step " + juce::String (i + 1), 0.0f, 1.0f,
                                        TranceGateModule::psyStep (i) ? 1.0f : 0.0f, 9, {}, false, 1.0f).hide().noMod());
    return d;
}

AQUANODE_REGISTER_MODULE (TranceGateModule, tranceGateDescriptor)
