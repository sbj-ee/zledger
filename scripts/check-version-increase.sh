#!/usr/bin/env bash
# Version-increase check for pull requests: the version in CMakeLists.txt
# (project(zledger VERSION x.y.z)) must be greater than the base branch's,
# unless the base branch has no version yet (the initial scaffold).
#   scripts/check-version-increase.sh <base-ref>     e.g. origin/main
set -euo pipefail
cd "$(dirname "$0")/.."

base="${1:?usage: check-version-increase.sh <base-ref>}"

extract() { sed -nE 's/^project\(zledger VERSION ([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' | head -n1; }

head_ver=$(extract < CMakeLists.txt)
[ -n "$head_ver" ] || { echo "check-version-increase: no project(zledger VERSION x.y.z) in CMakeLists.txt" >&2; exit 1; }

if ! git cat-file -e "${base}:CMakeLists.txt" 2>/dev/null; then
  echo "check-version-increase: OK ($base has no CMakeLists.txt yet; $head_ver is the first version)"
  exit 0
fi
base_ver=$(git show "${base}:CMakeLists.txt" | extract)
if [ -z "$base_ver" ]; then
  echo "check-version-increase: OK (no version on $base; $head_ver)"
  exit 0
fi

if [ "$head_ver" != "$base_ver" ] \
   && [ "$(printf '%s\n%s\n' "$base_ver" "$head_ver" | sort -V | tail -n1)" = "$head_ver" ]; then
  echo "check-version-increase: OK ($base_ver on $base -> $head_ver)"
else
  echo "check-version-increase: version $head_ver is not greater than $base_ver on $base." >&2
  echo "Every pull request bumps project(zledger VERSION ...) in CMakeLists.txt and the VERSION file." >&2
  exit 1
fi
