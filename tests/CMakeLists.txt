# Shared doctest entry point
add_library(audionode_test_main STATIC test_main.cpp)
target_link_libraries(audionode_test_main PUBLIC audionode_doctest audionode::audio_core)
target_include_directories(audionode_test_main PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

# audionode_add_test(<name> SOURCES ... LIBS ... [WORKING_DIRECTORY dir])
function(audionode_add_test name)
    cmake_parse_arguments(T "" "WORKING_DIRECTORY" "SOURCES;LIBS" ${ARGN})
    add_executable(${name} ${T_SOURCES})
    target_link_libraries(${name} PRIVATE audionode_test_main ${T_LIBS})
    audionode_target_defaults(${name})
    if(NOT T_WORKING_DIRECTORY)
        set(T_WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    endif()
    add_test(NAME ${name} COMMAND ${name} WORKING_DIRECTORY ${T_WORKING_DIRECTORY})
endfunction()

add_subdirectory(unit)
add_subdirectory(integration)

# The command line tool must run the shipped scenarios end to end
if(TARGET audio-node-sim)
    foreach(scenario two-nodes four-piece-band remote-studio stress guitar-chain package-modes shield-guitar)
        add_test(NAME cli_${scenario}
            COMMAND audio-node-sim --scenario ${CMAKE_SOURCE_DIR}/tests/scenarios/${scenario}.json
                    --out ${CMAKE_BINARY_DIR}/sim-out/${scenario} --quiet)
    endforeach()
endif()

# The touchscreen UI must be able to switch a preset of a simulated node, headless
if(TARGET ui-sim)
    add_test(NAME cli_ui_sim
        COMMAND ui-sim --tap nav_presets --tap preset_row_1 --tap preset_confirm --tap nav_settings --tap mode_3
                --screenshot ${CMAKE_BINARY_DIR}/ui-out/cli_ui_sim.png
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
    set_tests_properties(cli_ui_sim PROPERTIES PASS_REGULAR_EXPRESSION "mode jam, preset 1")
endif()

# Fixture packages must always pass the full import validation (stale hashes are caught here)
if(TARGET config-tool)
    foreach(package guitarist bassist listener)
        add_test(NAME package_${package}
            COMMAND config-tool validate ${CMAKE_SOURCE_DIR}/tests/fixtures/packages/${package})
    endforeach()
endif()
