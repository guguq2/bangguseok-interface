cmake_minimum_required(VERSION 3.22)

# static MSVC runtime: the exe runs on a PC without the Visual C++ Redistributable
# (applies to every target below, JUCE and singdsp included; CMP0091 is NEW since 3.15)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project(SingMode VERSION 0.5.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ------------------------------------------------------------------ JUCE
set(SINGMODE_JUCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../JUCE" CACHE PATH "JUCE checkout (8.x)")
if(NOT EXISTS "${SINGMODE_JUCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "JUCE not found at ${SINGMODE_JUCE_DIR}. Set SINGMODE_JUCE_DIR.")
endif()
add_subdirectory("${SINGMODE_JUCE_DIR}" "${CMAKE_BINARY_DIR}/juce")

# ------------------------------------------------------------------ sound core
# ON (default): the real core from ../dsp. The pass-through stub in dsp_stub/ is only a
# fallback for checkouts without ../dsp (or an explicit -DSINGMODE_USE_REAL_DSP=OFF).
option(SINGMODE_USE_REAL_DSP "Link the real singdsp core from ../dsp" ON)
get_filename_component(SINGMODE_DSP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../dsp" ABSOLUTE)
set(SINGMODE_DSP_INCLUDE_DIR "${SINGMODE_DSP_DIR}/include")

if(SINGMODE_USE_REAL_DSP AND EXISTS "${SINGMODE_DSP_DIR}/CMakeLists.txt")
    message(STATUS "SingMode: using real singdsp from ${SINGMODE_DSP_DIR}")
    add_subdirectory("${SINGMODE_DSP_DIR}" "${CMAKE_BINARY_DIR}/singdsp_real")
    if(NOT TARGET singdsp)
        message(FATAL_ERROR "../dsp/CMakeLists.txt must define a library target named 'singdsp'")
    endif()
    set(SINGMODE_DSP_KIND "real")
else()
    if(SINGMODE_USE_REAL_DSP)
        message(WARNING "SINGMODE_USE_REAL_DSP=ON but ${SINGMODE_DSP_DIR}/CMakeLists.txt is missing; using the stub")
    endif()
    message(STATUS "SingMode: using pass-through singdsp stub")
    add_subdirectory(dsp_stub)
    set(SINGMODE_DSP_KIND "stub")
endif()

# ------------------------------------------------------------------ shared code (engine + UI)
add_library(SingModeCore STATIC
    src/core/Settings.cpp
    src/core/Routing.cpp
    src/core/MrPlayer.cpp
    src/core/SingEngine.cpp
    src/core/AudioIO.cpp
    src/core/Controller.cpp
    src/core/OfflineRunner.cpp
    src/core/DeviceTest.cpp
    src/core/Songs.cpp
    src/core/Recorder.cpp
    src/core/VoicePresets.cpp
    src/platform/Win32Util.cpp
    src/platform/Hotkeys.cpp
    src/platform/ProcessLoopback.cpp
    src/ui/Theme.cpp
    src/ui/Widgets.cpp
    src/ui/MainView.cpp
    src/ui/TuneView.cpp
    src/ui/SetupView.cpp
    src/ui/SettingsView.cpp
    src/ui/SongsView.cpp
    src/ui/HarmonyView.cpp
    src/ui/VoiceAdjustView.cpp
    src/ui/ToneView.cpp
    src/ui/RoutingView.cpp
    src/ui/AppWindows.cpp
)

target_include_directories(SingModeCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
# the voice changer's preset table is the core's own measured header (data only, header-only):
# the app reads the same file instead of keeping a copy of the values
if(NOT EXISTS "${SINGMODE_DSP_DIR}/tools/voice_presets.h")
    message(FATAL_ERROR "${SINGMODE_DSP_DIR}/tools/voice_presets.h (voice changer presets) is missing")
endif()
target_include_directories(SingModeCore PUBLIC "${SINGMODE_DSP_DIR}/tools")

target_link_libraries(SingModeCore
    PRIVATE
        juce::juce_audio_utils
        juce::juce_audio_formats
        juce::juce_audio_devices
        juce::juce_dsp
        juce::juce_gui_extra
    PUBLIC
        singdsp
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

target_compile_definitions(SingModeCore
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_USE_MP3AUDIOFORMAT=1
        JUCE_USE_FLAC=1
        JUCE_WASAPI=1
        JUCE_DIRECTSOUND=0
        JUCE_ASIO=0
        JUCE_STANDALONE_APPLICATION=1
        JUCE_APPLICATION_NAME_STRING="SingMode"
        JUCE_APPLICATION_VERSION_STRING="${PROJECT_VERSION}"
        SINGMODE_DSP_KIND="${SINGMODE_DSP_KIND}")

# Expose the JUCE module headers/defines to the executables that link this library
# (the module sources themselves are compiled once, into this library).
target_include_directories(SingModeCore INTERFACE $<TARGET_PROPERTY:SingModeCore,INCLUDE_DIRECTORIES>)
target_compile_definitions(SingModeCore INTERFACE $<TARGET_PROPERTY:SingModeCore,COMPILE_DEFINITIONS>)

if(MSVC)
    target_compile_options(SingModeCore PUBLIC /utf-8 /MP)
endif()

# ------------------------------------------------------------------ app
# PRODUCT_NAME goes into the exe's version resource (ProductName / FileDescription; the .rc is
# written as UTF-8). The file itself stays SingMode.exe (OUTPUT_NAME below).
juce_add_gui_app(SingMode
    PRODUCT_NAME "방구석오인페"
    COMPANY_NAME "SingMode"
    VERSION "${PROJECT_VERSION}"
    DESCRIPTION "SingMode live singing")

# JUCE's Windows resource rule reads Info.txt but does not track it as an input.
if(WIN32)
    get_target_property(_juce_code SingMode JUCE_GENERATED_SOURCES_DIRECTORY)
    get_target_property(_juce_info SingMode JUCE_INFO_FILE)
    add_custom_command(OUTPUT "${_juce_code}/SingMode_resources.rc" APPEND DEPENDS "${_juce_info}")
endif()

target_sources(SingMode PRIVATE src/Main.cpp)
target_link_libraries(SingMode PRIVATE SingModeCore)
set_target_properties(SingMode PROPERTIES OUTPUT_NAME "SingMode")

# ------------------------------------------------------------------ tests (console)
add_executable(SingModeTests tests/TestMain.cpp)
target_link_libraries(SingModeTests PRIVATE SingModeCore)

# 소리 길 regression oracle: the engine as it was before the routing (dbc80b2), renamed to
# sm::legacy::LegacySingEngine and compiled into the tests only. The tests feed both engines the same
# input and compare B1 and the recording tap bit for bit at the default routing.
set(SINGMODE_LEGACY_ENGINE_COMMIT "dbc80b2")
find_package(Git QUIET)
set(_legacy_dir "${CMAKE_BINARY_DIR}/legacy/core")
set(_legacy_ok OFF)
if(GIT_FOUND)
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_CURRENT_SOURCE_DIR}" cat-file -e "${SINGMODE_LEGACY_ENGINE_COMMIT}^{commit}"
                    RESULT_VARIABLE _legacy_commit_found OUTPUT_QUIET ERROR_QUIET)
endif()
if(GIT_FOUND AND "${_legacy_commit_found}" STREQUAL "0")
    file(MAKE_DIRECTORY "${_legacy_dir}")
    set(_legacy_ok ON)
    foreach(_ext h cpp)
        # raw bytes to a file (OUTPUT_VARIABLE would decode the UTF-8 source with the console code page)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_CURRENT_SOURCE_DIR}" show "${SINGMODE_LEGACY_ENGINE_COMMIT}:app/src/core/SingEngine.${_ext}"
                        OUTPUT_FILE "${_legacy_dir}/SingEngine.${_ext}.git" RESULT_VARIABLE _rc ERROR_QUIET)
        if(NOT "${_rc}" STREQUAL "0")
            set(_legacy_ok OFF)
        else()
            file(READ "${_legacy_dir}/SingEngine.${_ext}.git" _src)
            string(REPLACE "SingEngine" "LegacySingEngine" _src "${_src}")
            string(REPLACE "namespace sm {" "namespace sm { namespace legacy {" _src "${_src}")
            string(REPLACE "}  // namespace sm" "} }  // namespace sm::legacy" _src "${_src}")
            file(WRITE "${_legacy_dir}/LegacySingEngine.${_ext}.new" "${_src}")
            configure_file("${_legacy_dir}/LegacySingEngine.${_ext}.new" "${_legacy_dir}/LegacySingEngine.${_ext}" COPYONLY)
        endif()
    endforeach()
endif()
if(_legacy_ok)
    message(STATUS "SingMode: legacy engine oracle from ${SINGMODE_LEGACY_ENGINE_COMMIT}")
    target_sources(SingModeTests PRIVATE "${_legacy_dir}/LegacySingEngine.cpp")
    target_include_directories(SingModeTests PRIVATE "${CMAKE_BINARY_DIR}/legacy")
    target_compile_definitions(SingModeTests PRIVATE SINGMODE_HAVE_LEGACY_ENGINE=1)
else()
    message(STATUS "SingMode: skipping legacy engine comparisons (Git or commit ${SINGMODE_LEGACY_ENGINE_COMMIT} unavailable)")
endif()

# real process loop-back test: tone players on the virtual "CABLE In 16ch" only
add_executable(SingModeLoopTest tests/LoopTest.cpp)
target_link_libraries(SingModeLoopTest PRIVATE SingModeCore)
