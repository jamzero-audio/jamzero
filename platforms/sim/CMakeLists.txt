# Simulation platform: virtual audio devices, virtual time, simulated network and the shield board model (no real I/O)
add_library(jamzero_sim_platform STATIC
    audio/virtual_audio.cpp
    board/es8388_model.cpp
    board/shield_analog.cpp
    board/shield_board.cpp
    board/shield_rig.cpp
    network/sim_network.cpp
    time/virtual_scheduler.cpp
)
add_library(jamzero::sim_platform ALIAS jamzero_sim_platform)
target_include_directories(jamzero_sim_platform PUBLIC include)
target_link_libraries(jamzero_sim_platform PUBLIC jamzero::audio_core jamzero::network_aoo jamzero::audio_device jamzero::testkit jamzero::config jamzero::node_runtime)
jamzero_target_defaults(jamzero_sim_platform)
