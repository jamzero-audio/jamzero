# Shared compile options for all project targets

# Applies warning/sanitizer options to a project target
function(jamzero_target_defaults target)
    if(WIN32)
        target_compile_definitions(${target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0A00)
    endif()
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        target_compile_options(${target} PRIVATE /W4)  # clang-cl: the same as -Wall -Wextra (its -Wall means -Weverything)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
        if(JAMZERO_WERROR)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
    if(JAMZERO_SANITIZE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)  # undefined behaviour fails the test instead of a line nobody reads
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
endfunction()

option(JAMZERO_FUZZ_MAKER "Build the Fuzz Maker stage (a circuit solver; too heavy for the ESP32-P4, which leaves it out)" ON)
option(JAMZERO_FUZZ_MAKER_LIGHT "Run the Fuzz Maker stage on the light engine (6 unknowns per step), the one that fits the ESP32-P4" OFF)
option(JAMZERO_FAST_MATH "Compile DSP-heavy targets with reassociation and FMA contraction (no finite-math-only)" ON)

# Lets the compiler vectorize reductions and fuse multiply-adds; NaN/Inf handling stays intact on purpose
function(jamzero_enable_fast_math target)
    if(JAMZERO_FAST_MATH AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        set(flags -fno-math-errno -fno-trapping-math -fno-signed-zeros -fassociative-math -freciprocal-math -ffp-contract=fast)
        if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
            list(TRANSFORM flags PREPEND "/clang:")  # clang-cl ignores the plain spelling
        endif()
        target_compile_options(${target} PRIVATE ${flags})
    endif()
endfunction()
