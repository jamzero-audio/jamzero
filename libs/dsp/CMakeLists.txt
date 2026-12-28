add_library(jamzero_dsp STATIC
    src/gain.cpp
    src/bypass.cpp
    src/soft_clipper.cpp
    src/noise_gate.cpp
    src/noise_reducer.cpp
    src/biquad.cpp
    src/eq.cpp
    src/channel_mixer.cpp
    src/limiter.cpp
    src/fft.cpp
    src/convolver.cpp
    src/pitch_shifter.cpp
    src/pitch_effect.cpp
    src/pitch_sequencer_effect.cpp
    src/synth_sequencer_effect.cpp
    src/delay_effect.cpp
    src/reverb_effect.cpp
    src/spring_reverb_effect.cpp
    src/compressor_effect.cpp
    src/treble_booster_effect.cpp
    src/phaser_effect.cpp
    src/chorus_effect.cpp
    src/tremolo_effect.cpp
    src/spread_effect.cpp
    src/centaur_effect.cpp
    src/equalizer_effect.cpp
    src/screamer_effect.cpp
    src/big_fuzz_effect.cpp
    src/remy_drive_effect.cpp
    src/metal_2_effect.cpp
    src/morning_drive_effect.cpp
    src/round_fuzz_effect.cpp
    src/song_map.cpp
    src/stage_slot.cpp
    src/stage_registry.cpp
    src/rate_converter.cpp
)
add_library(jamzero::dsp ALIAS jamzero_dsp)
# Without it the type is unknown to every list, preset and command (dsp::stageTypeBuilt)
if(JAMZERO_FUZZ_MAKER AND JAMZERO_FUZZ_MAKER_LIGHT)
    target_sources(jamzero_dsp PRIVATE src/fuzz_maker_light_effect.cpp)
    target_compile_definitions(jamzero_dsp PUBLIC JAMZERO_FUZZ_MAKER=1 JAMZERO_FUZZ_MAKER_LIGHT_BUILD=1)
    if(DEFINED IDF_TARGET)  # ESP-IDF runs code from PSRAM through the caches: the solver goes to internal RAM
        set_source_files_properties(src/fuzz_maker_light_effect.cpp PROPERTIES COMPILE_DEFINITIONS JAMZERO_FUZZ_IRAM=1)
    endif()
elseif(JAMZERO_FUZZ_MAKER)
    target_sources(jamzero_dsp PRIVATE src/fuzz_maker_effect.cpp)
    target_compile_definitions(jamzero_dsp PUBLIC JAMZERO_FUZZ_MAKER=1)
else()
    target_compile_definitions(jamzero_dsp PUBLIC JAMZERO_FUZZ_MAKER=0)
endif()
target_include_directories(jamzero_dsp PUBLIC include)
# vendored fuzz-maker circuit solver (not our code: no warnings from it)
target_include_directories(jamzero_dsp SYSTEM PRIVATE src)
target_link_libraries(jamzero_dsp PUBLIC jamzero::audio_core PRIVATE jamzero_pffft)
jamzero_target_defaults(jamzero_dsp)
