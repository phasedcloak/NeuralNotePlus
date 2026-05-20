# Plan: Editable Lyrics on Timeline

Add ability to edit, drag, add, and delete lyric events directly on the piano roll.

## Implementation status

| Phase | Status |
|-------|--------|
| 0 — data model refactor | ✅ Done |
| 1 — hit testing + selection | ✅ Done |
| 2 — inline text edit | ✅ Done |
| 3 — drag time position | ✅ Done |
| 4 — add / delete | ✅ Done |
| 5 — persistence | ✅ Done |
| 6 — undo / redo | ✅ Done |
| 7 — re-transcription overwrite policy | ✅ Done — async Yes/No dialog; generation counter guards stale callbacks after clear() |

---

## Current state (baseline)

- Lyrics owned by `LyricTranscriber` (`std::vector<LyricEvent>`, private, accessed by copy via `getLyrics()`).
- `TranscriptionManager` re-exposes a read-only `getLyrics()`.
- `PianoRoll::paint` reads lyrics each frame and draws white text labels along the top edge at `_timeToPixel(lyric.startTime)`.
- `PianoRoll::mouseDown` only sets the playhead. No lyric hit-testing.
- No persistence: edits would be lost on session reload (DAW save and ARA).
- No undo path.
- `MidiFileDrag` reads `getLyrics()` when exporting.

---

## Phase 0 — Data model refactor

**Goal:** lyrics become a first-class editable model, not a transcription-output cache.

- Move ownership of `std::vector<LyricEvent>` from `LyricTranscriber` into `TranscriptionManager` (or a new `LyricModel` member).
- `LyricTranscriber::transcribeAudio` returns the vector; `TranscriptionManager` assigns it.
- New mutators on `TranscriptionManager`:
  - `void addLyric(LyricEvent)` (insert sorted by `startTime`)
  - `void removeLyric(size_t index)`
  - `void updateLyricText(size_t index, std::string text)`
  - `void updateLyricTime(size_t index, double startTime, double endTime)`
  - `void setLyrics(std::vector<LyricEvent>)` (bulk; for restore / re-transcribe)
- Each mutator triggers a `ChangeBroadcaster` notification → PianoRoll repaints.
- Or: add `int mLyricsVersion` counter incremented on every mutation; PianoRoll polls it (cheaper if ChangeBroadcaster wiring is heavy).

**Files:** [LyricTranscriber.h/cpp](../NeuralNote/Source/LyricTranscriber.h), [TranscriptionManager.h/cpp](../NeuralNote/Source/TranscriptionManager.h)

---

## Phase 1 — Hit testing + selection

**Goal:** click a lyric label → get its index.

- Extract lyric-label geometry into helper `Rectangle<float> getLyricBounds(size_t index)` on `PianoRoll`. Used by both paint and hit test.
- Reserve a fixed top band (e.g. 14 px) as the "lyrics lane". Keep notes drawn below it.
- In `mouseDown`: if `event.y < kLyricLaneHeight`, hit test each `getLyricBounds(i)`. Store `int mSelectedLyricIdx = -1`.
- Paint selected lyric with highlight (yellow background or outlined border).
- Empty-area click in lyric lane: clear selection. Below lane: keep existing playhead-set behaviour.

**Files:** [PianoRoll.h/cpp](../NeuralNote/Source/Components/PianoRoll.h)

---

## Phase 2 — Inline text edit

**Goal:** double-click a lyric → edit text in place.

- New member `std::unique_ptr<juce::TextEditor> mLyricEditor` on `PianoRoll`.
- `mouseDoubleClick`: if hit a lyric, position `mLyricEditor` over `getLyricBounds(i)`, set initial text, grab focus.
- On `TextEditor::onReturnKey` / `onFocusLost`: call `transcriptionManager->updateLyricText(i, editor->getText())`, hide editor.
- On `Escape`: discard, hide.

**Files:** [PianoRoll.h/cpp](../NeuralNote/Source/Components/PianoRoll.h)

---

## Phase 3 — Drag time position

**Goal:** click+drag a lyric label horizontally to change `startTime`.

- `mouseDrag`: if mouse-down hit a lyric (track in `mDragLyricIdx`), compute new `startTime = _pixelToTime(event.x - dragOffsetX)`.
- Clamp to `[0, audioDurationSec)`.
- Optional: snap to nearest beat if time-quantize enabled (reuse existing `_drawBeatVerticalLines` math).
- `mouseUp`: commit via `updateLyricTime(idx, newStart, newStart + (oldEnd - oldStart))`. Resort vector to keep sorted-by-startTime invariant.
- Cursor → `DraggingHandCursor` when hovering a lyric.

**Files:** [PianoRoll.h/cpp](../NeuralNote/Source/Components/PianoRoll.h)

---

## Phase 4 — Add / Delete

**Goal:** right-click to add at click time, Delete key on selected to remove.

- Right-click on empty lyric-lane area: `PopupMenu` with "Add lyric here". On select: `addLyric({"<new>", clickTime, clickTime + 0.5})`, immediately open inline editor on new entry.
- Right-click on existing lyric: menu with "Edit text", "Delete".
- `keyPressed` (PianoRoll calls `setWantsKeyboardFocus(true)` and grabs focus on mouseDown): `Delete`/`Backspace` removes selected.

**Files:** [PianoRoll.h/cpp](../NeuralNote/Source/Components/PianoRoll.h)

---

## Phase 5 — Persistence (host session save)

**Goal:** edited lyrics survive DAW project save/load.

- Plugin state: `NeuralNoteAudioProcessor::getStateInformation` already serializes a ValueTree. Add a `Lyrics` child node — array of `{ text, startTime, endTime }` entries.
- Restore: `setStateInformation` reads the node, calls `transcriptionManager->setLyrics(vec)` (bulk replace, single notification).
- ARA: `NeuralNoteARADocumentController::doStoreObjectsToStream` / `doRestoreObjectsFromStream` currently no-ops. Serialize lyrics there too (same schema) so ARA hosts persist edits.

**Files:** [PluginProcessor.cpp](../NeuralNote/Source/PluginProcessor.cpp), [NeuralNoteARADocumentController.cpp](../NeuralNote/Source/ARA/NeuralNoteARADocumentController.cpp)

---

## Phase 6 — Undo / redo

**Goal:** Ctrl+Z reverses edit / move / delete / add.

- One `juce::UndoManager` member on `TranscriptionManager`.
- Each mutator wraps work in a `juce::UndoableAction` subclass (`AddLyricAction`, `RemoveLyricAction`, `UpdateLyricTextAction`, `UpdateLyricTimeAction`) that records before/after state and implements `perform` / `undo`.
- Wire Ctrl+Z / Ctrl+Y in PianoRoll `keyPressed`.

**Files:** [TranscriptionManager.h/cpp](../NeuralNote/Source/TranscriptionManager.h), [PianoRoll.cpp](../NeuralNote/Source/Components/PianoRoll.cpp)

---

## Phase 7 — Re-transcription overwrite policy

**Goal:** decide what happens to user edits when re-transcribing.

- Add a "user edited" flag per lyric. On re-transcribe, default to "keep edits, discard auto-results in same time range".
- Simpler v1: confirmation dialog "Re-transcribing will overwrite your lyric edits. Continue?".

**Files:** [TranscriptionManager.cpp](../NeuralNote/Source/TranscriptionManager.cpp)

---

## Suggested ship order / effort estimate

| Phase | Effort | Ships independently? |
|-------|--------|----------------------|
| 0 — model refactor | S | yes (no UI change) |
| 1 — hit + select | S | yes |
| 2 — inline edit | M | yes (biggest single UX win) |
| 3 — drag time | M | yes |
| 4 — add/delete | S | yes |
| 5 — persistence | M | should ship with 2–4 or edits get lost |
| 6 — undo | M | optional polish |
| 7 — re-transcribe policy | S | as bugs report it |

Recommended sequence: **0 → 1 → 2 → 5 → 3 → 4 → 6 → 7**. Persistence after inline-edit lands so the first user-visible edit feature is durable.

---

## Open design questions

1. **Lyric lane height.** Fixed 14 px enough at default zoom, or scale proportionally? Fixed is simpler; proportional follows zoom but risks crowding the note area.

2. **Drag semantics: move whole event vs. only `startTime`?** Plan above keeps duration constant (move whole event). Alternative: only move `startTime`, `endTime` stays (duration changes). Recommend move-whole, add separate edge-drag for resize later.

3. **Overlap policy.** Two lyrics at the same time — allow (render stacked), reject, or snap apart? Whisper output already overlaps occasionally; rejecting breaks the auto-transcribe baseline. Recommend allow + render stacked, sort by `startTime` then by insertion order.

4. **ARA persistence path.** ARA has no built-in lyric content type. Options:
   - (a) Plugin-private state via `doStoreObjectsToStream` (simplest, works in any ARA host).
   - (b) Custom opaque chunk advertised under a non-standard `ARAContentType` extension (more "ARA-correct" but no host will read it).
   - Recommend (a).

5. **Snap-to-beat on drag.** Only when time-quantize is enabled? Always? Modifier key (Shift) toggles? Recommend: snap when time-quantize on, hold Shift to bypass.

6. **Text editor look during inline edit.** Use the LookAndFeel from `NeuralNoteLNF` (consistent), or default JUCE styling (faster to ship)? Recommend default in v1, theme later.

7. **Lyric lane focus + DAW shortcut clash.** Some DAWs intercept Delete / Ctrl+Z before the plugin sees them. Need a fallback: visible Delete button on selection, and an Undo button in the toolbar mirroring the UndoManager.

8. **MidiFileDrag export.** Lyric export to MIDI files already exists ([MidiFileDrag.cpp:60](../NeuralNote/Source/Components/MidiFileDrag.cpp)). Confirm it picks up edited lyrics through the new `TranscriptionManager` accessor with no change. Should be free — same call site.

9. **Versioning the saved state.** Add a schema-version int in the `Lyrics` ValueTree node so future format changes don't crash on old projects.

10. **Multi-select.** Out of scope for v1? Shift+click to extend selection, drag a rubber-band over multiple. Probably defer to v2 unless users complain.
