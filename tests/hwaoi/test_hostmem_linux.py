"""tools/hostmem.py on Linux: MemAvailable, the cgroup v2 limit and strict-overcommit commit headroom, from fake
/proc and /sys files (no real memory state is read)."""
import builtins
import io
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import hostmem  # noqa: E402

MEMINFO = "MemTotal:       32768000 kB\nMemAvailable:   20000000 kB\nCommitLimit:    40000000 kB\nCommitted_AS:   30000000 kB\n"


def fake_files(files):
    real = builtins.open
    def opener(path, *args, **kwargs):
        if isinstance(path, str) and (path.startswith("/proc/") or path.startswith("/sys/")):
            if path not in files:
                raise FileNotFoundError(path)
            return io.StringIO(files[path])
        return real(path, *args, **kwargs)
    return patch("builtins.open", opener)


class HostmemLinuxTests(unittest.TestCase):
    def setUp(self):
        self.platform = patch.object(hostmem.sys, "platform", "linux")
        self.platform.start()
        self.addCleanup(self.platform.stop)

    def test_available_ram_is_memavailable_without_a_cgroup_limit(self):
        with fake_files({"/proc/meminfo": MEMINFO, "/proc/self/cgroup": "0::/user.slice\n",
                         "/sys/fs/cgroup/user.slice/memory.max": "max\n"}):
            self.assertEqual(hostmem.available_ram(), 20000000 * 1024)

    def test_cgroup_limit_caps_available_ram(self):
        with fake_files({"/proc/meminfo": MEMINFO, "/proc/self/cgroup": "0::/app.slice/build\n",
                         "/sys/fs/cgroup/app.slice/build/memory.max": str(8 << 30),
                         "/sys/fs/cgroup/app.slice/build/memory.current": str(6 << 30)}):
            self.assertEqual(hostmem.available_ram(), 2 << 30)

    def test_unreadable_meminfo_reports_unknown(self):
        with fake_files({}):
            self.assertIsNone(hostmem.available_ram())
        with fake_files({"/proc/meminfo": "garbage without a colon\n"}):
            self.assertIsNone(hostmem.available_ram())

    def test_commit_headroom_only_under_strict_overcommit(self):
        with fake_files({"/proc/meminfo": MEMINFO, "/proc/sys/vm/overcommit_memory": "0\n"}):
            self.assertIsNone(hostmem.available_commit())
        with fake_files({"/proc/meminfo": MEMINFO, "/proc/sys/vm/overcommit_memory": "2\n"}):
            self.assertEqual(hostmem.available_commit(), 10000000 * 1024)
        with fake_files({"/proc/meminfo": "MemAvailable: 1 kB\n", "/proc/sys/vm/overcommit_memory": "2\n"}):
            self.assertIsNone(hostmem.available_commit())


if __name__ == "__main__":
    unittest.main()
