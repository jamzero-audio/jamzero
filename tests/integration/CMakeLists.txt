audionode_add_test(test_aoo_session SOURCES test_aoo_session.cpp LIBS audionode::node_runtime audionode::host audionode::testkit)
audionode_add_test(test_simulation SOURCES test_simulation.cpp LIBS audionode::sim
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
