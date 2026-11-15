# Self-test and timing of the PIE resampler kernel against the portable kernel (see run.sh)
get_filename_component(FW ${CMAKE_CURRENT_LIST_DIR}/../../../../.. ABSOLUTE)
idf_component_register(SRCS "main.cpp" "${FW}/libs/player/src/resampler.cpp" "${FW}/platforms/esp32p4/main/resample_pie.cpp"
    INCLUDE_DIRS "${FW}/libs/player/include" "${FW}/platforms/esp32p4/main" REQUIRES esp_hw_support freertos)
target_compile_options(${COMPONENT_LIB} PRIVATE -O3)
