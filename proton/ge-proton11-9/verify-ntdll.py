#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check both views of GE-Proton11-9's ARM64X ntdll.dll after the QPC patch."""

import argparse
from collections import Counter
import re
import subprocess


QPC = "__wine_qpc_arm64_info"
MACHINES = ("ARM64X", "ARM64EC")


def exports(report):
    # llvm-readobj emits a nested, relocated EC image after the native view.
    views = re.split(r"(?m)^ *Format: COFF-", report)[1:]
    if len(views) != 2:
        raise ValueError("expected both ARM64X and ARM64EC views")
    result = {}
    for machine, view in zip(MACHINES, views):
        if (view.splitlines()[0] != machine or
                f"Machine: IMAGE_FILE_MACHINE_{machine} " not in view):
            raise ValueError(f"expected {machine} machine")
        if not re.search(r"CHPEMetadataPointer: 0x[1-9a-fA-F]", view):
            raise ValueError(f"{machine}: missing CHPE metadata")
        # Both stock views are self-contained. Even a resolvable new import
        # changes the loader bootstrap contract, including delay imports.
        for field in ("ImportTableRVA", "DelayImportDescriptorRVA"):
            if not re.search(rf"(?m)^ +{field}: 0x0+$", view):
                raise ValueError(f"{machine}: unexpected or missing {field}")
        rows = re.findall(r"Export \{\s+Ordinal: \d+\s+Name: (\S+)\s+RVA: (0x[0-9a-fA-F]+)\s+\}", view)
        if not rows or len(rows) != view.count("Export {") or any(not int(rva, 16) for _, rva in rows):
            raise ValueError(f"{machine}: invalid export table")
        result[machine] = Counter(name for name, _ in rows)
    return result


def inspect(path):
    return exports(subprocess.check_output(
        ["llvm-readobj", "--file-headers", "--coff-exports", "--coff-load-config", path], text=True))


def verify(stock, replacement):
    for machine in MACHINES:
        expected = stock[machine] + Counter([QPC])
        actual = replacement[machine]
        if QPC in stock[machine] or actual != expected:
            raise ValueError(f"{machine}: expected stock exports plus {QPC}, "
                             f"missing={expected - actual}, extra={actual - expected}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stock")
    parser.add_argument("replacement")
    args = parser.parse_args()
    original, rebuilt = inspect(args.stock), inspect(args.replacement)
    verify(original, rebuilt)
    for arch in MACHINES:
        print(f"{arch}: {rebuilt[arch].total()} exports, no imports")
