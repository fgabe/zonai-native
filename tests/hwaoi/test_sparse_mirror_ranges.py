"""NVN buffer ranges behind the sparse VRAM mirror (runtime/vk_memory.c): vk_mem_note_buffer keeps them sorted and
once each; nb_find answers the innermost buffer holding an address, or none. Host C, no GPU or game inputs."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
TOOLS_CC = Path(os.environ.get("HWAOI_TOOLS", "F:") + "/llvm-mingw/bin/clang.exe")
CC = str(TOOLS_CC) if TOOLS_CC.is_file() else shutil.which("clang")


def source():
    text = (ROOT / "runtime/vk_memory.c").read_text(encoding="utf-8")
    start = text.index("// Every NVN buffer object's storage [lo, hi)")
    end = text.index("\n}\n", text.index("static int nb_find(uint64_t addr)")) + 3
    return r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int PlatMutex;
#define PLAT_MUTEX_INIT 0
static void plat_mutex_lock(PlatMutex *m) { (void)m; }
static void plat_mutex_unlock(PlatMutex *m) { (void)m; }
static void grow(void **arr, int *cap, size_t elem) {
    *cap = *cap ? *cap * 2 : 4;
    *arr = realloc(*arr, (size_t)*cap * elem);
    assert(*arr);
}
#define NB_PAGES (1ull << 23)
static uint64_t nb_bits[NB_PAGES / 64];
''' + text[start:end] + r'''
int main(void) {
    vk_mem_note_buffer(0x200000, 0x10000);          // A [0x200000, 0x210000)
    vk_mem_note_buffer(0x100000, 0x80000);          // B [0x100000, 0x180000), inserted before A
    vk_mem_note_buffer(0x200000, 0x10000);          // A again: kept once
    vk_mem_note_buffer(0x204000, 0x1000);           // C nested in A
    vk_mem_note_buffer(0, 0x1000);                  // D at the bottom of the guest window
    vk_mem_note_buffer(0, 0);                       // empty: ignored
    vk_mem_note_buffer(1ull << 39, 0x1000);         // outside the guest window: ignored
    vk_mem_note_buffer((1ull << 39) - 0x800, 0x1000);   // crosses its end: ignored
    assert(nnbr == 4);
    for (int i = 1; i < nnbr; i++) assert(nbr[i - 1].lo <= nbr[i].lo);
    assert(nbr[0].lo == 0 && nbr[1].lo == 0x100000 && nbr[2].lo == 0x200000 && nbr[3].lo == 0x204000);
    int i;
    i = nb_find(0x100000); assert(i >= 0 && nbr[i].lo == 0x100000);   // first byte
    i = nb_find(0x17ffff); assert(i >= 0 && nbr[i].lo == 0x100000);   // last byte
    assert(nb_find(0x180000) < 0);                                     // one past the end
    assert(nb_find(0x1fffff) < 0);                                     // the gap
    i = nb_find(0x204800); assert(i >= 0 && nbr[i].lo == 0x204000);   // innermost: C, not A
    i = nb_find(0x205000); assert(i >= 0 && nbr[i].lo == 0x200000);   // past C, still in A
    i = nb_find(0x20ffff); assert(i >= 0 && nbr[i].lo == 0x200000);
    i = nb_find(0); assert(i >= 0 && nbr[i].lo == 0);
    assert(nb_find(0x300000) < 0);
    assert(nb_bits[0x100000 >> 16 >> 6] >> ((0x100000 >> 16) & 63) & 1);   // census pages recorded too
    // Many small buffers after a large one: the walk still finds the large one within 256 starts.
    for (uint64_t k = 0; k < 100; k++) vk_mem_note_buffer(0x400000 + 0x100000 + k * 0x100, 0x80);
    vk_mem_note_buffer(0x400000, 0x200000);
    i = nb_find(0x5f0000); assert(i >= 0 && nbr[i].lo == 0x400000);
    i = nb_find(0x500040); assert(i >= 0 && nbr[i].lo == 0x500000);
    puts("sparse mirror range checks passed");
    return 0;
}
'''


@unittest.skipUnless(CC, "a C compiler (llvm-mingw clang or host clang) is required")
class SparseMirrorRangeTests(unittest.TestCase):
    def test_ranges_sorted_deduplicated_and_innermost_lookup(self):
        with tempfile.TemporaryDirectory(prefix="hwaoi-sparse-ranges-") as temp:
            path = Path(temp) / "fixture.c"
            path.write_text(source(), encoding="utf-8")
            for opt in ("-O0", "-O2"):
                exe = Path(temp) / "fixture.exe"
                build = subprocess.run([CC, opt, "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(path),
                                        "-o", str(exe)], capture_output=True, text=True)
                self.assertEqual(build.returncode, 0, build.stderr)
                run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
