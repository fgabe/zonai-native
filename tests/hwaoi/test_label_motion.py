"""Matching the names over the characters in two frames (vk_charmv.c, label_place and label_distance)."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CC = shutil.which('clang') or shutil.which('gcc')

HARNESS = '''#include <assert.h>
#include <math.h>
#define LABEL_REACH 60.0f
%s
int main(void) {
    // the first block of a health bar, as a battle's frame dump has it (2026-12-24)
    float c[36] = {1, 1, 1, 1, 1, 1, 1, 1, 0.00104167f, 0, 0, 0, 0, 0.00185185f, 0, 0, 0, 0, 0.0001f, 0, 0, 0, 0.0999999f, 1,
                   1, 0, 0, -355.716f, 0, 1, 0, 204.468f, 0, 0, 1, -883.703f};
    float a[3], b[3];
    assert(label_place(c, a));
    assert(fabsf(a[0] + 0.37054f) < 1e-4f && fabsf(a[1] - 0.37864f) < 1e-4f && fabsf(a[2] - 0.0116296f) < 1e-6f);
    c[23] = 0;
    assert(!label_place(c, b));                                   // another projection
    float same[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    assert(label_distance(a, a, same) == 0);
    // the camera turned: last frame everything was 100 units further right, and a neighbour's bar was 30 units away
    float pan[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 100 / 960.0f, 0, 0, 1};
    float own[3] = {a[0] + 103 / 960.0f, a[1], a[2]}, next[3] = {a[0] + 70 / 960.0f, a[1], a[2]};
    assert(fabs(label_distance(a, own, pan) - 3) < 0.01 && label_distance(a, next, pan) > 25);
    assert(isinf(label_distance(a, a, pan)));                     // too far: another label
    float far[3] = {a[0], a[1], a[2] * 0.8f};
    assert(isinf(label_distance(a, far, same)));                  // the same place, another distance
    float behind[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1};
    assert(isinf(label_distance(a, a, behind)));
    return 0;
}
'''


@unittest.skipUnless(CC, 'needs a C compiler')
class LabelMotion(unittest.TestCase):
    def test_match(self):
        source = (ROOT / 'runtime/vk_charmv.c').read_text()
        body = '\n'.join(re.search(rf'^static \w+ {name}\(.*?^}}', source, re.S | re.M).group(0)
                         for name in ('label_place', 'label_distance'))
        with tempfile.TemporaryDirectory() as d:
            c, exe = Path(d) / 't.c', Path(d) / 't'
            c.write_text(HARNESS % body)
            subprocess.run([CC, '-Wall', '-Werror', '-o', exe, c, '-lm'], check=True)
            subprocess.run([exe], check=True, timeout=10)

    def test_capture_uses_the_draws_vertices(self):
        # above 1080p ui_edges binds a copy of the vertices at a base of its own: with the game's, every health bar
        # was captured somewhere else (2026-12-24)
        source = (ROOT / 'runtime/vk_exec_draw.c').read_text()
        draw = re.search(r'ui_edges\(ex, d, &base\);.*?capture_character', source, re.S).group(0)
        self.assertRegex(draw, r'\.base_vertex = base\b')


    def test_bars_are_drawn_after_names(self):
        # a name's rectangle is mostly empty: drawn last, it gave the health bars inside it its own motion (2026-12-24)
        source = (ROOT / 'runtime/vk_charmv.c').read_text()
        self.assertIn('r->bar = vs == BAR_VS;', source)
        order = re.search(r'for \(int i = 0; (i < 2 \* f->n); i\+\+\) \{\s+const Draw \*a = &f->d\[(i % f->n)\].*?'
                          r'if \(!m \|\| (a->bar != \(i >= f->n\))\) continue;', source, re.S)
        self.assertIsNotNone(order)
        bars = [1, 0, 1, 0]   # as the game mixes them
        drawn = [i % 4 for i in range(8) if bars[i % 4] == (i >= 4)]
        self.assertEqual(drawn, [1, 3, 0, 2])   # each once, names first


if __name__ == '__main__':
    unittest.main()
