add_library(jamzero_audiobus STATIC
    src/routing.cpp
    src/audio_bus.cpp
    src/concealment.cpp
)
add_library(jamzero::audiobus ALIAS jamzero_audiobus)
target_include_directories(jamzero_audiobus PUBLIC include)
target_link_libraries(jamzero_audiobus PUBLIC jamzero::audio_core jamzero::dsp)
jamzero_target_defaults(jamzero_audiobus)
