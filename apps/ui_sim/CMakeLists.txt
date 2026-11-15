# UI simulator: the LVGL touchscreen controlling one node of the native simulator.
# The SDL2 window is optional; without it the headless mode (--tap, --screenshot) still works.
add_executable(ui-sim src/main.cpp src/sim_backend.cpp)
target_link_libraries(ui-sim PRIVATE audionode::sim audionode::ui audionode::host)
audionode_target_defaults(ui-sim)

find_package(SDL2 CONFIG QUIET)
if(TARGET SDL2::SDL2)
    target_sources(ui-sim PRIVATE src/sdl_audio.cpp src/device_buffer.cpp)
    if(APPLE)
        target_link_libraries(ui-sim PRIVATE "-framework CoreAudio" "-framework CoreFoundation")
    endif()
    target_link_libraries(ui-sim PRIVATE SDL2::SDL2)
    target_compile_definitions(ui-sim PRIVATE AUDIONODE_HAVE_SDL2)
    message(STATUS "ui-sim: SDL2 window enabled")
else()
    message(STATUS "ui-sim: SDL2 not found, headless mode only")
endif()
