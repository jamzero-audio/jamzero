add_library(audionode_domain STATIC
    src/command.cpp
    src/device.cpp
    src/preset_name.cpp
)
add_library(audionode::domain ALIAS audionode_domain)
target_include_directories(audionode_domain PUBLIC include)
audionode_target_defaults(audionode_domain)
