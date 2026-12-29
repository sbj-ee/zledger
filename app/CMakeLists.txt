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
)
target_link_libraries(zledger PRIVATE zledger_core Qt6::Widgets)
zledger_set_warnings(zledger)

if(APPLE)
  set_target_properties(zledger PROPERTIES MACOSX_BUNDLE TRUE)
endif()
