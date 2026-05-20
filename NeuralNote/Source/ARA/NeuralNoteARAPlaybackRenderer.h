#pragma once

#if JucePlugin_Enable_ARA

#include <JuceHeader.h>
#include <map>

// Pass-through ARA playback renderer.
// NeuralNote is an analysis plugin, not an audio effect; it renders the
// source audio unchanged so the host can keep hearing the clip while the
// plugin analyses it in the background.
class NeuralNoteARAPlaybackRenderer final : public juce::ARAPlaybackRenderer
{
public:
    using juce::ARAPlaybackRenderer::ARAPlaybackRenderer;

    void prepareToPlay (double sampleRate,
                        int maximumSamplesPerBlock,
                        int numChannels,
                        juce::AudioProcessor::ProcessingPrecision,
                        AlwaysNonRealtime alwaysNonRealtime) override;

    void releaseResources() override;

    bool processBlock (juce::AudioBuffer<float>& buffer,
                       juce::AudioProcessor::Realtime realtime,
                       const juce::AudioPlayHead::PositionInfo& positionInfo) noexcept override;

    using ARAPlaybackRenderer::processBlock;

private:
    struct PossiblyBufferedReader
    {
        explicit PossiblyBufferedReader (std::unique_ptr<juce::ARAAudioSourceReader> r);
        explicit PossiblyBufferedReader (std::unique_ptr<juce::BufferingAudioReader> r);

        void setReadTimeout (int ms);
        juce::AudioFormatReader* get() const { return reader.get(); }

    private:
        std::function<void(int)>              setTimeoutFn;
        std::unique_ptr<juce::AudioFormatReader> reader;
    };

    juce::TimeSliceThread mReadThread { "NeuralNote ARA read thread" };
    std::map<juce::ARAAudioSource*, PossiblyBufferedReader> mReaders;

    bool   mUseBufferedReader        = true;
    int    mNumChannels              = 2;
    double mSampleRate               = 48000.0;
    int    mMaximumSamplesPerBlock   = 512;
    std::unique_ptr<juce::AudioBuffer<float>> mTempBuffer;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NeuralNoteARAPlaybackRenderer)
};

#endif // JucePlugin_Enable_ARA
