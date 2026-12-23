# Downloads without the platform: a preset by its code, the description of a release, the steps of a firmware installation, an app's check
add_library(jamzero_update STATIC src/release.cpp src/updater.cpp src/app_check.cpp src/preset_download.cpp)
add_library(jamzero::update ALIAS jamzero_update)
target_include_directories(jamzero_update PUBLIC include)
target_link_libraries(jamzero_update PRIVATE jamzero::audio_core jamzero::domain jamzero::crypto jamzero_json)
jamzero_target_defaults(jamzero_update)
