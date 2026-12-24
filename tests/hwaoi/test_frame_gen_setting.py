"""frame_gen picks one kind of frame generation: 1 is AMD FSR 3 (vk_fg.c), 2 to 6 are NVIDIA's (vk_dlss.c)."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CC = shutil.which('clang') or shutil.which('gcc')

HARNESS = '''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { const char *def; } CfgMeta;
static const char *set;
static const CfgMeta *cfg_meta(const char *name) { static const CfgMeta m = {"off"}; (void)name; return &m; }
static const char *cfg_get(const char *name) { return strcmp(name, "TOTK_FRAME_GEN") ? NULL : set; }
static const char *cfg_value(const char *name) { return set && *set ? set : cfg_meta(name)->def; }
int rt_knob(const char *name, const char *def);
static void rt_log(const char *format, ...) { (void)format; }
%s
int main(int argc, char **argv) {
    set = argc > 1 ? argv[1] : NULL;
    printf("%%d %%d", vk_fg_fsr_wanted(), vk_fg_wanted());
    return 0;
}
'''


def function(file, signature):
    text = (ROOT / 'runtime' / file).read_text(encoding='utf-8')
    start = text.index(signature + ' {')
    return text[start:text.index('\n}\n', start) + 3]


@unittest.skipUnless(CC, 'no C compiler')
class FrameGenSetting(unittest.TestCase):
    def test_each_value_starts_one_kind(self):
        code = '\n'.join((function('cfg.c', 'static double default_number(const char *name)'),
                          function('cfg.c', 'int cfg_int(const char *name)'),
                          function('perf.c', 'int rt_knob(const char *name, const char *def)'),
                          function('vk_fg.c', 'int vk_fg_fsr_wanted(void)'),
                          function('vk_dlss.c', 'int vk_fg_wanted(void)')))
        with tempfile.TemporaryDirectory() as tmp:
            source, program = Path(tmp) / 'setting.c', Path(tmp) / 'setting'
            source.write_text(HARNESS % code, encoding='utf-8')
            subprocess.run([CC, str(source), '-o', str(program)], check=True)
            for value, expected in ((None, '0 0'), ('', '0 0'), ('0', '0 0'), ('off', '0 0'), ('1', '1 0'),
                                    ('2', '0 2'), ('6', '0 6')):
                with self.subTest(value=value):
                    args = [str(program)] + ([] if value is None else [value])
                    self.assertEqual(subprocess.check_output(args, text=True), expected)


if __name__ == '__main__':
    unittest.main()
