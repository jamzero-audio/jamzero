idf_component_register(SRCS main.cpp PRIV_REQUIRES esp_psram esp_timer)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
