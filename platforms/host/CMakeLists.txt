# Host (macOS/Linux) platform adapters: virtual audio devices, virtual time and simulated network
find_package(ZLIB REQUIRED)
add_library(audionode_host STATIC
    audio/live_audio.cpp
    audio/virtual_audio.cpp
    display/png_io.cpp
    board/es8388_model.cpp
    board/shield_analog.cpp
    board/shield_board.cpp
    board/shield_rig.cpp
    network/sim_network.cpp
    storage/directory_file_source.cpp
    storage/file_settings_store.cpp
    time/virtual_scheduler.cpp
)
add_library(audionode::host ALIAS audionode_host)
target_include_directories(audionode_host PUBLIC include)
target_link_libraries(audionode_host PUBLIC audionode::audio_core audionode::network_aoo audionode::audio_device audionode::testkit audionode::config audionode::node_runtime ZLIB::ZLIB)
audionode_target_defaults(audionode_host)
