cmake_minimum_required(VERSION 3.16)
project(singdsp VERSION 0.4.1 LANGUAGES CXX)

# Standalone build (this folder is the top level) builds tools and tests by default.
# When pulled in with add_subdirectory() only the library is built unless asked.
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(SINGDSP_TOPLEVEL ON)
else()
    set(SINGDSP_TOPLEVEL OFF)
endif()
option(SINGDSP_BUILD_TOOLS "Build singdsp_render" ${SINGDSP_TOPLEVEL})
option(SINGDSP_BUILD_TESTS "Build singdsp_tests" ${SINGDSP_TOPLEVEL})

if(SINGDSP_TOPLEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

function(singdsp_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8 /permissive-)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

add_library(singdsp STATIC
    src/common.cpp
    src/pitch_corrector.cpp
    src/noise_gate.cpp
    src/harmonizer.cpp
    src/voice_color.cpp
    src/music_shifter.cpp
    src/voice_tone.cpp
    src/tone_matcher.cpp
)
target_include_directories(singdsp PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(singdsp PUBLIC cxx_std_17)
set_target_properties(singdsp PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
singdsp_warnings(singdsp)

if(SINGDSP_BUILD_TOOLS OR SINGDSP_BUILD_TESTS)
    add_library(singdsp_wav STATIC tools/wav_io.cpp)
    target_include_directories(singdsp_wav PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tools)
    target_compile_features(singdsp_wav PUBLIC cxx_std_17)
    singdsp_warnings(singdsp_wav)
endif()

if(SINGDSP_BUILD_TOOLS)
    add_executable(singdsp_render tools/singdsp_render.cpp)
    target_link_libraries(singdsp_render PRIVATE singdsp singdsp_wav)
    target_include_directories(singdsp_render PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    singdsp_warnings(singdsp_render)
endif()

if(SINGDSP_BUILD_TESTS)
    enable_testing()
    add_executable(singdsp_tests tests/test_main.cpp)
    target_link_libraries(singdsp_tests PRIVATE singdsp singdsp_wav)
    target_include_directories(singdsp_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    singdsp_warnings(singdsp_tests)
    add_test(NAME singdsp_tests COMMAND singdsp_tests)
    add_executable(singdsp_regress_print tests/regress_print.cpp)
    target_link_libraries(singdsp_regress_print PRIVATE singdsp)
    singdsp_warnings(singdsp_regress_print)
endif()
