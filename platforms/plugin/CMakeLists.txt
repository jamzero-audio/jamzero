# The Audio Node plugin: one CLAP implementation, wrapped by clap-wrapper into VST3 and (macOS) Audio Unit v2 bundles.
# Everything is vendored (third_party/clap, clap-wrapper, vst3sdk, AudioUnitSDK); nothing is downloaded at configure time.
set(AUDIONODE_TP ${AUDIONODE_ROOT}/third_party)

if(NOT TARGET clap)
    add_library(clap INTERFACE)
    target_include_directories(clap SYSTEM INTERFACE ${AUDIONODE_TP}/clap/include)
endif()
set(CLAP_WRAPPER_DOWNLOAD_DEPENDENCIES OFF CACHE BOOL "" FORCE)
set(VST3_SDK_ROOT ${AUDIONODE_TP}/vst3sdk CACHE PATH "" FORCE)
set(AUDIOUNIT_SDK_ROOT ${AUDIONODE_TP}/AudioUnitSDK CACHE PATH "" FORCE)
add_subdirectory(${AUDIONODE_TP}/clap-wrapper ${CMAKE_CURRENT_BINARY_DIR}/clap-wrapper EXCLUDE_FROM_ALL)

# The plugin itself, as a static library: the bundles and the tests link the same code
add_library(audionode_plugin_impl STATIC src/plugin.cpp)
add_library(audionode::plugin_impl ALIAS audionode_plugin_impl)
target_include_directories(audionode_plugin_impl PUBLIC src)
target_link_libraries(audionode_plugin_impl PUBLIC clap audionode::desktop_window audionode::desktop audionode::config audionode_json)
audionode_target_defaults(audionode_plugin_impl)

# A sanitized build keeps the implementation and its tests; instrumented bundles would not load in a host anyway
if(AUDIONODE_SANITIZE)
    return()
endif()

set(AUDIONODE_PLUGIN_FORMATS CLAP VST3)
if(APPLE)
    list(APPEND AUDIONODE_PLUGIN_FORMATS AUV2)
endif()
option(AUDIONODE_PLUGIN_INSTALL "Copy the plugin bundles to the user's plugin folders after each build" OFF)

make_clapfirst_plugins(
    TARGET_NAME audio_node_plugin
    IMPL_TARGET audionode_plugin_impl
    OUTPUT_NAME "Audio Node"
    ENTRY_SOURCE src/plugin_entry.cpp
    BUNDLE_IDENTIFIER "org.audionode.audio-node"
    BUNDLE_VERSION ${PROJECT_VERSION}
    COPY_AFTER_BUILD ${AUDIONODE_PLUGIN_INSTALL}
    PLUGIN_FORMATS ${AUDIONODE_PLUGIN_FORMATS}
    ASSET_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/plugins
    AUV2_MANUFACTURER_NAME "Audio Node"
    AUV2_MANUFACTURER_CODE "AuNd"
    AUV2_SUBTYPE_CODE "AnGt"
    AUV2_INSTRUMENT_TYPE "aufx"
)

# clap-wrapper copies the Audio Unit's Info.plist (with its AudioComponents entry) before the link, which suits Xcode; with the
# Makefile and Ninja generators CMake then writes its own plist over it, and macOS no longer sees an Audio Unit. Copy it again last.
if(APPLE AND TARGET audio_node_plugin_auv2)
    add_custom_command(TARGET audio_node_plugin_auv2 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_BINARY_DIR}/audio_node_plugin_auv2-build-helper-output/auv2_Info.plist
                $<TARGET_FILE_DIR:audio_node_plugin_auv2>/../Info.plist)
endif()
