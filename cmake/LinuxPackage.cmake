# The Debian package of the app: `cpack` in a Linux build folder writes JamZero-linux-<arch>.deb
# Only the component "app" goes in: the vendored libraries have install rules of their own
include(GNUInstallDirs)
install(TARGETS jamzero RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT app)
install(FILES apps/desktop/linux/jamzero.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications COMPONENT app)
install(FILES apps/desktop/linux/jamzero.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps COMPONENT app)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/jamzero RENAME copyright COMPONENT app)

find_program(JAMZERO_DPKG dpkg)
set(JAMZERO_DEB_ARCH ${CMAKE_SYSTEM_PROCESSOR})
if(JAMZERO_DPKG)
    execute_process(COMMAND ${JAMZERO_DPKG} --print-architecture OUTPUT_VARIABLE JAMZERO_DEB_ARCH OUTPUT_STRIP_TRAILING_WHITESPACE)
endif()

set(CPACK_GENERATOR DEB)
set(CPACK_PACKAGE_NAME jamzero)
set(CPACK_PACKAGE_CONTACT "JamZero <https://github.com/jamzero-audio/jamzero>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Guitar amps, effects and rooms to play together over the network")
set(CPACK_PACKAGE_FILE_NAME JamZero-linux-${JAMZERO_DEB_ARCH})  # no version: links to the latest release stay true
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
set(CPACK_STRIP_FILES ON)
set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_BINARY_DIR};jamzero;app;/")
set(CPACK_DEBIAN_PACKAGE_SECTION sound)
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/jamzero-audio/jamzero")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)  # the versions of the C library, ALSA, X11 and OpenGL it was linked with
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "pipewire-alsa | libasound2-plugins, xdg-utils")  # the desktop's sound server; Open folder
include(CPack)
