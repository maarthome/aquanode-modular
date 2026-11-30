// (7.1.7) Enhanced Vita: Vita's sources compiled a second time, in namespace aqp_vitae, with
// AQP_VITA_ENHANCED 1 - up to twelve oscillators, three samplers and fifteen filters, each in a
// list of its own on the synthesis page (scrolled, with a + to add one), a filter model drawn as a
// curve, and every effect up to three times in the chain. Its patches are Vita's own .vital files:
// a patch of the original opens on the first three oscillators, the sampler, two filters and one of
// each effect, sounding as it did. The original Vita (PluginVita.cpp) is compiled as it was.
#define AQP_VITA_ENHANCED 1
#define AQP_VITA_NS aqp_vitae
#include "PluginVitaConfig.h"
namespace aqp_phizmo
{
    int phizmoArchetypeCount();
    const char* phizmoArchetypeName (int);
    bool phizmoBuildTranswave (int archIdx, juce::int64 seed, juce::Random& rng, int numFrames, int cycleSamples,
                               std::vector<std::vector<float>>& frames, juce::String& label, juce::String& statusOut);
}
#include <complex>
#include <fstream>
#include <functional>
#include <cctype>
#include <cstring>
#include "Code/VitaBinaryData.h"   // namespace aqp_vita::BinaryData (one copy for both)

namespace aqp_vitae
{
    namespace BinaryData = aqp_vita::BinaryData;
    #include "Code/Source/common.cpp"
    #include "Code/Source/synthesis.cpp"
    #include "Code/Source/interface_look_and_feel.cpp"
    #include "Code/Source/interface_editor_components.cpp"
    #include "Code/Source/interface_editor_sections.cpp"
    #include "Code/Source/interface_editor_sections2.cpp"
    #include "Code/Source/interface_wavetable.cpp"
    #include "Code/Source/plugin.cpp"
}

#include "../Host/PluginCatalog.h"

AQP_DEFINE_PLUGIN (VitaEnhancedGuiModule, "vitae", aqp_vitae)

namespace aqp_vitafxe
{
    juce::AudioProcessor* createPluginFilter() { return aqp_vitae::createPluginFilterFx(); }
}
AQP_DEFINE_PLUGIN (VitaFxEnhancedGuiModule, "vitafxe", aqp_vitafxe)

// the sampler's Drum Loop and Chord: made as for the original (PluginVita.cpp)
void aqVitaMakeSample (int kind, juce::uint32 seed, std::function<void (juce::AudioBuffer<float>, double, juce::String)> done);
namespace
{
    const bool vitaeSampleMakerSet = []
    {
        aqp_vitae::aquanodeSampleMaker() = [] (int kind, juce::uint32 seed, aqp_vitae::SampleMadeFn done)
        {
            aqVitaMakeSample (kind, seed, std::move (done));
        };
        return true;
    }();

    // a table sent here (the Wavetable Morph's Send to): into oscillator 1, as for the original
    const bool vitaeTablesTaken = aquanode::plugins::registerTableReceiver ("vitae", "oscillator 1",
        [] (juce::AudioProcessor& p, const std::vector<float>& frames, const juce::String& name) -> juce::String
    {
        auto* v = dynamic_cast<aqp_vitae::SynthPlugin*> (&p);
        if (v == nullptr) return "it is not Enhanced Vita";
        if (frames.size() < 2048) return "the table is empty";
        auto table = aqp_vitae::VitaWavetables::fromFrames (name.toStdString(), frames);
        if (auto* gui = v->getGuiInterface(); gui != nullptr && gui->getGui() != nullptr)
            gui->getGui()->loadWavetable (0, table);
        else if (auto* creator = v->getWavetableCreator (0))
        {
            creator->jsonToState (table);
            creator->render();
        }
        return {};
    });
}

//==============================================================================
// Enhanced Vita for the Random Plugin Preset module: as the original's (PluginVita.cpp)
#include "../Host/RandomPresetSources.h"
namespace
{
    const bool vitaeRandomRegistered = aquanode::plugins::randompreset::registerSource ([]
    {
        namespace rp = aquanode::plugins::randompreset;
        rp::Source s;
        s.pluginId = "vitae";
        s.name = "Enhanced Vita";
        s.lists = []
        {
            rp::Lists l;
            l.kindHeadings.add ("Aquanode Soundscapes");
            l.kinds.add ("Any Soundscape");
            for (const auto& c : aqp_vitae::VitaSoundscapes::categories())
                l.kinds.add (juce::String (c));
            while (l.kindHeadings.size() < l.kinds.size()) l.kindHeadings.add ({});
            l.kindHeadings.add ("Generate (new presets)");
            for (const auto& k : aqp_vitae::VitaSoundscapes::generatorKinds())
                if (aqp_vitae::VitaSoundscapes::kindSize (k) > 0)
                    l.kinds.add ("Generate: " + juce::String (k));
            l.defaultKind = 0;
            return l;
        };
        s.roll = [] (juce::AudioProcessor& p, int kind, int, int, juce::uint32 seed) -> juce::String
        {
            auto* vita = dynamic_cast<aqp_vitae::SynthPlugin*> (&p);
            if (vita == nullptr)
                return {};
            const auto cats = aqp_vitae::VitaSoundscapes::categories();
            juce::Random rng ((juce::int64) seed);
            if (kind <= (int) cats.size())
            {
                // a soundscape: of any category (kind 0), or of one
                std::vector<int> pool;
                for (int i = 0; i < aqp_vitae::VitaSoundscapes::count(); ++i)
                    if (kind == 0 || aqp_vitae::VitaSoundscapes::category (i) == cats[(size_t) (kind - 1)])
                        pool.push_back (i);
                if (pool.empty())
                    return {};
                std::string error;
                const int idx = pool[(size_t) rng.nextInt ((int) pool.size())];
                if (! vita->loadSoundscape (idx, error))
                    return {};
                return juce::String (aqp_vitae::VitaSoundscapes::name (idx));
            }
            std::vector<std::string> gens;
            for (const auto& k : aqp_vitae::VitaSoundscapes::generatorKinds())
                if (aqp_vitae::VitaSoundscapes::kindSize (k) > 0)
                    gens.push_back (k);
            const int g = kind - 1 - (int) cats.size();
            if (g < 0 || g >= (int) gens.size())
                return {};
            vita->generateKind (gens[(size_t) g], seed == 0 ? 1u : (uint32_t) seed);
            return juce::String (vita->getPresetName());
        };
        s.presetExtension = juce::String (aqp_vitae::vital::kPresetExtension);
        s.presetData = [] (juce::AudioProcessor& p, const juce::String& name, juce::MemoryBlock& out)
        {
            auto* vita = dynamic_cast<aqp_vitae::SynthPlugin*> (&p);
            if (vita == nullptr)
                return false;
            auto j = vita->saveToJson();
            if (name.isNotEmpty())
                j["preset_name"] = name.toStdString();
            const auto text = j.dump();
            out.replaceAll (text.data(), text.size());
            return ! text.empty();
        };
        return s;
    }());
}

