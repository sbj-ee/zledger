#!/usr/bin/env python3
"""Run the macOS bundle checker against saved otool output and a synthetic
bundle. Runs on Linux and macOS; the synthetic bundle uses fake macOS tools."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parent.parent
check = root / "scripts" / "check-macos-bundle.sh"
fx = root / "tests" / "fixtures"


def run(*args, env=None):
    p = subprocess.run(["bash", str(check), *map(str, args)], text=True,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
    return p.returncode, p.stdout


def expect_ok(result):
    assert result[0] == 0, result[1]
    return result[1]


def expect_problem(result, text):
    assert result[0] != 0, result[1]
    assert text in result[1], result[1]


out = expect_ok(run("--parse-otool", fx / "otool-universal.txt"))
assert "architecture" not in out, out
assert len(out.splitlines()) == 8, out
expect_ok(run("--parse-otool", fx / "otool-thin.txt"))

for name, bad in [
    ("otool-universal-homebrew.txt", "/opt/homebrew/opt/libsodium/lib/libsodium.26.dylib"),
    ("otool-universal-local.txt", "/usr/local/opt/qt/lib/QtCore.framework/Versions/A/QtCore"),
]:
    code, out = run("--parse-otool", fx / name)
    assert code == 1, out
    problems = [line for line in out.splitlines() if "PROBLEM:" in line]
    assert len(problems) == 1 and problems[0].endswith("links " + bad), out

with tempfile.TemporaryDirectory(prefix="zledger-bundle-test-") as t:
    tmp = Path(t)
    app = tmp / "zledger.app"
    bindir = tmp / "bin"
    bindir.mkdir()
    for f in ["MacOS/zledger", "PlugIns/platforms/libqcocoa.dylib",
              "PlugIns/platforms/libqoffscreen.dylib", "PlugIns/sqldrivers/libqsqlite.dylib",
              "Frameworks/QtCore.framework/Versions/A/QtCore", "Frameworks/libsodium.26.dylib"]:
        p = app / "Contents" / f
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("MACHO")
        p.chmod(0o755)
    for f in ["Resources/zledger.icns", "Resources/qt.conf", "Info.plist"]:
        p = app / "Contents" / f
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("data")
    (app / "Contents/Frameworks/QtCore.framework/Versions/Current").symlink_to("A")

    tools = {
        "file": """
if grep -q MACHO "$2"; then echo 'Mach-O universal binary'; else echo 'ASCII text'; fi
""",
        "otool": """
mode="$1"; shift
[[ "$1" == -arch && "$2" == arm64 ]] || { echo "otool: expected -arch arm64: $*" >&2; exit 1; }
f="$3"
case "$mode" in
  -L)
    echo "$f (architecture arm64):"
    if [[ -n "$FAKE_BAD" && "$f" == */QtCore ]]; then
      echo "$(printf '\\t')/opt/homebrew/lib/libbad.dylib (compatibility version 1.0.0, current version 1.0.0)"
    fi
    echo "$(printf '\\t')@rpath/QtCore.framework/Versions/A/QtCore (compatibility version 6.0.0, current version 6.0.0)"
    ;;
  -D) echo "$f (architecture arm64):" ;;
  -l)
    echo '      cmd LC_RPATH'
    echo '         path @executable_path/../Frameworks (offset 12)'
    ;;
  *) exit 1 ;;
esac
""",
        "lipo": """
if [[ -n "$FAKE_NO_ARM" && "$2" == */libqsqlite.dylib ]]; then
  echo x86_64
else
  echo x86_64 arm64
fi
""",
        "codesign": "exit 0\n",
    }
    for name, body in tools.items():
        body = body.replace("\\\\t", "\\t")
        p = bindir / name
        p.write_text("#!/usr/bin/env bash\n" + body)
        p.chmod(0o755)

    base = dict(os.environ, PATH=str(bindir) + os.pathsep + os.environ["PATH"],
                FAKE_BAD="", FAKE_NO_ARM="")
    expect_ok(run(app, "arm64", env=base))
    expect_problem(run(app, "arm64", env=dict(base, FAKE_BAD="1")),
                   "links /opt/homebrew/lib/libbad.dylib")
    expect_problem(run(app, "arm64", env=dict(base, FAKE_NO_ARM="1")), "no arm64 slice")

    outside = tmp / "outside"
    outside.write_text("data")
    link = app / "Contents/Frameworks/liboutside.dylib"
    link.symlink_to(outside)
    expect_problem(run(app, "arm64", env=base), "symlink points outside the app")
    link.unlink()

    (app / "Contents/PlugIns/platforms/libqcocoa.dylib").unlink()
    expect_problem(run(app, "arm64", env=base), "missing Contents/PlugIns/platforms/libqcocoa.dylib")

print("test-macos-bundle: OK")
