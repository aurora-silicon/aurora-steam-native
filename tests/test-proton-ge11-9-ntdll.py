#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Exercise the ARM64X ntdll verifier without Wine or a cross toolchain."""

import importlib.util
from pathlib import Path
import unittest


PROTON = Path(__file__).resolve().parents[1] / "proton"
spec = importlib.util.spec_from_file_location("verify_ntdll", PROTON / "ge-proton11-9" / "verify-ntdll.py")
ntdll = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ntdll)


def view(machine, *names):
    header = f"""Format: COFF-{machine}
  Machine: IMAGE_FILE_MACHINE_{machine} (0xA64E)
  ImportTableRVA: 0x0
  DelayImportDescriptorRVA: 0x0
  CHPEMetadataPointer: 0x180001234
"""
    return header + "".join(f"Export {{\n  Ordinal: {i}\n  Name: {name}\n  RVA: 0x20\n}}\n"
                            for i, name in enumerate(names, 1))


class TestNtdll(unittest.TestCase):
    def setUp(self):
        self.arm = view("ARM64X", "NtClose", ntdll.QPC)
        self.ec = view("ARM64EC", "NtClose", "EcOnly", ntdll.QPC)
        self.stock = ntdll.exports(view("ARM64X", "NtClose") + view("ARM64EC", "NtClose", "EcOnly"))

    def test_both_views_add_only_qpc(self):
        ntdll.verify(self.stock, ntdll.exports(self.arm + self.ec))

    def test_missing_or_invalid_view(self):
        for report in (self.arm, self.arm + self.arm, self.ec + self.arm,
                       self.arm + self.ec.replace("0x180001234", "0x0"),
                       self.arm.replace("0x20", "0x0") + self.ec):
            with self.subTest(report=report), self.assertRaises(ValueError):
                ntdll.exports(report)

    def test_each_view_is_checked_independently(self):
        for names in (("NtClose", "EcOnly"), ("NtClose", ntdll.QPC),
                      ("NtClose", "EcOnly", ntdll.QPC, ntdll.QPC),
                      ("NtClose", "EcOnly", ntdll.QPC, "Extra")):
            with self.subTest(names=names), self.assertRaises(ValueError):
                ntdll.verify(self.stock, ntdll.exports(self.arm + view("ARM64EC", *names)))

    def test_imports_are_rejected(self):
        for field in ("ImportTableRVA", "DelayImportDescriptorRVA"):
            with self.subTest(field=field), self.assertRaises(ValueError):
                ntdll.exports(self.arm + self.ec.replace(field + ": 0x0", field + ": 0x400"))


if __name__ == "__main__":
    unittest.main()
