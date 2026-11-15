# The portable libraries are built by the repository's own CMake files; only the platform layer is IDF specific
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    get_filename_component(AUDIONODE_ROOT ${CMAKE_CURRENT_LIST_DIR}/../../.. ABSOLUTE)
    set(CMAKE_CXX_STANDARD 17)
    set(AUDIONODE_WITH_RTNEURAL OFF CACHE BOOL "" FORCE)
    # int16 WaveNet models run on the PIE kernels of wavenet_int16_pie.cpp (the portable int16 kernel is about 5x slower than float32 here)
    set(AUDIONODE_WAVENET_INT16 ON CACHE BOOL "" FORCE)

    # IDF only optimizes its own components; the portable libraries need the same release flags as the host build
    add_compile_options(-O3 -DNDEBUG)

    include(${AUDIONODE_ROOT}/cmake/AudioNodeOptions.cmake)
    include(${AUDIONODE_ROOT}/cmake/ThirdParty.cmake)
    foreach(lib audio_core metrics domain dsp guitar config player tuner audiobus audio_device network_aoo node_runtime)
        add_subdirectory(${AUDIONODE_ROOT}/libs/${lib} ${CMAKE_BINARY_DIR}/audionode/${lib})
    endforeach()
endif()

idf_component_register(SRCS "main.cpp" "esp_platform.cpp" "esp_shield.cpp" "wavenet_int16_pie.cpp" "resample_pie.cpp" INCLUDE_DIRS "." "${CMAKE_CURRENT_LIST_DIR}/../../../libs/guitar/src" REQUIRES lwip esp_eth esp_netif esp_event pthread esp_timer esp_hw_support esp_system fatfs heap esp_driver_i2c esp_driver_i2s esp_driver_gpio)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    # AoO includes the BSD socket headers (for address types); lwIP provides them on the target
    foreach(t aoo aoo_common aoo_oscpack)
        if(TARGET ${t})
            get_target_property(type ${t} TYPE)
            if(NOT type STREQUAL "INTERFACE_LIBRARY")
                target_link_libraries(${t} PRIVATE idf::lwip)
                target_compile_options(${t} PRIVATE -include ${CMAKE_CURRENT_LIST_DIR}/../compat/aoo_lwip_compat.h)
            endif()
        endif()
    endforeach()
    target_link_libraries(${COMPONENT_LIB} PRIVATE audionode::node_runtime audionode::audio_device)
endif()

# The package is a plain directory of files; here it is baked into a read-only FAT partition
fatfs_create_rawflash_image(package ${CMAKE_CURRENT_LIST_DIR}/../../../tests/fixtures/packages/p4bench FLASH_IN_PROJECT PRESERVE_TIME)
