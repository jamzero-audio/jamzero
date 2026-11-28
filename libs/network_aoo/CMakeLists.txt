add_library(jamzero_network_aoo STATIC
    src/aoo_runtime.cpp
    src/aoo_session.cpp
    src/lan_discovery.cpp
    src/latency_policy.cpp
)
add_library(jamzero::network_aoo ALIAS jamzero_network_aoo)
target_include_directories(jamzero_network_aoo PUBLIC include)
target_link_libraries(jamzero_network_aoo PUBLIC jamzero::audio_core jamzero::metrics aoo)
jamzero_target_defaults(jamzero_network_aoo)
