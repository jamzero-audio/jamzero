# UI simulator: the LVGL touchscreen controlling one node of the native simulator.
# The window (Pugl) is optional; without it the headless mode (--tap, --screenshot) still works.
add_executable(ui-sim src/main.cpp src/sim_backend.cpp)
target_link_libraries(ui-sim PRIVATE audionode::sim audionode::ui audionode::desktop_io)
audionode_target_defaults(ui-sim)

if(TARGET audionode::desktop_window)
    target_sources(ui-sim PRIVATE src/sim_audio.cpp)
    target_link_libraries(ui-sim PRIVATE audionode::desktop_window audionode::desktop)
    target_compile_definitions(ui-sim PRIVATE AUDIONODE_HAVE_WINDOW)
    message(STATUS "ui-sim: window enabled")
else()
    message(STATUS "ui-sim: no window library, headless mode only")
endif()
