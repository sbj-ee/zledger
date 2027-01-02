cmake_minimum_required(VERSION 3.21)

# macOS: Apple Silicon only (set before project() so the compiler checks use it).
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin" AND NOT CMAKE_OSX_ARCHITECTURES)
  set(CMAKE_OSX_ARCHITECTURES "arm64" CACHE STRING "Build architectures for macOS" FORCE)
endif()
set(ZLEDGER_MACOS_MIN "14.0")
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin" AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
  set(CMAKE_OSX_DEPLOYMENT_TARGET "${ZLEDGER_MACOS_MIN}" CACHE STRING "Minimum macOS version" FORCE)
endif()

# Single source of truth for the version: bump ONLY the VERSION here.
# configure_file() turns it into generated/version.hpp (window title, --version).
# The top-level VERSION file must match; scripts/check-version.sh enforces it.
project(zledger VERSION 0.10.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(ZLEDGER_BUILD_TESTS "Build the Qt Test suite" ON)

# AddressSanitizer + UndefinedBehaviorSanitizer for zledger's own code.
option(ZLEDGER_SANITIZE "Build with -fsanitize=address,undefined" OFF)
if(ZLEDGER_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all
                      -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets Network Sql)

include(cmake/CompilerWarnings.cmake)

set(ZLEDGER_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")

# The public key is committed as packaging/minisign.pub so every build embeds
# the same key that verifies published releases. With no key, the updater refuses to install a download.
set(ZLEDGER_UPDATE_PUBLIC_KEY "" CACHE STRING
    "Override for the minisign public key; empty uses packaging/minisign.pub when present")
set(ZLEDGER_EMBEDDED_UPDATE_PUBLIC_KEY "${ZLEDGER_UPDATE_PUBLIC_KEY}")
set(ZLEDGER_PUBLIC_KEY_FILE "${CMAKE_CURRENT_SOURCE_DIR}/packaging/minisign.pub")
if(EXISTS "${ZLEDGER_PUBLIC_KEY_FILE}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ZLEDGER_PUBLIC_KEY_FILE}")
  file(STRINGS "${ZLEDGER_PUBLIC_KEY_FILE}" ZLEDGER_PUBLIC_KEY_LINES)
  set(ZLEDGER_REPO_UPDATE_PUBLIC_KEY "")
  foreach(line IN LISTS ZLEDGER_PUBLIC_KEY_LINES)
    string(STRIP "${line}" line)
    if(NOT line STREQUAL "" AND NOT line MATCHES "^untrusted comment:")
      set(ZLEDGER_REPO_UPDATE_PUBLIC_KEY "${line}")
      break()
    endif()
  endforeach()
  if(NOT ZLEDGER_REPO_UPDATE_PUBLIC_KEY MATCHES "^[A-Za-z0-9+/]+=*$")
    message(FATAL_ERROR "packaging/minisign.pub does not contain a minisign public key")
  endif()
  if(ZLEDGER_EMBEDDED_UPDATE_PUBLIC_KEY STREQUAL "")
    set(ZLEDGER_EMBEDDED_UPDATE_PUBLIC_KEY "${ZLEDGER_REPO_UPDATE_PUBLIC_KEY}")
  endif()
endif()
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/update_signing_key.hpp.in"
  "${ZLEDGER_GENERATED_DIR}/update_signing_key.hpp"
  @ONLY)
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/src/version.hpp.in"
  "${ZLEDGER_GENERATED_DIR}/version.hpp"
  @ONLY)

add_subdirectory(core)
add_subdirectory(app)
add_subdirectory(tools)
add_subdirectory(server)

if(ZLEDGER_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

if(APPLE)
  include(cmake/MacBundle.cmake)
endif()
include(cmake/Packaging.cmake)
