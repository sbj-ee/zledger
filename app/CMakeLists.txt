add_executable(zledger
  main.cpp
  AppController.cpp
  AppController.hpp
  AuthDialogs.cpp
  BackupDialogs.cpp
  BackupDialogs.hpp
  ReconcileDialogs.cpp
  HistoryDialogs.cpp
  HistoryDialogs.hpp
  ReconcileDialogs.hpp
  AuthDialogs.hpp
  Theme.cpp
  Theme.hpp
  MainWindow.cpp
  ServerMode.cpp
  ServerMode.hpp
  MainWindow.hpp
  Editors.cpp
  Editors.hpp
  Updater.cpp
  Updater.hpp
)
target_link_libraries(zledger PRIVATE zledger_core Qt6::Widgets)
zledger_set_warnings(zledger)

if(APPLE)
  # The default CMake template has no LSMinimumSystemVersion. Fill in the
  # minimum here; CMake fills the MACOSX_BUNDLE_* values from the target.
  if(CMAKE_OSX_DEPLOYMENT_TARGET)
    set(ZLEDGER_PLIST_MIN_MACOS "${CMAKE_OSX_DEPLOYMENT_TARGET}")
  else()
    set(ZLEDGER_PLIST_MIN_MACOS "${ZLEDGER_MACOS_MIN}")
  endif()
  configure_file("${CMAKE_SOURCE_DIR}/packaging/Info.plist.in"
                 "${CMAKE_CURRENT_BINARY_DIR}/Info.plist.in" @ONLY)
  set_target_properties(zledger PROPERTIES
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist.in"
    MACOSX_BUNDLE_BUNDLE_NAME "zledger"
    MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.sbj-ee.zledger"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_INFO_STRING "zledger ${PROJECT_VERSION}"
    MACOSX_BUNDLE_LONG_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_COPYRIGHT "Copyright (c) 2026 Stephen B. Johnson")
endif()

set(ZLEDGER_ICON_PNGS "")
foreach(size 16 24 32 48 64 128 256 512)
  list(APPEND ZLEDGER_ICON_PNGS "${CMAKE_SOURCE_DIR}/assets/icons/zledger-${size}.png")
endforeach()
qt_add_resources(zledger zledger_icons
  BASE "${CMAKE_SOURCE_DIR}/assets"
  PREFIX "/zledger"
  FILES ${ZLEDGER_ICON_PNGS})

# Lining, tabular figures of EB Garamond for money on Qt older than 6.7.
qt_add_resources(zledger zledger_money_fonts
  BASE "${CMAKE_SOURCE_DIR}/assets"
  PREFIX "/zledger"
  FILES
    "${CMAKE_SOURCE_DIR}/assets/fonts/zledgerFigures-Regular.ttf"
    "${CMAKE_SOURCE_DIR}/assets/fonts/zledgerFigures-Italic.ttf"
    "${CMAKE_SOURCE_DIR}/assets/fonts/OFL.txt")

if(APPLE)
  set(ZLEDGER_MAC_ICON "${CMAKE_SOURCE_DIR}/assets/icons/zledger.icns")
  set_source_files_properties("${ZLEDGER_MAC_ICON}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  target_sources(zledger PRIVATE "${ZLEDGER_MAC_ICON}")
  set_target_properties(zledger PROPERTIES MACOSX_BUNDLE_ICON_FILE zledger.icns)
endif()
