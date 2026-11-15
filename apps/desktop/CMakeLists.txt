# Standalone desktop node: a real Audio Node (real audio device, UDP and clock) with the touchscreen UI in a window.
# Without SDL2 or the UI it runs headless.
add_executable(audio-node main.cpp)
target_link_libraries(audio-node PRIVATE audionode::desktop)
audionode_target_defaults(audio-node)

if(AUDIONODE_BUILD_UI AND TARGET audionode::desktop_window)
    target_sources(audio-node PRIVATE desktop_backend.cpp)
    target_link_libraries(audio-node PRIVATE audionode::desktop_window audionode::ui)
    target_compile_definitions(audio-node PRIVATE AUDIONODE_DESKTOP_WINDOW)
    message(STATUS "audio-node: window enabled")
else()
    message(STATUS "audio-node: no SDL2 or UI, headless only")
endif()
