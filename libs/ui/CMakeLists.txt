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

# The fonts of a computer's window, compiled in as byte arrays (the pedal only has the bitmap ones)
if(NOT ESP_PLATFORM)
    set(JAMZERO_UI_FONTS "// Generated from third_party/fonts by libs/ui/CMakeLists.txt\n#pragma once\n")
    foreach(font "kMontserratTtf montserrat-medium" "kFontAwesomeTtf fontawesome5")
        separate_arguments(font)
        list(GET font 0 symbol)
        list(GET font 1 file)
        set(path ${JAMZERO_ROOT}/third_party/fonts/${file}.ttf)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${path})
        file(READ ${path} bytes HEX)
        string(REGEX REPLACE "(................................)" "\\1\n" bytes "${bytes}")
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${bytes}")
        string(APPEND JAMZERO_UI_FONTS "alignas(4) static const unsigned char ${symbol}[] = {\n${bytes}};\n")
    endforeach()
    file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/fonts/jamzero_ui_fonts.h CONTENT "${JAMZERO_UI_FONTS}" @ONLY)
    target_include_directories(jamzero_ui PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/fonts)
endif()
