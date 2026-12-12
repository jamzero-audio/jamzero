add_library(jamzero_control STATIC
    src/control.cpp
    src/session.cpp
    src/codec.cpp
)
# The TCP server: BSD sockets (POSIX, or lwIP on the ESP32-P4)
if(NOT WIN32)
    target_sources(jamzero_control PRIVATE src/tcp_server.cpp)
endif()
add_library(jamzero::control ALIAS jamzero_control)
target_include_directories(jamzero_control PUBLIC include)
target_link_libraries(jamzero_control PUBLIC jamzero::audio_core jamzero::domain jamzero_json PRIVATE jamzero::guitar jamzero::node_runtime)
jamzero_target_defaults(jamzero_control)
