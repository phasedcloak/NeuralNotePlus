//
// Created by Damien Ronssin on 02.06.2024.
//

#include "TranscriptionManager.h"
#include "PluginProcessor.h"
#include "NeuralNoteMainView.h"

namespace {
// Snapshot-style undo action: captures full before/after lyric vectors.
struct LyricSnapshotAction : public juce::UndoableAction
{
    std::function<void()> mPerformFn;
    std::function<void()> mUndoFn;

    LyricSnapshotAction(std::function<void()> p, std::function<void()> u)
        : mPerformFn(std::move(p)), mUndoFn(std::move(u)) {}

    bool perform() override { mPerformFn(); return true; }
    bool undo()    override { mUndoFn();    return true; }
    int  getSizeInUnits() override { return 1; }
};
} // namespace

TranscriptionManager::TranscriptionManager(NeuralNoteAudioProcessor* inProcessor)
    : mProcessor(inProcessor)
    , mTimeQuantizeOptions(inProcessor)
    , mThreadPool(1)
    , mLyricTranscriptionEnabled(false)
{
    mJobLambda = [this] { _runModel(); };

    auto& apvts = mProcessor->getAPVTS();

    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::NoteSensitivityId), this);
    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::SplitSensitivityId), this);
    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::MinimumNoteDurationId), this);
    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::PitchBendModeId), this);

    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::EnableNoteQuantizationId), this);
    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::KeyRootNoteId), this);
    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::KeyTypeId), this);
    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::KeySnapModeId), this);
    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::MinMidiNoteId), this);
    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::MaxMidiNoteId), this);

    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::EnableTimeQuantizationId), this);
    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::TimeDivisionId), this);
    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::QuantizationForceId), this);
    apvts.addParameterListener(ParameterHelpers::getIdStr(ParameterHelpers::EnableLyricsId), this);

    startTimerHz(30);
}

void TranscriptionManager::timerCallback()
{
    if (mTimeQuantizeOptions.checkInfoUpdated()) {
        mTimeQuantizeOptions.saveStateToValueTree(true);
    }

    if (mShouldRunNewTranscription) {
        launchTranscribeJob();
        _repaintPianoRoll();
    } else if (mShouldUpdateTranscription) {
        _updateTranscription();
        _repaintPianoRoll();
    } else if (mShouldUpdatePostProcessing) {
        _updatePostProcessing();
        _repaintPianoRoll();
    } else if (mShouldRepaintPianoRoll) {
        _repaintPianoRoll();
    } else if (mShouldUpdateLyrics && !mPendingLyricOverwriteDialog) {
        mShouldUpdateLyrics = false;
        if (!mLyricsUserEdited) {
            mEditedLyrics = mLyricTranscriber.getLyrics();
            _repaintPianoRoll();
        } else {
            mPendingLyricOverwriteDialog = true;
            int gen = ++mLyricDialogGeneration;
            auto newLyrics = mLyricTranscriber.getLyrics();
            NativeMessageBox::showYesNoBox(
                MessageBoxIconType::QuestionIcon,
                "Overwrite lyric edits?",
                "New lyrics were transcribed. Overwrite your edits?",
                nullptr,
                ModalCallbackFunction::create([this, gen, newLyrics](int result) {
                    if (gen != mLyricDialogGeneration)
                        return; // cleared since dialog opened
                    mPendingLyricOverwriteDialog = false;
                    if (result == 1) {
                        mEditedLyrics = newLyrics;
                        mLyricsUserEdited = false;
                        mUndoManager.clearUndoHistory();
                        _repaintPianoRoll();
                    }
                }));
        }
    }
}

void TranscriptionManager::prepareToPlay(double inSampleRate)
{
    mTimeQuantizeOptions.prepareToPlay(inSampleRate);
}

void TranscriptionManager::processBlock(int inNumSamples)
{
    mTimeQuantizeOptions.processBlock(inNumSamples);
}

void TranscriptionManager::setLaunchNewTranscription()
{
    mShouldRunNewTranscription = true;
    mShouldUpdateTranscription = false;
    mShouldUpdatePostProcessing = false;
}

void TranscriptionManager::parameterChanged(const String& parameterID, float newValue)
{
    if (mProcessor->getState() == PopulatedAudioAndMidiRegions) {
        if (parameterID == ParameterHelpers::getIdStr(ParameterHelpers::NoteSensitivityId)
            || parameterID == ParameterHelpers::getIdStr(ParameterHelpers::SplitSensitivityId)
            || parameterID == ParameterHelpers::getIdStr(ParameterHelpers::MinimumNoteDurationId)) {
            mProcessor->getAPVTS().getRawParameterValue(parameterID)->store(newValue);
            mShouldUpdateTranscription = true;

        } else if (parameterID == ParameterHelpers::getIdStr(ParameterHelpers::EnableNoteQuantizationId)
                   || parameterID == ParameterHelpers::getIdStr(ParameterHelpers::KeyRootNoteId)
                   || parameterID == ParameterHelpers::getIdStr(ParameterHelpers::KeyTypeId)
                   || parameterID == ParameterHelpers::getIdStr(ParameterHelpers::KeySnapModeId)
                   || parameterID == ParameterHelpers::getIdStr(ParameterHelpers::MinMidiNoteId)
                   || parameterID == ParameterHelpers::getIdStr(ParameterHelpers::MaxMidiNoteId)
                   || parameterID == ParameterHelpers::getIdStr(ParameterHelpers::EnableTimeQuantizationId)
                   || parameterID == ParameterHelpers::getIdStr(ParameterHelpers::TimeDivisionId)
                   || parameterID == ParameterHelpers::getIdStr(ParameterHelpers::QuantizationForceId)) {
            mProcessor->getAPVTS().getRawParameterValue(parameterID)->store(newValue);
            mShouldUpdatePostProcessing = true;
        } else if (parameterID == ParameterHelpers::getIdStr(ParameterHelpers::PitchBendModeId)) {
            mProcessor->getAPVTS().getRawParameterValue(parameterID)->store(newValue);
            mShouldRepaintPianoRoll = true;
        }
    }

    if (parameterID == ParameterHelpers::getIdStr(ParameterHelpers::EnableLyricsId)) {
        const bool enabled = newValue > 0.5f;
        setLyricTranscriptionEnabled(enabled);

        // If enabling after transcription already ran and audio is present, kick off lyric job now.
        if (enabled && mProcessor->getState() == PopulatedAudioAndMidiRegions
            && mProcessor->getSourceAudioManager()->getAudioBuffer().getNumSamples() > 0
            && mThreadPool.getNumJobs() == 0)
        {
            mThreadPool.addJob([this]() {
                mLyricTranscriber.transcribeAudio(
                    mProcessor->getSourceAudioManager()->getAudioBuffer(),
                    mProcessor->getSourceAudioManager()->getSampleRate());
                mShouldUpdateLyrics = true;
            });
        }
    }
}

void TranscriptionManager::_runModel()
{
    mBasicPitch.setParameters(mProcessor->getParameterValue(ParameterHelpers::NoteSensitivityId),
                              mProcessor->getParameterValue(ParameterHelpers::SplitSensitivityId),
                              mProcessor->getParameterValue(ParameterHelpers::MinimumNoteDurationId));
    mBasicPitch.transcribeToMIDI(
        mProcessor->getSourceAudioManager()->getDownsampledSourceAudioForTranscription().getWritePointer(0),
        mProcessor->getSourceAudioManager()->getNumSamplesDownAcquired());

    mNoteOptions.setParameters(
        mProcessor->getParameterValue(ParameterHelpers::EnableNoteQuantizationId) > 0.5f,
        static_cast<NoteUtils::RootNote>(mProcessor->getParameterValue(ParameterHelpers::KeyRootNoteId)),
        static_cast<NoteUtils::ScaleType>(mProcessor->getParameterValue(ParameterHelpers::KeyTypeId)),
        static_cast<NoteUtils::SnapMode>(mProcessor->getParameterValue(ParameterHelpers::KeySnapModeId)),
        static_cast<int>(mProcessor->getParameterValue(ParameterHelpers::MinMidiNoteId)),
        static_cast<int>(mProcessor->getParameterValue(ParameterHelpers::MaxMidiNoteId)));

    auto post_processed_notes = mNoteOptions.process(mBasicPitch.getNoteEvents());

    mTimeQuantizeOptions.setParameters(
        mProcessor->getParameterValue(ParameterHelpers::EnableTimeQuantizationId) > 0.5f,
        static_cast<TimeQuantizeUtils::TimeDivisions>(mProcessor->getParameterValue(ParameterHelpers::TimeDivisionId)),
        mProcessor->getParameterValue(ParameterHelpers::QuantizationForceId));

    mPostProcessedNotes = mTimeQuantizeOptions.quantize(post_processed_notes);

    Notes::dropOverlappingPitchBends(mPostProcessedNotes);
    Notes::mergeOverlappingNotesWithSamePitch(mPostProcessedNotes);

    // For the synth
    auto single_events = SynthController::buildMidiEventsVector(mPostProcessedNotes);
    mProcessor->getPlayer()->getSynthController()->setNewMidiEventsVectorToUse(single_events);

    mProcessor->setStateToPopulatedAudioAndMidiRegions();

    // Run lyric transcription if enabled
    if (mLyricTranscriptionEnabled)
    {
        mThreadPool.addJob([this]() {
            if (mProcessor->getSourceAudioManager()->getAudioBuffer().getNumSamples() > 0)
            {
                mLyricTranscriber.transcribeAudio(
                    mProcessor->getSourceAudioManager()->getAudioBuffer(),
                    mProcessor->getSourceAudioManager()->getSampleRate()
                );
                mShouldUpdateLyrics = true;
            }
        });
    }
}

void TranscriptionManager::_updateTranscription()
{
    jassert(mProcessor->getState() == PopulatedAudioAndMidiRegions);

    if (mProcessor->getState() == PopulatedAudioAndMidiRegions) {
        mBasicPitch.setParameters(mProcessor->getParameterValue(ParameterHelpers::NoteSensitivityId),
                                  mProcessor->getParameterValue(ParameterHelpers::SplitSensitivityId),
                                  mProcessor->getParameterValue(ParameterHelpers::MinimumNoteDurationId));

        mBasicPitch.updateMIDI();
        _updatePostProcessing();
    }

    mShouldUpdateTranscription = false;
    mShouldUpdatePostProcessing = false;
}

void TranscriptionManager::_updatePostProcessing()
{
    jassert(mProcessor->getState() == PopulatedAudioAndMidiRegions);

    if (mProcessor->getState() == PopulatedAudioAndMidiRegions) {
        mNoteOptions.setParameters(
            mProcessor->getParameterValue(ParameterHelpers::EnableNoteQuantizationId) > 0.5f,
            static_cast<NoteUtils::RootNote>(mProcessor->getParameterValue(ParameterHelpers::KeyRootNoteId)),
            static_cast<NoteUtils::ScaleType>(mProcessor->getParameterValue(ParameterHelpers::KeyTypeId)),
            static_cast<NoteUtils::SnapMode>(mProcessor->getParameterValue(ParameterHelpers::KeySnapModeId)),
            static_cast<int>(mProcessor->getParameterValue(ParameterHelpers::MinMidiNoteId)),
            static_cast<int>(mProcessor->getParameterValue(ParameterHelpers::MaxMidiNoteId)));

        // TODO: Make this vector a member to avoid reallocating every time
        auto post_processed_notes = mNoteOptions.process(mBasicPitch.getNoteEvents());

        mTimeQuantizeOptions.setParameters(mProcessor->getParameterValue(ParameterHelpers::EnableTimeQuantizationId)
                                               > 0.5f,
                                           static_cast<TimeQuantizeUtils::TimeDivisions>(
                                               mProcessor->getParameterValue(ParameterHelpers::TimeDivisionId)),
                                           mProcessor->getParameterValue(ParameterHelpers::QuantizationForceId));

        // TODO: Pass mPostProcessedNotes as reference
        mPostProcessedNotes = mTimeQuantizeOptions.quantize(post_processed_notes);

        Notes::dropOverlappingPitchBends(mPostProcessedNotes);
        Notes::mergeOverlappingNotesWithSamePitch(mPostProcessedNotes);

        // For the synth
        auto single_events = SynthController::buildMidiEventsVector(mPostProcessedNotes);
        mProcessor->getPlayer()->getSynthController()->setNewMidiEventsVectorToUse(single_events);
    }

    mShouldUpdatePostProcessing = false;
}

bool TranscriptionManager::isJobRunningOrQueued() const
{
    return mThreadPool.getNumJobs() > 0;
}

const std::vector<Notes::Event>& TranscriptionManager::getNoteEventVector() const
{
    return mPostProcessedNotes;
}

TimeQuantizeOptions& TranscriptionManager::getTimeQuantizeOptions()
{
    return mTimeQuantizeOptions;
}

void TranscriptionManager::clear()
{
    mBasicPitch.reset();
    mShouldRunNewTranscription = false;
    mShouldUpdateTranscription = false;
    mShouldUpdatePostProcessing = false;
    mPostProcessedNotes.clear();
    mTimeQuantizeOptions.clear();
    mLyricTranscriber.clear();
    mEditedLyrics.clear();
    mLyricsUserEdited = false;
    mPendingLyricOverwriteDialog = false;
    ++mLyricDialogGeneration;
    mUndoManager.clearUndoHistory();
}

void TranscriptionManager::launchTranscribeJob()
{
    jassert(MessageManager::getInstance()->isThisTheMessageThread());
    mProcessor->setStateToProcessing();

    // Have at least one second to transcribe
    if (mProcessor->getSourceAudioManager()->getNumSamplesDownAcquired() >= 1 * AUDIO_SAMPLE_RATE) {
        mThreadPool.addJob(mJobLambda);
    } else {
        mProcessor->clear();
    }

    mShouldRunNewTranscription = false;
    mShouldUpdateTranscription = false;
    mShouldUpdatePostProcessing = false;
}

void TranscriptionManager::_repaintPianoRoll()
{
    auto* main_view = mProcessor->getNeuralNoteMainView();

    if (main_view) {
        main_view->repaintPianoRoll();
    }

    mShouldRepaintPianoRoll = false;
}

std::vector<LyricTranscriber::LyricEvent> TranscriptionManager::getLyrics() const
{
    return mEditedLyrics;
}

size_t TranscriptionManager::getLyricCount() const
{
    return mEditedLyrics.size();
}

bool TranscriptionManager::isLyricTranscriptionEnabled() const
{
    return mLyricTranscriptionEnabled;
}

void TranscriptionManager::setLyricTranscriptionEnabled(bool enabled)
{
    mLyricTranscriptionEnabled = enabled;
}

void TranscriptionManager::addLyric(LyricTranscriber::LyricEvent lyric)
{
    auto before = mEditedLyrics;
    auto after  = mEditedLyrics;
    auto it = std::lower_bound(after.begin(), after.end(), lyric,
                               [](const auto& a, const auto& b) { return a.startTime < b.startTime; });
    after.insert(it, std::move(lyric));

    mUndoManager.perform(new LyricSnapshotAction(
        [this, after]() mutable { mEditedLyrics = after;  mLyricsUserEdited = true; _repaintPianoRoll(); },
        [this, before]() mutable { mEditedLyrics = before; _repaintPianoRoll(); }));
}

void TranscriptionManager::removeLyric(size_t index)
{
    if (index >= mEditedLyrics.size())
        return;

    auto before = mEditedLyrics;
    auto after  = mEditedLyrics;
    after.erase(after.begin() + static_cast<ptrdiff_t>(index));

    mUndoManager.perform(new LyricSnapshotAction(
        [this, after]() mutable { mEditedLyrics = after;  mLyricsUserEdited = true; _repaintPianoRoll(); },
        [this, before]() mutable { mEditedLyrics = before; _repaintPianoRoll(); }));
}

void TranscriptionManager::updateLyricText(size_t index, const std::string& text)
{
    if (index >= mEditedLyrics.size())
        return;

    auto before = mEditedLyrics;
    auto after  = mEditedLyrics;
    after[index].text         = text;
    after[index].confidence   = 1.0f;  // user-authored — treated as full confidence
    after[index].noSpeechProb = 0.0f;

    mUndoManager.perform(new LyricSnapshotAction(
        [this, after]() mutable { mEditedLyrics = after;  mLyricsUserEdited = true; _repaintPianoRoll(); },
        [this, before]() mutable { mEditedLyrics = before; _repaintPianoRoll(); }));
}

void TranscriptionManager::updateLyricTime(size_t index, double startTime, double endTime)
{
    if (index >= mEditedLyrics.size())
        return;

    auto before = mEditedLyrics;
    auto after  = mEditedLyrics;
    after[index].startTime = startTime;
    after[index].endTime   = endTime;
    std::stable_sort(after.begin(), after.end(),
                     [](const auto& a, const auto& b) { return a.startTime < b.startTime; });

    mUndoManager.perform(new LyricSnapshotAction(
        [this, after]() mutable { mEditedLyrics = after;  mLyricsUserEdited = true; _repaintPianoRoll(); },
        [this, before]() mutable { mEditedLyrics = before; _repaintPianoRoll(); }));
}

void TranscriptionManager::moveLyricPreview(size_t index, double startTime, double endTime)
{
    if (index >= mEditedLyrics.size())
        return;
    mEditedLyrics[index].startTime = startTime;
    mEditedLyrics[index].endTime   = endTime;
    _repaintPianoRoll();
}

void TranscriptionManager::setLyrics(std::vector<LyricTranscriber::LyricEvent> lyrics, bool markUserEdited)
{
    mEditedLyrics     = std::move(lyrics);
    mLyricsUserEdited = markUserEdited;
    mUndoManager.clearUndoHistory();
    _repaintPianoRoll();
}

juce::UndoManager& TranscriptionManager::getUndoManager()
{
    return mUndoManager;
}
