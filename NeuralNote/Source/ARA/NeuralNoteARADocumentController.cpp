#include "NeuralNoteARADocumentController.h"

#if JucePlugin_Enable_ARA

#include "NeuralNoteARAPlaybackRenderer.h"
#include "NeuralNoteARAEditorView.h"
#include "BasicPitch.h"
#include "NoteOptions.h"
#include "TimeQuantizeOptions.h"
#include "AudioUtils.h"
#include "BasicPitchConstants.h"

#include <ARA_Library/PlugIn/ARAPlug.h>
#include <cmath>

// ============================================================
// Content reader for kARAContentTypeNotes.
// Converts Notes::Event to ARA::ARAContentNote.
// Note positions are in quarter notes, assuming 120 BPM when
// no tempo information is available from the musical context.
// ============================================================
namespace
{
    // MIDI note number → Hz
    static float midiToHz (int pitch)
    {
        return 440.0f * std::pow (2.0f, (pitch - 69) / 12.0f);
    }

    // Convert seconds to quarter notes. Uses 120 BPM (2 QN/s) as a fixed fallback.
    // A full implementation would derive BPM from adjacent ARAContentTempoEntry pairs
    // via a HostContentReader<kARAContentTypeTempoEntries> — deferred until needed.
    static ARA::ARAQuarterPosition secondsToQuarters (double seconds,
                                                      ARA::PlugIn::DocumentController* /*dc*/)
    {
        return seconds * 120.0 / 60.0;
    }

    class NeuralNoteNotesContentReader final : public ARA::PlugIn::ContentReader
    {
    public:
        NeuralNoteNotesContentReader (const std::vector<Notes::Event>& notes,
                                      ARA::PlugIn::DocumentController*   dc)
        {
            mARANotes.reserve (notes.size());
            for (const auto& n : notes)
            {
                ARA::ARAContentNote cn {};
                cn.startPosition  = secondsToQuarters (n.startTime, dc);
                cn.attackDuration = 0.0;
                cn.noteDuration   = secondsToQuarters (n.endTime, dc) - cn.startPosition;
                cn.signalDuration = cn.noteDuration;
                cn.volume         = static_cast<float> (juce::jlimit (0.0, 1.0, n.amplitude));
                cn.pitchNumber    = static_cast<float> (n.pitch);
                cn.frequency      = midiToHz (n.pitch);
                mARANotes.push_back (cn);
            }
        }

        ARA::ARAInt32 getEventCount() noexcept override
        {
            return static_cast<ARA::ARAInt32> (mARANotes.size());
        }

        const void* getDataForEvent (ARA::ARAInt32 eventIndex) noexcept override
        {
            if (eventIndex < 0 || static_cast<size_t> (eventIndex) >= mARANotes.size())
                return nullptr;
            return &mARANotes[static_cast<size_t> (eventIndex)];
        }

    private:
        std::vector<ARA::ARAContentNote> mARANotes;
    };
} // namespace

// ============================================================
// NeuralNoteARADocumentController
// ============================================================

const NeuralNoteARADocumentController::AudioSourceAnalysis*
NeuralNoteARADocumentController::getAnalysis (const juce::ARAAudioSource* source) const
{
    std::lock_guard<std::mutex> lock (mAnalysisMutex);
    const auto it = mAnalysisResults.find (static_cast<const ARA::PlugIn::AudioSource*> (source));
    return (it != mAnalysisResults.end()) ? &it->second : nullptr;
}

juce::ARAPlaybackRenderer* NeuralNoteARADocumentController::doCreatePlaybackRenderer() noexcept
{
    return new NeuralNoteARAPlaybackRenderer (getDocumentController());
}

juce::ARAEditorView* NeuralNoteARADocumentController::doCreateEditorView() noexcept
{
    return new NeuralNoteARAEditorView (getDocumentController());
}

bool NeuralNoteARADocumentController::doRestoreObjectsFromStream (
    juce::ARAInputStream&, const juce::ARARestoreObjectsFilter*) noexcept
{
    return true;
}

bool NeuralNoteARADocumentController::doStoreObjectsToStream (
    juce::ARAOutputStream&, const juce::ARAStoreObjectsFilter*) noexcept
{
    return true;
}

bool NeuralNoteARADocumentController::doIsAudioSourceContentAvailable (
    const ARA::PlugIn::AudioSource* audioSource, ARA::ARAContentType type)
{
    if (type != ARA::kARAContentTypeNotes)
        return false;

    std::lock_guard<std::mutex> lock (mAnalysisMutex);
    const auto it = mAnalysisResults.find (audioSource);
    return (it != mAnalysisResults.end()) && it->second.isComplete;
}

ARA::ARAContentGrade NeuralNoteARADocumentController::doGetAudioSourceContentGrade (
    const ARA::PlugIn::AudioSource* audioSource, ARA::ARAContentType type)
{
    if (type == ARA::kARAContentTypeNotes && doIsAudioSourceContentAvailable (audioSource, type))
        return ARA::kARAContentGradeApproved;
    return ARA::kARAContentGradeInitial;
}

ARA::PlugIn::ContentReader* NeuralNoteARADocumentController::doCreateAudioSourceContentReader (
    ARA::PlugIn::AudioSource* audioSource,
    ARA::ARAContentType       type,
    const ARA::ARAContentTimeRange* /*range*/)
{
    if (type != ARA::kARAContentTypeNotes)
        return nullptr;

    std::lock_guard<std::mutex> lock (mAnalysisMutex);
    const auto it = mAnalysisResults.find (audioSource);
    if (it == mAnalysisResults.end() || !it->second.isComplete)
        return nullptr;

    return new NeuralNoteNotesContentReader (it->second.notes, getDocumentController());
}

bool NeuralNoteARADocumentController::doIsAudioSourceContentAnalysisIncomplete (
    const ARA::PlugIn::AudioSource* audioSource, ARA::ARAContentType type)
{
    if (type != ARA::kARAContentTypeNotes)
        return false;

    std::lock_guard<std::mutex> lock (mAnalysisMutex);
    const auto it = mAnalysisResults.find (audioSource);
    return (it == mAnalysisResults.end()) || !it->second.isComplete;
}

void NeuralNoteARADocumentController::doRequestAudioSourceContentAnalysis (
    ARA::PlugIn::AudioSource*              audioSource,
    std::vector<ARA::ARAContentType> const& contentTypes)
{
    const bool wantsNotes = std::find (contentTypes.begin(), contentTypes.end(),
                                       ARA::kARAContentTypeNotes) != contentTypes.end();
    if (!wantsNotes)
        return;

    // Notify host that analysis is starting.
    getDocumentController()->notifyAudioSourceAnalysisProgressStarted (audioSource);

    // Hold a strong reference to keep the source alive across the async job.
    auto* dcPtr = getDocumentController();

    mAnalysisPool.addJob ([this, audioSource, dcPtr]() mutable
    {
        // ---- 1. Read all samples from the ARA host ----------------------------
        juce::ARAAudioSourceReader reader (static_cast<juce::ARAAudioSource*> (audioSource));

        const int   numChannels  = static_cast<int> (audioSource->getChannelCount());
        const int   numSamples   = static_cast<int> (audioSource->getSampleCount());
        const double sourceSR    = audioSource->getSampleRate();

        if (numSamples <= 0 || !reader.isValid())
        {
            dcPtr->notifyAudioSourceAnalysisProgressCompleted (audioSource);
            return;
        }

        juce::AudioBuffer<float> srcBuffer (numChannels, numSamples);
        if (!reader.read (&srcBuffer, 0, numSamples, 0, true, true))
        {
            dcPtr->notifyAudioSourceAnalysisProgressCompleted (audioSource);
            return;
        }

        // ---- 2. Mix to mono and downsample to BasicPitch SR (22050 Hz) --------
        juce::AudioBuffer<float> monoBuffer (1, numSamples);
        monoBuffer.clear();
        for (int ch = 0; ch < numChannels; ++ch)
            monoBuffer.addFrom (0, 0, srcBuffer, ch, 0, numSamples, 1.0f / numChannels);

        juce::AudioBuffer<float> dsBuffer;
        AudioUtils::resampleBuffer (monoBuffer, dsBuffer, sourceSR, BASIC_PITCH_SAMPLE_RATE);

        // ---- 3. Run BasicPitch transcription ----------------------------------
        BasicPitch basicPitch;
        basicPitch.setParameters (0.5f, 0.5f, 100.0f);
        basicPitch.transcribeToMIDI (dsBuffer.getWritePointer (0), dsBuffer.getNumSamples());

        NoteOptions noteOptions;
        noteOptions.setParameters (false, NoteUtils::RootNote::C, NoteUtils::ScaleType::Chromatic,
                                   NoteUtils::SnapMode::Adjust, 0, 127);
        auto notes = noteOptions.process (basicPitch.getNoteEvents());
        Notes::dropOverlappingPitchBends (notes);
        Notes::mergeOverlappingNotesWithSamePitch (notes);

        // ---- 4. Run Whisper lyric transcription if model is available ---------
        LyricTranscriber lyricTranscriber;
        std::vector<LyricTranscriber::LyricEvent> lyrics;
        if (lyricTranscriber.initialize())
            lyricTranscriber.transcribeAudio (srcBuffer, sourceSR);
        lyrics = lyricTranscriber.getLyrics();

        // ---- 5. Store results and notify host ---------------------------------
        {
            std::lock_guard<std::mutex> lock (mAnalysisMutex);
            auto& result     = mAnalysisResults[audioSource];
            result.notes     = std::move (notes);
            result.lyrics    = std::move (lyrics);
            result.isComplete = true;
        }

        dcPtr->notifyAudioSourceAnalysisProgressUpdated (audioSource, 1.0f);
        dcPtr->notifyAudioSourceAnalysisProgressCompleted (audioSource);
        dcPtr->notifyAudioSourceContentChanged (
            audioSource,
            ARA::ContentUpdateScopes::notesAreAffected());
    });
}

// ============================================================
// Global ARA factory entry point (required by JUCE ARA).
// Implements ARA::PlugIn::FactoryConfig directly so analyzeableContentTypes
// is hardcoded to kARAContentTypeNotes without depending on JucePlugin_ARAContentTypes.
// ============================================================
namespace
{
    class NeuralNoteFactoryConfig : public ARA::PlugIn::FactoryConfig
    {
    public:
        const char* getFactoryID()        const noexcept override { return JucePlugin_ARAFactoryID; }
        const char* getPlugInName()       const noexcept override { return JucePlugin_Name; }
        const char* getManufacturerName() const noexcept override { return JucePlugin_Manufacturer; }
        const char* getInformationURL()   const noexcept override { return JucePlugin_ManufacturerWebsite; }
        const char* getVersion()          const noexcept override { return JucePlugin_VersionString; }
        const char* getDocumentArchiveID() const noexcept override { return JucePlugin_ARADocumentArchiveID; }

        ARA::ARASize getAnalyzeableContentTypesCount() const noexcept override { return 1; }
        const ARA::ARAContentType* getAnalyzeableContentTypes() const noexcept override
        {
            static const ARA::ARAContentType types[] = { ARA::kARAContentTypeNotes };
            return types;
        }

        ARA::PlugIn::DocumentController* createDocumentController (
            const ARA::PlugIn::PlugInEntry*              entry,
            const ARA::ARADocumentControllerHostInstance* instance) const noexcept override
        {
            auto* spec = new NeuralNoteARADocumentController (entry, instance);
            return spec->getDocumentController();
        }

        void destroyDocumentController (ARA::PlugIn::DocumentController* controller) const noexcept override
        {
            delete juce::ARADocumentControllerSpecialisation::getSpecialisedDocumentController<NeuralNoteARADocumentController> (controller);
        }
    };
}

const ARA::ARAFactory* JUCE_CALLTYPE createARAFactory()
{
    return ARA::PlugIn::PlugInEntry::getPlugInEntry<NeuralNoteFactoryConfig>()->getFactory();
}

#endif // JucePlugin_Enable_ARA
