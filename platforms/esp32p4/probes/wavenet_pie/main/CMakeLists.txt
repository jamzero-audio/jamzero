# Self-test and timing of the PIE WaveNet int16 kernels against the portable kernel (see run.sh)
get_filename_component(FW ${CMAKE_CURRENT_LIST_DIR}/../../../../.. ABSOLUTE)
idf_component_register(SRCS "main.cpp" "${FW}/platforms/esp32p4/main/wavenet_int16_pie.cpp"
    INCLUDE_DIRS "." "${FW}/libs/guitar/src" "${FW}/platforms/esp32p4/main" REQUIRES esp_hw_support freertos)
target_compile_options(${COMPONENT_LIB} PRIVATE -O3 -ffp-contract=fast -fno-math-errno -fno-trapping-math -fassociative-math -fno-signed-zeros -freciprocal-math)
