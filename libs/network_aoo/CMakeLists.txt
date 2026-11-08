add_library(audionode_network_aoo STATIC
    src/aoo_runtime.cpp
    src/aoo_session.cpp
)
add_library(audionode::network_aoo ALIAS audionode_network_aoo)
target_include_directories(audionode_network_aoo PUBLIC include)
target_link_libraries(audionode_network_aoo PUBLIC audionode::audio_core audionode::metrics aoo)
audionode_target_defaults(audionode_network_aoo)
