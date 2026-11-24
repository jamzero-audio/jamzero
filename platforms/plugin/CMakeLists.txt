# The JamZero plugin: one CLAP implementation, wrapped by clap-wrapper into VST3 and (macOS) Audio Unit v2 bundles.
# Everything is vendored (third_party/clap, clap-wrapper, vst3sdk, AudioUnitSDK); nothing is downloaded at configure time.
set(JAMZERO_TP ${JAMZERO_ROOT}/third_party)

if(NOT TARGET clap)
    add_library(clap INTERFACE)
    target_include_directories(clap SYSTEM INTERFACE ${JAMZERO_TP}/clap/include)
endif()
set(CLAP_WRAPPER_DOWNLOAD_DEPENDENCIES OFF CACHE BOOL "" FORCE)
set(VST3_SDK_ROOT ${JAMZERO_TP}/vst3sdk CACHE PATH "" FORCE)
set(AUDIOUNIT_SDK_ROOT ${JAMZERO_TP}/AudioUnitSDK CACHE PATH "" FORCE)
add_subdirectory(${JAMZERO_TP}/clap-wrapper ${CMAKE_CURRENT_BINARY_DIR}/clap-wrapper EXCLUDE_FROM_ALL)

# The plugin itself, as a static library: the bundles and the tests link the same code
add_library(jamzero_plugin_impl STATIC src/plugin.cpp)
add_library(jamzero::plugin_impl ALIAS jamzero_plugin_impl)
target_include_directories(jamzero_plugin_impl PUBLIC src)
target_link_libraries(jamzero_plugin_impl PUBLIC clap jamzero::desktop_window jamzero::desktop jamzero::config jamzero_json)
jamzero_target_defaults(jamzero_plugin_impl)
target_compile_definitions(jamzero_plugin_impl PRIVATE JAMZERO_VERSION="${PROJECT_VERSION}")

# A sanitized build keeps the implementation and its tests; instrumented bundles would not load in a host anyway
if(JAMZERO_SANITIZE)
    return()
endif()

set(JAMZERO_PLUGIN_FORMATS CLAP VST3)
if(APPLE)
    list(APPEND JAMZERO_PLUGIN_FORMATS AUV2)
endif()
option(JAMZERO_PLUGIN_INSTALL "Copy the plugin bundles to the user's plugin folders after each build" OFF)

make_clapfirst_plugins(
    TARGET_NAME jamzero_plugin
    IMPL_TARGET jamzero_plugin_impl
    OUTPUT_NAME "JamZero"
    ENTRY_SOURCE src/plugin_entry.cpp
    BUNDLE_IDENTIFIER "org.jamzero.jamzero"
    BUNDLE_VERSION ${PROJECT_VERSION}
    COPY_AFTER_BUILD ${JAMZERO_PLUGIN_INSTALL}
    PLUGIN_FORMATS ${JAMZERO_PLUGIN_FORMATS}
    ASSET_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/plugins
    AUV2_MANUFACTURER_NAME "JamZero"
    AUV2_MANUFACTURER_CODE "JmZr"
    AUV2_SUBTYPE_CODE "JzGt"
    AUV2_INSTRUMENT_TYPE "aufx"
)

# clap-wrapper copies the Audio Unit's Info.plist (with its AudioComponents entry) before the link, which suits Xcode; with the
# Makefile and Ninja generators CMake then writes its own plist over it, and macOS no longer sees an Audio Unit. Copy it again last.
if(APPLE AND TARGET jamzero_plugin_auv2)
    add_custom_command(TARGET jamzero_plugin_auv2 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_BINARY_DIR}/jamzero_plugin_auv2-build-helper-output/auv2_Info.plist
                $<TARGET_FILE_DIR:jamzero_plugin_auv2>/../Info.plist)
endif()
