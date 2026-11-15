# Desktop platform (macOS first): the adapters of a real computer, shared by the standalone node and the simulators.
# The portable libraries do not know about it; the SDL window helper is built only with SDL2 and the UI.

# Files on disk, the settings file, PNG files and the live audio rings (no audio device, no window)
find_package(ZLIB REQUIRED)
add_library(audionode_desktop_io STATIC
    src/directory_file_source.cpp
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

    if(AUDIONODE_BUILD_UI)
        find_package(SDL2 CONFIG QUIET)
        if(TARGET SDL2::SDL2)
            add_library(audionode_desktop_window STATIC src/sdl_window.cpp)
            add_library(audionode::desktop_window ALIAS audionode_desktop_window)
            target_include_directories(audionode_desktop_window PUBLIC include)
            target_link_libraries(audionode_desktop_window PUBLIC audionode::ui PRIVATE audionode::desktop_io SDL2::SDL2)
            audionode_target_defaults(audionode_desktop_window)
        endif()
    endif()
endif()
