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

# AoO is built from a copy of third_party/aoo (left untouched) with the patches of third_party/patches/aoo applied in
# order: our changes as sent upstream (AoO takes issues, not merge requests). The copy is made again when a patch or
# the vendored version changes. Another AoO checkout can be built instead, as it is, to try a change before sending it.
set(JAMZERO_AOO_DIR "${JAMZERO_ROOT}/third_party/aoo" CACHE PATH "AoO source folder")
if(JAMZERO_AOO_DIR STREQUAL "${JAMZERO_ROOT}/third_party/aoo")
    file(GLOB _aoo_patches ${JAMZERO_ROOT}/third_party/patches/aoo/*.patch)
    list(SORT _aoo_patches)
    set(_aoo_stamp_inputs ${JAMZERO_ROOT}/third_party/VERSIONS.txt ${_aoo_patches})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_aoo_stamp_inputs})
    set(_aoo_stamp "")
    foreach(_f IN LISTS _aoo_stamp_inputs)
        file(SHA256 ${_f} _hash)
        get_filename_component(_name ${_f} NAME)
        string(APPEND _aoo_stamp "${_name} ${_hash}\n")
    endforeach()
    set(_aoo_patched ${CMAKE_BINARY_DIR}/third_party/aoo-src)
    set(_aoo_old_stamp "")
    if(EXISTS ${_aoo_patched}/.jamzero-patches)
        file(READ ${_aoo_patched}/.jamzero-patches _aoo_old_stamp)
    endif()
    if(NOT _aoo_old_stamp STREQUAL _aoo_stamp)
        find_package(Git REQUIRED)
        file(REMOVE_RECURSE ${_aoo_patched})
        file(COPY ${JAMZERO_ROOT}/third_party/aoo/ DESTINATION ${_aoo_patched})
        foreach(_p IN LISTS _aoo_patches)
            # The copy sits inside this repository's build folder: stop git from finding the repository, or it would
            # read the patch's paths from the repository's root
            execute_process(COMMAND ${CMAKE_COMMAND} -E env GIT_CEILING_DIRECTORIES=${CMAKE_BINARY_DIR}/third_party
                                    ${GIT_EXECUTABLE} apply --whitespace=nowarn ${_p}
                            WORKING_DIRECTORY ${_aoo_patched} RESULT_VARIABLE _r ERROR_VARIABLE _e)
            if(NOT _r EQUAL 0)
                file(REMOVE_RECURSE ${_aoo_patched})
                message(FATAL_ERROR "AoO patch ${_p} does not apply to third_party/aoo:\n${_e}")
            endif()
        endforeach()
        file(WRITE ${_aoo_patched}/.jamzero-patches "${_aoo_stamp}")
        list(LENGTH _aoo_patches _n)
        message(STATUS "AoO: third_party/aoo with ${_n} patches from third_party/patches/aoo")
    endif()
    set(_aoo_source ${_aoo_patched})
else()
    set(_aoo_source ${JAMZERO_AOO_DIR})
endif()
# The folder AoO is built from (the patched copy, or JAMZERO_AOO_DIR)
set(JAMZERO_AOO_SOURCE_DIR ${_aoo_source})
add_subdirectory(${_aoo_source} ${CMAKE_BINARY_DIR}/third_party/aoo EXCLUDE_FROM_ALL)
# Under AddressSanitizer AoO's C++ is built with it too: the linker may keep its copy of a std::vector function for our code, and a
# copy that does not keep ASan's container marks makes it report overflows that are not there
if(JAMZERO_SANITIZE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    foreach(_t aoo aoo_oscpack)
        if(TARGET ${_t})
            target_compile_options(${_t} PRIVATE -fsanitize=address -fno-omit-frame-pointer)
        endif()
    endforeach()
endif()
# AoO takes Emscripten for Linux and asks for -pthread, which makes the WebAssembly node a shared-memory module (a page would
# need cross-origin isolation to load it); the web node runs on one thread, and no AoO thread is started without its client
if(EMSCRIPTEN)
    foreach(_target aoo_common aoo)
        foreach(_property INTERFACE_COMPILE_OPTIONS COMPILE_OPTIONS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
            get_target_property(_values ${_target} ${_property})
            if(_values)
                list(FILTER _values EXCLUDE REGEX "pthread")  # also $<LINK_ONLY:-pthread>, how a static library passes it on
                set_target_properties(${_target} PROPERTIES ${_property} "${_values}")
            endif()
        endforeach()
    endforeach()
endif()

# Header-only third-party libraries
add_library(jamzero_doctest INTERFACE)
target_include_directories(jamzero_doctest SYSTEM INTERFACE ${JAMZERO_ROOT}/third_party/doctest)

# minimp3 (CC0 MP3 decoder, single header; the implementation is compiled once in libs/player)
add_library(jamzero_minimp3 INTERFACE)
target_include_directories(jamzero_minimp3 SYSTEM INTERFACE ${JAMZERO_ROOT}/third_party/minimp3)

# RtAudio (MIT-like): one audio system per platform. The ASIO files of its repository are Steinberg's and are not vendored.
if(JAMZERO_BUILD_DESKTOP)
    add_library(jamzero_rtaudio STATIC ${JAMZERO_ROOT}/third_party/rtaudio/RtAudio.cpp)
    target_include_directories(jamzero_rtaudio SYSTEM PUBLIC ${JAMZERO_ROOT}/third_party/rtaudio)
    target_compile_features(jamzero_rtaudio PUBLIC cxx_std_17)
    if(WIN32)
        target_compile_definitions(jamzero_rtaudio PRIVATE __WINDOWS_WASAPI__ NOMINMAX _USE_MATH_DEFINES)
        target_compile_options(jamzero_rtaudio PRIVATE /EHsc /w)
        target_link_libraries(jamzero_rtaudio PRIVATE ksuser mfplat mfuuid wmcodecdspuuid winmm ole32)
    else()
        target_compile_options(jamzero_rtaudio PRIVATE -w)
        find_package(Threads REQUIRED)
        target_link_libraries(jamzero_rtaudio PUBLIC Threads::Threads)
        if(APPLE)
            target_compile_definitions(jamzero_rtaudio PRIVATE __MACOSX_CORE__ UNICODE)  # UNICODE: device names in UTF-8
            target_link_libraries(jamzero_rtaudio PUBLIC "-framework CoreAudio" "-framework CoreFoundation")
        else()
            # Without the ALSA headers the node builds, with no audio device (--no-audio)
            find_package(ALSA)
            if(ALSA_FOUND)
                target_compile_definitions(jamzero_rtaudio PRIVATE __LINUX_ALSA__)
                target_link_libraries(jamzero_rtaudio PRIVATE ALSA::ALSA)
            else()
                target_compile_definitions(jamzero_rtaudio PRIVATE __RTAUDIO_DUMMY__)
            endif()
        endif()
    endif()
endif()

add_library(jamzero_json INTERFACE)
target_include_directories(jamzero_json SYSTEM INTERFACE ${JAMZERO_ROOT}/third_party)

# PFFFT (single precision real FFT): SIMD on x86 (SSE), ARM (NEON) and RISC-V (RVV), portable C elsewhere
add_library(jamzero_pffft STATIC
    ${JAMZERO_ROOT}/third_party/pffft/src/pffft.c
    ${JAMZERO_ROOT}/third_party/pffft/src/pffft_common.c
)
target_include_directories(jamzero_pffft
    SYSTEM PUBLIC ${JAMZERO_ROOT}/third_party/pffft/include
    PRIVATE ${JAMZERO_ROOT}/third_party/pffft/src ${JAMZERO_ROOT}/third_party/pffft/include/pffft)
target_compile_definitions(jamzero_pffft PRIVATE _USE_MATH_DEFINES PFFFT_SCALVEC_ENABLED=1)
target_compile_definitions(jamzero_pffft PUBLIC PFFFT_STATIC_DEFINE)  # else its header says dllimport on Windows
set_target_properties(jamzero_pffft PROPERTIES POSITION_INDEPENDENT_CODE ON)

# LVGL 9 (touchscreen UI): every source file of the vendored copy, configured by libs/ui/lvgl_conf/lv_conf.h
if(JAMZERO_BUILD_UI)
    file(GLOB_RECURSE JAMZERO_LVGL_SOURCES CONFIGURE_DEPENDS ${JAMZERO_ROOT}/third_party/lvgl/src/*.c)
    add_library(jamzero_lvgl STATIC ${JAMZERO_LVGL_SOURCES})
    target_include_directories(jamzero_lvgl SYSTEM PUBLIC ${JAMZERO_ROOT}/third_party/lvgl ${JAMZERO_ROOT}/libs/ui/lvgl_conf)
    target_compile_definitions(jamzero_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)
    if(NOT ESP_PLATFORM)
        # A computer: fonts at the density of its display, and a pool for them and for several plugin editors
        target_compile_definitions(jamzero_lvgl PUBLIC JAMZERO_LVGL_POOL_BYTES=4194304 JAMZERO_SCALABLE_FONTS=1)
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
