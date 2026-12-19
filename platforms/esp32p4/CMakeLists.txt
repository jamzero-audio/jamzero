cmake_minimum_required(VERSION 3.20)

# The firmware's version is the project's (the root CMakeLists.txt); esp_app_get_description() gives it at run time
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/../../CMakeLists.txt jamzero_version REGEX "^project\\(jamzero VERSION ")
string(REGEX REPLACE "^project\\(jamzero VERSION ([0-9.]+).*" "\\1" PROJECT_VER "${jamzero_version}")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(jamzero_p4)
