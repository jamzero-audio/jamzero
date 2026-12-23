# Desktop platform (macOS first): the adapters of a real computer, shared by the standalone node and the simulators.
# The portable libraries do not know about it; the window helper (Pugl + OpenGL, vendored) is built with the UI.

# Files on disk, the settings file, PNG files and the live audio rings (no audio device, no window)
# zlib: PNG screenshots; Windows does not come with it and builds without them
if(WIN32)
    find_package(ZLIB)
else()
    find_package(ZLIB REQUIRED)
endif()
add_library(jamzero_desktop_io STATIC
    src/directory_file_source.cpp
    src/file_browser.cpp
    src/user_package.cpp
    src/file_settings_store.cpp
    src/live_audio.cpp
    src/png_io.cpp
)
add_library(jamzero::desktop_io ALIAS jamzero_desktop_io)
target_include_directories(jamzero_desktop_io PUBLIC include)
target_link_libraries(jamzero_desktop_io PUBLIC jamzero::audio_core jamzero::config jamzero::node_runtime)
if(ZLIB_FOUND)
    target_link_libraries(jamzero_desktop_io PRIVATE ZLIB::ZLIB)
    target_compile_definitions(jamzero_desktop_io PRIVATE JAMZERO_HAVE_ZLIB)
endif()
jamzero_target_defaults(jamzero_desktop_io)

# The factory amps, those of the pedal (without its presets), compiled in: a program always has them, wherever it runs from
set(factory_root ${JAMZERO_ROOT}/packages/pedal)
file(GLOB_RECURSE factory_files CONFIGURE_DEPENDS RELATIVE ${factory_root} ${factory_root}/models/*.json ${factory_root}/models/*.nam
     ${factory_root}/impulses/*.wav)
set(factory_data "// Generated from packages/pedal by platforms/desktop/CMakeLists.txt\n#pragma once\n\n#include <cstddef>\n\n")
set(factory_table "")
set(factory_index 0)
foreach(file ${factory_files})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${factory_root}/${file})
    file(READ ${factory_root}/${file} bytes HEX)
    string(REGEX REPLACE "(................................)" "\\1\n" bytes "${bytes}")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${bytes}")
    string(APPEND factory_data "static const unsigned char kFactory${factory_index}[] = {\n${bytes}};\n")
    string(APPEND factory_table "    {\"${file}\", kFactory${factory_index}, sizeof kFactory${factory_index}},\n")
    math(EXPR factory_index "${factory_index} + 1")
endforeach()
string(APPEND factory_data "\nstruct FactoryFile {\n    const char* path;\n    const unsigned char* data;\n    size_t size;\n};\nstatic const FactoryFile kFactoryFiles[] = {\n${factory_table}};\n")
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/factory/jamzero_factory.h CONTENT "${factory_data}" @ONLY)
target_include_directories(jamzero_desktop_io PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/factory)

# The UI backend of a node elsewhere, over the control protocol (a socket, or a serial port except on Windows), and the app's MCP server
if(TARGET jamzero_ui_core)
    add_library(jamzero_desktop_control STATIC src/remote_backend.cpp src/mcp_service.cpp src/mcp_server.cpp)
    add_library(jamzero::desktop_control ALIAS jamzero_desktop_control)
    target_include_directories(jamzero_desktop_control PUBLIC include)
    target_link_libraries(jamzero_desktop_control PUBLIC jamzero::control jamzero::ui_core)
    jamzero_target_defaults(jamzero_desktop_control)
endif()

if(JAMZERO_BUILD_DESKTOP)
    # The standalone node: duplex audio device, real UDP and clock, node runtime
    add_library(jamzero_desktop STATIC
        src/desktop_node.cpp
        src/drift_ring.cpp
        src/duplex_audio.cpp
        src/audio_session.cpp
    )
    add_library(jamzero::desktop ALIAS jamzero_desktop)
    target_include_directories(jamzero_desktop PUBLIC include)
    target_link_libraries(jamzero_desktop PUBLIC jamzero::node_runtime jamzero::desktop_io jamzero::dsp PRIVATE jamzero_rtaudio)
    if(WIN32)
        target_link_libraries(jamzero_desktop PRIVATE winmm)  # timeBeginPeriod
    elseif(APPLE)
        target_link_libraries(jamzero_desktop PUBLIC "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
    elseif(UNIX)
        find_package(Threads REQUIRED)
        target_link_libraries(jamzero_desktop PUBLIC Threads::Threads ${CMAKE_DL_LIBS} m)
    endif()
    jamzero_target_defaults(jamzero_desktop)

    if(JAMZERO_BUILD_UI AND TARGET jamzero_pugl)
        # The app's update check: the system's HTTPS client (NSURLSession, WinHTTP), the browser downloads the release
        add_library(jamzero_desktop_window STATIC src/window.cpp src/desktop_backend.cpp src/app_update.cpp src/https_source.cpp)
        add_library(jamzero::desktop_window ALIAS jamzero_desktop_window)
        target_include_directories(jamzero_desktop_window PUBLIC include)
        target_link_libraries(jamzero_desktop_window PUBLIC jamzero::ui jamzero::desktop jamzero::update jamzero_pugl PRIVATE jamzero::desktop_io)
        jamzero_target_defaults(jamzero_desktop_window)
        set(JAMZERO_PRESET_URL "https://jamzero.audio/api/codes/" CACHE STRING
            "Where the app and the plugin get a preset by its code (the pedal's is CONFIG_JAMZERO_PRESET_URL)")
        target_compile_definitions(jamzero_desktop_window PRIVATE JAMZERO_PRESET_URL="${JAMZERO_PRESET_URL}")
        if(WIN32)
            target_compile_definitions(jamzero_desktop_window PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
            target_link_libraries(jamzero_desktop_window PRIVATE winhttp)
        elseif(APPLE)
            target_sources(jamzero_desktop_window PRIVATE src/window_mac.mm src/https_source_mac.mm src/preset_link_mac.mm)
            set_source_files_properties(src/window_mac.mm src/https_source_mac.mm src/preset_link_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
            target_link_libraries(jamzero_desktop_window PRIVATE "-framework Foundation")
            target_link_libraries(jamzero_desktop_window PRIVATE "-framework Cocoa")
            target_compile_definitions(jamzero_desktop_window PRIVATE GL_SILENCE_DEPRECATION)
        endif()
    endif()
endif()
set_source_files_properties(src/desktop_backend.cpp PROPERTIES COMPILE_DEFINITIONS "JAMZERO_VERSION=\"${PROJECT_VERSION}\"")
