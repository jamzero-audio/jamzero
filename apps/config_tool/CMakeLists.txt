add_executable(config-tool main.cpp)
target_link_libraries(config-tool PRIVATE audionode::config audionode::desktop_io audionode_json)
audionode_target_defaults(config-tool)
