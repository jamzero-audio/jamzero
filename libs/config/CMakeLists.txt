add_library(jamzero_config STATIC
    src/file_source.cpp
    src/paths.cpp
    src/wav_ir.cpp
    src/library.cpp
    src/documents.cpp
    src/authoring.cpp
    src/package.cpp
    src/prepared_preset.cpp
    src/sequence.cpp
)
add_library(jamzero::config ALIAS jamzero_config)
target_include_directories(jamzero_config PUBLIC include)
target_link_libraries(jamzero_config PUBLIC jamzero::domain jamzero::guitar jamzero::dsp PRIVATE jamzero_json)
jamzero_target_defaults(jamzero_config)
