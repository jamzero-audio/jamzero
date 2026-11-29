add_library(jamzero_domain STATIC
    src/command.cpp
    src/device.cpp
    src/preset_name.cpp
    src/room_code.cpp
)
add_library(jamzero::domain ALIAS jamzero_domain)
target_include_directories(jamzero_domain PUBLIC include)
jamzero_target_defaults(jamzero_domain)
