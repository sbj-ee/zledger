find_package(Qt6 REQUIRED COMPONENTS Test)

function(zledger_test name)
  add_executable(${name} ${name}.cpp)
  target_link_libraries(${name} PRIVATE zledger_core Qt6::Test ${ARGN})
  zledger_set_warnings(${name})
  add_test(NAME ${name} COMMAND ${name})
  # Isolated, headless: offscreen platform, scratch config/data/temp dirs.
  # Main windows run updater startup cleanup, so never use the system temp dir.
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tmp")
  set_tests_properties(${name} PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;XDG_DATA_HOME=${CMAKE_CURRENT_BINARY_DIR}/xdg-data;XDG_CONFIG_HOME=${CMAKE_CURRENT_BINARY_DIR}/xdg-config;TMPDIR=${CMAKE_CURRENT_BINARY_DIR}/tmp;HOME=${CMAKE_CURRENT_BINARY_DIR}/home;CFFIXED_USER_HOME=${CMAKE_CURRENT_BINARY_DIR}/home;ZLEDGER_TEST_DATA_HOME=${CMAKE_CURRENT_BINARY_DIR}/xdg-data")
endfunction()

zledger_test(tst_mac_update)
zledger_test(tst_money)
zledger_test(tst_store)
zledger_test(tst_quotes)
zledger_test(tst_valuation)
zledger_test(tst_creditcard)
zledger_test(tst_auth)
zledger_test(tst_encryption)
zledger_test(tst_ui Qt6::Widgets)
target_include_directories(tst_ui PRIVATE ${CMAKE_SOURCE_DIR}/app)
target_sources(tst_ui PRIVATE ${CMAKE_SOURCE_DIR}/app/MainWindow.cpp ${CMAKE_SOURCE_DIR}/app/MainWindow.hpp ${CMAKE_SOURCE_DIR}/app/Editors.cpp ${CMAKE_SOURCE_DIR}/app/Editors.hpp ${CMAKE_SOURCE_DIR}/app/Updater.cpp ${CMAKE_SOURCE_DIR}/app/Updater.hpp)
target_sources(tst_ui PRIVATE ${CMAKE_SOURCE_DIR}/app/ServerMode.cpp ${CMAKE_SOURCE_DIR}/app/ServerMode.hpp)
target_sources(tst_ui PRIVATE ${CMAKE_SOURCE_DIR}/app/Theme.cpp ${CMAKE_SOURCE_DIR}/app/Theme.hpp ${CMAKE_SOURCE_DIR}/app/AuthDialogs.cpp ${CMAKE_SOURCE_DIR}/app/AuthDialogs.hpp ${CMAKE_SOURCE_DIR}/app/BackupDialogs.cpp ${CMAKE_SOURCE_DIR}/app/BackupDialogs.hpp ${CMAKE_SOURCE_DIR}/app/ReconcileDialogs.cpp ${CMAKE_SOURCE_DIR}/app/ReconcileDialogs.hpp ${CMAKE_SOURCE_DIR}/app/HistoryDialogs.cpp ${CMAKE_SOURCE_DIR}/app/HistoryDialogs.hpp)

set(ZLEDGER_TEST_ICONS "")
foreach(size 16 24 32 48 64 128 256 512)
  list(APPEND ZLEDGER_TEST_ICONS "${CMAKE_SOURCE_DIR}/assets/icons/zledger-${size}.png")
endforeach()
qt_add_resources(tst_ui zledger_test_icons
  BASE "${CMAKE_SOURCE_DIR}/assets"
  PREFIX "/zledger"
  FILES ${ZLEDGER_TEST_ICONS})

zledger_test(tst_update Qt6::Widgets)
target_include_directories(tst_update PRIVATE ${CMAKE_SOURCE_DIR}/app)
target_sources(tst_update PRIVATE
  ${CMAKE_SOURCE_DIR}/app/Updater.cpp ${CMAKE_SOURCE_DIR}/app/Updater.hpp
  ${CMAKE_SOURCE_DIR}/app/Theme.cpp ${CMAKE_SOURCE_DIR}/app/Theme.hpp)

add_test(NAME release_assets
  COMMAND ${CMAKE_SOURCE_DIR}/scripts/check-release-assets.sh)

target_compile_definitions(tst_update PRIVATE ZLEDGER_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME macos_bundle_check
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/test-macos-bundle.py")

zledger_test(tst_idle Qt6::Widgets)
target_include_directories(tst_idle PRIVATE ${CMAKE_SOURCE_DIR}/app)
target_sources(tst_idle PRIVATE
  ${CMAKE_SOURCE_DIR}/app/AppController.cpp ${CMAKE_SOURCE_DIR}/app/AppController.hpp ${CMAKE_SOURCE_DIR}/app/ServerMode.cpp ${CMAKE_SOURCE_DIR}/app/ServerMode.hpp
  ${CMAKE_SOURCE_DIR}/app/AuthDialogs.cpp ${CMAKE_SOURCE_DIR}/app/AuthDialogs.hpp ${CMAKE_SOURCE_DIR}/app/BackupDialogs.cpp ${CMAKE_SOURCE_DIR}/app/BackupDialogs.hpp ${CMAKE_SOURCE_DIR}/app/ReconcileDialogs.cpp ${CMAKE_SOURCE_DIR}/app/ReconcileDialogs.hpp ${CMAKE_SOURCE_DIR}/app/HistoryDialogs.cpp ${CMAKE_SOURCE_DIR}/app/HistoryDialogs.hpp
  ${CMAKE_SOURCE_DIR}/app/MainWindow.cpp ${CMAKE_SOURCE_DIR}/app/MainWindow.hpp
  ${CMAKE_SOURCE_DIR}/app/ServerMode.cpp ${CMAKE_SOURCE_DIR}/app/ServerMode.hpp
  ${CMAKE_SOURCE_DIR}/app/Editors.cpp ${CMAKE_SOURCE_DIR}/app/Editors.hpp
  ${CMAKE_SOURCE_DIR}/app/Updater.cpp ${CMAKE_SOURCE_DIR}/app/Updater.hpp
  ${CMAKE_SOURCE_DIR}/app/Theme.cpp ${CMAKE_SOURCE_DIR}/app/Theme.hpp)
qt_add_resources(tst_idle tst_idle_icons
  BASE ${CMAKE_SOURCE_DIR}/assets
  PREFIX /zledger
  FILES ${ZLEDGER_TEST_ICONS})
zledger_test(tst_backup)
zledger_test(tst_reconcile)

zledger_test(tst_diff)
add_dependencies(tst_diff zledger-diff)
target_compile_definitions(tst_diff PRIVATE ZLEDGER_DIFF_BINARY="$<TARGET_FILE:zledger-diff>")

zledger_test(tst_schema7)

if(UNIX AND NOT APPLE)
  zledger_test(tst_server Qt6::Network)
  add_dependencies(tst_server zledgerd)
  target_compile_definitions(tst_server PRIVATE ZLEDGERD_BINARY="$<TARGET_FILE:zledgerd>")
endif()

if(UNIX AND NOT APPLE)
  zledger_test(tst_client Qt6::Network)
  add_dependencies(tst_client zledgerd)
  target_compile_definitions(tst_client PRIVATE ZLEDGERD_BINARY="$<TARGET_FILE:zledgerd>")
endif()

if(UNIX AND NOT APPLE)
  zledger_test(tst_server_gui Qt6::Widgets Qt6::Network)
  target_include_directories(tst_server_gui PRIVATE ${CMAKE_SOURCE_DIR}/app)
  target_sources(tst_server_gui PRIVATE
    ${CMAKE_SOURCE_DIR}/app/MainWindow.cpp ${CMAKE_SOURCE_DIR}/app/MainWindow.hpp
    ${CMAKE_SOURCE_DIR}/app/Editors.cpp ${CMAKE_SOURCE_DIR}/app/Editors.hpp
    ${CMAKE_SOURCE_DIR}/app/Updater.cpp ${CMAKE_SOURCE_DIR}/app/Updater.hpp
    ${CMAKE_SOURCE_DIR}/app/Theme.cpp ${CMAKE_SOURCE_DIR}/app/Theme.hpp
    ${CMAKE_SOURCE_DIR}/app/AuthDialogs.cpp ${CMAKE_SOURCE_DIR}/app/AuthDialogs.hpp
    ${CMAKE_SOURCE_DIR}/app/BackupDialogs.cpp ${CMAKE_SOURCE_DIR}/app/BackupDialogs.hpp
    ${CMAKE_SOURCE_DIR}/app/ReconcileDialogs.cpp ${CMAKE_SOURCE_DIR}/app/ReconcileDialogs.hpp
    ${CMAKE_SOURCE_DIR}/app/HistoryDialogs.cpp ${CMAKE_SOURCE_DIR}/app/HistoryDialogs.hpp
    ${CMAKE_SOURCE_DIR}/app/ServerMode.cpp ${CMAKE_SOURCE_DIR}/app/ServerMode.hpp
    ${CMAKE_SOURCE_DIR}/app/AppController.cpp ${CMAKE_SOURCE_DIR}/app/AppController.hpp)
  add_dependencies(tst_server_gui zledgerd)
  target_compile_definitions(tst_server_gui PRIVATE ZLEDGERD_BINARY="$<TARGET_FILE:zledgerd>")
endif()

# All test targets that compile the theme embed the same money fonts as the app.
set(ZLEDGER_MONEY_FONTS
  "${CMAKE_SOURCE_DIR}/assets/fonts/zledgerFigures-Regular.ttf"
  "${CMAKE_SOURCE_DIR}/assets/fonts/zledgerFigures-Italic.ttf"
  "${CMAKE_SOURCE_DIR}/assets/fonts/OFL.txt")
set(ZLEDGER_MONEY_FONT_TARGETS tst_ui tst_update tst_idle)
if(TARGET tst_server_gui)
  list(APPEND ZLEDGER_MONEY_FONT_TARGETS tst_server_gui)
endif()
foreach(target IN LISTS ZLEDGER_MONEY_FONT_TARGETS)
  qt_add_resources(${target} zledger_${target}_money_fonts
    BASE "${CMAKE_SOURCE_DIR}/assets"
    PREFIX "/zledger"
    FILES ${ZLEDGER_MONEY_FONTS})
endforeach()

# Also run the money-font check on the path used by Qt older than 6.7.
add_test(NAME tst_money_font_fallback COMMAND tst_ui moneyFontUsesLiningFigures)
get_test_property(tst_ui ENVIRONMENT zledger_ui_env)
set_tests_properties(tst_money_font_fallback PROPERTIES
  ENVIRONMENT "${zledger_ui_env};ZLEDGER_FORCE_MONEY_FONT_FALLBACK=1")

target_compile_definitions(tst_ui PRIVATE ZLEDGER_MONEY_FIXTURES="${CMAKE_SOURCE_DIR}/tests/fixtures/fonts")
