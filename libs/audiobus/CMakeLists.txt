add_library(audionode_audiobus STATIC
    src/routing.cpp
    src/audio_bus.cpp
)
add_library(audionode::audiobus ALIAS audionode_audiobus)
target_include_directories(audionode_audiobus PUBLIC include)
target_link_libraries(audionode_audiobus PUBLIC audionode::audio_core audionode::dsp)
audionode_target_defaults(audionode_audiobus)
