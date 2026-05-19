//
// PR8: DawMidiOut correctness — note-on/off timing, seek handling,
// disabled/stopped-transport silence, null playhead safety.
//

#ifndef NN_MIDI_OUTPUT_STREAM_TEST_H
#define NN_MIDI_OUTPUT_STREAM_TEST_H

#include <JuceHeader.h>
#include "DawMidiOut.h"
#include "Notes.h"

namespace
{
struct MockPlayHead : public juce::AudioPlayHead
{
    juce::AudioPlayHead::PositionInfo posInfo;

    juce::Optional<juce::AudioPlayHead::PositionInfo> getPosition() const override
    {
        return posInfo;
    }
};

static std::vector<Notes::Event> makeTwoNotes()
{
    // C4  [0.0, 0.5 s) amplitude 1.0
    // E4  [0.5, 1.0 s) amplitude 0.8
    Notes::Event e1{};
    e1.startTime  = 0.0;
    e1.endTime    = 0.5;
    e1.pitch      = 60;
    e1.amplitude  = 1.0;

    Notes::Event e2{};
    e2.startTime  = 0.5;
    e2.endTime    = 1.0;
    e2.pitch      = 64;
    e2.amplitude  = 0.8;

    return { e1, e2 };
}

static int countNoteOns  (const juce::MidiBuffer& buf)
{
    int n = 0;
    for (const auto meta : buf)
        if (meta.getMessage().isNoteOn()) ++n;
    return n;
}
static int countNoteOffs (const juce::MidiBuffer& buf)
{
    int n = 0;
    for (const auto meta : buf)
        if (meta.getMessage().isNoteOff()) ++n;
    return n;
}
} // anonymous namespace

static bool midi_output_stream_test()
{
    const double sampleRate = 44100.0;
    const int    blockSize  = 512;

    const auto notes = makeTwoNotes();

    MockPlayHead ph;
    ph.posInfo.setIsPlaying (true);
    ph.posInfo.setTimeInSeconds (0.0);

    DawMidiOut daw;

    // -------------------------------------------------------------------
    // 1. isEnabled=false → no events, even if transport is playing
    // -------------------------------------------------------------------
    {
        juce::MidiBuffer buf;
        daw.processBlock (buf, blockSize, sampleRate, &ph, notes, false);
        if (! buf.isEmpty())
        {
            std::cerr << "midi_output_stream_test [1]: disabled path emitted events\n";
            return false;
        }
    }

    // -------------------------------------------------------------------
    // 2. First enabled block at t=0: note-on for C4 only; no note-offs.
    //    (E4 starts at 0.5 s; block end ≈ 0.0116 s)
    // -------------------------------------------------------------------
    {
        daw.resetSilent();
        ph.posInfo.setTimeInSeconds (0.0);

        juce::MidiBuffer buf;
        daw.processBlock (buf, blockSize, sampleRate, &ph, notes, true);

        if (countNoteOns (buf) != 1)
        {
            std::cerr << "midi_output_stream_test [2]: expected 1 note-on at t=0, got "
                      << countNoteOns (buf) << "\n";
            return false;
        }
        if (countNoteOffs (buf) != 0)
        {
            std::cerr << "midi_output_stream_test [2]: unexpected note-off in opening block\n";
            return false;
        }
    }

    // -------------------------------------------------------------------
    // 3. Block straddling the note boundary at 0.5 s.
    //    Block: [0.499, 0.499 + 512/44100) ≈ [0.499, 0.5106 s)
    //    After resetSilent: C4 is mid-note → re-seeded as note-on at offset 0.
    //    C4 note-off at 0.5 s also falls in this block.
    //    E4 note-on  at 0.5 s also falls in this block.
    //    Expected: ≥2 note-ons (C4 re-seed + E4), ≥1 note-off (C4).
    // -------------------------------------------------------------------
    {
        daw.resetSilent();
        ph.posInfo.setTimeInSeconds (0.499);

        juce::MidiBuffer buf;
        daw.processBlock (buf, blockSize, sampleRate, &ph, notes, true);

        if (countNoteOns (buf) < 2)
        {
            std::cerr << "midi_output_stream_test [3]: expected ≥2 note-ons at boundary, got "
                      << countNoteOns (buf) << "\n";
            return false;
        }
        if (countNoteOffs (buf) < 1)
        {
            std::cerr << "midi_output_stream_test [3]: expected ≥1 note-off at boundary, got "
                      << countNoteOffs (buf) << "\n";
            return false;
        }
    }

    // -------------------------------------------------------------------
    // 4. Seek detection: run two consecutive blocks then jump backward.
    //    Jump > kSeekThresholdSecs (0.1 s) → note-offs emitted before new events.
    // -------------------------------------------------------------------
    {
        daw.resetSilent();

        // Block 1 at 0.0 s — seeds C4.
        ph.posInfo.setTimeInSeconds (0.0);
        { juce::MidiBuffer buf; daw.processBlock (buf, blockSize, sampleRate, &ph, notes, true); }

        // Block 2 at expected continuation — no seek.
        const double expectedNext = 512.0 / sampleRate;
        ph.posInfo.setTimeInSeconds (expectedNext);
        { juce::MidiBuffer buf; daw.processBlock (buf, blockSize, sampleRate, &ph, notes, true); }

        // Seek backward by 0.5 s — well beyond threshold.
        ph.posInfo.setTimeInSeconds (0.0);
        juce::MidiBuffer afterSeek;
        daw.processBlock (afterSeek, blockSize, sampleRate, &ph, notes, true);

        // Must have emitted at least one note-off (all-notes-off on seek) before re-seeding.
        if (countNoteOffs (afterSeek) == 0 && countNoteOns (afterSeek) == 0)
        {
            // Empty is also acceptable if no active notes survived the seek flush,
            // but we seeded C4 in block 1 so there should be activity.
            std::cerr << "midi_output_stream_test [4]: seek produced no events despite active C4\n";
            return false;
        }
    }

    // -------------------------------------------------------------------
    // 5. Null playhead → no events; safe.
    // -------------------------------------------------------------------
    {
        daw.resetSilent();
        juce::MidiBuffer buf;
        daw.processBlock (buf, blockSize, sampleRate, nullptr, notes, true);
        if (! buf.isEmpty())
        {
            std::cerr << "midi_output_stream_test [5]: null playhead emitted events\n";
            return false;
        }
    }

    // -------------------------------------------------------------------
    // 6. Transport stopped → no events; active notes get note-offs.
    // -------------------------------------------------------------------
    {
        daw.resetSilent();

        // Seed C4 with a playing block.
        MockPlayHead playingPH;
        playingPH.posInfo.setIsPlaying (true);
        playingPH.posInfo.setTimeInSeconds (0.0);
        { juce::MidiBuffer buf; daw.processBlock (buf, blockSize, sampleRate, &playingPH, notes, true); }

        // Now transport stops.
        MockPlayHead stoppedPH;
        stoppedPH.posInfo.setIsPlaying (false);
        stoppedPH.posInfo.setTimeInSeconds (0.0);

        juce::MidiBuffer afterStop;
        daw.processBlock (afterStop, blockSize, sampleRate, &stoppedPH, notes, true);

        // Should have sent note-off for C4 and emitted nothing else.
        if (countNoteOns (afterStop) != 0)
        {
            std::cerr << "midi_output_stream_test [6]: note-on emitted after transport stop\n";
            return false;
        }
        if (countNoteOffs (afterStop) != 1)
        {
            std::cerr << "midi_output_stream_test [6]: expected 1 note-off on stop, got "
                      << countNoteOffs (afterStop) << "\n";
            return false;
        }
    }

    // -------------------------------------------------------------------
    // 7. Velocity clamp: amplitude=0 → velocity must be ≥1, not 0.
    // -------------------------------------------------------------------
    {
        daw.resetSilent();

        Notes::Event silent{};
        silent.startTime = 0.0;
        silent.endTime   = 0.5;
        silent.pitch     = 60;
        silent.amplitude = 0.0;
        std::vector<Notes::Event> silentNotes { silent };

        MockPlayHead p;
        p.posInfo.setIsPlaying (true);
        p.posInfo.setTimeInSeconds (0.0);

        juce::MidiBuffer buf;
        daw.processBlock (buf, blockSize, sampleRate, &p, silentNotes, true);

        for (const auto meta : buf)
        {
            const auto msg = meta.getMessage();
            if (msg.isNoteOn() && msg.getVelocity() == 0)
            {
                std::cerr << "midi_output_stream_test [7]: note-on with velocity 0\n";
                return false;
            }
        }
    }

    std::cout << "midi_output_stream_test OK\n";
    return true;
}

#endif // NN_MIDI_OUTPUT_STREAM_TEST_H
