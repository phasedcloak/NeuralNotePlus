//
// Created by Damien Ronssin on 11.03.23.
//

#include "MidiFileWriter.h"
#include "LyricTranscriber.h"
#include <cmath>

bool MidiFileWriter::writeMidiFile(const std::vector<Notes::Event>& inNoteEvents,
                                   const File& fileToUse,
                                   const TimeQuantizeOptions::TimeQuantizeInfo& inInfo,
                                   double inExportBpm,
                                   PitchBendModes inPitchBendMode,
                                   const std::vector<LyricTranscriber::LyricEvent>& inLyrics) const
{
    MidiFile midiFile;
    midiFile.setTicksPerQuarterNote(mTicksPerQuarterNote);

    // --- Track 0: tempo + lyrics (many DAWs expect lyrics on a dedicated track) ---
    MidiMessageSequence tempoAndLyricsTrack;

    tempoAndLyricsTrack.addEvent(
        MidiMessage::tempoMetaEvent(static_cast<int>(_BPMToMicrosecondsPerQuarterNote(inExportBpm))), 0);

    for (const auto& lyric : inLyrics)
    {
        int tick = _secondsToTicks(lyric.startTime, inExportBpm, mTicksPerQuarterNote);
        tempoAndLyricsTrack.addEvent(MidiMessage::textMetaEvent(1, lyric.text), tick);
    }

    // Dummy note on ch16 so DAWs render this as an active track and show text events.
    if (!inLyrics.empty())
    {
        tempoAndLyricsTrack.addEvent(MidiMessage::noteOn (16, 0, (uint8) 1), 0);
        tempoAndLyricsTrack.addEvent(MidiMessage::noteOff(16, 0, (uint8) 0), 1);
    }

    tempoAndLyricsTrack.updateMatchedPairs();
    midiFile.addTrack(tempoAndLyricsTrack);

    // --- Track 1: notes ---
    MidiMessageSequence noteTrack;

    for (const auto& event : inNoteEvents)
    {
        int startTick = _secondsToTicks(event.startTime, inExportBpm, mTicksPerQuarterNote);
        int endTick   = _secondsToTicks(event.endTime,   inExportBpm, mTicksPerQuarterNote);

        // amplitude is 0.0–1.0; scale to MIDI velocity 1–127.
        auto velocity = static_cast<uint8>(juce::jlimit(1, 127, (int)(event.amplitude * 127.0)));

        noteTrack.addEvent(MidiMessage::noteOn (1, event.pitch, velocity),      startTick);
        noteTrack.addEvent(MidiMessage::noteOff(1, event.pitch, (uint8_t) 0),   endTick);
    }

    noteTrack.updateMatchedPairs();
    midiFile.addTrack(noteTrack);

    FileOutputStream outputStream(fileToUse);
    if (!outputStream.openedOk())
        return false;

    return midiFile.writeTo(outputStream);
}

double MidiFileWriter::_BPMToMicrosecondsPerQuarterNote(double inTempoBPM)
{
    return 60000000.0 / inTempoBPM;
}

int MidiFileWriter::_secondsToTicks(double inSeconds, double inBpm, int inTicksPerQuarterNote)
{
    double quarterNotes = inSeconds * (inBpm / 60.0);
    return static_cast<int>(std::round(quarterNotes * inTicksPerQuarterNote));
}
