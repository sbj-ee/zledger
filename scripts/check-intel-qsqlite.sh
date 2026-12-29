#!/usr/bin/env bash
# macOS Intel: check that the qsqlite driver inside the DMG is the one rebuilt
# by scripts/rebuild-qt-sqlite-macos.sh (linked to the shared system SQLite),
# not the driver shipped with Qt's prebuilt package.
#   usage: scripts/check-intel-qsqlite.sh path/to/zledger-...-x86_64.dmg
# macdeployqt and install_name_tool rewrite load commands, so compare the
# __TEXT,__text machine code, which they leave unchanged.
set -euo pipefail
dmg="${1:?usage: check-intel-qsqlite.sh path/to/dmg}"
qt="$(qmake -query QT_INSTALL_PLUGINS 2>/dev/null || qmake6 -query QT_INSTALL_PLUGINS)"
rebuilt="$qt/sqldrivers/libqsqlite.dylib"
[[ -f "$rebuilt" ]] || { echo "check-intel-qsqlite: $rebuilt not found" >&2; exit 1; }

text_hash() { otool -s __TEXT __text "$1" | tail -n +3 | shasum -a 256 | cut -d' ' -f1; }

mnt=$(mktemp -d "${TMPDIR:-/tmp}/zledger-intel.XXXXXX")
trap 'hdiutil detach "$mnt" -quiet || true; rmdir "$mnt" 2>/dev/null || true' EXIT
# Hosted Mac runners occasionally fail to attach a disk image; retry briefly.
attached=0
for attempt in 1 2 3; do
  if hdiutil attach -nobrowse -readonly -noautoopen -mountpoint "$mnt" "$dmg" </dev/null >/dev/null; then
    attached=1
    break
  fi
  echo "Could not attach $dmg (attempt $attempt of 3)" >&2
  sleep 3
done
[[ "$attached" == 1 ]] || { echo "Could not attach $dmg" >&2; exit 1; }
bundled="$mnt/zledger.app/Contents/PlugIns/sqldrivers/libqsqlite.dylib"
[[ -f "$bundled" ]] || { echo "check-intel-qsqlite: bundled qsqlite driver missing" >&2; exit 1; }

a=$(text_hash "$rebuilt")
b=$(text_hash "$bundled")
echo "check-intel-qsqlite: rebuilt driver __text $a"
echo "check-intel-qsqlite: bundled driver __text $b"
otool -L "$bundled" | tail -n +2 | sed 's/^/    /'
if [[ "$a" != "$b" ]]; then
  echo "check-intel-qsqlite: FAILED, the bundled qsqlite driver is not the rebuilt one" >&2
  exit 1
fi
echo "check-intel-qsqlite: OK, the bundled qsqlite driver is the rebuilt one"
