add_library(jamzero_sim STATIC
    src/live_pump.cpp
    src/scenario.cpp
    src/simulator.cpp
)
add_library(jamzero::sim ALIAS jamzero_sim)
target_include_directories(jamzero_sim PUBLIC include)
target_link_libraries(jamzero_sim PUBLIC
    jamzero::node_runtime
    jamzero::sim_platform
    jamzero::desktop_io
    jamzero::testkit
    jamzero::guitar
    jamzero_json
)
jamzero_target_defaults(jamzero_sim)

add_executable(jamzero-sim src/main.cpp)
target_link_libraries(jamzero-sim PRIVATE jamzero::sim)
jamzero_target_defaults(jamzero-sim)
