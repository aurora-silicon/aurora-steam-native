#!/usr/bin/env python3
"""Behaviour tests for the latency-critical thread request: vkd3d-proton's Windows
path and the Wine code that turns it into a utilization clamp. Both are compiled
from the carried patches, with small stand-ins for the Windows and Wine headers."""

import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WINE = (ROOT / "proton/wine-thread-high-qos.patch").read_text(encoding="utf-8")
VKD3D = (ROOT / "proton/vkd3d-latency-critical-threads.patch").read_text(encoding="utf-8")
CC = shutil.which("clang") or shutil.which("cc")


def added(patch):
    return "\n".join(l[1:] for l in patch.splitlines() if l.startswith("+") and not l.startswith("+++"))


def cut(text, start, end):
    begin = text.index(start)
    return text[begin:text.index(end, begin) + len(end)]


COMMON = r"""
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
typedef void *HANDLE, *HMODULE;
typedef int BOOL, INT;
typedef unsigned int UINT, ULONG, DWORD;
typedef uint64_t UINT64;
#define GetCurrentThread() ((HANDLE)~(uintptr_t)1)
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
"""

WINE_MAIN = COMMON + r"""
#define linux 1
#define STATUS_SUCCESS 0
#define FIXME(...) (fixmes++)
#define WARN(...) (warns++)
typedef struct { ULONG Version, ControlMask, StateMask; } THREAD_POWER_THROTTLING_STATE;
struct sched_attr_abi { uint32_t size, policy; uint64_t flags; int32_t nice; uint32_t prio;
                        uint64_t rt, dl, period; uint32_t util_min, util_max; };
static int fixmes, warns, calls, called_tid, server_calls, server_pid, server_tid, server_status, real, fail;
static struct sched_attr_abi seen;
static long fake_syscall(long nr, int tid, void *attr, int flags)
{
    calls++; called_tid = tid; memcpy(&seen, attr, sizeof(seen));
    if (fail) { errno = EPERM; return -1; }
    return real ? syscall(nr, tid, attr, flags) : 0;
}
struct req { HANDLE handle; }; struct reply { int unix_pid, unix_tid; };
#define SERVER_START_REQ(n) do { struct req r_, *req = &r_; struct reply p_ = { server_pid, server_tid }, *reply = &p_; server_calls++;
#define SERVER_END_REQ } while (0)
#define wine_server_obj_handle(h) (h)
#define wine_server_call(r) ((void)(r)->handle, server_status)
#define syscall fake_syscall
@DEFINES@
@FUNCTION@
#undef syscall
#define syscall fake_syscall
static unsigned int set_info(HANDLE handle, const void *data)
{
    if (0) return 1;
@CASE@
    return STATUS_SUCCESS;
}
#undef syscall
static unsigned int request(HANDLE h, ULONG version, ULONG control, ULONG state)
{
    THREAD_POWER_THROTTLING_STATE s = { version, control, state };
    calls = server_calls = fixmes = warns = 0; memset(&seen, 0, sizeof(seen)); called_tid = -2;
    return set_info(h, &s);
}
static int util_min(int tid)
{
    struct sched_attr_abi a = { 0 };
    return syscall(__NR_sched_getattr, tid, &a, sizeof(a), 0) ? -1 : (int)a.util_min;
}
static int stage; static volatile int other_tid;
static void *other(void *arg) { other_tid = gettid(); while (!__atomic_load_n(&stage, __ATOMIC_ACQUIRE)) usleep(200); return arg; }

int main(void)
{
    HANDLE self = GetCurrentThread(), h = (HANDLE)0x44;
    /* HighQoS on the calling thread: full clamp, everything else kept, no server round trip */
    CHECK(!request(self, 1, 1, 0) && calls == 1 && called_tid == 0 && !server_calls && !fixmes);
    CHECK(seen.size == 56 && seen.flags == 0x38 && seen.util_min == 1024);
    /* system managed, and EcoQoS, drop the clamp */
    CHECK(!request(self, 1, 0, 0) && calls == 1 && seen.util_min == ~0u && !fixmes);
    CHECK(!request(self, 1, 1, 1) && calls == 1 && seen.util_min == ~0u && fixmes == 1);
    /* a version or mask this code does not know changes nothing */
    CHECK(!request(self, 2, 1, 0) && !calls && fixmes == 1);
    CHECK(!request(self, 1, 3, 0) && !calls && fixmes == 1);
    /* another thread of this process, of another process, a dead one, a bad handle */
    server_pid = getpid(); server_tid = 4242;
    CHECK(!request(h, 1, 1, 0) && calls == 1 && called_tid == 4242 && server_calls == 1);
    server_pid = getpid() + 1; CHECK(!request(h, 1, 1, 0) && !calls);
    server_pid = getpid(); server_tid = -1; CHECK(!request(h, 1, 1, 0) && !calls);
    server_tid = 4242; server_status = 8; CHECK(!request(h, 1, 1, 0) && !calls); server_status = 0;
    /* a refusal by the kernel is not an error for the application */
    fail = 1; CHECK(!request(self, 1, 1, 0) && warns == 1); fail = 0;

    /* the same against the running kernel, where it has utilization clamps */
    real = 1;
    if (request(self, 1, 1, 0) || warns || util_min(0) != 1024) { puts("kernel: skipped"); return 0; }
    CHECK(!request(self, 1, 0, 0) && !warns && util_min(0) == 0);
    pthread_t t; pthread_create(&t, NULL, other, NULL); while (!other_tid) usleep(200);
    server_tid = other_tid;
    CHECK(!request(h, 1, 1, 0) && !warns && util_min(other_tid) == 1024 && util_min(0) == 0);
    __atomic_store_n(&stage, 1, __ATOMIC_RELEASE); pthread_join(t, NULL);
    puts("kernel: checked");
    return 0;
}
"""

VKD3D_MAIN = COMMON + r"""
#define WINAPI
static void sink(const char *f, ...) { (void)f; }
#define INFO(...) (infos++, sink(__VA_ARGS__))
static int infos, calls, mode; static HANDLE thread; static int class; static ULONG words[3]; static DWORD size;
static BOOL set_info(HANDLE t, int c, void *d, DWORD n) { calls++; thread = t; class = c; size = n; memcpy(words, d, sizeof(words)); return mode != 1; }
static HMODULE GetModuleHandleA(const char *n) { return mode == 3 || strcmp(n, "kernel32.dll") ? NULL : &calls; }
static void *GetProcAddress(HMODULE m, const char *n) { return mode == 2 || strcmp(n, "SetThreadInformation") ? NULL : (void *)set_info; }
static DWORD GetLastError(void) { return 87; }
@FUNCTION@
int main(void)
{
    vkd3d_set_thread_latency_critical();
    CHECK(calls == 1 && !infos && thread == GetCurrentThread() && class == 3 && size == 12);
    CHECK(words[0] == 1 && words[1] == 1 && words[2] == 0);
    mode = 1; vkd3d_set_thread_latency_critical(); CHECK(calls == 2 && infos == 1);
    mode = 2; vkd3d_set_thread_latency_critical(); CHECK(calls == 2);
    mode = 3; vkd3d_set_thread_latency_critical(); CHECK(calls == 2);
    return 0;
}
"""


def wine_source(patch=None):
    text = added(patch or WINE)
    return (WINE_MAIN.replace("@DEFINES@", "\n".join(re.findall(r"^#define THREAD_POWER_THROTTLING_.*$", text, re.M)))
            .replace("@FUNCTION@", cut(text, "static void set_thread_high_qos(", "\n}\n"))
            .replace("@CASE@", cut(text, "        else\n        {", "\n        }")))


def vkd3d_source():
    text = added(VKD3D)
    return VKD3D_MAIN.replace("@FUNCTION@", cut(text, "struct vkd3d_thread_power_throttling_state\n", "\n}\n\n#else").removesuffix("#else"))


@unittest.skipUnless(CC, "needs a C compiler")
class TestThreadHighQos(unittest.TestCase):
    def run_c(self, source):
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp, "t.c"), Path(tmp, "t")
            src.write_text(source, encoding="utf-8")
            built = subprocess.run([CC, "-std=gnu11", "-Wall", "-Werror", "-Wno-unused-value",
                                    "-Wno-unused-but-set-variable", "-pthread", src, "-o", exe],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            return subprocess.run([exe], capture_output=True, text=True, timeout=20)

    def test_wine_turns_high_qos_into_a_clamp(self):
        result = self.run_c(wine_source())
        self.assertEqual(result.returncode, 0, result.stdout)
        print(result.stdout.strip())

    def test_vkd3d_windows_build_asks_for_high_qos(self):
        result = self.run_c(vkd3d_source())
        self.assertEqual(result.returncode, 0, result.stdout)

    def test_mutations_are_caught(self):
        for old, new in (("enable ? 1024 : ~0u", "enable ? 512 : ~0u"), ("enable ? 1024 : ~0u", "enable ? 1024 : 1024"),
                         ("0x08 | 0x10 | 0x20", "0x10 | 0x20"), ("unix_pid != getpid() || ", ""),
                         ("state->ControlMask & ~state->StateMask", "state->ControlMask")):
            with self.subTest(old=old, new=new):
                self.assertIn(old, WINE)
                self.assertNotEqual(self.run_c(wine_source(WINE.replace(old, new))).returncode, 0)


if __name__ == "__main__":
    unittest.main()
