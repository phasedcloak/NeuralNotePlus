#pragma once

#if JucePlugin_Enable_ARA

#include <JuceHeader.h>

// Minimal ARAEditorView implementation.
// The existing NeuralNoteEditor inherits AudioProcessorEditorARAExtension which
// reaches this view via AudioProcessorARAExtension::getEditorView().
class NeuralNoteARAEditorView final : public juce::ARAEditorView
{
public:
    using juce::ARAEditorView::ARAEditorView;

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (NeuralNoteARAEditorView)
};

#endif // JucePlugin_Enable_ARA
