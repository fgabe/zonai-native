"""The 2D layer's texture inset (runtime/hwaoi_ui_edges.h), with a tile of the character pill's sheet."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CC = shutil.which('clang') or shutil.which('gcc')

SOURCE = r'''
#include <math.h>
#include <stdio.h>
#include "hwaoi_ui_edges.h"
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); return 1; } } while (0)
#define NEAR(a, b) (fabsf((a) - (b)) < 1e-6f)
typedef struct { float pos[3], uv[2]; } V;   // stride 20, coordinates at 12
static void tile(V *v, float x0, float x1, float y0, float y1) {
    for (int i = 0; i < 4; i++) v[i] = (V){{(float)i, 7, 0}, {i & 1 ? x1 : x0, i & 2 ? y1 : y0}};
}
int main(void) {
    const float W = 2048, H = 1024;
    uint16_t ix[12] = {184, 185, 186, 185, 187, 186, 188, 189, 190, 189, 191, 190};
    V v[8], was[8];
    tile(v, 2022 / W, 2042 / W, 44 / H, 64 / H);
    tile(v + 4, 2042 / W, 2022 / W, 66 / H, 86 / H);           // mirrored
    CHECK(hwaoi_ui_inset(ix, 12, (uint8_t *)v, 184, sizeof *v, 12, 2048, 1024));
    CHECK(NEAR(v[0].uv[0], 2022.5f / W) && NEAR(v[3].uv[0], 2041.5f / W) && NEAR(v[0].uv[1], 44.5f / H) && NEAR(v[3].uv[1], 63.5f / H));
    CHECK(NEAR(v[4].uv[0], 2041.5f / W) && NEAR(v[5].uv[0], 2022.5f / W));
    CHECK(v[1].pos[0] == 1 && v[1].pos[1] == 7);
    tile(v, 0, 1, 0, 0.5f);                                     // on the sheet's border: only the inner edge moves
    CHECK(hwaoi_ui_inset(ix, 6, (uint8_t *)v, 184, sizeof *v, 12, 256, 128));
    CHECK(v[0].uv[0] == 0 && v[1].uv[0] == 1 && v[0].uv[1] == 0 && NEAR(v[2].uv[1], 63.5f / 128));
    tile(v, 10 / W, 11 / W, 10 / H, 10 / H);                    // a texel wide, no height: left alone
    memcpy(was, v, sizeof v);
    CHECK(hwaoi_ui_inset(ix, 6, (uint8_t *)v, 184, sizeof *v, 12, 2048, 1024) && !memcmp(was, v, sizeof v));
    ix[4] = 200;                                                // not a quad: nothing touched
    CHECK(!hwaoi_ui_inset(ix, 12, (uint8_t *)v, 184, sizeof *v, 12, 2048, 1024) && !memcmp(was, v, sizeof v));
    ix[4] = 187, ix[6] = 192;                                   // quads that do not follow each other
    CHECK(!hwaoi_ui_inset(ix, 12, (uint8_t *)v, 184, sizeof *v, 12, 2048, 1024));
    CHECK(!hwaoi_ui_inset(ix, 5, (uint8_t *)v, 184, sizeof *v, 12, 2048, 1024));
    CHECK(!hwaoi_ui_inset(ix, 6, (uint8_t *)v, 184, sizeof *v, 12, 0, 0));
    return 0;
}
'''


@unittest.skipUnless(CC, 'needs a C compiler')
class UiEdges(unittest.TestCase):
    def test_inset(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 't'
            (Path(d) / 't.c').write_text(SOURCE)
            subprocess.run([CC, '-Wall', '-Werror', '-fsanitize=address,undefined', '-I', ROOT / 'runtime', Path(d) / 't.c', '-o', exe,
                            '-lm'], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
