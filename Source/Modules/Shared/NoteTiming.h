#pragma once
// (7.0.3) CPU > Sample-accurate notes: one switch for the whole app (remembered, not part of a
// patch). On (the default): the plugins that used to take a block's notes all at its start
// (PhizmO, PhizmOsc, Resonate, SampleField, Granulate, Grainfreeze, Full Filter, Virtual DX7)
// render up to each note, which then starts - or retunes, or stops - on its own sample.
// Off: every one of them as it always was, every note at the block's start (a little less CPU
// in blocks with notes in them). The plugins read it through Plugins/Host/PluginPrelude.h, so
// always as ::aquanode::sampleAccurateNotes() (their sources sit inside namespaces of their own).
#include <atomic>

namespace aquanode
{
    inline std::atomic<bool>& sampleAccurateNotesEnabled()
    {
        static std::atomic<bool> on { true };
        return on;
    }
    inline bool sampleAccurateNotes() { return sampleAccurateNotesEnabled().load (std::memory_order_relaxed); }
}
