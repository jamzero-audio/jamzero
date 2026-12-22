add_library(jamzero_guitar STATIC
    src/neural_model.cpp
    src/nam_model.cpp
    src/design_cache.cpp
    src/fir_amp_design.cpp
    src/fir_amp_stage.cpp
    src/fir_amp.cpp
    src/neural_amp.cpp
    src/guitar_chain.cpp
    src/effect_table.cpp
    src/effect_notes.cpp
    src/offline.cpp
)
add_library(jamzero::guitar ALIAS jamzero_guitar)
target_include_directories(jamzero_guitar PUBLIC include)
target_link_libraries(jamzero_guitar PUBLIC jamzero::audio_core jamzero::dsp PRIVATE jamzero_json)
option(JAMZERO_WAVENET_INT16 "Run NAM WaveNet models on the int16 engine (float32 stays available as the reference)" ON)
target_compile_definitions(jamzero_guitar PRIVATE JAMZERO_WAVENET_INT16=$<BOOL:${JAMZERO_WAVENET_INT16}>)
jamzero_target_defaults(jamzero_guitar)
jamzero_enable_fast_math(jamzero_guitar)
