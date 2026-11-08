# Audio shield: ES8388 codec driver, shield control and the I2S adapter (no OS or hardware dependency)
add_library(audionode_audio_device STATIC
    src/es8388.cpp
    src/audio_shield.cpp
    src/i2s_audio_device.cpp
)
add_library(audionode::audio_device ALIAS audionode_audio_device)
target_include_directories(audionode_audio_device PUBLIC include)
target_link_libraries(audionode_audio_device PUBLIC audionode::audio_core)
audionode_target_defaults(audionode_audio_device)
