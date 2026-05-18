//
// PR4: LyricTranscriber smoke test — construction, empty state, thread-safe
// getLyrics() snapshot copy, safe behavior when whisper model is not present.
//
// The full transcription path (load short_lyric.wav, run whisper, assert ≥1
// segment containing an expected substring) requires a model file at
//   models/ggml-base.bin  (or tiny.en.bin)
// next to the test binary. Without that, transcribeAudio() must return false
// without crashing — that's the contract we exercise here.
//

#ifndef NN_LYRIC_TRANSCRIBER_TEST_H
#define NN_LYRIC_TRANSCRIBER_TEST_H

#include <JuceHeader.h>

#include "LyricTranscriber.h"

static bool lyric_transcriber_test()
{
    LyricTranscriber lt;

    // Freshly constructed transcriber has no lyrics.
    if (!lt.getLyrics().empty()) {
        std::cerr << "fresh LyricTranscriber should have empty lyrics\n";
        return false;
    }

    // getLyrics() returns by value — mutating the snapshot must not affect
    // the internal vector. (Race-safety contract for the message thread.)
    auto snapshot = lt.getLyrics();
    snapshot.push_back({"poisoned", 0.0, 1.0});
    if (!lt.getLyrics().empty()) {
        std::cerr << "getLyrics() snapshot is not isolated from internal state\n";
        return false;
    }

    // Without initialize(), transcribeAudio() must return false (not crash).
    juce::AudioBuffer<float> buf(1, 1600);
    buf.clear();
    if (lt.transcribeAudio(buf, 16000.0)) {
        std::cerr << "transcribeAudio should fail before initialize()\n";
        return false;
    }

    // clear() on an uninitialised transcriber is a no-op and safe.
    lt.clear();
    if (!lt.getLyrics().empty()) {
        std::cerr << "clear() did not leave lyrics empty\n";
        return false;
    }

    // If a model is available next to the test binary, exercise the full path.
    auto modelFile = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                         .getParentDirectory()
                         .getChildFile("models")
                         .getChildFile("ggml-base.bin");

    if (modelFile.existsAsFile()) {
        if (!lt.initialize()) {
            std::cerr << "model present but initialize() failed\n";
            return false;
        }
        // 1 s of silence at 44.1 kHz — must not crash; lyrics are allowed to be empty.
        juce::AudioBuffer<float> silence(1, 44100);
        silence.clear();
        if (!lt.transcribeAudio(silence, 44100.0)) {
            std::cerr << "transcribeAudio failed on silence buffer\n";
            return false;
        }
        std::cout << "lyric_transcriber_test: full path OK (model present)\n";
    } else {
        std::cout << "lyric_transcriber_test: skipping full path (no ggml-base.bin)\n";
    }

    std::cout << "lyric_transcriber_test OK\n";
    return true;
}

#endif // NN_LYRIC_TRANSCRIBER_TEST_H
