#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Unit and CLI tests for libexec/aurora-core-pinner and bin/aurora-core-pin."""
import importlib.machinery
import importlib.util
import io
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).parents[1]
PINNER = ROOT / "libexec/aurora-core-pinner"
WRAPPER = ROOT / "bin/aurora-core-pin"
sys.dont_write_bytecode = True


def load_module(name, path):
    loader = importlib.machinery.SourceFileLoader(name, str(path))
    spec = importlib.util.spec_from_loader(name, loader)
    module = importlib.util.module_from_spec(spec)
    loader.exec_module(module)
    return module


MOD = load_module("aurora_core_pinner", PINNER)
CLI = load_module("aurora_core_pin", WRAPPER)

# The CPUs of the made-up games.
SUPER, PERF = {8, 9, 10, 11}, set(range(8))
EVERY = SUPER | PERF


def make_sysfs_cpus(root, freq_map):
    cpu_root = root / "sys_cpu"
    cpu_root.mkdir(parents=True, exist_ok=True)
    for cpu, freq in freq_map.items():
        cpufreq = cpu_root / f"cpu{cpu}" / "cpufreq"
        cpufreq.mkdir(parents=True, exist_ok=True)
        (cpufreq / "cpuinfo_max_freq").write_text(f"{freq}\n")
    return cpu_root


def add_proc(proc_root, pid, ppid, comm, threads, state="S"):
    pdir = proc_root / str(pid)
    pdir.mkdir(parents=True, exist_ok=True)
    (pdir / "stat").write_text(f"{pid} ({comm}) {state} {ppid} 1 1 0 -1 0\n")
    tdir = pdir / "task"
    tdir.mkdir(exist_ok=True)
    for tid, tcomm in threads.items():
        td = tdir / str(tid)
        td.mkdir(exist_ok=True)
        (td / "comm").write_text(f"{tcomm}\n")


def catches_signal(pid, number):
    """Whether the process has a handler for the signal (SigCgt in /proc/PID/status)."""
    status = Path(f"/proc/{pid}/status").read_text()
    mask = next(line.split()[1] for line in status.splitlines() if line.startswith("SigCgt:"))
    return bool(int(mask, 16) >> (number - 1) & 1)


# Runs the pinner as a program, with the CPUs of another folder: PINNER CPUS ARGUMENTS...
RUN_WITH_CPUS = """
import importlib.machinery, importlib.util, pathlib, sys
loader = importlib.machinery.SourceFileLoader("aurora_core_pinner", sys.argv[1])
pinner = importlib.util.module_from_spec(importlib.util.spec_from_loader(loader.name, loader))
loader.exec_module(pinner)
pinner.run_pinner.__kwdefaults__["sysfs_cpu_root"] = pathlib.Path(sys.argv[2])
sys.exit(pinner.main(sys.argv[3:]))
"""

# A game for the real kernel: its render thread starts a helper once the pinner has pinned it. It prints the CPUs of
# the render thread and the helper when the helper has all CPUs again, or after the time limit. SUPER LIMIT
GAME = """
import os, sys, threading, time
def name(text):
    with open(f"/proc/self/task/{threading.get_native_id()}/comm", "w") as comm:
        comm.write(text)
def until(good):
    deadline = time.monotonic() + float(sys.argv[2])
    while not good() and time.monotonic() < deadline:
        time.sleep(0.01)
def cpus():
    return os.sched_getaffinity(threading.get_native_id())
every, top, seen = os.sched_getaffinity(0), {int(cpu) for cpu in sys.argv[1].split(",")}, {}
def helper():
    name("LateHelper")
    until(lambda: cpus() == every)
    seen["helper"] = cpus()
def render():
    name("vkd3d_queue")
    until(lambda: cpus() == top)
    child = threading.Thread(target=helper)
    child.start()
    child.join()
    seen["render"] = cpus()
thread = threading.Thread(target=render)
thread.start()
thread.join()
print(sorted(seen["render"]), sorted(seen["helper"]))
"""


class CorePinnerTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)

    def test_discover_heterogeneous_tiers(self):
        freqs = {c: 4380000 for c in range(12)}
        freqs.update({c: 4608000 for c in range(12, 18)})
        cpu_root = make_sysfs_cpus(self.root, freqs)
        tiers = MOD.discover_cpu_tiers(sysfs_cpu_root=cpu_root)
        self.assertIsNotNone(tiers)
        super_cpus, perf_cpus = tiers
        self.assertEqual(super_cpus, set(range(12, 18)))
        self.assertEqual(perf_cpus, set(range(0, 12)))

    def test_discover_homogeneous_and_small_tiers_are_noop(self):
        homo = make_sysfs_cpus(self.root / "homo", {c: 4000000 for c in range(16)})
        self.assertIsNone(MOD.discover_cpu_tiers(sysfs_cpu_root=homo))

        small_super = {c: 3500000 for c in range(8)}
        small_super.update({8: 4500000, 9: 4500000, 10: 4500000})
        small1 = make_sysfs_cpus(self.root / "small_super", small_super)
        self.assertIsNone(MOD.discover_cpu_tiers(sysfs_cpu_root=small1))

        small_perf = {0: 3500000, 1: 3500000, 2: 3500000}
        small_perf.update({c: 4500000 for c in range(3, 11)})
        small2 = make_sysfs_cpus(self.root / "small_perf", small_perf)
        self.assertIsNone(MOD.discover_cpu_tiers(sysfs_cpu_root=small2))

        self.assertIsNone(MOD.discover_cpu_tiers(sysfs_cpu_root=self.root / "nonexistent"))

    def test_descendant_tree_and_affinity_scoping(self):
        proc_root = self.root / "proc"
        proc_root.mkdir()
        # Launched tree: 1000 -> 1010 -> 1020 (with parens/spaces in stat comm)
        add_proc(proc_root, 1000, 1, "launcher", {1000: "launcher"})
        add_proc(proc_root, 1010, 1000, "proton (wrap)", {1010: "proton"})
        add_proc(
            proc_root,
            1020,
            1010,
            "game ) main",
            {
                1020: "GameThread",
                1021: "RenderThread 0",
                1022: "RHIThread",
                1023: "RHISubmissionTh",
                1024: "RHIInterruptThr",
                1025: "vkd3d_queue",
                1026: "vkd3d_fence",
                1027: "AudioMixerRende",
                1028: "Background Work",
                1029: "Foreground Work",
                1030: "FChunkCacheWork",
                1031: "wine_threadpool",
                1032: "PSOPrecompilePo",
                1033: "wine:hk:reopt0",
                1034: "wine:hk:reopt1",
                1035: "OtherThread",
            },
        )
        # Unrelated process outside the tree must NEVER be touched.
        add_proc(proc_root, 2000, 1, "other_app", {2000: "GameThread", 2001: "Background Work"})
        # Zombie descendant must be ignored.
        add_proc(proc_root, 1040, 1000, "dead_child", {1040: "GameThread"}, state="Z")

        super_cpus = {12, 13, 14, 15, 16, 17}
        perf_cpus = set(range(12))
        calls = []
        # Only the threads above: a question about any other TID is a KeyError.
        masks = {tid: super_cpus | perf_cpus for tid in (1000, 1010, *range(1020, 1036))}

        def fake_getaffinity(tid):
            return set(masks[tid])

        def fake_setaffinity(tid, cpus):
            calls.append((tid, set(cpus)))
            masks[tid] = set(cpus)

        cache = {}
        n_pids, actions = MOD.pin_descendants_once(
            1000,
            super_cpus,
            perf_cpus,
            cache,
            proc_root=proc_root,
            get_affinity=fake_getaffinity,
            set_affinity=fake_setaffinity,
            exclude_pid=9999,
        )
        self.assertEqual(n_pids, 3)
        self.assertEqual(actions, 12)

        pinned_map = dict(calls)
        for tid in range(1020, 1028):
            self.assertEqual(pinned_map[tid], super_cpus)
        for tid in range(1028, 1032):
            self.assertEqual(pinned_map[tid], perf_cpus)
        # Shader precompile, other threads, zombie, and unrelated PIDs stay untouched.
        for untouched in (1000, 1010, 1032, 1033, 1034, 1035, 1040, 2000, 2001):
            self.assertNotIn(untouched, pinned_map)

        # Second pass hits cache: zero redundant syscalls.
        calls.clear()
        _, actions2 = MOD.pin_descendants_once(
            1000,
            super_cpus,
            perf_cpus,
            cache,
            proc_root=proc_root,
            get_affinity=fake_getaffinity,
            set_affinity=fake_setaffinity,
            exclude_pid=9999,
        )
        self.assertEqual(actions2, 0)
        self.assertEqual(calls, [])

        # Exited TIDs are pruned from cache; renamed TID is re-pinned.
        shutil.rmtree(proc_root / "1020/task/1029")
        (proc_root / "1020/task/1035/comm").write_text("vkd3d_queue\n")
        _, actions3 = MOD.pin_descendants_once(
            1000,
            super_cpus,
            perf_cpus,
            cache,
            proc_root=proc_root,
            get_affinity=fake_getaffinity,
            set_affinity=fake_setaffinity,
            exclude_pid=9999,
        )
        self.assertEqual(actions3, 1)
        self.assertEqual(calls, [(1035, super_cpus)])
        self.assertNotIn(1029, cache)

    @unittest.skipUnless(len(os.sched_getaffinity(0)) >= 2 * MOD.MIN_TIER_CORES, "needs two groups of CPUs")
    def test_helper_of_a_pinned_thread_is_not_pinned(self):
        every = sorted(os.sched_getaffinity(0))
        top = every[:MOD.MIN_TIER_CORES]
        cpus = make_sysfs_cpus(self.root, {cpu: 4608000 if cpu in top else 4380000 for cpu in every})
        with subprocess.Popen(
            [sys.executable, "-c", GAME, ",".join(map(str, top)), "20"], stdout=subprocess.PIPE, text=True
        ) as game:
            try:
                with subprocess.Popen(
                    [sys.executable, "-B", "-c", RUN_WITH_CPUS, str(PINNER), str(cpus), str(game.pid), "--poll-idle", "0.05",
                     "--poll-active", "0.05"]
                ) as pinner:
                    try:
                        out, _ = game.communicate(timeout=60)
                        self.assertEqual(pinner.wait(timeout=60), 0)
                    finally:
                        pinner.kill()
            finally:
                game.kill()
        self.assertEqual(out.strip(), f"{top} {every}")

    def fake_game(self, name, threads):
        """A game with threads of TID: (comm, CPUs). Returns their live masks, the kept state, and scan(get, set)."""
        proc_root, masks, cache, unpinned = self.root / name, {}, {}, {}

        def add(threads):
            add_proc(proc_root, 100, 1, "game", {tid: comm for tid, (comm, _) in threads.items()})
            masks.update({tid: set(cpus) for tid, (_, cpus) in threads.items()})

        def scan(get_affinity=lambda tid: set(masks[tid]), set_affinity=lambda tid, cpus: masks.update({tid: set(cpus)})):
            MOD.pin_descendants_once(
                100, SUPER, PERF, cache, unpinned_masks=unpinned, proc_root=proc_root,
                get_affinity=get_affinity, set_affinity=set_affinity)

        add(threads)
        return masks, unpinned, add, scan

    def test_helpers_get_back_the_cpus_of_the_pinned_threads(self):
        # What the two pinned threads had, a helper's CPUs when it is first seen, and after the scan.
        cases = {
            "no limit, from a Super thread": (EVERY, EVERY, SUPER, EVERY),
            "no limit, from a Performance thread": (EVERY, EVERY, PERF, EVERY),
            "no limit, its own choice": (EVERY, EVERY, {2, 3}, {2, 3}),
            "limited to the Performance cores": (PERF, PERF, PERF, PERF),
            "limited, from a Super thread": (PERF, PERF, SUPER, PERF),
            "the render thread was narrowed": ({6, 7}, EVERY, SUPER, {6, 7}),
            "the other thread was narrowed": (EVERY, {6, 7}, SUPER, EVERY),
        }
        for case, (render, worker, inherited, expected) in cases.items():
            with self.subTest(case):
                masks, unpinned, add, scan = self.fake_game(
                    case, {100: ("game", EVERY), 101: ("vkd3d_queue", render), 102: ("wine_threadpool", worker)})
                scan()
                add({103: ("LateHelper", inherited)})
                scan()
                self.assertEqual(masks, {100: EVERY, 101: SUPER, 102: PERF, 103: expected})
                shutil.rmtree(self.root / case / "100")
                scan()
                self.assertEqual(unpinned, {})

    def test_native_thread_with_all_cpus_does_not_lift_the_wine_limit(self):
        # WINE_CPU_TOPOLOGY is all Performance cores. Wine's threads have those, a driver's own threads have every CPU.
        # A native thread with a listed name makes the creator of LateHelper unclear, so that one stays.
        for native, native_after, helper_after in (("mesa:disk$0", EVERY, PERF), ("wine_threadpool", PERF, SUPER)):
            with self.subTest(native):
                masks, _, add, scan = self.fake_game(
                    native, {100: ("game.exe", PERF), 101: (native, EVERY), 102: ("UnnamedWorker", PERF)})
                scan()
                add({103: ("GameThread", PERF), 104: ("wine_threadpool", PERF)})
                scan()
                add({105: ("LateWorker", PERF), 106: ("LateHelper", SUPER)})
                (self.root / native / "100/task/102/comm").write_text("RenamedWorker\n")
                scan()
                self.assertEqual(masks, {
                    100: PERF, 101: native_after, 102: PERF, 103: SUPER, 104: PERF, 105: PERF, 106: helper_after})

    def test_helper_stays_when_its_creator_is_unclear(self):
        masks, _, add, scan = self.fake_game("game", {100: ("GameThread", EVERY), 101: ("vkd3d_queue", {6, 7})})
        scan()
        add({102: ("LateHelper", SUPER)})
        scan()
        self.assertEqual(masks[102], SUPER)

    def test_listed_thread_of_a_pinned_thread_passes_on_the_cpus_from_before(self):
        masks, _, add, scan = self.fake_game("game", {100: ("GameThread", EVERY)})
        scan()
        add({101: ("RenderThread 0", SUPER), 102: ("Background Work", SUPER)})
        scan()
        add({103: ("LateHelper", SUPER), 104: ("LateHelper", PERF)})
        scan()
        self.assertEqual(masks, {100: SUPER, 101: SUPER, 102: PERF, 103: EVERY, 104: EVERY})

    def test_nothing_is_kept_until_a_thread_is_pinned(self):
        def refuse(*_):
            raise OSError("refused")

        failures = {
            "set refused": {"set_affinity": refuse},
            "get refused": {"get_affinity": refuse},
            "get empty": {"get_affinity": lambda _: set()},
        }
        for case, failure in failures.items():
            with self.subTest(case):
                masks, unpinned, add, scan = self.fake_game(case, {100: ("game", EVERY), 101: ("vkd3d_queue", EVERY)})
                scan(**failure)
                self.assertEqual(unpinned, {})
                # No thread is pinned, so this one chose its CPUs itself.
                add({102: ("OwnChoice", PERF)})
                scan(**failure)
                self.assertEqual(masks, {100: EVERY, 101: EVERY, 102: PERF})
                # The next scan that works pins the thread and keeps what it had.
                scan()
                add({103: ("LateHelper", SUPER)})
                scan()
                self.assertEqual(masks, {100: EVERY, 101: SUPER, 102: PERF, 103: EVERY})

    def test_run_pinner_asks_only_the_given_functions(self):
        cpus = make_sysfs_cpus(self.root, {cpu: 4608000 if cpu in SUPER else 4380000 for cpu in EVERY})
        masks, _, add, _ = self.fake_game("game", {100: ("GameThread", EVERY)})

        def set_affinity(tid, mask):
            masks[tid] = set(mask)
            if tid == 100:
                add({101: ("LateHelper", mask)})

        with mock.patch.object(MOD.signal, "signal"):
            MOD.run_pinner(
                100, sysfs_cpu_root=cpus, proc_root=self.root / "game", get_affinity=lambda tid: set(masks[tid]),
                set_affinity=set_affinity, poll_idle=0, poll_active=0, max_iterations=2)
        self.assertEqual(masks, {100: SUPER, 101: EVERY})

    def test_pinner_exits_cleanly_when_parent_exits(self):
        # Launch a short-lived parent process and verify the real pinner exits automatically.
        with subprocess.Popen([sys.executable, "-c", "import time; time.sleep(0.25)"]) as parent:
            with subprocess.Popen(
                [sys.executable, str(PINNER), str(parent.pid), "--poll-idle", "0.05", "--poll-active", "0.05"],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            ) as pinner:
                parent.wait(timeout=5)
                _, stderr = pinner.communicate(timeout=5)
                self.assertEqual(pinner.returncode, 0, stderr)

    def test_pinner_exits_immediately_on_sigterm_during_long_sleep(self):
        # With only one kind of CPU, as on most build machines, the pinner has nothing to do and ends before it handles signals.
        freqs = {c: 4380000 for c in range(12)}
        freqs.update({c: 4608000 for c in range(12, 18)})
        cpus = make_sysfs_cpus(self.root / "hetero", freqs)
        with subprocess.Popen([sys.executable, "-c", "import time; time.sleep(15)"]) as parent:
            try:
                with subprocess.Popen(
                    [sys.executable, "-B", "-c", RUN_WITH_CPUS, str(PINNER), str(cpus), str(parent.pid), "--poll-idle", "10.0",
                     "--poll-active", "10.0"],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                ) as pinner:
                    # A signal sent before the pinner has its handler ends it with -15.
                    deadline = time.monotonic() + 10
                    while not catches_signal(pinner.pid, signal.SIGTERM):
                        self.assertIsNone(pinner.poll())
                        self.assertLess(time.monotonic(), deadline, "the pinner never handled SIGTERM")
                        time.sleep(0.01)
                    time.sleep(0.05)
                    t0 = time.monotonic()
                    pinner.terminate()
                    _, stderr = pinner.communicate(timeout=2.0)
                    elapsed = time.monotonic() - t0
                    self.assertEqual(pinner.returncode, 0, stderr)
                    self.assertLess(elapsed, 1.0)
            finally:
                parent.terminate()
                parent.wait(timeout=5)

    def test_wrapper_check_and_spawn_controls(self):
        freqs = {c: 4380000 for c in range(12)}
        freqs.update({c: 4608000 for c in range(12, 18)})
        hetero = make_sysfs_cpus(self.root / "hetero", freqs)
        homo = make_sysfs_cpus(self.root / "homo", {c: 4000000 for c in range(12)})

        out = io.StringIO()
        with redirect_stdout(out):
            self.assertEqual(CLI.run_check({}, sysfs_cpu_root=hetero), 0)
        self.assertIn("status: active", out.getvalue())
        self.assertIn("super_cpus: 12,13,14,15,16,17", out.getvalue())

        out_off = io.StringIO()
        with redirect_stdout(out_off):
            self.assertEqual(CLI.run_check({"AURORA_CORE_PIN": "0"}, sysfs_cpu_root=hetero), 0)
        self.assertIn("status: disabled", out_off.getvalue())

        out_homo = io.StringIO()
        with redirect_stdout(out_homo):
            self.assertEqual(CLI.run_check({}, sysfs_cpu_root=homo), 0)
        self.assertIn("status: no-op", out_homo.getvalue())

        spawned = []

        def fake_popen(argv, **kwargs):
            spawned.append((argv, kwargs))
            return object()

        # Disabled or homogeneous spawns nothing.
        self.assertIsNone(CLI.maybe_spawn_pinner({"AURORA_CORE_PIN": "0"}, 4242, pinner_path=PINNER, sysfs_cpu_root=hetero, popen=fake_popen))
        self.assertIsNone(CLI.maybe_spawn_pinner({}, 4242, pinner_path=PINNER, sysfs_cpu_root=homo, popen=fake_popen))
        self.assertEqual(spawned, [])

        # Heterogeneous spawns libexec/aurora-core-pinner watching parent_pid.
        res = CLI.maybe_spawn_pinner({}, 4242, pinner_path=PINNER, sysfs_cpu_root=hetero, popen=fake_popen)
        self.assertIsNotNone(res)
        self.assertEqual(len(spawned), 1)
        self.assertEqual(spawned[0][0], [sys.executable, "-B", str(PINNER), "4242"])
        self.assertTrue(spawned[0][1]["start_new_session"])

    def test_wrapper_cli_execs_command_and_honors_kill_switch(self):
        proc = subprocess.run(
            [str(WRAPPER), sys.executable, "-c", "print('hello-pinned')"],
            env=dict(os.environ, AURORA_CORE_PIN="0"),
            capture_output=True,
            text=True,
            timeout=10,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(proc.stdout.strip(), "hello-pinned")


if __name__ == "__main__":
    unittest.main()
