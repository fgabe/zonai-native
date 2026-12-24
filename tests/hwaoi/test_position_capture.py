"""The frame generation's shader patch (vk_pipeline.c, spirv_capture): gl_Position captured, the module still valid."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CC = shutil.which('clang') or shutil.which('gcc')
GLSL = shutil.which('glslangValidator')

HARNESS = '''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
enum { SPV_OP_ENTRY_POINT = 15, SPV_OP_TYPE_POINTER = 32, SPV_OP_FUNCTION = 54, SPV_OP_VARIABLE = 59, SPV_OP_DECORATE = 71,
       SPV_DEC_BUILTIN = 11, SPV_SC_OUTPUT = 3 };
%s
int main(int argc, char **argv) {
    static uint32_t in[1 << 16];
    FILE *f = fopen(argv[1], "rb");
    uint64_t n = fread(in, 4, 1 << 16, f), m = 0;
    uint32_t *out = spirv_capture(in, n, &m);
    if (!out) return 3;
    f = fopen(argv[2], "wb");
    fwrite(out, 4, m, f);
    return fclose(f);
}
'''
BLOCK = '''#version 450
layout(location = 0) in vec4 p; layout(location = 0) out vec4 colour;
void main() { gl_Position = p; colour = p; }'''
CAPTURING = '''#version 450
layout(location = 0) in vec4 p;
layout(xfb_buffer = 0, xfb_offset = 0, xfb_stride = 16) out gl_PerVertex { vec4 gl_Position; };
void main() { gl_Position = p; }'''
NO_POSITION = '''#version 450
layout(location = 0) out vec4 colour;
void main() { colour = vec4(1); }'''


@unittest.skipUnless(CC and GLSL and shutil.which('spirv-val') and shutil.which('spirv-dis'), 'needs a C compiler, glslang and SPIRV-Tools')
class PositionCapture(unittest.TestCase):
    def patch(self, glsl):
        source = (ROOT / 'runtime/vk_pipeline.c').read_text()
        start = source.index('static uint32_t *spirv_capture(')
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / 'h.c').write_text(HARNESS % source[start:source.index('\n}\n', start) + 3])
            (d / 's.vert').write_text(glsl)
            subprocess.run([CC, d / 'h.c', '-o', d / 'h'], check=True)
            subprocess.run([GLSL, '-V', d / 's.vert', '-o', d / 'in.spv'], check=True, stdout=subprocess.DEVNULL)
            r = subprocess.run([d / 'h', d / 'in.spv', d / 'out.spv'])
            if r.returncode:
                self.assertEqual(r.returncode, 3)
                return None
            subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', d / 'out.spv'], check=True)
            return subprocess.run(['spirv-dis', d / 'out.spv'], check=True, capture_output=True, text=True).stdout

    def test_position_is_captured(self):
        text = self.patch(BLOCK)
        for want in ('OpCapability TransformFeedback', ' Xfb\n', ' 0 Offset 0\n', ' XfbBuffer 0\n', ' XfbStride 16\n'):
            self.assertEqual(text.count(want), 1, want)

    def test_refused(self):
        self.assertIsNone(self.patch(CAPTURING))
        self.assertIsNone(self.patch(NO_POSITION))


if __name__ == '__main__':
    unittest.main()
