//
// Created by AI Assistant on 13.04.2024.
//

#ifndef LyricTranscriber_h
#define LyricTranscriber_h

#include <JuceHeader.h>
#include <vector>
#include <string>
#include "whisper.h"  // Whisper C++ bindings

class LyricTranscriber
{
public:
    struct LyricEvent
    {
        std::string text;
        double startTime;
        double endTime;
        float  confidence = 1.0f;    // avg token prob [0,1]; 1.0 for user-authored lyrics
        float  noSpeechProb = 0.0f;  // whisper segment no-speech probability
    };

    LyricTranscriber();
    ~LyricTranscriber();

    bool initialize();
    bool transcribeAudio(const juce::AudioBuffer<float>& audioBuffer, double sampleRate);

    // Returns a snapshot copy — safe to call from any thread.
    std::vector<LyricEvent> getLyrics() const;

    void clear();

private:
    whisper_context* mWhisperContext;
    std::vector<LyricEvent> mLyrics;
    mutable juce::SpinLock mLyricsLock;
    bool mInitialized;
};

#endif // LyricTranscriber_h 