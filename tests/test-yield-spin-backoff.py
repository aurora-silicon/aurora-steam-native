#!/usr/bin/env python3
"""Behaviour tests for the NtYieldExecution backoff, compiled from the carried patch
and run against a simulated clock. proton/test-yield-spin-backoff.sh covers the same
code, and NtDelayExecution, in a prepared Wine tree."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PATCH = (ROOT / "proton/wine-arm64-yield-spin-backoff.patch").read_text(encoding="utf-8")
CC = shutil.which("clang") or shutil.which("cc")

HARNESS = r"""
#include <errno.h>
#include <stdio.h>
#include <time.h>
#ifndef __aarch64__
#define __aarch64__ 1
#endif
#define HAVE_SCHED_YIELD 1
#define WINAPI
#define TICKSPERSEC 10000000
#define STATUS_SUCCESS 0
#define STATUS_NO_YIELD_PERFORMED 0x40000024
#define US 10 /* Wine ticks are 100 ns */
#define MS (1000 * US)
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
typedef unsigned int NTSTATUS;
typedef unsigned long long ULONGLONG;

static ULONGLONG ticks = 1000 * MS;
static unsigned int yields, sleeps, interrupt;
static long longest;

static ULONGLONG monotonic_counter(void) { return ticks; }
static NTSTATUS yield_once(void) { yields++; return STATUS_NO_YIELD_PERFORMED; }
static int test_sleep(const struct timespec *delay, struct timespec *left)
{
    (void)left;
    sleeps++;
    if (interrupt) { errno = EINTR; return -1; }
    if (delay->tv_nsec > longest) longest = delay->tv_nsec;
    ticks += delay->tv_nsec / 100 + 55 * US; /* default timer slack and wakeup */
    return 0;
}
#define nanosleep test_sleep
@FUNCTION@
/* Poll until a condition comes true after `length`. Returns how late the caller sees it. */
static ULONGLONG wait_for(ULONGLONG length)
{
    ULONGLONG end = ticks + length;
    yields = sleeps = longest = 0;
    while (ticks < end) { NtYieldExecution(); ticks += 2 * US; }
    return ticks - end;
}

int main(void)
{
    static const int frame_waits[] = { 1, 4, 16, 33 };

    /* a short burst never sleeps and keeps Wine's status */
    for (int i = 0; i < 32; i++) { CHECK(NtYieldExecution() == STATUS_NO_YIELD_PERFORMED); ticks += 99 * US; }
    CHECK(yields == 32 && !sleeps);

    /* waits within a frame, and a lock right after them, are noticed within a short sleep */
    for (int i = 0; i < 4; i++)
    {
        ticks += 100 * US;
        CHECK(wait_for(frame_waits[i] * MS) <= 110 * US);
        CHECK(yields == 32 && sleeps && longest == 50000);
        ticks += 10 * US;
        CHECK(wait_for(MS / 10) <= 110 * US && !yields && longest == 50000);
    }

    /* an idle thread gets to the long sleep, and its own sleeps don't start it over */
    ticks += 100 * US;
    wait_for(200 * MS);
    CHECK(yields == 32 && longest == 1000000);
    wait_for(1000 * MS);
    CHECK(!yields && sleeps < 1000);

    /* 100 us of other work do */
    ticks += 100 * US;
    wait_for(MS);
    CHECK(yields == 32 && longest == 50000);

    /* an interrupted sleep yields instead, and starts over */
    interrupt = 1; yields = sleeps = 0;
    CHECK(NtYieldExecution() == STATUS_NO_YIELD_PERFORMED && yields == 1 && sleeps == 1);
    CHECK(NtYieldExecution() == STATUS_NO_YIELD_PERFORMED && yields == 2 && sleeps == 1);
    return 0;
}
"""


def program(patch):
    added = "\n".join(l[1:] for l in patch.splitlines() if l.startswith("+") and not l.startswith("+++"))
    begin = added.index("NTSTATUS WINAPI NtYieldExecution(void)")
    return HARNESS.replace("@FUNCTION@", added[begin:added.index("\n}\n", begin) + 3])


@unittest.skipUnless(CC, "needs a C compiler")
class TestYieldBackoff(unittest.TestCase):
    def run_c(self, source):
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp, "t.c"), Path(tmp, "t")
            src.write_text(source, encoding="utf-8")
            built = subprocess.run([CC, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", src, "-o", exe],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            return subprocess.run([exe], capture_output=True, text=True, timeout=20)

    def test_backoff(self):
        result = self.run_c(program(PATCH))
        self.assertEqual(result.returncode, 0, result.stdout)

    def test_mutations_are_caught(self):
        delay = "streak < 1032 ? 50000 : 1000000"
        for old, new in ((delay, "streak < 48 ? 50000 : 1000000"),  # 1 ms within a frame
                         (delay, "streak < 1032 ? 500000 : 1000000"),
                         (delay, "50000"),  # an idle thread keeps waking up
                         ("if (streak < 32)", "if (streak < 8)"),
                         ("TICKSPERSEC / 10000) streak = 0", "TICKSPERSEC) streak = 0"),
                         ("            last = monotonic_counter();\n", "")):
            with self.subTest(old=old, new=new):
                old, new = (s.replace("            last", "+            last") for s in (old, new))
                self.assertIn(old, PATCH)
                self.assertNotEqual(self.run_c(program(PATCH.replace(old, new))).returncode, 0)


if __name__ == "__main__":
    unittest.main()
