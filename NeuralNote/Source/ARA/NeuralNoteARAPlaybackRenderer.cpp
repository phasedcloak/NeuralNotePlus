#include "NeuralNoteARAPlaybackRenderer.h"

#if JucePlugin_Enable_ARA

// ============================================================
// PossiblyBufferedReader helpers
// ============================================================
NeuralNoteARAPlaybackRenderer::PossiblyBufferedReader::PossiblyBufferedReader (
    std::unique_ptr<juce::ARAAudioSourceReader> r)
    : reader (std::move (r))
{
}

NeuralNoteARAPlaybackRenderer::PossiblyBufferedReader::PossiblyBufferedReader (
    std::unique_ptr<juce::BufferingAudioReader> r)
    : setTimeoutFn ([ptr = r.get()] (int ms) { ptr->setReadTimeout (ms); }),
      reader (std::move (r))
{
}

void NeuralNoteARAPlaybackRenderer::PossiblyBufferedReader::setReadTimeout (int ms)
{
    if (setTimeoutFn)
        setTimeoutFn (ms);
}

// ============================================================
// NeuralNoteARAPlaybackRenderer
// ============================================================
void NeuralNoteARAPlaybackRenderer::prepareToPlay (double sampleRate,
                                                    int maximumSamplesPerBlock,
                                                    int numChannels,
                                                    juce::AudioProcessor::ProcessingPrecision,
                                                    AlwaysNonRealtime alwaysNonRealtime)
{
    mSampleRate             = sampleRate;
    mMaximumSamplesPerBlock = maximumSamplesPerBlock;
    mNumChannels            = numChannels;
    mUseBufferedReader      = (alwaysNonRealtime == AlwaysNonRealtime::no);
    mTempBuffer             = std::make_unique<juce::AudioBuffer<float>> (numChannels, maximumSamplesPerBlock);

    mReadThread->startThread (juce::Thread::Priority::high);

    for (const auto* region : getPlaybackRegions())
    {
        auto* source = region->getAudioModification()->getAudioSource();

        if (mReaders.find (source) == mReaders.end())
        {
            auto srcReader = std::make_unique<juce::ARAAudioSourceReader> (source);

            if (mUseBufferedReader)
            {
                const int readAhead = juce::jmax (4 * maximumSamplesPerBlock,
                                                  juce::roundToInt (2.0 * sampleRate));
                mReaders.emplace (source,
                    PossiblyBufferedReader { std::make_unique<juce::BufferingAudioReader> (
                        srcReader.release(), *mReadThread, readAhead) });
            }
            else
            {
                mReaders.emplace (source, PossiblyBufferedReader { std::move (srcReader) });
            }
        }
    }
}

void NeuralNoteARAPlaybackRenderer::releaseResources()
{
    mReaders.clear();
    mTempBuffer.reset();
}

bool NeuralNoteARAPlaybackRenderer::processBlock (
    juce::AudioBuffer<float>&              buffer,
    juce::AudioProcessor::Realtime         realtime,
    const juce::AudioPlayHead::PositionInfo& positionInfo) noexcept
{
    const int  numSamples    = buffer.getNumSamples();
    const bool isPlaying     = positionInfo.getIsPlaying();
    const auto timeInSamples = positionInfo.getTimeInSamples().orFallback (0);

    bool didRenderAnyRegion = false;

    if (isPlaying)
    {
        const auto blockRange =
            juce::Range<juce::int64>::withStartAndLength (timeInSamples, numSamples);

        for (const auto* region : getPlaybackRegions())
        {
            const auto playbackSampleRange =
                region->getSampleRange (mSampleRate, juce::ARAPlaybackRegion::IncludeHeadAndTail::no);
            auto renderRange = blockRange.getIntersectionWith (playbackSampleRange);
            if (renderRange.isEmpty())
                continue;

            const juce::Range<juce::int64> modRange {
                region->getStartInAudioModificationSamples(),
                region->getEndInAudioModificationSamples()
            };
            const auto modOffset = modRange.getStart() - playbackSampleRange.getStart();
            renderRange = renderRange.getIntersectionWith (
                modRange.movedToStartAt (playbackSampleRange.getStart()));
            if (renderRange.isEmpty())
                continue;

            auto* source    = region->getAudioModification()->getAudioSource();
            auto  readerIt  = mReaders.find (source);
            if (readerIt == mReaders.end())
                continue;

            auto& pbReader = readerIt->second;
            pbReader.setReadTimeout (realtime == juce::AudioProcessor::Realtime::no ? 100 : 0);

            const int readLen      = static_cast<int> (renderRange.getLength());
            const int startInBuf   = static_cast<int> (renderRange.getStart() - blockRange.getStart());
            const auto startInSrc  = renderRange.getStart() + modOffset;

            auto& dstBuf = didRenderAnyRegion ? *mTempBuffer : buffer;

            if (!pbReader.get()->read (&dstBuf, startInBuf, readLen, startInSrc, true, true))
                continue;

            if (didRenderAnyRegion)
            {
                for (int ch = 0; ch < mNumChannels; ++ch)
                    buffer.addFrom (ch, startInBuf, *mTempBuffer, ch, startInBuf, readLen);
            }
            else
            {
                if (startInBuf != 0)
                    buffer.clear (0, startInBuf);
                const int tail = numSamples - (startInBuf + readLen);
                if (tail > 0)
                    buffer.clear (startInBuf + readLen, tail);
                didRenderAnyRegion = true;
            }
        }
    }

    if (!didRenderAnyRegion)
        buffer.clear();

    return true;
}

#endif // JucePlugin_Enable_ARA
