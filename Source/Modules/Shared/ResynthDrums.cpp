//==============================================================================
// The fitted resynthesized drums (7.1.4, refitted 7.1.5, the breaks again in 7.1.6): the models of ResynthDrumData.inl,
// read once into ResynthDrums.h's Model, with their names and the tabla's bols.
//==============================================================================
#include "ResynthDrums.h"
#include "ResynthDrumData.inl"
#include <algorithm>
#include <map>

namespace aquanode::resynthdrums
{
    namespace
    {
        struct Banks
        {
            std::vector<Model> models[3];
            std::vector<std::string> names[3];
            std::vector<float> levels[3];
            std::map<std::string, std::vector<int>> groups;

            Banks()
            {
                for (const auto& e : data::kEntries)
                {
                    const std::string bank (e.bank);
                    const int b = bank == "break1" ? 0 : (bank == "break2" ? 1 : 2);
                    Model m;
                    if (! parseModel (e.values, e.count, m)) continue;
                    // loudness: the partials' and bands' peaks, as powers
                    double pw = 0.0;
                    for (const auto& h : m.hits)
                    {
                        for (const auto& p : h.partials)
                            pw += std::pow (10.0, *std::max_element (p.env.begin(), p.env.end()) / 10.0);
                        // (each band's peak; a layout of finer bands counts as the same power spread wider)
                        double bands = 0.0;
                        for (int b = 0; b < m.nBands(); ++b)
                            bands += std::pow (10.0, *std::max_element (h.noiseEnv (b), h.noiseEnv (b) + h.nT) / 10.0);
                        pw += bands * 32.0 / (double) m.nBands();
                    }
                    models[b].push_back (std::move (m));
                    names[b].push_back (e.name);
                    levels[b].push_back ((float) (10.0 * std::log10 (pw + 1.0e-20)));
                }
                for (int i = 0; i < (int) names[2].size(); ++i)
                {
                    const auto& n = names[2][(size_t) i];
                    groups[n.substr (0, n.find_last_of (' '))].push_back (i);
                }
                for (auto& g : groups)
                    std::sort (g.second.begin(), g.second.end(), [this] (int a, int c) { return levels[2][(size_t) a] < levels[2][(size_t) c]; });
            }
        };

        const Banks& banks() { static const Banks b; return b; }
        int bi (Bank b) { return (int) b; }
    }

    int numSounds (Bank b) { return (int) banks().models[bi (b)].size(); }

    const Model& sound (Bank b, int index)
    {
        static const Model none;
        const auto& v = banks().models[bi (b)];
        return index >= 0 && index < (int) v.size() ? v[(size_t) index] : none;
    }

    const char* soundName (Bank b, int index)
    {
        const auto& v = banks().names[bi (b)];
        return index >= 0 && index < (int) v.size() ? v[(size_t) index].c_str() : "";
    }

    float soundLevel (Bank b, int index)
    {
        const auto& v = banks().levels[bi (b)];
        return index >= 0 && index < (int) v.size() ? v[(size_t) index] : -120.0f;
    }

    const std::vector<int>& tablaGroup (const std::string& bol)
    {
        static const std::vector<int> none;
        const auto& g = banks().groups;
        auto it = g.find (bol);
        return it != g.end() ? it->second : none;
    }
}
