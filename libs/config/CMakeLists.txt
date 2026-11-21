add_library(audionode_config STATIC
    src/file_source.cpp
    src/paths.cpp
    src/wav_ir.cpp
    src/library.cpp
    src/documents.cpp
    src/authoring.cpp
    src/package.cpp
    src/prepared_preset.cpp
)
add_library(audionode::config ALIAS audionode_config)
target_include_directories(audionode_config PUBLIC include)
target_link_libraries(audionode_config PUBLIC audionode::domain audionode::guitar audionode::dsp PRIVATE audionode_json)
audionode_target_defaults(audionode_config)
