cmake_minimum_required(VERSION 3.21)
project(zledger_qsqlite LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Core Sql)

add_library(qsqlite MODULE
  "${QT_DRIVER_SOURCE}/qsql_sqlite.cpp"
  "${QT_DRIVER_SOURCE}/qsql_sqlite_p.h"
  "${QT_DRIVER_SOURCE}/qsql_sqlite_vfs.cpp"
  "${QT_DRIVER_SOURCE}/smain.cpp")
set_target_properties(qsqlite PROPERTIES PREFIX "lib" SUFFIX ".dylib")
target_include_directories(qsqlite PRIVATE "${QT_DRIVER_SOURCE}" "${QT_DRIVER_SOURCE}/include"
  "${QT_DRIVER_SOURCE}/include/QtCore"
  "${QT_DRIVER_SOURCE}/include/QtSql"
  "${QT_DRIVER_SOURCE}/include/QtCore/${Qt6_VERSION}"
  "${QT_DRIVER_SOURCE}/include/QtCore/${Qt6_VERSION}/QtCore"
  "${QT_DRIVER_SOURCE}/include/QtSql/${Qt6_VERSION}"
  "${QT_DRIVER_SOURCE}/include/QtSql/${Qt6_VERSION}/QtSql")
target_compile_definitions(qsqlite PRIVATE QT_PLUGIN QT_NO_DEBUG QT_NO_CAST_FROM_ASCII
  QT_NO_CAST_TO_ASCII QT_USE_FAST_OPERATOR_PLUS NDEBUG)
target_link_libraries(qsqlite PRIVATE Qt6::Core Qt6::Sql sqlite3)
target_link_options(qsqlite PRIVATE
  "-Wl,-install_name,@rpath/sqldrivers/libqsqlite.dylib"
  "-Wl,-rpath,${QT_DRIVER_ROOT}/lib")
