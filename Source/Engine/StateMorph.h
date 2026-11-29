#pragma once
#include "PluginProcessor.h"
#include <map>
#include <set>
//==============================================================================
// (7.0.3) State Morph: every knob of the patch between two stored states of it - the
// Mutator strip's A <-> B and the State Morph module (Utility). A choice (a combo, a
// stepped list) is A's below the middle and B's from it; a stepped knob glides in its
// steps, a logarithmic one (a frequency) in equal ratios, the rest in a straight line.
// Buttons, routing switches, hidden settings (a card's size), Voices, a roll's play
// state, modules missing from either state (or another module under the same number
// since), and the State Morph modules themselves are left as they are.
//==============================================================================
namespace aquanode::statemorph
{
    struct State
    {
        std::map<int, std::map<juce::String, float>> values;   // instance id -> knob id -> value
        std::map<int, juce::String> types;                     // instance id -> the module's type then
    };

    inline bool skipsModule (const ModuleDescriptor& d) { return d.typeId == "util.statemorph"; }

    inline bool morphs (const ModuleDescriptor& d, const ParamSpec& p)
    {
        if (p.type == ParamType::Button || p.affectsRouting || p.calibration || p.hidden)
            return false;
        if (p.id == "voices")
            return false;   // a polyphony setting, not a sound
        // transport and what a controller was left at, not the sound
        if ((d.typeId == "util.pianoroll" || d.typeId == "util.mperoll") && p.id == "playing")
            return false;
        if (d.typeId == "osc.acid303" && p.id == "running")
            return false;
        if (d.typeId == "io.midilearn" && (p.id == "source" || p.id == "value" || p.id == "active"))
            return false;
        return true;
    }

    inline State capture (const AquanodeModularAudioProcessor& patch)
    {
        State s;
        for (const int id : patch.getModuleIds())
            if (auto* inst = patch.getInstance (id); inst != nullptr && ! skipsModule (inst->descriptor()))
            {
                s.types[id] = inst->descriptor().typeId;
                auto& values = s.values[id];
                for (const auto& p : inst->descriptor().params)
                    if (morphs (inst->descriptor(), p))
                        values[p.id] = inst->dsp->getParameter (p.id);
            }
        return s;
    }

    // one knob t of the way from a to b
    inline float blend (const ParamSpec& p, float a, float b, float t)
    {
        if (p.type == ParamType::Combo || p.type == ParamType::RotarySteppedList || ! p.choices.isEmpty())
            return t < 0.5f ? a : b;
        float v = 0.0f;
        if (p.logarithmic && p.minValue > 0.0f && a > 0.0f && b > 0.0f)
            v = a * std::pow (b / a, t);
        else
            v = a + (b - a) * t;
        if (p.interval > 0.0f)
            v = p.minValue + std::round ((v - p.minValue) / p.interval) * p.interval;
        return juce::jlimit (juce::jmin (p.minValue, p.maxValue), juce::jmax (p.minValue, p.maxValue), v);
    }

    inline bool sameModule (const State& s, int id, const juce::String& type)
    {
        const auto it = s.types.find (id);
        return it == s.types.end() || it->second == type;
    }

    // the knobs that differ between a and b (what a morph moves)
    inline std::map<int, std::set<juce::String>> differing (const State& a, const State& b)
    {
        std::map<int, std::set<juce::String>> d;
        for (const auto& [id, valuesA] : a.values)
            if (const auto itB = b.values.find (id); itB != b.values.end())
                for (const auto& [paramId, va] : valuesA)
                    if (const auto vb = itB->second.find (paramId); vb != itB->second.end() && std::abs (vb->second - va) > 1.0e-6f)
                        d[id].insert (paramId);
        return d;
    }

    // the patch t of the way from a to b (0: a, 1: b) - message thread; true if a knob moved
    inline bool apply (AquanodeModularAudioProcessor& patch, const State& a, const State& b, float t)
    {
        t = juce::jlimit (0.0f, 1.0f, t);
        bool moved = false;
        for (const auto& [id, valuesA] : a.values)
        {
            const auto itB = b.values.find (id);
            auto* inst = patch.getInstance (id);
            if (itB == b.values.end() || inst == nullptr || skipsModule (inst->descriptor()))
                continue;
            const auto& type = inst->descriptor().typeId;
            if (! sameModule (a, id, type) || ! sameModule (b, id, type))
                continue;
            for (const auto& p : inst->descriptor().params)
            {
                if (! morphs (inst->descriptor(), p))
                    continue;
                const auto va = valuesA.find (p.id);
                const auto vb = itB->second.find (p.id);
                if (va == valuesA.end() || vb == itB->second.end())
                    continue;
                const float v = blend (p, va->second, vb->second, t);
                if (std::abs (v - inst->dsp->getParameter (p.id)) > 1.0e-6f * juce::jmax (1.0f, std::abs (v)))
                {
                    inst->dsp->setParameter (p.id, v);
                    moved = true;
                }
            }
        }
        return moved;
    }

    // a state into an XML element, and back (saved with the State Morph module)
    inline void write (const State& s, juce::XmlElement& into)
    {
        for (const auto& [id, values] : s.values)
        {
            auto* m = into.createNewChildElement ("M");
            m->setAttribute ("id", id);
            if (const auto t = s.types.find (id); t != s.types.end())
                m->setAttribute ("type", t->second);
            for (const auto& [paramId, value] : values)
            {
                auto* p = m->createNewChildElement ("P");
                p->setAttribute ("n", paramId);
                p->setAttribute ("v", (double) value);
            }
        }
    }

    inline State read (const juce::XmlElement& from)
    {
        State s;
        for (auto* m : from.getChildWithTagNameIterator ("M"))
        {
            const int id = m->getIntAttribute ("id", -1);
            if (id < 0)
                continue;
            if (m->hasAttribute ("type"))
                s.types[id] = m->getStringAttribute ("type");
            auto& values = s.values[id];
            for (auto* p : m->getChildWithTagNameIterator ("P"))
                values[p->getStringAttribute ("n")] = (float) p->getDoubleAttribute ("v");
        }
        return s;
    }
}
