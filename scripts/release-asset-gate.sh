#!/usr/bin/env bash
# Shared release gate, used by the release workflow and by CI.
#   usage: scripts/release-asset-gate.sh DIST VERSION
#          scripts/release-asset-gate.sh --macos path/to/zledger.dmg
# DIST holds the downloaded artifacts zledger-release-linux and
# zledger-release-macos. Publishing adds SHA256SUMS and SHA256SUMS.minisig,
# for exactly five release assets. CI uses --macos for the DMG it just built.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"

check_mac() {
  local expected="${2:-$(tr -d '[:space:]' < "$here/../VERSION")}"
  bash "$here/check-macos-dmg.sh" "$1" 10485760 arm64 "$expected"
}

if [[ "${1:-}" == --macos ]]; then
  check_mac "${2:?usage: release-asset-gate.sh --macos path/to/zledger.dmg}" "$(tr -d '[:space:]' < "$here/../VERSION")"
  exit 0
fi

dist="${1:?usage: release-asset-gate.sh DIST VERSION}"
version="${2:?usage: release-asset-gate.sh DIST VERSION}"
linux="zledger-release-linux/zledger_${version}_amd64.deb"
server="zledger-release-linux/zledger-server_${version}_amd64.deb"
mac="zledger-release-macos/zledger-${version}-Darwin.dmg"

fail=0
for f in "$linux" "$server" "$mac"; do
  if [[ ! -f "$dist/$f" ]]; then
    echo "::error::Missing expected release asset: $dist/$f"
    fail=1
  fi
done

# No other packages may be uploaded, such as a dropped Intel macOS DMG.
if [[ -d "$dist" ]]; then
  while IFS= read -r -d '' f; do
    rel="${f#"$dist"/}"
    case "$rel" in
      "$linux"|"$server"|"$mac") ;;
      *) echo "::error::Unexpected release package: $rel"; fail=1 ;;
    esac
  done < <(find "$dist" -type f \( -name '*.deb' -o -name '*.dmg' \) -print0)
fi

"$here/check-release-assets.sh" || fail=1
[[ "$fail" == 0 ]] || exit 1
check_mac "$dist/$mac" "$version"
echo "release-asset-gate: OK (both packages and the macOS bundle)"
