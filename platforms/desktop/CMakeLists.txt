# Desktop platform (macOS first): the adapters of a real computer, shared by the standalone node and the simulators.
# The portable libraries do not know about it; the window helper (Pugl + OpenGL, vendored) is built with the UI.

# Files on disk, the settings file, PNG files and the live audio rings (no audio device, no window)
find_package(ZLIB REQUIRED)
add_library(audionode_desktop_io STATIC
    src/directory_file_source.cpp
    src/file_browser.cpp
    src/user_package.cpp
    src/file_settings_store.cpp
    src/live_audio.cpp
    src/png_io.cpp
)
add_library(audionode::desktop_io ALIAS audionode_desktop_io)
target_include_directories(audionode_desktop_io PUBLIC include)
target_link_libraries(audionode_desktop_io PUBLIC audionode::audio_core audionode::config audionode::node_runtime ZLIB::ZLIB)
audionode_target_defaults(audionode_desktop_io)

if(AUDIONODE_BUILD_DESKTOP)
    # The standalone node: duplex audio device, real UDP and clock, node runtime
    add_library(audionode_desktop STATIC
        src/desktop_node.cpp
        src/duplex_audio.cpp
        src/audio_session.cpp
    )
    add_library(audionode::desktop ALIAS audionode_desktop)
    target_include_directories(audionode_desktop PUBLIC include)
    target_link_libraries(audionode_desktop PUBLIC audionode::node_runtime audionode::desktop_io PRIVATE audionode_miniaudio)
    if(APPLE)
        target_link_libraries(audionode_desktop PUBLIC "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
    elseif(UNIX)
        find_package(Threads REQUIRED)
        target_link_libraries(audionode_desktop PUBLIC Threads::Threads ${CMAKE_DL_LIBS} m)
    endif()
    audionode_target_defaults(audionode_desktop)

    if(AUDIONODE_BUILD_UI AND TARGET audionode_pugl)
        add_library(audionode_desktop_window STATIC src/window.cpp src/desktop_backend.cpp)
        add_library(audionode::desktop_window ALIAS audionode_desktop_window)
        target_include_directories(audionode_desktop_window PUBLIC include)
        target_link_libraries(audionode_desktop_window PUBLIC audionode::ui audionode::desktop audionode_pugl PRIVATE audionode::desktop_io)
        audionode_target_defaults(audionode_desktop_window)
        if(WIN32)
            target_compile_definitions(audionode_desktop_window PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        elseif(APPLE)
            target_sources(audionode_desktop_window PRIVATE src/window_mac.mm)
            set_source_files_properties(src/window_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
            target_link_libraries(audionode_desktop_window PRIVATE "-framework Cocoa")
            target_compile_definitions(audionode_desktop_window PRIVATE GL_SILENCE_DEPRECATION)
        endif()
    endif()
endif()
