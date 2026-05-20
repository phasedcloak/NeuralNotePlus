#include "LyricTranscriber.h"
#include "whisper.h"
#include "AudioUtils.h"
#include <algorithm>
#include <cmath>
#include <numeric>

#ifndef NN_WHISPER_MODEL_EMBEDDED
#define NN_WHISPER_MODEL_EMBEDDED 0
#endif

#if NN_WHISPER_MODEL_EMBEDDED
namespace WhisperBinary
{
    extern const char* const ggmlbase_bin;
    extern const int         ggmlbase_binSize;
}
#endif

LyricTranscriber::LyricTranscriber()
    : mWhisperContext(nullptr)
    , mInitialized(false)
{
}

LyricTranscriber::~LyricTranscriber()
{
    if (mWhisperContext)
        whisper_free(mWhisperContext);
}

bool LyricTranscriber::initialize()
{
    if (mInitialized)
        return true;

    auto cparams = whisper_context_default_params();

#if NN_WHISPER_MODEL_EMBEDDED
    // PR5 §3.1: load directly from the embedded binary; no disk roundtrip.
    mWhisperContext = whisper_init_from_buffer_with_params(
        const_cast<char*>(WhisperBinary::ggmlbase_bin),
        static_cast<size_t>(WhisperBinary::ggmlbase_binSize),
        cparams);
    if (!mWhisperContext) {
        DBG("LyricTranscriber: whisper_init_from_buffer_with_params failed");
        return false;
    }
#else
    // Fallback when the model could not be embedded at configure time.
    auto modelFile = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                         .getParentDirectory()
                         .getChildFile("models")
                         .getChildFile("ggml-base.bin");

    if (!modelFile.existsAsFile()) {
        DBG("LyricTranscriber: whisper model not found at " + modelFile.getFullPathName());
        return false;
    }

    mWhisperContext = whisper_init_from_file_with_params(modelFile.getFullPathName().toRawUTF8(), cparams);
    if (!mWhisperContext)
        return false;
#endif

    mInitialized = true;
    return true;
}

bool LyricTranscriber::transcribeAudio(const juce::AudioBuffer<float>& audioBuffer, double sampleRate)
{
    if (!mInitialized)
        return false;

    // Mix down to mono at the source sample rate.
    juce::AudioBuffer<float> monoBuffer(1, audioBuffer.getNumSamples());
    monoBuffer.clear();
    const int numCh = audioBuffer.getNumChannels();
    for (int ch = 0; ch < numCh; ++ch)
        monoBuffer.addFrom(0, 0, audioBuffer, ch, 0, audioBuffer.getNumSamples(),
                           1.0f / numCh);

    // Resample to 16 kHz as required by whisper.
    juce::AudioBuffer<float> whisperBuffer;
    AudioUtils::resampleBuffer(monoBuffer, whisperBuffer, sampleRate, WHISPER_SAMPLE_RATE);

    const int numSamples = whisperBuffer.getNumSamples();
    std::vector<float> pcmf32(whisperBuffer.getReadPointer(0),
                              whisperBuffer.getReadPointer(0) + numSamples);

    mCaptureSteps.clear();

    whisper_full_params params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    params.print_progress   = false;
    params.print_special    = false;
    params.print_realtime   = false;
    params.print_timestamps = true;
    params.translate        = false;
    params.language         = "en";
    params.n_threads        = 4;

    params.logits_filter_callback           = &LyricTranscriber::_logitsFilterCb;
    params.logits_filter_callback_user_data = &mCaptureSteps;

    if (whisper_full(mWhisperContext, params, pcmf32.data(), numSamples) != 0)
        return false;

    std::vector<LyricEvent> result;
    const int nSegments = whisper_full_n_segments(mWhisperContext);
    result.reserve(nSegments);

    const whisper_token eotToken = whisper_token_eot(mWhisperContext);

    for (int i = 0; i < nSegments; ++i)
    {
        const char*   text = whisper_full_get_segment_text(mWhisperContext, i);
        const int64_t t0   = whisper_full_get_segment_t0(mWhisperContext, i);
        const int64_t t1   = whisper_full_get_segment_t1(mWhisperContext, i);

        // Average per-token probability (text tokens only, skip specials).
        const int nTok = whisper_full_n_tokens(mWhisperContext, i);
        double sumP = 0.0;
        int    nText = 0;
        for (int j = 0; j < nTok; ++j)
        {
            auto tok = whisper_full_get_token_data(mWhisperContext, i, j);
            if (tok.id >= eotToken)
                continue;
            sumP += static_cast<double>(tok.p);
            ++nText;
        }
        const float conf = (nText > 0) ? static_cast<float>(sumP / nText) : 1.0f;
        const float nsp  = whisper_full_get_segment_no_speech_prob(mWhisperContext, i);

        // Whisper timestamps are in hundredths of a second.
        result.push_back({ std::string(text),
                           static_cast<double>(t0) / 100.0,
                           static_cast<double>(t1) / 100.0,
                           conf, nsp });
    }

    // Map logits-filter captures onto segments as token alternatives.
    _buildTokenAlternatives(result, mCaptureSteps);
    mCaptureSteps.clear();

    {
        juce::SpinLock::ScopedLockType sl(mLyricsLock);
        mLyrics = std::move(result);
    }

    return true;
}

// static
void LyricTranscriber::_logitsFilterCb(whisper_context* ctx,
                                        whisper_state*,
                                        const whisper_token_data*,
                                        int,
                                        float* logits,
                                        void* userData)
{
    auto& steps = *static_cast<std::vector<StepCapture>*>(userData);
    const int vocab = whisper_n_vocab(ctx);

    // Softmax over logits (temperature already applied by whisper before callback).
    float maxVal = *std::max_element(logits, logits + vocab);
    float sum    = 0.0f;
    std::vector<float> probs(static_cast<size_t>(vocab));
    for (int i = 0; i < vocab; ++i) {
        probs[static_cast<size_t>(i)] = std::exp(logits[i] - maxVal);
        sum += probs[static_cast<size_t>(i)];
    }
    if (sum > 0.0f)
        for (float& p : probs) p /= sum;

    // Partial sort to find top-K.
    const int K = kTopK;
    const int actualK = std::min(K, vocab);
    std::vector<int> idx(static_cast<size_t>(vocab));
    std::iota(idx.begin(), idx.end(), 0);
    std::partial_sort(idx.begin(), idx.begin() + actualK, idx.end(),
                      [&](int a, int b) { return probs[static_cast<size_t>(a)] > probs[static_cast<size_t>(b)]; });

    StepCapture step;
    step.topK.reserve(static_cast<size_t>(actualK));
    for (int k = 0; k < actualK; ++k)
        step.topK.emplace_back(static_cast<whisper_token>(idx[static_cast<size_t>(k)]),
                               probs[static_cast<size_t>(idx[static_cast<size_t>(k)])]);
    steps.push_back(std::move(step));
}

void LyricTranscriber::_buildTokenAlternatives(std::vector<LyricEvent>& segs,
                                                const std::vector<StepCapture>& steps) const
{
    if (steps.empty() || !mWhisperContext)
        return;

    const whisper_token eotToken = whisper_token_eot(mWhisperContext);
    int stepOffset = 0;

    for (auto& seg : segs)
    {
        const int segIdx = static_cast<int>(&seg - &segs[0]);
        const int nTok   = whisper_full_n_tokens(mWhisperContext, segIdx);

        for (int j = 0; j < nTok; ++j)
        {
            const auto tok = whisper_full_get_token_data(mWhisperContext, segIdx, j);

            if (static_cast<int>(stepOffset) >= static_cast<int>(steps.size()))
                break;

            const auto& step = steps[static_cast<size_t>(stepOffset++)];

            // Skip special tokens (timestamps, SOT, EOT, etc.).
            if (tok.id >= eotToken)
                continue;

            const char* chosenStr = whisper_token_to_str(mWhisperContext, tok.id);
            if (!chosenStr)
                continue;

            // Determine char offset of this token in seg.text.
            // Rebuild text up to this token by concatenating preceding text tokens.
            std::string prefix;
            for (int k = 0; k < j; ++k) {
                auto prevTok = whisper_full_get_token_data(mWhisperContext, segIdx, k);
                if (prevTok.id >= eotToken) continue;
                const char* s = whisper_token_to_str(mWhisperContext, prevTok.id);
                if (s) prefix += s;
            }

            TokenCapture tc;
            tc.charOffset = static_cast<int>(prefix.size());
            tc.charLen    = static_cast<int>(std::strlen(chosenStr));
            tc.prob       = tok.p;

            // Alternatives: topK entries that are NOT the chosen token.
            for (const auto& [altId, altProb] : step.topK)
            {
                if (altId == tok.id)
                    continue;
                if (altId >= eotToken)
                    continue;
                const char* altStr = whisper_token_to_str(mWhisperContext, altId);
                if (!altStr || altStr[0] == '\0')
                    continue;
                if (static_cast<int>(tc.alts.size()) >= kTopK - 1)
                    break;
                tc.alts.push_back({ altId, altProb, std::string(altStr) });
            }

            if (!tc.alts.empty())
                seg.tokens.push_back(std::move(tc));
        }
    }
}

std::vector<LyricTranscriber::LyricEvent> LyricTranscriber::getLyrics() const
{
    juce::SpinLock::ScopedLockType sl(mLyricsLock);
    return mLyrics;
}

void LyricTranscriber::clear()
{
    juce::SpinLock::ScopedLockType sl(mLyricsLock);
    mLyrics.clear();
}
