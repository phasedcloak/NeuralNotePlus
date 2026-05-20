//
// PR4: MidiFileWriter correctness — tracks, ticks, lyric meta events, velocity range.
//

#ifndef NN_MIDI_WRITER_TEST_H
#define NN_MIDI_WRITER_TEST_H

#include <JuceHeader.h>

#include "MidiFileWriter.h"
#include "Notes.h"
#include "TimeQuantizeOptions.h"
#include "LyricTranscriber.h"

static bool midi_writer_test()
{
    const double bpm = 120.0;
    const int ticksPerQuarter = 960;

    MidiFileWriter writer;

    std::vector<Notes::Event> notes;
    Notes::Event e1{};
    e1.startTime = 0.0;
    e1.endTime = 0.5;
    e1.pitch = 60;
    e1.amplitude = 1.0;
    Notes::Event e2{};
    e2.startTime = 0.5;
    e2.endTime = 1.0;
    e2.pitch = 64;
    e2.amplitude = 0.5;
    Notes::Event e3{}; // amplitude 0 must clamp to velocity 1, not 0 (no silent note-on)
    e3.startTime = 1.0;
    e3.endTime = 1.25;
    e3.pitch = 67;
    e3.amplitude = 0.0;
    notes.push_back(e1);
    notes.push_back(e2);
    notes.push_back(e3);

    std::vector<LyricTranscriber::LyricEvent> lyrics{
        {"hello", 0.0,  0.5},
        {"world", 0.5,  1.0},
    };

    TimeQuantizeOptions::TimeQuantizeInfo info;
    info.bpm = bpm;

    auto tempFile = juce::File::getSpecialLocation(juce::File::tempDirectory)
                        .getChildFile("nn_midi_writer_test.mid");
    tempFile.deleteFile();

    bool ok = writer.writeMidiFile(notes, tempFile, info, bpm, NoPitchBend, lyrics);
    if (!ok) {
        std::cerr << "writeMidiFile returned false\n";
        return false;
    }

    juce::FileInputStream in(tempFile);
    if (!in.openedOk()) {
        std::cerr << "could not reopen written midi file\n";
        return false;
    }

    juce::MidiFile mf;
    if (!mf.readFrom(in)) {
        std::cerr << "MidiFile::readFrom failed\n";
        return false;
    }

    if (mf.getNumTracks() != 2) {
        std::cerr << "expected 2 tracks, got " << mf.getNumTracks() << "\n";
        return false;
    }

    const auto* tempoLyricTrack = mf.getTrack(0);
    int lyricMetaCount = 0;
    int tempoCount = 0;
    std::vector<int> lyricTicks;
    for (int i = 0; i < tempoLyricTrack->getNumEvents(); ++i) {
        const auto& msg = tempoLyricTrack->getEventPointer(i)->message;
        if (msg.isTempoMetaEvent()) ++tempoCount;
        if (msg.isTextMetaEvent() && msg.getMetaEventType() == 1) {
            ++lyricMetaCount;
            lyricTicks.push_back(static_cast<int>(msg.getTimeStamp()));
        }
    }
    if (tempoCount != 1) {
        std::cerr << "expected 1 tempo event, got " << tempoCount << "\n";
        return false;
    }
    if (lyricMetaCount != 2) {
        std::cerr << "expected 2 lyric meta events, got " << lyricMetaCount << "\n";
        return false;
    }

    // Dummy note on ch16 at tick 0 should be present so DAWs render the track.
    bool sawDummyNote = false;
    for (int i = 0; i < tempoLyricTrack->getNumEvents(); ++i) {
        const auto& msg = tempoLyricTrack->getEventPointer(i)->message;
        if (msg.isNoteOn() && msg.getChannel() == 16 && msg.getNoteNumber() == 0) {
            sawDummyNote = true;
            break;
        }
    }
    if (!sawDummyNote) {
        std::cerr << "expected dummy note-on on ch16 in lyric track\n";
        return false;
    }
    // 0.0 s -> tick 0; 0.5 s @ 120 bpm = 1 quarter = 960 ticks
    if (std::abs(lyricTicks[0] - 0) > 1 || std::abs(lyricTicks[1] - ticksPerQuarter) > 1) {
        std::cerr << "lyric ticks off: " << lyricTicks[0] << ", " << lyricTicks[1] << "\n";
        return false;
    }

    const auto* noteTrack = mf.getTrack(1);
    int noteOnCount = 0;
    bool sawClampedVelocity = false;
    for (int i = 0; i < noteTrack->getNumEvents(); ++i) {
        const auto& msg = noteTrack->getEventPointer(i)->message;
        if (msg.isNoteOn()) {
            ++noteOnCount;
            if (msg.getNoteNumber() == 67 && msg.getVelocity() == 1)
                sawClampedVelocity = true;
            if (msg.getVelocity() == 0) {
                std::cerr << "note-on with velocity 0 (should be clamped to 1)\n";
                return false;
            }
        }
    }
    if (noteOnCount != 3) {
        std::cerr << "expected 3 note-on, got " << noteOnCount << "\n";
        return false;
    }
    if (!sawClampedVelocity) {
        std::cerr << "amplitude=0 note did not clamp to velocity=1\n";
        return false;
    }

    tempFile.deleteFile();
    std::cout << "midi_writer_test OK\n";
    return true;
}

#endif // NN_MIDI_WRITER_TEST_H
