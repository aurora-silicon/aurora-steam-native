# SPDX-License-Identifier: MIT
"""Launch an existing client up to the userpages boundary."""
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest

LOOP = Path(__file__).parents[1] / "libexec/steam-native4k-launch-loop.sh"
ELF = b"\x7fELF\x02\x01\x01" + bytes(9) + b"\x03\x00\xb7\x00" + bytes(44)


class HelperModes(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.home = Path(directory.name)
        self.root = self.home / "Steam root"
        self.runtime = self.root / "steamrtarm64"
        self.runtime.mkdir(parents=True)
        self.make("steam", mode=0o755)

    def make(self, name, data=ELF, mode=0o666):
        path = self.runtime / name
        path.write_bytes(data)
        path.chmod(mode)
        return path

    def launch(self):
        env = {"HOME": str(self.home), "PATH": f"{self.home}:{os.environ['PATH']}",
               "AURORA_STEAM_ROOT": str(self.root), "AURORA_USERPAGES_LAUNCHER": shutil.which("true")}
        subprocess.run([LOOP], env=env, timeout=10, check=True)

    def test_repair_once(self):
        helpers = [self.make(name) for name in ("fossilize_replay", "gldriverquery", "vulkandriverquery")]
        library = self.make("steamclient.so")
        self.launch()
        for path in helpers:
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o755)
        self.assertEqual(stat.S_IMODE(library.stat().st_mode), 0o666)
        # A normal second launch must not even start the repair interpreter.
        marker = self.home / "python3"
        marker.write_text("#!/bin/sh\ntouch \"$HOME/called\"\n")
        marker.chmod(0o755)
        self.launch()
        self.assertFalse((self.home / "called").exists())

    def test_skip_non_native_and_already_executable(self):
        text = self.make("fossilize_replay", b"script")
        other = self.make("gldriverquery", ELF[:18] + b"\x3e\x00" + ELF[20:])
        executable = self.make("vulkandriverquery", mode=0o700)
        self.launch()
        for path, mode in ((text, 0o666), (other, 0o666), (executable, 0o700)):
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), mode)

    def test_skip_truncated_elf_and_object(self):
        truncated = self.make("fossilize_replay", ELF[:20])
        obj = self.make("gldriverquery", ELF[:16] + b"\x01\x00" + ELF[18:])
        self.launch()
        for path in (truncated, obj):
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o666)

    def test_skip_links_and_fifo(self):
        target = self.make("outside")
        (self.runtime / "fossilize_replay").symlink_to(target)
        os.mkfifo(self.runtime / "vulkandriverquery")
        linked = self.make("gldriverquery")
        os.link(linked, self.home / "alias")
        self.launch()
        for path in (target, linked):
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o666)
        helper = self.make("fossilize_replay.new")
        helper.replace(self.runtime / "fossilize_replay")
        self.runtime.rename(self.home / "elsewhere")
        self.runtime.symlink_to(self.home / "elsewhere")
        self.launch()
        self.assertEqual(stat.S_IMODE((self.runtime / "fossilize_replay").stat().st_mode), 0o666)

    def test_read_only_client_still_launches(self):
        helper = self.make("fossilize_replay")
        shim = self.home / "python3"
        shim.write_text(f"#!{sys.executable}\n"
                        "import errno, os, sys\n"
                        "def readonly(fd, mode):\n"
                        "    open(os.environ['HOME'] + '/attempted', 'w').close()\n"
                        "    raise OSError(errno.EROFS, 'read-only file system')\n"
                        "os.fchmod = readonly\n"
                        "sys.argv = sys.argv[2:]\n"
                        "exec(sys.stdin.read())\n")
        shim.chmod(0o755)
        self.launch()
        self.assertTrue((self.home / "attempted").exists())
        self.assertEqual(stat.S_IMODE(helper.stat().st_mode), 0o666)


if __name__ == "__main__":
    unittest.main()
