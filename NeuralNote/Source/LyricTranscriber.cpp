#include "LyricTranscriber.h"
#include "whisper.h"
#include "AudioUtils.h"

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

    // Resolve model path relative to the plugin binary so it works in any host.
    // The build system copies model files next to the compiled binary via POST_BUILD.
    auto modelFile = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                         .getParentDirectory()
                         .getChildFile("models")
                         .getChildFile("ggml-base.bin");

    if (!modelFile.existsAsFile())
    {
        DBG("LyricTranscriber: whisper model not found at " + modelFile.getFullPathName());
        return false;
    }

    auto cparams = whisper_context_default_params();
    mWhisperContext = whisper_init_from_file_with_params(modelFile.getFullPathName().toRawUTF8(), cparams);
    if (!mWhisperContext)
        return false;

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

    whisper_full_params params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    params.print_progress   = false;
    params.print_special    = false;
    params.print_realtime   = false;
    params.print_timestamps = true;
    params.translate        = false;
    params.language         = "en";
    params.n_threads        = 4;

    if (whisper_full(mWhisperContext, params, pcmf32.data(), numSamples) != 0)
        return false;

    std::vector<LyricEvent> result;
    const int nSegments = whisper_full_n_segments(mWhisperContext);
    result.reserve(nSegments);

    for (int i = 0; i < nSegments; ++i)
    {
        const char*   text = whisper_full_get_segment_text(mWhisperContext, i);
        const int64_t t0   = whisper_full_get_segment_t0(mWhisperContext, i);
        const int64_t t1   = whisper_full_get_segment_t1(mWhisperContext, i);

        // Whisper timestamps are in hundredths of a second.
        result.push_back({ std::string(text),
                           static_cast<double>(t0) / 100.0,
                           static_cast<double>(t1) / 100.0 });
    }

    {
        juce::SpinLock::ScopedLockType sl(mLyricsLock);
        mLyrics = std::move(result);
    }

    return true;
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
