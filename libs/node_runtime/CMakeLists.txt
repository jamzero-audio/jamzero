add_library(audionode_node_runtime STATIC
    src/audio_node.cpp
    src/mode_profile.cpp
    src/fading_output.cpp
    src/node_host.cpp
    src/node_controller.cpp
    src/settings_store.cpp
)
add_library(audionode::node_runtime ALIAS audionode_node_runtime)
target_include_directories(audionode_node_runtime PUBLIC include)
target_link_libraries(audionode_node_runtime PUBLIC
    audionode::audio_core
    audionode::metrics
    audionode::domain
    audionode::dsp
    audionode::guitar
    audionode::config
    audionode::audiobus
    audionode::network_aoo
    audionode::player
    audionode::tuner
)
audionode_target_defaults(audionode_node_runtime)
