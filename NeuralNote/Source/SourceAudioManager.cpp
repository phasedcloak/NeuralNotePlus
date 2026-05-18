//
// Created by Damien Ronssin on 19.06.23.
//

#include <memory>

#include "SourceAudioManager.h"
#include "PluginProcessor.h"

SourceAudioManager::SourceAudioManager(NeuralNoteAudioProcessor* inProcessor)
    : mProcessor(inProcessor)
    , mThumbnailCache(1)
    , mThumbnail(mSourceSamplesPerThumbnailSample, mThumbnailFormatManager, mThumbnailCache)
{
    mThumbnailFormatManager.registerBasicFormats();
}

SourceAudioManager::~SourceAudioManager()
{
}

void SourceAudioManager::prepareToPlay(int samplesPerBlockExpected, double sampleRate)
{
    mSamplesPerBlockExpected = samplesPerBlockExpected;
    mSampleRate = sampleRate;
    mSourceAudio.clear();
    mNumSamplesDownAcquired = 0;

    // Prepare downsampler used during recording (host SR → BasicPitch SR).
    // Use 4× block size as headroom for worst-case block size variation.
    mDownSampler.prepareToPlay(sampleRate, samplesPerBlockExpected * 4, BASIC_PITCH_SAMPLE_RATE);
}

void SourceAudioManager::releaseResources()
{
    mSourceAudio.clear();
    mNumSamplesDownAcquired = 0;
}

void SourceAudioManager::processBlock(juce::AudioBuffer<float>& buffer)
{
    if (!mIsRecording.load() || buffer.getNumSamples() == 0)
        return;

    const int nIn = buffer.getNumSamples();
    const int numChNative = mSourceAudio.getNumChannels();

    // Grow native-rate buffer if needed (doubling strategy).
    if (static_cast<int>(mNumSamplesAcquired) + nIn > mSourceAudio.getNumSamples())
    {
        const int newSize = juce::jmax(mSourceAudio.getNumSamples() * 2,
                                       static_cast<int>(mNumSamplesAcquired) + nIn);
        mSourceAudio.setSize(numChNative, newSize, /*keep*/ true, /*clear*/ true, /*avoid*/ false);
    }

    const int copyCh = juce::jmin(buffer.getNumChannels(), numChNative);
    for (int ch = 0; ch < copyCh; ++ch)
        mSourceAudio.copyFrom(ch, static_cast<int>(mNumSamplesAcquired),
                              buffer, ch, 0, nIn);

    // Mix to mono, downsample to BasicPitch SR, append to transcription buffer.
    mInternalMonoBuffer.setSize(1, nIn, false, false, true);
    mInternalMonoBuffer.clear();

    const int srcCh = juce::jmin(buffer.getNumChannels(), 2);
    for (int ch = 0; ch < srcCh; ++ch)
        mInternalMonoBuffer.addFrom(0, 0, buffer, ch, 0, nIn, 1.0f / srcCh);

    const int numOutExpected =
        mDownSampler.getNumOutSamplesOnNextProcessBlock(nIn);
    mInternalDownsampledBuffer.setSize(1, juce::jmax(1, numOutExpected), false, false, true);

    const int numOut = mDownSampler.processBlock(
        mInternalMonoBuffer.getReadPointer(0),
        mInternalDownsampledBuffer.getWritePointer(0),
        nIn);

    if (numOut > 0)
    {
        if (static_cast<int>(mNumSamplesAcquiredDown) + numOut > mDownsampledSourceAudio.getNumSamples())
        {
            const int newSize = juce::jmax(mDownsampledSourceAudio.getNumSamples() * 2,
                                           static_cast<int>(mNumSamplesAcquiredDown) + numOut);
            mDownsampledSourceAudio.setSize(1, newSize, true, true, false);
        }
        mDownsampledSourceAudio.copyFrom(0, static_cast<int>(mNumSamplesAcquiredDown),
                                         mInternalDownsampledBuffer, 0, 0, numOut);

        mNumSamplesAcquiredDown += static_cast<unsigned long long>(numOut);
        mNumSamplesDownAcquired  = static_cast<int>(mNumSamplesAcquiredDown);
    }

    mNumSamplesAcquired += static_cast<unsigned long long>(nIn);
}

void SourceAudioManager::startRecording()
{
    if (mIsRecording.load()) {
        jassertfalse;
        return;
    }

    mDroppedFilename = "";
    mSourceFile = juce::File();

    // PR5: in-RAM grow buffers replace WAV roundtrip.
    // Initial capacity ~10 s; processBlock doubles on demand.
    const int initialNativeCap = juce::jmax(1, static_cast<int>(mSampleRate * 10.0));
    const int initialDownCap   = juce::jmax(1, static_cast<int>(BASIC_PITCH_SAMPLE_RATE * 10.0));
    const int numChNative      = juce::jmax(1, std::min(mProcessor->getTotalNumInputChannels(), 2));

    mSourceAudio.setSize(numChNative, initialNativeCap, false, true, false);
    mSourceAudio.clear();
    mDownsampledSourceAudio.setSize(1, initialDownCap, false, true, false);
    mDownsampledSourceAudio.clear();

    mDownSampler.reset();

    mNumSamplesAcquired     = 0;
    mNumSamplesAcquiredDown = 0;
    mNumSamplesDownAcquired = 0;

    mThumbnail.clear();
    mThumbnailCache.clear();

    mIsRecording.store(true);
    mProcessor->setStateToRecording();
}

void SourceAudioManager::stopRecording()
{
    mIsRecording.store(false);

    // Trim grow buffers to actual acquired length.
    const int finalNative = static_cast<int>(mNumSamplesAcquired);
    const int finalDown   = static_cast<int>(mNumSamplesAcquiredDown);

    mSourceAudio.setSize(mSourceAudio.getNumChannels(),
                         juce::jmax(0, finalNative), true, false, true);
    mDownsampledSourceAudio.setSize(1, juce::jmax(0, finalDown), true, false, true);

    mSourceAudioSampleRate = mSampleRate;
    mNumSamplesDownAcquired = mDownsampledSourceAudio.getNumSamples();
    mDuration = static_cast<double>(mNumSamplesAcquiredDown) / BASIC_PITCH_SAMPLE_RATE;

    // Thumbnail built from in-RAM downsampled buffer.
    mThumbnail.clear();
    mThumbnailCache.clear();
    mThumbnail.reset(1, BASIC_PITCH_SAMPLE_RATE, mDownsampledSourceAudio.getNumSamples());
    if (mDownsampledSourceAudio.getNumSamples() > 0) {
        mThumbnail.addBlock(0, mDownsampledSourceAudio, 0, mDownsampledSourceAudio.getNumSamples());
    }

    // Recordings are not file-backed under PR5: clear the persisted path so a
    // project recall doesn't try to reopen a non-existent WAV.
    auto& tree = mProcessor->getValueTree();
    tree.setPropertyExcludingListener(this, NnId::SourceAudioNativeSrPathId, juce::String(), nullptr);

    mProcessor->getTranscriptionManager()->setLaunchNewTranscription();
}

bool SourceAudioManager::onFileDrop(const File& inFile)
{
    if (mProcessor->getState() == EmptyAudioAndMidiRegions || mProcessor->getState() == PopulatedAudioAndMidiRegions) {
        mProcessor->clear();
        bool success = AudioUtils::loadAudioFile(inFile, mSourceAudio, mSourceAudioSampleRate);

        if (!success) {
            mProcessor->clear();
            NativeMessageBox::showMessageBoxAsync(
                MessageBoxIconType::NoIcon,
                "Could not load the audio file.",
                "Check your file format (Accepted formats: .wav, .aiff, .flac, .mp3, .ogg).");
            return false;
        }

        // Downsample to basic pitch sample rate
        AudioUtils::resampleBuffer(
            mSourceAudio, mDownsampledSourceAudio, mSourceAudioSampleRate, BASIC_PITCH_SAMPLE_RATE);

        // Resample to current plugin sample rate for playback
        if (mSourceAudioSampleRate != mSampleRate) {
            AudioBuffer<float> tmp_buffer;
            AudioUtils::resampleBuffer(mSourceAudio, tmp_buffer, mSourceAudioSampleRate, mSampleRate);
            mSourceAudio = std::move(tmp_buffer);
            mSourceAudioSampleRate = mSampleRate;
        }

        mNumSamplesAcquiredDown = static_cast<unsigned long long>(mDownsampledSourceAudio.getNumSamples());
        mNumSamplesDownAcquired = mDownsampledSourceAudio.getNumSamples();
        mNumSamplesAcquired     = static_cast<unsigned long long>(mSourceAudio.getNumSamples());
        mDuration = static_cast<double>(mNumSamplesAcquiredDown) / BASIC_PITCH_SAMPLE_RATE;

        mDroppedFilename = inFile.getFileNameWithoutExtension();
        mSourceFile = inFile;

        auto& tree = mProcessor->getValueTree();
        tree.setPropertyExcludingListener(this, NnId::SourceAudioNativeSrPathId, inFile.getFullPathName(), nullptr);
        mProcessor->getTranscriptionManager()->getTimeQuantizeOptions().fileLoaded();

        mThumbnail.clear();
        mThumbnailCache.clear();
        mThumbnail.setSource(&mDownsampledSourceAudio, BASIC_PITCH_SAMPLE_RATE, 0);

        // Launch transcription job
        mProcessor->getTranscriptionManager()->launchTranscribeJob();

    } else {
        jassertfalse;
    }

    return true;
}

void SourceAudioManager::clear()
{
    if (mIsRecording) {
        stopRecording();
    }

    mSourceAudio = {};
    mDownsampledSourceAudio = {};

    mNumSamplesAcquiredDown = 0;
    mNumSamplesAcquired = 0;
    mDuration = 0.0;

    _deleteFilesToDelete();

    mProcessor->getValueTree().setPropertyExcludingListener(this, NnId::SourceAudioNativeSrPathId, String(), nullptr);

    mDroppedFilename = "";
}

AudioBuffer<float>& SourceAudioManager::getDownsampledSourceAudioForTranscription()
{
    return mDownsampledSourceAudio;
}

AudioBuffer<float>& SourceAudioManager::getSourceAudioForPlayback()
{
    return mSourceAudio;
}

String SourceAudioManager::getDroppedFilename() const
{
    return mDroppedFilename;
}

double SourceAudioManager::getAudioSampleDuration() const
{
    return mDuration;
}

AudioThumbnail* SourceAudioManager::getAudioThumbnail()
{
    return &mThumbnail;
}

void SourceAudioManager::valueTreePropertyChanged(ValueTree& treeWhosePropertyHasChanged, const Identifier& property)
{
    if (property == NnId::SourceAudioNativeSrPathId) {
        auto path = treeWhosePropertyHasChanged.getProperty(property).toString();

        if (path != mSourceFile.getFullPathName()) {
            if (path.isEmpty()) {
                clear();
                return;
            }

            onFileDrop(File(path));
        }
    }
}

void SourceAudioManager::_deleteFilesToDelete()
{
    for (auto& file: mFilesToDelete) {
        // Make sure we only ever delete files that have been recorded, not loaded from disk.
        if (file.getParentDirectory() == mNeuralNoteDir) {
            bool res = file.deleteFile();
            jassertquiet(res);
        } else {
            jassertfalse;
        }
    }

    mFilesToDelete.clear();
}
