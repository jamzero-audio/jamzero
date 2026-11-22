# Vendored third-party dependencies (versions pinned in third_party/VERSIONS.txt)

# Repository root; the ESP-IDF project sets it because CMAKE_SOURCE_DIR is its own directory there
if(NOT DEFINED AUDIONODE_ROOT)
    set(AUDIONODE_ROOT ${CMAKE_SOURCE_DIR})
endif()

# AoO (Audio over OSC): only the source/sink library, no Opus, no examples
set(AOO_USE_OPUS OFF CACHE BOOL "" FORCE)
set(AOO_NET OFF CACHE BOOL "" FORCE)
set(AOO_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(AOO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(AOO_BUILD_SERVER OFF CACHE BOOL "" FORCE)
set(AOO_BUILD_DOCUMENTATION OFF CACHE BOOL "" FORCE)
set(AOO_BUILD_PD_EXTERNAL OFF CACHE BOOL "" FORCE)
set(AOO_BUILD_SC_EXTENSION OFF CACHE BOOL "" FORCE)
set(AOO_INSTALL_LIBRARY OFF CACHE BOOL "" FORCE)
set(AOO_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(AOO_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(AOO_LOG_LEVEL "Warning" CACHE STRING "" FORCE)
# Host libs must be built as static libraries
set(BUILD_SHARED_LIBS OFF)

add_subdirectory(${AUDIONODE_ROOT}/third_party/aoo ${CMAKE_BINARY_DIR}/third_party/aoo EXCLUDE_FROM_ALL)

# Header-only third-party libraries
add_library(audionode_doctest INTERFACE)
target_include_directories(audionode_doctest SYSTEM INTERFACE ${AUDIONODE_ROOT}/third_party/doctest)

# minimp3 (CC0 MP3 decoder, single header; the implementation is compiled once in libs/player)
add_library(audionode_minimp3 INTERFACE)
target_include_directories(audionode_minimp3 SYSTEM INTERFACE ${AUDIONODE_ROOT}/third_party/minimp3)

# miniaudio (public domain / MIT-0, single header; the implementation is compiled once in platforms/desktop)
add_library(audionode_miniaudio INTERFACE)
target_include_directories(audionode_miniaudio SYSTEM INTERFACE ${AUDIONODE_ROOT}/third_party/miniaudio)

add_library(audionode_json INTERFACE)
target_include_directories(audionode_json SYSTEM INTERFACE ${AUDIONODE_ROOT}/third_party)

# RTNeural (header-only use; the vendored copy is pinned in third_party/VERSIONS.txt).
# STL is the portable backend that also targets the ESP32-P4; EIGEN is a faster host-only option.
set(AUDIONODE_RTNEURAL_BACKEND "STL" CACHE STRING "RTNeural backend: STL or EIGEN")
set_property(CACHE AUDIONODE_RTNEURAL_BACKEND PROPERTY STRINGS STL EIGEN)
set(AUDIONODE_RTNEURAL_DIR ${AUDIONODE_ROOT}/third_party/RTNeural)

add_library(audionode_rtneural INTERFACE)
target_include_directories(audionode_rtneural SYSTEM INTERFACE
    ${AUDIONODE_RTNEURAL_DIR}
    ${AUDIONODE_RTNEURAL_DIR}/RTNeural
    ${AUDIONODE_RTNEURAL_DIR}/modules/json
)
target_compile_definitions(audionode_rtneural INTERFACE RTNEURAL_DEFAULT_ALIGNMENT=16)
if(AUDIONODE_RTNEURAL_BACKEND STREQUAL "EIGEN")
    target_compile_definitions(audionode_rtneural INTERFACE RTNEURAL_USE_EIGEN=1)
    target_include_directories(audionode_rtneural SYSTEM INTERFACE ${AUDIONODE_RTNEURAL_DIR}/modules/Eigen)
elseif(NOT AUDIONODE_RTNEURAL_BACKEND STREQUAL "STL")
    message(FATAL_ERROR "AUDIONODE_RTNEURAL_BACKEND must be STL or EIGEN")
endif()
message(STATUS "RTNeural backend: ${AUDIONODE_RTNEURAL_BACKEND}")

# PFFFT (single precision real FFT): SIMD on x86 (SSE), ARM (NEON) and RISC-V (RVV), portable C elsewhere
add_library(audionode_pffft STATIC
    ${AUDIONODE_ROOT}/third_party/pffft/src/pffft.c
    ${AUDIONODE_ROOT}/third_party/pffft/src/pffft_common.c
)
target_include_directories(audionode_pffft
    SYSTEM PUBLIC ${AUDIONODE_ROOT}/third_party/pffft/include
    PRIVATE ${AUDIONODE_ROOT}/third_party/pffft/src ${AUDIONODE_ROOT}/third_party/pffft/include/pffft)
target_compile_definitions(audionode_pffft PRIVATE _USE_MATH_DEFINES PFFFT_SCALVEC_ENABLED=1)
set_target_properties(audionode_pffft PROPERTIES POSITION_INDEPENDENT_CODE ON)

# LVGL 9 (touchscreen UI): every source file of the vendored copy, configured by libs/ui/lvgl_conf/lv_conf.h
if(AUDIONODE_BUILD_UI)
    file(GLOB_RECURSE AUDIONODE_LVGL_SOURCES CONFIGURE_DEPENDS ${AUDIONODE_ROOT}/third_party/lvgl/src/*.c)
    add_library(audionode_lvgl STATIC ${AUDIONODE_LVGL_SOURCES})
    target_include_directories(audionode_lvgl SYSTEM PUBLIC ${AUDIONODE_ROOT}/third_party/lvgl ${AUDIONODE_ROOT}/libs/ui/lvgl_conf)
    target_compile_definitions(audionode_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)
    if(AUDIONODE_BUILD_PLUGIN)
        target_compile_definitions(audionode_lvgl PUBLIC AUDIONODE_LVGL_POOL_BYTES=4194304)  # several editors share it
    endif()
    set_target_properties(audionode_lvgl PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99)
endif()

# Pugl (ISC): native window or plugin view with an OpenGL context, used by the desktop window (platforms/desktop).
# Only the GL and stub backends are vendored; the Objective-C classes get a project prefix so that two Pugl copies
# (another plugin in the same host) never clash.
if(AUDIONODE_BUILD_UI AND AUDIONODE_BUILD_DESKTOP)
    set(AUDIONODE_PUGL_DIR ${AUDIONODE_ROOT}/third_party/pugl)
    if(APPLE)
        enable_language(OBJC)
        add_library(audionode_pugl STATIC
            ${AUDIONODE_PUGL_DIR}/src/common.c ${AUDIONODE_PUGL_DIR}/src/internal.c
            ${AUDIONODE_PUGL_DIR}/src/mac.m ${AUDIONODE_PUGL_DIR}/src/mac_gl.m ${AUDIONODE_PUGL_DIR}/src/mac_stub.m)
        target_compile_definitions(audionode_pugl PRIVATE GL_SILENCE_DEPRECATION
            PuglWrapperView=AudioNodePuglWrapperView PuglWindow=AudioNodePuglWindow
            PuglWindowDelegate=AudioNodePuglWindowDelegate PuglApplicationDelegate=AudioNodePuglApplicationDelegate
            PuglOpenGLView=AudioNodePuglOpenGLView PuglStubView=AudioNodePuglStubView)
        target_link_libraries(audionode_pugl PUBLIC "-framework Cocoa" "-framework OpenGL" "-framework CoreVideo")
    elseif(WIN32)
        add_library(audionode_pugl STATIC
            ${AUDIONODE_PUGL_DIR}/src/common.c ${AUDIONODE_PUGL_DIR}/src/internal.c
            ${AUDIONODE_PUGL_DIR}/src/win.c ${AUDIONODE_PUGL_DIR}/src/win_gl.c ${AUDIONODE_PUGL_DIR}/src/win_stub.c)
        target_compile_definitions(audionode_pugl PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(audionode_pugl PUBLIC opengl32 dwmapi gdi32 shell32 shlwapi user32)
    else()
        find_package(X11)
        find_package(OpenGL)
        if(X11_FOUND AND OPENGL_FOUND)
            add_library(audionode_pugl STATIC
                ${AUDIONODE_PUGL_DIR}/src/common.c ${AUDIONODE_PUGL_DIR}/src/internal.c
                ${AUDIONODE_PUGL_DIR}/src/x11.c ${AUDIONODE_PUGL_DIR}/src/x11_gl.c ${AUDIONODE_PUGL_DIR}/src/x11_stub.c)
            target_compile_definitions(audionode_pugl PRIVATE _POSIX_C_SOURCE=200809L USE_XCURSOR=0 USE_XRANDR=0 USE_XSYNC=0)
            target_link_libraries(audionode_pugl PUBLIC ${X11_LIBRARIES} OpenGL::GL)
        endif()
    endif()
    if(TARGET audionode_pugl)
        target_include_directories(audionode_pugl SYSTEM PUBLIC ${AUDIONODE_PUGL_DIR}/include)
        target_compile_definitions(audionode_pugl PUBLIC PUGL_STATIC PRIVATE PUGL_INTERNAL)
        set_target_properties(audionode_pugl PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99)
        if(NOT MSVC)
            target_compile_options(audionode_pugl PRIVATE -w)
        endif()
    endif()
endif()
