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
hdiutil attach -nobrowse -readonly -mountpoint "$mnt" "$dmg" >/dev/null
[[ -d "$mnt/zledger.app" ]] || { echo "check-macos-dmg: FAILED, no zledger.app in $dmg" >&2; exit 1; }
echo "check-macos-dmg: architecture: $(lipo -archs "$mnt/zledger.app/Contents/MacOS/zledger")"

# Work on a writable copy so the smoke launch cannot depend on the mount.
work=$(mktemp -d "${TMPDIR:-/tmp}/zledger-app.XXXXXX")
trap 'cleanup; rm -rf "$work"' EXIT
cp -R "$mnt/zledger.app" "$work/"
bash "$here/check-macos-bundle.sh" "$work/zledger.app"

out=$(QT_QPA_PLATFORM=offscreen "$work/zledger.app/Contents/MacOS/zledger" --version)
echo "check-macos-dmg: smoke launch: $out"
[[ "$out" == zledger* ]] || { echo "check-macos-dmg: FAILED, unexpected --version output" >&2; exit 1; }
