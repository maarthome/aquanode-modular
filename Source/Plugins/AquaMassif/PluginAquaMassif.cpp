// Massif, compiled into Aquanode Modular: the plugin's sources (in
// Source/Plugins/AquaMassif/Code - the DSP engine is header-only in massif/)
// inside namespace aqp_aquamassif (see PluginPrelude.h), and its GUI module.
#include "PluginAquaMassifConfig.h"

namespace aqp_aquamassif
{
    #include "Code/PluginProcessor.cpp"
    #include "Code/PluginEditor.cpp"
}

#include "../Host/PluginCatalog.h"

AQP_DEFINE_PLUGIN (AquaMassifGuiModule, "aquamassif", aqp_aquamassif)

// (7.0.3) a table sent here (the Wavetable Morph's Send to): oscillator 1's table for this sound
namespace
{
    const bool massifTablesTaken = aquanode::plugins::registerTableReceiver ("aquamassif", "oscillator 1",
        [] (juce::AudioProcessor& p, const std::vector<float>& frames, const juce::String& name) -> juce::String
    {
        auto* m = dynamic_cast<aqp_aquamassif::AquaMassifProcessor*> (&p);
        if (m == nullptr) return "it is not Massif";
        juce::String error;
        // (a name of its own: one like an original table's would take that table's place instead)
        const auto file = "Aquanode " + juce::File::createLegalFileName (name.isNotEmpty() ? name : juce::String ("Morph")) + ".wav";
        return m->loadOscTable (0, aquanode::plugins::tableAsWav (frames), file, error) >= 0 ? juce::String() : error;
    });
}

// the patch generator, for the Random Plugin Preset module: every sound type
// (Anything, then Super Random) and every genre; saved as a .massif preset
#include "../Host/RandomPresetSources.h"
namespace
{
    const bool massifRandomRegistered = aquanode::plugins::randompreset::registerSource ([]
    {
        aquanode::plugins::randompreset::Source s;
        s.pluginId = "aquamassif";
        s.name = "Massif";
        s.lists = []
        {
            namespace gen = aqp_aquamassif::massif::generator;
            aquanode::plugins::randompreset::Lists l;
            for (int t = 0; t <= gen::tAnything; ++t)
            {
                l.kinds.add (gen::typeName (t));
                const char* h = gen::sectionBefore (t);
                l.kindHeadings.add (h != nullptr ? juce::String (h) : juce::String());
            }
            l.kinds.add ("Super Random");
            l.defaultKind = gen::tAnything;
            for (int g = 0; g < gen::gNumGenres; ++g)
                l.genres.add (gen::genreName (g));
            l.defaultGenre = gen::gAny;
            return l;
        };
        s.roll = [] (juce::AudioProcessor& p, int kind, int genre, int, juce::uint32) -> juce::String
        {
            namespace gen = aqp_aquamassif::massif::generator;
            auto* m = dynamic_cast<aqp_aquamassif::AquaMassifProcessor*> (&p);
            if (m == nullptr)
                return {};
            const int type = kind > gen::tAnything ? -1 : juce::jlimit (0, (int) gen::tAnything, kind);
            return m->generatePatch (type, juce::jlimit (0, (int) gen::gNumGenres - 1, genre));
        };
        s.presetExtension = "massif";
        s.presetData = [] (juce::AudioProcessor& p, const juce::String& name, juce::MemoryBlock& out)
        {
            auto* m = dynamic_cast<aqp_aquamassif::AquaMassifProcessor*> (&p);
            if (m == nullptr)
                return false;
            if (name.isNotEmpty())
                m->extra.name = name.toStdString();
            out = m->presetData();
            return out.getSize() > 0;
        };
        return s;
    }());
}
