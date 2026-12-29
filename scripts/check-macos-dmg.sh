#!/usr/bin/env bash
# Mount a zledger DMG read-only and check the app inside it.
#   usage: scripts/check-macos-dmg.sh path/to/zledger.dmg [min-size-bytes]
# Fails if the DMG is smaller than min-size-bytes (default 10 MiB: the
# unbundled 0.3.0 DMGs were about 320 KB), if zledger.app is missing, or if
# scripts/check-macos-bundle.sh fails on it.
set -euo pipefail
dmg="${1:?usage: check-macos-dmg.sh path/to/zledger.dmg [min-size-bytes]}"
min="${2:-10485760}"
here="$(cd "$(dirname "$0")" && pwd)"

size=$(stat -f %z "$dmg")
echo "check-macos-dmg: $(basename "$dmg") is $size bytes ($(du -h "$dmg" | cut -f1 | tr -d ' '))"
if (( size < min )); then
  echo "check-macos-dmg: FAILED, $(basename "$dmg") is smaller than $min bytes (Qt not bundled?)" >&2
  exit 1
fi

mnt=$(mktemp -d "${TMPDIR:-/tmp}/zledger-dmg.XXXXXX")
cleanup() { hdiutil detach "$mnt" -quiet || hdiutil detach "$mnt" -force -quiet || true; rmdir "$mnt" 2>/dev/null || true; }
trap cleanup EXIT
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
[[ -d "$mnt/zledger.app" ]] || { echo "check-macos-dmg: FAILED, no zledger.app in $dmg" >&2; exit 1; }
echo "check-macos-dmg: architecture: $(lipo -archs "$mnt/zledger.app/Contents/MacOS/zledger")"

# Work on a writable copy so the smoke launch cannot depend on the mount.
work=$(mktemp -d "${TMPDIR:-/tmp}/zledger-app.XXXXXX")
trap 'cleanup; rm -rf "$work"' EXIT
cp -R "$mnt/zledger.app" "$work/"
bash "$here/check-macos-bundle.sh" "$work/zledger.app"

archs=$(lipo -archs "$work/zledger.app/Contents/MacOS/zledger")
host=$(uname -m)
# The release asset gate runs on Apple Silicon and also checks the Intel DMG.
# The Intel build job smoke-launches that DMG on an Intel runner.
if [[ " $archs " != *" $host "* ]]; then
  echo "check-macos-dmg: smoke launch skipped here (binary $archs, host $host); the matching build job runs it"
  exit 0
fi
# Use only the plugins inside the bundle.
out=$(env -u QT_PLUGIN_PATH -u QT_QPA_PLATFORM_PLUGIN_PATH QT_QPA_PLATFORM=offscreen \
  "$work/zledger.app/Contents/MacOS/zledger" --version)
echo "check-macos-dmg: smoke launch: $out"
[[ "$out" == zledger* ]] || { echo "check-macos-dmg: FAILED, unexpected --version output" >&2; exit 1; }
