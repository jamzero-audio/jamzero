jamzero_add_test(test_aoo_session SOURCES test_aoo_session.cpp LIBS jamzero::node_runtime jamzero::sim_platform jamzero::testkit)
jamzero_add_test(test_simulation SOURCES test_simulation.cpp LIBS jamzero::sim
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

jamzero_add_test(test_live_simulation SOURCES test_live_simulation.cpp
    LIBS jamzero::sim
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

if(TARGET jamzero::desktop)
    jamzero_add_test(test_desktop_node SOURCES test_desktop_node.cpp
        LIBS jamzero::desktop jamzero_json
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    # Real-time threads: a loaded machine (parallel sanitizer tests) starves the fake device
    set_tests_properties(test_desktop_node PROPERTIES RUN_SERIAL TRUE)
    if(JAMZERO_AOO_NET AND NOT WIN32)  # it freezes a server in a child process (fork, SIGSTOP)
        # Rooms across networks: AoO's server in process, two nodes on loopback sockets
        jamzero_add_test(test_room_server SOURCES test_room_server.cpp
            LIBS jamzero::desktop jamzero_json aoo
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
        set_tests_properties(test_room_server PROPERTIES RUN_SERIAL TRUE)
    endif()
endif()

jamzero_add_test(test_guitar_simulation SOURCES test_guitar_simulation.cpp
    LIBS jamzero::sim jamzero::guitar jamzero::testkit
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

jamzero_add_test(test_node_controller SOURCES test_node_controller.cpp
    LIBS jamzero::node_runtime jamzero::sim_platform jamzero::desktop_io jamzero::testkit jamzero::config jamzero::alloc_guard)
target_compile_definitions(test_node_controller PRIVATE
    JAMZERO_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/guitar"
    JAMZERO_PLAYER_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/player")

jamzero_add_test(test_package_simulation SOURCES test_package_simulation.cpp
    LIBS jamzero::sim jamzero::config jamzero::testkit
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

jamzero_add_test(test_shield_simulation SOURCES test_shield_simulation.cpp
    LIBS jamzero::sim
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

if(JAMZERO_BUILD_UI)
    jamzero_add_test(test_ui_screens SOURCES test_ui_screens.cpp LIBS jamzero::ui jamzero::desktop_io)
    target_compile_definitions(test_ui_screens PRIVATE
        JAMZERO_UI_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/ui"
        JAMZERO_UI_OUT_DIR="${CMAKE_BINARY_DIR}/ui-out")
endif()

if(TARGET jamzero::plugin_impl)
    jamzero_add_test(test_plugin SOURCES test_plugin.cpp LIBS jamzero::plugin_impl jamzero::testkit)
    target_compile_definitions(test_plugin PRIVATE JAMZERO_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/guitar")
endif()
jamzero_add_test(test_lan_room SOURCES test_lan_room.cpp LIBS jamzero::node_runtime jamzero::sim_platform jamzero::testkit)
jamzero_add_test(test_device_rooms SOURCES test_device_rooms.cpp LIBS jamzero::node_runtime jamzero::sim_platform jamzero::testkit jamzero::config)
target_compile_definitions(test_device_rooms PRIVATE JAMZERO_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/guitar")
jamzero_add_test(test_control SOURCES test_control.cpp LIBS jamzero::control jamzero::node_runtime jamzero::sim_platform jamzero::testkit)
target_compile_definitions(test_control PRIVATE JAMZERO_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/guitar")
jamzero_add_test(test_control_session SOURCES test_control_session.cpp
    LIBS jamzero::control jamzero::node_runtime jamzero::sim_platform jamzero::testkit jamzero_json)
target_compile_definitions(test_control_session PRIVATE JAMZERO_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/guitar")
if(TARGET jamzero_desktop_control)
    jamzero_add_test(test_mcp SOURCES test_mcp.cpp
        LIBS jamzero::desktop_control jamzero::node_runtime jamzero::sim_platform jamzero::testkit jamzero_json)
    target_compile_definitions(test_mcp PRIVATE JAMZERO_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/guitar")
    jamzero_add_test(test_remote_control SOURCES test_remote_control.cpp
        LIBS jamzero::desktop_control jamzero::node_runtime jamzero::sim_platform jamzero::testkit)
    target_compile_definitions(test_remote_control PRIVATE JAMZERO_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/guitar")
endif()
