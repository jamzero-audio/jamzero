add_library(audionode_player STATIC
    src/mp3_stream.cpp
    src/resampler.cpp
    src/track_player.cpp
)
add_library(audionode::player ALIAS audionode_player)
target_include_directories(audionode_player PUBLIC include)
target_link_libraries(audionode_player PUBLIC audionode::audio_core audionode::config PRIVATE audionode_minimp3)
audionode_target_defaults(audionode_player)
