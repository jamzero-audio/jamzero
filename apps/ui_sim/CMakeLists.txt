# UI simulator: the LVGL touchscreen controlling one node of the native simulator.
# The SDL2 window is optional; without it the headless mode (--tap, --screenshot) still works.
add_executable(ui-sim src/main.cpp src/sim_backend.cpp)
target_link_libraries(ui-sim PRIVATE audionode::sim audionode::ui audionode::desktop_io)
audionode_target_defaults(ui-sim)

find_package(SDL2 CONFIG QUIET)
if(TARGET SDL2::SDL2 AND TARGET audionode::desktop_window)
    target_sources(ui-sim PRIVATE src/sim_audio.cpp)
    target_link_libraries(ui-sim PRIVATE SDL2::SDL2 audionode::desktop_window audionode::desktop)
    target_compile_definitions(ui-sim PRIVATE AUDIONODE_HAVE_SDL2)
    message(STATUS "ui-sim: SDL2 window enabled")
else()
    message(STATUS "ui-sim: SDL2 or the desktop window library not found, headless mode only")
endif()
