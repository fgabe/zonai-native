"""The gap between a generated picture and the game's own (vk_backend.c, pair_wait), on a fake clock."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CC = shutil.which('clang') or shutil.which('gcc')

HARNESS = '''#include <assert.h>
#include <stdint.h>
typedef int PlatMutex; typedef int PlatCond;
static PlatMutex pl; static PlatCond pcv;
static int pending, draining;
static uint64_t now_ns, drain_at;
static void tick(uint64_t ns) { now_ns += ns; if (drain_at && now_ns >= drain_at) draining = 1; }
static uint64_t kern_now_ns(void) { return now_ns; }
static void plat_yield(void) { tick(1000); }
static void plat_mutex_lock(PlatMutex *m) { (void)m; }
static void plat_mutex_unlock(PlatMutex *m) { (void)m; }
static int plat_cond_wait_ns(PlatCond *c, PlatMutex *m, uint64_t ns) {   // a drain wakes it, or the time is up
    (void)c, (void)m;
    tick(drain_at > now_ns && drain_at - now_ns < ns ? drain_at - now_ns : ns);
    return 1;
}
%s
int main(void) {
    enum { MS = 1000000 };
    now_ns = 100 * MS;
    pair_wait(100 * MS, 16 * MS);                         // half of the interval, to the yield's microsecond
    assert(now_ns >= 108 * MS && now_ns <= 108 * MS + 1000);
    pair_wait(100 * MS, 16 * MS);                         // already past: at once
    assert(now_ns <= 108 * MS + 1000);
    now_ns = 200 * MS, drain_at = 203 * MS;
    pair_wait(200 * MS, 16 * MS);                         // a drain with nothing queued does not cut it short
    assert(now_ns >= 208 * MS);
    now_ns = 300 * MS, drain_at = 303 * MS, draining = 0, pending = 1;
    pair_wait(300 * MS, 16 * MS);                         // one that waits for the queued present does
    assert(now_ns == 303 * MS);
    return 0;
}
'''


@unittest.skipUnless(CC, 'needs a C compiler')
class PairWait(unittest.TestCase):
    def test_gap(self):
        source = (ROOT / 'runtime/vk_backend.c').read_text()
        body = re.search(r'^static void pair_wait\(.*?^}', source, re.S | re.M).group(0)
        with tempfile.TemporaryDirectory() as d:
            c, exe = Path(d) / 't.c', Path(d) / 't'
            c.write_text(HARNESS % body)
            subprocess.run([CC, '-Wall', '-Werror', '-o', exe, c], check=True)
            subprocess.run([exe], check=True, timeout=10)


if __name__ == '__main__':
    unittest.main()
