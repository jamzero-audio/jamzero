# Desktop platform (macOS first): the adapters of a real computer, shared by the standalone node and the simulators.
# The portable libraries do not know about it; the window helper (Pugl + OpenGL, vendored) is built with the UI.

# Files on disk, the settings file, PNG files and the live audio rings (no audio device, no window)
find_package(ZLIB REQUIRED)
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
target_link_libraries(jamzero_desktop_io PUBLIC jamzero::audio_core jamzero::config jamzero::node_runtime ZLIB::ZLIB)
jamzero_target_defaults(jamzero_desktop_io)

# The UI backend of a node elsewhere, over the control protocol (POSIX sockets)
if(NOT WIN32 AND TARGET jamzero_ui_core)
    add_library(jamzero_desktop_control STATIC src/remote_backend.cpp)
    add_library(jamzero::desktop_control ALIAS jamzero_desktop_control)
    target_include_directories(jamzero_desktop_control PUBLIC include)
    target_link_libraries(jamzero_desktop_control PUBLIC jamzero::control jamzero::ui_core)
    jamzero_target_defaults(jamzero_desktop_control)
endif()

if(JAMZERO_BUILD_DESKTOP)
    # The standalone node: duplex audio device, real UDP and clock, node runtime
    add_library(jamzero_desktop STATIC
        src/desktop_node.cpp
        src/duplex_audio.cpp
        src/audio_session.cpp
    )
    add_library(jamzero::desktop ALIAS jamzero_desktop)
    target_include_directories(jamzero_desktop PUBLIC include)
    target_link_libraries(jamzero_desktop PUBLIC jamzero::node_runtime jamzero::desktop_io PRIVATE jamzero_miniaudio)
    if(APPLE)
        target_link_libraries(jamzero_desktop PUBLIC "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
    elseif(UNIX)
        find_package(Threads REQUIRED)
        target_link_libraries(jamzero_desktop PUBLIC Threads::Threads ${CMAKE_DL_LIBS} m)
    endif()
    jamzero_target_defaults(jamzero_desktop)

    if(JAMZERO_BUILD_UI AND TARGET jamzero_pugl)
        add_library(jamzero_desktop_window STATIC src/window.cpp src/desktop_backend.cpp)
        add_library(jamzero::desktop_window ALIAS jamzero_desktop_window)
        target_include_directories(jamzero_desktop_window PUBLIC include)
        target_link_libraries(jamzero_desktop_window PUBLIC jamzero::ui jamzero::desktop jamzero_pugl PRIVATE jamzero::desktop_io)
        jamzero_target_defaults(jamzero_desktop_window)
        if(WIN32)
            target_compile_definitions(jamzero_desktop_window PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        elseif(APPLE)
            target_sources(jamzero_desktop_window PRIVATE src/window_mac.mm)
            set_source_files_properties(src/window_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
            target_link_libraries(jamzero_desktop_window PRIVATE "-framework Cocoa")
            target_compile_definitions(jamzero_desktop_window PRIVATE GL_SILENCE_DEPRECATION)
        endif()
    endif()
endif()
set_source_files_properties(src/desktop_backend.cpp PROPERTIES COMPILE_DEFINITIONS "JAMZERO_VERSION=\"${PROJECT_VERSION}\"")
