#pragma once
#include <JuceHeader.h>
// (7.0.3) Scale Lock for the Piano Roll and the MPE Piano Roll: the scales, the nearest note of one,
// and the Scale dropdown's menu. Type 0 is Off; type t is scales()[t - 1], on its root (0 = C).
// A pitch between two notes of the scale goes to the nearer one; exactly between them, down.
namespace aquanode::rollscale
{
    struct Scale
    {
        const char* name;
        const char* shortName;
        int size;
        int steps[12];
    };

    inline const std::vector<Scale>& scales()
    {
        static const std::vector<Scale> s {
            { "Major",              "Major",   7, { 0, 2, 4, 5, 7, 9, 11 } },
            { "Minor",              "Minor",   7, { 0, 2, 3, 5, 7, 8, 10 } },
            { "Harmonic Minor",     "Harm Min", 7, { 0, 2, 3, 5, 7, 8, 11 } },
            { "Melodic Minor",      "Mel Min", 7, { 0, 2, 3, 5, 7, 9, 11 } },
            { "Dorian",             "Dorian",  7, { 0, 2, 3, 5, 7, 9, 10 } },
            { "Phrygian",           "Phryg",   7, { 0, 1, 3, 5, 7, 8, 10 } },
            { "Lydian",             "Lydian",  7, { 0, 2, 4, 6, 7, 9, 11 } },
            { "Mixolydian",         "Mixo",    7, { 0, 2, 4, 5, 7, 9, 10 } },
            { "Locrian",            "Locrian", 7, { 0, 1, 3, 5, 6, 8, 10 } },
            { "Phrygian Dominant",  "Phr Dom", 7, { 0, 1, 4, 5, 7, 8, 10 } },
            { "Hungarian Minor",    "Hung Min", 7, { 0, 2, 3, 6, 7, 8, 11 } },
            { "Major Pentatonic",   "Maj Pent", 5, { 0, 2, 4, 7, 9 } },
            { "Minor Pentatonic",   "Min Pent", 5, { 0, 3, 5, 7, 10 } },
            { "Blues",              "Blues",   6, { 0, 3, 5, 6, 7, 10 } },
            { "Japanese (In)",      "In",      5, { 0, 1, 5, 7, 8 } },
            { "Whole Tone",         "Whole",   6, { 0, 2, 4, 6, 8, 10 } },
            { "Diminished (H-W)",   "Dim",     8, { 0, 1, 3, 4, 6, 7, 9, 10 } },
        };
        return s;
    }

    inline int numTypes() { return (int) scales().size() + 1; }   // (with Off)

    inline juce::StringArray typeChoices()
    {
        juce::StringArray c { "Off" };
        for (const auto& s : scales())
            c.add (s.name);
        return c;
    }

    inline juce::StringArray rootChoices()
    {
        return { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    }

    inline bool isOn (int type) { return type >= 1 && type < numTypes(); }

    inline bool allows (int type, int root, int pitch)
    {
        if (! isOn (type))
            return true;
        const auto& s = scales()[(size_t) (type - 1)];
        const int pc = ((pitch - root) % 12 + 12) % 12;
        for (int i = 0; i < s.size; ++i)
            if (s.steps[i] == pc)
                return true;
        return false;
    }

    // the nearest note of the scale (a tie: the lower), kept on the keyboard
    inline int nearest (int type, int root, int pitch)
    {
        if (! isOn (type))
            return pitch;
        for (int d = 0; d <= 12; ++d)
        {
            if (pitch - d >= 0 && allows (type, root, pitch - d)) return pitch - d;
            if (pitch + d <= 127 && allows (type, root, pitch + d)) return pitch + d;
        }
        return juce::jlimit (0, 127, pitch);
    }

    // the same for a pitch between the keys (the MPE roll's): a whole note of the scale
    inline double nearest (int type, int root, double pitch)
    {
        if (! isOn (type))
            return pitch;
        const int below = (int) std::floor (pitch + 1.0e-9);
        int best = nearest (type, root, juce::jlimit (0, 127, below));
        double bestDistance = std::abs (pitch - best);
        for (int k = below - 12; k <= below + 13; ++k)
            if (k >= 0 && k <= 127 && allows (type, root, k))
            {
                const double d = std::abs (pitch - k);
                if (d < bestDistance - 1.0e-9) { best = k; bestDistance = d; }
            }
        return (double) best;
    }

    // what the dropdown shows: "Scale" while off, else the root and the scale ("D Dorian")
    inline juce::String label (int type, int root)
    {
        if (! isOn (type))
            return "Scale";
        return rootChoices()[juce::jlimit (0, 11, root)] + " " + scales()[(size_t) (type - 1)].shortName;
    }

    // the dropdown's menu: Off, the root notes, the scales (ids: 1 Off, 100 + root, 200 + type)
    enum MenuIds { kOffId = 1, kRootBase = 100, kTypeBase = 200 };
    inline void fillMenu (juce::PopupMenu& m, int type, int root)
    {
        m.addItem (kOffId, "Off (any note)", true, ! isOn (type));
        m.addSectionHeader ("Root");
        juce::PopupMenu roots;
        const auto names = rootChoices();
        for (int r = 0; r < 12; ++r)
            roots.addItem (kRootBase + r, names[r], true, r == root);
        m.addSubMenu ("Root: " + names[juce::jlimit (0, 11, root)], roots);
        m.addSectionHeader ("Scale");
        for (int t = 1; t < numTypes(); ++t)
            m.addItem (kTypeBase + t, scales()[(size_t) (t - 1)].name, true, t == type);
    }
}
