#include "StateMorphModule.h"

using namespace aquanode;

ModuleDescriptor StateMorphModule::descriptor()
{
    ModuleDescriptor d;
    d.typeId = "util.statemorph";
    d.displayName = "State Morph";
    d.description =
        "One knob from one sound of the whole patch to another: Store A, change the patch to your liking, Store B - "
        "then Morph moves every knob that differs between the two, from A (0 %) to B (100 %). Frequencies glide in "
        "equal steps of pitch, stepped knobs in their steps, and a choice (a waveform, a filter type) switches at the "
        "middle. Cable an LFO or an envelope into Morph to travel between the two sounds; Morph Out sends where it "
        "is (0..1). Buttons, cables, Voices and modules added after a store stay as they are. A knob turned by hand "
        "stays where it was put until Morph moves again. Recall A / B: the patch to that state. The two states are "
        "saved with the patch.";
    d.section = ModuleSection::Utility;
    d.searchKeywords = "state morph snapshot a b morph preset interpolate scene crossfade mutate";
    d.sockets = { unipolarOut ("morphOut", "Morph Out") };
    d.params = { makeRotary ("morph", "Morph", 0.0f, 100.0f, 0.0f, 0, "%") };
    return d;
}

void StateMorphModule::attachTo (AquanodeModularAudioProcessor* p)
{
    patch = p;
    primed = false;
    if (patch != nullptr && ! isTimerRunning())
        startTimerHz (30);
}

void StateMorphModule::processSample (const StereoFrame*, StereoFrame* outputs)
{
    const float t = juce::jlimit (0.0f, 1.0f, param (pMorph) * 0.01f);
    outputs[0] = { t, t };
    live.store (t, std::memory_order_relaxed);
    samplesRun.store (samplesRun.load (std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

bool StateMorphModule::isSettled() const
{
    if (patch == nullptr || ! hasA || ! hasB || ! primed)
        return true;
    return std::abs (juce::jlimit (0.0f, 1.0f, getParameter ("morph") * 0.01f) - appliedBase) < 1.0e-4f;
}

float StateMorphModule::shownPosition() const
{
    return applied >= 0.0f ? applied : juce::jlimit (0.0f, 1.0f, getParameter ("morph") * 0.01f);
}

void StateMorphModule::store (bool second)
{
    if (patch == nullptr)
        return;
    (second ? b : a) = statemorph::capture (*patch);
    (second ? hasB : hasA) = true;
    // the patch is that state now: Morph says so (and moves nothing for it)
    applied = appliedBase = second ? 1.0f : 0.0f;
    setParameter ("morph", second ? 100.0f : 0.0f);
    primed = true;
    stateChanged();
}

void StateMorphModule::recall (bool second)
{
    if (patch == nullptr || ! has (second))
        return;
    const auto& s = second ? b : a;
    statemorph::apply (*patch, s, s, 0.0f);
    applied = appliedBase = second ? 1.0f : 0.0f;
    setParameter ("morph", second ? 100.0f : 0.0f);
    primed = true;
    movedSerial.fetch_add (1);
    crossedMiddle.store (true);
}

int StateMorphModule::differingKnobs() const
{
    int n = 0;
    for (const auto& [id, knobs] : driven)
        n += (int) knobs.size();
    return n;
}

void StateMorphModule::stateChanged()
{
    driven = hasA && hasB ? statemorph::differing (a, b) : std::map<int, std::set<juce::String>>();
    juce::XmlElement root ("STATEMORPH");
    if (hasA) statemorph::write (a, *root.createNewChildElement ("A"));
    if (hasB) statemorph::write (b, *root.createNewChildElement ("B"));
    savedText = (hasA || hasB) ? root.toString (juce::XmlElement::TextFormat().singleLine().withoutHeader()) : juce::String();
}

void StateMorphModule::loadCustomState (const juce::String& text)
{
    a = {}; b = {};
    hasA = hasB = false;
    if (auto xml = juce::parseXML (text); xml != nullptr && xml->hasTagName ("STATEMORPH"))
    {
        if (auto* e = xml->getChildByName ("A")) { a = statemorph::read (*e); hasA = true; }
        if (auto* e = xml->getChildByName ("B")) { b = statemorph::read (*e); hasB = true; }
    }
    primed = false;   // (what was loaded is what plays: nothing moved for it)
    stateChanged();
}

void StateMorphModule::timerCallback()
{
    if (patch == nullptr)
        return;
    // with the audio running, Morph with what is cabled into it; without, the knob
    const auto n = samplesRun.load (std::memory_order_relaxed);
    const float t = n != samplesSeen ? live.load (std::memory_order_relaxed)
                                     : juce::jlimit (0.0f, 1.0f, getParameter ("morph") * 0.01f);
    samplesSeen = n;
    const float base = juce::jlimit (0.0f, 1.0f, getParameter ("morph") * 0.01f);
    if (! primed)
    {
        applied = t;
        appliedBase = base;
        primed = true;
        return;
    }
    if (! hasA || ! hasB || std::abs (t - applied) < 1.0e-4f)
    {
        appliedBase = base;
        return;
    }
    const bool crossed = (applied < 0.5f) != (t < 0.5f);
    applied = t;
    appliedBase = base;
    if (statemorph::apply (*patch, a, b, t))
    {
        if (crossed) crossedMiddle.store (true);
        movedSerial.fetch_add (1);
    }
}

//==============================================================================
// the card: Store A / B, Recall A / B, and what is stored
namespace
{
    class StateMorphView : public juce::Component, public ExtraContentParamListener, private juce::Timer
    {
    public:
        explicit StateMorphView (StateMorphModule& m) : weak (&m), raw (&m)
        {
            for (auto* bt : { &storeA, &storeB, &recallA, &recallB })
            {
                addAndMakeVisible (*bt);
                bt->setColour (juce::TextButton::buttonColourId, juce::Colour (0xff2a3038));
                bt->setColour (juce::TextButton::textColourOffId, juce::Colours::white);
            }
            storeA.setTooltip ("The patch as it is now becomes A (Morph goes to 0 %)");
            storeB.setTooltip ("The patch as it is now becomes B (Morph goes to 100 %)");
            recallA.setTooltip ("Every knob back to A");
            recallB.setTooltip ("Every knob to B");
            storeA.onClick = [this] { if (auto* p = mod()) { p->store (false); changed (false); } };
            storeB.onClick = [this] { if (auto* p = mod()) { p->store (true); changed (false); } };
            recallA.onClick = [this] { if (auto* p = mod()) { p->recall (false); changed (true); } };
            recallB.onClick = [this] { if (auto* p = mod()) { p->recall (true); changed (true); } };
            refresh();
            startTimerHz (30);
        }

        void resized() override
        {
            // Store A | Store B over Recall A | Recall B
            auto r = getLocalBounds().reduced (4, 2);
            for (auto pair : { std::pair<juce::Button*, juce::Button*> { &storeA, &storeB }, { &recallA, &recallB } })
            {
                auto row = r.removeFromTop (24);
                const int w = (row.getWidth() - 4) / 2;
                pair.first->setBounds (row.removeFromLeft (w));
                pair.second->setBounds (row.withTrimmedLeft (4));
                r.removeFromTop (3);
            }
        }

        void paint (juce::Graphics& g) override
        {
            auto* m = mod();
            if (m == nullptr) return;
            auto r = getLocalBounds().reduced (6, 2).withTrimmedTop (58).toFloat();
            const auto bar = r.removeFromTop (8.0f);
            g.setColour (juce::Colours::black.withAlpha (0.45f));
            g.fillRoundedRectangle (bar, 3.0f);
            const float t = m->shownPosition();
            g.setColour (juce::Colour (0xff8dffb0).withAlpha (0.8f));
            g.fillRoundedRectangle (bar.withWidth (juce::jmax (4.0f, bar.getWidth() * t)), 3.0f);
            g.setColour (juce::Colours::white.withAlpha (0.75f));
            g.setFont (juce::Font (juce::FontOptions (11.0f)));
            juce::String s;
            if (! m->has (false) && ! m->has (true)) s = "Store A, change the patch, Store B";
            else if (! m->has (true))               s = "A stored - now Store B";
            else if (! m->has (false))              s = "B stored - now Store A";
            else
            {
                const int n = m->differingKnobs();
                s = n == 0 ? juce::String ("A and B are the same") : "Morph moves " + juce::String (n) + (n == 1 ? " knob" : " knobs");
            }
            g.drawText (s, r.withTrimmedTop (2.0f), juce::Justification::centredLeft);
        }

    private:
        StateMorphModule* mod() const { return weak.get() != nullptr ? raw : nullptr; }

        void refresh()
        {
            auto* m = mod();
            recallA.setEnabled (m != nullptr && m->has (false));
            recallB.setEnabled (m != nullptr && m->has (true));
            repaint();
        }

        // its own Morph knob moved (a store, a recall); everything else too, after a recall
        void changed (bool everything)
        {
            refresh();
            if (everything) seenSerial = ~0u;   // (the timer tells the cards)
            if (paramValuesChangedByContent) paramValuesChangedByContent();
        }

        void timerCallback() override
        {
            auto* m = mod();
            if (m == nullptr) return;
            const auto serial = m->movedSerial.load();
            if (serial != seenSerial)
            {
                seenSerial = serial;
                // the other cards' knobs follow (a choice switched: their layouts too)
                const bool relayout = m->crossedMiddle.exchange (false);
                if (patchValuesChangedByContent) patchValuesChangedByContent (relayout);
            }
            const float t = m->shownPosition();
            if (std::abs (t - shownT) > 0.002f) { shownT = t; repaint(); }
        }

        juce::WeakReference<SynthModule> weak;
        StateMorphModule* raw;
        juce::TextButton storeA { "Store A" }, storeB { "Store B" }, recallA { "Recall A" }, recallB { "Recall B" };
        juce::uint32 seenSerial { 0 };
        float shownT { -1.0f };
    };
}

std::unique_ptr<juce::Component> StateMorphModule::createExtraContentComponent()
{
    return std::make_unique<StateMorphView> (*this);
}

AQUANODE_REGISTER_MODULE (StateMorphModule, StateMorphModule::descriptor)
