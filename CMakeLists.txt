cmake_minimum_required(VERSION 3.20)

project(audio_node VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(AUDIONODE_BUILD_SIM "Build the native simulator (apps/node_sim)" ON)
option(AUDIONODE_BUILD_TESTS "Build unit/integration tests" ON)
option(AUDIONODE_SANITIZE "Build host targets with ASan + UBSan" OFF)
option(AUDIONODE_WERROR "Treat warnings in project code as errors" OFF)

include(cmake/AudioNodeOptions.cmake)
include(cmake/ThirdParty.cmake)

# Portable libraries (no OS or hardware dependency in the core)
add_subdirectory(libs/audio_core)
add_subdirectory(libs/metrics)
add_subdirectory(libs/domain)
add_subdirectory(libs/dsp)
add_subdirectory(libs/guitar)
add_subdirectory(libs/config)
add_subdirectory(libs/audiobus)
add_subdirectory(libs/network_aoo)
add_subdirectory(libs/node_runtime)

if(AUDIONODE_BUILD_SIM OR AUDIONODE_BUILD_TESTS)
    add_subdirectory(libs/testkit)
    add_subdirectory(platforms/host)
endif()

if(AUDIONODE_BUILD_SIM)
    add_subdirectory(apps/node_sim)
    add_subdirectory(apps/guitar_tool)
    add_subdirectory(apps/config_tool)
    add_subdirectory(apps/udp_peer)
endif()

if(AUDIONODE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tools/fixture_gen)
    add_subdirectory(tests)
endif()
