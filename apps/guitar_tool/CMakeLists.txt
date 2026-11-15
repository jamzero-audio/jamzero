add_executable(guitar-tool main.cpp)
target_link_libraries(guitar-tool PRIVATE audionode::guitar audionode::testkit audionode::metrics audionode::tuner)
audionode_target_defaults(guitar-tool)
