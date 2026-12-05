# Round trip of the shield's audio path (DMA, DAC, analog, ADC) with a cable from the output to the input
get_filename_component(FW ${CMAKE_CURRENT_LIST_DIR}/../../../../.. ABSOLUTE)
idf_component_register(SRCS "main.cpp" "${FW}/platforms/esp32p4/main/esp_shield.cpp"
    "${FW}/libs/audio_device/src/es8388.cpp" "${FW}/libs/audio_device/src/audio_shield.cpp"
    INCLUDE_DIRS "." "${FW}/platforms/esp32p4/main" "${FW}/libs/audio_device/include"
    REQUIRES esp_driver_i2c esp_driver_i2s esp_driver_gpio esp_timer freertos)
