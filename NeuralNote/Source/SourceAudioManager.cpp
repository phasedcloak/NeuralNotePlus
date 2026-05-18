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
    ScopedLock sl(mWriterLock);

    if (!mIsRecording.load() || buffer.getNumSamples() == 0)
        return;

    // Write at native SR for playback.
    if (mThreadedWriter != nullptr)
        mThreadedWriter->write(buffer.getArrayOfReadPointers(), buffer.getNumSamples());

    // Mix to mono, downsample to BasicPitch SR, write for transcription.
    if (mThreadedWriterDown != nullptr)
    {
        mInternalMonoBuffer.setSize(1, buffer.getNumSamples(), false, false, true);
        mInternalMonoBuffer.clear();

        const int numCh = juce::jmin(buffer.getNumChannels(), 2);
        for (int ch = 0; ch < numCh; ++ch)
            mInternalMonoBuffer.addFrom(0, 0, buffer, ch, 0, buffer.getNumSamples(),
                                        1.0f / numCh);

        const int numOutExpected =
            mDownSampler.getNumOutSamplesOnNextProcessBlock(buffer.getNumSamples());
        mInternalDownsampledBuffer.setSize(1, juce::jmax(1, numOutExpected), false, false, true);

        const int numOut = mDownSampler.processBlock(
            mInternalMonoBuffer.getReadPointer(0),
            mInternalDownsampledBuffer.getWritePointer(0),
            buffer.getNumSamples());

        if (numOut > 0)
            mThreadedWriterDown->write(
                mInternalDownsampledBuffer.getArrayOfReadPointers(), numOut);

        mNumSamplesAcquiredDown += static_cast<unsigned long long>(numOut);
        mNumSamplesDownAcquired  = static_cast<int>(mNumSamplesAcquiredDown);
    }

    mNumSamplesAcquired += static_cast<unsigned long long>(buffer.getNumSamples());
}

void SourceAudioManager::startRecording()
{
    // If already recording (should not happen but if it does, simply return)
    if (mIsRecording.load()) {
        jassertfalse;
        return;
    }

    // Prepare files to be written
    if (!mNeuralNoteDir.isDirectory()) {
        bool res = mNeuralNoteDir.createDirectory();
        jassertquiet(res);
    }

    mDroppedFilename = "";

    String timestamp = Time::getCurrentTime().formatted("%Y-%m-%d_%H-%M-%S");

    mSourceFile = mNeuralNoteDir.getChildFile("recorded_audio" + timestamp + ".wav");
    mRecordedFileDown = mNeuralNoteDir.getChildFile("recorded_audio" + timestamp + "_downsampled.wav");

    size_t i = 1;

    while (mSourceFile.existsAsFile() || mRecordedFileDown.existsAsFile()) {
        mSourceFile = mNeuralNoteDir.getChildFile("recorded_audio" + timestamp + "_" + String(i) + ".wav");
        mRecordedFileDown =
            mNeuralNoteDir.getChildFile("recorded_audio" + timestamp + "_" + String(i) + "_downsampled.wav");
        i += 1;
    }

    Result file_creation_result = mSourceFile.create();
    Result file_creation_result_down = mRecordedFileDown.create();

    if (!file_creation_result.wasOk() || !file_creation_result_down.wasOk()) {
        mProcessor->clear();
        NativeMessageBox::showMessageBoxAsync(
            MessageBoxIconType::NoIcon, "Error", "File creation for recording failed.");
        return;
    }

    mFilesToDelete.push_back(mSourceFile);
    mFilesToDelete.push_back(mRecordedFileDown);

    // Init first writer at native sample rate (stereo)
    WavAudioFormat format;
    StringPairArray meta_data_values;

    auto* wav_writer = format.createWriterFor(new FileOutputStream(mSourceFile),
                                              mSampleRate,
                                              std::min(mProcessor->getTotalNumInputChannels(), 2),
                                              16,
                                              meta_data_values,
                                              0);

    mWriterThread.startThread();
    mThreadedWriter = std::make_unique<AudioFormatWriter::ThreadedWriter>(wav_writer, mWriterThread, 32768);

    // Init second writer at basic pitch sample rate (mono)
    WavAudioFormat format_down;
    StringPairArray meta_data_values_down;

    auto* wav_writer_down = format_down.createWriterFor(
        new FileOutputStream(mRecordedFileDown), BASIC_PITCH_SAMPLE_RATE, 1, 16, meta_data_values_down, 0);

    mWriterThreadDown.startThread();
    mThreadedWriterDown =
        std::make_unique<AudioFormatWriter::ThreadedWriter>(wav_writer_down, mWriterThreadDown, 32768);
    mDownSampler.reset();

    mThreadedWriterDown->setDataReceiver(&mThumbnail);

    mNumSamplesAcquired     = 0;
    mNumSamplesAcquiredDown = 0;
    mNumSamplesDownAcquired = 0;

    mIsRecording.store(true);
    mProcessor->setStateToRecording();
}

void SourceAudioManager::stopRecording()
{
    {
        ScopedLock sl(mWriterLock);
        mIsRecording.store(false);
    }

    mThreadedWriter.reset();
    mThreadedWriterDown.reset();

    mWriterThread.stopThread(1000);
    mWriterThreadDown.stopThread(1000);

    bool success = AudioUtils::loadAudioFile(mSourceFile, mSourceAudio, mSourceAudioSampleRate);
    jassert(mSourceAudioSampleRate == mSampleRate);

    // Should def not happen
    if (!success) {
        mProcessor->clear();
        NativeMessageBox::showMessageBoxAsync(
            MessageBoxIconType::NoIcon, "Could not load the recorded audio sample.", "");
        return;
    }

    double dummy_sr;
    success = AudioUtils::loadAudioFile(mRecordedFileDown, mDownsampledSourceAudio, dummy_sr);
    jassert(dummy_sr == BASIC_PITCH_SAMPLE_RATE);

    // Should def not happen
    if (!success) {
        mProcessor->clear();
        NativeMessageBox::showMessageBoxAsync(
            MessageBoxIconType::NoIcon, "Could not load the recorded audio sample.", "");
        return;
    }

    // Sync the int accessor used by launchTranscribeJob.
    mNumSamplesDownAcquired = mDownsampledSourceAudio.getNumSamples();

    auto& tree = mProcessor->getValueTree();
    tree.setPropertyExcludingListener(this, NnId::SourceAudioNativeSrPathId, mSourceFile.getFullPathName(), nullptr);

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

            // If loading state from recorded audio, add to files to delete on clear.
            if (mSourceFile.getParentDirectory() == mNeuralNoteDir) {
                mRecordedFileDown =
                    mNeuralNoteDir.getChildFile(mSourceFile.getFileNameWithoutExtension() + "_downsampled.wav");
                mFilesToDelete.push_back(mSourceFile);
                mFilesToDelete.push_back(mRecordedFileDown);
                mDroppedFilename = "";
            }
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
