// True ARA protocol driver.
// Loads the built NeuralNote.vst3 DLL and exercises the complete ARA pipeline:
//   GetPluginFactory → IMainFactory → ARAFactory → DocumentController
//   → createAudioSource → enableSamplesAccess → requestContentAnalysis
//   → wait for completion → read ARAContentNote events
//
// Usage: ARAHostDriver [wav_path]
//   Defaults to TEST_DATA_DIR/integration_audio.wav.
//
// Build requirement: NN_HAS_ARA_SDK must be ON (ARA SDK present).
// The DLL directory is baked in via NN_VST3_DLL_DIR cmake define.

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
#endif

// ARA SDK host dispatch — must come before JUCE to avoid JUCE macro conflicts.
#include "ARA_Library/Dispatch/ARAHostDispatch.h"
#include "ARA_API/ARAVST3.h"

// VST3 SDK for plugin factory enumeration
#include "pluginterfaces/base/ipluginbase.h"

// JUCE for WAV loading
#include <JuceHeader.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// ============================================================================
// Host audio data
// ============================================================================

struct DriverAudioData
{
    std::vector<std::vector<float>> channels; // [ch][sample]
    int    numChannels { 0 };
    int    numSamples  { 0 };
    double sampleRate  { 44100.0 };
};

// ============================================================================
// Host interface implementations
// ============================================================================

struct AudioAccessController final : ARA::Host::AudioAccessControllerInterface
{
    explicit AudioAccessController (const DriverAudioData& d) : data (d) {}

    ARA::ARAAudioReaderHostRef createAudioReaderForSource (
        ARA::ARAAudioSourceHostRef, bool) noexcept override
    {
        // One source, one reader — return a non-null sentinel token.
        return reinterpret_cast<ARA::ARAAudioReaderHostRef> (1);
    }

    bool readAudioSamples (ARA::ARAAudioReaderHostRef,
                           ARA::ARASamplePosition pos,
                           ARA::ARASampleCount    count,
                           void* const            bufs[]) noexcept override
    {
        for (int ch = 0; ch < data.numChannels; ++ch)
        {
            auto* dst = static_cast<float*> (bufs[ch]);
            for (ARA::ARASampleCount s = 0; s < count; ++s)
            {
                ARA::ARASamplePosition idx = pos + s;
                dst[s] = (idx >= 0 && static_cast<size_t> (idx) < data.channels[ch].size())
                             ? data.channels[ch][static_cast<size_t> (idx)]
                             : 0.0f;
            }
        }
        return true;
    }

    void destroyAudioReader (ARA::ARAAudioReaderHostRef) noexcept override {}

private:
    const DriverAudioData& data;
};

struct ArchivingController final : ARA::Host::ArchivingControllerInterface
{
    ARA::ARASize getArchiveSize (ARA::ARAArchiveReaderHostRef) noexcept override { return 0; }
    bool readBytesFromArchive  (ARA::ARAArchiveReaderHostRef, ARA::ARASize, ARA::ARASize, ARA::ARAByte*) noexcept override { return false; }
    bool writeBytesToArchive   (ARA::ARAArchiveWriterHostRef, ARA::ARASize, ARA::ARASize, const ARA::ARAByte*) noexcept override { return false; }
    void notifyDocumentArchivingProgress   (float) noexcept override {}
    void notifyDocumentUnarchivingProgress (float) noexcept override {}
    ARA::ARAPersistentID getDocumentArchiveID (ARA::ARAArchiveReaderHostRef) noexcept override { return nullptr; }
};

struct ModelUpdateController final : ARA::Host::ModelUpdateControllerInterface
{
    void notifyAudioSourceAnalysisProgress (ARA::ARAAudioSourceHostRef,
                                            ARA::ARAAnalysisProgressState state,
                                            float val) noexcept override
    {
        std::cout << "  analysisProgress state=" << state << " val=" << val << "\n";
        std::cout.flush();
        if (state == ARA::kARAAnalysisProgressCompleted)
        {
            { std::lock_guard<std::mutex> lg (mtx); done = true; }
            cv.notify_all();
        }
    }

    void notifyAudioSourceContentChanged (ARA::ARAAudioSourceHostRef, const ARA::ARAContentTimeRange*, ARA::ContentUpdateScopes) noexcept override {}
    void notifyAudioModificationContentChanged (ARA::ARAAudioModificationHostRef, const ARA::ARAContentTimeRange*, ARA::ContentUpdateScopes) noexcept override {}
    void notifyPlaybackRegionContentChanged (ARA::ARAPlaybackRegionHostRef, const ARA::ARAContentTimeRange*, ARA::ContentUpdateScopes) noexcept override {}
    void notifyDocumentDataChanged() noexcept override {}
    void notifyRegionSequenceDataChanged (ARA::ARARegionSequenceHostRef) noexcept override {}

    bool isDone() const { std::lock_guard<std::mutex> lg (mtx); return done; }

    bool wait (int timeoutMs = 180000)
    {
        std::unique_lock<std::mutex> lk (mtx);
        return cv.wait_for (lk, std::chrono::milliseconds (timeoutMs),
                            [this] { return done; });
    }

private:
    bool                    done { false };
    mutable std::mutex      mtx;
    std::condition_variable cv;
};

// ============================================================================
// WAV loading
// ============================================================================

static bool loadWav (const std::string& path, DriverAudioData& out)
{
    juce::File f (path);
    if (!f.existsAsFile())
        return false;

    juce::AudioFormatManager afm;
    afm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rdr (afm.createReaderFor (f));
    if (!rdr) return false;

    const int   nch  = static_cast<int>  (rdr->numChannels);
    const int   nsmp = static_cast<int>  (rdr->lengthInSamples);
    const double sr   = rdr->sampleRate;

    juce::AudioBuffer<float> buf (nch, nsmp);
    rdr->read (&buf, 0, nsmp, 0, true, true);

    out.numChannels = nch;
    out.numSamples  = nsmp;
    out.sampleRate  = sr;
    out.channels.resize (nch);
    for (int ch = 0; ch < nch; ++ch)
        out.channels[ch].assign (buf.getReadPointer (ch),
                                  buf.getReadPointer (ch) + nsmp);
    return true;
}

// ============================================================================
// DLL loading (Windows only)
// ============================================================================

#ifdef _WIN32

using GetPluginFactoryFn = Steinberg::IPluginFactory* (PLUGIN_API*)();

static Steinberg::IPluginFactory* loadAndGetFactory (const char* dllPath)
{
    // LOAD_WITH_ALTERED_SEARCH_PATH ensures sibling DLLs (ggml*.dll, whisper.dll,
    // onnxruntime.dll) are found relative to the DLL's own directory.
    HMODULE h = LoadLibraryExA (dllPath, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h)
    {
        std::cerr << "LoadLibraryEx failed for " << dllPath
                  << " (error 0x" << std::hex << GetLastError() << std::dec << ")\n";
        return nullptr;
    }

    auto fn = reinterpret_cast<GetPluginFactoryFn> (
        GetProcAddress (h, "GetPluginFactory"));
    if (!fn)
    {
        std::cerr << "GetProcAddress(GetPluginFactory) failed\n";
        FreeLibrary (h);
        return nullptr;
    }

    Steinberg::IPluginFactory* factory = fn();
    if (!factory)
    {
        std::cerr << "GetPluginFactory() returned null\n";
        FreeLibrary (h);
        return nullptr;
    }

    return factory; // caller owns factory ref; DLL remains loaded for process lifetime
}

#endif // _WIN32

// ============================================================================
// ARA factory class lookup: category == kARAMainFactoryClass
// ============================================================================

static bool findARAClass (Steinberg::IPluginFactory* factory,
                           Steinberg::TUID            outCid)
{
    using namespace Steinberg;

    IPluginFactory2* f2 = nullptr;
    if (factory->queryInterface (IPluginFactory2_iid, reinterpret_cast<void**> (&f2)) == kResultOk
        && f2 != nullptr)
    {
        const int32 n = factory->countClasses();
        for (int32 i = 0; i < n; ++i)
        {
            PClassInfo2 info {};
            if (f2->getClassInfo2 (i, &info) == kResultOk
                && std::strcmp (info.category, kARAMainFactoryClass) == 0)
            {
                std::memcpy (outCid, info.cid, sizeof (TUID));
                f2->release();
                return true;
            }
        }
        f2->release();
    }

    // IPluginFactory1 fallback
    const int32 n = factory->countClasses();
    for (int32 i = 0; i < n; ++i)
    {
        PClassInfo info {};
        if (factory->getClassInfo (i, &info) == kResultOk
            && std::strcmp (info.category, kARAMainFactoryClass) == 0)
        {
            std::memcpy (outCid, info.cid, sizeof (TUID));
            return true;
        }
    }
    return false;
}

// ============================================================================
// main
// ============================================================================

int main (int argc, char* argv[])
{
    std::cout << "=== ARA Host Driver ===\n";

    // ---- 0. Resolve audio path ----
    std::string wavPath;
    if (argc >= 2)
        wavPath = argv[1];
    else
    {
#ifdef TEST_DATA_DIR
        wavPath = std::string (TEST_DATA_DIR) + "/integration_audio.wav";
#else
        wavPath = "integration_audio.wav";
#endif
    }

    // ---- 1. Load audio ----
    DriverAudioData audio;
    if (!loadWav (wavPath, audio))
    {
        std::cerr << "Cannot load WAV: " << wavPath << "\n";
        return 1;
    }
    std::cout << "Audio: " << audio.numChannels << "ch  "
              << audio.numSamples << " samples  "
              << audio.sampleRate << " Hz  ("
              << (audio.numSamples / audio.sampleRate) << "s)\n";

    // ---- 2. Resolve VST3 DLL path ----
#ifndef NN_VST3_DLL_DIR
  #error "NN_VST3_DLL_DIR not set — add -DNN_VST3_DLL_DIR=<path> to cmake."
#endif
    const std::string dllPath = std::string (NN_VST3_DLL_DIR) + "/NeuralNote.vst3";
    std::cout << "Loading: " << dllPath << "\n";

#ifdef _WIN32
    Steinberg::IPluginFactory* pluginFactory = loadAndGetFactory (dllPath.c_str());
    if (!pluginFactory) return 1;
#else
    std::cerr << "ara_host_driver: Windows only\n";
    return 1;
#endif

    std::cout << "IPluginFactory obtained (" << pluginFactory->countClasses() << " classes)\n";

    // ---- 3. Find ARA factory class ----
    Steinberg::TUID araCid {};
    if (!findARAClass (pluginFactory, araCid))
    {
        std::cerr << "No '" << kARAMainFactoryClass << "' class found\n";
        pluginFactory->release();
        return 1;
    }
    std::cout << "ARA factory class found\n";

    // ---- 4. Create IMainFactory instance ----
    ARA::IMainFactory* mainFactory = nullptr;
    Steinberg::tresult res = pluginFactory->createInstance (
        reinterpret_cast<Steinberg::FIDString> (araCid),
        reinterpret_cast<Steinberg::FIDString> (ARA::IMainFactory_iid),
        reinterpret_cast<void**> (&mainFactory));

    if (res != Steinberg::kResultOk || !mainFactory)
    {
        std::cerr << "createInstance(IMainFactory) failed (res=" << res << ")\n";
        pluginFactory->release();
        return 1;
    }
    std::cout << "IMainFactory obtained\n";

    // ---- 5. Get ARAFactory ----
    const ARA::ARAFactory* araFactory = mainFactory->getFactory();
    if (!araFactory)
    {
        std::cerr << "getFactory() returned null\n";
        mainFactory->release();
        pluginFactory->release();
        return 1;
    }
    std::cout << "ARAFactory: " << araFactory->plugInName
              << "  v" << araFactory->version
              << "  API " << araFactory->lowestSupportedApiGeneration
              << ".." << araFactory->highestSupportedApiGeneration << "\n";
    std::cout << "  analyzeableContentTypesCount=" << araFactory->analyzeableContentTypesCount << "  [";
    for (ARA::ARASize i = 0; i < araFactory->analyzeableContentTypesCount; ++i)
        std::cout << araFactory->analyzeableContentTypes[i] << (i + 1 < araFactory->analyzeableContentTypesCount ? "," : "");
    std::cout << "]\n";

    // ---- 6. Initialize ARA ----
    ARA::ARAInterfaceConfiguration cfg {};
    cfg.structSize           = ARA::kARAInterfaceConfigurationMinSize;
    cfg.desiredApiGeneration = ARA::kARAAPIGeneration_2_0_Final;
    cfg.assertFunctionAddress = nullptr;
    araFactory->initializeARAWithConfiguration (&cfg);
    std::cout << "ARA initialized\n";

    // ---- 7. Host interface instances ----
    AudioAccessController  audioCtrl (audio);
    ArchivingController    archCtrl;
    ModelUpdateController  modelCtrl;

    ARA::Host::DocumentControllerHostInstance hostInstance (
        &audioCtrl, &archCtrl, nullptr, &modelCtrl, nullptr);

    // ---- 8. Create document controller ----
    ARA::Host::Properties<&ARA::ARADocumentProperties::name> docProps {};
    docProps.name = "ARAHostDriverDoc";

    const ARA::ARADocumentControllerInstance* dcInst =
        araFactory->createDocumentControllerWithDocument (&hostInstance, &docProps);
    if (!dcInst)
    {
        std::cerr << "createDocumentControllerWithDocument returned null\n";
        araFactory->uninitializeARA();
        mainFactory->release();
        pluginFactory->release();
        return 1;
    }

    ARA::Host::DocumentController dc (dcInst);
    std::cout << "DocumentController created\n";

    // ---- 9. Build model ----
    dc.beginEditing();

    // Musical context (required; content not needed for analysis)
    ARA::Host::Properties<&ARA::ARAMusicalContextProperties::orderIndex> mcProps {};
    mcProps.name       = "DriverContext";
    mcProps.orderIndex = 0;
    ARA::ARAMusicalContextRef mcRef =
        dc.createMusicalContext (reinterpret_cast<ARA::ARAMusicalContextHostRef> (1), &mcProps);

    // Audio source
    ARA::Host::Properties<&ARA::ARAAudioSourceProperties::merits64BitSamples> asProps {};
    asProps.name               = "DriverSource";
    asProps.persistentID       = "driver-source-001";
    asProps.sampleCount        = static_cast<ARA::ARASampleCount>  (audio.numSamples);
    asProps.sampleRate         = audio.sampleRate;
    asProps.channelCount       = static_cast<ARA::ARAChannelCount> (audio.numChannels);
    asProps.merits64BitSamples = ARA::kARAFalse;
    ARA::ARAAudioSourceRef asRef =
        dc.createAudioSource (reinterpret_cast<ARA::ARAAudioSourceHostRef> (&audio), &asProps);

    dc.endEditing();
    std::cout << "Document model created\n";

    // ---- 10. Enable sample access ----
    dc.enableAudioSourceSamplesAccess (asRef, true);

    // ---- 11. Request analysis ----
    const ARA::ARAContentType ctypes[] = { ARA::kARAContentTypeNotes };
    std::cout << "Requesting content analysis...\n";
    dc.requestAudioSourceContentAnalysis (asRef, 1, ctypes);

    // ---- 12. Wait, calling notifyModelUpdates periodically so the plugin can
    //          flush its progress callbacks to the host (ARA requires the host
    //          to drive notification delivery).
    std::cout << "Waiting for analysis (up to 10 min)...\n";
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes (10);
        while (!modelCtrl.isDone())
        {
            dc.notifyModelUpdates();
            if (modelCtrl.isDone())
                break;
            if (std::chrono::steady_clock::now() >= deadline)
            {
                std::cerr << "WARNING: analysis timed out — results may be incomplete\n";
                break;
            }
            std::this_thread::sleep_for (std::chrono::milliseconds (100));
        }
    }
    dc.notifyModelUpdates();

    // ---- 13. Read results ----
    const bool avail = dc.isAudioSourceContentAvailable (asRef, ARA::kARAContentTypeNotes);
    std::cout << "Content available: " << (avail ? "yes" : "no") << "\n";

    int noteCount = 0;
    if (avail)
    {
        ARA::ARAContentReaderRef rdr =
            dc.createAudioSourceContentReader (asRef, ARA::kARAContentTypeNotes, nullptr);
        if (rdr)
        {
            const ARA::ARAInt32 n = dc.getContentReaderEventCount (rdr);
            std::cout << "Notes: " << n << "\n";
            noteCount = static_cast<int> (n);

            const int printMax = std::min (static_cast<int> (n), 10);
            for (int i = 0; i < printMax; ++i)
            {
                const auto* note = static_cast<const ARA::ARAContentNote*> (
                    dc.getContentReaderDataForEvent (rdr, i));
                if (note)
                    std::cout << "  [" << i << "] pitch=" << note->pitchNumber
                              << "  freq=" << note->frequency << " Hz"
                              << "  start=" << note->startPosition << " QN"
                              << "  dur=" << note->noteDuration << " QN"
                              << "  vol=" << note->volume << "\n";
            }
            if (n > printMax)
                std::cout << "  ... (" << (n - printMax) << " more)\n";

            dc.destroyContentReader (rdr);
        }
    }

    // ---- 14. Cleanup ----
    dc.enableAudioSourceSamplesAccess (asRef, false);

    dc.beginEditing();
    dc.destroyAudioSource   (asRef);
    dc.destroyMusicalContext (mcRef);
    dc.endEditing();

    dc.destroyDocumentController();
    araFactory->uninitializeARA();
    mainFactory->release();
    pluginFactory->release();

    // ---- 15. Result ----
    std::cout << "\nara_host_driver " << (noteCount > 0 ? "PASS" : "FAIL")
              << " (" << noteCount << " notes)\n";
    return noteCount > 0 ? 0 : 1;
}
