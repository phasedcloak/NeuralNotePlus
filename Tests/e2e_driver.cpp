// End-to-end NeuralNote driver for macOS.
// Loads a WAV, runs the full BasicPitch (notes) + Whisper (lyrics) pipelines,
// prints both, and writes a MIDI file with embedded lyrics alongside the input.
//
// Usage: E2EDriver <path/to/audio.wav>

#include <JuceHeader.h>

#include "BasicPitch.h"
#include "AudioUtils.h"
#include "NoteOptions.h"
#include "MidiFileWriter.h"
#include "TimeQuantizeOptions.h"
#include "LyricTranscriber.h"
#include "Notes.h"

int main (int argc, char* argv[])
{
    std::cout << "=== NeuralNote End-to-End Driver ===\n";

    if (argc < 2)
    {
        std::cerr << "Usage: E2EDriver <audio_file>\n";
        return 1;
    }

    const juce::String wavPath (argv[1]);

    // ---- 1. Load audio ----
    juce::AudioBuffer<float> rawBuffer;
    double sourceSR = 0.0;

    if (! AudioUtils::loadAudioFile (juce::File (wavPath), rawBuffer, sourceSR))
    {
        std::cerr << "Cannot load audio: " << wavPath << "\n";
        return 1;
    }

    const int numChannels = rawBuffer.getNumChannels();
    const int numSamples  = rawBuffer.getNumSamples();
    std::cout << "Loaded: " << numChannels << "ch  "
              << numSamples << " samples  "
              << sourceSR  << " Hz  ("
              << (numSamples / sourceSR) << "s)\n";

    // ---- 2. Mix to mono ----
    juce::AudioBuffer<float> monoBuffer (1, numSamples);
    monoBuffer.clear();
    for (int ch = 0; ch < numChannels; ++ch)
        monoBuffer.addFrom (0, 0, rawBuffer, ch, 0, numSamples, 1.0f / numChannels);

    // ---- 3. Resample to 22050 Hz for BasicPitch ----
    juce::AudioBuffer<float> dsBuffer;
    AudioUtils::resampleBuffer (monoBuffer, dsBuffer, sourceSR, BASIC_PITCH_SAMPLE_RATE);
    std::cout << "Resampled to 22050 Hz: " << dsBuffer.getNumSamples() << " samples\n";

    // ---- 4. BasicPitch note transcription ----
    std::cout << "\nRunning note transcription (BasicPitch)...\n";
    auto t0 = juce::Time::getMillisecondCounterHiRes();

    BasicPitch bp;
    bp.setParameters (0.5f, 0.5f, 100.0f);
    bp.transcribeToMIDI (dsBuffer.getWritePointer (0), dsBuffer.getNumSamples());

    auto noteElapsed = juce::Time::getMillisecondCounterHiRes() - t0;
    std::cout << "Note transcription done in " << noteElapsed << " ms\n";

    // ---- 5. Apply note options (chromatic, full range) ----
    NoteOptions noteOptions;
    noteOptions.setParameters (false,
                               NoteUtils::RootNote::C,
                               NoteUtils::ScaleType::Chromatic,
                               NoteUtils::SnapMode::Adjust,
                               0, 127);
    auto notes = noteOptions.process (bp.getNoteEvents());
    Notes::dropOverlappingPitchBends (notes);
    Notes::mergeOverlappingNotesWithSamePitch (notes);

    std::cout << "\n--- NOTES (" << notes.size() << " detected) ---\n";
    const int printMaxNotes = std::min ((int) notes.size(), 20);
    for (int i = 0; i < printMaxNotes; ++i)
    {
        const auto& n = notes[i];
        std::cout << "  [" << i << "] MIDI=" << n.pitch
                  << "  start=" << n.startTime << "s"
                  << "  end=" << n.endTime << "s"
                  << "  amp=" << n.amplitude << "\n";
    }
    if ((int) notes.size() > printMaxNotes)
        std::cout << "  ... (" << (notes.size() - printMaxNotes) << " more)\n";

    // ---- 6. Whisper lyric transcription (uses monoBuffer at source SR) ----
    std::cout << "\nRunning lyric transcription (Whisper)...\n";
    auto t1 = juce::Time::getMillisecondCounterHiRes();

    LyricTranscriber lyricTranscriber;
    std::vector<LyricTranscriber::LyricEvent> lyrics;
    bool lyricsOk = false;

    if (lyricTranscriber.initialize())
    {
        lyricsOk = lyricTranscriber.transcribeAudio (monoBuffer, sourceSR);
        auto lyricElapsed = juce::Time::getMillisecondCounterHiRes() - t1;
        std::cout << "Lyric transcription done in " << lyricElapsed << " ms\n";

        if (lyricsOk)
        {
            lyrics = lyricTranscriber.getLyrics();
            std::cout << "\n--- LYRICS (" << lyrics.size() << " segments) ---\n";
            for (const auto& seg : lyrics)
                std::cout << "  [" << seg.startTime << "s - " << seg.endTime << "s]  "
                          << seg.text << "\n";
        }
        else
        {
            std::cerr << "Whisper transcription failed\n";
        }
    }
    else
    {
        std::cerr << "Whisper model not found — lyrics skipped\n";
        std::cerr << "  Expected: <executable_dir>/models/ggml-base.bin\n";
    }

    // ---- 7. Write MIDI file with lyrics embedded ----
    const juce::File inputFile (wavPath);
    const juce::File midiFile = inputFile.withFileExtension (".mid");

    TimeQuantizeOptions::TimeQuantizeInfo tqInfo;
    tqInfo.bpm = 120.0;

    MidiFileWriter writer;
    const bool midiOk = writer.writeMidiFile (notes, midiFile, tqInfo, 120.0, NoPitchBend, lyrics);

    if (midiOk)
        std::cout << "\nMIDI written: " << midiFile.getFullPathName() << "\n";
    else
        std::cerr << "\nFailed to write MIDI file\n";

    const bool pass = notes.size() > 0 && midiOk;
    std::cout << "\ne2e_driver " << (pass ? "PASS" : "FAIL")
              << " (" << notes.size() << " notes, "
              << lyrics.size() << " lyric segments)\n";
    return pass ? 0 : 1;
}
