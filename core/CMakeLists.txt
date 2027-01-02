add_library(zledger_core STATIC
  Money.cpp
  Money.hpp
  Model.hpp
  Database.cpp
  EntryRules.cpp
  EntryRules.hpp
  EncryptedDatabase.cpp
  Backup.cpp
  ServerClient.cpp
  LedgerWriter.hpp
  ServerClient.hpp
  Backup.hpp
  Database.hpp
  Reconcile.cpp
  Reconcile.hpp
  Valuation.cpp
  Valuation.hpp
  QuoteProvider.hpp
  FakeQuoteProvider.cpp
  FakeQuoteProvider.hpp
  YahooChartProvider.cpp
  YahooChartProvider.hpp
  QuoteService.cpp
  QuoteFreshness.cpp
  QuoteFreshness.hpp
  QuoteService.hpp
  Auth.cpp
  Auth.hpp
  Update.cpp
  Update.hpp
  LinuxUpdate.hpp
  MacUpdate.cpp
  MacUpdate.hpp
  Minisign.cpp
  Minisign.hpp
  UpdateSigningKey.cpp
)

target_include_directories(zledger_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${ZLEDGER_GENERATED_DIR})
target_link_libraries(zledger_core PUBLIC Qt6::Core Qt6::Network Qt6::Sql)

# libsodium: argon2id password hashing (and random secrets for TOTP).
find_package(PkgConfig REQUIRED)
pkg_check_modules(SODIUM REQUIRED IMPORTED_TARGET libsodium>=1.0.18)
target_link_libraries(zledger_core PUBLIC PkgConfig::SODIUM)

zledger_set_warnings(zledger_core)
target_link_libraries(zledger_core PUBLIC ${CMAKE_DL_LIBS})
