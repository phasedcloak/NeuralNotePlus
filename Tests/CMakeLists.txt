project(UnitTests VERSION 1.0)

juce_add_console_app(${PROJECT_NAME} PRODUCT_NAME "Unit Tests")

juce_generate_juce_header(${PROJECT_NAME})

file(GLOB_RECURSE SOURCES_TESTS ${CMAKE_CURRENT_LIST_DIR}/../Lib/*.cpp)
file(GLOB_RECURSE HEADERS_TESTS ${CMAKE_CURRENT_LIST_DIR}/../Lib/*.h)

# PR4: tests for the lyric / MIDI export paths need MidiFileWriter.cpp and
# LyricTranscriber.cpp compiled into the test binary.
# PR8: DawMidiOut.cpp needed for midi_output_stream_test.
set(NN_SOURCES_FOR_TESTS
    ${CMAKE_CURRENT_LIST_DIR}/../NeuralNote/Source/MidiFile/MidiFileWriter.cpp
    ${CMAKE_CURRENT_LIST_DIR}/../NeuralNote/Source/LyricTranscriber.cpp
    ${CMAKE_CURRENT_LIST_DIR}/../NeuralNote/Source/DawMidiOut.cpp
)

target_sources(${PROJECT_NAME} PRIVATE
    Tests.cpp
    ${SOURCES_TESTS}
    ${HEADERS_TESTS}
    ${NN_SOURCES_FOR_TESTS}
)

# PR4 §6.3 fix: previous path ../ThirdParty/ONNXRuntime/${ONNXRUNTIME_DIRNAME}
# referenced an undefined variable and the wrong-cased directory.
target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/../ThirdParty/onnxruntime/include
    ${CMAKE_CURRENT_LIST_DIR}/../ThirdParty/minimp3
    ${CMAKE_CURRENT_LIST_DIR}/../ThirdParty/whisper.cpp/include
    ${CMAKE_CURRENT_LIST_DIR}/../ThirdParty/whisper.cpp/ggml/include
    ${CMAKE_CURRENT_LIST_DIR}/../NeuralNote/Source
    ${CMAKE_CURRENT_LIST_DIR}/../NeuralNote/Source/MidiFile
)

file(GLOB_RECURSE lib_sources LIST_DIRECTORIES true ${CMAKE_CURRENT_LIST_DIR}/../Lib/*)

foreach (dir ${lib_sources})
    IF (IS_DIRECTORY ${dir})
        target_include_directories(${PROJECT_NAME} PRIVATE ${dir})
    ELSE ()
        CONTINUE()
    ENDIF ()
endforeach ()

target_compile_definitions(${PROJECT_NAME} PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0)

target_link_libraries(${PROJECT_NAME} PRIVATE
        juce::juce_audio_utils
        juce::juce_dsp
        onnxruntime
        whisper
        BasicPitchCNN
        bin_data
        PUBLIC
        juce_recommended_config_flags
        $<$<BOOL:${LTO}>:juce_recommended_lto_flags>)
#juce_recommended_warning_flags

target_compile_definitions(${PROJECT_NAME}
        PRIVATE
        TEST_DATA_DIR="${CMAKE_CURRENT_LIST_DIR}/test_data"
        USE_TEST_NOTE_FRAME_TO_TIME=1
        NEURALNOTE_ASSETS_DIR="${CMAKE_CURRENT_LIST_DIR}/../NeuralNote/Assets"
)

# Register with CTest so `ctest --output-on-failure` runs the suite.
add_test(NAME UnitTests COMMAND ${PROJECT_NAME})

# ---- E2E Driver: full WAV-in → MIDI-out pipeline test (macOS/Linux) ----
if (NOT WIN32)
    juce_add_console_app(E2EDriver PRODUCT_NAME "E2E Driver")
    juce_generate_juce_header(E2EDriver)

    file(GLOB_RECURSE E2E_LIB_SOURCES ${CMAKE_CURRENT_LIST_DIR}/../Lib/*.cpp)

    target_sources(E2EDriver PRIVATE
        e2e_driver.cpp
        ${E2E_LIB_SOURCES}
        ${CMAKE_CURRENT_LIST_DIR}/../NeuralNote/Source/MidiFile/MidiFileWriter.cpp
        ${CMAKE_CURRENT_LIST_DIR}/../NeuralNote/Source/LyricTranscriber.cpp
    )

    target_include_directories(E2EDriver PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/../ThirdParty/onnxruntime/include
        ${CMAKE_CURRENT_LIST_DIR}/../ThirdParty/minimp3
        ${CMAKE_CURRENT_LIST_DIR}/../ThirdParty/whisper.cpp/include
        ${CMAKE_CURRENT_LIST_DIR}/../ThirdParty/whisper.cpp/ggml/include
        ${CMAKE_CURRENT_LIST_DIR}/../NeuralNote/Source
        ${CMAKE_CURRENT_LIST_DIR}/../NeuralNote/Source/MidiFile
        ${CMAKE_CURRENT_LIST_DIR}/../Lib/DSP
        ${CMAKE_CURRENT_LIST_DIR}/../Lib/Model
        ${CMAKE_CURRENT_LIST_DIR}/../Lib/Utils
        ${CMAKE_CURRENT_LIST_DIR}/../Lib/MidiPostProcessing
    )

    target_compile_definitions(E2EDriver PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        USE_TEST_NOTE_FRAME_TO_TIME=0
        NEURALNOTE_ASSETS_DIR="${CMAKE_CURRENT_LIST_DIR}/../NeuralNote/Assets"
    )

    target_link_libraries(E2EDriver PRIVATE
        juce::juce_audio_utils
        juce::juce_dsp
        onnxruntime
        whisper
        BasicPitchCNN
        bin_data
        PUBLIC
        juce_recommended_config_flags
        $<$<BOOL:${LTO}>:juce_recommended_lto_flags>)
endif()

# ---- ARA Host Driver: true ARA protocol test (loads built VST3 DLL) ----
# Only built when the ARA SDK is present.  The DLL must already be compiled
# (cmake --build .. --target NeuralNote_VST3) before running this target.
if (NN_HAS_ARA_SDK)
    set(ARA_SDK_PATH "${CMAKE_CURRENT_LIST_DIR}/../ThirdParty/ARA_SDK")
    set(VST3_SDK_PATH
        "${CMAKE_CURRENT_LIST_DIR}/../ThirdParty/JUCE/modules/juce_audio_processors/format_types/VST3_SDK")

    juce_add_console_app(ARAHostDriver PRODUCT_NAME "ARA Host Driver")
    juce_generate_juce_header(ARAHostDriver)

    target_sources(ARAHostDriver PRIVATE
        ara_host_driver.cpp
        "${ARA_SDK_PATH}/ARA_Library/Dispatch/ARAHostDispatch.cpp"
    )

    target_include_directories(ARAHostDriver PRIVATE
        "${ARA_SDK_PATH}"
        "${VST3_SDK_PATH}"
    )

    # DLL directory baked in; must point to the x86_64-win sub-folder of the VST3 bundle.
    set(NN_VST3_DLL_DIR
        "${CMAKE_BINARY_DIR}/NeuralNote_artefacts/Release/VST3/NeuralNote.vst3/Contents/x86_64-win"
        CACHE PATH "Directory containing NeuralNote.vst3 DLL and sibling DLLs")

    target_compile_definitions(ARAHostDriver PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        TEST_DATA_DIR="${CMAKE_CURRENT_LIST_DIR}/test_data"
        NN_VST3_DLL_DIR="${NN_VST3_DLL_DIR}"
    )

    target_link_libraries(ARAHostDriver PRIVATE
        juce::juce_audio_utils
        PUBLIC
        juce_recommended_config_flags
        $<$<BOOL:${LTO}>:juce_recommended_lto_flags>
    )

    add_test(NAME ARAHostDriver
        COMMAND ARAHostDriver
        WORKING_DIRECTORY "${NN_VST3_DLL_DIR}")
endif()
