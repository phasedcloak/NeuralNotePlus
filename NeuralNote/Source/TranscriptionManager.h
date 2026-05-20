//
// Created by Damien Ronssin on 02.06.2024.
//

#ifndef TranscriptionManager_h
#define TranscriptionManager_h

#include <JuceHeader.h>
#include "BasicPitch.h"
#include "NoteOptions.h"
#include "TimeQuantizeOptions.h"
#include "LyricTranscriber.h"

class NeuralNoteAudioProcessor;
class NeuralNoteMainView;
class NeuralNoteEditor;

class TranscriptionManager
    : public Timer
    , public AudioProcessorValueTreeState::Listener
{
public:
    explicit TranscriptionManager(NeuralNoteAudioProcessor* inProcessor);

    void timerCallback() override;

    void prepareToPlay(double inSampleRate);

    void processBlock(int inNumSamples);

    void setLaunchNewTranscription();

    void launchTranscribeJob();

    void parameterChanged(const juce::String& parameterID, float newValue) override;

    bool isJobRunningOrQueued() const;

    const std::vector<Notes::Event>& getNoteEventVector() const;

    TimeQuantizeOptions& getTimeQuantizeOptions();

    void clear();

    std::vector<LyricTranscriber::LyricEvent> getLyrics() const;
    size_t getLyricCount() const;
    bool isLyricTranscriptionEnabled() const;
    void setLyricTranscriptionEnabled(bool enabled);

    // Editing API — all must be called from the message thread.
    void addLyric(LyricTranscriber::LyricEvent lyric);
    void removeLyric(size_t index);
    void updateLyricText(size_t index, const std::string& text);
    void updateLyricTime(size_t index, double startTime, double endTime);
    void moveLyricPreview(size_t index, double startTime, double endTime);
    void setLyrics(std::vector<LyricTranscriber::LyricEvent> lyrics, bool markUserEdited = false);

    juce::UndoManager& getUndoManager();

private:
    void _runModel();

    void _updateTranscription();

    void _updatePostProcessing();

    void _repaintPianoRoll();

    NeuralNoteAudioProcessor* mProcessor;

    BasicPitch mBasicPitch;
    NoteOptions mNoteOptions;
    TimeQuantizeOptions mTimeQuantizeOptions;

    std::vector<Notes::Event> mPostProcessedNotes;

    std::atomic<bool> mShouldRunNewTranscription = false;
    std::atomic<bool> mShouldUpdateTranscription = false;
    std::atomic<bool> mShouldUpdatePostProcessing = false;
    std::atomic<bool> mShouldRepaintPianoRoll = false;

    ThreadPool mThreadPool;
    std::function<void()> mJobLambda;

    LyricTranscriber mLyricTranscriber;
    std::atomic<bool> mLyricTranscriptionEnabled = false;
    std::atomic<bool> mShouldUpdateLyrics = false;

    // Owned editable lyrics (message-thread only after init)
    std::vector<LyricTranscriber::LyricEvent> mEditedLyrics;
    bool mLyricsUserEdited = false;
    bool mPendingLyricOverwriteDialog = false;
    int mLyricDialogGeneration = 0;
    juce::UndoManager mUndoManager { 30 };
};

#endif //TranscriptionManager_h
