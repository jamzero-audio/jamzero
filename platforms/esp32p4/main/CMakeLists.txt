# The portable libraries are built by the repository's own CMake files; only the platform layer is IDF specific
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    get_filename_component(JAMZERO_ROOT ${CMAKE_CURRENT_LIST_DIR}/../../.. ABSOLUTE)
    set(CMAKE_CXX_STANDARD 17)
    # int16 WaveNet models run on the PIE kernels of wavenet_int16_pie.cpp (the portable int16 kernel is about 5x slower than float32 here)
    set(JAMZERO_WAVENET_INT16 ON CACHE BOOL "" FORCE)
    # AoO's client: rooms on an AoO server over the Internet (relay.jamzero.audio)
    set(JAMZERO_AOO_NET ON CACHE BOOL "" FORCE)
    # Every AoO allocation goes to PSRAM (aooPsramAlloc in main.cpp): its blocks are under the 1024-byte threshold of
    # CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL, so a stereo stream took about 100 KiB of internal RAM and a mode change ran it out
    set(AOO_CUSTOM_ALLOCATOR ON CACHE BOOL "" FORCE)
    # The Fuzz Maker's full circuit solver takes 95 to 114% of a core here: the firmware runs the light engine (37 to 54% in the emulator)
    set(JAMZERO_FUZZ_MAKER ON CACHE BOOL "" FORCE)
    set(JAMZERO_FUZZ_MAKER_LIGHT ON CACHE BOOL "" FORCE)
    # The LVGL touchscreen UI on the DSI panel (esp_ui.cpp)
    set(JAMZERO_BUILD_UI ON CACHE BOOL "" FORCE)

    # IDF only optimizes its own components; the portable libraries need the same release flags as the host build
    add_compile_options(-O3 -DNDEBUG)

    include(${JAMZERO_ROOT}/cmake/JamZeroOptions.cmake)
    include(${JAMZERO_ROOT}/cmake/ThirdParty.cmake)
    foreach(lib audio_core metrics crypto update domain dsp guitar config player tuner audiobus audio_device network_aoo node_runtime control notices ui)
        add_subdirectory(${JAMZERO_ROOT}/libs/${lib} ${CMAKE_BINARY_DIR}/jamzero/${lib})
    endforeach()
endif()

idf_component_register(SRCS "main.cpp" "esp_platform.cpp" "esp_shield.cpp" "wavenet_int16_pie.cpp" "fir_amp_stage_p4.cpp" "resample_pie.cpp" "esp_control.cpp" "esp_raw_udp.cpp" "esp_commands.cpp" "esp_display.cpp" "esp_ui.cpp" "esp_update.cpp" INCLUDE_DIRS "." "${CMAKE_CURRENT_LIST_DIR}/../../../libs/guitar/src" REQUIRES lwip esp_eth esp_netif esp_event pthread esp_timer esp_hw_support esp_system fatfs heap esp_driver_i2c esp_driver_i2s esp_driver_gpio sdmmc esp_driver_sdmmc esp_driver_uart esp_lcd esp_mm nvs_flash app_update esp_app_format esp_partition esp_http_client mbedtls)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    # AoO includes the BSD socket headers (for address types); lwIP provides them on the target
    foreach(t aoo aoo_common aoo_oscpack)
        if(TARGET ${t})
            get_target_property(type ${t} TYPE)
            if(NOT type STREQUAL "INTERFACE_LIBRARY")
                target_link_libraries(${t} PRIVATE idf::lwip idf::esp_system)
                # AoO's own ESP-IDF branches (esp_random for ids; the 64-bit atomics come from ESP-IDF, patch 0002)
                target_compile_definitions(${t} PRIVATE ESP_PLATFORM)
                target_compile_options(${t} PRIVATE -include ${CMAKE_CURRENT_LIST_DIR}/../compat/aoo_lwip_compat.h)
            endif()
        endif()
    endforeach()
    if(JAMZERO_AOO_NET)
        # No AoO server on the board
        get_target_property(aoo_sources aoo SOURCES)
        list(FILTER aoo_sources EXCLUDE REGEX "src/net/(server|tcp_server)\\.cpp$")
        set_target_properties(aoo PROPERTIES SOURCES "${aoo_sources}")
    endif()
    # LVGL is configured by lv_conf.h alone, not by ESP-IDF's Kconfig (its ESP_PLATFORM path would read sdkconfig.h)
    target_compile_definitions(jamzero_lvgl PUBLIC "LV_CONF_KCONFIG_EXTERNAL_INCLUDE=<stddef.h>")
    target_link_libraries(${COMPONENT_LIB} PRIVATE jamzero::node_runtime jamzero::audio_device jamzero::control jamzero::ui jamzero::update)
    # The control server includes the BSD socket headers, which lwIP provides on the target
    target_link_libraries(jamzero_control PRIVATE idf::lwip)
    # So does the room server client (network::RoomServerClient)
    target_link_libraries(jamzero_network_aoo PRIVATE idf::lwip)
    # The room encryption's SHA-256, HMAC, HKDF and random numbers: PSA Crypto (the SHA engine, the TRNG)
    target_link_libraries(jamzero_crypto PRIVATE idf::mbedtls)
    target_link_libraries(jamzero_crypto_vendor PRIVATE idf::esp_system)
endif()

# FreeRTOS objects go to PSRAM when internal RAM is short (esp_platform.cpp)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=pvPortMalloc")

# The package is a plain directory of files; here it is baked into a read-only FAT partition (-DJAMZERO_P4_PACKAGE=<folder>
# puts another one in, such as a test package kept outside the repository)
set(JAMZERO_P4_PACKAGE "${CMAKE_CURRENT_LIST_DIR}/../../../tests/fixtures/packages/p4bench" CACHE PATH "Package folder baked into flash")
fatfs_create_rawflash_image(package ${JAMZERO_P4_PACKAGE} FLASH_IN_PROJECT PRESERVE_TIME)
