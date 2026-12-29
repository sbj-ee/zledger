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
  install(FILES ${CMAKE_SOURCE_DIR}/packaging/zledger.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES ${CMAKE_SOURCE_DIR}/LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/zledger RENAME copyright)
  set(CPACK_GENERATOR "DEB")
  set(CPACK_DEBIAN_FILE_NAME "DEB-DEFAULT")
  set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
  set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
elseif(APPLE)
  set(CPACK_GENERATOR "DragNDrop")
  set(CPACK_PACKAGE_FILE_NAME "zledger-${PROJECT_VERSION}-Darwin")
  install(TARGETS zledger BUNDLE DESTINATION .)
endif()

include(CPack)
