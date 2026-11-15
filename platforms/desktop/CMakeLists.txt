# Platform layer of the standalone desktop node (macOS first): duplex audio device, real UDP and clock, node runtime.
# The portable libraries do not know about it; the SDL window helper is built only with SDL2 and the UI.
add_library(audionode_desktop STATIC
    src/desktop_node.cpp
    src/duplex_audio.cpp
)
add_library(audionode::desktop ALIAS audionode_desktop)
target_include_directories(audionode_desktop PUBLIC include)
target_link_libraries(audionode_desktop PUBLIC audionode::node_runtime audionode::host PRIVATE audionode_miniaudio)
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
        target_link_libraries(audionode_desktop_window PUBLIC audionode::ui PRIVATE audionode::host SDL2::SDL2)
        audionode_target_defaults(audionode_desktop_window)
    endif()
endif()
