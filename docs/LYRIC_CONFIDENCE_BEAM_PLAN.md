# Plan: Lyric Confidence Visualization, Segment Playback, and Beam-Search Alternatives

Three related additions to the lyric-editing feature shipped in PR10:

1. **Confidence coloring** — color lyric labels by Whisper token probability so low-confidence words pop out.
2. **Play segment** — right-click → "Play this segment" to jump playback to a lyric's time range.
3. **Beam-search alternatives** — capture top-K hypotheses during decoding; right-click reveals alternatives with probabilities; selecting one replaces the text in a single undoable action.

Order of ship: 1 → 2 → 3. (1) and (2) are small. (3) is the big one and depends on the data plumbing from (1).

---

## Feature 1 — Confidence coloring

### Data model

Extend `LyricTranscriber::LyricEvent`:

```cpp
struct LyricEvent
{
    std::string text;
    double startTime;
    double endTime;
    float  confidence = 1.0f;   // avg p(token) over segment, [0,1]
    float  noSpeechProb = 0.0f; // whisper_full_get_segment_no_speech_prob
    // Optional per-word breakdown (Feature 3 will extend this):
    // std::vector<WordToken> words;
};
```

### Capture during transcription

`LyricTranscriber.cpp` segment loop already iterates `i ∈ [0, nSegments)`. Add inside the loop:

```cpp
const int nTokens = whisper_full_n_tokens(mWhisperContext, i);
double sumP = 0.0;
int    nText = 0;
for (int j = 0; j < nTokens; ++j) {
    auto tok = whisper_full_get_token_data(mWhisperContext, i, j);
    if (tok.id >= whisper_token_eot(mWhisperContext)) continue; // skip specials
    sumP += tok.p;
    ++nText;
}
const float conf = (nText > 0) ? static_cast<float>(sumP / nText) : 0.0f;
const float nsp  = whisper_full_get_segment_no_speech_prob(mWhisperContext, i);
result.push_back({ std::string(text), t0/100.0, t1/100.0, conf, nsp });
```

### Persistence

Serialize new fields in `getStateInformation` (`PluginProcessor.cpp`). Already a `LYRICS_STATE` ValueTree child — add `confidence` and `noSpeechProb` float properties. Bump a schema-version int alongside the existing block so older saved sessions without these fields still load (default to 1.0 / 0.0).

`NnId.h`: add `LyricConfId`, `LyricNoSpeechId`, `LyricsSchemaVerId`.

User-edited lyrics: set `confidence = 1.0f`, `noSpeechProb = 0.0f` (user-authored → full confidence). When `updateLyricText` runs from inline edit, bump the lyric's `confidence` to `1.0f` so it stops looking suspicious.

### UI — color ramp

`PianoRoll::paint` currently draws lyric labels in a fixed color. Replace with a ramp:

```cpp
// confidence: 0.0 → red, 0.5 → yellow, 1.0 → white
juce::Colour colorForConfidence(float c) {
    c = juce::jlimit(0.0f, 1.0f, c);
    if (c > 0.9f) return juce::Colours::white;
    if (c > 0.7f) return juce::Colours::lightyellow;
    if (c > 0.5f) return juce::Colours::orange;
    return juce::Colours::red;
}
```

Mix with `noSpeechProb`: if `nsp > 0.5`, render the label with a hatched background so the user sees "the model wasn't sure this was speech at all" vs "the model was sure but might have the wrong words."

Selected lyric still gets yellow highlight box (already in PR10) — color only the text, not the bg, so selection remains visible regardless of confidence.

Add a small legend toggle (gear menu in piano roll header) — "Color lyrics by confidence" on/off. Default on. Persist in the existing ValueTree as a single bool.

### Files

- `NeuralNote/Source/LyricTranscriber.h` — extend `LyricEvent`
- `NeuralNote/Source/LyricTranscriber.cpp` — capture token probs
- `NeuralNote/Source/Components/PianoRoll.cpp` — color ramp in paint
- `NeuralNote/Source/PluginProcessor.cpp` — serialize new fields + schema-version
- `NeuralNote/Source/NnId.h` — new property IDs
- `NeuralNote/Source/TranscriptionManager.cpp` — bump confidence to 1.0 on `updateLyricText`

### Estimated effort

S–M. ~1 day. Risk: whisper.cpp API drift between versions — `whisper_full_get_token_data` has been stable across recent releases but pin the call signature in a comment.

---

## Feature 2 — Play segment from right-click

### Hookup

`PianoRoll` already has playhead via `_pixelToTime` and `_timeToPixel`. Audio playback comes from the host transport (ARA) or the internal preview player (`PlayheadPositionInfo`). Need to know which:

- **Standalone / non-ARA preview**: `NeuralNoteAudioProcessor` owns a `PlayheadPositionInfo` set by the JUCE transport in standalone, plus the internal player used for the in-plugin preview. There's an existing "play" button in the UI — find its callback site and reuse the same `setPlayheadPosition(time)` / `startTransport()` API.
- **ARA / hosted plugin**: cannot drive the host transport. Provide a fallback that scrubs only the internal preview player; the right-click menu item disables itself if ARA-hosted (since the host owns transport).

### Right-click menu additions

In `PianoRoll::mouseDown` (right-button branch on existing lyric), add menu items:

```
Play this segment      (jump to startTime, play through endTime)
Play from here         (jump to startTime, play until user stops)
Loop this segment      (set loop region [startTime, endTime], start playback)
─────
Edit text
Delete
```

"Play this segment": kick off playback at `startTime`. Register a one-shot Timer callback that checks `processor.getCurrentTimeSec() >= endTime`, then calls `stopTransport()`.

"Loop this segment": set `mLoopRangeSec = {start, end}` member on `PianoRoll`; in the `Timer::timerCallback` that already updates playhead, snap playhead back to `start` whenever it crosses `end`. Add a visible loop-range overlay (dim rectangle) on the piano roll.

### Edge cases

- Recording in progress — disable menu entries.
- ARA host — show "Play this segment" but route to internal preview player only; if no preview player available (plugin in pure ARA mode), gray out with tooltip "Host controls transport."
- endTime ≤ startTime (bad data) — clamp to startTime + 0.5s.

### Files

- `NeuralNote/Source/Components/PianoRoll.h/cpp` — menu items, loop logic
- `NeuralNote/Source/PluginProcessor.cpp` — expose a `setPlayheadAndPlay(double timeSec)` helper if not present
- Look for existing playback API around `Playhead` / preview player components

### Estimated effort

S. ~half day. Main unknowns are the existing playback API surface — once that's mapped, the menu wiring is trivial.

---

## Feature 3 — Beam-search alternatives with probabilities

### Background — what Whisper actually exposes

whisper.cpp's public API exposes:

- `WHISPER_SAMPLING_GREEDY` — single best path, what we use today.
- `WHISPER_SAMPLING_BEAM_SEARCH` with `beam_search.beam_size = N` — internally keeps N hypotheses but **returns only the best**. There is **no public API** to enumerate the N final beam hypotheses.
- `whisper_full_get_token_data(ctx, seg, tok).p` — per-token probability (greedy or beam, same field).
- `whisper_full_get_token_data(ctx, seg, tok).plog` — per-token log-probability.
- `params.new_segment_callback` — called after each segment finalized. Receives `ctx, state, n_new`. Can read tokens but only the chosen path.
- `params.logits_filter_callback` — called before sampling; can see raw logits per token step.

So: capturing the **final beam hypotheses** requires modifying whisper.cpp's beam-search code (vendored fork) OR using the **logits filter callback** to capture top-K at each step and reconstruct alternatives.

### Approach A — Per-token top-K via logits filter (recommended)

For each decoded token, capture the top-K (K=5 default) alternative token IDs with their probabilities at that step. Store them on the segment. The "alternatives" the user sees are then per-word substitutions, not full re-decoded sentences — but that's still very useful (typical Whisper errors are 1–2 wrong words per segment, not full restructurings).

Data model extension:

```cpp
struct WordToken {
    std::string text;             // chosen word/token text
    float       p;                // its probability
    int         segStart;         // char offset in segment text
    int         segEnd;
    std::vector<TokenAlt> alts;   // top-K-1 alternatives
};
struct TokenAlt {
    std::string text;
    float       p;
};

struct LyricEvent {
    // ...existing fields...
    std::vector<WordToken> tokens; // empty if loaded from old save
};
```

Capture during transcription:

```cpp
params.logits_filter_callback = &logitsFilterCb;
params.logits_filter_callback_user_data = &captureState;
```

Inside `logitsFilterCb`: softmax the logits, find top-K, push into `captureState.perStepTopK`. After `whisper_full` returns, walk segments and tokens, pairing each finalized token with its corresponding step's top-K. Filter to "interesting" alternatives: exclude alts that are sub-word fragments of the chosen token, exclude alts whose softmax-p < 0.05, exclude alts that decode to special tokens.

Word boundaries: Whisper tokens are BPE sub-words. Merge consecutive BPE tokens into "word" units before showing alternatives (alternatives at sub-word level confuse users). Use Whisper's existing word-level timestamps when `params.token_timestamps = true`.

### Approach B — Re-decode top-K full segments (richer, slower)

After greedy decode finishes, for each segment, mask out the chosen tokens and re-decode that audio window with the same beam search to extract the next-best full hypothesis. Repeat K-1 times. Gives true sentence-level alternatives like "I saw her standing there" vs "I saw a standing there" vs "I saw her stand in there."

Cost: K× transcription time. Only feasible if user opts in via a "Compute alternatives" button (one-shot batch job). Not on by default.

### Recommendation

Ship Approach A first. It's a single decode pass, near-zero additional cost. Add Approach B later as a "Generate richer alternatives" right-click action on a single segment if users want it.

### UI — right-click word

`PianoRoll::mouseDown` right-button on a lyric: in addition to "Edit text" / "Delete" / play actions:

1. Detect which **word within the lyric** the click is over. Need per-word bounding rects in `_getLyricBounds`. Already drawing the whole string — extend to also compute per-word x-offsets using the JUCE `Font::getStringWidthFloat` running sum, gated by space chars in `text`. Store these alongside in a parallel `std::vector<juce::Rectangle<float>> mLyricWordRects[lyricIdx]` (or compute on demand inside the hit test).
2. If click is on a word and `tokens[wordIdx].alts` is non-empty:
   ```
   ── Replace "her" with ──
   "her"        91%  (current)
   "a"           4%
   "the"         2%
   "are"         1%
   ─────
   Edit text…
   Delete
   ```
3. On select: build new segment text by splicing the alt's `text` into `text` at `[segStart, segEnd)`. Call `transcriptionManager->updateLyricText(idx, newText)` — already undoable.

Special case: lyric was user-edited after transcription (no `tokens` array, or `confidence == 1.0f` user-authored). Right-click shows only Edit/Delete, no alternatives.

### Persistence

Optional. Per-token alternatives are large (5 alts × ~30 tokens × ~12 bytes each = ~2 KB per segment, ~50–200 KB per song). Two options:

- **Don't persist.** Alternatives only exist for the current session. After project reload, right-click only shows Edit/Delete. Document this. Simplest, smallest save files.
- **Persist as compressed binary blob** inside the LYRICS_STATE node. Use JUCE `MemoryOutputStream` + `GZIPCompressorOutputStream`. Each `WordToken` is `<text-len:u8><text:utf8><p:f32><n-alts:u8>[<alt-text-len:u8><alt-text:utf8><alt-p:f32>]…`.

Recommend persist (option 2) — users will reasonably expect "I came back to this project and I can still see the alternatives."

### Files

- `NeuralNote/Source/LyricTranscriber.h` — `WordToken`, `TokenAlt`
- `NeuralNote/Source/LyricTranscriber.cpp` — `logits_filter_callback`, per-step top-K capture, post-decode merge into word tokens
- `NeuralNote/Source/Components/PianoRoll.h/cpp` — word-level hit testing, alternatives popup
- `NeuralNote/Source/TranscriptionManager.h/cpp` — pass-through accessor for tokens, ensure updates clear/preserve `tokens` correctly
- `NeuralNote/Source/PluginProcessor.cpp` — binary serialization of tokens (compressed)
- `NeuralNote/Source/NnId.h` — `LyricTokensId` (binary blob)

### Estimated effort

L. ~3–4 days. Risk:

- whisper.cpp logits-filter callback semantics — verify it sees logits at every decoded token, not just sampled ones. Read whisper.cpp source to confirm.
- BPE → word merging is fiddly; Whisper has internal word-timestamping code (`params.token_timestamps`) — reuse it rather than re-implementing space-splitting.
- Beam-search interaction: if we move to `WHISPER_SAMPLING_BEAM_SEARCH` to improve baseline quality, the logits filter is called per beam-step, not per output token — capture semantics change. Stick with greedy for v1.

---

## Suggested ship order

| PR | Scope | Effort |
|----|-------|--------|
| PR11 | Feature 1 (confidence coloring) + ValueTree schema-versioning | S–M |
| PR12 | Feature 2 (play segment / loop) | S |
| PR13 | Feature 3 (alternatives via right-click, Approach A) | L |
| PR14 (optional) | Feature 3 (Approach B: full re-decode for richer alternatives) | M |

PR11 lays the data-model groundwork (confidence field + schema versioning); PR13 reuses both.

---

## Open design questions

1. **Color blindness.** Red→yellow→white ramp is bad for protan/deuteran. Provide an alternate ramp (orange→cyan→white) toggled by a setting? Or just an "opacity by confidence" mode (faded = low conf) that's colorblind-safe by construction? Recommend opacity-by-confidence as the default, color ramp as opt-in.

2. **What threshold counts as "low confidence"?** Whisper's segment-level probabilities are usually 0.6–0.95 even when the model is wrong (it's confidently wrong). Token-level probs distinguish better but introduce noise from natural language ambiguity (e.g., "to/too/two"). Suggest: compute per-segment z-score against the song's mean confidence and color by relative anomaly, not absolute threshold.

3. **Loop region — visual treatment.** Dim overlay rectangle over the looped time range, or just bracket markers? Recommend dim overlay; cleaner.

4. **Beam-search vs. greedy.** Should we switch to `WHISPER_SAMPLING_BEAM_SEARCH` for baseline quality even before Feature 3 ships? It's 1.5–2× slower but typically 5–10% lower WER. Out of scope here; track as a separate decision.

5. **Word-level timestamps via Whisper's `token_timestamps`.** Enabling adds DTW alignment cost (~10% slower). Required for accurate word-bounding-rect hit testing in Feature 3. Acceptable cost — enable.

6. **Alternatives popup truncation.** If a segment has 30 tokens with alts, scanning the menu is painful. Show alts only for the clicked word (per Feature 3 design), and cap K at 5. Done.

7. **Undo granularity for alternative-selection.** Single undo action per alternative swap (consistent with existing inline-edit undo). The user can mass-revert by Ctrl+Z chain.

8. **Token-alt UI when no alts available.** Show "(no alternatives — high confidence)" disabled menu item? Or just skip the section entirely? Recommend skip — less clutter.

9. **Multi-language support.** Currently hardcoded `params.language = "en"`. Confidence ramp and alternatives work for any language. No additional work required.

10. **Performance — drawing lyric color ramp.** `colorForConfidence` is called on every paint for every visible lyric. Trivial cost (a few branches per call). No concern.
