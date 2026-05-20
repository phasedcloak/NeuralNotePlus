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
    struct TokenAlt {
        whisper_token id;
        float         prob;
        std::string   text;
    };

    struct TokenCapture {
        int                   charOffset; // byte offset of this token in LyricEvent::text
        int                   charLen;    // byte length of token's contribution to text
        float                 prob;       // chosen token probability
        std::vector<TokenAlt> alts;       // top-K-1 alternatives (excluding chosen)
    };

    struct LyricEvent
    {
        std::string text;
        double startTime;
        double endTime;
        float  confidence = 1.0f;    // avg token prob [0,1]; 1.0 for user-authored lyrics
        float  noSpeechProb = 0.0f;  // whisper segment no-speech probability
        // Per-token alternatives — empty for user-authored lyrics and old saves.
        // Not persisted; only available during the session that produced the transcription.
        std::vector<TokenCapture> tokens;
    };

    LyricTranscriber();
    ~LyricTranscriber();

    bool initialize();
    bool transcribeAudio(const juce::AudioBuffer<float>& audioBuffer, double sampleRate);

    // Returns a snapshot copy — safe to call from any thread.
    std::vector<LyricEvent> getLyrics() const;

    void clear();

private:
    static constexpr int kTopK = 5; // alternatives per token (including chosen)

    struct StepCapture {
        std::vector<std::pair<whisper_token, float>> topK; // (token_id, softmax_prob)
    };

    static void _logitsFilterCb(whisper_context* ctx,
                                 whisper_state*,
                                 const whisper_token_data*,
                                 int,
                                 float* logits,
                                 void* userData);

    void _buildTokenAlternatives(std::vector<LyricEvent>& segs,
                                  const std::vector<StepCapture>& steps) const;

    whisper_context*          mWhisperContext;
    std::vector<LyricEvent>   mLyrics;
    mutable juce::SpinLock    mLyricsLock;
    bool                      mInitialized;
    std::vector<StepCapture>  mCaptureSteps; // populated during transcribeAudio, then consumed
};

#endif // LyricTranscriber_h 