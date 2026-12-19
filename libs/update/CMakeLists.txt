# Firmware updates without the platform: the description of a release and the steps of an installation
add_library(jamzero_update STATIC src/release.cpp src/updater.cpp)
add_library(jamzero::update ALIAS jamzero_update)
target_include_directories(jamzero_update PUBLIC include)
target_link_libraries(jamzero_update PRIVATE jamzero::audio_core jamzero::crypto jamzero_json)
jamzero_target_defaults(jamzero_update)
