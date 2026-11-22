add_library(jamzero_testkit STATIC
    src/wav.cpp
    src/signals.cpp
    src/analysis.cpp
    src/reference_models.cpp
)
add_library(jamzero::testkit ALIAS jamzero_testkit)
target_include_directories(jamzero_testkit PUBLIC include)
target_link_libraries(jamzero_testkit PUBLIC jamzero::audio_core PRIVATE jamzero_json)
jamzero_target_defaults(jamzero_testkit)

# Counting operator new/delete replacement; link only into test executables that check for allocations
add_library(jamzero_alloc_guard STATIC src/alloc_guard.cpp)
add_library(jamzero::alloc_guard ALIAS jamzero_alloc_guard)
target_include_directories(jamzero_alloc_guard PUBLIC include)
