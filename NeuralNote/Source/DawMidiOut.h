#pragma once

#include <JuceHeader.h>
#include "Notes.h"

// Emits MIDI events synchronized to the DAW's transport position.
// This is separate from Player's own-transport MIDI output — Player handles
// preview playback, DawMidiOut handles host-recording from the DAW timeline.
//
// When the host is playing and MIDI Out is enabled, this class walks the
// transcribed note vector and adds note-on/off events to the processBlock
// output MidiBuffer at the correct per-sample offsets.
//
// Thread safety: must only be called from the audio thread.
class DawMidiOut
{
public:
    // Call once per processBlock.
    // - outMidi: the MidiBuffer passed to AudioProcessor::processBlock
    // - numSamples / sampleRate: block geometry
    // - playhead: may be nullptr (standalone); if nullptr, does nothing
    // - notes: the post-processed note vector from TranscriptionManager
    // - isEnabled: respects the "MIDI Out" toggle in Settings
    void processBlock (juce::MidiBuffer&                  outMidi,
                       int                                numSamples,
                       double                             sampleRate,
                       juce::AudioPlayHead*               playhead,
                       const std::vector<Notes::Event>&   notes,
                       bool                               isEnabled);

    // Send note-off for all currently active notes and reset state.
    // Call when the processor is reset/cleared.
    void reset (juce::MidiBuffer& outMidi);

    // Reset state without emitting note-offs (e.g. on prepareToPlay).
    void resetSilent();

private:
    void _sendAllNotesOff (juce::MidiBuffer& buf, int sampleOffset = 0);

    std::array<int, 128> mActiveNotes {};
    double               mLastBlockEndTimeSecs = -1.0;
    bool                 mWasActive            = false;

    // Hysteresis window: if the new DAW position differs from expected by
    // more than this, treat it as a seek and send note-offs first.
    static constexpr double kSeekThresholdSecs = 0.1;
};
