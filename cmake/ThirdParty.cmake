# Vendored third-party dependencies (versions pinned in third_party/VERSIONS.txt)

# AoO (Audio over OSC): only the source/sink library, no Opus, no examples
set(AOO_USE_OPUS OFF CACHE BOOL "" FORCE)
set(AOO_NET OFF CACHE BOOL "" FORCE)
set(AOO_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(AOO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(AOO_BUILD_SERVER OFF CACHE BOOL "" FORCE)
set(AOO_BUILD_DOCUMENTATION OFF CACHE BOOL "" FORCE)
set(AOO_BUILD_PD_EXTERNAL OFF CACHE BOOL "" FORCE)
set(AOO_BUILD_SC_EXTENSION OFF CACHE BOOL "" FORCE)
set(AOO_INSTALL_LIBRARY OFF CACHE BOOL "" FORCE)
set(AOO_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(AOO_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(AOO_LOG_LEVEL "Warning" CACHE STRING "" FORCE)
# Host libs must be built as static libraries
set(BUILD_SHARED_LIBS OFF)

add_subdirectory(${CMAKE_SOURCE_DIR}/third_party/aoo ${CMAKE_BINARY_DIR}/third_party/aoo EXCLUDE_FROM_ALL)

# Header-only third-party libraries
add_library(audionode_doctest INTERFACE)
target_include_directories(audionode_doctest SYSTEM INTERFACE ${CMAKE_SOURCE_DIR}/third_party/doctest)

add_library(audionode_json INTERFACE)
target_include_directories(audionode_json SYSTEM INTERFACE ${CMAKE_SOURCE_DIR}/third_party)
