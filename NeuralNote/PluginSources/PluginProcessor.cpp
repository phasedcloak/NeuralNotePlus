#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "NnId.h"
#include "LyricTranscriber.h"

NeuralNoteAudioProcessor::NeuralNoteAudioProcessor()
    : mAPVTS(*this, nullptr, NnId::ParametersId, ParameterHelpers::createParameterLayout())
{
    // Enable logging or not
#if 0
    mLogger.reset(FileLogger::createDefaultAppLogger("/tmp/NeuralNote", "log.txt", "YO! \n"));
    Logger::setCurrentLogger(mLogger.get());
#endif

    for (size_t i = 0; i < mParams.size(); i++) {
        auto pid = static_cast<ParameterHelpers::ParamIdEnum>(i);
        mParams[i] = mAPVTS.getParameter(ParameterHelpers::getIdStr(pid));
    }

    mSourceAudioManager = std::make_unique<SourceAudioManager>(this);
    mPlayer = std::make_unique<Player>(this);
    mTranscriptionManager = std::make_unique<TranscriptionManager>(this);
    mDawMidiOut = std::make_unique<DawMidiOut>();
}

NeuralNoteAudioProcessor::~NeuralNoteAudioProcessor()
{
    Logger::setCurrentLogger(nullptr);
}

void NeuralNoteAudioProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
#if JucePlugin_Enable_ARA
    prepareToPlayForARA (sampleRate, samplesPerBlock, getTotalNumInputChannels(),
                         getProcessingPrecision());
#endif
    mSourceAudioManager->prepareToPlay(sampleRate, samplesPerBlock);
    mTranscriptionManager->prepareToPlay(sampleRate);
    mPlayer->prepareToPlay(sampleRate, samplesPerBlock);
    mDawMidiOut->resetSilent();
}

void NeuralNoteAudioProcessor::processBlock(AudioBuffer<float>& buffer, MidiBuffer& midiMessages)
{
    const bool midiOutEnabled = static_cast<bool> (mValueTree.getProperty (NnId::MidiOut, false));

#if JucePlugin_Enable_ARA
    // In ARA mode the playback renderer owns audio rendering; skip normal recording.
    if (processBlockForARA (buffer, isNonRealtime() ? juce::AudioProcessor::Realtime::no
                                                     : juce::AudioProcessor::Realtime::yes,
                             getPlayHead()))
    {
        mTranscriptionManager->processBlock(buffer.getNumSamples());
        mPlayer->processBlock(buffer, midiMessages);
        mDawMidiOut->processBlock (midiMessages, buffer.getNumSamples(), getSampleRate(),
                                   getPlayHead(), mTranscriptionManager->getNoteEventVector(),
                                   midiOutEnabled);
        return;
    }
#endif
    mSourceAudioManager->processBlock(buffer);
    mTranscriptionManager->processBlock(buffer.getNumSamples());

    auto is_mute = mParams[ParameterHelpers::MuteId]->getValue() > 0.5f;

    if (is_mute) {
        buffer.clear();
    }

    mPlayer->processBlock(buffer, midiMessages);
    mDawMidiOut->processBlock (midiMessages, buffer.getNumSamples(), getSampleRate(),
                               getPlayHead(), mTranscriptionManager->getNoteEventVector(),
                               midiOutEnabled);
}

void NeuralNoteAudioProcessor::releaseResources()
{
#if JucePlugin_Enable_ARA
    releaseResourcesForARA();
#endif
}

AudioProcessorEditor* NeuralNoteAudioProcessor::createEditor()
{
    return new NeuralNoteEditor(*this);
}

void NeuralNoteAudioProcessor::getStateInformation(MemoryBlock& destData)
{
    auto full_state_tree = ValueTree(NnId::FullStateId);

    full_state_tree.setProperty(NnId::NeuralNoteVersionId, ProjectInfo::versionString, nullptr);

    // PARAMETERS
    auto apvts = mAPVTS.copyState();
    jassert(apvts.getType() == NnId::ParametersId);

    full_state_tree.appendChild(apvts, nullptr);

    // NEURAL NOTE STATE
    // Update value tree with current state
    mPlayer->saveStateToValueTree();

    full_state_tree.appendChild(mValueTree, nullptr);

    // LYRICS (schema version 2: text, time, confidence, noSpeechProb)
    ValueTree lyrics_tree(NnId::LyricsStateId);
    lyrics_tree.setProperty(NnId::LyricsSchemaVersionId, 2, nullptr);
    for (const auto& lyric : mTranscriptionManager->getLyrics())
    {
        ValueTree item(NnId::LyricItemId);
        item.setProperty(NnId::LyricTextId,         juce::String(lyric.text), nullptr);
        item.setProperty(NnId::LyricStartId,         lyric.startTime,         nullptr);
        item.setProperty(NnId::LyricEndId,           lyric.endTime,           nullptr);
        item.setProperty(NnId::LyricConfidenceId,    lyric.confidence,        nullptr);
        item.setProperty(NnId::LyricNoSpeechProbId,  lyric.noSpeechProb,      nullptr);
        lyrics_tree.appendChild(item, nullptr);
    }
    full_state_tree.appendChild(lyrics_tree, nullptr);

    std::unique_ptr<XmlElement> xml(full_state_tree.createXml());

    if (xml != nullptr) {
        copyXmlToBinary(*xml, destData);
    }
}

void NeuralNoteAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    // Create an XmlElement from the binary data
    std::unique_ptr<XmlElement> xmlState(getXmlFromBinary(data, sizeInBytes));

    if (xmlState != nullptr) {
        // Convert XmlElement to ValueTree
        ValueTree full_state_tree = ValueTree::fromXml(*xmlState);

        if (full_state_tree.isValid() && full_state_tree.hasType(NnId::FullStateId)) {
            // Extract the parameters ValueTree
            auto parameter_tree = full_state_tree.getChildWithName(NnId::ParametersId);

            ParameterHelpers::updateParametersFromState(parameter_tree, mParams);

        } else {
            jassertfalse;
        }

        if (full_state_tree.isValid() && full_state_tree.hasType(NnId::FullStateId)) {
            auto new_value_tree = full_state_tree.getChildWithName(NnId::NeuralNoteStateId);
            _updateValueTree(new_value_tree);
        } else {
            jassertfalse;
        }

        // Restore lyrics
        auto lyrics_tree = full_state_tree.getChildWithName(NnId::LyricsStateId);
        if (lyrics_tree.isValid())
        {
            const int schemaVer = static_cast<int>(
                lyrics_tree.getProperty(NnId::LyricsSchemaVersionId, 1));
            std::vector<LyricTranscriber::LyricEvent> lyrics;
            lyrics.reserve(static_cast<size_t>(lyrics_tree.getNumChildren()));
            for (int i = 0; i < lyrics_tree.getNumChildren(); ++i)
            {
                auto item = lyrics_tree.getChild(i);
                LyricTranscriber::LyricEvent ev;
                ev.text         = item.getProperty(NnId::LyricTextId).toString().toStdString();
                ev.startTime    = static_cast<double>(item.getProperty(NnId::LyricStartId));
                ev.endTime      = static_cast<double>(item.getProperty(NnId::LyricEndId));
                ev.confidence   = schemaVer >= 2
                                  ? static_cast<float>(item.getProperty(NnId::LyricConfidenceId,   1.0f))
                                  : 1.0f;
                ev.noSpeechProb = schemaVer >= 2
                                  ? static_cast<float>(item.getProperty(NnId::LyricNoSpeechProbId, 0.0f))
                                  : 0.0f;
                lyrics.push_back(std::move(ev));
            }
            mTranscriptionManager->setLyrics(std::move(lyrics), true);
        }
    }
}

void NeuralNoteAudioProcessor::clear()
{
    mPlayer->reset();
    mSourceAudioManager->clear();
    mTranscriptionManager->clear();
    mDawMidiOut->resetSilent();

    mState.store(EmptyAudioAndMidiRegions);
}

SourceAudioManager* NeuralNoteAudioProcessor::getSourceAudioManager() const
{
    return mSourceAudioManager.get();
}

Player* NeuralNoteAudioProcessor::getPlayer() const
{
    return mPlayer.get();
}

TranscriptionManager* NeuralNoteAudioProcessor::getTranscriptionManager() const
{
    return mTranscriptionManager.get();
}

std::array<RangedAudioParameter*, ParameterHelpers::TotalNumParams>& NeuralNoteAudioProcessor::getParams()
{
    return mParams;
}

float NeuralNoteAudioProcessor::getParameterValue(ParameterHelpers::ParamIdEnum inParamId) const
{
    return ParameterHelpers::getUnmappedParamValue(mParams[inParamId]);
}

NeuralNoteMainView* NeuralNoteAudioProcessor::getNeuralNoteMainView() const
{
    auto* editor = dynamic_cast<NeuralNoteEditor*>(getActiveEditor());

    if (editor != nullptr) {
        return editor->getMainView();
    }

    return nullptr;
}

AudioProcessorValueTreeState& NeuralNoteAudioProcessor::getAPVTS()
{
    return mAPVTS;
}

ValueTree& NeuralNoteAudioProcessor::getValueTree()
{
    return mValueTree;
}

void NeuralNoteAudioProcessor::addListenerToStateValueTree(ValueTree::Listener* inListener)
{
    mValueTree.addListener(inListener);
}

void NeuralNoteAudioProcessor::removeListenerFromStateValueTree(ValueTree::Listener* inListener)
{
    mValueTree.removeListener(inListener);
}

ValueTree NeuralNoteAudioProcessor::_createDefaultValueTree()
{
    ValueTree default_value_tree(NnId::NeuralNoteStateId);

    for (const auto& [id, default_value]: NnId::OrderedStatePropertiesWithDefault) {
        default_value_tree.setProperty(id, default_value, nullptr);
    }

    return default_value_tree;
}

void NeuralNoteAudioProcessor::_updateValueTree(const ValueTree& inNewState)
{
    jassert(inNewState.getType() == NnId::NeuralNoteStateId);
    jassert(mValueTree.getNumProperties() == static_cast<int>(NnId::OrderedStatePropertiesWithDefault.size()));

    if (inNewState.isValid()) {
        // Set all properties from inNewState to mValueTree, ignoring extra ones if any.
        // If less, missing properties will be left as is.
        for (const auto& [prop_id, default_val]: NnId::OrderedStatePropertiesWithDefault) {
            if (inNewState.hasProperty(prop_id)) {
                mValueTree.setProperty(prop_id, inNewState.getProperty(prop_id), nullptr);
            }
        }
    } else {
        jassertfalse;
    }
}

AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new NeuralNoteAudioProcessor();
}
