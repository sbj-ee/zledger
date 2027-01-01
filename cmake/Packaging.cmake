# Install rules + CPack: .deb on Linux amd64, .dmg (DragNDrop) on Apple Silicon.
# Version comes solely from project(zledger VERSION ...) -> PROJECT_VERSION.
#   zledger_<ver>_amd64.deb
#   zledger-<ver>-Darwin.dmg
# Packaging is a placeholder until the first release is approved.

include(GNUInstallDirs)
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")

set(CPACK_PACKAGE_NAME "zledger")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_VENDOR "Stephen B. Johnson")
set(CPACK_PACKAGE_CONTACT "Stephen B. Johnson <49662809+sbj-ee@users.noreply.github.com>")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/sbj-ee/zledger")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Simple personal ledger for bank and brokerage accounts (Qt 6)")

if(UNIX AND NOT APPLE)
  install(TARGETS zledger RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  configure_file("${CMAKE_SOURCE_DIR}/cmake/install-desktop.cmake.in"
                 "${CMAKE_BINARY_DIR}/install-desktop.cmake" @ONLY)
  install(SCRIPT "${CMAKE_BINARY_DIR}/install-desktop.cmake")
  foreach(size 16 24 32 48 64 128 256 512)
    install(FILES "${CMAKE_SOURCE_DIR}/assets/icons/zledger-${size}.png"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps"
            RENAME zledger.png)
  endforeach()
  install(FILES "${CMAKE_SOURCE_DIR}/assets/icons/zledger.svg"
          DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps"
          RENAME zledger.svg)
  install(FILES ${CMAKE_SOURCE_DIR}/LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/zledger RENAME copyright)
  install(FILES ${CMAKE_SOURCE_DIR}/assets/fonts/zledgerFigures-Regular.ttf ${CMAKE_SOURCE_DIR}/assets/fonts/zledgerFigures-Italic.ttf ${CMAKE_SOURCE_DIR}/assets/fonts/OFL.txt DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/zledger/fonts)
  set(CPACK_GENERATOR "DEB")
  set(CPACK_DEBIAN_FILE_NAME "DEB-DEFAULT")
  set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
  set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
elseif(APPLE)
  set(CPACK_GENERATOR "DragNDrop")
  # No license-agreement prompt when the DMG is mounted, as in zwriter.
  # With the prompt, a noninteractive hdiutil attach is canceled.
  set(CPACK_DMG_SLA_USE_RESOURCE_FILE_LICENSE OFF)
  set(CPACK_PACKAGE_FILE_NAME "zledger-${PROJECT_VERSION}-Darwin")
  install(TARGETS zledger BUNDLE DESTINATION .)
  # Stage the fonts before macdeployqt signs the bundle.
  install(FILES ${CMAKE_SOURCE_DIR}/assets/fonts/zledgerFigures-Regular.ttf ${CMAKE_SOURCE_DIR}/assets/fonts/zledgerFigures-Italic.ttf ${CMAKE_SOURCE_DIR}/assets/fonts/OFL.txt DESTINATION zledger.app/Contents/Resources/fonts)
  # macdeployqt and the bundle fixes run on the staged zledger.app (zwriter approach).
  install(SCRIPT "${CMAKE_BINARY_DIR}/MacDeploy.cmake")
endif()

include(CPack)
