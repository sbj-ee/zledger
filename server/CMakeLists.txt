# zledgerd: headless shared ledger server (Linux). Qt Core, Network, Sql only.
if(UNIX AND NOT APPLE)
  add_executable(zledgerd zledgerd.cpp)
  target_link_libraries(zledgerd PRIVATE zledger_core)
  zledger_set_warnings(zledgerd)
endif()
