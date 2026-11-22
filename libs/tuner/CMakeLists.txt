add_library(jamzero_tuner STATIC
    src/pitch_detector.cpp
    src/tuner_engine.cpp
)
add_library(jamzero::tuner ALIAS jamzero_tuner)
target_include_directories(jamzero_tuner PUBLIC include)
target_link_libraries(jamzero_tuner PUBLIC jamzero::dsp)
jamzero_target_defaults(jamzero_tuner)
jamzero_enable_fast_math(jamzero_tuner)
