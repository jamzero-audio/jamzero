# Header-only audio primitives shared by every portable library
add_library(audionode_audio_core INTERFACE)
add_library(audionode::audio_core ALIAS audionode_audio_core)
target_include_directories(audionode_audio_core INTERFACE include)
target_compile_features(audionode_audio_core INTERFACE cxx_std_17)
