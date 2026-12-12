# The third-party notices of this build, generated from the manifest in cmake/Notices.cmake
include(${JAMZERO_ROOT}/cmake/Notices.cmake)
jamzero_generate_notices(${CMAKE_CURRENT_BINARY_DIR}/notices.cpp)
add_library(jamzero_notices STATIC ${CMAKE_CURRENT_BINARY_DIR}/notices.cpp)
add_library(jamzero::notices ALIAS jamzero_notices)
target_include_directories(jamzero_notices PUBLIC include)
jamzero_target_defaults(jamzero_notices)
