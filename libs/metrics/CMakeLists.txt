add_library(audionode_metrics STATIC
    src/trace_buffer.cpp
    src/stats.cpp
    src/json_writer.cpp
    src/report.cpp
)
add_library(audionode::metrics ALIAS audionode_metrics)
target_include_directories(audionode_metrics PUBLIC include)
target_link_libraries(audionode_metrics PUBLIC audionode::audio_core)
audionode_target_defaults(audionode_metrics)
