#include "../../../Platform/AndroidDocuments.h"
#include "PianoRollModule.h"
#include "RollScales.h"

using namespace aquanode;

//==============================================================================
// construction / state
//==============================================================================
PianoRollModule::PianoRollModule()
{
    published = std::make_shared<const NoteList>();
    audioNotes = published;
    for (auto& e : activeEnd)
        e = -1.0;
    for (auto& e : recStart)
        e = -1.0;
}

PianoRollModule::~PianoRollModule() = default;

const juce::StringArray& PianoRollModule::gridChoices()
{
    static const juce::StringArray choices { "1/1", "1/2", "1/4", "1/8", "1/16", "1/32",
                                             "1/4T", "1/8T", "1/16T" };
    return choices;
}

double PianoRollModule::gridBeats() const
{
    static const double beats[] = { 4.0, 2.0, 1.0, 0.5, 0.25, 0.125,
                                    2.0 / 3.0, 1.0 / 3.0, 1.0 / 6.0 };
    return beats[juce::jlimit (0, 8, (int) std::lround (getParameter ("grid")))];
}

int PianoRollModule::numBars() const
{
    return juce::jlimit (1, kMaxBars, (int) std::lround (getParameter ("bars")));
}

void PianoRollModule::setNotes (NoteList newNotes)
{
    const double maxBeat = kMaxBars * kBeatsPerBar;

    newNotes.erase (std::remove_if (newNotes.begin(), newNotes.end(),
                        [maxBeat] (const PianoRollNote& n) { return n.start >= maxBeat || n.start < -1.0e-9; }),
                    newNotes.end());

    for (auto& n : newNotes)
    {
        n.start = juce::jmax (0.0, n.start);
        n.length = juce::jlimit (1.0 / 64.0, maxBeat - n.start, n.length);
        n.pitch = snapToScale (juce::jlimit (0, 127, n.pitch));   // (7.0.3: on the scale while one is chosen)
        n.velocity = juce::jlimit (0.01f, 1.0f, n.velocity);
    }

    std::stable_sort (newNotes.begin(), newNotes.end(),
                      [] (const PianoRollNote& a, const PianoRollNote& b)
                      {
                          return a.start != b.start ? a.start < b.start : a.pitch < b.pitch;
                      });

    // (7.0.3) two notes the scale brought onto one key at one time: one of them, the longer
    if (aquanode::rollscale::isOn (scaleType()))
        for (size_t i = 1; i < newNotes.size();)
        {
            auto& a = newNotes[i - 1];
            const auto& b = newNotes[i];
            if (std::abs (a.start - b.start) < 1.0e-9 && a.pitch == b.pitch)
            {
                a.length = juce::jmax (a.length, b.length);
                a.velocity = juce::jmax (a.velocity, b.velocity);
                newNotes.erase (newNotes.begin() + (std::ptrdiff_t) i);
            }
            else
                ++i;
        }

    if ((int) newNotes.size() > kMaxNotes)
        newNotes.resize ((size_t) kMaxNotes);

    notes = std::move (newNotes);
    publish();
    editCounter.fetch_add (1, std::memory_order_relaxed);
}

void PianoRollModule::publish()
{
    auto snapshot = std::make_shared<const NoteList> (notes);
    std::shared_ptr<const NoteList> old;
    {
        const juce::SpinLock::ScopedLockType sl (snapshotLock);
        old = std::move (published);
        published = std::move (snapshot);
    }

    // Free superseded snapshots here on the message thread, never on the
    // audio thread: one is only dropped once nothing but this list holds it
    // (the audio thread can only ever pick up the CURRENT snapshot).
    retired.push_back (std::move (old));
    retired.erase (std::remove_if (retired.begin(), retired.end(),
                       [] (const std::shared_ptr<const NoteList>& p) { return p == nullptr || p.use_count() == 1; }),
                   retired.end());
}

int PianoRollModule::snapToScale (int pitch) const
{
    return aquanode::rollscale::nearest (scaleType(), scaleRoot(), pitch);
}

void PianoRollModule::setScale (int type, int root)
{
    type = juce::jlimit (0, aquanode::rollscale::numTypes() - 1, type);
    root = juce::jlimit (0, 11, root);
    if (type == scaleType() && root == scaleRoot())
        return;
    // the notes off the new scale move to it: one Undo step (Undo brings them, not the scale, back)
    const bool moves = aquanode::rollscale::isOn (type)
                       && std::any_of (notes.begin(), notes.end(), [type, root] (const PianoRollNote& n)
                                       { return ! aquanode::rollscale::allows (type, root, n.pitch); });
    if (moves)
        pushUndo();
    setParameter ("scaleType", (float) type);
    setParameter ("scaleRoot", (float) root);
    if (moves)
        setNotes (notes);
}

void PianoRollModule::pushUndo()
{
    undoStack.push_back ({ notes, scaleType(), scaleRoot() });
    if (undoStack.size() > 64)
        undoStack.erase (undoStack.begin());
}

bool PianoRollModule::undo()
{
    if (undoStack.empty())
        return false;

    auto previous = std::move (undoStack.back());
    undoStack.pop_back();
    setParameter ("scaleType", (float) previous.scaleType);
    setParameter ("scaleRoot", (float) previous.scaleRoot);
    setNotes (std::move (previous.notes));
    return true;
}

//==============================================================================
// Record
//==============================================================================
void PianoRollModule::setRecording (bool shouldRecord)
{
    if (shouldRecord == isRecording())
        return;
    if (shouldRecord)
        pushUndo();           // Undo takes the whole take back
    else
        collectRecorded();
    recording.store (shouldRecord, std::memory_order_release);
}

void PianoRollModule::rawMidiMessage (const juce::MidiMessage& m)
{
    // audio thread
    if (! recording.load (std::memory_order_relaxed) || ! m.isNoteOnOrOff())
        return;
    const int p = juce::jlimit (0, 127, m.getNoteNumber());
    if (numThru < (int) thruEvents.size())
        thruEvents[(size_t) numThru++] = { p, m.getFloatVelocity(), m.isNoteOn() };

    if (m.isNoteOn())
    {
        if (param (pPlaying) > 0.5f)
        {
            recStart[p] = position;
            recVelocity[p] = juce::jlimit (1.0f / 127.0f, 1.0f, m.getFloatVelocity());
        }
    }
    else if (recStart[p] >= 0.0)
    {
        double length = position - recStart[p];
        if (length <= 0.0)
            length += recLoopLen;         // held over the loop point
        int s1, n1, s2, n2;
        recFifo.prepareToWrite (1, s1, n1, s2, n2);
        if (n1 > 0)
        {
            recData[(size_t) s1] = { recStart[p], length, p, recVelocity[p] };
            recFifo.finishedWrite (1);
        }
        recStart[p] = -1.0;
    }
}

void PianoRollModule::collectRecorded()
{
    const int ready = recFifo.getNumReady();
    if (ready <= 0)
        return;
    int s1, n1, s2, n2;
    recFifo.prepareToRead (ready, s1, n1, s2, n2);
    const double g = juce::jmin (0.25, gridBeats());                // the roll's grid, a 1/16 note at the coarsest
    const double loopLen = numBars() * kBeatsPerBar;
    auto list = notes;
    for (int i = 0; i < n1 + n2; ++i)
    {
        auto nt = recData[(size_t) (i < n1 ? s1 + i : s2 + i - n1)];
        nt.start = std::round (nt.start / g) * g;                 // onto the grid
        if (nt.start >= loopLen - 1.0e-6)
            nt.start = 0.0;
        nt.length = juce::jmax (g, std::round (nt.length / g) * g);
        // the same key at the same place again replaces what was there
        list.erase (std::remove_if (list.begin(), list.end(), [&nt] (const PianoRollNote& o)
                        { return o.pitch == nt.pitch && std::abs (o.start - nt.start) < 1.0e-4; }), list.end());
        list.push_back (nt);
    }
    recFifo.finishedRead (n1 + n2);
    setNotes (std::move (list));
}

void PianoRollModule::previewNote (int pitch, float velocity01)
{
    int s1, n1, s2, n2;
    previewFifo.prepareToWrite (1, s1, n1, s2, n2);
    if (n1 > 0)
        previewData[(size_t) s1] = { juce::jlimit (0, 127, pitch), velocity01 };
    else if (n2 > 0)
        previewData[(size_t) s2] = { juce::jlimit (0, 127, pitch), velocity01 };
    previewFifo.finishedWrite (n1 + n2);
}

// "PR1" then one "start:length:pitch:velocity" group per note
juce::String PianoRollModule::saveCustomState() const
{
    if (notes.empty())
        return "PR1";

    juce::String s;
    s.preallocateBytes (notes.size() * 24 + 8);
    s << "PR1";
    for (const auto& n : notes)
        s << ' ' << juce::String (n.start, 5) << ':' << juce::String (n.length, 5)
          << ':' << n.pitch << ':' << juce::String (n.velocity, 3);
    return s;
}

void PianoRollModule::loadCustomState (const juce::String& state)
{
    auto tokens = juce::StringArray::fromTokens (state, " ", {});
    if (tokens.isEmpty() || tokens[0] != "PR1")
        return;

    NoteList loaded;
    for (int i = 1; i < tokens.size(); ++i)
    {
        auto parts = juce::StringArray::fromTokens (tokens[i], ":", {});
        if (parts.size() != 4)
            continue;

        PianoRollNote n;
        n.start = parts[0].getDoubleValue();
        n.length = parts[1].getDoubleValue();
        n.pitch = parts[2].getIntValue();
        n.velocity = (float) parts[3].getDoubleValue();
        loaded.push_back (n);
    }

    undoStack.clear();
    setNotes (std::move (loaded));
}

//==============================================================================
// audio thread
//==============================================================================
void PianoRollModule::prepare (double sr)
{
    SynthModule::prepare (sr);
    reset();
}

void PianoRollModule::reset()
{
    // The engine wipes every voice whenever it calls this, so the notes this
    // module was holding are already gone: forget them without note-offs. The
    // song position survives (deleting some other module should not throw
    // the sequence back to bar one).
    for (auto& e : activeEnd)
        e = -1.0;
    numActive = 0;
    for (auto& p : previewLeft)
        p = 0;
    numPendingPreviews = 0;
    wasPlaying = false;
    songPos = -1.0;   // (a Fruit Arranger's song picks up from where it is)
    for (auto& e : recStart)
        e = -1.0;
    for (auto& h : thruHeld)
        h = false;
    numThruHeld = 0;
    numThru = 0;
}

void PianoRollModule::blockStart()
{
    std::shared_ptr<const NoteList> latest;
    {
        const juce::SpinLock::ScopedLockType sl (snapshotLock);
        latest = published;
    }

    if (latest != audioNotes)
    {
        audioNotes = std::move (latest);   // the old one is still held by `retired`
        listChanged = true;
    }

    // notes asked for by the editor (placing / dragging / clicking a key).
    // Anything not played during the previous block is dropped rather than
    // saved up to fire all at once later.
    numPendingPreviews = 0;
    const int ready = previewFifo.getNumReady();
    if (ready > 0)
    {
        int s1, n1, s2, n2;
        previewFifo.prepareToRead (ready, s1, n1, s2, n2);
        for (int i = 0; i < n1 && numPendingPreviews < (int) pendingPreviews.size(); ++i)
            pendingPreviews[(size_t) numPendingPreviews++] = previewData[(size_t) (s1 + i)];
        for (int i = 0; i < n2 && numPendingPreviews < (int) pendingPreviews.size(); ++i)
            pendingPreviews[(size_t) numPendingPreviews++] = previewData[(size_t) (s2 + i)];
        previewFifo.finishedRead (n1 + n2);
    }

    // Play All / Stop All: a new command since the last block (a roll that has
    // been made since only learns the count, it does not act on an old press)
    if (! rollCommandKnown)
    {
        lastRollCommand = hostTransport.rollCommand;
        rollCommandKnown = true;
    }
    else if (hostTransport.rollCommand != lastRollCommand)
    {
        lastRollCommand = hostTransport.rollCommand;
        rollCommandPending = true;
        rollCommandPlays = hostTransport.rollCommandPlays;
    }
}

size_t PianoRollModule::firstNoteAtOrAfter (double beat) const
{
    if (audioNotes == nullptr)
        return 0;

    const auto& list = *audioNotes;
    auto it = std::lower_bound (list.begin(), list.end(), beat,
                                [] (const PianoRollNote& n, double b) { return n.start < b; });
    return (size_t) std::distance (list.begin(), it);
}

void PianoRollModule::releaseAllActive (MidiDriverEvent* events, int& n, int maxEvents)
{
    while (numActive > 0 && n < maxEvents)
    {
        const int p = activeList[--numActive];
        activeEnd[p] = -1.0;
        events[n++] = { p, 0.0f, false };
    }
}

int PianoRollModule::midiDriverAdvanceEvents (double sr, MidiDriverEvent* events, int maxEvents)
{
    int n = 0;

    // ---- Record: what is played goes out as it is played, so you hear the
    // synth this roll plays; switched off, held keys are let go
    for (int i = 0; i < numThru && n < maxEvents; ++i)
    {
        const auto& t = thruEvents[(size_t) i];
        if (t.on)
        {
            events[n++] = { t.pitch, t.velocity, true };
            if (! thruHeld[t.pitch]) { thruHeld[t.pitch] = true; ++numThruHeld; }
        }
        else if (thruHeld[t.pitch])
        {
            thruHeld[t.pitch] = false; --numThruHeld;
            if (activeEnd[t.pitch] < 0.0)
                events[n++] = { t.pitch, 0.0f, false };
        }
    }
    numThru = 0;
    if (numThruHeld > 0 && ! recording.load (std::memory_order_relaxed))
    {
        for (int p = 0; p < 128 && n < maxEvents; ++p)
            if (thruHeld[p])
            {
                thruHeld[p] = false;
                if (activeEnd[p] < 0.0)
                    events[n++] = { p, 0.0f, false };
            }
        numThruHeld = 0;
        std::fill (std::begin (recStart), std::end (recStart), -1.0);
    }

    // ---- previews: a short note now, released after a quarter second
    if (numPendingPreviews > 0)
    {
        for (int i = 0; i < numPendingPreviews && n + 2 <= maxEvents; ++i)
        {
            const int p = pendingPreviews[(size_t) i].first;
            if (activeEnd[p] >= 0.0)
                continue;   // the sequence is playing that key right now
            if (previewLeft[p] > 0)
                events[n++] = { p, 0.0f, false };
            events[n++] = { p, pendingPreviews[(size_t) i].second, true };
            previewLeft[p] = juce::jmax (1, (int) (0.25 * sr));
        }
        numPendingPreviews = 0;
    }

    for (int p = 0; p < 128; ++p)
    {
        if (previewLeft[p] > 0 && --previewLeft[p] == 0 && activeEnd[p] < 0.0 && n < maxEvents)
            events[n++] = { p, 0.0f, false };
    }

    // ---- tempo: the host's when asked for AND available, else our own
    const bool hostAvailable = hostTransport.hasBpm && hostTransport.bpm > 0.0;
    // (6.9.10: a lane's tempo - its Tempo In, or the lane it plays into - wins)
    const bool useHost = param (pSync) > 0.5f && hostAvailable && ! tempoFromLane();
    const double bpm = juce::jlimit (10.0, 999.0, tempoFromLane() ? tempoBpm : useHost ? hostTransport.bpm : (double) param (pTempo));
    uiBpm.store (bpm, std::memory_order_relaxed);
    uiHostTempo.store (hostAvailable, std::memory_order_relaxed);

    const double loopLen = juce::jlimit (1, kMaxBars, (int) std::lround (param (pBars))) * kBeatsPerBar;
    recLoopLen = loopLen;

    // (7.0.1) the loop interval: a playhead before its end comes round there to its start,
    // one past it plays to the bars' end and comes round to its start (not while a song plays)
    const double regionStart = juce::jlimit (0.0, loopLen, (double) param (pLoopStart));
    const double regionEnd = juce::jlimit (0.0, loopLen, (double) param (pLoopEnd));
    const bool region = regionEnd - regionStart > 1.0e-6;
    const double wrapTo = region ? regionStart : 0.0;

    // ---- Fruit Arranger (6.7.12): while its song plays it says where in the
    // pattern we are (2 + beats; 1: silent); stopped (0), the roll is its own
    // again, stopped at the start
    const float sv = isInputConnected (0) ? songValue - 2.0f : -2.0f;
    double songWindowEnd = -1.0;
    if (sv < -1.5f)
    {
        if (songDriven)
        {
            songDriven = false;
            uiSongDriven.store (false, std::memory_order_relaxed);
            releaseAllActive (events, n, maxEvents);
            position = 0.0;
            nextIndex = firstNoteAtOrAfter (0.0);
            wasPlaying = false;
            setParameterByIndex (pPlaying, 0.0f);
        }
    }
    else
    {
        if (! songDriven)
        {
            songDriven = true;
            uiSongDriven.store (true, std::memory_order_relaxed);
            seekRequest.store (-1.0, std::memory_order_release);
            releaseAllActive (events, n, maxEvents);
            wasPlaying = false;
            songPos = -1.0;
        }
        rollCommandPending = false;
        if (sv < 0.0f)
        {
            if (songPos >= 0.0)
                releaseAllActive (events, n, maxEvents);   // the block is over
            songPos = -1.0;
            uiPlayhead.store (position, std::memory_order_relaxed);
            return n;
        }
        const double target = std::fmod ((double) sv, loopLen);
        if (songPos < 0.0 || listChanged || target < songPos - 1.0e-6 || target > songPos + 0.5)
        {
            // a block starts, the pattern comes round, or the song jumped: from here
            // (and the notes a hair before: the first sample of a block is up to a sample past its start)
            releaseAllActive (events, n, maxEvents);
            nextIndex = firstNoteAtOrAfter (juce::jmax (0.0, target - 1.0e-3));
            listChanged = false;
            position = target;
            songWindowEnd = target + 1.0e-9;
        }
        else
        {
            position = songPos;
            songWindowEnd = juce::jmax (songPos, target);
        }
    }

    // ---- Play All / Stop All: back to the start, playing or stopped, on the
    // first sample of the block every roll got the command in
    if (rollCommandPending)
    {
        rollCommandPending = false;
        seekRequest.store (-1.0, std::memory_order_release);
        releaseAllActive (events, n, maxEvents);
        position = wrapTo;                     // (7.0.1: a loop interval's start)
        nextIndex = firstNoteAtOrAfter (wrapTo);
        listChanged = false;
        wasPlaying = false;
        setParameterByIndex (pPlaying, rollCommandPlays ? 1.0f : 0.0f);
    }

    // ---- seek / rewind requested by the UI
    const double seekTo = seekRequest.exchange (-1.0, std::memory_order_acq_rel);
    if (seekTo >= 0.0)
    {
        releaseAllActive (events, n, maxEvents);
        position = seekTo < loopLen ? seekTo : 0.0;
        nextIndex = firstNoteAtOrAfter (position);
        listChanged = false;
    }

    const bool playing = songDriven || param (pPlaying) > 0.5f;
    if (! playing)
    {
        if (wasPlaying)
            releaseAllActive (events, n, maxEvents);   // pause: let go, keep the position
        wasPlaying = false;
        uiPlayhead.store (position, std::memory_order_relaxed);
        return n;
    }

    if (! songDriven && (! wasPlaying || listChanged))
    {
        nextIndex = firstNoteAtOrAfter (position);
        wasPlaying = true;
        listChanged = false;
    }

    // the loop got shorter than where we are: start over
    if (! songDriven && position >= loopLen)
    {
        releaseAllActive (events, n, maxEvents);
        position = wrapTo;
        nextIndex = firstNoteAtOrAfter (wrapTo);
    }

    // where this pass comes round: the loop interval's end while the playhead is before it
    const double endBeat = ! songDriven && region && position < regionEnd ? regionEnd : loopLen;

    const double windowEnd = songDriven ? songWindowEnd : position + bpm / 60.0 / sr;

    // swing: the playhead runs in real beats, the notes sit on straight ones - the second
    // sixteenth of every eighth is reached later (the loop's length is whole eighths, unchanged)
    const double sw = 0.5 * juce::jlimit (0.0, 1.0, (double) param (pSwing) * 0.01);
    auto straight = [sw] (double real)
    {
        if (sw <= 0.0) return real;
        const double pair = std::floor (real * 2.0) * 0.5, f = real - pair, split = 0.25 * (1.0 + sw);
        return pair + (f < split ? f / (1.0 + sw) : 0.25 + (f - split) / (1.0 - sw));
    };
    const double posStraight = straight (position), endStraight = straight (windowEnd);
    const double endLimit = straight (endBeat);   // (the bars' end: the same, it is whole eighths)

    // ---- note-offs that are due
    for (int i = 0; i < numActive && n < maxEvents;)
    {
        const int p = activeList[i];
        if (activeEnd[p] <= posStraight)
        {
            events[n++] = { p, 0.0f, false };
            activeEnd[p] = -1.0;
            activeList[i] = activeList[--numActive];
        }
        else
        {
            ++i;
        }
    }

    // ---- note-ons starting inside this sample
    if (audioNotes != nullptr)
    {
        const auto& list = *audioNotes;
        while (nextIndex < list.size() && list[nextIndex].start < endStraight)
        {
            const auto& note = list[nextIndex];
            if (note.start >= endLimit)
            {
                nextIndex = list.size();   // everything after lies past the loop end
                break;
            }

            if (n + 2 > maxEvents)
                break;                     // finish on the next sample

            const int p = note.pitch;
            if (activeEnd[p] >= 0.0)
            {
                // same key still down (overlapping notes): re-strike it
                events[n++] = { p, 0.0f, false };
                for (int i = 0; i < numActive; ++i)
                    if (activeList[i] == p)
                    {
                        activeList[i] = activeList[--numActive];
                        break;
                    }
            }
            else if (previewLeft[p] > 0)
            {
                events[n++] = { p, 0.0f, false };
            }
            previewLeft[p] = 0;

            events[n++] = { p, note.velocity, true };
            activeEnd[p] = juce::jmin (note.start + note.length, endLimit);
            activeList[numActive++] = p;
            ++nextIndex;
        }
    }

    position = windowEnd;
    if (songDriven)
    {
        songPos = juce::jmin (windowEnd, loopLen - 1.0e-9);
        uiPlayhead.store (position, std::memory_order_relaxed);
        return n;
    }

    // ---- end of the loop (the loop interval's end, or the bars')
    if (position >= endBeat)
    {
        releaseAllActive (events, n, maxEvents);   // notes are cut at the loop end
        nextIndex = firstNoteAtOrAfter (straight (wrapTo));

        if (param (pLoop) < 0.5f)
        {
            position = wrapTo + (position - endBeat);   // keep the fractional overshoot
            if (position >= (region ? regionEnd : loopLen))
                position = wrapTo;
        }
        else
        {
            position = wrapTo;                     // "Once": stop and rewind
            wasPlaying = false;
            setParameterByIndex (pPlaying, 0.0f);   // no string lookup on the audio thread
        }
    }

    uiPlayhead.store (position, std::memory_order_relaxed);
    return n;
}

//==============================================================================
// MIDI files
//==============================================================================
bool PianoRollModule::importMidi (juce::InputStream& in)
{
    juce::MidiFile file;
    if (! file.readFrom (in, true))
        return false;

    double fileBpm = -1.0;
    {
        juce::MidiMessageSequence tempos;
        file.findAllTempoEvents (tempos);
        if (tempos.getNumEvents() > 0)
        {
            const double spq = tempos.getEventPointer (0)->message.getTempoSecondsPerQuarterNote();
            if (spq > 0.0)
                fileBpm = 60.0 / spq;
        }
    }

    const short timeFormat = file.getTimeFormat();
    const bool smpte = timeFormat <= 0;
    const double bpmForSeconds = fileBpm > 0.0 ? fileBpm : 120.0;
    if (smpte)
        file.convertTimestampTicksToSeconds();

    auto toBeats = [&] (double t)
    {
        return smpte ? t * bpmForSeconds / 60.0 : t / (double) timeFormat;
    };

    NoteList imported;
    for (int t = 0; t < file.getNumTracks(); ++t)
    {
        juce::MidiMessageSequence seq (*file.getTrack (t));
        seq.updateMatchedPairs();

        for (int i = 0; i < seq.getNumEvents(); ++i)
        {
            auto* ev = seq.getEventPointer (i);
            if (! ev->message.isNoteOn())
                continue;

            PianoRollNote note;
            note.start = toBeats (ev->message.getTimeStamp());
            const double end = ev->noteOffObject != nullptr
                                 ? toBeats (ev->noteOffObject->message.getTimeStamp())
                                 : note.start + 1.0;
            note.length = juce::jmax (1.0 / 64.0, end - note.start);
            note.pitch = ev->message.getNoteNumber();
            note.velocity = ev->message.getFloatVelocity();
            imported.push_back (note);
        }
    }

    if (imported.empty())
        return false;

    double lastEnd = 0.0;
    for (const auto& n : imported)
        lastEnd = juce::jmax (lastEnd, n.start + n.length);

    pushUndo();
    setParameter ("bars", (float) juce::jlimit (1, kMaxBars, (int) std::ceil (lastEnd / kBeatsPerBar - 1.0e-6)));
    if (fileBpm > 0.0)
        setParameter ("tempo", (float) juce::jlimit (20.0, 300.0, fileBpm));
    setNotes (std::move (imported));
    return true;
}

bool PianoRollModule::exportMidi (juce::OutputStream& out) const
{
    constexpr int tpq = 960;
    const double bpm = wantsHostTempo() && isHostTempoAvailable() ? getEffectiveBpm()
                                                                   : (double) getParameter ("tempo");

    // note-offs must come before a note-on on the same tick, so sort first
    struct Ev { double tick; bool on; juce::MidiMessage msg; };
    std::vector<Ev> evs;
    double lastTick = 0.0;
    for (const auto& n : notes)
    {
        const double on = std::round (n.start * tpq);
        const double off = std::round ((n.start + n.length) * tpq);
        evs.push_back ({ on, true, juce::MidiMessage::noteOn (1, n.pitch, n.velocity) });
        evs.push_back ({ off, false, juce::MidiMessage::noteOff (1, n.pitch) });
        lastTick = juce::jmax (lastTick, off);
    }
    std::stable_sort (evs.begin(), evs.end(), [] (const Ev& a, const Ev& b)
                      { return a.tick != b.tick ? a.tick < b.tick : (! a.on && b.on); });

    juce::MidiMessageSequence seq;
    seq.addEvent (juce::MidiMessage::textMetaEvent (3, "Aquanode Piano Roll"), 0.0);
    seq.addEvent (juce::MidiMessage::tempoMetaEvent ((int) std::lround (60000000.0 / juce::jlimit (10.0, 999.0, bpm))), 0.0);
    seq.addEvent (juce::MidiMessage::timeSignatureMetaEvent (4, 4), 0.0);
    for (auto& e : evs)
        seq.addEvent (e.msg, e.tick);

    lastTick = juce::jmax (lastTick, loopLengthBeats() * tpq);
    seq.addEvent (juce::MidiMessage::endOfTrack(), lastTick);
    seq.updateMatchedPairs();

    juce::MidiFile file;
    file.setTicksPerQuarterNote (tpq);
    file.addTrack (seq);
    return file.writeTo (out, 1);
}

namespace
{
    void showPianoRollProblem (const juce::String& message)
    {
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                                "Piano Roll", message);
    }
}

void PianoRollModule::chooseAndImportMidi()
{
    chooser = std::make_unique<juce::FileChooser> ("Import MIDI file", juce::File(), "*.mid;*.midi;*.smf");

    juce::WeakReference<SynthModule> weakThis (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [weakThis] (const juce::FileChooser& fc)
        {
            auto* self = dynamic_cast<PianoRollModule*> (weakThis.get());
            if (self == nullptr)
                return;

            // Read the whole document first: on Android it is a content://
            // stream from the ContentResolver (no filesystem path, not
            // reliably seekable), exactly like the sample loader handles it.
            juce::MemoryBlock data;
           #if JUCE_ANDROID
            const auto url = fc.getURLResult();
            if (url.isEmpty())
                return;
            auto doc = juce::AndroidDocument::fromDocument (url);
            std::unique_ptr<juce::InputStream> in;
            if (doc.hasValue())
                in = doc.createInputStream();
            if (in == nullptr)
                in = url.createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress));
            if (in != nullptr)
                in->readIntoMemoryBlock (data);
           #else
            const auto file = fc.getResult();
            if (! file.existsAsFile())
                return;
            file.loadFileAsData (data);
           #endif

            juce::MemoryInputStream stream (data, false);
            if (data.getSize() == 0 || ! self->importMidi (stream))
                showPianoRollProblem ("That file has no notes this Piano Roll can read.");
        });
}

void PianoRollModule::chooseAndExportMidi()
{
    chooser = std::make_unique<juce::FileChooser> (
        "Export MIDI file",
        juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("Piano Roll.mid"),
        "*.mid");

    juce::WeakReference<SynthModule> weakThis (this);
    chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                            | juce::FileBrowserComponent::warnAboutOverwriting,
        [weakThis] (const juce::FileChooser& fc)
        {
            auto* self = dynamic_cast<PianoRollModule*> (weakThis.get());
            if (self == nullptr)
                return;

            // getURLResult rather than getResult: on Android the SAF "create
            // document" picker hands back a content:// URI that getResult
            // cannot represent (same trap Record works around).
            const auto destination = fc.getURLResult();
            if (destination.isEmpty())
                return;

            juce::MemoryOutputStream encoded;
            if (! self->exportMidi (encoded) || encoded.getDataSize() == 0)
            {
                showPianoRollProblem ("Could not encode the MIDI file.");
                return;
            }

            // the one way the app saves (Platform/AndroidDocuments.h): on Android the picked document,
            // written through the content resolver and cut to length; on the desktop the file
            const auto problem = aqp::files::writeDocument (destination, encoded.getData(), encoded.getDataSize());
            if (problem.isNotEmpty())
                showPianoRollProblem ("Could not write the MIDI file: " + problem + ".");
        });
}

void PianoRollModule::uiButtonClicked (const juce::String& paramId)
{
    if (paramId == "import")      chooseAndImportMidi();
    else if (paramId == "export") chooseAndExportMidi();
}

//==============================================================================
// UI
//==============================================================================
namespace
{
    // the roll's colours (6.7.10): a look of its own that borrows from the Glass
    // and Skeuomorphic looks - a lagoon-to-teal night behind the grid, aqua
    // notes that glow a little and carry a glossy top, a softly glowing
    // playhead. With Glass on it leans fully into Glass (jungle lagoon, mint
    // notes with a halo); with Skeuomorphic on into a hardware panel, its
    // notes glossy buttons in the colourway's Utilities colour.
    struct RollPalette
    {
        juce::Colour bgTop, bgBottom, whiteKeyRow, blackKeyRow, note, noteSoft, playhead, pastEnd, ruler, keyWhite, keyBlack, accent;
        juce::Colour button { 0xff1e2a31 };
        bool glow { true };
        bool plain { false };   // (6.7.12) the base look: the roll as it was before 6.7.10, flat and plain
    };
    RollPalette rollPalette()
    {
        const auto& th = aquanode::themeColours();
        RollPalette p;
        if (th.glass)
        {
            p.bgTop = juce::Colour (0xff0b2a27); p.bgBottom = juce::Colour (0xff0a1b2c);
            p.whiteKeyRow = juce::Colour (0x22a8ffe0); p.blackKeyRow = juce::Colour (0x10000000);
            p.note = juce::Colour (0xff7ff5c8); p.noteSoft = juce::Colour (0xff5ec8e8);
            p.playhead = juce::Colour (0xffc8fff0); p.pastEnd = juce::Colour (0xff031012);
            p.ruler = juce::Colour (0xcc06191c); p.keyWhite = juce::Colour (0xffe4f4ef); p.keyBlack = juce::Colour (0xff143238);
            p.accent = juce::Colour (0xff3fd6a8); p.glow = true;
        }
        else if (th.skeuomorphic)
        {
            p.bgTop = juce::Colour (0xff26231f); p.bgBottom = juce::Colour (0xff1a1815);
            p.whiteKeyRow = juce::Colour (0x14ffffff); p.blackKeyRow = juce::Colour (0x18000000);
            p.note = th.colour[aquanode::ThemeColours::Utility]; p.noteSoft = p.note.darker (0.35f);
            p.playhead = juce::Colour (0xff9dffb0); p.pastEnd = juce::Colour (0xff000000);
            p.ruler = juce::Colour (0xff121110); p.keyWhite = juce::Colour (0xffe9e4d8); p.keyBlack = juce::Colour (0xff24211d);
            p.accent = p.note; p.glow = false;
        }
        else
        {
            // the base look (6.7.12): plain dark rows, utility-pink notes, the MIDI cyan playhead
            p.bgTop = p.bgBottom = juce::Colour (0xff141414);
            p.whiteKeyRow = juce::Colour (0xff1f1f1f); p.blackKeyRow = juce::Colour (0xff181818);
            p.note = p.noteSoft = juce::Colour (0xffd970b0);
            p.playhead = juce::Colour (0xff00ffff); p.pastEnd = juce::Colour (0xff000000);
            p.ruler = juce::Colour (0xff0e0e0e); p.keyWhite = juce::Colour (0xffdedad2); p.keyBlack = juce::Colour (0xff2a2a2a);
            p.accent = juce::Colour (0xffd970b0); p.button = juce::Colour (0xff262626);
            p.glow = false; p.plain = true;
        }
        return p;
    }

    bool isBlackKey (int pitch)
    {
        const int pc = ((pitch % 12) + 12) % 12;
        return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
    }

    juce::String formatBeatPosition (double beats)
    {
        const int bar = (int) (beats / PianoRollModule::kBeatsPerBar) + 1;
        const int beat = (int) std::fmod (beats, PianoRollModule::kBeatsPerBar) + 1;
        return juce::String (bar) + "." + juce::String (beat);
    }

    juce::String tempoStatus (const PianoRollModule& m)
    {
        const auto bpm = juce::String (m.getEffectiveBpm(), 1) + " bpm";
        if (! m.wantsHostTempo())
            return bpm;
        return m.isHostTempoAvailable() ? bpm + " (host)"
                                        : bpm + " (no host tempo)";
    }

    void styleButton (juce::TextButton& b)
    {
        b.setColour (juce::TextButton::buttonColourId, rollPalette().button);
        b.setColour (juce::TextButton::buttonOnColourId, rollPalette().accent);
        b.setColour (juce::TextButton::textColourOffId, juce::Colours::white.withAlpha (0.85f));
        b.setColour (juce::TextButton::textColourOnId, juce::Colours::black);
    }
}

//==============================================================================
// The full-size editing grid
//==============================================================================
class PianoRollGrid : public juce::Component
{
public:
    std::function<void (float velocity)> onSelectionChanged;

    explicit PianoRollGrid (PianoRollModule& m) : module (&m)
    {
        setWantsKeyboardFocus (true);
        lastLength = m.gridBeats() < 0.25 ? 0.25 : m.gridBeats();
    }

    PianoRollModule* roll() const { return dynamic_cast<PianoRollModule*> (module.get()); }

    //=== view ===============================================================
    void zoomHorizontally (double factor, float anchorX)
    {
        const double anchorBeat = beatAtX (anchorX);
        pxPerBeat = juce::jlimit (4.0, 480.0, pxPerBeat * factor);
        scrollBeats = anchorBeat - (anchorX - keyW) / pxPerBeat;
        clampView();
        repaint();
    }

    void zoomVertically (double factor)
    {
        const double centrePitch = topPitch - visibleRows() * 0.5;
        rowH = juce::jlimit (6.0, 40.0, rowH * factor);
        topPitch = centrePitch + visibleRows() * 0.5;
        clampView();
        repaint();
    }

    void fitLoop()
    {
        if (auto* m = roll())
        {
            pxPerBeat = juce::jlimit (4.0, 480.0, (getWidth() - keyW - 8) / m->loopLengthBeats());
            scrollBeats = 0.0;

            // and centre on the notes there are (or around middle C)
            int lo = 128, hi = -1;
            for (const auto& n : m->getNotes())
            {
                lo = juce::jmin (lo, n.pitch);
                hi = juce::jmax (hi, n.pitch);
            }
            const double centre = hi >= 0 ? (lo + hi) * 0.5 : 60.0;
            topPitch = centre + visibleRows() * 0.5;
            clampView();
            repaint();
        }
    }

    void setFollowPlayhead (bool shouldFollow) { follow = shouldFollow; }

    // called by the overlay's timer
    void tick()
    {
        auto* m = roll();
        if (m == nullptr)
            return;

        if (follow && m->isPlaying() && dragMode == DragMode::none)
        {
            const double ph = m->getPlayheadBeats();
            const double visible = (getWidth() - keyW) / pxPerBeat;
            if (ph < scrollBeats || ph > scrollBeats + visible * 0.9)
            {
                scrollBeats = ph - visible * 0.05;
                clampView();
            }
        }

        if (m->getEditCounter() != seenEditCounter)
        {
            seenEditCounter = m->getEditCounter();
            if (dragMode == DragMode::none && selected >= (int) m->getNotes().size())
                selected = -1;
            if (dragMode == DragMode::none)
            {
                const auto& list = m->getNotes();
                group.erase (std::remove_if (group.begin(), group.end(), [&list] (const PianoRollNote& g)
                             { for (const auto& n : list) if (same (n, g)) return false; return true; }), group.end());
            }
        }
        repaint();
    }

    void setSelectedVelocity (float v)
    {
        auto* m = roll();
        if (m == nullptr)
            return;
        auto idx = selectedIndices();
        if (idx.empty())
            return;
        auto list = m->getNotes();
        for (int i : idx)
            list[(size_t) i].velocity = v;
        m->setNotes (std::move (list));
    }

    void deleteSelected()
    {
        auto* m = roll();
        if (m == nullptr)
            return;
        auto idx = selectedIndices();
        if (idx.empty())
            return;

        m->pushUndo();
        auto list = m->getNotes();
        std::sort (idx.begin(), idx.end(), std::greater<int>());
        for (int i : idx)
            list.erase (list.begin() + i);
        selected = -1;
        group.clear();
        m->setNotes (std::move (list));
    }

    //=== several notes at once ================================================
    // Select mode (the toolbar's Select, or Shift held): a tap on a note adds it
    // to the selection or takes it out, dragging empty space draws a box that
    // selects every note it touches. Dragging any selected note moves them all;
    // Delete and the velocity bar act on all of them.
    void setSelectMode (bool on) { selectMode = on; dragMode = DragMode::none; repaint(); }
    bool isSelectMode() const { return selectMode; }

    void selectAll()
    {
        auto* m = roll();
        if (m == nullptr)
            return;
        group = m->getNotes();
        selected = group.empty() ? -1 : 0;
        if (! group.empty() && onSelectionChanged)
            onSelectionChanged (group.front().velocity);
        repaint();
    }

    void clearSelection() { group.clear(); selected = -1; repaint(); }

    void clearAll()
    {
        auto* m = roll();
        if (m == nullptr || m->getNotes().empty())
            return;
        m->pushUndo();
        m->setNotes ({});
        clearSelection();
    }

    int numSelected() const { return (int) selectedIndices().size(); }
    bool isFollowing() const { return follow; }

    //=== copy, paste, duplicate (7.0.1) ======================================
    // The clipboard is every roll's (copy in one, paste in another): the notes
    // with their starts counted from the first one's.
    static std::vector<PianoRollNote>& clipboard()
    {
        static std::vector<PianoRollNote> notes;
        return notes;
    }
    bool canPaste() const { return ! clipboard().empty(); }

    void copySelected()
    {
        auto* m = roll();
        if (m == nullptr)
            return;
        const auto idx = selectedIndices();
        if (idx.empty())
            return;
        const auto& list = m->getNotes();
        double first = 1.0e12;
        for (int i : idx) first = juce::jmin (first, list[(size_t) i].start);
        auto& c = clipboard();
        c.clear();
        for (int i : idx)
        {
            auto n = list[(size_t) i];
            n.start -= first;
            c.push_back (n);
        }
    }

    // the clipboard at the grid step at (or right before) the playhead
    void pasteAtPlayhead()
    {
        auto* m = roll();
        if (m == nullptr || clipboard().empty())
            return;
        const double g = m->gridBeats();
        insertNotes (clipboard(), std::floor (m->getPlayheadBeats() / g + 1.0e-9) * g);
    }

    // the selection once more, right after itself (its length on the grid)
    void duplicateSelected()
    {
        auto* m = roll();
        if (m == nullptr)
            return;
        const auto idx = selectedIndices();
        if (idx.empty())
            return;
        const auto& list = m->getNotes();
        double first = 1.0e12, last = 0.0;
        for (int i : idx)
        {
            first = juce::jmin (first, list[(size_t) i].start);
            last = juce::jmax (last, list[(size_t) i].start + list[(size_t) i].length);
        }
        std::vector<PianoRollNote> rel;
        for (int i : idx)
        {
            auto n = list[(size_t) i];
            n.start -= first;
            rel.push_back (n);
        }
        const double g = m->gridBeats();
        const double span = juce::jmax (g, std::ceil ((last - first) / g - 1.0e-9) * g);
        insertNotes (rel, first + span);
    }

    // notes (starts counted from 0) put in at a beat - one Undo step - and selected
    void insertNotes (const std::vector<PianoRollNote>& rel, double at)
    {
        auto* m = roll();
        if (m == nullptr || rel.empty())
            return;
        const double maxBeat = PianoRollModule::kMaxBars * PianoRollModule::kBeatsPerBar;
        m->pushUndo();
        auto list = m->getNotes();
        std::vector<PianoRollNote> added;
        for (auto n : rel)
        {
            n.start += juce::jmax (0.0, at);
            if (n.start >= maxBeat)
                continue;
            n.length = juce::jlimit (1.0 / 64.0, maxBeat - n.start, n.length);   // (as the roll keeps it)
            list.push_back (n);
            added.push_back (n);
        }
        m->setNotes (std::move (list));
        group = added;
        selected = -1;
        if (! group.empty() && onSelectionChanged)
            onSelectionChanged (group.front().velocity);
        repaint();
    }

    //=== painting ============================================================
    void paint (juce::Graphics& g) override
    {
        auto* m = roll();
        const auto pal = rollPalette();
        {
            const auto b = getLocalBounds().toFloat();
            g.setGradientFill (juce::ColourGradient (pal.bgTop, 0.0f, b.getY(), pal.bgBottom, 0.0f, b.getBottom(), false));
            g.fillAll();
        }
        if (m == nullptr)
            return;

        const auto area = getLocalBounds();
        const int gridTop = rulerH;
        const double loopLen = m->loopLengthBeats();
        const double grid = m->gridBeats();

        // ---- rows
        const int firstPitch = juce::jmax (0, (int) std::floor (topPitch - visibleRows()) - 1);
        const int lastPitch = juce::jmin (127, (int) std::ceil (topPitch));
        for (int p = firstPitch; p <= lastPitch; ++p)
        {
            const float y = (float) yForPitch (p);
            g.setColour (isBlackKey (p) ? pal.blackKeyRow : pal.whiteKeyRow);
            g.fillRect (juce::Rectangle<float> ((float) keyW, y, (float) (area.getWidth() - keyW), (float) rowH));
            // (7.0.3) a key the scale leaves out: its row darker
            if (! aquanode::rollscale::allows (m->scaleType(), m->scaleRoot(), p))
            {
                g.setColour (juce::Colours::black.withAlpha (0.32f));
                g.fillRect (juce::Rectangle<float> ((float) keyW, y, (float) (area.getWidth() - keyW), (float) rowH));
            }
            g.setColour (juce::Colours::white.withAlpha (p % 12 == 0 ? 0.14f : 0.04f));
            g.drawHorizontalLine ((int) (y + rowH), (float) keyW, (float) area.getWidth());
        }

        // ---- vertical lines: grid steps, beats, bars
        const double viewEnd = beatAtX ((float) area.getWidth());
        auto drawLines = [&] (double step, juce::Colour c)
        {
            if (step * pxPerBeat < 5.0)
                return;
            g.setColour (c);
            for (double b = std::floor (scrollBeats / step) * step; b <= viewEnd; b += step)
            {
                const float x = (float) xForBeat (b);
                if (x >= keyW)
                    g.drawVerticalLine ((int) x, (float) gridTop, (float) area.getHeight());
            }
        };
        drawLines (grid, juce::Colours::white.withAlpha (0.035f));
        drawLines (1.0, juce::Colours::white.withAlpha (0.08f));
        drawLines (PianoRollModule::kBeatsPerBar, juce::Colours::white.withAlpha (0.22f));

        // ---- everything past the loop end is shaded: it does not play
        {
            const float endX = (float) xForBeat (loopLen);
            if (endX < area.getWidth())
            {
                g.setColour (pal.pastEnd.withAlpha (0.55f));
                g.fillRect (juce::Rectangle<float> (juce::jmax ((float) keyW, endX), (float) gridTop,
                                                    (float) area.getWidth(), (float) area.getHeight()));
                g.setColour (pal.playhead.withAlpha (0.5f));
                if (endX >= keyW)
                    g.drawVerticalLine ((int) endX, 0.0f, (float) area.getHeight());
            }
        }

        // ---- the loop interval (7.0.1): a tint over its bars, its edges marked
        if (m->hasLoopRegion())
        {
            const float xs = (float) xForBeat (m->loopRegionStart()), xe = (float) xForBeat (m->loopRegionEnd());
            const float x0 = juce::jmax ((float) keyW, xs), x1 = juce::jmin ((float) area.getWidth(), xe);
            if (x1 > x0)
            {
                g.setColour (pal.accent.withAlpha (0.07f));
                g.fillRect (juce::Rectangle<float> (x0, (float) gridTop, x1 - x0, (float) (area.getHeight() - gridTop)));
            }
            g.setColour (pal.accent.withAlpha (0.5f));
            for (float x : { xs, xe })
                if (x >= keyW && x <= area.getWidth())
                    g.drawVerticalLine ((int) x, (float) gridTop, (float) area.getHeight());
        }

        // ---- notes
        const auto& list = m->getNotes();
        g.setFont (juce::Font (juce::FontOptions (juce::jmin (11.0f, (float) rowH - 2.0f))));
        for (int i = 0; i < (int) list.size(); ++i)
        {
            const auto r = noteRect (list[(size_t) i]);
            if (r.getRight() < keyW || r.getX() > area.getWidth() || r.getBottom() < gridTop || r.getY() > area.getHeight())
                continue;

            const auto& n = list[(size_t) i];
            if (pal.plain)
            {
                // the base look: flat, brighter the harder
                const float a = 0.35f + 0.65f * n.velocity;
                g.setColour (pal.note.withMultipliedBrightness (0.55f + 0.45f * a));
                g.fillRoundedRectangle (r, 2.0f);
                const bool selPlain = i == selected || inGroup (n);
                g.setColour (selPlain ? juce::Colours::white : juce::Colours::black.withAlpha (0.6f));
                g.drawRoundedRectangle (r, 2.0f, selPlain ? 1.6f : 1.0f);
                if (r.getWidth() > 28.0f && rowH >= 10.0)
                {
                    g.setColour (juce::Colours::black.withAlpha (0.8f));
                    g.drawText (midiNoteName (n.pitch), r.reduced (3.0f, 0.0f), juce::Justification::centredLeft, false);
                }
                continue;
            }
            // velocity: brighter and greener the harder, deeper blue the softer
            const auto base = pal.noteSoft.interpolatedWith (pal.note, juce::jlimit (0.0f, 1.0f, n.velocity))
                                  .withMultipliedBrightness (0.7f + 0.3f * n.velocity);
            if (pal.glow)
            {
                g.setColour (base.withAlpha (0.16f + 0.14f * n.velocity));
                g.fillRoundedRectangle (r.expanded (2.0f), 4.0f);   // (a little glow)
            }
            g.setGradientFill (juce::ColourGradient (base.brighter (0.3f), r.getX(), r.getY(), base.darker (0.25f), r.getX(), r.getBottom(), false));
            g.fillRoundedRectangle (r, 2.5f);
            if (r.getHeight() >= 4.0f)
            {
                g.setColour (juce::Colours::white.withAlpha (0.26f));   // (a glossy top)
                g.fillRoundedRectangle (r.withHeight (juce::jmax (1.0f, r.getHeight() * 0.36f)).reduced (1.2f, 0.7f), 1.5f);
            }
            const bool sel = i == selected || inGroup (n);
            g.setColour (sel ? juce::Colours::white : base.darker (0.7f).withAlpha (0.85f));
            g.drawRoundedRectangle (r, 2.5f, sel ? 1.6f : 1.0f);

            if (r.getWidth() > 28.0f && rowH >= 10.0)
            {
                g.setColour (juce::Colours::black.withAlpha (0.8f));
                g.drawText (midiNoteName (n.pitch), r.reduced (3.0f, 0.0f), juce::Justification::centredLeft, false);
            }
        }

        // ---- the box being drawn (Select)
        if (dragMode == DragMode::box && moved)
        {
            const auto box = juce::Rectangle<float> (downPos, lastPos);
            g.setColour (juce::Colours::white.withAlpha (0.12f));
            g.fillRect (box);
            g.setColour (juce::Colours::white.withAlpha (0.7f));
            g.drawRect (box, 1.0f);
        }

        // ---- ruler
        g.setColour (pal.ruler);
        g.fillRect (0, 0, area.getWidth(), rulerH);
        if (m->hasLoopRegion())   // (7.0.1) the loop interval on it, its ends as handles
        {
            const float xs = (float) xForBeat (m->loopRegionStart()), xe = (float) xForBeat (m->loopRegionEnd());
            const float x0 = juce::jmax ((float) keyW, xs), x1 = juce::jmin ((float) area.getWidth(), xe);
            if (x1 > x0)
            {
                g.setColour (pal.accent.withAlpha (0.42f));
                g.fillRoundedRectangle (juce::Rectangle<float> (x0, 2.0f, x1 - x0, (float) rulerH - 4.0f), 3.0f);
            }
            g.setColour (pal.accent.brighter (0.4f));
            for (float x : { xs, xe })
                if (x >= keyW && x <= area.getWidth())
                    g.fillRect (juce::Rectangle<float> (x - 1.5f, 2.0f, 3.0f, (float) rulerH - 4.0f));
        }
        g.setFont (juce::Font (juce::FontOptions (11.0f)));
        const int barStep = juce::jmax (1, (int) std::ceil (36.0 / (pxPerBeat * PianoRollModule::kBeatsPerBar)));
        for (int bar = (int) (scrollBeats / PianoRollModule::kBeatsPerBar); ; bar += 1)
        {
            const double b = bar * PianoRollModule::kBeatsPerBar;
            const float x = (float) xForBeat (b);
            if (x > area.getWidth())
                break;
            if (x < keyW || bar % barStep != 0)
                continue;
            g.setColour (juce::Colours::white.withAlpha (b < loopLen ? 0.75f : 0.3f));
            g.drawVerticalLine ((int) x, (float) rulerH - 7.0f, (float) rulerH);
            g.drawText (juce::String (bar + 1), (int) x + 3, 0, 40, rulerH, juce::Justification::centredLeft, false);
        }

        // ---- playhead
        {
            const float x = (float) xForBeat (m->getPlayheadBeats());
            if (x >= keyW && x <= area.getWidth())
            {
                if (pal.glow)
                {
                    g.setColour (pal.playhead.withAlpha (0.16f));   // (a soft glow round it)
                    g.fillRect (juce::Rectangle<float> (x - 3.0f, 0.0f, 6.0f, (float) area.getHeight()));
                }
                g.setColour (pal.playhead.withAlpha (0.9f));
                g.drawLine (x, 0.0f, x, (float) area.getHeight(), 1.5f);
                juce::Path tri;
                tri.addTriangle (x - 5.0f, 0.0f, x + 5.0f, 0.0f, x, 7.0f);
                g.fillPath (tri);
            }
        }

        // ---- keyboard strip
        for (int p = firstPitch; p <= lastPitch; ++p)
        {
            const auto key = juce::Rectangle<float> (0.0f, (float) yForPitch (p), (float) keyW, (float) rowH);
            if (key.getBottom() < gridTop)
                continue;
            const auto kc = isBlackKey (p) ? pal.keyBlack : pal.keyWhite;
            if (pal.plain)
                g.setColour (kc);
            else
                g.setGradientFill (juce::ColourGradient (kc.darker (0.12f), key.getX(), 0.0f, kc.brighter (0.06f), key.getRight(), 0.0f, false));
            g.fillRect (key.reduced (0.0f, 0.5f));
            if (p % 12 == 0 && rowH >= 9.0)
            {
                g.setColour (juce::Colours::black);
                g.setFont (juce::Font (juce::FontOptions (juce::jmin (11.0f, (float) rowH))));
                g.drawText (midiNoteName (p), key.reduced (3.0f, 0.0f), juce::Justification::centredRight, false);
            }
        }
        g.setColour (pal.ruler);
        g.fillRect (0, 0, keyW, rulerH);
        g.setColour (juce::Colours::white.withAlpha (0.5f));
        g.setFont (juce::Font (juce::FontOptions (11.0f)));
        g.drawText (formatBeatPosition (m->getPlayheadBeats()), 0, 0, keyW, rulerH, juce::Justification::centred, false);

        // ---- first-time hint
        if (list.empty())
        {
            g.setColour (juce::Colours::white.withAlpha (0.45f));
            g.setFont (juce::Font (juce::FontOptions (14.0f)));
            g.drawFittedText ("Tap to add a note  -  drag empty space to slide around\n"
                              "drag a note to move it, its right edge to stretch it\n"
                              "tap twice (or right-click) a note to delete it  -  click the ruler to jump\n"
                              "drag along the ruler for a loop interval (tap it twice to remove it)",
                              area.withTrimmedLeft (keyW).withTrimmedTop (rulerH).reduced (20),
                              juce::Justification::centred, 5);
        }
    }

    //=== mouse ===============================================================
    void mouseDown (const juce::MouseEvent& e) override
    {
        auto* m = roll();
        if (m == nullptr)
            return;

        grabKeyboardFocus();
        downPos = e.position;
        downScroll = scrollBeats;
        downTop = topPitch;
        moved = false;
        undoPushed = false;

        if (e.position.y < rulerH && e.position.x >= keyW)
        {
            // (7.0.1) the ruler: a tap jumps there; a drag draws a loop interval - its
            // edges move its ends, a drag inside moves it, two taps on it remove it
            downBeat = juce::jmax (0.0, beatAtX (e.position.x));
            loopDownStart = m->loopRegionStart();
            loopDownEnd = m->loopRegionEnd();
            dragMode = DragMode::rulerNew;
            if (m->hasLoopRegion())
            {
                const float xs = (float) xForBeat (loopDownStart), xe = (float) xForBeat (loopDownEnd);
                const float ds = std::abs (e.position.x - xs), de = std::abs (e.position.x - xe);
                const bool inside = e.position.x > xs && e.position.x < xe;
                const bool onEdge = juce::jmin (ds, de) <= loopEdgeTolerance();
                if (e.getNumberOfClicks() >= 2 && (inside || onEdge))
                {
                    m->clearLoopRegion();
                    dragMode = DragMode::none;
                    repaint();
                    return;
                }
                if (onEdge)
                    dragMode = ds <= de ? DragMode::loopStartEdge : DragMode::loopEndEdge;
                else if (inside)
                    dragMode = DragMode::loopMove;
            }
            return;
        }

        if (e.position.x < keyW)
        {
            dragMode = DragMode::keys;
            lastPreviewPitch = pitchAtY (e.position.y);
            m->previewNote (lastPreviewPitch, newVelocity());
            return;
        }

        const bool selecting = selectMode || e.mods.isShiftDown();
        const int hit = noteAt (e.position);
        if (hit >= 0)
        {
            const auto& hitNote = m->getNotes()[(size_t) hit];
            if (selecting && ! e.mods.isPopupMenu())
            {
                // in or out of the selection; a drag from a selected note still moves them all
                if (inGroup (hitNote) && e.getNumberOfClicks() < 2)
                {
                    toggleOutOnTap = true;
                }
                else
                {
                    if (group.empty() && selected >= 0 && selected < (int) m->getNotes().size())
                        group.push_back (m->getNotes()[(size_t) selected]);
                    if (! inGroup (hitNote)) group.push_back (hitNote);
                    toggleOutOnTap = false;
                }
                setSelected (hit, false);
                startGroupMove (e, hit);
                return;
            }

            if (e.mods.isPopupMenu() || e.getNumberOfClicks() >= 2)
            {
                if (! inGroup (hitNote))
                    group.clear();
                selected = hit;
                deleteSelected();
                dragMode = DragMode::none;
                return;
            }

            if (group.size() > 1 && inGroup (hitNote))
            {
                setSelected (hit, false);
                toggleOutOnTap = false;
                startGroupMove (e, hit);
                return;
            }

            group.clear();
            setSelected (hit);
            dragOriginal = m->getNotes()[(size_t) hit];
            const auto r = noteRect (dragOriginal);
            const float edge = juce::jmin (10.0f, r.getWidth() * 0.35f);
            dragMode = e.position.x >= r.getRight() - edge ? DragMode::resize : DragMode::move;
            downBeat = beatAtX (e.position.x);
            downPitch = pitchAtY (e.position.y);
            if (dragMode == DragMode::move)
                m->previewNote (dragOriginal.pitch, dragOriginal.velocity);
            return;
        }

        if (e.mods.isPopupMenu())
        {
            dragMode = DragMode::none;
            return;
        }

        if (selecting)
        {
            dragMode = DragMode::box;
            boxAdds = e.mods.isShiftDown();
            lastPos = e.position;
            return;
        }

        dragMode = DragMode::panOrTap;
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        auto* m = roll();
        if (m == nullptr)
            return;

        if (e.position.getDistanceFrom (downPos) > 4.0f)
            moved = true;

        switch (dragMode)
        {
            case DragMode::seek:
                m->seek (snapToGrid (juce::jmax (0.0, beatAtX (e.position.x))));
                break;

            // (7.0.1) the loop interval, on the grid's steps
            case DragMode::rulerNew:
            {
                if (! moved)
                    break;
                const double g = m->gridBeats(), maxB = m->loopLengthBeats();
                double a = juce::jlimit (0.0, maxB, snapToGrid (downBeat));
                double b = juce::jlimit (0.0, maxB, snapToGrid (juce::jmax (0.0, beatAtX (e.position.x))));
                if (b < a)
                    std::swap (a, b);
                if (b - a < g - 1.0e-9)
                {
                    b = juce::jmin (maxB, a + g);
                    a = juce::jmax (0.0, b - g);
                }
                m->setLoopRegion (a, b);
                repaint();
                break;
            }
            case DragMode::loopStartEdge:
            {
                const double g = m->gridBeats();
                const double start = juce::jlimit (0.0, juce::jmax (0.0, loopDownEnd - g), snapToGrid (beatAtX (e.position.x)));
                m->setLoopRegion (start, loopDownEnd);
                repaint();
                break;
            }
            case DragMode::loopEndEdge:
            {
                const double g = m->gridBeats(), maxB = m->loopLengthBeats();
                const double end = juce::jlimit (juce::jmin (maxB, loopDownStart + g), maxB, snapToGrid (beatAtX (e.position.x)));
                m->setLoopRegion (loopDownStart, end);
                repaint();
                break;
            }
            case DragMode::loopMove:
            {
                if (! moved)
                    break;
                const double len = loopDownEnd - loopDownStart;
                const double start = juce::jlimit (0.0, juce::jmax (0.0, m->loopLengthBeats() - len),
                                                   snapToGrid (loopDownStart + beatAtX (e.position.x) - downBeat));
                m->setLoopRegion (start, start + len);
                repaint();
                break;
            }

            case DragMode::keys:
            {
                const int p = pitchAtY (e.position.y);
                if (p != lastPreviewPitch)
                {
                    lastPreviewPitch = p;
                    m->previewNote (p, newVelocity());
                }
                break;
            }

            case DragMode::panOrTap:
                if (moved)
                {
                    scrollBeats = downScroll - (e.position.x - downPos.x) / pxPerBeat;
                    topPitch = downTop + (e.position.y - downPos.y) / rowH;
                    clampView();
                    repaint();
                }
                break;

            case DragMode::move:
            {
                if (! moved)
                    break;
                auto changed = dragOriginal;
                const double delta = beatAtX (e.position.x) - downBeat;
                changed.start = e.mods.isAltDown() ? juce::jmax (0.0, dragOriginal.start + delta)
                                                   : juce::jmax (0.0, snapToGrid (dragOriginal.start + delta));
                changed.pitch = m->snapToScale (juce::jlimit (0, 127, dragOriginal.pitch + pitchAtY (e.position.y) - downPitch));
                const bool pitchChanged = changed.pitch != currentDragged().pitch;
                replaceSelected (changed);
                if (pitchChanged)
                    m->previewNote (changed.pitch, changed.velocity);
                break;
            }

            case DragMode::resize:
            {
                auto changed = dragOriginal;
                const double minLen = juce::jmin (m->gridBeats(), 0.25);
                const double end = e.mods.isAltDown() ? beatAtX (e.position.x)
                                                      : snapToGrid (beatAtX (e.position.x) + m->gridBeats() * 0.5);
                changed.length = juce::jmax (minLen, end - changed.start);
                if (std::abs (changed.length - currentDragged().length) > 1.0e-9)
                {
                    replaceSelected (changed);
                    lastLength = changed.length;
                }
                break;
            }

            case DragMode::box:
                lastPos = e.position;
                repaint();
                break;

            case DragMode::groupMove:
            {
                if (! moved)
                    break;
                const double delta = e.mods.isAltDown() ? beatAtX (e.position.x) - downBeat
                                                        : snapToGrid (groupAnchorStart + beatAtX (e.position.x) - downBeat) - groupAnchorStart;
                const int dp = pitchAtY (e.position.y) - downPitch;
                if (std::abs (delta - lastGroupDelta) < 1.0e-9 && dp == lastGroupPitch)
                    break;
                lastGroupDelta = delta;
                lastGroupPitch = dp;
                moveGroup (delta, dp);
                break;
            }

            case DragMode::none:
                break;
        }
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        auto* m = roll();
        if (m != nullptr && dragMode == DragMode::box)
        {
            if (! moved)
            {
                if (! boxAdds) clearSelection();   // a tap on empty space: nothing selected
            }
            else
            {
                if (! boxAdds) group.clear();
                const auto box = juce::Rectangle<float> (downPos, e.position);
                for (const auto& n : m->getNotes())
                    if (noteRect (n).intersects (box) && ! inGroup (n))
                        group.push_back (n);
                selected = -1;
                if (! group.empty() && onSelectionChanged)
                    onSelectionChanged (group.front().velocity);
            }
            dragMode = DragMode::none;
            repaint();
            return;
        }
        if (m != nullptr && (dragMode == DragMode::rulerNew || dragMode == DragMode::loopMove) && ! moved)
            m->seek (snapToGrid (downBeat));   // a tap on the ruler: jump there
        if (m != nullptr && dragMode == DragMode::groupMove && ! moved && toggleOutOnTap && (selectMode || e.mods.isShiftDown()))
        {
            // a tap on a selected note in Select: out of the selection
            const auto n = currentDragged();
            group.erase (std::remove_if (group.begin(), group.end(), [&] (const PianoRollNote& g) { return same (g, n); }), group.end());
            selected = -1;
        }
        if (m != nullptr && dragMode == DragMode::panOrTap && ! moved)
        {
            // a tap on empty grid: new note, snapped, at the last used length
            PianoRollNote n;
            n.start = juce::jmax (0.0, std::floor (beatAtX (e.position.x) / m->gridBeats() + 1.0e-9) * m->gridBeats());
            n.pitch = m->snapToScale (pitchAtY (e.position.y));   // (7.0.3: on the scale)
            n.length = lastLength;
            n.velocity = newVelocity();

            if (n.start < PianoRollModule::kMaxBars * PianoRollModule::kBeatsPerBar)
            {
                m->pushUndo();
                auto list = m->getNotes();
                list.push_back (n);
                m->setNotes (std::move (list));
                group.clear();
                selectMatching (n);
                m->previewNote (n.pitch, n.velocity);
            }
        }

        dragMode = DragMode::none;
        repaint();
    }

    // (7.0.1) over a loop interval's edge on the ruler: the sideways cursor
    void mouseMove (const juce::MouseEvent& e) override
    {
        auto* m = roll();
        auto cursor = juce::MouseCursor::NormalCursor;
        if (m != nullptr && m->hasLoopRegion() && e.position.y < rulerH && e.position.x >= keyW)
        {
            const float ds = std::abs (e.position.x - (float) xForBeat (m->loopRegionStart()));
            const float de = std::abs (e.position.x - (float) xForBeat (m->loopRegionEnd()));
            if (juce::jmin (ds, de) <= loopEdgeTolerance())
                cursor = juce::MouseCursor::LeftRightResizeCursor;
        }
        setMouseCursor (cursor);
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (e.mods.isCommandDown() || e.mods.isCtrlDown())
        {
            zoomHorizontally (w.deltaY > 0 ? 1.15 : 1.0 / 1.15, e.position.x);
            return;
        }

        const bool horizontal = e.mods.isShiftDown() || std::abs (w.deltaX) > std::abs (w.deltaY);
        if (horizontal)
        {
            const float d = std::abs (w.deltaX) > std::abs (w.deltaY) ? w.deltaX : w.deltaY;
            scrollBeats -= d * 240.0 / pxPerBeat;
        }
        else
        {
            topPitch += w.deltaY * 24.0;
        }
        clampView();
        repaint();
    }

    void mouseMagnify (const juce::MouseEvent& e, float scale) override
    {
        zoomHorizontally (scale, e.position.x);
    }

    bool keyPressed (const juce::KeyPress& k) override
    {
        auto* m = roll();
        if (m == nullptr)
            return false;

        if (k == juce::KeyPress::deleteKey || k == juce::KeyPress::backspaceKey)
        {
            deleteSelected();
            return true;
        }
        if (k == juce::KeyPress ('z', juce::ModifierKeys::commandModifier, 0))
        {
            m->undo();
            selected = -1;
            group.clear();
            return true;
        }
        if (k == juce::KeyPress ('a', juce::ModifierKeys::commandModifier, 0))
        {
            selectAll();
            return true;
        }
        if (k == juce::KeyPress ('c', juce::ModifierKeys::commandModifier, 0))
        {
            copySelected();
            return true;
        }
        if (k == juce::KeyPress ('v', juce::ModifierKeys::commandModifier, 0))
        {
            pasteAtPlayhead();
            return true;
        }
        if (k == juce::KeyPress ('d', juce::ModifierKeys::commandModifier, 0))
        {
            duplicateSelected();
            return true;
        }
        if (k == juce::KeyPress::escapeKey)
        {
            clearSelection();
            return true;
        }
        if (k == juce::KeyPress::spaceKey)
        {
            m->setPlaying (! m->isPlaying());
            return true;
        }
        return false;
    }

    void resized() override { clampView(); }

private:
    enum class DragMode { none, panOrTap, move, resize, seek, keys, box, groupMove,
                          rulerNew, loopStartEdge, loopEndEdge, loopMove };   // (7.0.1: the loop interval)

    // how near a loop interval's edge a press takes the edge
    static float loopEdgeTolerance()
    {
       #if JUCE_ANDROID
        return 14.0f;
       #else
        return 7.0f;
       #endif
    }

    static bool same (const PianoRollNote& a, const PianoRollNote& b)
    {
        return a.pitch == b.pitch && std::abs (a.start - b.start) < 1.0e-6 && std::abs (a.length - b.length) < 1.0e-6;
    }
    bool inGroup (const PianoRollNote& n) const
    {
        for (const auto& g : group) if (same (g, n)) return true;
        return false;
    }
    // the notes selected now, as indices into the roll's list (the group, else the one note)
    std::vector<int> selectedIndices() const
    {
        std::vector<int> idx;
        auto* m = roll();
        if (m == nullptr) return idx;
        const auto& list = m->getNotes();
        for (int i = 0; i < (int) list.size(); ++i)
            if (inGroup (list[(size_t) i]) || (group.empty() && i == selected))
                idx.push_back (i);
        return idx;
    }

    void startGroupMove (const juce::MouseEvent& e, int hit)
    {
        auto* m = roll();
        if (group.empty())
            group.push_back (m->getNotes()[(size_t) hit]);
        groupOriginals = group;
        groupAnchorStart = m->getNotes()[(size_t) hit].start;
        downBeat = beatAtX (e.position.x);
        downPitch = pitchAtY (e.position.y);
        lastGroupDelta = 0.0;
        lastGroupPitch = 0;
        dragMode = DragMode::groupMove;
        if (onSelectionChanged)
            onSelectionChanged (m->getNotes()[(size_t) hit].velocity);
    }

    void moveGroup (double delta, int dp)
    {
        auto* m = roll();
        if (m == nullptr || groupOriginals.empty())
            return;
        // the whole group stays inside the roll: limit the move by its earliest / outermost notes
        double minStart = 1.0e9; int lo = 127, hi = 0;
        for (const auto& n : groupOriginals) { minStart = juce::jmin (minStart, n.start); lo = juce::jmin (lo, n.pitch); hi = juce::jmax (hi, n.pitch); }
        delta = juce::jmax (delta, -minStart);
        dp = juce::jlimit (-lo, 127 - hi, dp);
        if (! undoPushed)
        {
            m->pushUndo();
            undoPushed = true;
        }
        auto list = m->getNotes();
        list.erase (std::remove_if (list.begin(), list.end(), [this] (const PianoRollNote& n) { return inGroup (n); }), list.end());
        std::vector<PianoRollNote> moved;
        for (auto n : groupOriginals)
        {
            n.start += delta;
            n.pitch += dp;
            moved.push_back (n);
            list.push_back (n);
        }
        m->setNotes (std::move (list));
        group = moved;
        selected = -1;
        repaint();
    }

    double xForBeat (double beat) const { return keyW + (beat - scrollBeats) * pxPerBeat; }
    double beatAtX (float x) const { return scrollBeats + (x - keyW) / pxPerBeat; }
    double yForPitch (int pitch) const { return rulerH + (topPitch - pitch) * rowH; }
    int pitchAtY (float y) const
    {
        return juce::jlimit (0, 127, (int) std::ceil (topPitch - (y - rulerH) / rowH));
    }
    double visibleRows() const { return (getHeight() - rulerH) / rowH; }

    juce::Rectangle<float> noteRect (const PianoRollNote& n) const
    {
        const float x = (float) xForBeat (n.start);
        const float w = juce::jmax (3.0f, (float) (n.length * pxPerBeat) - 1.0f);
        return { x, (float) yForPitch (n.pitch) + 1.0f, w, (float) rowH - 2.0f };
    }

    int noteAt (juce::Point<float> pos) const
    {
        auto* m = roll();
        if (m == nullptr)
            return -1;
        const auto& list = m->getNotes();
        for (int i = (int) list.size() - 1; i >= 0; --i)
            if (noteRect (list[(size_t) i]).expanded (0.0f, 1.0f).contains (pos))
                return i;
        return -1;
    }

    double snapToGrid (double beat) const
    {
        auto* m = roll();
        const double g = m != nullptr ? m->gridBeats() : 0.25;
        return std::round (beat / g) * g;
    }

    float newVelocity() const
    {
        auto* m = roll();
        return m != nullptr ? juce::jlimit (1.0f, 127.0f, m->getParameter ("newVel")) / 127.0f : 0.8f;
    }

    void clampView()
    {
        auto* m = roll();
        const double loopLen = m != nullptr ? m->loopLengthBeats() : 16.0;
        const double visible = juce::jmax (1.0, (getWidth() - keyW) / pxPerBeat);
        scrollBeats = juce::jlimit (0.0, juce::jmax (0.0, loopLen + 4.0 - visible * 0.5), scrollBeats);
        const double rows = visibleRows();
        topPitch = juce::jlimit (juce::jmin (127.0, rows - 1.0), 127.0, topPitch);
    }

    const PianoRollNote& currentDragged() const
    {
        static const PianoRollNote none;
        auto* m = roll();
        if (m == nullptr || selected < 0 || selected >= (int) m->getNotes().size())
            return none;
        return m->getNotes()[(size_t) selected];
    }

    void replaceSelected (const PianoRollNote& changed)
    {
        auto* m = roll();
        if (m == nullptr || selected < 0 || selected >= (int) m->getNotes().size())
            return;

        if (! undoPushed)
        {
            m->pushUndo();
            undoPushed = true;
        }

        auto list = m->getNotes();
        list[(size_t) selected] = changed;
        m->setNotes (std::move (list));
        selectMatching (changed);   // the sort may have moved it
        repaint();
    }

    void selectMatching (const PianoRollNote& n)
    {
        auto* m = roll();
        if (m == nullptr)
            return;
        const auto& list = m->getNotes();
        for (int i = 0; i < (int) list.size(); ++i)
            if (list[(size_t) i].pitch == n.pitch && std::abs (list[(size_t) i].start - n.start) < 1.0e-6
                && std::abs (list[(size_t) i].length - n.length) < 1.0e-6)
            {
                setSelected (i);
                return;
            }
    }

    void setSelected (int index, bool report = true)
    {
        selected = index;
        auto* m = roll();
        if (report && m != nullptr && index >= 0 && index < (int) m->getNotes().size() && onSelectionChanged)
            onSelectionChanged (m->getNotes()[(size_t) index].velocity);
    }

    juce::WeakReference<SynthModule> module;

    static constexpr int keyW = 46;
    static constexpr int rulerH = 22;
    double pxPerBeat { 48.0 };
    double rowH { 14.0 };
    double scrollBeats { 0.0 };
    double topPitch { 84.0 };
    bool follow { false };

    DragMode dragMode { DragMode::none };
    juce::Point<float> downPos;
    double downScroll { 0.0 }, downTop { 0.0 }, downBeat { 0.0 };
    int downPitch { 60 };
    bool moved { false }, undoPushed { false };
    PianoRollNote dragOriginal;
    int selected { -1 };
    std::vector<PianoRollNote> group, groupOriginals;   // several notes selected at once
    bool selectMode { false }, boxAdds { false }, toggleOutOnTap { false };
    juce::Point<float> lastPos;
    double groupAnchorStart { 0.0 }, lastGroupDelta { 0.0 };
    int lastGroupPitch { 0 };
    int lastPreviewPitch { -1 };
    double lastLength { 0.5 };
    int seenEditCounter { -1 };
    double loopDownStart { 0.0 }, loopDownEnd { 0.0 };   // the loop interval as the press found it
};

//==============================================================================
// The panel living inside the module card: toolbar + the grid + a resize grip
//==============================================================================
// A top-bar button that opens a menu (7.0.1): a small arrow on it, so it reads
// as a dropdown
namespace
{
struct RollMenuButton : public juce::TextButton
{
    using juce::TextButton::TextButton;

    void paintButton (juce::Graphics& g, bool highlighted, bool down) override
    {
        juce::TextButton::paintButton (g, highlighted, down);
        const float s = juce::jlimit (2.5f, 4.0f, (float) getHeight() * 0.16f);
        const float cx = (float) getWidth() - 9.0f, cy = (float) getHeight() * 0.5f + 0.5f;
        juce::Path arrow;
        arrow.addTriangle (cx - s, cy - s * 0.55f, cx + s, cy - s * 0.55f, cx, cy + s * 0.6f);
        g.setColour (findColour (getToggleState() ? juce::TextButton::textColourOnId : juce::TextButton::textColourOffId)
                         .withMultipliedAlpha (isEnabled() ? 0.85f : 0.35f));
        g.fillPath (arrow);
    }
};
}

// (7.0.1) The top bar: the transport and what is set most often as they were,
// everything else in dropdowns that say what they hold - Clock, Loop / Once
// and Grid show their choice, Edit, View and MIDI open menus. (7.0.2: the
// zoom buttons H- H+ V- V+ always on the bar, beside View)
class PianoRollPanel : public juce::Component,
                       public aquanode::ExtraContentParamListener,
                       private juce::Timer
{
public:
    explicit PianoRollPanel (PianoRollModule& m) : module (&m), grid (m)
    {
        for (auto* b : { &playButton, &rewindButton, &allButton, &undoButton,
                         static_cast<juce::TextButton*> (&editMenuButton), static_cast<juce::TextButton*> (&viewMenuButton),
                         &zoomOutButton, &zoomInButton, &rowsOutButton, &rowsInButton,
                         static_cast<juce::TextButton*> (&scaleMenuButton),
                         static_cast<juce::TextButton*> (&midiMenuButton) })
        {
            styleButton (*b);
            addAndMakeVisible (*b);
        }
        // (7.0.3) Scale Lock
        scaleMenuButton.setTooltip ("Scale Lock: a root and a scale - every note goes to its nearest note of the scale "
                                    "(exactly between two: the lower), and drawn or moved notes land on it");
        scaleMenuButton.onClick = [this] { showScaleMenu(); };

        zoomOutButton.setTooltip ("Zoom out in time (narrower)");
        zoomInButton.setTooltip ("Zoom in in time (wider)");
        rowsOutButton.setTooltip ("Smaller rows");
        rowsInButton.setTooltip ("Taller rows");
        zoomOutButton.onClick = [this] { grid.zoomHorizontally (1.0 / 1.4, (float) grid.getWidth() * 0.5f); };
        zoomInButton.onClick  = [this] { grid.zoomHorizontally (1.4, (float) grid.getWidth() * 0.5f); };
        rowsOutButton.onClick = [this] { grid.zoomVertically (1.0 / 1.25); };
        rowsInButton.onClick  = [this] { grid.zoomVertically (1.25); };

        playButton.setTooltip ("Play / Pause (Space)");
        rewindButton.setTooltip ("Back to the start (of the loop interval, when there is one)");
        allButton.setTooltip ("Every Piano Roll of the patch at once, from the start: Play All starts them together, "
                              "Stop All stops them and takes them back to the start");
        undoButton.setTooltip ("Undo the last edit (Ctrl+Z)");
        editMenuButton.setTooltip ("Undo, Select Mode, Select All, Copy, Paste, Duplicate, Delete, Clear, the loop interval");
        viewMenuButton.setTooltip ("Fit the loop into view, Follow the playhead");
        midiMenuButton.setTooltip ("Import or export a .mid file");

        playButton.onClick = [this] { if (auto* r = roll()) r->setPlaying (! r->isPlaying()); refreshButtons(); };
        styleButton (recButton);
        recButton.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffe05560));
        recButton.setTooltip ("Record: what you play on the keyboard below or a MIDI keyboard goes into the roll while it plays, "
                              "on the grid (1/16 at the coarsest). It plays through to this roll's MIDI Out, and Undo takes the take back");
        addAndMakeVisible (recButton);
        recButton.onClick = [this]
        {
            if (auto* r = roll())
            {
                r->setRecording (! r->isRecording());
                if (r->isRecording() && ! r->isPlaying()) r->setPlaying (true);
            }
            refreshButtons();
        };
        rewindButton.onClick = [this] { if (auto* r = roll()) r->rewind(); };
        allButton.onClick = [this]
        {
            if (auto* r = roll(); r != nullptr && r->playAllRolls != nullptr)
                r->playAllRolls (! (r->anyRollPlaying != nullptr && r->anyRollPlaying()));
            refreshAllButton();
        };
        undoButton.onClick = [this] { if (auto* r = roll()) r->undo(); };
        editMenuButton.onClick = [this] { showEditMenu(); };
        viewMenuButton.onClick = [this] { showViewMenu(); };
        midiMenuButton.onClick = [this] { showMidiMenu(); };

        auto setupBar = [this] (juce::Slider& s, double lo, double hi, double step, const juce::String& suffix)
        {
            s.setSliderStyle (juce::Slider::LinearBar);
            s.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 80, 22);
            s.setRange (lo, hi, step);
            s.setTextValueSuffix (suffix);
            s.setColour (juce::Slider::trackColourId, rollPalette().accent.withAlpha (0.55f));
            s.setColour (juce::Slider::backgroundColourId, rollPalette().button);
            s.setColour (juce::Slider::textBoxTextColourId, juce::Colours::white);
            s.setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
            addAndMakeVisible (s);
        };
        setupBar (tempoSlider, 20.0, 300.0, 1.0, " bpm");
        setupBar (barsSlider, 1.0, PianoRollModule::kMaxBars, 1.0, " bars");
        setupBar (velSlider, 1.0, 127.0, 1.0, " vel");
        setupBar (swingSlider, 0.0, 100.0, 1.0, "% swing");
        tempoSlider.setTooltip ("Its own tempo (drag, or double-click for 120)");
        barsSlider.setTooltip ("How many bars the roll has");
        velSlider.setTooltip ("Velocity of new notes - and of the selected ones");
        swingSlider.setDoubleClickReturnValue (true, 0.0);
        swingSlider.setTooltip ("Swing: the second sixteenth of every pair comes later (0 % straight, 100 % at three to one)");
        swingSlider.onValueChange = [this]
        {
            if (auto* r = roll())
                r->setParameter ("swing", (float) swingSlider.getValue());
        };
        barsSlider.setSkewFactorFromMidPoint (16.0);
        tempoSlider.setDoubleClickReturnValue (true, 120.0);

        tempoSlider.onValueChange = [this]
        {
            if (auto* r = roll())
                r->setParameter ("tempo", (float) tempoSlider.getValue());
        };
        barsSlider.onValueChange = [this]
        {
            if (auto* r = roll())
                r->setParameter ("bars", (float) barsSlider.getValue());
        };
        velSlider.onValueChange = [this]
        {
            if (auto* r = roll())
                r->setParameter ("newVel", (float) velSlider.getValue());
            if (! settingVelFromSelection)
                grid.setSelectedVelocity ((float) velSlider.getValue() / 127.0f);
        };
        grid.onSelectionChanged = [this] (float v)
        {
            const juce::ScopedValueSetter<bool> svs (settingVelFromSelection, true);
            velSlider.setValue (juce::jlimit (1.0, 127.0, (double) std::round (v * 127.0f)), juce::sendNotificationSync);
        };

        // the dropdowns that show their choice
        clockBox.addItemList ({ "Own Tempo", "Host Tempo" }, 1);
        clockBox.setTooltip ("Clock: its own tempo, or locked to the DAW's (it keeps its own when there is none)");
        clockBox.onChange = [this]
        {
            if (auto* r = roll())
                r->setParameter ("sync", clockBox.getSelectedItemIndex() == 1 ? 1.0f : 0.0f);
            refreshButtons();
        };
        loopBox.addItemList ({ "Loop", "Once" }, 1);
        loopBox.setTooltip ("Loop the bars (or the loop interval), or play them once and stop");
        loopBox.onChange = [this]
        {
            if (auto* r = roll())
                r->setParameter ("loop", loopBox.getSelectedItemIndex() == 1 ? 1.0f : 0.0f);
            refreshButtons();
        };
        {
            int id = 1;
            for (const auto& c : PianoRollModule::gridChoices())
                gridCombo.addItem ("Grid " + c, id++);
        }
        gridCombo.setTooltip ("The grid notes and the loop interval snap to");
        gridCombo.onChange = [this]
        {
            if (auto* r = roll())
                r->setParameter ("grid", (float) gridCombo.getSelectedItemIndex());
        };
        for (auto* c : { &clockBox, &loopBox, &gridCombo })
            addAndMakeVisible (*c);

        statusLabel.setColour (juce::Label::textColourId, juce::Colours::white.withAlpha (0.65f));
        statusLabel.setFont (juce::Font (juce::FontOptions (12.0f)));
        statusLabel.setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (statusLabel);

        addAndMakeVisible (grid);
        addAndMakeVisible (grip);
        grip.onResize = [this] (juce::Point<int> panelPos) { resizeTo (panelPos); };

        timerCallback();   // show the real state straight away, not after the first tick
        startTimerHz (30);
    }

    void resized() override
    {
        auto area = getLocalBounds();

        // the toolbar wraps onto as many rows as the card's width needs
        struct Item { juce::Component* c; int w; };
        const Item items[] = {
            { &playButton, 54 }, { &recButton, 40 }, { &rewindButton, 46 }, { &allButton, 64 }, { &tempoSlider, 84 }, { &clockBox, 108 },
            { &barsSlider, 72 }, { &loopBox, 66 }, { &gridCombo, 90 }, { &velSlider, 66 }, { &swingSlider, 86 },
            { &undoButton, 48 }, { &editMenuButton, 60 }, { &viewMenuButton, 62 },
            { &zoomOutButton, 30 }, { &zoomInButton, 30 }, { &rowsOutButton, 30 }, { &rowsInButton, 30 },
            { &scaleMenuButton, 86 }, { &midiMenuButton, 60 }, { &statusLabel, 170 }
        };

        constexpr int rowH = 24, gap = 3;
        area = area.reduced (4);   // inset inside the dark toolbar strip
        int x = area.getX(), y = area.getY();
        const int right = area.getRight();
        for (const auto& it : items)
        {
            const bool flexible = it.c == &statusLabel;   // shrinks into what is left
            const int w = flexible ? juce::jmax (80, juce::jmin (it.w, right - x)) : it.w;
            const int need = it.c == &zoomOutButton ? 4 * w + 3 * gap : w;   // (7.0.2: H- H+ V- V+ wrap together)
            if (x + need > right && x > area.getX())
            {
                x = area.getX();
                y += rowH + gap;
            }
            it.c->setBounds (x, y, flexible ? juce::jmin (w, right - x) : w, rowH);
            x += w + gap;
        }

        toolbarBottom = y + rowH + 4;
        grid.setBounds (getLocalBounds().withTop (toolbarBottom + 3));
        grip.setBounds (getWidth() - 16, getHeight() - 16, 16, 16);
        grip.toFront (false);

        if (! fittedOnce && grid.getWidth() > 100)
        {
            fittedOnce = true;
            grid.fitLoop();
        }
    }

    void paint (juce::Graphics& g) override
    {
        // the toolbar sits on a dark strip, like the grid below it
        const auto pal = rollPalette();
        const auto strip = getLocalBounds().withHeight (toolbarBottom).toFloat();
        if (pal.plain)
            g.setColour (pal.bgTop);
        else
            g.setGradientFill (juce::ColourGradient (pal.ruler.brighter (0.12f), 0.0f, strip.getY(), pal.bgTop, 0.0f, strip.getBottom(), false));
        g.fillRoundedRectangle (strip, 4.0f);
    }

private:
    // drag handle in the bottom-right corner: resizes the whole module card
    struct ResizeGrip : public juce::Component
    {
        std::function<void (juce::Point<int>)> onResize;

        ResizeGrip() { setMouseCursor (juce::MouseCursor::BottomRightCornerResizeCursor); }

        void paint (juce::Graphics& g) override
        {
            g.setColour (juce::Colours::white.withAlpha (0.55f));
            for (int i = 0; i < 3; ++i)
            {
                const float o = 4.0f + 4.0f * (float) i;
                g.drawLine ((float) getWidth() - o, (float) getHeight() - 2.0f,
                            (float) getWidth() - 2.0f, (float) getHeight() - o, 1.3f);
            }
        }

        void mouseDown (const juce::MouseEvent& e) override
        {
            // keep the grab point under the finger rather than snapping the corner to it
            if (auto* p = getParentComponent())
                grabOffset = getBounds().getBottomRight() - e.getEventRelativeTo (p).getPosition();
        }

        void mouseDrag (const juce::MouseEvent& e) override
        {
            // measured in the panel's coordinates: the panel's top-left never
            // moves while the card grows, so this stays stable under drag and
            // under the canvas zoom
            if (auto* p = getParentComponent())
                if (onResize)
                    onResize (e.getEventRelativeTo (p).getPosition() + grabOffset);
        }

        juce::Point<int> grabOffset;
    };

    PianoRollModule* roll() const { return dynamic_cast<PianoRollModule*> (module.get()); }

    //=== the menus ============================================================
    static void addMenuItem (juce::PopupMenu& m, int id, const juce::String& text, bool enabled, bool ticked = false,
                             const juce::String& shortcut = {})
    {
        juce::PopupMenu::Item item (text);
        item.setID (id).setEnabled (enabled).setTicked (ticked);
       #if ! JUCE_ANDROID
        item.shortcutKeyDescription = shortcut;
       #else
        juce::ignoreUnused (shortcut);
       #endif
        m.addItem (std::move (item));
    }

    void showEditMenu()
    {
        auto* r = roll();
        if (r == nullptr)
            return;
        const int sel = grid.numSelected();
        juce::PopupMenu m;
        addMenuItem (m, 1, "Undo", r->canUndo(), false, "Ctrl+Z");
        m.addSeparator();
        addMenuItem (m, 2, "Select Mode (tap notes, drag a box)", true, grid.isSelectMode(), "Shift");
        addMenuItem (m, 3, "Select All", ! r->getNotes().empty(), false, "Ctrl+A");
        addMenuItem (m, 4, "Select None", sel > 0, false, "Esc");
        m.addSeparator();
        addMenuItem (m, 5, "Copy", sel > 0, false, "Ctrl+C");
        addMenuItem (m, 6, "Paste at the Playhead", grid.canPaste(), false, "Ctrl+V");
        addMenuItem (m, 7, "Duplicate", sel > 0, false, "Ctrl+D");
        m.addSeparator();
        addMenuItem (m, 8, "Delete Selected", sel > 0, false, "Del");
        addMenuItem (m, 9, "Clear All Notes", ! r->getNotes().empty());
        m.addSeparator();
        addMenuItem (m, 10, "Remove the Loop Interval", r->hasLoopRegion());
        juce::Component::SafePointer<PianoRollPanel> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&editMenuButton), [safe] (int result)
        {
            auto* self = safe.getComponent();
            if (self == nullptr || result == 0)
                return;
            auto* rr = self->roll();
            auto& gr = self->grid;
            switch (result)
            {
                case 1:  if (rr != nullptr) rr->undo(); break;
                case 2:  gr.setSelectMode (! gr.isSelectMode()); break;
                case 3:  gr.selectAll(); break;
                case 4:  gr.clearSelection(); break;
                case 5:  gr.copySelected(); break;
                case 6:  gr.pasteAtPlayhead(); break;
                case 7:  gr.duplicateSelected(); break;
                case 8:  gr.deleteSelected(); break;
                case 9:  gr.clearAll(); break;
                case 10: if (rr != nullptr) rr->clearLoopRegion(); break;
                default: break;
            }
            self->refreshButtons();
            gr.repaint();
        });
    }

    void showViewMenu()
    {
        juce::PopupMenu m;
        addMenuItem (m, 1, "Fit the Loop into View", true);
        addMenuItem (m, 6, "Follow the Playhead", true, grid.isFollowing());   // (the zooms: H- H+ V- V+ on the bar)
        juce::Component::SafePointer<PianoRollPanel> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&viewMenuButton), [safe] (int result)
        {
            auto* self = safe.getComponent();
            if (self == nullptr)
                return;
            auto& gr = self->grid;
            switch (result)
            {
                case 1: gr.fitLoop(); break;
                case 6: gr.setFollowPlayhead (! gr.isFollowing()); break;
                default: break;
            }
        });
    }

    // (7.0.3) the Scale dropdown: Off, the root, the scale
    void showScaleMenu()
    {
        auto* r = roll();
        if (r == nullptr) return;
        juce::PopupMenu m;
        aquanode::rollscale::fillMenu (m, r->scaleType(), r->scaleRoot());
        juce::Component::SafePointer<PianoRollPanel> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&scaleMenuButton), [safe] (int result)
        {
            auto* self = safe.getComponent();
            auto* r = self != nullptr ? self->roll() : nullptr;
            if (r == nullptr || result <= 0) return;
            namespace rs = aquanode::rollscale;
            if (result == rs::kOffId) r->setScale (0, r->scaleRoot());
            else if (result >= rs::kTypeBase) r->setScale (result - rs::kTypeBase, r->scaleRoot());
            else if (result >= rs::kRootBase)
                r->setScale (rs::isOn (r->scaleType()) ? r->scaleType() : 1, result - rs::kRootBase);   // (a root alone: its Major)
            self->refreshButtons();
            self->grid.repaint();
        });
    }

    void showMidiMenu()
    {
        juce::PopupMenu m;
        addMenuItem (m, 1, "Import a MIDI File...", true);
        addMenuItem (m, 2, "Export as a MIDI File...", true);
        juce::Component::SafePointer<PianoRollPanel> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&midiMenuButton), [safe] (int result)
        {
            if (auto* self = safe.getComponent())
                if (auto* r = self->roll())
                {
                    if (result == 1) r->chooseAndImportMidi();
                    if (result == 2) r->chooseAndExportMidi();
                }
        });
    }

    void resizeTo (juce::Point<int> bottomRight)
    {
        auto* r = roll();
        if (r == nullptr)
            return;

        // the card is the panel plus the module's side padding (10 px each side)
        const int newW = juce::jlimit (PianoRollModule::kMinWidth, PianoRollModule::kMaxWidth, bottomRight.x + 20);
        const int newH = juce::jlimit (PianoRollModule::kMinHeight, PianoRollModule::kMaxHeight, bottomRight.y);
        if (newW == r->preferredModuleWidth() && newH == r->extraContentHeight())
            return;

        r->setParameter ("viewW", (float) newW);
        r->setParameter ("viewH", (float) newH);
        if (paramsChangedByContent)
            paramsChangedByContent();   // the editor re-measures the card
    }

    void syncControlsFromModule()
    {
        auto* r = roll();
        if (r == nullptr)
            return;

        if (! tempoSlider.isMouseButtonDown())
            tempoSlider.setValue (r->getParameter ("tempo"), juce::dontSendNotification);
        if (! barsSlider.isMouseButtonDown())
            barsSlider.setValue (r->numBars(), juce::dontSendNotification);
        if (! swingSlider.isMouseButtonDown())
            swingSlider.setValue (r->getParameter ("swing"), juce::dontSendNotification);
        if (! velSlider.isMouseButtonDown() && ! settingVelFromSelection)
            velSlider.setValue (r->getParameter ("newVel"), juce::dontSendNotification);
        gridCombo.setSelectedItemIndex ((int) std::lround (r->getParameter ("grid")), juce::dontSendNotification);
        clockBox.setSelectedItemIndex (r->wantsHostTempo() ? 1 : 0, juce::dontSendNotification);
        loopBox.setSelectedItemIndex (r->getParameter ("loop") > 0.5f ? 1 : 0, juce::dontSendNotification);
        refreshButtons();
    }

    void refreshButtons()
    {
        auto* r = roll();
        if (r == nullptr)
            return;
        // (6.7.12) while a Fruit Arranger's song plays it, the song has the transport
        const bool song = r->isSongDriven();
        playButton.setButtonText (song ? "Song" : r->isPlaying() ? "Pause" : "Play");
        playButton.setToggleState (song || r->isPlaying(), juce::dontSendNotification);
        playButton.setEnabled (! song);
        recButton.setToggleState (r->isRecording(), juce::dontSendNotification);
        undoButton.setEnabled (r->canUndo());
        tempoSlider.setEnabled (! (r->wantsHostTempo() && r->isHostTempoAvailable()));
        editMenuButton.setToggleState (grid.isSelectMode(), juce::dontSendNotification);   // (lit while Select Mode is on)
        // (7.0.3) the scale, lit while one is chosen
        scaleMenuButton.setButtonText (aquanode::rollscale::label (r->scaleType(), r->scaleRoot()));
        scaleMenuButton.setToggleState (aquanode::rollscale::isOn (r->scaleType()), juce::dontSendNotification);
    }

    // "Stop All" while any Piano Roll plays, else "Play All"
    void refreshAllButton()
    {
        auto* r = roll();
        const bool any = r != nullptr && r->anyRollPlaying != nullptr && r->anyRollPlaying();
        const juce::String text (any ? "Stop All" : "Play All");
        if (allButton.getButtonText() != text)
            allButton.setButtonText (text);
        allButton.setEnabled (r != nullptr && r->playAllRolls != nullptr);
    }

    void timerCallback() override
    {
        auto* r = roll();
        if (r == nullptr)
            return;

        r->collectRecorded();
        syncControlsFromModule();
        refreshAllButton();
        // (6.7.12) its number on a Fruit Arranger, so the two are easy to match
        const int an = r->isInputConnected (0) ? r->arrangerNumber.load (std::memory_order_relaxed) : 0;
        statusLabel.setText ((an > 0 ? "Arranger " + juce::String (an) + "   " : juce::String())
                                 + formatBeatPosition (r->getPlayheadBeats()) + "   " + tempoStatus (*r),
                             juce::dontSendNotification);
        refreshButtons();
        grid.tick();
    }

    juce::WeakReference<SynthModule> module;
    PianoRollGrid grid;
    ResizeGrip grip;

    juce::TextButton recButton { "Rec" };
    juce::TextButton playButton { "Play" }, rewindButton { "Start" }, allButton { "Play All" }, undoButton { "Undo" };
    juce::TextButton zoomOutButton { "H-" }, zoomInButton { "H+" }, rowsOutButton { "V-" }, rowsInButton { "V+" };
    RollMenuButton editMenuButton { "Edit" }, viewMenuButton { "View" }, midiMenuButton { "MIDI" };
    RollMenuButton scaleMenuButton { "Scale" };   // (7.0.3)
    juce::Slider tempoSlider, barsSlider, velSlider, swingSlider;
    juce::ComboBox clockBox, loopBox, gridCombo;
    juce::Label statusLabel;
    bool settingVelFromSelection { false };
    bool fittedOnce { false };
    int toolbarBottom { 0 };
};

std::unique_ptr<juce::Component> PianoRollModule::createExtraContentComponent()
{
    return std::make_unique<PianoRollPanel> (*this);
}

//==============================================================================
static ModuleDescriptor pianoRollDescriptor()
{
    ModuleDescriptor d;
    d.typeId = "util.pianoroll";
    d.displayName = "Piano Roll";
    d.description =
        "A looping note sequencer you draw into, right in the card: time on x axis, pitch on y; drag the "
        "corner grip to make it bigger. Import/Export to read and write .mid files. Its MIDI Out feeds any "
        "MIDI In - generators, the drums, a MIDI Add - and like the Arp it replaces the played "
        "keys there. Host locks to the DAW tempo, and keeps its own tempo when there is none. Drag along "
        "the ruler for a loop interval (its edges move its ends, a drag inside moves it, two taps remove it). "
        "Scale locks every note to a root and a scale: notes off it go to its nearest note (exactly between two, "
        "the lower), and drawn, moved, pasted or recorded notes land on it; Undo gives the notes and the scale "
        "before back. The keys it leaves out have darker rows.";
    d.section = ModuleSection::Utility;
    d.sidebarOrder = 25;
    d.sockets = {
        midiOut ("midiOut", "MIDI Out"),
        // (6.7.12) the Fruit Arranger's link, wired by the graph itself - no cable
        hiddenSocket (modIn ("songIn", "Song In")),
        tempoIn()   // (6.9.10: tempo per lane - wins over its own Tempo and Sync)
    };
    d.params = {
        // all owned by the panel inside the card, saved with the patch
        makeRotary ("tempo",   "Tempo",    20.0f, 300.0f, 120.0f, 9, {}, false, 1.0f).hide().noMod(),
        makeRotary ("bars",    "Bars",     1.0f, (float) PianoRollModule::kMaxBars, 4.0f, 9, {}, true, 1.0f).hide().noMod(),
        makeCombo  ("sync",    "Clock",    { "Own Tempo", "Host Tempo" }, 0, 9, 3).hide().noMod(),
        makeCombo  ("loop",    "Mode",     { "Loop", "Once" }, 0, 9, 2).hide().noMod(),
        makeRotary ("playing", "Playing",  0.0f, 1.0f, 0.0f, 9, {}, false, 1.0f).hide().noMod(),
        makeRotary ("grid",    "Grid",     0.0f, 8.0f, 3.0f, 9, {}, false, 1.0f).hide().noMod(),
        makeRotary ("newVel",  "Velocity", 1.0f, 127.0f, 100.0f, 9, {}, false, 1.0f).hide().noMod(),

        // the card's size (drag the grip in its bottom-right corner)
        makeRotary ("viewW", "Width",  (float) PianoRollModule::kMinWidth,  (float) PianoRollModule::kMaxWidth,
                    (float) PianoRollModule::kDefaultWidth, 9, {}, false, 1.0f).hide().noMod(),
        makeRotary ("viewH", "Height", (float) PianoRollModule::kMinHeight, (float) PianoRollModule::kMaxHeight,
                    (float) PianoRollModule::kDefaultHeight, 9, {}, false, 1.0f).hide().noMod(),
        // the second sixteenth of every pair later: 0 straight, 100 three to one
        makeRotary ("swing", "Swing", 0.0f, 100.0f, 0.0f, 9, "%").hide().noMod(),
        // (7.0.1) the loop interval, in beats (none while its end is not past its start): drawn on the ruler
        makeRotary ("loopStart", "Loop Start", 0.0f, (float) (PianoRollModule::kMaxBars * PianoRollModule::kBeatsPerBar), 0.0f, 9).hide().noMod(),
        makeRotary ("loopEnd",   "Loop End",   0.0f, (float) (PianoRollModule::kMaxBars * PianoRollModule::kBeatsPerBar), 0.0f, 9).hide().noMod(),
        // (7.0.3) Scale Lock: the toolbar's Scale dropdown
        makeCombo  ("scaleType", "Scale",      aquanode::rollscale::typeChoices(), 0, 9, 2).hide().noMod(),
        makeCombo  ("scaleRoot", "Scale Root", aquanode::rollscale::rootChoices(), 0, 9, 2).hide().noMod()
    };
    return d;
}

AQUANODE_REGISTER_MODULE (PianoRollModule, pianoRollDescriptor)
