#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""CPU selection in libexec/aurora-cpu-topology, and how the launch loop and Proton use it."""
import importlib.machinery
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
HELPER = ROOT / "libexec/aurora-cpu-topology"
LOOP = ROOT / "libexec/steam-native4k-launch-loop.sh"
CYBERPUNK = "1091500"
sys.dont_write_bytecode = True

loader = importlib.machinery.SourceFileLoader("aurora_cpu_topology", str(HELPER))
MOD = importlib.util.module_from_spec(importlib.util.spec_from_loader(loader.name, loader))
loader.exec_module(MOD)

# (CPUs, cpu_capacity, cpuinfo_max_freq) of each cluster
M5_MAX = [(6, 754, 4380000), (6, 754, 4380000), (6, 1024, 4608000)]
# Clocks for made-up computers: Super, Performance and efficiency cores
SUPER, PERF, EFF = 4608000, 4380000, 3048000


def topology(count, *cpus):
    return f"{count}:{','.join(map(str, cpus))}"


class Case(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.tmp = Path(directory.name)

    def sysfs(self, clusters, *, capacity=True, cpufreq=True, offline=()):
        root = Path(tempfile.mkdtemp(dir=self.tmp))
        first = 0
        for count, strength, clock in clusters:
            cpus = [cpu for cpu in range(first, first + count) if cpu not in offline]
            files = {f"cpu{cpu}/topology/cluster_cpus_list": f"{first}-{first + count - 1}" for cpu in cpus}
            if capacity:
                files |= {f"cpu{cpu}/cpu_capacity": strength for cpu in cpus}
            if cpufreq:
                files |= {f"cpu{cpu}/cpufreq/cpuinfo_max_freq": clock for cpu in cpus}
                files[f"cpufreq/policy{first}/affected_cpus"] = " ".join(map(str, cpus))
            for name, value in files.items():
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(f"{value}\n")
            first += count
        online = [cpu for cpu in range(first) if cpu not in offline]
        (root / "online").write_text(",".join(map(str, online)) + "\n" if offline else f"0-{first - 1}\n")
        return root


class Selection(Case):
    def check(self, expected, clusters, **kwargs):
        self.assertEqual(MOD.cpu_topology(self.sysfs(clusters, **kwargs)), expected)

    def test_one_efficient_cluster_of_six_is_enough(self):
        self.check("6:0,1,2,3,4,5", M5_MAX)

    def test_cluster_numbering_does_not_matter(self):
        self.check("6:6,7,8,9,10,11", [M5_MAX[2], M5_MAX[0], M5_MAX[1]])

    def test_efficient_cores_come_before_one_large_fast_cluster(self):
        self.check(topology(8, *range(8)), [(4, 754, PERF), (4, 754, PERF), (6, 1024, SUPER)])
        self.check(topology(6, *range(6)), [(6, 754, PERF), (6, 1024, SUPER)])
        self.check(topology(8, *range(8)), [(5, 754, PERF), (5, 754, PERF), (5, 1024, SUPER)])

    def test_efficiency_cores_are_never_used(self):
        self.check(topology(8, *range(8)), [(4, 1024, SUPER)] * 3 + [(4, 400, EFF)])
        self.check(topology(8, *range(4, 12)), [(4, 400, EFF)] + [(4, 1024, SUPER)] * 3)
        self.check(topology(6, *range(6, 12)), [(6, 400, EFF), (6, 1024, SUPER)])

    def test_too_few_performance_cores_are_not_a_limit(self):
        self.check(None, [(4, 1024, SUPER), (6, 400, EFF)])

    def test_small_computers_are_left_alone(self):
        self.check(None, [(4, 1024, SUPER), (4, 400, EFF)])
        self.check(None, [(8, 1024, SUPER)])
        # Only the CPUs that are online count.
        self.check(None, M5_MAX, offline=range(8, 18))

    def test_equal_cores(self):
        for clusters in ([(16, 1024, SUPER)], [(8, 1024, SUPER)] * 2, [(4, 1024, SUPER)] * 4):
            with self.subTest(clusters=clusters):
                self.check(topology(8, *range(8)), clusters)

    def test_strengths_are_mixed_when_neither_has_enough(self):
        self.check(topology(8, *range(8)), [(4, 754, PERF), (4, 1024, SUPER), (4, 300, EFF)])

    def test_offline_cpus_are_not_used(self):
        self.check(topology(6, *range(6, 12)), M5_MAX, offline=(2,))

    def test_cpu_numbers_wine_rejects_are_not_used(self):
        # With CPU 0 offline, Wine accepts CPUs up to 16 of 17 and up to 8 of 9.
        self.check(topology(6, *range(6, 12)), [M5_MAX[2], M5_MAX[2], M5_MAX[0]], offline=(0,))
        self.check(topology(8, *range(1, 9)), [(4, 1024, SUPER), (6, 1024, SUPER)], offline=(0,))
        self.check(None, [(4, 400, EFF), (6, 1024, SUPER)], offline=(0,))

    def test_smallest_capacity_of_a_performance_core(self):
        self.check(topology(6, *range(6)), [(6, 666, PERF), (6, 1024, SUPER)])
        self.check(topology(6, *range(6, 12)), [(6, 665, PERF), (6, 1024, SUPER)])

    def test_lowest_clock_of_a_performance_core(self):
        for capacity in (True, False):
            with self.subTest(capacity=capacity):
                self.check(topology(6, *range(6)), [(6, 754, 3200000), (6, 1024, 4000000)], capacity=capacity)
                self.check(topology(6, *range(6, 12)), [(6, 754, 3199000), (6, 1024, 4000000)], capacity=capacity)

    def test_clock_speeds_without_cpu_capacity(self):
        self.check("6:0,1,2,3,4,5", M5_MAX, capacity=False)
        # Efficiency cores at 68% of the clock of the performance cores.
        self.check(topology(6, *range(6, 12)), [(6, 0, 2748000), (6, 0, 4056000)], capacity=False)
        self.check(None, [(6, 0, 2748000), (4, 0, 4056000)], capacity=False)

    def test_incomplete_cpu_capacity_is_ignored(self):
        root = self.sysfs([(6, 1024, 2892000), (6, 754, 4410000)])
        (root / "cpu11/cpu_capacity").unlink()
        self.assertEqual(MOD.cpu_topology(root), topology(6, *range(6, 12)))

    def test_equal_capacities_do_not_hide_efficiency_cores(self):
        # Linux reports 1024 for every CPU when the device tree lacks some values.
        self.check(None, [(6, 1024, 2892000), (4, 1024, 4410000)])
        self.check("6:0,1,2,3,4,5", [(count, 1024, clock) for count, _, clock in M5_MAX])

    def test_no_choice_without_cpufreq(self):
        self.check(None, M5_MAX, cpufreq=False)
        # The capacity of M4 efficiency cores before Linux knows their clock.
        self.check(None, [(6, 700, 2892000), (4, 1024, 4410000)], cpufreq=False)
        for name in ("cpu17/cpufreq/cpuinfo_max_freq", "cpufreq/policy12/affected_cpus"):
            with self.subTest(missing=name):
                root = self.sysfs(M5_MAX)
                (root / name).unlink()
                self.assertIsNone(MOD.cpu_topology(root))
        self.check(None, [*M5_MAX[:2], (6, 1024, 0)])

    def test_missing_or_damaged_sysfs_changes_nothing(self):
        self.assertIsNone(MOD.cpu_topology(self.tmp / "missing"))
        self.check(None, M5_MAX, capacity=False, cpufreq=False)
        root = self.sysfs(M5_MAX)
        for text in ("", "nonsense\n"):
            (root / "online").write_text(text)
            self.assertIsNone(MOD.cpu_topology(root))


class Environment(Case):
    def test_only_cyberpunk_without_a_choice_is_limited(self):
        root = self.sysfs(M5_MAX)
        game = {"SteamAppId": CYBERPUNK}
        self.assertEqual(MOD.game_topology(game, root), "6:0,1,2,3,4,5")
        for env in ({}, {"SteamAppId": "620"}, game | {"AURORA_CPU_TOPOLOGY": "0"},
                    game | {"WINE_CPU_TOPOLOGY": "4:0,1,2,3"}, game | {"WINE_CPU_TOPOLOGY": ""}):
            with self.subTest(env=env):
                self.assertIsNone(MOD.game_topology(env, root))

    def run_fix(self, env, bundled=None):
        """Call the fix as protonfixes does; returns the game's environment."""
        session = types.SimpleNamespace(env=dict(env))
        util = types.SimpleNamespace(set_environment=session.env.__setitem__)
        modules = {"__main__": types.SimpleNamespace(g_session=session),
                   "protonfixes": types.SimpleNamespace(util=util)}
        if bundled:
            modules["protonfixes.gamefixes-steam"] = types.ModuleType("fixes")
            modules[f"protonfixes.gamefixes-steam.{CYBERPUNK}"] = bundled(session.env)
        root = self.sysfs(M5_MAX)
        with mock.patch.dict(sys.modules, modules), mock.patch.dict(os.environ, {"SteamAppId": CYBERPUNK}), \
                mock.patch.object(MOD, "cpu_topology", lambda _root, select=MOD.cpu_topology: select(root)):
            MOD.early()
            MOD.main()
        return session.env

    def test_fix_sets_the_games_environment(self):
        self.assertEqual(self.run_fix({"SteamAppId": CYBERPUNK})["WINE_CPU_TOPOLOGY"], "6:0,1,2,3,4,5")

    def test_fix_keeps_what_proton_already_chose(self):
        env = {"SteamAppId": CYBERPUNK, "WINE_CPU_TOPOLOGY": "2:0,1"}
        self.assertEqual(self.run_fix(env), env)

    def test_fix_runs_the_one_proton_brings(self):
        def bundled(env):
            return types.SimpleNamespace(early=lambda: env.update(EARLY="1"),
                                         main=lambda: env.update(WINE_CPU_TOPOLOGY="4:0,1,2,3"))
        env = self.run_fix({"SteamAppId": CYBERPUNK}, bundled)
        self.assertEqual((env["EARLY"], env["WINE_CPU_TOPOLOGY"]), ("1", "4:0,1,2,3"))


class LaunchLoop(Case):
    def setUp(self):
        super().setUp()
        steam = self.tmp / "steam/steamrtarm64/steam"
        steam.parent.mkdir(parents=True)
        steam.touch(mode=0o755)
        # The loop sets everything up before it starts userpages.
        launcher = self.tmp / "userpages"
        launcher.write_text("#!/bin/sh\n")
        launcher.chmod(0o755)
        self.log = self.tmp / "console.log"
        self.fix = self.tmp / f".config/protonfixes/localfixes/{CYBERPUNK}.py"
        self.env = {"PATH": os.environ["PATH"], "HOME": str(self.tmp), "AURORA_STEAM_LIBPNG": "",
                    "AURORA_STEAM_ROOT": str(self.tmp / "steam"), "AURORA_USERPAGES_LAUNCHER": str(launcher),
                    "AURORA_STEAM_CONSOLE_LOG": str(self.log)}

    def start(self, loop=LOOP):
        subprocess.run([str(loop)], env=self.env, timeout=30, check=True)

    def test_fix_is_installed_for_cyberpunk_only(self):
        self.start()
        self.assertEqual(self.fix.read_bytes(), HELPER.read_bytes())
        self.assertEqual([path.name for path in self.fix.parent.iterdir()], [self.fix.name])

    def test_an_older_copy_is_replaced_and_a_current_one_is_not_written(self):
        self.fix.parent.mkdir(parents=True)
        self.fix.write_text("# Managed by aurora-steam-native: old\n")
        self.start()
        self.assertEqual(self.fix.read_bytes(), HELPER.read_bytes())
        before = self.fix.stat()
        self.start()
        self.assertEqual((self.fix.stat().st_ino, self.fix.stat().st_mtime_ns), (before.st_ino, before.st_mtime_ns))

    def test_the_users_own_fix_is_kept(self):
        self.fix.parent.mkdir(parents=True)
        self.fix.write_text("def main(): pass\n")
        self.start()
        self.assertEqual(self.fix.read_text(), "def main(): pass\n")
        target = self.tmp / "mine.py"
        target.write_text("# Managed by aurora-steam-native\n")
        for link in (target, self.tmp / "missing.py"):
            self.fix.unlink()
            self.fix.symlink_to(link)
            self.start()
            self.assertEqual(self.fix.readlink(), link)
        self.assertEqual(target.read_text(), "# Managed by aurora-steam-native\n")

    def test_steam_starts_when_the_fix_cannot_be_installed(self):
        (self.tmp / ".config").write_text("not a directory")
        self.start()
        self.assertIn("Warning: cannot write", self.log.read_text())
        loop = self.tmp / LOOP.name
        shutil.copy2(LOOP, loop)
        self.start(loop)
        self.assertIn("aurora-cpu-topology is missing", self.log.read_text())

    @unittest.skipIf(os.geteuid() == 0, "root can write everywhere")
    def test_steam_starts_when_the_fix_folder_is_not_accessible(self):
        self.fix.parent.mkdir(parents=True)
        for folder in (self.fix.parent, self.fix.parent.parent):
            with self.subTest(folder=folder.name):
                self.log.unlink(missing_ok=True)
                folder.chmod(0)
                try:
                    self.start()
                finally:
                    folder.chmod(0o755)
                self.assertIn("Warning: cannot write", self.log.read_text())
                self.assertEqual(list(self.fix.parent.iterdir()), [])


if __name__ == "__main__":
    unittest.main()
