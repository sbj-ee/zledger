#!/usr/bin/env bash
# Check that zledger.app is self-contained, so it launches on a Mac without
# Homebrew or a Qt install.
#   usage: scripts/check-macos-bundle.sh path/to/zledger.app [arm64|x86_64]
#
# Every Mach-O file (main binary, frameworks, dylibs, plugins) is checked:
#   - each linked library, its own install name, and each LC_RPATH must be
#     @rpath/..., @executable_path/..., @loader_path/..., or under /System/ or
#     /usr/lib/. Anything else (/opt/homebrew, /usr/local/opt,
#     /usr/local/Cellar, a Qt install directory, ...) fails.
#   - the main binary must search @executable_path/../Frameworks.
# The cocoa platform plugin, the offscreen platform plugin, the qsqlite SQL
# driver, qt.conf, and a bundled libsodium must exist, and the ad-hoc signature
# must verify.
set -euo pipefail
# Parse saved otool -L or -D output from stdin or the named file.
# Thin files start with "<path>:"; universal files print one header per slice,
# such as "<path> (architecture arm64):". Headers begin in column 0 and end in
# a colon; dependencies are indented.
parse_otool() {
  awk '
    /^[[:space:]]*$/ { next }
    /^[^[:space:]]/ && /:[[:space:]]*$/ { next }
    {
      sub(/^[[:space:]]+/, "")
      i = index($0, " (compatibility version"); if (i > 0) $0 = substr($0, 1, i - 1)
      sub(/[[:space:]]+$/, "")
      print
    }' "$@"
}

allowed='^(@rpath/|@executable_path/|@loader_path/|/System/|/usr/lib/)'
n=0; hits=0
problem() { echo "  PROBLEM: $*"; hits=$((hits + 1)); }

check_ref() { # file kind reference
  if ! [[ "$3" =~ $allowed ]]; then
    problem "$1: $2 $3"
  fi
}

# Test entry point: check saved otool output without otool or a Mac.
if [[ "${1:-}" == --parse-otool ]]; then
  saved="${2:?usage: check-macos-bundle.sh --parse-otool FILE}"
  [[ -f "$saved" ]] || { echo "check-macos-bundle: no such file: $saved" >&2; exit 2; }
  parsed=$(parse_otool "$saved")
  if [[ -z "$parsed" ]]; then
    problem "$saved: no dependencies found"
  else
    while IFS= read -r dep; do
      echo "  $dep"
      check_ref "$saved" "links" "$dep"
    done <<< "$parsed"
  fi
  (( hits == 0 )) || exit 1
  exit 0
fi

app="${1:?usage: check-macos-bundle.sh path/to/zledger.app [arm64|x86_64]}"
main="$app/Contents/MacOS/zledger"
[[ -x "$main" ]] || { echo "check-macos-bundle: not an app bundle: $app" >&2; exit 2; }

# During packaging the app is built for the current runner's architecture.
arch="${2:-$(uname -m)}"
case "$arch" in
  arm64|x86_64) ;;
  *) echo "check-macos-bundle: unsupported architecture: $arch" >&2; exit 2 ;;
esac

main_archs=$(lipo -archs "$main") || { echo "check-macos-bundle: cannot read architectures of $main" >&2; exit 1; }
if [[ " $main_archs " != *" $arch "* ]]; then
  echo "check-macos-bundle: FAILED, main binary ($main_archs) has no $arch slice" >&2
  exit 1
fi
if ! otool -l -arch "$arch" "$main" >/dev/null; then
  echo "check-macos-bundle: FAILED, cannot read the $arch slice of the main binary" >&2
  exit 1
fi

while IFS= read -r -d '' f; do
  [[ -L "$f" ]] && continue
  file -b "$f" | grep -q 'Mach-O' || continue
  n=$((n + 1))
  rel="${f#"$app"/}"
  if ! file_archs=$(lipo -archs "$f"); then
    problem "$rel: cannot read architectures"
    continue
  fi
  if [[ " $file_archs " != *" $arch "* ]]; then
    problem "$rel: no $arch slice (has $file_archs)"
    continue
  fi
  # Linked libraries, own install name, and run-path search entries of this slice.
  if ! links=$(otool -L -arch "$arch" "$f") || ! ids=$(otool -D -arch "$arch" "$f") || ! loads=$(otool -l -arch "$arch" "$f"); then
    problem "$rel: cannot read the $arch slice with otool"
    continue
  fi
  while IFS= read -r dep; do
    [[ -n "$dep" ]] || continue
    check_ref "$rel" "links" "$dep"
    case "$dep" in
      @rpath/*.framework/*)
        if [[ ! -e "$app/Contents/Frameworks/${dep#@rpath/}" ]]; then
          problem "$rel: missing bundled framework for $dep"
        fi
        ;;
    esac
  done < <(printf '%s\n' "$links" | parse_otool)
  while IFS= read -r id; do
    [[ -n "$id" ]] || continue
    check_ref "$rel" "install name" "$id"
  done < <(printf '%s\n' "$ids" | parse_otool)
  while IFS= read -r rp; do
    [[ -n "$rp" ]] || continue
    check_ref "$rel" "rpath" "$rp"
  done < <(printf '%s\n' "$loads" | awk '/LC_RPATH/ { want = 1; next } want && $1 == "path" { print $2; want = 0 }')
done < <(find "$app/Contents" -type f -print0)

if (( n == 0 )); then
  problem "no Mach-O files found"
fi
if ! otool -l -arch "$arch" "$main" | awk '/LC_RPATH/ { want = 1; next } want && $1 == "path" { print $2; want = 0 }'      | grep -qx '@executable_path/../Frameworks'; then
  problem "main binary has no rpath @executable_path/../Frameworks"
fi

for need in Contents/PlugIns/platforms/libqcocoa.dylib \
            Contents/PlugIns/platforms/libqoffscreen.dylib \
            Contents/PlugIns/sqldrivers/libqsqlite.dylib \
            Contents/Resources/qt.conf \
            Contents/Resources/zledger.icns; do
  [[ -e "$app/$need" ]] || problem "missing $need"
done
if ! find "$app/Contents/Frameworks" -maxdepth 1 -name 'libsodium*.dylib' | grep -q .; then
  problem "missing Contents/Frameworks/libsodium*.dylib"
fi
while IFS= read -r -d '' entry; do
  case "$(basename "$entry")" in
    Info.plist|MacOS|Frameworks|PlugIns|Resources|PkgInfo|_CodeSignature) ;;
    *) problem "unexpected entry in Contents: $(basename "$entry")" ;;
  esac
done < <(find "$app/Contents" -mindepth 1 -maxdepth 1 -print0)
while IFS= read -r -d '' link; do
  [[ -e "$link" ]] || problem "dangling symlink: $link -> $(readlink "$link")"
done < <(find "$app/Contents" -type l -print0)
# Every link in PlugIns and Frameworks must stay inside this app. Relative
# framework links such as Versions/Current -> A are expected.
while IFS= read -r outside; do
  [[ -n "$outside" ]] && problem "$outside"
done < <(python3 - "$app" <<'PY'
import os, sys
from pathlib import Path
app = Path(sys.argv[1]).resolve()
for sub in ("PlugIns", "Frameworks"):
    base = app / "Contents" / sub
    links = [base] if base.is_symlink() else []
    for root, dirs, files in os.walk(base, followlinks=False):
        for name in dirs + files:
            p = Path(root) / name
            if p.is_symlink():
                links.append(p)
    for p in links:
        target = p.resolve()
        try:
            target.relative_to(app)
            inside = True
        except ValueError:
            inside = False
        if not inside or os.path.isabs(os.readlink(p)):
            print(f"symlink points outside the app: {p.relative_to(app)} -> {os.readlink(p)}")
PY
)
if ! codesign --verify --deep --strict "$app" 2>/dev/null; then
  problem "ad-hoc signature does not verify"
fi

echo "check-macos-bundle: $n Mach-O files checked for ${arch} (main binary, frameworks, dylibs, plugins)"
echo "check-macos-bundle: main binary links:"
otool -L -arch "$arch" "$main" | parse_otool | sed 's/^/    /'
echo "check-macos-bundle: main binary rpaths: $(otool -l -arch "$arch" "$main" | awk '/LC_RPATH/ { want = 1; next } want && $1 == "path" { printf "%s ", $2; want = 0 }')"
echo "check-macos-bundle: plugins: $(find "$app/Contents/PlugIns" -name '*.dylib' | wc -l | tr -d ' ')," \
     "frameworks: $(find "$app/Contents/Frameworks" -maxdepth 1 -name '*.framework' | wc -l | tr -d ' ')," \
     "dylibs: $(find "$app/Contents/Frameworks" -maxdepth 1 -name '*.dylib' | wc -l | tr -d ' ')"
echo "check-macos-bundle: plugin dirs: $(cd "$app/Contents/PlugIns" 2>/dev/null && ls | tr '\n' ' ')"
if [[ -e "$app/Contents/PlugIns/sqldrivers/libqsqlite.dylib" ]]; then
  echo "check-macos-bundle: qsqlite links:"
  otool -L -arch "$arch" "$app/Contents/PlugIns/sqldrivers/libqsqlite.dylib" | parse_otool | sed 's/^/    /'
fi
if (( hits > 0 )); then
  echo "check-macos-bundle: FAILED ($hits problem(s))" >&2
  exit 1
fi
echo "check-macos-bundle: OK, every reference is @rpath/@executable_path/@loader_path, /System, or /usr/lib"
