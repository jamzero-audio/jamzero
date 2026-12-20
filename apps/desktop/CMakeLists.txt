# Standalone desktop node: a real JamZero node (real audio device, UDP and clock) with the touchscreen UI in a window.
# Without the UI or a window library it runs headless.
add_executable(jamzero main.cpp)
target_link_libraries(jamzero PRIVATE jamzero::desktop)
set(JAMZERO_UPDATE_URL "https://api.github.com/repos/jamzero-audio/jamzero/releases/latest" CACHE STRING
    "Where the app looks for its latest release (GitHub's API; the pedal's is CONFIG_JAMZERO_UPDATE_URL)")
target_compile_definitions(jamzero PRIVATE JAMZERO_VERSION="${PROJECT_VERSION}" JAMZERO_UPDATE_URL="${JAMZERO_UPDATE_URL}")
jamzero_target_defaults(jamzero)
if(TARGET jamzero::desktop_control)
    target_link_libraries(jamzero PRIVATE jamzero::desktop_control)
    target_compile_definitions(jamzero PRIVATE JAMZERO_DESKTOP_CONTROL)
endif()

if(JAMZERO_BUILD_UI AND TARGET jamzero::desktop_window)
    target_link_libraries(jamzero PRIVATE jamzero::desktop_window jamzero::ui)
    target_compile_definitions(jamzero PRIVATE JAMZERO_DESKTOP_WINDOW)
    message(STATUS "jamzero: window enabled")
else()
    message(STATUS "jamzero: no window library or UI, headless only")
endif()

# On macOS the app is a JamZero.app bundle (its Info.plist asks for the microphone); the command line options still work on
# JamZero.app/Contents/MacOS/JamZero
if(APPLE)
    target_sources(jamzero PRIVATE macos/JamZero.icns)
    set_source_files_properties(macos/JamZero.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_target_properties(jamzero PROPERTIES
        MACOSX_BUNDLE TRUE
        OUTPUT_NAME JamZero
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/macos/Info.plist.in
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION})
elseif(WIN32)
    enable_language(RC)
    target_sources(jamzero PRIVATE windows/JamZero.rc)
    # A windowed program (no console opens with it) that keeps the portable main()
    set_target_properties(jamzero PROPERTIES OUTPUT_NAME JamZero WIN32_EXECUTABLE TRUE)
    target_link_options(jamzero PRIVATE /ENTRY:mainCRTStartup)
endif()
