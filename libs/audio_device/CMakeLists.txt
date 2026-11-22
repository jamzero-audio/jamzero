# Audio shield: ES8388 codec driver, shield control and the I2S adapter (no OS or hardware dependency)
add_library(jamzero_audio_device STATIC
    src/es8388.cpp
    src/audio_shield.cpp
    src/i2s_audio_device.cpp
)
add_library(jamzero::audio_device ALIAS jamzero_audio_device)
target_include_directories(jamzero_audio_device PUBLIC include)
target_link_libraries(jamzero_audio_device PUBLIC jamzero::audio_core)
jamzero_target_defaults(jamzero_audio_device)
