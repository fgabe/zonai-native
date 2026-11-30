"""Bundle and output paths that differ between the Windows ZIP and the Linux AppImage of the compiler.

Both bundles share one layout (python/, llvm/, deps/, bin/, translator/, source/, bundle.json); only file names and
the libraries delivered beside the game differ. The Linux bundle carries a glibc 2.31 sysroot in llvm/sysroot, so the
game it builds runs on any distribution at least as new as Steam Runtime 3 "sniper".
"""
import os
import platform

WIN = os.name == "nt"
LINUX = platform.system() == "Linux"
SUPPORTED = platform.machine().lower() in ("amd64", "x86_64") and (WIN or LINUX)
HOST_NAME = "Windows x64" if WIN else "Linux x86-64"

PYTHON = "python/python.exe" if WIN else "python/bin/python3"
CLANG = "llvm/bin/clang.exe" if WIN else "llvm/bin/clang"
NINJA = "bin/ninja.exe" if WIN else "bin/ninja"
NINJA_INSTALLED = "ninja.exe" if WIN else "ninja"   # under work/toolchain
TRANSLATOR = "translator/totk_xlate.exe" if WIN else "translator/totk_xlate"
TRANSLATOR_ID = "translator/totk_xlate.id"
SYSROOT = None if WIN else "llvm/sysroot"
# Libraries copied from the bundle beside the game: zlib (native inflate), and on Linux SDL3 (the game's rpath is
# $ORIGIN), which the sysroot provides but no distribution is guaranteed to.
GAME_LIBS = ("bin/zlib1.dll",) if WIN else ("bin/libz.so.1", "bin/libSDL3.so.0")
ZLIB = "zlib1.dll" if WIN else "libz.so.1"
GAME_EXE = "Zonai Native.exe" if WIN else "zonai-native"   # build_game.EXE
LAUNCHER_SCRIPT = "zonai-native.sh"   # Linux: written into the output folder; Steam can add it as a non-Steam game


def required_files():
    """Files every bundle must list in bundle.json."""
    return (PYTHON, CLANG, NINJA, *GAME_LIBS, TRANSLATOR, TRANSLATOR_ID, "deps/include/vma/vk_mem_alloc.h",
            "source/tools/hwaoi.py", "source/tools/hwaoi_romfs.py")
