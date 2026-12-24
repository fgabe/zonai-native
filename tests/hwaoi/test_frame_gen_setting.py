"""frame_gen picks one kind of frame generation: 1 is AMD FSR 3 (vk_fg.c), 2 to 6 are NVIDIA's (vk_dlss.c).

AMD's pictures are shown only when the screen has room for them (gfx_present.c), or the game would run at half speed."""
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

PAIR = '''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const char *set;
static double hz;
static const char *cfg_get(const char *name) { return strcmp(name, "TOTK_FG_PAIR") ? NULL : set; }
int rt_knob(const char *name, const char *def);
static void rt_log(const char *format, ...) { (void)format; }
static int vk_fg_fsr_wanted(void) { return 1; }
static int menu_is_open(void) { return 0; }
static double gfx_window_refresh_hz(void) { return hz; }
%s
int main(int argc, char **argv) {
    hz = atof(argv[1]);
    set = argc > 2 ? argv[2] : NULL;
    printf("%%d", pair_wanted());
    return 0;
}
'''


def function(file, signature):
    text = (ROOT / 'runtime' / file).read_text(encoding='utf-8')
    start = text.index(signature + ' {')
    return text[start:text.index('\n}\n', start) + 3]


@unittest.skipUnless(CC, 'no C compiler')
class FrameGenSetting(unittest.TestCase):
    def run_each(self, source, cases):
        with tempfile.TemporaryDirectory() as tmp:
            code, program = Path(tmp) / 'setting.c', Path(tmp) / 'setting'
            code.write_text(source, encoding='utf-8')
            subprocess.run([CC, str(code), '-o', str(program)], check=True)
            for args, expected in cases:
                with self.subTest(args=args):
                    self.assertEqual(subprocess.check_output([str(program), *args], text=True), expected)

    def test_each_value_starts_one_kind(self):
        code = '\n'.join((function('cfg.c', 'static double default_number(const char *name)'),
                          function('cfg.c', 'int cfg_int(const char *name)'),
                          function('perf.c', 'int rt_knob(const char *name, const char *def)'),
                          function('vk_fg.c', 'int vk_fg_fsr_wanted(void)'),
                          function('vk_dlss.c', 'int vk_fg_wanted(void)')))
        self.run_each(HARNESS % code, (([], '0 0'), ([''], '0 0'), (['0'], '0 0'), (['off'], '0 0'), (['1'], '1 0'),
                                       (['2'], '0 2'), (['6'], '0 6')))

    def test_pictures_are_shown_only_with_room_on_the_screen(self):
        code = function('perf.c', 'int rt_knob(const char *name, const char *def)') + \
            function('gfx_present.c', 'static int pair_wanted(void)')
        self.run_each(PAIR % code, ((['59.963'], '0'), (['60', ''], '0'), (['120'], '1'), (['240'], '1'),
                                    (['60', '1'], '1'), (['240', '0'], '0')))


if __name__ == '__main__':
    unittest.main()
