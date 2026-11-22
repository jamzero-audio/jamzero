add_library(jamzero_metrics STATIC
    src/trace_buffer.cpp
    src/stats.cpp
    src/json_writer.cpp
    src/report.cpp
)
add_library(jamzero::metrics ALIAS jamzero_metrics)
target_include_directories(jamzero_metrics PUBLIC include)
target_link_libraries(jamzero_metrics PUBLIC jamzero::audio_core)
jamzero_target_defaults(jamzero_metrics)
