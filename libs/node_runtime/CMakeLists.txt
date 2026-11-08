add_library(audionode_node_runtime STATIC
    src/audio_node.cpp
)
add_library(audionode::node_runtime ALIAS audionode_node_runtime)
target_include_directories(audionode_node_runtime PUBLIC include)
target_link_libraries(audionode_node_runtime PUBLIC
    audionode::audio_core
    audionode::metrics
    audionode::domain
    audionode::dsp
    audionode::audiobus
    audionode::network_aoo
)
audionode_target_defaults(audionode_node_runtime)
