# SPDX-License-Identifier: MIT
"""Which Windows compatibility tool the launch loop asks Steam to use by default."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

LOOP = Path(__file__).parents[1] / "libexec/steam-native4k-launch-loop.sh"
TOOL = "Aurora-Proton11-9"


def tool_vdf(name):
    return ('"compatibilitytools"\n{\n  "compat_tools"\n  {\n'
            f'    "{name}" // internal name\n    {{\n      "install_path" "."\n      "display_name" "{name}"\n'
            '      "from_oslist" "windows"\n      "to_oslist" "linux"\n    }\n  }\n}\n')


def config_vdf(mappings, software="Software"):
    """A client config.vdf with {app ID: tool name} under CompatToolMapping."""
    entries = "".join(f'\t\t\t\t\t"{app}"\n\t\t\t\t\t{{\n\t\t\t\t\t\t"name"\t\t"{name}"\n\t\t\t\t\t\t"config"\t\t""\n'
                      f'\t\t\t\t\t\t"priority"\t\t"{75 if app == 0 else 250}"\n\t\t\t\t\t}}\n'
                      for app, name in mappings.items())
    return (f'"InstallConfigStore"\n{{\n\t"{software}"\n\t{{\n\t\t"Valve"\n\t\t{{\n\t\t\t"Steam"\n\t\t\t{{\n'
            '\t\t\t\t"Label"\t\t"a \\"quoted\\" { brace // and slashes"\n'
            f'\t\t\t\t"CompatToolMapping"\n\t\t\t\t{{\n{entries}\t\t\t\t}}\n\t\t\t}}\n\t\t}}\n\t}}\n}}\n')


class DefaultProton(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.steam = self.root / "steam"
        client = self.steam / "steamrtarm64/steam"
        client.parent.mkdir(parents=True)
        # Stands in for the client: record what it would read.
        client.write_text('#!/bin/sh\nprintf %s "${STEAM_COMPAT_TOOL_MAPPINGS-<unset>}" > "$REPORT"\n')
        client.chmod(0o755)
        tools = self.root / "tools"
        tools.mkdir()
        getconf = shutil.which("getconf") or "/usr/bin/getconf"
        for name, script in {
            "userpages": 'shift\nexec "$@"\n',
            # The stand-in client is not an AArch64 ELF and the host may use 16 KiB pages.
            "python3": f'if [ "$1" != -c ]; then exec "{sys.executable}" "$@"; fi\n',
            "getconf": f'case "$1" in PAGE_SIZE) echo 4096;; *) exec {getconf} "$@";; esac\n',
        }.items():
            (tools / name).write_text("#!/bin/sh\n" + script)
            (tools / name).chmod(0o755)
        self.env = {"PATH": f"{tools}{os.pathsep}{os.environ['PATH']}", "HOME": str(self.root),
                    "REPORT": str(self.root / "report"), "AURORA_STEAM_ROOT": str(self.steam),
                    "AURORA_USERPAGES_LAUNCHER": str(tools / "userpages"), "AURORA_STEAM_LIBPNG": "",
                    "AURORA_STEAM_CONSOLE_LOG": str(self.root / "console.log")}

    def add_tool(self, path, name=TOOL, proton=True):
        directory = self.root / path
        directory.mkdir(parents=True)
        (directory / "compatibilitytool.vdf").write_text(tool_vdf(name))
        if proton:
            (directory / "proton").touch(mode=0o755)
        return str(directory)

    def add_packaged_tool(self, name=TOOL):
        # The distributions' launchers name the prepared tool directory itself.
        self.env["STEAM_EXTRA_COMPAT_TOOLS_PATHS"] = self.add_tool("share/aurora-proton/11.9-13", name)

    def configure(self, text):
        config = self.steam / "config/config.vdf"
        config.parent.mkdir(exist_ok=True)
        config.write_text(text)
        return config

    def mappings(self):
        subprocess.run([str(LOOP)], env=self.env, timeout=30, check=True)
        return (self.root / "report").read_text()

    def test_packaged_tool_is_the_default_on_a_new_client(self):
        self.add_packaged_tool()
        self.assertEqual(self.mappings(), f"0 200 {TOOL}")
        self.assertIn(f"Compatibility tool mappings: 0 200 {TOOL}\n", (self.root / "console.log").read_text())

    def test_priority_is_above_valves_titles_and_below_the_users_games(self):
        self.add_packaged_tool()
        app, priority, _ = self.mappings().split(" ")
        self.assertEqual(app, "0")
        # From 250 up the client also applies a default to native Linux games.
        self.assertTrue(100 < int(priority) < 250)

    def test_without_aurora_proton_steam_chooses(self):
        self.assertEqual(self.mappings(), "<unset>")
        self.assertIn("Compatibility tool mappings: none, Steam chooses\n", (self.root / "console.log").read_text())
        self.env["STEAM_EXTRA_COMPAT_TOOLS_PATHS"] = f"/nonexistent:{self.add_tool('other', 'GE-Proton11-9-aarch64')}"
        self.assertEqual(self.mappings(), "<unset>")

    def test_a_default_chosen_in_settings_is_kept(self):
        self.add_packaged_tool()
        for software in ("Software", "software"):
            self.configure(config_vdf({0: "proton_experimental"}, software))
            self.assertEqual(self.mappings(), "<unset>")

    def test_choices_for_single_games_do_not_change_the_default(self):
        self.add_packaged_tool()
        self.configure(config_vdf({620: "proton_experimental", 1091500: "GE-Proton11-9-aarch64"}))
        self.assertEqual(self.mappings(), f"0 200 {TOOL}")

    def test_an_empty_default_is_not_a_choice(self):
        self.add_packaged_tool()
        self.configure(config_vdf({0: ""}))
        self.assertEqual(self.mappings(), f"0 200 {TOOL}")

    def test_an_older_aurora_default_follows_the_installed_tool(self):
        self.add_packaged_tool()
        self.configure(config_vdf({0: "Aurora-Proton11-7"}))
        self.assertEqual(self.mappings(), f"0 200 {TOOL}")

    def test_a_damaged_or_unreadable_config_may_hold_a_choice(self):
        self.add_packaged_tool()
        whole = config_vdf({0: "proton_experimental"})
        for damaged in (whole[:whole.index('"name"')], whole + "}\n"):
            self.configure(damaged)
            self.assertEqual(self.mappings(), "<unset>")
        if os.geteuid():
            self.configure(whole).chmod(0)
            self.assertEqual(self.mappings(), "<unset>")

    def test_a_config_without_mappings_has_no_choice(self):
        self.add_packaged_tool()
        for text in ("", '"InstallConfigStore"\n{\n\t"Software"\t\t"text"\n}\n'):
            self.configure(text)
            self.assertEqual(self.mappings(), f"0 200 {TOOL}")

    def test_the_callers_mappings_are_kept(self):
        self.add_packaged_tool()
        for value in ("0 75 proton_experimental", ""):
            self.env["STEAM_COMPAT_TOOL_MAPPINGS"] = value
            self.assertEqual(self.mappings(), value)

    def test_newest_tool_in_the_clients_own_directory(self):
        self.add_tool("steam/compatibilitytools.d/a", "Aurora-Proton11-10")
        self.add_tool("steam/compatibilitytools.d/b", "Aurora-Proton11-9")
        self.add_tool("steam/compatibilitytools.d/c", "GE-Proton12-1-aarch64")
        (self.steam / "compatibilitytools.d/README").write_text("not a tool")
        self.assertEqual(self.mappings(), "0 200 Aurora-Proton11-10")
        # The tool the distribution packages comes before a personal copy.
        self.add_packaged_tool()
        self.assertEqual(self.mappings(), f"0 200 {TOOL}")

    def test_a_tool_steam_could_not_use_is_skipped(self):
        self.add_tool("steam/compatibilitytools.d/incomplete", proton=False)
        self.add_tool("steam/compatibilitytools.d/separator", "Aurora-Proton11-9,0 250 other")
        broken = Path(self.add_tool("steam/compatibilitytools.d/broken")) / "compatibilitytool.vdf"
        broken.write_text(broken.read_text()[:-4])
        self.assertEqual(self.mappings(), "<unset>")


if __name__ == "__main__":
    unittest.main()
