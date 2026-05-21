cmake_minimum_required(VERSION 3.16)
project(NeuralNotePlugin VERSION 1.1.0)

# C++ settings
set(CMAKE_CXX_STANDARD 17)
enable_language(CXX)

# Compile commands, useful for some IDEs like VS-Code
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)
set(CMAKE_POSITION_INDEPENDENT_CODE TRUE)

# Minimum MacOS target, set globally
set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "Minimum OS X deployment version" FORCE)

option(UniversalBinary "Build universal binary for mac" OFF)
option(RTNeural_Release "When CMAKE_BUILD_TYPE=Debug, overwrite it to Release for RTNeural only" OFF)
option(LTO "Enable Link Time Optimization" ON)

# PR4 §6.3: default unit tests ON for Debug, OFF otherwise. Override with
# -DBUILD_UNIT_TESTS=ON/OFF from the CLI.
if (CMAKE_BUILD_TYPE STREQUAL "Debug")
    option(BUILD_UNIT_TESTS "Build unit tests" ON)
else ()
    option(BUILD_UNIT_TESTS "Build unit tests" OFF)
endif ()

if (BUILD_UNIT_TESTS)
    enable_testing()
endif ()

if (UniversalBinary)
    set(CMAKE_OSX_ARCHITECTURES "x86_64;arm64" CACHE INTERNAL "")
    message(STATUS "Building Universal Binary")
endif ()

# static linking in Windows
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_subdirectory(ThirdParty/JUCE)
add_subdirectory(ThirdParty/RTNeural)
# Force static build for whisper/ggml: avoids multiple-/MT-CRT-instance crash
# when the DLLs are loaded into a process that already has its own static CRT.
set(BUILD_SHARED_LIBS OFF)
add_subdirectory(ThirdParty/whisper.cpp)
unset(BUILD_SHARED_LIBS)

# ARA SDK — optional. Set path so JUCE can enable ARA features.
# Run setup_dependencies.ps1 (or git submodule update --init ThirdParty/ARA_SDK)
# to populate the directory before configuring with ARA enabled.
set(ARA_SDK_PATH "${CMAKE_CURRENT_LIST_DIR}/ThirdParty/ARA_SDK")
if (EXISTS "${ARA_SDK_PATH}/ARA_Library")
    juce_set_ara_sdk_path("${ARA_SDK_PATH}")
    set(NN_HAS_ARA_SDK ON)
    message(STATUS "ARA SDK found at ${ARA_SDK_PATH} — ARA support enabled")
else ()
    set(NN_HAS_ARA_SDK OFF)
    message(WARNING "ARA SDK not found at ${ARA_SDK_PATH}. "
                    "ARA features disabled. Run setup_dependencies.ps1 or:\n"
                    "  git submodule update --init ThirdParty/ARA_SDK")
endif ()
# add_subdirectory(ThirdParty/onnxruntime)

set(BaseTargetName NeuralNote)

# Set COPY_PLUGIN_AFTER_BUILD to TRUE on Mac and to FALSE on Windows due to permission issues
if (APPLE)
    set(COPY_PLUGIN_AFTER_BUILD TRUE)
else ()
    set(COPY_PLUGIN_AFTER_BUILD FALSE)
endif ()

# Build VST3 helper tool
if(NOT TARGET juce_vst3_helper)
    _juce_add_vst3_manifest_helper_target()
endif()

juce_add_plugin("${BaseTargetName}"
        # VERSION ...                               # Set this if the plugin version is different to the project version
        ICON_BIG "${CMAKE_CURRENT_LIST_DIR}/NeuralNote/Assets/logo.png"
        ICON_SMALL "${CMAKE_CURRENT_LIST_DIR}/NeuralNote/Assets/logo.png"
        COMPANY_NAME "Dr. Audio"
        BUNDLE_ID "com.draudio.neuralnote"
        IS_SYNTH FALSE
        NEEDS_MIDI_INPUT FALSE
        NEEDS_MIDI_OUTPUT TRUE
        IS_MIDI_EFFECT FALSE
        EDITOR_WANTS_KEYBOARD_FOCUS FALSE
        COPY_PLUGIN_AFTER_BUILD ${COPY_PLUGIN_AFTER_BUILD}
        MICROPHONE_PERMISSION_ENABLED TRUE
        MICROPHONE_PERMISSION_TEXT "Need access to Microphone"
        HARDENED_RUNTIME_ENABLED TRUE
        PLUGIN_MANUFACTURER_CODE DrAu
        PLUGIN_CODE NRNT
        FORMATS AU VST3 Standalone
        PRODUCT_NAME "NeuralNote"
        SHARED_CODE TRUE
        # ARA support — only enabled when the ARA SDK is present.
        IS_ARA_EFFECT ${NN_HAS_ARA_SDK}
        ARA_FACTORY_ID "\"com.draudio.neuralnote.factory\""
        ARA_DOCUMENT_ARCHIVE_ID "\"com.draudio.neuralnote.document\""
        ARA_ANALYSIS_TYPES kARAContentTypeNotes)

# Add stack protection and increase stack size
if(MSVC)
    target_compile_options(${BaseTargetName} PRIVATE 
        /GS     # Buffer Security Check
    )
endif()

if(WIN32)
    set_target_properties(${BaseTargetName}_Standalone PROPERTIES
        LINK_FLAGS "/STACK:10000000"
    )
endif()

juce_generate_juce_header(${BaseTargetName})

# Source files
file(GLOB_RECURSE SOURCES_PLUGIN ${CMAKE_CURRENT_LIST_DIR}/NeuralNote/*.cpp ${CMAKE_CURRENT_LIST_DIR}/Lib/*.cpp)
list(REMOVE_ITEM SOURCES_PLUGIN ${CMAKE_CURRENT_LIST_DIR}/Lib/Model/BasicPitchCNN.cpp)
file(GLOB_RECURSE HEADERS_PLUGIN ${CMAKE_CURRENT_LIST_DIR}/NeuralNote/*.h ${CMAKE_CURRENT_LIST_DIR}/Lib/*.h)
list(REMOVE_ITEM HEADERS_PLUGIN ${CMAKE_CURRENT_LIST_DIR}/Lib/Model/BasicPitchCNN.h)

target_sources(${BaseTargetName} PRIVATE ${SOURCES_PLUGIN} ${HEADERS_PLUGIN})

file(GLOB_RECURSE lib_dirs LIST_DIRECTORIES true ${CMAKE_CURRENT_LIST_DIR}/Lib/*)

foreach (dir ${lib_dirs})
    IF (IS_DIRECTORY ${dir})
        target_include_directories(${BaseTargetName} PRIVATE ${dir})
    ELSE ()
        CONTINUE()
    ENDIF ()
endforeach ()

file(GLOB_RECURSE source_dirs LIST_DIRECTORIES true ${CMAKE_CURRENT_LIST_DIR}/NeuralNote/*)

foreach (dir ${source_dirs})
    IF (IS_DIRECTORY ${dir})
        target_include_directories(${BaseTargetName} PRIVATE ${dir})
    ELSE ()
        CONTINUE()
    ENDIF ()
endforeach ()

# Binary data
file(GLOB RESOURCES_FILES ${CMAKE_CURRENT_LIST_DIR}/Lib/ModelData/*.json
        ${CMAKE_CURRENT_LIST_DIR}/Lib/ModelData/*.ort
        ${CMAKE_CURRENT_LIST_DIR}/NeuralNote/Assets/*.ttf
        ${CMAKE_CURRENT_LIST_DIR}/NeuralNote/Assets/*.png
        ${CMAKE_CURRENT_LIST_DIR}/NeuralNote/Assets/*.svg)

juce_add_binary_data(bin_data SOURCES ${RESOURCES_FILES})

# PR5 §3.1: embed whisper model so LyricTranscriber can init from memory
# instead of disk. Kept in a separate target to avoid bloating BasicPitchCNN
# (which only needs UI resources). Uses a dedicated namespace to avoid the
# default BinaryData:: name colliding with bin_data.
# ggml-large-v3-turbo.bin is ~1.6 GB — too large to embed at compile time.
# Always load from disk at runtime; post-build steps copy it alongside the plugin.
set(WHISPER_MODEL_FILE "${CMAKE_CURRENT_LIST_DIR}/NeuralNote/Assets/models/ggml-large-v3-turbo.bin")
set(NN_HAS_EMBEDDED_WHISPER_MODEL OFF)
set(NN_EMBED_WHISPER OFF CACHE BOOL "Embed whisper model (disabled: model is too large)" FORCE)
if (EXISTS "${WHISPER_MODEL_FILE}")
    message(STATUS "Whisper model found at ${WHISPER_MODEL_FILE} — will be copied to plugin outputs at build time")
else ()
    message(WARNING "ggml-large-v3-turbo.bin not found at ${WHISPER_MODEL_FILE}. "
                    "Run: ThirdParty/whisper.cpp/models/download-ggml-model.sh large-v3-turbo NeuralNote/Assets/models/")
endif ()

add_library(BasicPitchCNN STATIC ${CMAKE_CURRENT_LIST_DIR}/Lib/Model/BasicPitchCNN.cpp)
target_include_directories(BasicPitchCNN PRIVATE ${CMAKE_CURRENT_LIST_DIR}/ThirdParty/RTNeural)
if ((CMAKE_BUILD_TYPE STREQUAL "Debug") AND RTNeural_Release)
    if (MSVC)
        target_compile_options(BasicPitchCNN PUBLIC /O2) # or maybe /Ox
    else () # clang or gcc
        target_compile_options(BasicPitchCNN PUBLIC -O3) # or maybe -Ofast
    endif ()
endif ()
target_link_libraries(BasicPitchCNN PUBLIC RTNeural bin_data)

# ONNX Runtime configuration
set(ONNXRUNTIME_ROOT "${CMAKE_CURRENT_LIST_DIR}/ThirdParty/onnxruntime")
set(ONNXRUNTIME_INCLUDE_DIR "${ONNXRUNTIME_ROOT}/include")
set(ONNXRUNTIME_LIB_DIR "${ONNXRUNTIME_ROOT}/lib")

# Add ONNX Runtime include directories
target_include_directories(${BaseTargetName} PRIVATE ${ONNXRUNTIME_INCLUDE_DIR})

# Configure ONNX Runtime libraries
if (APPLE)
    add_library(onnxruntime STATIC IMPORTED)
    set_target_properties(onnxruntime PROPERTIES
        IMPORTED_LOCATION "${ONNXRUNTIME_LIB_DIR}/libonnxruntime.a"
        INTERFACE_INCLUDE_DIRECTORIES "${ONNXRUNTIME_INCLUDE_DIR}"
    )
else ()
    add_library(onnxruntime SHARED IMPORTED)
    set_target_properties(onnxruntime PROPERTIES
        IMPORTED_LOCATION "${ONNXRUNTIME_LIB_DIR}/onnxruntime.dll"
        IMPORTED_IMPLIB "${ONNXRUNTIME_LIB_DIR}/onnxruntime.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${ONNXRUNTIME_INCLUDE_DIR}"
    )
endif ()

# Whisper configuration
set(WHISPER_ROOT "${CMAKE_CURRENT_LIST_DIR}/ThirdParty/whisper.cpp")
set(WHISPER_INCLUDE_DIR "${WHISPER_ROOT}/include")

# Add Whisper include directories
target_include_directories(${BaseTargetName} PRIVATE ${WHISPER_INCLUDE_DIR})

# Link against the whisper target created by the subdirectory
target_link_libraries(${BaseTargetName} PRIVATE whisper)

if (NN_HAS_EMBEDDED_WHISPER_MODEL)
    target_link_libraries(${BaseTargetName} PRIVATE whisper_bin_data)
    target_compile_definitions(${BaseTargetName} PRIVATE NN_WHISPER_MODEL_EMBEDDED=1)
else ()
    target_compile_definitions(${BaseTargetName} PRIVATE NN_WHISPER_MODEL_EMBEDDED=0)
endif ()

target_compile_definitions(${BaseTargetName}
        PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(${BaseTargetName}
        PRIVATE
        juce::juce_audio_utils
        juce::juce_dsp
        BasicPitchCNN
        onnxruntime
        bin_data
        PUBLIC
        juce_recommended_config_flags)

if (${LTO})
    target_link_libraries(${BaseTargetName} PUBLIC juce_recommended_lto_flags)
    message(STATUS "Link Time Optimization (LTO) enabled")
endif ()

if (BUILD_UNIT_TESTS)
    add_subdirectory(Tests)
endif ()

target_compile_definitions(${BaseTargetName}
        PRIVATE
        SAVE_DOWNSAMPLED_AUDIO=0
        USE_TEST_NOTE_FRAME_TO_TIME=0
)

if (WIN32)
    target_compile_definitions(${BaseTargetName} PUBLIC JUCE_ASIO=1)
    target_include_directories(${BaseTargetName} PRIVATE ThirdParty/ASIO/common)
endif ()

# Copy model files to output directory
add_custom_command(TARGET ${BaseTargetName} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_CURRENT_LIST_DIR}/Lib/ModelData
    $<TARGET_FILE_DIR:${BaseTargetName}>/models
)

# Symlink whisper model alongside plugin (loaded from disk at runtime).
# Symlinking avoids copying 1.6 GB on every build.
if (EXISTS "${WHISPER_MODEL_FILE}" AND APPLE)
    add_custom_command(TARGET ${BaseTargetName} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E create_symlink
            "${WHISPER_MODEL_FILE}"
            $<TARGET_FILE_DIR:${BaseTargetName}>/models/ggml-large-v3-turbo.bin
    )
elseif (EXISTS "${WHISPER_MODEL_FILE}")
    add_custom_command(TARGET ${BaseTargetName} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${WHISPER_MODEL_FILE}"
            $<TARGET_FILE_DIR:${BaseTargetName}>/models/ggml-large-v3-turbo.bin
    )
endif ()

# Copy dependencies to Standalone directory
if(WIN32)
    add_custom_command(TARGET ${BaseTargetName}_Standalone POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:whisper>
            $<TARGET_FILE:ggml>
            $<TARGET_FILE:ggml-base>
            $<TARGET_FILE:ggml-cpu>
            $<TARGET_FILE:onnxruntime>
            $<TARGET_FILE_DIR:${BaseTargetName}_Standalone>
    )
endif()

# Copy dependencies to VST3 bundle
if(WIN32)
    add_custom_command(TARGET ${BaseTargetName}_VST3 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:${BaseTargetName}_VST3>/Contents/x86_64-win
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:whisper>
            $<TARGET_FILE:ggml>
            $<TARGET_FILE:ggml-base>
            $<TARGET_FILE:ggml-cpu>
            $<TARGET_FILE:onnxruntime>
            $<TARGET_FILE_DIR:${BaseTargetName}_VST3>/Contents/x86_64-win
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:${BaseTargetName}_VST3>
            $<TARGET_FILE_DIR:${BaseTargetName}_VST3>/Contents/x86_64-win
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_LIST_DIR}/Lib/ModelData/features_model.onnx
            $<TARGET_FILE_DIR:${BaseTargetName}_VST3>
    )

    # Create Resources directory and moduleinfo.json
    add_custom_command(TARGET ${BaseTargetName}_VST3 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:${BaseTargetName}_VST3>/Resources
        COMMAND $<TARGET_FILE:juce_vst3_helper> 
            -create 
            -version 1.1.0 
            -path $<TARGET_FILE_DIR:${BaseTargetName}_VST3> 
            -output $<TARGET_FILE_DIR:${BaseTargetName}_VST3>/Resources/moduleinfo.json
    )
endif()

# Add minimp3 include directory
target_include_directories(${BaseTargetName} PRIVATE ${CMAKE_CURRENT_LIST_DIR}/ThirdParty/minimp3)

