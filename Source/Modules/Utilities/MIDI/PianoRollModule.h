#pragma once

#include "../../Core/ModuleCore.h"

// Piano Roll - a looping note sequencer you draw into. Time runs left to
// right, pitch bottom to top. Its Midi Out goes into anything with a Midi
// In / Add Midi In (generators, the drums, a Midi Add to chord it up), and
// like the Arp it REPLACES the played keys for whatever it feeds.
//
// The whole roll lives in the module card: transport and tools on top, the
// grid below, where notes are drawn, moved, stretched and deleted and where
// you slide around. The card is wider than other modules and can be resized
// from the grip in its bottom-right corner. Up to kMaxBars bars, 4/4.
//
// Tempo: its own Tempo knob, or "Host" to lock to the DAW. Locking is always
// safe - when there is no host tempo (standalone exe, Android app, a host
// that reports none) it quietly keeps running on the Tempo knob and the UI
// says so. Locking follows the host's TEMPO only; play/pause stay yours.
//
// MIDI files: Import replaces the notes with every note of every track of a
// .mid file (tempo taken from the file); Export writes a type-1 .mid with
// one track. On Android both go through the Storage Access Framework the
// same way Record and the sample loader do (content:// documents).
//
// Threading: the editable note list belongs to the message thread. Every
// edit publishes an immutable sorted snapshot that the audio thread latches
// once per block, so drawing while it plays never blocks or tears.
struct PianoRollNote
{
    double start { 0.0 };     // beats from the start of the loop
    double length { 1.0 };    // beats
    int pitch { 60 };
    float velocity { 0.8f };  // 0..1
};

class PianoRollModule : public aquanode::SynthModule
{
public:
    // must match the descriptor's param order
    enum ParamIndex { pTempo = 0, pBars, pSync, pLoop, pPlaying, pGrid, pNewVelocity, pViewW, pViewH, pSwing, pLoopStart, pLoopEnd,
                      pScaleType, pScaleRoot };

    static constexpr int kMaxBars = 256;
    static constexpr int kMaxNotes = 8192;
    static constexpr double kBeatsPerBar = 4.0;

    using NoteList = std::vector<PianoRollNote>;

    PianoRollModule();
    ~PianoRollModule() override;

    bool midiSourceReplacesInput() const override { return true; }
    bool isMidiNoteDriver() const override { return true; }
    bool runsWithoutListeners() const override { return true; }   // playhead moves even unpatched

    // Record: it hears what is played on the keys (the on-screen keyboard, a
    // MIDI keyboard, the host's MIDI). While Record is on, those notes go out
    // of its Midi Out as they are played, and - while it plays - into the roll.
    bool wantsRawMidi() const override { return true; }
    bool playedKeysReachRawMidi (const aquanode::ModuleDescriptor&) const override { return true; }
    void rawMidiMessage (const juce::MidiMessage& message) override;
    bool isRecording() const { return recording.load (std::memory_order_relaxed); }
    void setRecording (bool shouldRecord);          // message thread; one Undo step per take
    void collectRecorded();                         // message thread: the notes played since the last call

    void prepare (double sr) override;
    void reset() override;
    void blockStart() override;
    int midiDriverAdvanceEvents (double sr, aquanode::MidiDriverEvent* events, int maxEvents) override;

    //=== Fruit Arranger (6.7.12) ==============================================
    // Its hidden Song In: while a Fruit Arranger's song plays, 2 + where in the
    // pattern the roll is (beats), or 1 (no block of it now: silent); with the
    // song stopped (0 - also what a fresh link reads - or nothing linked) the
    // roll is its own as before.
    void processSample (const aquanode::StereoFrame* inputs, aquanode::StereoFrame*) override { songValue = inputs[0][0]; }
    bool isSongDriven() const { return uiSongDriven.load (std::memory_order_relaxed); }
    // its number on the arranger (0: on none) - set by the arranger's check
    std::atomic<int> arrangerNumber { 0 };

    //=== editing (message thread) =============================================
    const NoteList& getNotes() const { return notes; }
    void setNotes (NoteList newNotes);              // sorts, clamps and publishes
    void pushUndo();                                // call once before an edit gesture
    bool undo();
    bool canUndo() const { return ! undoStack.empty(); }

    //=== Scale Lock (7.0.3) ===================================================
    // While a scale is chosen every note lies on it: those already there are moved to its
    // nearest note (a tie: down) when it is chosen - one Undo step - and every edit after
    // (a note drawn, moved, pasted, recorded) lands on it too.
    int scaleType() const { return (int) std::lround (getParameterBase (pScaleType)); }
    int scaleRoot() const { return juce::jlimit (0, 11, (int) std::lround (getParameterBase (pScaleRoot))); }
    int snapToScale (int pitch) const;
    void setScale (int type, int root);

    int numBars() const;
    double loopLengthBeats() const { return numBars() * kBeatsPerBar; }
    double gridBeats() const;
    static const juce::StringArray& gridChoices();

    //=== transport (message thread) ===========================================
    bool isPlaying() const { return getParameter ("playing") > 0.5f; }
    void setPlaying (bool shouldPlay) { setParameter ("playing", shouldPlay ? 1.0f : 0.0f); }
    void rewind() { seek (hasLoopRegion() ? loopRegionStart() : 0.0); }   // (7.0.1: to the loop interval's start)

    //=== the loop interval (7.0.1) ============================================
    // Drawn on the ruler: while the playhead is before its end, it comes round
    // at its end to its start (Once: stops there); past its end it plays on to
    // the bars' end and comes round to its start. Saved with the patch (beats).
    double loopRegionStart() const { return juce::jlimit (0.0, loopLengthBeats(), (double) getParameter ("loopStart")); }
    double loopRegionEnd() const { return juce::jlimit (0.0, loopLengthBeats(), (double) getParameter ("loopEnd")); }
    bool hasLoopRegion() const { return loopRegionEnd() - loopRegionStart() > 1.0e-6; }
    void setLoopRegion (double start, double end)
    {
        setParameter ("loopStart", (float) juce::jmax (0.0, juce::jmin (start, end)));
        setParameter ("loopEnd", (float) juce::jmax (start, end));
    }
    void clearLoopRegion() { setParameter ("loopStart", 0.0f); setParameter ("loopEnd", 0.0f); }
    void seek (double beat) { seekRequest.store (juce::jmax (0.0, beat), std::memory_order_release); }

    double getPlayheadBeats() const { return uiPlayhead.load (std::memory_order_relaxed); }
    double getEffectiveBpm() const { return uiBpm.load (std::memory_order_relaxed); }
    bool wantsHostTempo() const { return getParameter ("sync") > 0.5f; }
    bool isHostTempoAvailable() const { return uiHostTempo.load (std::memory_order_relaxed); }

    //=== every Piano Roll at once (Play All / Stop All on any card) ===========
    // Handed to every Piano Roll by the processor. playAllRolls (true) sends
    // all of them back to the start and plays them, (false) stops them there;
    // the command reaches every roll in the same audio block
    // (HostTransport::rollCommand), so they start and stop on the same sample.
    std::function<void (bool play)> playAllRolls;
    std::function<bool()> anyRollPlaying;

    // plays a short note right away, so placing a note lets you hear it
    void previewNote (int pitch, float velocity01);

    //=== MIDI files ===========================================================
    void chooseAndImportMidi();
    void chooseAndExportMidi();
    bool importMidi (juce::InputStream& in);        // replaces the notes
    bool exportMidi (juce::OutputStream& out) const;

    //=== UI / state ===========================================================
    void uiButtonClicked (const juce::String& paramId) override;
    std::unique_ptr<juce::Component> createExtraContentComponent() override;
    // the card holds the whole roll and can be resized from its corner grip
    static constexpr int kDefaultWidth = 520, kMinWidth = 380, kMaxWidth = 1800;
    static constexpr int kDefaultHeight = 290, kMinHeight = 200, kMaxHeight = 1200;
    int extraContentHeight() const override
    {
        return juce::jlimit (kMinHeight, kMaxHeight, (int) std::lround (getParameter ("viewH")));
    }
    int preferredModuleWidth() const override
    {
        return juce::jlimit (kMinWidth, kMaxWidth, (int) std::lround (getParameter ("viewW")));
    }

    juce::String saveCustomState() const override;
    void loadCustomState (const juce::String& state) override;

    // a counter the UI polls to notice note changes made elsewhere (import,
    // patch load, undo from the other view)
    int getEditCounter() const { return editCounter.load (std::memory_order_relaxed); }

private:
    void publish();
    void releaseAllActive (aquanode::MidiDriverEvent* events, int& n, int maxEvents);
    size_t firstNoteAtOrAfter (double beat) const;

    //=== message thread =======================================================
    NoteList notes;
    // (7.0.3) a step keeps the scale too: Undo after choosing a scale gives back the notes and the scale before
    struct UndoStep { NoteList notes; int scaleType { 0 }, scaleRoot { 0 }; };
    std::vector<UndoStep> undoStack;
    std::vector<std::shared_ptr<const NoteList>> retired;   // freed here, never on the audio thread
    std::unique_ptr<juce::FileChooser> chooser;
    std::atomic<int> editCounter { 0 };

    //=== shared ===============================================================
    mutable juce::SpinLock snapshotLock;
    std::shared_ptr<const NoteList> published;
    std::atomic<double> seekRequest { -1.0 };

    // Play All / Stop All (audio thread): the last command seen, and one to
    // apply at the next sample
    juce::uint32 lastRollCommand { 0 };
    bool rollCommandKnown { false }, rollCommandPending { false }, rollCommandPlays { false };

    juce::AbstractFifo previewFifo { 32 };
    std::array<std::pair<int, float>, 32> previewData {};

    std::atomic<double> uiPlayhead { 0.0 };
    std::atomic<bool> uiSongDriven { false };
    std::atomic<double> uiBpm { 120.0 };
    std::atomic<bool> uiHostTempo { false };

    //=== audio thread =========================================================
    std::shared_ptr<const NoteList> audioNotes;
    size_t nextIndex { 0 };
    double position { 0.0 };          // beats into the loop
    bool wasPlaying { false };
    bool listChanged { false };

    float songValue { 0.0f };         // Song In (6.7.12), as read (the arranger sends it two samples ahead)
    bool songDriven { false };
    double songPos { -1.0 };          // where the song had us on the last sample (< 0: no block)

    double activeEnd[128] {};         // beat the note ends; < 0 = not sounding
    int activeList[128] {};
    int numActive { 0 };

    // Record
    std::atomic<bool> recording { false };
    struct ThruEvent { int pitch; float velocity; bool on; };
    std::array<ThruEvent, 64> thruEvents {};
    int numThru { 0 };
    bool thruHeld[128] {};
    int numThruHeld { 0 };
    double recStart[128];             // beat the held key went down; < 0 = not being recorded
    float recVelocity[128] {};
    double recLoopLen { 16.0 };
    juce::AbstractFifo recFifo { 512 };
    std::array<PianoRollNote, 512> recData {};

    int previewLeft[128] {};          // samples until a preview note lets go
    std::array<std::pair<int, float>, 32> pendingPreviews {};
    int numPendingPreviews { 0 };

};
