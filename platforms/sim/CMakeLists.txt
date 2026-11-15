# Simulation platform: virtual audio devices, virtual time, simulated network and the shield board model (no real I/O)
add_library(audionode_sim_platform STATIC
    audio/virtual_audio.cpp
    board/es8388_model.cpp
    board/shield_analog.cpp
    board/shield_board.cpp
    board/shield_rig.cpp
    network/sim_network.cpp
    time/virtual_scheduler.cpp
)
add_library(audionode::sim_platform ALIAS audionode_sim_platform)
target_include_directories(audionode_sim_platform PUBLIC include)
target_link_libraries(audionode_sim_platform PUBLIC audionode::audio_core audionode::network_aoo audionode::audio_device audionode::testkit audionode::config audionode::node_runtime)
audionode_target_defaults(audionode_sim_platform)
