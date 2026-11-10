# Presenter and view model: no LVGL, testable anywhere
add_library(audionode_ui_core STATIC
    src/presenter.cpp
    src/view_model.cpp
)
add_library(audionode::ui_core ALIAS audionode_ui_core)
target_include_directories(audionode_ui_core PUBLIC include)
target_link_libraries(audionode_ui_core PUBLIC audionode::domain)
audionode_target_defaults(audionode_ui_core)

# LVGL 9 screens rendered into a framebuffer
add_library(audionode_ui STATIC src/ui_view.cpp)
add_library(audionode::ui ALIAS audionode_ui)
target_link_libraries(audionode_ui PUBLIC audionode::ui_core PRIVATE audionode_lvgl)
audionode_target_defaults(audionode_ui)
