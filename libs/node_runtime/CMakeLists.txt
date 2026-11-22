add_library(jamzero_node_runtime STATIC
    src/audio_node.cpp
    src/mode_profile.cpp
    src/fading_output.cpp
    src/node_host.cpp
    src/node_controller.cpp
    src/settings_store.cpp
)
add_library(jamzero::node_runtime ALIAS jamzero_node_runtime)
target_include_directories(jamzero_node_runtime PUBLIC include)
target_link_libraries(jamzero_node_runtime PUBLIC
    jamzero::audio_core
    jamzero::metrics
    jamzero::domain
    jamzero::dsp
    jamzero::guitar
    jamzero::config
    jamzero::audiobus
    jamzero::network_aoo
    jamzero::player
    jamzero::tuner
)
jamzero_target_defaults(jamzero_node_runtime)
