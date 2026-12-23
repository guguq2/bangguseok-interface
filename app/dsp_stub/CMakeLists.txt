# Pass-through implementation of ../../dsp/include/singdsp/singdsp.h
add_library(singdsp STATIC singdsp_stub.cpp)
target_include_directories(singdsp PUBLIC "${SINGMODE_DSP_INCLUDE_DIR}")
target_compile_features(singdsp PUBLIC cxx_std_17)
if(MSVC)
    target_compile_options(singdsp PRIVATE /utf-8 /W4)
endif()
