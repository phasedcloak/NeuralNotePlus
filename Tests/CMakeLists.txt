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
        juce_recommended_lto_flags)
#juce_recommended_warning_flags

target_compile_definitions(${PROJECT_NAME}
        PRIVATE
        TEST_DATA_DIR="${CMAKE_CURRENT_LIST_DIR}/test_data"
        USE_TEST_NOTE_FRAME_TO_TIME=1
)

# Register with CTest so `ctest --output-on-failure` runs the suite.
add_test(NAME UnitTests COMMAND ${PROJECT_NAME})
