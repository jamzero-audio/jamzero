audionode_add_test(test_aoo_session SOURCES test_aoo_session.cpp LIBS audionode::node_runtime audionode::host audionode::testkit)
audionode_add_test(test_simulation SOURCES test_simulation.cpp LIBS audionode::sim
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

audionode_add_test(test_guitar_simulation SOURCES test_guitar_simulation.cpp
    LIBS audionode::sim audionode::guitar audionode::testkit
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
target_compile_definitions(test_guitar_simulation PRIVATE
    GUITAR_TOOL_PATH="$<TARGET_FILE:guitar-tool>"
    GUITAR_TOOL_OUT_DIR="${CMAKE_BINARY_DIR}/guitar-out")
add_dependencies(test_guitar_simulation guitar-tool)

audionode_add_test(test_node_controller SOURCES test_node_controller.cpp
    LIBS audionode::node_runtime audionode::host audionode::testkit audionode::config audionode::alloc_guard)
target_compile_definitions(test_node_controller PRIVATE
    AUDIONODE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/tests/fixtures/guitar")

audionode_add_test(test_package_simulation SOURCES test_package_simulation.cpp
    LIBS audionode::sim audionode::host audionode::config audionode::testkit
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

audionode_add_test(test_shield_simulation SOURCES test_shield_simulation.cpp
    LIBS audionode::sim audionode::host
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
