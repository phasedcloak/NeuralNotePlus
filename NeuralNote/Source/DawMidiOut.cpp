#include "DawMidiOut.h"

#include <algorithm>
#include <cmath>

void DawMidiOut::processBlock (juce::MidiBuffer&                outMidi,
                                int                              numSamples,
                                double                           sampleRate,
                                juce::AudioPlayHead*             playhead,
                                const std::vector<Notes::Event>& notes,
                                bool                             isEnabled)
{
    if (! isEnabled || playhead == nullptr)
    {
        if (mWasActive)
        {
            _sendAllNotesOff (outMidi, 0);
            mWasActive = false;
        }
        mLastBlockEndTimeSecs = -1.0;
        return;
    }

    auto posInfo = playhead->getPosition();
    if (! posInfo || ! posInfo->getIsPlaying())
    {
        if (mWasActive)
        {
            _sendAllNotesOff (outMidi, 0);
            mWasActive = false;
        }
        mLastBlockEndTimeSecs = -1.0;
        return;
    }

    auto timeOpt = posInfo->getTimeInSeconds();
    if (! timeOpt)
        return;

    const double blockStartSecs = *timeOpt;
    const double blockEndSecs   = blockStartSecs + static_cast<double> (numSamples) / sampleRate;

    // Seek or first block — clear active notes and re-seed mid-block notes.
    const bool isSeeked = mLastBlockEndTimeSecs >= 0.0
                          && std::fabs (blockStartSecs - mLastBlockEndTimeSecs) > kSeekThresholdSecs;
    const bool isFirstBlock = ! mWasActive;

    if (isSeeked || isFirstBlock)
    {
        _sendAllNotesOff (outMidi, 0);

        // Send note-ons for any notes already in progress at blockStartSecs.
        for (const auto& ev : notes)
        {
            if (ev.startTime < blockStartSecs && ev.endTime > blockStartSecs)
            {
                const int pitch = juce::jlimit (0, 127, ev.pitch);
                if (mActiveNotes[pitch] == 0)
                    outMidi.addEvent (juce::MidiMessage::noteOn (1, pitch, static_cast<juce::uint8> (80)), 0);
                ++mActiveNotes[pitch];
            }
        }
    }

    for (const auto& ev : notes)
    {
        const int    pitch = juce::jlimit (0, 127, ev.pitch);
        const auto   vel   = static_cast<juce::uint8> (
            juce::jlimit (1, 127, static_cast<int> (ev.amplitude * 127.0)));

        // Note-on falls in this block.
        if (ev.startTime >= blockStartSecs && ev.startTime < blockEndSecs)
        {
            const int offset = juce::jlimit (
                0, numSamples - 1,
                static_cast<int> ((ev.startTime - blockStartSecs) * sampleRate));

            if (mActiveNotes[pitch] == 0)
                outMidi.addEvent (juce::MidiMessage::noteOn (1, pitch, vel), offset);
            ++mActiveNotes[pitch];
        }

        // Note-off falls in this block.
        if (ev.endTime >= blockStartSecs && ev.endTime < blockEndSecs && mActiveNotes[pitch] > 0)
        {
            const int offset = juce::jlimit (
                0, numSamples - 1,
                static_cast<int> ((ev.endTime - blockStartSecs) * sampleRate));

            --mActiveNotes[pitch];
            if (mActiveNotes[pitch] == 0)
                outMidi.addEvent (juce::MidiMessage::noteOff (1, pitch), offset);
        }
    }

    mWasActive            = true;
    mLastBlockEndTimeSecs = blockEndSecs;
}

void DawMidiOut::reset (juce::MidiBuffer& outMidi)
{
    _sendAllNotesOff (outMidi, 0);
    mWasActive            = false;
    mLastBlockEndTimeSecs = -1.0;
}

void DawMidiOut::resetSilent()
{
    mActiveNotes.fill (0);
    mWasActive            = false;
    mLastBlockEndTimeSecs = -1.0;
}

void DawMidiOut::_sendAllNotesOff (juce::MidiBuffer& buf, int sampleOffset)
{
    for (int i = 0; i < 128; ++i)
    {
        if (mActiveNotes[i] > 0)
        {
            buf.addEvent (juce::MidiMessage::noteOff (1, i), sampleOffset);
            mActiveNotes[i] = 0;
        }
    }
}
