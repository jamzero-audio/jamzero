# Shared compile options for all project targets

# Applies warning/sanitizer options to a project target
function(audionode_target_defaults target)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
        if(AUDIONODE_WERROR)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
    if(AUDIONODE_SANITIZE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
endfunction()
