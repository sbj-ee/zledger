#!/usr/bin/env bash
# Check that release.yml publishes the package names the updater selects.
# The expected names are the ones produced by packageAssetName() in core/Update.cpp.
set -euo pipefail
cd "$(dirname "$0")/.."

version=$(sed -nE 's/^project\(zledger VERSION ([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' CMakeLists.txt | head -n1)
workflow=.github/workflows/release.yml

linux="zledger_${version}_amd64.deb"
arm="zledger-${version}-Darwin.dmg"

fail=0
need() {
  if ! grep -Fq "$1" "$workflow"; then
    echo "check-release-assets: $workflow does not mention $1" >&2
    fail=1
  fi
}

# release.yml uses the version from the tag, written as ${version} or ${VERSION}.
need 'zledger_${version}_amd64.deb'
need 'zledger-server_${version}_amd64.deb'
need 'zledger-${version}-Darwin.dmg'
need "SHA256SUMS"
need "SHA256SUMS.minisig"
need "scripts/release-asset-gate.sh"

if ! grep -q '^  asset-gate:' "$workflow"; then
  echo "check-release-assets: release.yml has no asset-gate job" >&2
  fail=1
fi

if [ "$fail" -ne 0 ]; then
  exit 1
fi
echo "check-release-assets: OK (${linux}, ${arm}, SHA256SUMS, SHA256SUMS.minisig)"
