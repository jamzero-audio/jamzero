add_library(audionode_guitar STATIC
    src/neural_model.cpp
    src/neural_amp.cpp
    src/guitar_chain.cpp
    src/offline.cpp
)
add_library(audionode::guitar ALIAS audionode_guitar)
target_include_directories(audionode_guitar PUBLIC include)
target_link_libraries(audionode_guitar PUBLIC audionode::audio_core audionode::dsp PRIVATE audionode_rtneural)
audionode_target_defaults(audionode_guitar)
audionode_enable_fast_math(audionode_guitar)
