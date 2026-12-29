add_executable(zledger
  main.cpp
  AppController.cpp
  AppController.hpp
  AuthDialogs.cpp
  AuthDialogs.hpp
  Theme.cpp
  Theme.hpp
  MainWindow.cpp
  MainWindow.hpp
  Editors.cpp
  Editors.hpp
  Updater.cpp
  Updater.hpp
)
target_link_libraries(zledger PRIVATE zledger_core Qt6::Widgets)
zledger_set_warnings(zledger)

if(APPLE)
  set_target_properties(zledger PROPERTIES MACOSX_BUNDLE TRUE)
endif()

set(ZLEDGER_ICON_PNGS "")
foreach(size 16 24 32 48 64 128 256 512)
  list(APPEND ZLEDGER_ICON_PNGS "${CMAKE_SOURCE_DIR}/assets/icons/zledger-${size}.png")
endforeach()
qt_add_resources(zledger zledger_icons
  BASE "${CMAKE_SOURCE_DIR}/assets"
  PREFIX "/zledger"
  FILES ${ZLEDGER_ICON_PNGS})

if(APPLE)
  set(ZLEDGER_MAC_ICON "${CMAKE_SOURCE_DIR}/assets/icons/zledger.icns")
  set_source_files_properties("${ZLEDGER_MAC_ICON}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  target_sources(zledger PRIVATE "${ZLEDGER_MAC_ICON}")
  set_target_properties(zledger PROPERTIES MACOSX_BUNDLE_ICON_FILE zledger.icns)
endif()
