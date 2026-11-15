add_executable(udp-peer main.cpp)
target_link_libraries(udp-peer PRIVATE audionode::node_runtime audionode::sim_platform)
audionode_target_defaults(udp-peer)
