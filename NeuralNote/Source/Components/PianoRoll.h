//
// Created by Damien Ronssin on 10.03.23.
//

#ifndef PianoRoll_h
#define PianoRoll_h

#include <JuceHeader.h>
#include <algorithm>
#include <vector>

#include "BasicPitchConstants.h"
#include "Keyboard.h"
#include "LyricTranscriber.h"
#include "PluginProcessor.h"
#include "UIDefines.h"
#include "Playhead.h"

class PianoRoll
    : public Component
    , public ChangeListener
    , ValueTree::Listener
{
public:
    PianoRoll(NeuralNoteAudioProcessor* inProcessor, Keyboard& keyboard, double inBaseNumPixelsPerSecond);

    ~PianoRoll() override;

    void resized() override;

    void paint(Graphics& g) override;

    void changeListenerCallback(ChangeBroadcaster* source) override;

    void mouseDown(const MouseEvent& event) override;
    void mouseDrag(const MouseEvent& event) override;
    void mouseUp(const MouseEvent& event) override;
    void mouseDoubleClick(const MouseEvent& event) override;
    bool keyPressed(const KeyPress& key) override;

    void setZoomLevel(double inZoomLevel);

    static constexpr float kLyricLaneHeight = 14.0f;

private:
    void valueTreePropertyChanged(ValueTree& treeWhosePropertyHasChanged, const Identifier& property) override;

    float _timeToPixel(float inTime) const;

    float _pixelToTime(float inPixel) const;

    /**
     * Compute rectangle y start and height to draw inNote on piano roll
     * @param inNote Midi note
     * @return Rectangle y start and height
     */
    std::pair<float, float> _getNoteHeightAndWidthPianoRoll(int inNote) const;

    /**
     * Top limit of note on keyboard.
     * @param inNote
     * @return
     */
    float _noteTopY(int inNote) const;

    /** Bottom limit of note on keyboard
     *
     * @param inNote
     * @return
     */
    float _noteBottomY(int inNote) const;

    static bool _isWhiteKey(int inNote);

    float _getNoteWidth(int inNote) const;

    void _drawBeatVerticalLines(Graphics& g) const;
    void _drawLyricLane(Graphics& g, const std::vector<LyricTranscriber::LyricEvent>& lyrics) const;

    Rectangle<float> _getLyricBounds(size_t index,
                                     const std::vector<LyricTranscriber::LyricEvent>& lyrics) const;

    void _openLyricEditor(int index);
    void _closeLyricEditor(bool commit);

    double _beatPosQnToPixel(double inPosQn, double inOffsetBarStart, double inSecondsPerBeat) const;

    const double mBaseNumPixelsPerSecond;
    double mZoomLevel = 1.0;

    ColourGradient mNoteGradient;

    Keyboard& mKeyboard;
    NeuralNoteAudioProcessor* mProcessor;

    Playhead mPlayhead;

    // Lyric editing state (Phases 1–4, 6)
    int mSelectedLyricIdx = -1;
    int mEditingLyricIdx  = -1;

    int    mDragLyricIdx       = -1;
    float  mDragOffsetX        = 0.0f;
    double mDragOrigStartTime  = 0.0;
    double mDragOrigDuration   = 0.0;
    double mDragFinalStartTime = 0.0;
    bool   mDragMoved          = false;

    std::unique_ptr<juce::TextEditor> mLyricEditor;

    // Segment play / loop (PR12)
    struct SegmentTimer : public juce::Timer {
        std::function<void()> onTick;
        void timerCallback() override { if (onTick) onTick(); }
    };
    SegmentTimer mSegmentTimer;
    double mSegmentPlayStartTime = 0.0;
    double mSegmentPlayEndTime   = 0.0;
    bool   mSegmentLooping       = false;
};

#endif // PianoRoll_h
