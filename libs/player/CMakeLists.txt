add_library(jamzero_player STATIC
    src/mp3_stream.cpp
    src/resampler.cpp
    src/track_player.cpp
    src/wav_stream.cpp
    src/recorder.cpp
)
add_library(jamzero::player ALIAS jamzero_player)
target_include_directories(jamzero_player PUBLIC include)
target_link_libraries(jamzero_player PUBLIC jamzero::audio_core jamzero::config PRIVATE jamzero_minimp3)
jamzero_target_defaults(jamzero_player)
