# UI simulator: the LVGL touchscreen controlling one node of the native simulator.
# The window (Pugl) is optional; without it the headless mode (--tap, --screenshot) still works.
add_executable(ui-sim src/main.cpp src/sim_backend.cpp)
target_link_libraries(ui-sim PRIVATE jamzero::sim jamzero::ui jamzero::desktop_io)
jamzero_target_defaults(ui-sim)

if(TARGET jamzero::desktop_window)
    target_sources(ui-sim PRIVATE src/sim_audio.cpp)
    target_link_libraries(ui-sim PRIVATE jamzero::desktop_window jamzero::desktop)
    target_compile_definitions(ui-sim PRIVATE JAMZERO_HAVE_WINDOW)
    message(STATUS "ui-sim: window enabled")
else()
    message(STATUS "ui-sim: no window library, headless mode only")
endif()
set_source_files_properties(src/sim_backend.cpp PROPERTIES COMPILE_DEFINITIONS "JAMZERO_VERSION=\"${PROJECT_VERSION}\"")
