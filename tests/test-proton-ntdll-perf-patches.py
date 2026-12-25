#!/usr/bin/env python3
"""Contract tests for the carried ARM64/ARM64EC Wine ntdll performance patches."""

import hashlib
import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PROTON_DIR = ROOT / "proton"
DOC_PATH = PROTON_DIR / "arm64-ntdll-perf.md"
TEST_C_PATH = PROTON_DIR / "ntdll-arm64-perf-test.c"

EXPECTED_PATCHES = [
    ("wine-arm64-el0-qpc.patch", ["dlls/ntdll/ntdll.spec", "dlls/ntdll/time.c"]),
    ("wine-arm64-slim-syscall-dispatcher.patch", ["dlls/ntdll/unix/signal_arm64.c"]),
    ("wine-arm64-fast-emulation-return.patch", ["dlls/ntdll/unix/signal_arm64.c"]),
    ("wine-arm64-alert-futex.patch", ["dlls/ntdll/unix/sync.c"]),
    ("wine-arm64-futex-queue-fast-wake.patch", ["dlls/ntdll/sync.c"]),
    ("ge-proton11-9/wine-arm64-futex-queue-fast-wake.patch", ["dlls/ntdll/sync.c"]),
    ("wine-arm64-alert-adaptive-spin.patch", ["dlls/ntdll/unix/sync.c"]),
    (
        "wine-arm64-yield-spin-backoff.patch",
        ["dlls/ntdll/unix/server.c", "dlls/ntdll/unix/sync.c", "dlls/ntdll/unix/unix_private.h"],
    ),
    (
        "wine-ntdll-unwind-seqlock-cache.patch",
        [
            "dlls/ntdll/signal_arm.c",
            "dlls/ntdll/signal_arm64.c",
            "dlls/ntdll/signal_arm64ec.c",
            "dlls/ntdll/signal_x86_64.c",
            "dlls/ntdll/unwind.c",
        ],
    ),
    ("wine-ntdll-virtual-query-seqlock.patch", ["dlls/ntdll/unix/virtual.c"]),
]


class TestProtonNtdllPerfPatches(unittest.TestCase):
    def test_patches_exist_and_have_valid_headers(self):
        doc_text = DOC_PATH.read_text(encoding="utf-8")
        for filename, expected_files in EXPECTED_PATCHES:
            path = PROTON_DIR / filename
            self.assertTrue(path.is_file(), f"missing patch: {path}")
            self.assertIn(filename, doc_text, f"{filename} not documented in {DOC_PATH.name}")

            text = path.read_text(encoding="utf-8")
            self.assertIn("\nSubject: [PATCH] ntdll:", text, f"{filename}: missing Subject header")
            self.assertIn("License: LGPL-2.1-or-later", text, f"{filename}: missing LGPL license header")
            self.assertIn("Signed-off-by:", text, f"{filename}: missing Signed-off-by trailer")

            diff_files = re.findall(r"^diff --git a/(.+?) b/\1$", text, re.MULTILINE)
            self.assertEqual(
                sorted(diff_files),
                sorted(expected_files),
                f"{filename}: unexpected touched files {diff_files}",
            )
            self.assertIn("\n@@ ", text, f"{filename}: missing unified diff hunks")

    def test_verification_harness_license_and_doc_reference(self):
        self.assertTrue(TEST_C_PATH.is_file(), f"missing test source: {TEST_C_PATH}")
        c_text = TEST_C_PATH.read_text(encoding="utf-8")
        self.assertIn("SPDX-License-Identifier: MIT", c_text)
        self.assertIn("__wine_qpc_arm64_info", c_text)
        self.assertIn("WINE_ALERT_SPIN_US", c_text)
        self.assertIn("--qpc-child", c_text)
        self.assertIn("test_arm64_self_volatile_fp_context", c_text)
        self.assertIn("0x800004", c_text)
        self.assertIn(TEST_C_PATH.name, DOC_PATH.read_text(encoding="utf-8"))

    def test_review_fix_invariants(self):
        slim = (PROTON_DIR / "wine-arm64-slim-syscall-dispatcher.patch").read_text(encoding="utf-8")
        self.assertIn("save_syscall_frame_fp", slim)
        self.assertIn("save_current_volatile_fpu", slim)
        self.assertNotIn("memset( frame->v, 0", slim)
        self.assertNotIn("memset( &frame->v[16], 0", slim)

        emu = (PROTON_DIR / "wine-arm64-fast-emulation-return.patch").read_text(encoding="utf-8")
        self.assertIn("& ~RESTORE_FLAGS_EMULATION", emu)
        self.assertIn("prepare_emulation_return", emu)
        self.assertIn("suspend_seq", emu)
        self.assertIn("if (!frame->fp_saved) break;", emu)
        self.assertIn("teb->Tib.StackLimit", emu)
        self.assertIn("__wine_syscall_dispatcher_emulation_return", emu)
        self.assertIn("offsetof(struct syscall_frame, fpcr) == 0x128", emu)
        self.assertIn("offsetof(struct syscall_frame, fpsr) == 0x12c", emu)
        self.assertIn("mrs x16, FPCR", emu)
        self.assertIn("cmp w16, w17", emu)
        self.assertIn("msr FPCR, x17", emu)
        self.assertIn("mrs x16, FPSR", emu)
        self.assertIn("msr FPSR, x17", emu)

        doc_text = DOC_PATH.read_text(encoding="utf-8")
        unix_side_match = re.search(r"- Unix side \(a `ntdll\.so` rebuild\):(.+?)\n- PE side", doc_text, re.DOTALL)
        self.assertIsNotNone(unix_side_match, "missing Unix side bullet in arm64-ntdll-perf.md")
        self.assertIn("wine-arm64-fast-emulation-return.patch", unix_side_match.group(1))

        unwind = (PROTON_DIR / "wine-ntdll-unwind-seqlock-cache.patch").read_text(encoding="utf-8")
        self.assertIn("clamp_begin", unwind)
        self.assertIn("clamp_end", unwind)

        futex = (PROTON_DIR / "wine-arm64-alert-futex.patch").read_text(encoding="utf-8")
        self.assertIn("65536 / sizeof(LONG)", futex)

        spin = (PROTON_DIR / "wine-arm64-alert-adaptive-spin.patch").read_text(encoding="utf-8")
        self.assertIn("if (expected == 0 && timeout && !timeout->QuadPart)\n+        {", spin)

    def test_slim_dispatcher_context_updates(self):
        slim = (PROTON_DIR / "wine-arm64-slim-syscall-dispatcher.patch").read_text(encoding="utf-8")
        new = "\n".join(line[1:] for line in slim.splitlines() if line[:1] in ("+", " "))
        body = new[new.index("nt_set_context_thread( HANDLE"):new.index("nt_get_context_thread( HANDLE")]

        # SIGUSR1 saves the live registers over the frame until fp_saved is set, so
        # every FP update, full or partial, must save before the first copy.
        save = "if (!frame->fp_saved && (flags & FP_CONTEXT_MASK))\n        save_current_volatile_fpu( frame );"
        self.assertIn(save, body)
        self.assertLess(body.index(save), body.index("memcpy( frame->x, context->X"))
        self.assertNotIn("frame->fp_saved = 1", body)

        # Only the asm routine that usr1_handler can finish may save from C.
        helper = new[new.index("static void save_current_volatile_fpu("):]
        helper = helper[:helper.index("\n}\n")]
        self.assertIn('"bl " __ASM_LOCAL_LABEL("save_syscall_frame_fp")', helper)
        self.assertIn('"x11", "x30", "memory"', helper)
        self.assertNotIn("stp q", helper)

        # The fast return does not reload x20-x28.
        self.assertIn("if (flags & CONTEXT_INTEGER) flags |= RESTORE_FLAGS_NONVOLATILE;\n"
                      "    frame->restore_flags |= flags & ~CONTEXT_INTEGER;", body)

    def test_ge11_9_queue_releases_entries_after_accounting(self):
        patch = (PROTON_DIR / "ge-proton11-9/wine-arm64-futex-queue-fast-wake.patch").read_text()
        added = "\n".join(line[1:] for line in patch.splitlines() if line.startswith("+"))
        self.assertIn("ReadPointerAcquire", added)
        self.assertEqual(added.count("queue->waiters - 1"), 4)  # mismatch, timeout and both wakes
        self.assertEqual(added.count("WritePointerRelease"), 2)
        self.assertLess(added.index("tid = entry->tid"), added.index("WritePointerRelease"))
        self.assertIn("tids[count++] = (HANDLE)(ULONG_PTR)tid;", added)

    def test_existing_guarded_ntdll_lock_intact(self):
        lock = json.loads((PROTON_DIR / "guarded-proton-source-lock.json").read_text(encoding="utf-8"))
        guard_patch = PROTON_DIR / "wine-arm64-sve-payload-guard.patch"
        digest = hashlib.sha256(guard_patch.read_bytes()).hexdigest()
        self.assertEqual(digest, lock["guard"]["public_patch_sha256"])
        backoff = lock["yield_backoff"]
        self.assertEqual(backoff["path"], "proton/wine-arm64-yield-spin-backoff.patch")
        self.assertEqual(hashlib.sha256((ROOT / backoff["path"]).read_bytes()).hexdigest(),
                         backoff["public_patch_sha256"])


if __name__ == "__main__":
    unittest.main()
