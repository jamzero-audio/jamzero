add_library(audionode_tuner STATIC
    src/pitch_detector.cpp
    src/tuner_engine.cpp
)
add_library(audionode::tuner ALIAS audionode_tuner)
target_include_directories(audionode_tuner PUBLIC include)
target_link_libraries(audionode_tuner PUBLIC audionode::dsp)
audionode_target_defaults(audionode_tuner)
audionode_enable_fast_math(audionode_tuner)
