# Header-only audio primitives shared by every portable library
add_library(jamzero_audio_core INTERFACE)
add_library(jamzero::audio_core ALIAS jamzero_audio_core)
target_include_directories(jamzero_audio_core INTERFACE include)
target_compile_features(jamzero_audio_core INTERFACE cxx_std_17)
