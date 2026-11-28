add_library(jamzero_control STATIC
    src/control.cpp
    src/session.cpp
    src/codec.cpp
)
add_library(jamzero::control ALIAS jamzero_control)
target_include_directories(jamzero_control PUBLIC include)
target_link_libraries(jamzero_control PUBLIC jamzero::domain jamzero_json PRIVATE jamzero::guitar jamzero::node_runtime)
jamzero_target_defaults(jamzero_control)
