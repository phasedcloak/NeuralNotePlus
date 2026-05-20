# Building NeuralNote

## Requirements

| Tool | Version |
|------|---------|
| Windows | 10 or 11, x86-64 |
| Visual Studio | 2022 (Community or better) with "Desktop development with C++" workload |
| CMake | 3.16+ |
| Git | any recent |

RAM: 8 GB minimum. If you have 8 GB, pass `-DNN_EMBED_WHISPER=OFF` during configure (see below) to skip embedding the ~150 MB whisper model at compile time — it will be loaded from disk instead.

---

## 1. Clone

```bat
git clone <repo-url> NeuralNotePlus
cd NeuralNotePlus
git submodule update --init --recursive
```

Submodules pulled:
- `ThirdParty/JUCE`
- `ThirdParty/RTNeural`
- `ThirdParty/whisper.cpp`
- `ThirdParty/ARA_SDK` (ARA 2.2.0 — required for ARA host driver)

---

## 2. Pre-built dependencies (already in-tree)

These are checked in under `ThirdParty/onnxruntime/` — no download needed:

```
ThirdParty/onnxruntime/
  include/          ← headers
  lib/
    onnxruntime.lib
    onnxruntime.dll
    onnxruntime_providers_shared.dll
```

The whisper model (`NeuralNote/Assets/models/ggml-base.bin`) is also checked in. If it is missing on a fresh clone, the build will warn but continue — lyric transcription will be disabled at runtime.

---

## 3. Configure

```bat
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
```

On a low-RAM (8 GB) machine, add:

```bat
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DNN_EMBED_WHISPER=OFF
```

Expected configure output (with ARA SDK present):
```
-- ARA SDK found at .../ThirdParty/ARA_SDK — ARA support enabled
```

---

## 4. Build

### VST3 plugin

```bat
cmake --build build --config Release --target NeuralNote_VST3 -- /maxcpucount:2
```

Output: `build/NeuralNote_artefacts/Release/VST3/NeuralNote.vst3/`

The post-build step copies all required DLLs and `features_model.onnx` into `Contents/x86_64-win/` automatically.

> **Note:** The `juce_vst3_helper.exe` post-build step crashes with exit code -1073740791 on this machine. This is cosmetic (it only writes `moduleinfo.json`). Compile and link always succeed — the DLL is valid.

### ARA Host Driver (integration test)

```bat
cmake --build build --config Release --target ARAHostDriver -- /maxcpucount:2
```

Output: `build/Tests/ARAHostDriver_artefacts/Release/ARAHostDriver.exe`

### Unit Tests

```bat
cmake --build build --config Release --target UnitTests -- /maxcpucount:2
```

---

## 5. Run the ARA Host Driver

The driver must run from the VST3 `x86_64-win` directory so ONNX Runtime can find `features_model.onnx` in its working directory.

```bat
cd build\NeuralNote_artefacts\Release\VST3\NeuralNote.vst3\Contents\x86_64-win
ARAHostDriver.exe "C:\path\to\audio.wav"
```

Replace `ARAHostDriver.exe` with the full path if not in PATH:
```
..\..\..\..\..\..\..\Tests\ARAHostDriver_artefacts\Release\ARAHostDriver.exe
```

Expected output (example — 638 s stereo WAV):
```
=== ARA Host Driver ===
Audio: 2ch  28173951 samples  44100 Hz  (638.865s)
Loading: ...NeuralNote.vst3/Contents/x86_64-win/NeuralNote.vst3
...
ARAFactory: NeuralNote  v1.1.0  API 3..7
  analyzeableContentTypesCount=1  [10]
...
Content available: yes
Notes: 1168
  [0] pitch=62  freq=293.665 Hz  start=3.88 QN  dur=0.67 QN  vol=0.59
  ...

ara_host_driver PASS (1168 notes)
```

Exits 0 on success, 1 on failure.

---

## 6. What the build produces

```
build/NeuralNote_artefacts/Release/VST3/NeuralNote.vst3/
  Contents/x86_64-win/
    NeuralNote.vst3          ← the plugin DLL
    onnxruntime.dll          ← copied by post-build
    onnxruntime_providers_shared.dll
    features_model.onnx      ← ONNX model for BasicPitch feature extraction
    Resources/
      moduleinfo.json        ← VST3 metadata (may be absent if juce_vst3_helper crashes)
```

---

## 7. CMake options reference

| Option | Default | Description |
|--------|---------|-------------|
| `NN_EMBED_WHISPER` | `ON` | Embed `ggml-base.bin` into the binary at compile time. Set `OFF` on 8 GB RAM to avoid MSVC C1060 out-of-heap. |
| `BUILD_UNIT_TESTS` | `ON` (Debug) / `OFF` (Release) | Build `UnitTests` target. |
| `LTO` | `ON` | Link-time optimisation. |
| `NN_VST3_DLL_DIR` | auto | Path baked into `ARAHostDriver` for CTest. Override if build dir is non-standard. |
