add_library(audionode_sim STATIC
    src/live_pump.cpp
    src/scenario.cpp
    src/simulator.cpp
)
add_library(audionode::sim ALIAS audionode_sim)
target_include_directories(audionode_sim PUBLIC include)
target_link_libraries(audionode_sim PUBLIC
    audionode::node_runtime
    audionode::sim_platform
    audionode::desktop_io
    audionode::testkit
    audionode::guitar
    audionode_json
)
audionode_target_defaults(audionode_sim)

add_executable(audio-node-sim src/main.cpp)
target_link_libraries(audio-node-sim PRIVATE audionode::sim)
audionode_target_defaults(audio-node-sim)
