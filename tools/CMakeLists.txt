# zledger-diff: headless command-line tool that compares encrypted ledgers
# without changing them. Links zledger_core only (no GUI).
add_executable(zledger-diff zledger-diff.cpp)
target_link_libraries(zledger-diff PRIVATE zledger_core)
zledger_set_warnings(zledger-diff)

include(GNUInstallDirs)
if(APPLE)
  # Ship inside the app bundle, next to the main executable, so it uses the
  # bundled Qt frameworks and is signed inside-out with the rest of the app.
  install(TARGETS zledger-diff RUNTIME DESTINATION zledger.app/Contents/MacOS)
else()
  install(TARGETS zledger-diff RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
