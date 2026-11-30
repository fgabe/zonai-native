"""Assemble the Linux compiler of Zonai Native and pack it as an AppImage; never includes game content.

    .venv/bin/python tools/package_hwaoi_linux.py --out work/release/zonai-native-linux \\
        --appimage work/release/Zonai-Native-<version>-x86_64.AppImage

The same model as the Windows compiler ZIP (tools/package_hwaoi_compiler.py): the player's PC compiles the game from
their own NUP. The folder has the Windows bundle's layout, so compiler/backend.py treats both alike:

    python/      python-build-standalone 3.14 with an Xft Tcl/Tk and tools/requirements-hwaoi.txt
    llvm/        clang, lld and llvm-ar of LLVM 23, and llvm/sysroot: the files of the Steam Runtime 3 "sniper" SDK
                 (glibc 2.31) a game build reads, so the game runs on any distribution at least as new as SteamOS 3
    deps/        Vulkan headers, VMA and a static zstd
    bin/         ninja, libSDL3.so.0 and libz.so.1 (both delivered beside the game)
    translator/  the managed shader translator, self-contained for linux-x64 (tools/build_xlate_hwaoi.py)
    source/      the committed source (package_hwaoi_compiler.source_files)
    licenses/, bundle.json, AppRun, zonai-native.desktop, zonai-native.png

The pinned downloads, the sysroot and Tk build come from tools/make_release_linux.py. Before packing, the runtime is
compiled against the folder's own sysroot (a failure there would otherwise show up only on a player's PC), the folder
passes the content guard and a glibc floor, and its Python runs the compiler's bundle check and window self-test.
Needs network access on the first run, make, the .NET 10 SDK and the generated C of one local build (for the runtime
compile check only: nothing of it is packaged).
"""
from __future__ import annotations
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_game  # noqa: E402
import make_release as mr  # noqa: E402
import make_release_linux as mrl  # noqa: E402
import package_hwaoi_compiler as pkg  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
WORK = mr.WORK
CHECK = mrl.CHECK
NAME = "Zonai Native"
APP_ID = "zonai-native"


def digest(path):
    with open(path, "rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def build_deps(out, llvm, sysroot):
    """deps/: Vulkan headers, VMA, static zstd (make_release_linux lays them out under runtime/deps)."""
    stage = CHECK / "deps-stage"
    shutil.rmtree(stage, ignore_errors=True)
    mrl.build_deps(stage, llvm, sysroot)
    shutil.copytree(stage / "runtime" / "deps", out / "deps")


def build_bin(out, sysroot):
    b = out / "bin"
    b.mkdir(parents=True, exist_ok=True)
    shutil.copy2(mr.unpack("ninja-linux") / "ninja", b / "ninja")
    (b / "ninja").chmod(0o755)
    shutil.copy2((sysroot / "usr/lib/x86_64-linux-gnu/libSDL3.so.0").resolve(), b / "libSDL3.so.0")
    shutil.copy2((sysroot / "lib/x86_64-linux-gnu/libz.so.1").resolve(), b / "libz.so.1")


def build_translator(out):
    xl = ROOT / "work/build/hwaoi196608/xlate-release-linux"   # build_xlate_hwaoi.py writes only below there
    shutil.rmtree(xl, ignore_errors=True)
    for workspace in (ROOT / "work/toolchain").glob("xlate-hwaoi-*"):   # it refuses to reuse a kept workspace
        shutil.rmtree(workspace)
    mr.run([sys.executable, ROOT / "tools/build_xlate_hwaoi.py", "--online", "--no-vendor-reference", "--out", xl])
    dst = out / "translator"
    shutil.copytree(xl, dst, ignore=shutil.ignore_patterns("*.pdb", "build-report.json"))
    for name in ("totk_xlate", "totk_xlate.id"):
        if not (dst / name).is_file():
            sys.exit(f"translator build lacks {name}")
    (dst / "totk_xlate").chmod(0o755)


def runtime_check(out, llvm, sysroot, generated, name="rtlib"):
    """Compiles the runtime with the folder's LLVM against a sysroot, as a player's build will (it fails here, not on
    their PC), and returns the build folder whose ninja log lists the headers the sysroot copy needs."""
    build = CHECK / name
    shutil.rmtree(build, ignore_errors=True)
    mr.run([sys.executable, ROOT / "tools/build_game.py", "--make-runtime-lib", "--toolchain", llvm, "--sysroot", sysroot,
            "--deps", out / "deps", "--ninja", out / "bin/ninja", "--version", "hwaoi196608", "--gen", generated,
            "--expected", generated / "expected.json", "--out", build])
    return build


def build_sysroot(out, llvm, sysroot, rtlib):
    """llvm/sysroot: the sysroot files a game build reads (make_release_linux.used_sysroot_files works on its own
    release layout, staged here: runtime/libtotkrt.a, the install-side sources and runtime/deps)."""
    stage = CHECK / "sysroot-stage"
    shutil.rmtree(stage, ignore_errors=True)
    (stage / "runtime").mkdir(parents=True)
    shutil.copy2(rtlib / build_game.LIB_NAME, stage / "runtime" / build_game.LIB_NAME)
    for name in build_game.INSTALL_SIDE:
        shutil.copy2(ROOT / "runtime" / name, stage / "runtime" / name)
    shutil.copytree(out / "deps", stage / "runtime" / "deps")
    # The runtime's ninja file has deps = gcc: ninja folds each .d file into its own log and deletes it, and the
    # paths in it are relative to the checkout. used_sysroot_files reads absolute paths from *.d files, so the
    # headers ninja recorded are handed to it as one such file (without it only glibc's, copied whole, reached the
    # folder, and a player's compile stopped at SDL3/SDL.h).
    listed = subprocess.run([str(out / "bin/ninja"), "-f", str(rtlib / "build.ninja"), "-t", "deps"], cwd=ROOT, capture_output=True,
                            text=True, check=True).stdout
    headers = {str((ROOT / line.strip()).resolve()) for line in listed.splitlines()
               if line.startswith("    ") and line.strip()}
    if not any("/SDL3/" in h for h in headers):
        sys.exit("ninja -t deps lists no SDL3 header: the sysroot copy would be incomplete")
    (rtlib / "ninja-deps.d").write_text("deps: " + " ".join(sorted(headers)) + "\n", encoding="utf-8")
    files = mrl.used_sysroot_files(stage, llvm, sysroot, rtlib)
    root = str(sysroot.resolve()) + "/"
    print(f"sysroot: {sum(1 for h in headers if h.startswith(root))} headers of the runtime compile")
    mrl.build_sysroot(out, sysroot, files)


def build_python(out, llvm, sysroot):
    py = out / "python"
    shutil.copytree(mr.unpack("python-linux") / "python", py, symlinks=True,
                    ignore=shutil.ignore_patterns("test", "idlelib", "turtledemo", "__pycache__", "*.a"))
    exe = py / "bin" / "python3"
    env = dict(os.environ, PIP_DISABLE_PIP_VERSION_CHECK="1")
    mr.run([exe, "-m", "pip", "install", "--no-compile", "--only-binary", ":all:", "-r",
            ROOT / "tools/requirements-hwaoi.txt"], env=env, stdout=subprocess.DEVNULL)
    mr.run([exe, "-m", "pip", "uninstall", "-y", "pip"], stdout=subprocess.DEVNULL)
    mrl.build_tk_xft(out, llvm, sysroot)
    mrl.strip(py, out / "llvm/bin/llvm-strip")
    check = subprocess.run([str(exe), "-E", "-s", "-c", "import tkinter, numpy, lz4.block, zstandard, capstone; "
                            "print('python ok: Tcl', tkinter.Tcl().eval('info patchlevel'), 'numpy', numpy.__version__)"],
                           cwd="/", capture_output=True, text=True)
    if check.returncode:
        sys.exit("bundled python check failed:\n" + check.stderr)
    print(check.stdout.strip())


def build_source(out):
    for relative in pkg.source_files():
        target = out / "source" / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / relative, target)


def collect_licenses(out, sysroot):
    lic = out / "licenses"
    lic.mkdir(parents=True, exist_ok=True)
    doc = sysroot / "usr/share/doc"
    extra = mrl.tar_extract("sniper-sdk", WORK / "sniper-docs", ["usr/share/doc/zlib1g"])
    dotnet = Path(shutil.which("dotnet") or "/usr/bin/dotnet").resolve().parent
    pairs = [
        (mr.fetch("llvm-license"), "llvm-LICENSE.txt"),
        (doc / "libsdl3-0/copyright", "SDL3-copyright.txt"),
        (doc / "libopus0/copyright", "opus-copyright.txt"),
        (doc / "libvpx6/copyright", "libvpx-copyright.txt"),
        (doc / "libc6/copyright", "glibc-copyright.txt"),
        (doc / "gcc-10-base/copyright", "libstdc++-copyright.txt"),
        (doc / "libvulkan1/copyright", "vulkan-loader-copyright.txt"),
        (doc / "libxft2/copyright", "libXft-copyright.txt"),
        (doc / "libxrender1/copyright", "libXrender-copyright.txt"),
        (extra / "usr/share/doc/zlib1g/copyright", "zlib-copyright.txt"),
        (WORK / "vulkan-headers/LICENSE.md", "vulkan-headers-LICENSE.txt"),
        (WORK / "zstd/LICENSE", "zstd-LICENSE.txt"),
        (next((out / "python/lib").glob("python3.*/LICENSE.txt")), "python-LICENSE.txt"),
        (ROOT / "runtime/shaders/ffx/LICENSE.txt", "FidelityFX-FSR-LICENSE.txt"),
    ]
    for name in ("LICENSE.txt", "ThirdPartyNotices.txt"):   # the .NET runtime inside the self-contained translator
        if (dotnet / name).is_file():
            pairs.append((dotnet / name, f"dotnet-{name}"))
    for src, name in pairs:
        shutil.copy2(src, lic / name)
    for name, (url, sha) in pkg.LICENSES.items():   # ninja, libvpx PATENTS
        path = WORK / "licenses" / name
        if not path.is_file() or digest(path) != sha:
            path.parent.mkdir(parents=True, exist_ok=True)
            mr.run(["curl", "-fsSL", "-o", path, url])
            if digest(path) != sha:
                sys.exit(f"{url}: not the pinned file")
        shutil.copy2(path, lic / name)
    head = (out / "deps/include/vma/vk_mem_alloc.h").read_text(encoding="utf-8").split("*/")[0]
    (lic / "vulkan-memory-allocator-LICENSE.txt").write_text(head.lstrip("/*") + "\n", encoding="utf-8")


APPRUN = f"""#!/bin/sh
# The AppImage entry: the compiler window, run by the bundled Python from the read-only mount.
HERE="$(dirname "$(readlink -f "$0")")"
export PYTHONDONTWRITEBYTECODE=1
export TCL_LIBRARY="$HERE/python/lib/tcl9.0"
export TK_LIBRARY="$HERE/python/lib/tk9.0"
exec "$HERE/python/bin/python3" -E -s "$HERE/source/compiler/gui.py" --bundle "$HERE" "$@"
"""

DESKTOP = f"""[Desktop Entry]
Type=Application
Name={NAME}
Comment=Compiles Hyrule Warriors: Age of Imprisonment for this PC from your own game files
Exec=AppRun
Icon={APP_ID}
Categories=Game;
Terminal=false
"""


def draw_icon(path, size=256):
    """The project's own emblem (no game artwork): a gold diamond and core on a dark teal disc, written as a PNG."""
    import struct
    import zlib
    rows = bytearray()
    for y in range(size):
        rows.append(0)
        for x in range(size):
            dx, dy = x + 0.5 - 128, y + 0.5 - 128
            r, diamond = (dx * dx + dy * dy) ** 0.5, abs(dx) + abs(dy)
            if r > 120:
                px = (0, 0, 0, 0)
            elif r > 112 or 70 <= diamond <= 86 or r < 24:
                px = (64, 196, 186, 255) if r > 112 else (236, 196, 92, 255)
            else:
                px = (16, 58, 64, 255)
            rows.extend(px)
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    png = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)) +
           chunk(b"IDAT", zlib.compress(bytes(rows), 9)) + chunk(b"IEND", b""))
    Path(path).write_bytes(png)


def build_entry(out):
    (out / "AppRun").write_text(APPRUN, encoding="utf-8")
    (out / "AppRun").chmod(0o755)
    (out / f"{APP_ID}.desktop").write_text(DESKTOP, encoding="utf-8")
    draw_icon(out / f"{APP_ID}.png")
    (out / ".DirIcon").symlink_to(f"{APP_ID}.png")


def write_manifest(out, version):
    revision = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
    files = {p.relative_to(out).as_posix(): digest(p) for p in sorted(out.rglob("*"))
             if p.is_file() and not p.is_symlink() and p.name != "bundle.json"}
    # symlinks inside the tools (clang -> clang-23, sysroot library chains): listed under their own names too, so the
    # output copies them as files and the compiler finds every name it calls
    files.update({p.relative_to(out).as_posix(): digest(p) for p in sorted(out.rglob("*"))
                  if p.is_symlink() and p.is_file() and p.name != ".DirIcon"})
    (out / "bundle.json").write_text(json.dumps({"format": "hwaoi-compiler-v1", "version": version, "platform": "linux-x86_64",
                                                 "source_revision": revision, "files": dict(sorted(files.items())),
                                                 "game_content_included": False}, indent=2) + "\n", encoding="utf-8")
    return len(files)


def self_check(out):
    py = out / "python/bin/python3"
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", TCL_LIBRARY=str(out / "python/lib/tcl9.0"),
               TK_LIBRARY=str(out / "python/lib/tk9.0"))
    mr.run([py, "-E", "-s", out / "source/compiler/backend.py", "check", "--bundle", out], cwd="/", env=env)
    if os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"):
        mr.run([py, "-E", "-s", out / "source/compiler/gui.py", "--bundle", out, "--selftest"], cwd="/", env=env)
        print("self check: the compiler window opened and laid out its controls")
    else:
        print("self check: no display, window self-test skipped")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", type=Path, required=True, help="release folder under work/ (replaced)")
    ap.add_argument("--appimage", type=Path, help="also pack the folder as this AppImage")
    ap.add_argument("--generated", type=Path, default=ROOT / "work/generated/hwaoi196608-merge",
                    help="a local generation, for the runtime compile check only")
    args = ap.parse_args()
    out = args.out.resolve()
    if not out.is_relative_to(ROOT / "work"):
        sys.exit("the release folder must be under the ignored work/ folder")
    if subprocess.check_output(["git", "status", "--porcelain", "--untracked-files=no"], cwd=ROOT).strip():
        sys.exit("commit the source first, so bundle.json's revision identifies the shipped source")
    version = (ROOT / "VERSION").read_text(encoding="utf-8").strip()
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    llvm = mrl.build_llvm(out)
    sysroot = mrl.full_sysroot()
    build_deps(out, llvm, sysroot)
    build_bin(out, sysroot)
    rtlib = runtime_check(out, llvm, sysroot, args.generated.resolve())
    build_sysroot(out, llvm, sysroot, rtlib)
    # Again with only what the folder carries: the trimmed sysroot must hold every header and library of the compile
    runtime_check(out, out / "llvm", out / "llvm/sysroot", args.generated.resolve(), "rtlib-folder")
    build_translator(out)
    build_python(out, llvm, sysroot)
    build_source(out)
    collect_licenses(out, sysroot)
    build_entry(out)
    pkg.scan_release(out)
    mrl.check_glibc(out)
    count = write_manifest(out, version)
    self_check(out)
    mr.sizes(out)
    print(f"{out}: {count} files, version {version}")
    if args.appimage:
        mrl.write_appimage(out, args.appimage.resolve())
        path = args.appimage.resolve()
        path.with_name(path.name + ".sha256").write_text(f"{digest(path)}  {path.name}\n", encoding="ascii")


if __name__ == "__main__":
    main()
