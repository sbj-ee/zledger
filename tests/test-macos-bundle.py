#!/usr/bin/env python3
"""Run the macOS bundle checker against saved otool output and a synthetic
bundle. Runs on Linux and macOS; the synthetic bundle uses fake macOS tools."""
import os
import plistlib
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
    for f in ["MacOS/zledger", "MacOS/zledger-diff", "PlugIns/platforms/libqcocoa.dylib",
              "PlugIns/platforms/libqoffscreen.dylib", "PlugIns/sqldrivers/libqsqlite.dylib",
              "Frameworks/QtCore.framework/Versions/A/QtCore", "Frameworks/libsodium.26.dylib"]:
        p = app / "Contents" / f
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("MACHO")
        p.chmod(0o755)
    for f in ["Resources/zledger.icns", "Resources/qt.conf"]:
        p = app / "Contents" / f
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text("data")
    plist = app / "Contents/Info.plist"
    valid_plist = (fx / "Info-valid.plist").read_bytes()
    plist.write_bytes(valid_plist)
    version = plistlib.loads(valid_plist)["CFBundleShortVersionString"]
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
    out = expect_ok(run(app, "arm64", version, env=base))
    assert "Info.plist CFBundleIdentifier=io.github.sbj-ee.zledger" in out, out

    # Exercise the same plutil invocation on Linux with a fake plutil.
    plutil_dir = tmp / "plutil-bin"
    plutil_dir.mkdir()
    fake_plutil = plutil_dir / "plutil"
    fake_plutil.write_text("""#!/usr/bin/env python3
import plistlib, sys
a = sys.argv[1:]
if len(a) != 8 or a[0] != "-extract" or a[2:7] != ["raw", "-expect", "string", "-o", "-"]:
    sys.exit("plutil: unexpected arguments")
try:
    with open(a[7], "rb") as f:
        value = plistlib.load(f)[a[1]]
except Exception:
    sys.exit(1)
if not isinstance(value, str):
    sys.exit(1)
print(value)
""")
    fake_plutil.chmod(0o755)
    plutil_env = dict(base, PATH=str(plutil_dir) + os.pathsep + base["PATH"])

    for env in [base, plutil_env]:
        plist.write_bytes((fx / "Info-blank.plist").read_bytes())
        result = run(app, "arm64", version, env=env)
        for key in ["CFBundleName", "CFBundleIdentifier", "CFBundleExecutable",
                    "CFBundleShortVersionString", "CFBundleVersion"]:
            expect_problem(result, key + " is blank")
        plist.write_bytes(valid_plist)
        expect_ok(run(app, "arm64", version, env=env))
        expect_problem(run(app, "arm64", "99.0.0", env=env),
                       "CFBundleShortVersionString is " + version + ", expected 99.0.0")

    for key in ["CFBundleName", "CFBundleIdentifier", "CFBundleExecutable",
                "CFBundleShortVersionString", "CFBundleVersion"]:
        data = plistlib.loads(valid_plist)
        del data[key]
        plist.write_bytes(plistlib.dumps(data))
        expect_problem(run("--check-plist", app, version, env=base), key + " is missing")
        data[key] = "   "
        plist.write_bytes(plistlib.dumps(data))
        expect_problem(run("--check-plist", app, version, env=base), key + " is blank")

    plist.write_bytes(b"not a plist")
    expect_problem(run(app, "arm64", version, env=base), "CFBundleName is missing")
    plist.unlink()
    expect_problem(run(app, "arm64", version, env=base), "missing Contents/Info.plist")
    plist.write_bytes(valid_plist)

    # The default expected version comes from the repository VERSION file.
    data = plistlib.loads(valid_plist)
    repo_version = (root / "VERSION").read_text().strip()
    data["CFBundleShortVersionString"] = repo_version
    plist.write_bytes(plistlib.dumps(data))
    expect_ok(run(app, "arm64", env=base))
    data["CFBundleShortVersionString"] = "99.0.0"
    plist.write_bytes(plistlib.dumps(data))
    expect_problem(run(app, "arm64", env=base), "expected " + repo_version)
    plist.write_bytes(valid_plist)

    # Stapling adds the notarization ticket as a regular file after signing.
    signature = app / "Contents/_CodeSignature"
    signature.mkdir()
    (signature / "CodeResources").write_bytes(b"signature")
    expect_ok(run(app, "arm64", version, env=base))

    ticket = app / "Contents/CodeResources"
    ticket.write_bytes(b"fake notarization ticket")
    expect_ok(run(app, "arm64", version, env=base))

    unexpected = app / "Contents/unexpected.txt"
    unexpected.write_text("data")
    expect_problem(run(app, "arm64", version, env=base),
                   "unexpected entry in Contents: unexpected.txt")
    unexpected.unlink()

    ticket.unlink()
    ticket.mkdir()
    expect_problem(run(app, "arm64", version, env=base),
                   "Contents/CodeResources must be a regular file")
    ticket.rmdir()

    ticket.symlink_to(plist)
    expect_problem(run(app, "arm64", version, env=base),
                   "Contents/CodeResources must be a regular file")
    ticket.unlink()

    ticket.symlink_to(app / "Contents" / "missing-ticket")
    expect_problem(run(app, "arm64", version, env=base),
                   "Contents/CodeResources must be a regular file")
    ticket.unlink()

    # A bundle with a stapled ticket must still have a valid signature.
    ticket.write_bytes(b"fake notarization ticket")
    bad_sign_dir = tmp / "bad-codesign-bin"
    bad_sign_dir.mkdir()
    bad_sign = bad_sign_dir / "codesign"
    with bad_sign.open("w") as f:
        print("#!/usr/bin/env bash", file=f)
        print("exit 1", file=f)
    bad_sign.chmod(0o755)
    expect_problem(run(app, "arm64", version,
                       env=dict(base, PATH=str(bad_sign_dir) + os.pathsep + base["PATH"])),
                   "code signature does not verify")
    ticket.unlink()
    (signature / "CodeResources").unlink()
    signature.rmdir()

    expect_problem(run(app, "arm64", version, env=dict(base, FAKE_BAD="1")),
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
