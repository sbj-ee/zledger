#!/usr/bin/env python3
"""Complete a macdeployqt bundle before install names are fixed and signed.

Homebrew splits Qt into several packages. macdeployqt may copy an optional
plugin (PDF or SVG image formats, virtual keyboard) without the Qt framework
it needs. Copy any missing Qt framework and its dependencies from the selected
Qt installation, then remove dangling symlinks, which make codesign fail.
  usage: finish-macos-bundle.py path/to/zledger.app QT_LIB_DIR
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

app = Path(sys.argv[1]).resolve()
qtlib = Path(sys.argv[2])
contents = app / "Contents"
frameworks = contents / "Frameworks"


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True).stdout


def machos():
    for root, dirs, files in os.walk(contents, followlinks=False):
        for name in files:
            p = Path(root) / name
            if p.is_symlink():
                continue
            with open(p, "rb") as f:
                magic = f.read(4)
            if magic in (b"\xcf\xfa\xed\xfe", b"\xfe\xed\xfa\xcf", b"\xce\xfa\xed\xfe",
                         b"\xfe\xed\xfa\xce", b"\xca\xfe\xba\xbe"):
                yield p


def deps(p):
    out = []
    for line in run("otool", "-L", str(p)).splitlines()[1:]:
        line = line.strip()
        if line:
            out.append(line.split(" (")[0])
    return out


def bundle_name(dep):
    """Return the Frameworks-relative name of a non-system dependency."""
    if dep.startswith(("/System/", "/usr/lib/")):
        return None
    parts = dep.split("/")
    for i, part in enumerate(parts):
        if part.endswith(".framework") and i + 1 < len(parts):
            return "/".join(parts[i:])
    if dep.startswith(("@rpath/", "@loader_path/", "@executable_path/", "/opt/homebrew/", "/usr/local/")):
        return parts[-1]
    return None


search = [qtlib]
real_lib = qtlib.resolve()
if real_lib not in search:
    search.append(real_lib)
for prefix in (Path("/opt/homebrew/opt/qt"), Path("/usr/local/opt/qt")):
    base = str(prefix.parent.parent) + "/"
    if str(qtlib).startswith(base) and (prefix / "lib").is_dir():
        if prefix / "lib" not in search:
            search.append(prefix / "lib")


def find_framework(name):
    for d in search:
        if (d / name).exists():
            return d / name
    if str(qtlib).startswith(("/opt/homebrew/", "/usr/local/")):
        for opt in (Path("/opt/homebrew/opt"), Path("/usr/local/opt")):
            for keg in sorted(opt.glob("qt*")):
                candidate = keg / "lib" / name
                if candidate.exists():
                    return candidate
    return None


def writable(root):
    for r, dirs, files in os.walk(root):
        os.chmod(r, os.stat(r).st_mode | 0o700)
        for n in files:
            p = os.path.join(r, n)
            if not os.path.islink(p):
                os.chmod(p, os.stat(p).st_mode | 0o200)


for _ in range(20):
    copied = False
    missing = set()
    for p in list(machos()):
        for dep in deps(p):
            name = bundle_name(dep)
            if not name or (frameworks / name).exists():
                continue
            first = name.split("/")[0]
            if first.endswith(".framework") and not (frameworks / first).exists():
                missing.add(first)
    for fw in sorted(missing):
        src = find_framework(fw)
        if src is None:
            print(f"finish-macos-bundle: cannot find {fw}")
            continue
        src = src.resolve()
        dst = frameworks / fw
        print(f"finish-macos-bundle: copying missing framework {fw}")
        # Copy only what a deployed framework needs: versioned binaries and resources.
        (dst / "Versions").mkdir(parents=True)
        versions = src / "Versions"
        current = (versions / "Current").resolve()
        target = dst / "Versions" / current.name
        target.mkdir()
        binary = fw[: -len(".framework")]
        shutil.copy2(current / binary, target / binary)
        if (current / "Resources").is_dir():
            def skip_dangling(directory, names):
                return [n for n in names if not (Path(directory) / n).exists()]
            shutil.copytree(current / "Resources", target / "Resources", symlinks=False,
                            ignore=skip_dangling)
        (versions_link := dst / "Versions" / "Current").symlink_to(current.name)
        (dst / binary).symlink_to(Path("Versions") / "Current" / binary)
        if (target / "Resources").is_dir():
            (dst / "Resources").symlink_to(Path("Versions") / "Current" / "Resources")
        writable(dst)
        subprocess.run(["install_name_tool", "-id", f"@rpath/{fw}/Versions/{current.name}/{binary}",
                        str(target / binary)], check=True)
        copied = True
    if not copied:
        break

# Remove dangling symlinks. Deployed frameworks sometimes carry links to
# headers or modules that were not copied; codesign fails on them.
for root, dirs, files in os.walk(contents, topdown=True, followlinks=False):
    for name in list(dirs) + list(files):
        p = Path(root) / name
        if p.is_symlink() and not p.exists():
            print(f"finish-macos-bundle: removing dangling symlink {p.relative_to(app)} -> {os.readlink(p)}")
            p.unlink()
            if name in dirs:
                dirs.remove(name)
