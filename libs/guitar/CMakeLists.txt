add_library(audionode_guitar STATIC
    src/neural_model.cpp
    src/nam_model.cpp
    src/fir_amp_design.cpp
    src/fir_amp.cpp
    src/neural_amp.cpp
    src/guitar_chain.cpp
    src/effect_table.cpp
    src/offline.cpp
)
add_library(audionode::guitar ALIAS audionode_guitar)
target_include_directories(audionode_guitar PUBLIC include)
option(AUDIONODE_WITH_RTNEURAL "Compile the RTNeural reference engine (host builds); the firmware uses the native engine" ON)
target_link_libraries(audionode_guitar PUBLIC audionode::audio_core audionode::dsp PRIVATE audionode_json)
if(AUDIONODE_WITH_RTNEURAL)
    target_link_libraries(audionode_guitar PRIVATE audionode_rtneural)
    target_compile_definitions(audionode_guitar PRIVATE AUDIONODE_WITH_RTNEURAL=1)
else()
    target_compile_definitions(audionode_guitar PRIVATE AUDIONODE_WITH_RTNEURAL=0)
endif()
option(AUDIONODE_WAVENET_INT16 "Run NAM WaveNet models on the int16 engine (float32 stays available as the reference)" ON)
target_compile_definitions(audionode_guitar PRIVATE AUDIONODE_WAVENET_INT16=$<BOOL:${AUDIONODE_WAVENET_INT16}>)
audionode_target_defaults(audionode_guitar)
audionode_enable_fast_math(audionode_guitar)
