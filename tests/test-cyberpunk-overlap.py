"""Exercise the functions shipped in the VKD3D patch without a game or GPU.

Only complete new definitions are extracted. The C fixtures supply the external
types and Vulkan calls. A missing or ambiguous definition fails the test.
"""

import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile
import unittest

TESTS = Path(__file__).resolve().parent
PATCH = TESTS.parent / "proton" / "vkd3d-borealis-cyberpunk-overlap.patch"


def added_blocks(path):
    # Never splice a function across two unrelated diff hunks.
    chunks = []
    for line in path.read_text().splitlines():
        if line.startswith("+") and not line.startswith("+++ "):
            chunks.append(line[1:])
        else:
            if chunks:
                yield "\n".join(chunks)
                chunks.clear()
    if chunks:
        yield "\n".join(chunks)


def extract(blocks, pattern):
    matches = [m.group() for block in blocks
               for m in re.finditer(pattern, block, re.MULTILINE | re.DOTALL)]
    if len(matches) != 1:
        raise ValueError(f"Expected one definition matching {pattern}, got {len(matches)}")
    return matches[0] + "\n"


class CyberpunkOverlap(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.blocks = list(added_blocks(PATCH))

    def run_fixture(self, name, functions):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            if name == "reflection":
                records = extract(self.blocks, r"^struct cp_reflection_record\n\{.*?^\};")
            else:
                records = extract(self.blocks, r"^#define CP_VIEW_ROWS .*?^struct cp_view_record\n\{.*?^\};")
            (out / "records.h").write_text(records)
            code = "".join(extract(self.blocks, rf"^static [^\n(]+\b{fn}\(.*?^\}}")
                           for fn in functions.split())
            (out / "functions.h").write_text(code)

            cc = shlex.split(os.environ.get("CC", "cc"))
            flags = shlex.split(os.environ.get("CFLAGS", "-O1"))
            source = TESTS / "cyberpunk" / f"{name}.c"
            subprocess.run([*cc, *flags, "-std=c11", "-UNDEBUG", "-I", directory,
                            str(source), "-o", str(out / name)], check=True)
            subprocess.run([str(out / name)], cwd=out, check=True)

    def test_recording(self):
        self.run_fixture("recording", """
            cp_view_vs cp_view_transition cp_view_before_barrier cp_reflection_range
            cp_view_mixed_release cp_view_copy cp_view_depth_only cp_view_next
        """)

    def test_publication(self):
        self.run_fixture("publication", """
            cp_view_cbv_table cp_view_private_slot cp_view_table
            cp_reflection_range cp_view_alias cp_view_publish
        """)

    def test_reflection(self):
        self.run_fixture("reflection", """
            cp_reflection_signature cp_reflection_tables cp_reflection_range
            cp_reflection_valid cp_reflection_separate cp_reflection_buffer
            cp_reflection_slot cp_reflection_image cp_reflection_reads cp_reflection_prove cp_reflection_submit
        """)


if __name__ == "__main__":
    unittest.main()
