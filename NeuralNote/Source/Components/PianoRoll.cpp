//
// Created by Damien Ronssin on 10.03.23.
//

#include "PianoRoll.h"

PianoRoll::PianoRoll(NeuralNoteAudioProcessor* inProcessor, Keyboard& keyboard, double inBaseNumPixelsPerSecond)
    : mBaseNumPixelsPerSecond(inBaseNumPixelsPerSecond)
      , mKeyboard(keyboard)
      , mProcessor(inProcessor)
      , mPlayhead(inProcessor, inBaseNumPixelsPerSecond)
{
    mKeyboard.addChangeListener(this);

    mNoteGradient.addColour(0.0, Colours::green);
    mNoteGradient.addColour(0.5, Colours::blue);
    mNoteGradient.addColour(1.0, Colours::red);

    addAndMakeVisible(mPlayhead);

    mProcessor->addListenerToStateValueTree(this);

    // Inline lyric text editor
    mLyricEditor = std::make_unique<juce::TextEditor>();
    mLyricEditor->setColour(juce::TextEditor::backgroundColourId, juce::Colours::black.withAlpha(0.85f));
    mLyricEditor->setColour(juce::TextEditor::textColourId,       juce::Colours::white);
    mLyricEditor->setColour(juce::TextEditor::outlineColourId,    juce::Colours::yellow);
    mLyricEditor->setFont(juce::Font(11.0f));
    mLyricEditor->onReturnKey  = [this] { _closeLyricEditor(true);  };
    mLyricEditor->onEscapeKey  = [this] { _closeLyricEditor(false); };
    mLyricEditor->onFocusLost  = [this] { _closeLyricEditor(true);  };
    mLyricEditor->setVisible(false);
    addChildComponent(*mLyricEditor);

    setWantsKeyboardFocus(true);
}

PianoRoll::~PianoRoll()
{
    mProcessor->removeListenerFromStateValueTree(this);
}

void PianoRoll::resized()
{
    mPlayhead.setSize(getWidth(), getHeight());
}

void PianoRoll::setZoomLevel(double inZoomLevel)
{
    mZoomLevel = inZoomLevel;
    mPlayhead.setZoomLevel(inZoomLevel);
    repaint();
}

void PianoRoll::paint(Graphics& g)
{
    Rectangle<float> local_bounds = {0, 0, static_cast<float>(getWidth()), static_cast<float>(getHeight())};

    auto rect_width = static_cast<float>(getWidth());

    g.setColour(WAVEFORM_BG_COLOR);
    g.fillRoundedRectangle(getLocalBounds().toFloat(), 4);

    if (mProcessor->getState() == PopulatedAudioAndMidiRegions) {
        // Draw horizontal note lines
        for (int i = MIN_MIDI_NOTE; i <= MAX_MIDI_NOTE; i++) {
            if (mKeyboard.getRectangleForKey(i).intersects(local_bounds)) {
                Colour fill_colour = _isWhiteKey(i) ? Colours::white : Colours::black;

                fill_colour = fill_colour.withAlpha(0.2f);

                g.setColour(fill_colour);

                auto [note_y_start, note_height] = _getNoteHeightAndWidthPianoRoll(i);
                g.fillRect(0.0f, note_y_start, rect_width, note_height);
            }
        }

        // Draw vertical lines if we have info on bpm, time signature ...
        if (mProcessor->getParameterValue(ParameterHelpers::EnableTimeQuantizationId) > 0.5f) {
            _drawBeatVerticalLines(g);
        }

        // Draw notes
        for (auto& note_event: mProcessor->getTranscriptionManager()->getNoteEventVector()) {
            auto [note_y_start, note_height] = _getNoteHeightAndWidthPianoRoll(note_event.pitch);
            auto start = static_cast<float>(note_event.startTime);
            auto end = static_cast<float>(note_event.endTime);

            if (note_y_start < 0 || note_height >= static_cast<float>(getHeight()))
                continue;

            g.setColour(mNoteGradient.getColourAtPosition(note_event.amplitude));
            g.fillRect(_timeToPixel(start), note_y_start, _timeToPixel(end) - _timeToPixel(start), note_height);

            g.setColour(Colours::black);
            g.drawRect(_timeToPixel(start), note_y_start, _timeToPixel(end) - _timeToPixel(start), note_height, 0.5);

            // Draw pitch bend
            if (static_cast<PitchBendModes>(
                    static_cast<int>(std::round(mProcessor->getParameterValue(ParameterHelpers::PitchBendModeId))))
                == SinglePitchBend) {
                const auto& bends = note_event.bends;

                if (!note_event.bends.empty()) {
                    auto path_stroke_type = PathStrokeType(1, PathStrokeType::mitered, PathStrokeType::butt);
                    Path p;
                    float y_ref_pb = note_y_start + note_height / 2.0f;

                    p.startNewSubPath(_timeToPixel(start), y_ref_pb);

                    for (size_t i = 0; i < bends.size(); i++) {
                        p.lineTo(_timeToPixel(static_cast<float>(
                                     start + static_cast<double>(i) * FFT_HOP / BASIC_PITCH_SAMPLE_RATE)),
                                 y_ref_pb - static_cast<float>(bends[i]) * note_height / 3.0f);
                    }
                    p.lineTo(_timeToPixel(static_cast<float>(note_event.endTime)), y_ref_pb);

                    g.setColour(WHITE_SOLID);
                    g.strokePath(p, path_stroke_type);

                    p.closeSubPath();

                    g.setColour(WHITE_TRANSPARENT.withAlpha(0.6f));
                    g.fillPath(p);
                }
            }
        }

        // Draw lyric lane on top of notes when lyrics are enabled
        if (mProcessor->getParameterValue(ParameterHelpers::EnableLyricsId) > 0.5f) {
            const auto lyrics = mProcessor->getTranscriptionManager()->getLyrics();
            _drawLyricLane(g, lyrics);
        }

        // Segment play/loop overlay
        if (mSegmentTimer.isTimerRunning())
        {
            const float x0 = _timeToPixel(static_cast<float>(mSegmentPlayStartTime));
            const float x1 = _timeToPixel(static_cast<float>(mSegmentPlayEndTime));
            const float h  = static_cast<float>(getHeight());
            // Tinted fill over note area
            g.setColour(mSegmentLooping ? juce::Colours::cyan.withAlpha(0.07f)
                                        : juce::Colours::white.withAlpha(0.04f));
            g.fillRect(x0, kLyricLaneHeight, x1 - x0, h - kLyricLaneHeight);
            // Boundary lines
            g.setColour(mSegmentLooping ? juce::Colours::cyan.withAlpha(0.55f)
                                        : juce::Colours::white.withAlpha(0.35f));
            g.drawVerticalLine(static_cast<int>(x0), kLyricLaneHeight, h);
            g.drawVerticalLine(static_cast<int>(x1), kLyricLaneHeight, h);
        }
    }
}

void PianoRoll::changeListenerCallback(ChangeBroadcaster* source)
{
    if (source == &mKeyboard) {
        repaint();
    }
}

void PianoRoll::mouseDown(const MouseEvent& event)
{
    // Shifting focus away from an open text editor commits the edit.
    grabKeyboardFocus();

    const bool lyricsEnabled =
        mProcessor->getParameterValue(ParameterHelpers::EnableLyricsId) > 0.5f;
    const bool inLyricLane = event.y < static_cast<int>(kLyricLaneHeight);

    if (lyricsEnabled && inLyricLane)
    {
        const auto lyrics = mProcessor->getTranscriptionManager()->getLyrics();

        // Find hit lyric
        int hitIdx = -1;
        for (int i = 0; i < static_cast<int>(lyrics.size()); ++i)
            if (_getLyricBounds(static_cast<size_t>(i), lyrics)
                    .contains(event.getPosition().toFloat()))
                hitIdx = i;

        if (event.mods.isRightButtonDown())
        {
            juce::PopupMenu menu;

            // altTexts[k] holds the full replacement string for menu item id 100+k.
            std::vector<std::string> altTexts;

            if (hitIdx >= 0)
            {
                // Build alternatives submenu from the most-uncertain token.
                const auto& hitLyric = lyrics[static_cast<size_t>(hitIdx)];
                if (!hitLyric.tokens.empty())
                {
                    auto worstIt = std::min_element(
                        hitLyric.tokens.begin(), hitLyric.tokens.end(),
                        [](const auto& a, const auto& b) { return a.prob < b.prob; });

                    if (worstIt != hitLyric.tokens.end() && !worstIt->alts.empty())
                    {
                        juce::PopupMenu altSub;
                        const std::string& orig = hitLyric.text;
                        const int off = std::max(0, worstIt->charOffset);
                        const int len = std::max(0, worstIt->charLen);
                        const size_t uOff = static_cast<size_t>(off);
                        const size_t uEnd = std::min(uOff + static_cast<size_t>(len), orig.size());

                        const std::string chosenPiece = orig.substr(uOff, uEnd - uOff);
                        altSub.addItem(-1,
                            juce::String(chosenPiece) +
                            juce::String::formatted("  (%.0f%%)", worstIt->prob * 100.0f),
                            false, false);
                        altSub.addSeparator();

                        int altItemId = 100;
                        for (const auto& alt : worstIt->alts)
                        {
                            const std::string altFull =
                                orig.substr(0, uOff) + alt.text + orig.substr(uEnd);
                            altTexts.push_back(altFull);
                            altSub.addItem(altItemId++,
                                juce::String(alt.text) +
                                juce::String::formatted("  (%.0f%%)", alt.prob * 100.0f));
                        }
                        menu.addSubMenu("Alternatives", altSub);
                        menu.addSeparator();
                    }
                }

                menu.addItem(4, "Play this segment");
                menu.addItem(5, "Loop this segment");
                menu.addSeparator();
                menu.addItem(1, "Edit text");
                menu.addItem(2, "Delete");
            }
            else
            {
                menu.addItem(3, "Add lyric here");
            }

            const float  clickTime = _pixelToTime(static_cast<float>(event.x));
            const int    hitCopy   = hitIdx;
            double segStart = 0.0, segEnd = 0.0;
            if (hitIdx >= 0)
            {
                segStart = lyrics[static_cast<size_t>(hitIdx)].startTime;
                segEnd   = lyrics[static_cast<size_t>(hitIdx)].endTime;
            }

            menu.showMenuAsync(juce::PopupMenu::Options{}, [this, hitCopy, clickTime, segStart, segEnd, altTexts](int result) mutable
            {
                auto* tm     = mProcessor->getTranscriptionManager();
                auto* player = mProcessor->getPlayer();

                // Alternative substitution (items 100+)
                if (result >= 100 && hitCopy >= 0)
                {
                    const size_t altIdx = static_cast<size_t>(result - 100);
                    if (altIdx < altTexts.size())
                        tm->updateLyricText(static_cast<size_t>(hitCopy), altTexts[altIdx]);
                    return;
                }

                if (result == 1 && hitCopy >= 0)
                {
                    _openLyricEditor(hitCopy);
                }
                else if (result == 2 && hitCopy >= 0)
                {
                    mSegmentTimer.stopTimer();
                    if (mSelectedLyricIdx == hitCopy)
                        mSelectedLyricIdx = -1;
                    tm->removeLyric(static_cast<size_t>(hitCopy));
                    repaint();
                }
                else if (result == 3)
                {
                    LyricTranscriber::LyricEvent ev{ "<new>", clickTime, clickTime + 0.5 };
                    tm->addLyric(ev);
                    const auto updated = tm->getLyrics();
                    for (int i = 0; i < static_cast<int>(updated.size()); ++i)
                        if (std::abs(updated[static_cast<size_t>(i)].startTime - clickTime) < 1e-9)
                            _openLyricEditor(i);
                }
                else if (result == 4 && hitCopy >= 0)
                {
                    // Play segment once then stop
                    mSegmentLooping       = false;
                    mSegmentPlayStartTime = segStart;
                    mSegmentPlayEndTime   = std::max(segEnd, segStart + 0.1);
                    player->setPlayheadPositionSeconds(segStart);
                    player->setPlayingState(true);
                    mSegmentTimer.stopTimer();
                    mSegmentTimer.onTick = [this]() {
                        auto* p = mProcessor->getPlayer();
                        if (p->getPlayheadPositionSeconds() >= mSegmentPlayEndTime) {
                            p->setPlayingState(false);
                            mSegmentTimer.stopTimer();
                            repaint();
                        }
                    };
                    mSegmentTimer.startTimer(50);
                    repaint();
                }
                else if (result == 5 && hitCopy >= 0)
                {
                    // Loop segment until user triggers something else
                    mSegmentLooping       = true;
                    mSegmentPlayStartTime = segStart;
                    mSegmentPlayEndTime   = std::max(segEnd, segStart + 0.1);
                    player->setPlayheadPositionSeconds(segStart);
                    player->setPlayingState(true);
                    mSegmentTimer.stopTimer();
                    mSegmentTimer.onTick = [this]() {
                        auto* p = mProcessor->getPlayer();
                        if (p->getPlayheadPositionSeconds() >= mSegmentPlayEndTime)
                            p->setPlayheadPositionSeconds(mSegmentPlayStartTime);
                    };
                    mSegmentTimer.startTimer(50);
                    repaint();
                }
            });
            return;
        }

        // Left click: select + start drag
        mSelectedLyricIdx = hitIdx;
        if (hitIdx >= 0)
        {
            mDragLyricIdx      = hitIdx;
            mDragOffsetX       = static_cast<float>(event.x)
                                 - _timeToPixel(static_cast<float>(lyrics[static_cast<size_t>(hitIdx)].startTime));
            mDragOrigStartTime = lyrics[static_cast<size_t>(hitIdx)].startTime;
            mDragOrigDuration  = lyrics[static_cast<size_t>(hitIdx)].endTime
                                 - lyrics[static_cast<size_t>(hitIdx)].startTime;
            mDragFinalStartTime = mDragOrigStartTime;
            mDragMoved          = false;
        }
        repaint();
        return;
    }

    // Below lyric lane: set playhead
    mPlayhead.setPlayheadTime(_pixelToTime(static_cast<float>(event.x)));
}

void PianoRoll::mouseDrag(const MouseEvent& event)
{
    if (mDragLyricIdx < 0)
        return;

    double newStart = static_cast<double>(
        _pixelToTime(static_cast<float>(event.x) - mDragOffsetX));
    newStart = std::max(0.0, newStart);

    mDragFinalStartTime = newStart;
    mDragMoved          = true;

    mProcessor->getTranscriptionManager()->moveLyricPreview(
        static_cast<size_t>(mDragLyricIdx), newStart, newStart + mDragOrigDuration);
}

void PianoRoll::mouseUp(const MouseEvent& /*event*/)
{
    if (mDragLyricIdx >= 0 && mDragMoved)
    {
        const double finalStart = mDragFinalStartTime;
        // Restore original so updateLyricTime records the correct before/after for undo.
        mProcessor->getTranscriptionManager()->moveLyricPreview(
            static_cast<size_t>(mDragLyricIdx), mDragOrigStartTime,
            mDragOrigStartTime + mDragOrigDuration);

        mProcessor->getTranscriptionManager()->updateLyricTime(
            static_cast<size_t>(mDragLyricIdx), finalStart, finalStart + mDragOrigDuration);

        // Index may have changed after re-sort; clear selection to avoid stale index.
        mSelectedLyricIdx = -1;
    }

    mDragLyricIdx = -1;
    mDragMoved    = false;
}

void PianoRoll::mouseDoubleClick(const MouseEvent& event)
{
    const bool lyricsEnabled =
        mProcessor->getParameterValue(ParameterHelpers::EnableLyricsId) > 0.5f;
    if (!lyricsEnabled)
        return;

    if (event.y >= static_cast<int>(kLyricLaneHeight))
        return;

    const auto lyrics = mProcessor->getTranscriptionManager()->getLyrics();
    for (int i = 0; i < static_cast<int>(lyrics.size()); ++i)
        if (_getLyricBounds(static_cast<size_t>(i), lyrics)
                .contains(event.getPosition().toFloat()))
        {
            _openLyricEditor(i);
            return;
        }
}

bool PianoRoll::keyPressed(const KeyPress& key)
{
    if (key == KeyPress::escapeKey && mSegmentTimer.isTimerRunning())
    {
        mProcessor->getPlayer()->setPlayingState(false);
        mSegmentTimer.stopTimer();
        repaint();
        return true;
    }

    if (key == KeyPress::deleteKey || key == KeyPress::backspaceKey)
    {
        if (mSelectedLyricIdx >= 0 && mEditingLyricIdx < 0)
        {
            mProcessor->getTranscriptionManager()->removeLyric(
                static_cast<size_t>(mSelectedLyricIdx));
            mSelectedLyricIdx = -1;
            return true;
        }
    }

    const bool isCmd   = key.getModifiers().isCommandDown();
    const bool isShift = key.getModifiers().isShiftDown();

    if (isCmd && !isShift && key.getKeyCode() == 'Z')
    {
        mProcessor->getTranscriptionManager()->getUndoManager().undo();
        mSelectedLyricIdx = -1;
        return true;
    }

    if ((isCmd && isShift && key.getKeyCode() == 'Z')
        || (isCmd && key.getKeyCode() == 'Y'))
    {
        mProcessor->getTranscriptionManager()->getUndoManager().redo();
        mSelectedLyricIdx = -1;
        return true;
    }

    return false;
}

void PianoRoll::valueTreePropertyChanged(ValueTree& treeWhosePropertyHasChanged, const Identifier& property)
{
    if (property == NnId::TempoId || property == NnId::TimeSignatureNumeratorId
        || property == NnId::TimeSignatureDenominatorId || property == NnId::TimeQuantizeRefLastBarQnId
        || property == NnId::TimeQuantizeRefPosSec || property == NnId::TimeQuantizeRefPosQnId) {
        repaint();
    }
}

float PianoRoll::_timeToPixel(float inTime) const
{
    return inTime * static_cast<float>(mBaseNumPixelsPerSecond * mZoomLevel);
}

float PianoRoll::_pixelToTime(float inPixel) const
{
    return inPixel / static_cast<float>(mBaseNumPixelsPerSecond * mZoomLevel);
}

std::pair<float, float> PianoRoll::_getNoteHeightAndWidthPianoRoll(int inNote) const
{
    jassert(inNote >= MIN_MIDI_NOTE && inNote <= MAX_MIDI_NOTE);

    if (inNote == MIN_MIDI_NOTE) {
        return {
            _noteBottomY(inNote + 1),
            _noteBottomY(inNote) - _noteBottomY(inNote + 1),
        };
    } else if (inNote == MAX_MIDI_NOTE) {
        return {_noteTopY(inNote), _noteTopY(inNote - 1) - _noteTopY(inNote)};
    } else {
        if (_isWhiteKey(inNote)) {
            return {_noteBottomY(inNote + 1), _noteTopY(inNote - 1) - _noteBottomY(inNote + 1)};
        } else {
            return {_noteTopY(inNote), mKeyboard.getBlackNoteWidth()};
        }
    }
}

float PianoRoll::_noteTopY(int inNote) const
{
    return _noteBottomY(inNote) - _getNoteWidth(inNote);
}

float PianoRoll::_noteBottomY(int inNote) const
{
    return static_cast<float>(getHeight()) - mKeyboard.getKeyStartPosition(inNote);
}

bool PianoRoll::_isWhiteKey(int inNote)
{
    int note = inNote % 12;
    return (note == 0 || note == 2 || note == 4 || note == 5 || note == 7 || note == 9 || note == 11);
}

float PianoRoll::_getNoteWidth(int inNote) const
{
    return _isWhiteKey(inNote) ? mKeyboard.getKeyWidth() : mKeyboard.getBlackNoteWidth();
}

void PianoRoll::_drawLyricLane(Graphics& g,
                               const std::vector<LyricTranscriber::LyricEvent>& lyrics) const
{
    if (lyrics.empty())
        return;

    const float w = static_cast<float>(getWidth());

    // Semi-transparent lane background
    g.setColour(juce::Colours::black.withAlpha(0.45f));
    g.fillRect(0.0f, 0.0f, w, kLyricLaneHeight);

    g.setFont(juce::Font(10.0f));

    for (size_t i = 0; i < lyrics.size(); ++i)
    {
        const auto bounds = _getLyricBounds(i, lyrics);
        if (bounds.getX() < 0 || bounds.getX() >= w)
            continue;

        const bool selected = (static_cast<int>(i) == mSelectedLyricIdx);
        if (selected)
        {
            g.setColour(juce::Colours::yellow.withAlpha(0.35f));
            g.fillRect(bounds);
            g.setColour(juce::Colours::yellow.withAlpha(0.8f));
            g.drawRect(bounds, 1.0f);
        }
        else if (lyrics[i].noSpeechProb > 0.5f)
        {
            // Dim red tint: model unsure this was speech at all
            g.setColour(juce::Colours::red.withAlpha(lyrics[i].noSpeechProb * 0.25f));
            g.fillRect(bounds);
        }

        // Text color: white at full confidence, orange at 0.5, red below — with opacity
        juce::Colour textColour;
        if (selected)
        {
            textColour = juce::Colours::yellow;
        }
        else
        {
            const float c = juce::jlimit(0.0f, 1.0f, lyrics[i].confidence);
            if (c > 0.85f)
                textColour = juce::Colours::white.withAlpha(0.55f + c * 0.45f);
            else if (c > 0.55f)
                textColour = juce::Colours::lightyellow.withAlpha(0.7f);
            else if (c > 0.35f)
                textColour = juce::Colours::orange.withAlpha(0.85f);
            else
                textColour = juce::Colours::orangered.withAlpha(0.9f);
        }

        g.setColour(textColour);
        g.drawText(juce::String(lyrics[i].text),
                   bounds.withTrimmedLeft(2.0f),
                   juce::Justification::centredLeft,
                   true);
    }
}

Rectangle<float> PianoRoll::_getLyricBounds(
    size_t index, const std::vector<LyricTranscriber::LyricEvent>& lyrics) const
{
    if (index >= lyrics.size())
        return {};
    const float x = _timeToPixel(static_cast<float>(lyrics[index].startTime));
    return { x, 0.0f, 120.0f, kLyricLaneHeight };
}

void PianoRoll::_openLyricEditor(int index)
{
    _closeLyricEditor(false);

    const auto lyrics = mProcessor->getTranscriptionManager()->getLyrics();
    if (index < 0 || static_cast<size_t>(index) >= lyrics.size())
        return;

    mEditingLyricIdx  = index;
    mSelectedLyricIdx = index;

    const auto bounds = _getLyricBounds(static_cast<size_t>(index), lyrics);
    const int  edX    = static_cast<int>(bounds.getX());
    const int  edW    = std::max(static_cast<int>(bounds.getWidth()), 120);
    mLyricEditor->setBounds(edX, 0, edW, static_cast<int>(kLyricLaneHeight));
    mLyricEditor->setText(juce::String(lyrics[static_cast<size_t>(index)].text), false);
    mLyricEditor->setVisible(true);
    mLyricEditor->grabKeyboardFocus();
    mLyricEditor->selectAll();
}

void PianoRoll::_closeLyricEditor(bool commit)
{
    if (mEditingLyricIdx < 0)
        return;

    if (commit && mLyricEditor->isVisible())
    {
        mProcessor->getTranscriptionManager()->updateLyricText(
            static_cast<size_t>(mEditingLyricIdx),
            mLyricEditor->getText().toStdString());
    }

    mLyricEditor->setVisible(false);
    mEditingLyricIdx = -1;
}

void PianoRoll::_drawBeatVerticalLines(Graphics& g) const
{
    const auto tq_info = mProcessor->getTranscriptionManager()->getTimeQuantizeOptions().getTimeQuantizeInfo();
    const double seconds_per_beat = 60.0 / tq_info.bpm;

    const double start_bar_qn = tq_info.getStartLastBarQn();
    const double start_time_qn = tq_info.getStartQn();
    const double offset_bar_start = start_time_qn - start_bar_qn;

    jassert(start_bar_qn <= start_time_qn);

    const double beat_increments = 4.0 / tq_info.timeSignatureDenom;

    // Beat number in quarter notes
    double beat_pos_qn = 0;
    double beat_pixel = _beatPosQnToPixel(beat_pos_qn, offset_bar_start, seconds_per_beat);

    const auto width = static_cast<float>(getWidth());
    const auto height = static_cast<float>(getHeight());

    g.setColour(WHITE_SOLID);

    while (beat_pixel < width) {
        if (beat_pixel >= 0) {
            const float thickness =
                std::abs(std::fmod(beat_pos_qn, static_cast<double>(tq_info.timeSignatureNum))) < 1e-6 ? 1.0f : 0.5f;
            g.fillRect(Rectangle<float>(static_cast<float>(beat_pixel) - thickness / 2.0f, 0, thickness, height));
        }

        beat_pos_qn += beat_increments;
        beat_pixel = _beatPosQnToPixel(beat_pos_qn, offset_bar_start, seconds_per_beat);
    }
}

double PianoRoll::_beatPosQnToPixel(double inPosQn, double inOffsetBarStart, double inSecondsPerBeat) const
{
    return static_cast<float>((inPosQn - inOffsetBarStart) * inSecondsPerBeat * mBaseNumPixelsPerSecond * mZoomLevel);
}