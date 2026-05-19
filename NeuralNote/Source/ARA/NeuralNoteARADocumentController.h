#pragma once

#if JucePlugin_Enable_ARA

#include <JuceHeader.h>
#include "Notes.h"
#include "LyricTranscriber.h"
#include <map>
#include <mutex>

class NeuralNoteARADocumentController : public juce::ARADocumentControllerSpecialisation
{
public:
    using ARADocumentControllerSpecialisation::ARADocumentControllerSpecialisation;

    struct AudioSourceAnalysis
    {
        std::vector<Notes::Event>                notes;
        std::vector<LyricTranscriber::LyricEvent> lyrics;
        bool                                      isComplete = false;
    };

    const AudioSourceAnalysis* getAnalysis (const juce::ARAAudioSource* source) const;

protected:
    juce::ARAPlaybackRenderer* doCreatePlaybackRenderer() noexcept override;
    juce::ARAEditorView*       doCreateEditorView()       noexcept override;

    bool doRestoreObjectsFromStream (juce::ARAInputStream&,
                                     const juce::ARARestoreObjectsFilter*) noexcept override;
    bool doStoreObjectsToStream    (juce::ARAOutputStream&,
                                     const juce::ARAStoreObjectsFilter*) noexcept override;

    bool doIsAudioSourceContentAvailable (const ARA::PlugIn::AudioSource* audioSource,
                                          ARA::ARAContentType type) override;

    ARA::ARAContentGrade doGetAudioSourceContentGrade (const ARA::PlugIn::AudioSource* audioSource,
                                                       ARA::ARAContentType type) override;

    ARA::PlugIn::ContentReader* doCreateAudioSourceContentReader (
        ARA::PlugIn::AudioSource*        audioSource,
        ARA::ARAContentType              type,
        const ARA::ARAContentTimeRange*  range) override;

    bool doIsAudioSourceContentAnalysisIncomplete (const ARA::PlugIn::AudioSource* audioSource,
                                                   ARA::ARAContentType type) override;

    void doRequestAudioSourceContentAnalysis (
        ARA::PlugIn::AudioSource*             audioSource,
        std::vector<ARA::ARAContentType> const& contentTypes) override;

private:
    juce::ThreadPool mAnalysisPool { 1 };

    mutable std::mutex                                                   mAnalysisMutex;
    std::map<const ARA::PlugIn::AudioSource*, AudioSourceAnalysis>       mAnalysisResults;
    std::map<const ARA::PlugIn::AudioSource*, std::atomic<bool>>         mAnalysisPending;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NeuralNoteARADocumentController)
};

#endif // JucePlugin_Enable_ARA
