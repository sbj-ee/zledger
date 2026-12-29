#!/usr/bin/env bash
# Qt's prebuilt macOS packages embed SQLite in their driver and do not export
# the serialization functions zledger needs. Rebuild this one driver against
# the shared system SQLite so the app and the driver use the same library.
set -euo pipefail

qt="${1:?usage: rebuild-qt-sqlite-macos.sh QT_PREFIX}"
version="$("$qt/bin/qmake" -query QT_VERSION)"
plugins="$("$qt/bin/qmake" -query QT_INSTALL_PLUGINS)"
work="$(mktemp -d "${TMPDIR:-/tmp}/zledger-qsqlite.XXXXXX")"
trap 'rm -rf "$work"' EXIT

base="https://raw.githubusercontent.com/qt/qtbase/v$version/src/plugins/sqldrivers/sqlite"
for f in qsql_sqlite.cpp qsql_sqlite_p.h qsql_sqlite_vfs.cpp qsql_sqlite_vfs_p.h smain.cpp sqlite.json; do
  curl --fail --silent --show-error --location --retry 3 "$base/$f" -o "$work/$f"
done

mkdir -p "$work/include"
for m in QtCore QtSql; do
  public=""
  private=""
  for p in "$qt/include/$m" "$qt/lib/$m.framework/Headers" "$qt/lib/$m.framework/Versions/A/Headers"; do
    if [ -d "$p" ]; then public="$p"; break; fi
  done
  for p in "$qt/include/$m/$version/$m" "$qt/lib/$m.framework/Versions/A/Headers/$version/$m" "$qt/lib/$m.framework/Headers/$version/$m"; do
    if [ -d "$p/private" ]; then private="$p"; break; fi
  done
  if [ -z "$public" ] || [ -z "$private" ]; then
    echo "::error::Cannot find $m public and private headers under $qt"
    exit 1
  fi
  mkdir -p "$work/include/$m/$version"
  for entry in "$public"/*; do
    name="$(basename "$entry")"
    if [ "$name" = private ] || [ "$name" = "$version" ]; then continue; fi
    ln -s "$entry" "$work/include/$m/$name"
  done
  ln -s "$private/private" "$work/include/$m/private"
  ln -s "$private" "$work/include/$m/$version/$m"
done

cmake -S "$PWD/cmake/qt-sqlite-macos" -B "$work/build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=x86_64 \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=14.0 \
  -DCMAKE_PREFIX_PATH="$qt" \
  -DQT_DRIVER_SOURCE="$work" \
  -DQT_DRIVER_ROOT="$qt"
cmake --build "$work/build"

driver="$work/build/libqsqlite.dylib"
otool -L "$driver"
codesign --force --sign - "$driver"
cp "$driver" "$plugins/sqldrivers/libqsqlite.dylib"
echo "Rebuilt Qt $version SQLite driver against system SQLite."
