# Presenter and view model: no LVGL, testable anywhere
add_library(jamzero_ui_core STATIC
    src/presenter.cpp
    src/view_model.cpp
)
add_library(jamzero::ui_core ALIAS jamzero_ui_core)
target_include_directories(jamzero_ui_core PUBLIC include)
target_link_libraries(jamzero_ui_core PUBLIC jamzero::domain PRIVATE jamzero::notices)
jamzero_target_defaults(jamzero_ui_core)

# LVGL 9 screens rendered into a framebuffer
add_library(jamzero_ui STATIC src/ui_view.cpp)
add_library(jamzero::ui ALIAS jamzero_ui)
target_link_libraries(jamzero_ui PUBLIC jamzero::ui_core PRIVATE jamzero_lvgl)
jamzero_target_defaults(jamzero_ui)
