add_library(audionode_dsp STATIC
    src/gain.cpp
    src/bypass.cpp
    src/soft_clipper.cpp
    src/noise_gate.cpp
    src/biquad.cpp
    src/eq.cpp
    src/channel_mixer.cpp
    src/limiter.cpp
    src/fft.cpp
    src/convolver.cpp
    src/pitch_shifter.cpp
    src/pitch_effect.cpp
    src/pitch_sequencer_effect.cpp
    src/delay_effect.cpp
    src/reverb_effect.cpp
    src/spring_reverb_effect.cpp
    src/fuzz_factory_effect.cpp
    src/stage_slot.cpp
    src/stage_registry.cpp
    src/rate_converter.cpp
)
add_library(audionode::dsp ALIAS audionode_dsp)
target_include_directories(audionode_dsp PUBLIC include)
# vendored fuzz-factory circuit solver (not our code: no warnings from it)
target_include_directories(audionode_dsp SYSTEM PRIVATE src)
target_link_libraries(audionode_dsp PUBLIC audionode::audio_core PRIVATE audionode_pffft)
audionode_target_defaults(audionode_dsp)
