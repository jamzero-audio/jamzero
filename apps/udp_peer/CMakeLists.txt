add_executable(udp-peer main.cpp)
target_link_libraries(udp-peer PRIVATE jamzero::node_runtime jamzero::sim_platform)
jamzero_target_defaults(udp-peer)
