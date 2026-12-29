# Included from the top-level CMakeLists.txt on macOS after the zledger target
# exists. zledger.app is made self-contained at install time, i.e. inside
# `cpack -G DragNDrop`, by cmake/MacDeploy.cmake.in (macdeployqt, libsodium,
# install names and rpaths, ad-hoc signature, bundle check), as zwriter does.

get_target_property(_qmake Qt6::qmake IMPORTED_LOCATION)
get_filename_component(_qtbin "${_qmake}" DIRECTORY)
find_program(ZLEDGER_MACDEPLOYQT NAMES macdeployqt macdeployqt6
  HINTS "${_qtbin}" REQUIRED)
execute_process(COMMAND "${_qmake}" -query QT_INSTALL_PLUGINS
  OUTPUT_VARIABLE ZLEDGER_QT_PLUGINS OUTPUT_STRIP_TRAILING_WHITESPACE)

# libsodium (database encryption and update-signature check).
# pkg_check_modules runs in core/, so ask pkg-config directly here.
set(ZLEDGER_SODIUM_LIBDIR "")
find_program(ZLEDGER_PKG_CONFIG NAMES pkg-config)
if(ZLEDGER_PKG_CONFIG)
  execute_process(COMMAND "${ZLEDGER_PKG_CONFIG}" --variable=libdir libsodium
    OUTPUT_VARIABLE ZLEDGER_SODIUM_LIBDIR OUTPUT_STRIP_TRAILING_WHITESPACE)
endif()
execute_process(COMMAND "${_qmake}" -query QT_INSTALL_LIBS
  OUTPUT_VARIABLE ZLEDGER_QT_LIBS OUTPUT_STRIP_TRAILING_WHITESPACE)
set(ZLEDGER_FINISH_BUNDLE "${CMAKE_CURRENT_SOURCE_DIR}/scripts/finish-macos-bundle.py")
set(ZLEDGER_CHECK_BUNDLE "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check-macos-bundle.sh")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/MacDeploy.cmake.in"
               "${CMAKE_CURRENT_BINARY_DIR}/MacDeploy.cmake" @ONLY)
message(STATUS "zledger: macOS bundle deployment with ${ZLEDGER_MACDEPLOYQT}")
