add_library(jamzero_network_aoo STATIC
    src/address_echo.cpp
    src/aoo_runtime.cpp
    src/aoo_session.cpp
    src/clock_sync.cpp
    src/lan_discovery.cpp
    src/latency_policy.cpp
    src/path_selector.cpp
    src/room_server.cpp
    src/room_security.cpp
    src/secure_envelope.cpp
    src/secure_room.cpp
)
add_library(jamzero::network_aoo ALIAS jamzero_network_aoo)
target_include_directories(jamzero_network_aoo PUBLIC include)
target_link_libraries(jamzero_network_aoo PUBLIC jamzero::audio_core jamzero::metrics jamzero::crypto aoo)
if(WIN32)
    target_link_libraries(jamzero_network_aoo PUBLIC ws2_32)
endif()
jamzero_target_defaults(jamzero_network_aoo)
if(JAMZERO_AOO_NET)
    target_compile_definitions(jamzero_network_aoo PRIVATE JAMZERO_ROOM_SERVER=1)
endif()
