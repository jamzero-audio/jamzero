audionode_add_test(test_aoo_session SOURCES test_aoo_session.cpp LIBS audionode::node_runtime audionode::sim_platform audionode::testkit)
audionode_add_test(test_simulation SOURCES test_simulation.cpp LIBS audionode::sim
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

audionode_add_test(test_live_simulation SOURCES test_live_simulation.cpp
    LIBS audionode::sim
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

if(TARGET audionode::desktop)
    audionode_add_test(test_desktop_node SOURCES test_desktop_node.cpp
        LIBS audionode::desktop audionode_json
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    # Real-time threads: a loaded machine (parallel sanitizer tests) starves the fake device
    set_tests_properties(test_desktop_node PROPERTIES RUN_SERIAL TRUE)
endif()

audionode_add_test(test_guitar_simulation SOURCES test_guitar_simulation.cpp
    LIBS audionode::sim audionode::guitar audionode::testkit
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
target_compile_definitions(test_guitar_simulation PRIVATE
    GUITAR_TOOL_PATH="$<TARGET_FILE:guitar-tool>"
    GUITAR_TOOL_OUT_DIR="${CMAKE_BINARY_DIR}/guitar-out")
add_dependencies(test_guitar_simulation guitar-tool)

audionode_add_test(test_node_controller SOURCES test_node_controller.cpp
    LIBS audionode::node_runtime audionode::sim_platform audionode::desktop_io audionode::testkit audionode::config audionode::alloc_guard)
target_compile_definitions(test_node_controller PRIVATE
    AUDIONODE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/guitar"
    AUDIONODE_PLAYER_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/player")

audionode_add_test(test_package_simulation SOURCES test_package_simulation.cpp
    LIBS audionode::sim audionode::config audionode::testkit
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

audionode_add_test(test_shield_simulation SOURCES test_shield_simulation.cpp
    LIBS audionode::sim
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

if(AUDIONODE_BUILD_UI)
    audionode_add_test(test_ui_screens SOURCES test_ui_screens.cpp LIBS audionode::ui audionode::desktop_io)
    target_compile_definitions(test_ui_screens PRIVATE
        AUDIONODE_UI_GOLDEN_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/ui"
        AUDIONODE_UI_OUT_DIR="${CMAKE_BINARY_DIR}/ui-out")
endif()

if(TARGET audionode::plugin_impl)
    audionode_add_test(test_plugin SOURCES test_plugin.cpp LIBS audionode::plugin_impl audionode::testkit)
    target_compile_definitions(test_plugin PRIVATE AUDIONODE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/guitar")
endif()
