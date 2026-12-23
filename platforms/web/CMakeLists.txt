# The node as standalone WebAssembly modules for the TypeScript package (platforms/web/package). Emscripten only.
# No Emscripten JavaScript: the package instantiates them itself with a few WASI imports, so the same file loads in a page, a
# worker, an AudioWorklet and Node.js. C++ exceptions are native WebAssembly exceptions (-fwasm-exceptions, set for every
# target by the wasm preset).
#  - jamzero.wasm: the node (what plays, in the AudioWorklet, or offline)
#  - jamzero-ui.wasm: the node and the pedal's screens (LVGL), for the page's main thread: a replica that runs the screen's
#    commands first (see src/web_ui.cpp)
set(JAMZERO_WEB_PACKAGE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/package)
set(JAMZERO_WEB_LINK_OPTIONS
    -sSTANDALONE_WASM=1 --no-entry
    -sEXPORTED_FUNCTIONS=_malloc,_free
    -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sMAXIMUM_MEMORY=1GB
    -sSTACK_SIZE=1MB  # the Fuzz Maker's preparation needs about 20 KB, NAM loading more
    -fwasm-exceptions)

# Adds a module target and copies it next to the package's sources, where `npm run build` takes it
function(jamzero_web_module target output)
    add_executable(${target} ${ARGN})
    set_target_properties(${target} PROPERTIES OUTPUT_NAME ${output} SUFFIX ".wasm")
    target_link_libraries(${target} PRIVATE jamzero::node_runtime jamzero::control jamzero::config)
    jamzero_target_defaults(${target})
    target_compile_definitions(${target} PRIVATE JAMZERO_VERSION="${PROJECT_VERSION}")
    target_link_options(${target} PRIVATE ${JAMZERO_WEB_LINK_OPTIONS})
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${JAMZERO_WEB_PACKAGE_DIR}/wasm
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:${target}> ${JAMZERO_WEB_PACKAGE_DIR}/wasm/${output}.wasm
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_BINARY_DIR}/libs/notices/notices.cpp.txt ${JAMZERO_WEB_PACKAGE_DIR}/wasm/THIRD_PARTY_NOTICES.txt)
endfunction()

jamzero_web_module(jamzero_web jamzero src/web_node.cpp)
if(TARGET jamzero::ui)
    jamzero_web_module(jamzero_web_ui jamzero-ui src/web_node.cpp src/web_ui.cpp)
    target_link_libraries(jamzero_web_ui PRIVATE jamzero::ui)
endif()
