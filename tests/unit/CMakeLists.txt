audionode_add_test(test_audio_core SOURCES test_audio_core.cpp LIBS audionode::audio_core)
audionode_add_test(test_metrics SOURCES test_metrics.cpp LIBS audionode::metrics)
audionode_add_test(test_domain SOURCES test_domain.cpp LIBS audionode::domain)
audionode_add_test(test_dsp SOURCES test_dsp.cpp LIBS audionode::dsp audionode::testkit)
audionode_add_test(test_audiobus SOURCES test_audiobus.cpp LIBS audionode::audiobus audionode::testkit)
audionode_add_test(test_routing SOURCES test_routing.cpp LIBS audionode::audiobus)
audionode_add_test(test_wav SOURCES test_wav.cpp LIBS audionode::testkit)
audionode_add_test(test_sim_network SOURCES test_sim_network.cpp LIBS audionode::host)
audionode_add_test(test_scenario SOURCES test_scenario.cpp LIBS audionode::sim)
audionode_add_test(test_realtime_alloc SOURCES test_realtime_alloc.cpp
    LIBS audionode::node_runtime audionode::host audionode::alloc_guard)

set(AUDIONODE_FIXTURE_DEF "AUDIONODE_FIXTURE_DIR=\"${CMAKE_SOURCE_DIR}/tests/fixtures/guitar\"")
audionode_add_test(test_convolver SOURCES test_convolver.cpp LIBS audionode::dsp audionode::testkit)
audionode_add_test(test_neural SOURCES test_neural.cpp LIBS audionode::guitar audionode::testkit)
audionode_add_test(test_guitar_chain SOURCES test_guitar_chain.cpp LIBS audionode::guitar audionode::testkit)
audionode_add_test(test_guitar_realtime SOURCES test_guitar_realtime.cpp
    LIBS audionode::guitar audionode::testkit audionode::alloc_guard)
audionode_add_test(test_config SOURCES test_config.cpp LIBS audionode::config audionode::testkit)
foreach(t test_neural test_guitar_chain test_guitar_realtime test_config)
    target_compile_definitions(${t} PRIVATE ${AUDIONODE_FIXTURE_DEF})
endforeach()
audionode_add_test(test_schemas SOURCES test_schemas.cpp LIBS audionode::config audionode_json
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
