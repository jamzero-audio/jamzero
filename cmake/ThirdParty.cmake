# Vendored third-party dependencies (versions pinned in third_party/VERSIONS.txt)

# Repository root; the ESP-IDF project sets it because CMAKE_SOURCE_DIR is its own directory there
if(NOT DEFINED JAMZERO_ROOT)
    set(JAMZERO_ROOT ${CMAKE_SOURCE_DIR})
endif()

# AoO (Audio over OSC): the source/sink library, no Opus, no examples. JAMZERO_AOO_NET adds AoO's client (rooms on an AoO
# server, NAT traversal: see network::RoomServerClient), and on the host AoO's server too, which the tests run in process
option(JAMZERO_AOO_NET "Build AoO's network client (Internet rooms)" ON)
set(AOO_USE_OPUS OFF CACHE BOOL "" FORCE)
set(AOO_NET ${JAMZERO_AOO_NET} CACHE BOOL "" FORCE)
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

# Another AoO checkout can be built instead of the vendored one, to try a change to AoO before proposing it upstream
set(JAMZERO_AOO_DIR "${JAMZERO_ROOT}/third_party/aoo" CACHE PATH "AoO source folder")
add_subdirectory(${JAMZERO_AOO_DIR} ${CMAKE_BINARY_DIR}/third_party/aoo EXCLUDE_FROM_ALL)
# Single precision in AoO's resampler and int24 encoder (third_party/patches/aoo): the two patched files replace AoO's own,
# third_party/aoo stays untouched. Only for the vendored AoO (another checkout carries its own changes).
option(JAMZERO_AOO_SINGLE_PRECISION "Build AoO's resampler and int24 encoder without double arithmetic per sample" ON)
if(JAMZERO_AOO_SINGLE_PRECISION AND JAMZERO_AOO_DIR STREQUAL "${JAMZERO_ROOT}/third_party/aoo")
    set(_aoo_patched ${JAMZERO_ROOT}/third_party/patches/aoo/src)
    get_target_property(_aoo_sources aoo SOURCES)
    list(TRANSFORM _aoo_sources REPLACE "^src/resampler\\.cpp$" "${_aoo_patched}/resampler.cpp")
    list(TRANSFORM _aoo_sources REPLACE "^src/codec/pcm\\.cpp$" "${_aoo_patched}/codec/pcm.cpp")
    set_target_properties(aoo PROPERTIES SOURCES "${_aoo_sources}")
    # Their includes are relative to AoO's src and src/codec folders
    target_include_directories(aoo PRIVATE ${JAMZERO_AOO_DIR}/aoo/src ${JAMZERO_AOO_DIR}/aoo/src/codec)
endif()

# Header-only third-party libraries
add_library(jamzero_doctest INTERFACE)
target_include_directories(jamzero_doctest SYSTEM INTERFACE ${JAMZERO_ROOT}/third_party/doctest)

# minimp3 (CC0 MP3 decoder, single header; the implementation is compiled once in libs/player)
add_library(jamzero_minimp3 INTERFACE)
target_include_directories(jamzero_minimp3 SYSTEM INTERFACE ${JAMZERO_ROOT}/third_party/minimp3)

# miniaudio (public domain / MIT-0, single header; the implementation is compiled once in platforms/desktop)
add_library(jamzero_miniaudio INTERFACE)
target_include_directories(jamzero_miniaudio SYSTEM INTERFACE ${JAMZERO_ROOT}/third_party/miniaudio)

add_library(jamzero_json INTERFACE)
target_include_directories(jamzero_json SYSTEM INTERFACE ${JAMZERO_ROOT}/third_party)

# RTNeural (header-only use; the vendored copy is pinned in third_party/VERSIONS.txt).
# STL is the portable backend that also targets the ESP32-P4; EIGEN is a faster host-only option.
set(JAMZERO_RTNEURAL_BACKEND "STL" CACHE STRING "RTNeural backend: STL or EIGEN")
set_property(CACHE JAMZERO_RTNEURAL_BACKEND PROPERTY STRINGS STL EIGEN)
set(JAMZERO_RTNEURAL_DIR ${JAMZERO_ROOT}/third_party/RTNeural)

add_library(jamzero_rtneural INTERFACE)
target_include_directories(jamzero_rtneural SYSTEM INTERFACE
    ${JAMZERO_RTNEURAL_DIR}
    ${JAMZERO_RTNEURAL_DIR}/RTNeural
    ${JAMZERO_RTNEURAL_DIR}/modules/json
)
target_compile_definitions(jamzero_rtneural INTERFACE RTNEURAL_DEFAULT_ALIGNMENT=16)
if(JAMZERO_RTNEURAL_BACKEND STREQUAL "EIGEN")
    target_compile_definitions(jamzero_rtneural INTERFACE RTNEURAL_USE_EIGEN=1)
    target_include_directories(jamzero_rtneural SYSTEM INTERFACE ${JAMZERO_RTNEURAL_DIR}/modules/Eigen)
elseif(NOT JAMZERO_RTNEURAL_BACKEND STREQUAL "STL")
    message(FATAL_ERROR "JAMZERO_RTNEURAL_BACKEND must be STL or EIGEN")
endif()
message(STATUS "RTNeural backend: ${JAMZERO_RTNEURAL_BACKEND}")

# PFFFT (single precision real FFT): SIMD on x86 (SSE), ARM (NEON) and RISC-V (RVV), portable C elsewhere
add_library(jamzero_pffft STATIC
    ${JAMZERO_ROOT}/third_party/pffft/src/pffft.c
    ${JAMZERO_ROOT}/third_party/pffft/src/pffft_common.c
)
target_include_directories(jamzero_pffft
    SYSTEM PUBLIC ${JAMZERO_ROOT}/third_party/pffft/include
    PRIVATE ${JAMZERO_ROOT}/third_party/pffft/src ${JAMZERO_ROOT}/third_party/pffft/include/pffft)
target_compile_definitions(jamzero_pffft PRIVATE _USE_MATH_DEFINES PFFFT_SCALVEC_ENABLED=1)
set_target_properties(jamzero_pffft PROPERTIES POSITION_INDEPENDENT_CODE ON)

# LVGL 9 (touchscreen UI): every source file of the vendored copy, configured by libs/ui/lvgl_conf/lv_conf.h
if(JAMZERO_BUILD_UI)
    file(GLOB_RECURSE JAMZERO_LVGL_SOURCES CONFIGURE_DEPENDS ${JAMZERO_ROOT}/third_party/lvgl/src/*.c)
    add_library(jamzero_lvgl STATIC ${JAMZERO_LVGL_SOURCES})
    target_include_directories(jamzero_lvgl SYSTEM PUBLIC ${JAMZERO_ROOT}/third_party/lvgl ${JAMZERO_ROOT}/libs/ui/lvgl_conf)
    target_compile_definitions(jamzero_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)
    if(JAMZERO_BUILD_PLUGIN)
        target_compile_definitions(jamzero_lvgl PUBLIC JAMZERO_LVGL_POOL_BYTES=4194304)  # several editors share it
    endif()
    set_target_properties(jamzero_lvgl PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99)
endif()

# Pugl (ISC): native window or plugin view with an OpenGL context, used by the desktop window (platforms/desktop).
# Only the GL and stub backends are vendored; the Objective-C classes get a project prefix so that two Pugl copies
# (another plugin in the same host) never clash.
if(JAMZERO_BUILD_UI AND JAMZERO_BUILD_DESKTOP)
    set(JAMZERO_PUGL_DIR ${JAMZERO_ROOT}/third_party/pugl)
    if(APPLE)
        enable_language(OBJC)
        add_library(jamzero_pugl STATIC
            ${JAMZERO_PUGL_DIR}/src/common.c ${JAMZERO_PUGL_DIR}/src/internal.c
            ${JAMZERO_PUGL_DIR}/src/mac.m ${JAMZERO_PUGL_DIR}/src/mac_gl.m ${JAMZERO_PUGL_DIR}/src/mac_stub.m)
        target_compile_definitions(jamzero_pugl PRIVATE GL_SILENCE_DEPRECATION
            PuglWrapperView=JamZeroPuglWrapperView PuglWindow=JamZeroPuglWindow
            PuglWindowDelegate=JamZeroPuglWindowDelegate PuglApplicationDelegate=JamZeroPuglApplicationDelegate
            PuglOpenGLView=JamZeroPuglOpenGLView PuglStubView=JamZeroPuglStubView)
        target_link_libraries(jamzero_pugl PUBLIC "-framework Cocoa" "-framework OpenGL" "-framework CoreVideo")
    elseif(WIN32)
        add_library(jamzero_pugl STATIC
            ${JAMZERO_PUGL_DIR}/src/common.c ${JAMZERO_PUGL_DIR}/src/internal.c
            ${JAMZERO_PUGL_DIR}/src/win.c ${JAMZERO_PUGL_DIR}/src/win_gl.c ${JAMZERO_PUGL_DIR}/src/win_stub.c)
        target_compile_definitions(jamzero_pugl PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(jamzero_pugl PUBLIC opengl32 dwmapi gdi32 shell32 shlwapi user32)
    else()
        find_package(X11)
        find_package(OpenGL)
        if(X11_FOUND AND OPENGL_FOUND)
            add_library(jamzero_pugl STATIC
                ${JAMZERO_PUGL_DIR}/src/common.c ${JAMZERO_PUGL_DIR}/src/internal.c
                ${JAMZERO_PUGL_DIR}/src/x11.c ${JAMZERO_PUGL_DIR}/src/x11_gl.c ${JAMZERO_PUGL_DIR}/src/x11_stub.c)
            target_compile_definitions(jamzero_pugl PRIVATE _POSIX_C_SOURCE=200809L USE_XCURSOR=0 USE_XRANDR=0 USE_XSYNC=0)
            target_link_libraries(jamzero_pugl PUBLIC ${X11_LIBRARIES} OpenGL::GL)
        endif()
    endif()
    if(TARGET jamzero_pugl)
        target_include_directories(jamzero_pugl SYSTEM PUBLIC ${JAMZERO_PUGL_DIR}/include)
        target_compile_definitions(jamzero_pugl PUBLIC PUGL_STATIC PRIVATE PUGL_INTERNAL)
        set_target_properties(jamzero_pugl PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 99)
        if(NOT MSVC)
            target_compile_options(jamzero_pugl PRIVATE -w)
        endif()
    endif()
endif()
