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
    for line in run("otool", "-L", "-arch", "arm64", str(p)).splitlines():
        stripped = line.strip()
        if not stripped:
            continue
        # Skip headers for thin or universal files.
        if line[0] not in " 	" and stripped.endswith(":"):
            continue
        out.append(stripped.split(" (")[0])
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


qtplugins = Path(sys.argv[3]) if len(sys.argv) > 3 else None


def inside_app(path):
    try:
        path.relative_to(app)
        return True
    except ValueError:
        return False


# Replace symlinks that leave the bundle with real copies of their targets,
# before scanning dependencies. Internal framework links stay as they are.
for sub in ("PlugIns", "Frameworks"):
    base = contents / sub
    if base.is_symlink():
        sys.exit(f"finish-macos-bundle: ERROR: {base} itself is a symlink")
    for root, dirs, files in os.walk(base, topdown=True, followlinks=False):
        for name in list(dirs) + list(files):
            p = Path(root) / name
            if not p.is_symlink():
                continue
            target = p.resolve()
            if p.exists() and inside_app(target) and not os.path.isabs(os.readlink(p)):
                continue
            raw = os.readlink(p)
            source = target if p.exists() and not inside_app(target) else None
            if source is None:
                # A copied Homebrew link may be relative to the original
                # Homebrew prefix rather than to the bundle.
                parts = Path(raw).parts
                candidates = []
                if "Cellar" in parts:
                    rest = Path(*parts[parts.index("Cellar"):])
                    candidates += [Path("/opt/homebrew") / rest, Path("/usr/local") / rest]
                rel = p.relative_to(base)
                if sub == "PlugIns" and qtplugins is not None:
                    candidates.append(qtplugins / rel)
                if sub == "Frameworks":
                    candidates += [d / rel for d in search]
                for c in candidates:
                    if c.exists():
                        source = c.resolve()
                        break
            if source is None:
                continue
            print(f"finish-macos-bundle: replacing external symlink {p.relative_to(app)} -> {raw} "
                  f"with a copy of {source}")
            p.unlink()
            if source.is_dir():
                shutil.copytree(source, p, symlinks=False,
                                ignore=lambda d, names: [n for n in names if not (Path(d) / n).exists()])
                writable(p)
                if name in dirs:
                    dirs.remove(name)
            else:
                shutil.copy2(source, p)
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
        shutil.copy2((current / binary).resolve(), target / binary)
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

# Last resort: anything still dangling prevents codesign from verifying the
# bundle. Never silently drop a required plugin or library.
required = {
    "Contents/PlugIns/platforms/libqcocoa.dylib",
    "Contents/PlugIns/platforms/libqoffscreen.dylib",
    "Contents/PlugIns/sqldrivers/libqsqlite.dylib",
}
for root, dirs, files in os.walk(contents, topdown=True, followlinks=False):
    for name in list(dirs) + list(files):
        p = Path(root) / name
        if p.is_symlink() and not p.exists():
            rel = p.relative_to(app).as_posix()
            raw = os.readlink(p)
            print("!" * 72, file=sys.stderr)
            print(f"::warning::finish-macos-bundle: LAST RESORT: cannot repair dangling symlink "
                  f"{rel} -> {raw}", file=sys.stderr)
            print("!" * 72, file=sys.stderr)
            if rel in required or rel.startswith("Contents/Frameworks/libsodium"):
                sys.exit(f"finish-macos-bundle: ERROR: required file is missing: {rel}")
            print(f"::warning::finish-macos-bundle: removing dangling symlink {rel}", file=sys.stderr)
            p.unlink()
            if name in dirs:
                dirs.remove(name)
