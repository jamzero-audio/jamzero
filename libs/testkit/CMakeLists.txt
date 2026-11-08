add_library(audionode_testkit STATIC
    src/wav.cpp
    src/signals.cpp
    src/analysis.cpp
    src/reference_models.cpp
)
add_library(audionode::testkit ALIAS audionode_testkit)
target_include_directories(audionode_testkit PUBLIC include)
target_link_libraries(audionode_testkit PUBLIC audionode::audio_core PRIVATE audionode_json)
audionode_target_defaults(audionode_testkit)

# Counting operator new/delete replacement; link only into test executables that check for allocations
add_library(audionode_alloc_guard STATIC src/alloc_guard.cpp)
add_library(audionode::alloc_guard ALIAS audionode_alloc_guard)
target_include_directories(audionode_alloc_guard PUBLIC include)
