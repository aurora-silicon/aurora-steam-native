#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Unit and CLI tests for bin/aurora-fex-vk (SLR4 native ARM64 Borealis Vulkan thunks)."""
import importlib.machinery
import importlib.util
import io
import json
import os
import stat
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

TOOL = Path(__file__).parents[1] / "bin/aurora-fex-vk"
sys.dont_write_bytecode = True


def load_module():
    loader = importlib.machinery.SourceFileLoader("aurora_fex_vk", str(TOOL))
    spec = importlib.util.spec_from_loader("aurora_fex_vk", loader)
    module = importlib.util.module_from_spec(spec)
    loader.exec_module(module)
    return module


MOD = load_module()

SAMPLE_EMULATOR = {
    "emulator_v0": {
        "argv": "./usr/bin/FEX",
        "environment": {"FEX_PORTABLE": "1"},
        "container_argv": "./usr/bin/FEX",
        "container_environment": {"FEX_ROOTFS": ""},
        "main_argv": "./FEXCompatTool",
        "server_argv": "./usr/bin/FEXServerManager",
        "emulated_architectures": ["x86_64-linux-gnu", "i386-linux-gnu"],
        "required_architectures": ["aarch64-linux-gnu"],
        "required_libraries": ["libc.so.6", "libstdc++.so.6"],
    }
}


class FexVkTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.host_root = self.root / "host"
        self.state_dir = self.root / "state"
        self.fex_dir = self.root / "steam/steamapps/common/FEX-Emu"
        self.fex_dir.mkdir(parents=True)
        (self.fex_dir / "emulator.json").write_text(json.dumps(SAMPLE_EMULATOR, indent=2) + "\n")
        (self.fex_dir / "fex-compat-tool").write_text("#!/bin/sh\n")
        (self.fex_dir / "fex-compat-tool").chmod(0o755)

    def install_host_icd(self, name="aurora", api_version="1.4.363", lib_path=None):
        lib_path = lib_path or f"/usr/lib64/libvulkan_{name}.so"
        icd_dir = self.host_root / "usr/share/vulkan/icd.d"
        icd_dir.mkdir(parents=True, exist_ok=True)
        icd_file = icd_dir / f"{name}_icd.aarch64.json"
        icd_file.write_text(
            json.dumps(
                {
                    "file_format_version": "1.0.1",
                    "ICD": {
                        "api_version": api_version,
                        "library_arch": "64",
                        "library_path": lib_path,
                    },
                }
            )
        )
        target_lib = self.host_root / lib_path.lstrip("/")
        target_lib.parent.mkdir(parents=True, exist_ok=True)
        target_lib.write_bytes(b"fake-so")
        if lib_path.startswith(("/lib64/", "/lib/")):
            usr_lib = self.host_root / ("usr" + lib_path).lstrip("/")
            usr_lib.parent.mkdir(parents=True, exist_ok=True)
            usr_lib.write_bytes(b"fake-so")
        return icd_file

    def install_fex_thunks(self):
        host_lib = self.fex_dir / "usr/lib/aarch64-linux-gnu/fex-emu/HostThunks/libvulkan-host.so"
        guest_lib = self.fex_dir / "usr/share/fex-emu/GuestThunks/libvulkan-guest.so"
        host_lib.parent.mkdir(parents=True, exist_ok=True)
        guest_lib.parent.mkdir(parents=True, exist_ok=True)
        host_lib.write_bytes(b"host-thunk")
        guest_lib.write_bytes(b"guest-thunk")

    def base_env(self, **extra):
        env = {"AURORA_FEX_VK_STATE_DIR": str(self.state_dir)}
        env.update(extra)
        return env

    def fex_cmd(self):
        return [str(self.fex_dir / "fex-compat-tool"), "waitforexitandrun", "--", "/bin/true"]

    def test_prefers_aurora_icd_over_asahi_icd(self):
        self.install_host_icd("asahi", api_version="1.4.360")
        aurora = self.install_host_icd("aurora", api_version="1.4.370")
        icd_path, _, slr = MOD.load_host_icd({}, host_root=self.host_root)
        self.assertEqual(icd_path, aurora)
        self.assertEqual(slr["ICD"]["library_path"], "/run/interpreter-host/usr/lib64/libvulkan_aurora.so")
        self.assertEqual(slr["ICD"]["api_version"], "1.4.370")

    def test_falls_back_to_asahi_icd_and_normalizes_lib64(self):
        asahi = self.install_host_icd("asahi", api_version="1.4.363", lib_path="/lib64/libvulkan_asahi.so")
        icd_path, _, slr = MOD.load_host_icd({}, host_root=self.host_root)
        self.assertEqual(icd_path, asahi)
        self.assertEqual(slr["ICD"]["library_path"], "/run/interpreter-host/usr/lib64/libvulkan_asahi.so")

    def write_raw_icd(self, filename, library_path, api_version="1.4.370", library_arch=None):
        icd_dir = self.host_root / "usr/share/vulkan/icd.d"
        icd_dir.mkdir(parents=True, exist_ok=True)
        icd_entry = {"api_version": api_version, "library_path": library_path}
        if library_arch is not None:
            icd_entry["library_arch"] = library_arch
        icd_file = icd_dir / filename
        icd_file.write_text(
            json.dumps(
                {
                    "file_format_version": "1.0.0",
                    "ICD": icd_entry,
                }
            )
        )
        return icd_file

    def install_host_lib(self, posix_path):
        target_lib = self.host_root / posix_path.lstrip("/")
        target_lib.parent.mkdir(parents=True, exist_ok=True)
        target_lib.write_bytes(b"fake-so")
        return target_lib

    def test_discovers_debian_icd_and_resolves_bare_soname(self):
        icd = self.write_raw_icd("aurora_icd.json", "libvulkan_aurora.so")
        host_lib = self.install_host_lib("/usr/lib/aarch64-linux-gnu/libvulkan_aurora.so")

        icd_path, lib_path, slr = MOD.load_host_icd({}, host_root=self.host_root)
        self.assertEqual(icd_path, icd)
        self.assertEqual(lib_path, host_lib)
        self.assertEqual(
            slr["ICD"]["library_path"],
            "/run/interpreter-host/usr/lib/aarch64-linux-gnu/libvulkan_aurora.so",
        )
        self.assertEqual(slr["ICD"]["library_arch"], "64")

        out = io.StringIO()
        with redirect_stdout(out):
            rc = MOD.run_check({}, host_root=self.host_root)
        self.assertEqual(rc, 0)
        self.assertIn(f"host_icd: {icd}", out.getvalue())
        self.assertIn(f"host_lib: {host_lib}", out.getvalue())
        self.assertIn(
            "slr_lib: /run/interpreter-host/usr/lib/aarch64-linux-gnu/libvulkan_aurora.so",
            out.getvalue(),
        )

    def test_icd_candidate_and_bare_soname_search_precedence(self):
        # Bare soname searches /usr/lib/aarch64-linux-gnu, /usr/lib64, then /usr/lib.
        asahi_icd = self.write_raw_icd("asahi_icd.json", "libvulkan_asahi.so")
        lib_usr = self.install_host_lib("/usr/lib/libvulkan_asahi.so")
        icd_path, lib_path, slr = MOD.load_host_icd({}, host_root=self.host_root)
        self.assertEqual(icd_path, asahi_icd)
        self.assertEqual(lib_path, lib_usr)
        self.assertEqual(slr["ICD"]["library_path"], "/run/interpreter-host/usr/lib/libvulkan_asahi.so")

        lib_64 = self.install_host_lib("/usr/lib64/libvulkan_asahi.so")
        _, lib_path, _ = MOD.load_host_icd({}, host_root=self.host_root)
        self.assertEqual(lib_path, lib_64)

        lib_multiarch = self.install_host_lib("/usr/lib/aarch64-linux-gnu/libvulkan_asahi.so")
        _, lib_path, _ = MOD.load_host_icd({}, host_root=self.host_root)
        self.assertEqual(lib_path, lib_multiarch)

        # Unqualified aurora_icd.json takes precedence over asahi_icd.json when its lib exists,
        # and .aarch64.json takes precedence over unqualified .json.
        aurora_unqual = self.write_raw_icd("aurora_icd.json", "libvulkan_aurora.so")
        self.install_host_lib("/usr/lib/aarch64-linux-gnu/libvulkan_aurora.so")
        icd_path, _, _ = MOD.load_host_icd({}, host_root=self.host_root)
        self.assertEqual(icd_path, aurora_unqual)

        aurora_arch = self.install_host_icd("aurora")
        icd_path, _, _ = MOD.load_host_icd({}, host_root=self.host_root)
        self.assertEqual(icd_path, aurora_arch)

    def test_rejects_relative_traversal_and_unsafe_library_paths(self):
        # Create files at traversed locations so acceptance cannot hide behind missing files.
        self.install_host_lib("/usr/lib/libvulkan_aurora.so")
        self.install_host_lib("/usr/lib/aarch64-linux-gnu/libvulkan_aurora.so")
        self.install_host_lib("/etc/libvulkan_aurora.so")

        for bad_path in (
            "../libvulkan_aurora.so",
            "./libvulkan_aurora.so",
            "aarch64-linux-gnu/libvulkan_aurora.so",
            "..",
            ".",
            "",
            "..\\libvulkan_aurora.so",
            "/usr/lib64/../../etc/libvulkan_aurora.so",
            "libvulkan_aurora.so\x00",
        ):
            with self.subTest(library_path=bad_path):
                self.write_raw_icd("aurora_icd.json", bad_path)
                with self.assertRaises(ValueError):
                    MOD.load_host_icd({}, host_root=self.host_root)

        self.write_raw_icd("aurora_icd.json", "../libvulkan_aurora.so")
        err = io.StringIO()
        with redirect_stderr(err):
            rc = MOD.run_check({}, host_root=self.host_root)
        self.assertEqual(rc, 1)
        self.assertIn("host_icd: error", err.getvalue())

        err = io.StringIO()
        with redirect_stderr(err):
            _, info = MOD.prepare_launch_env(self.fex_cmd(), self.base_env(), host_root=self.host_root)
        self.assertFalse(info["active"])
        self.assertEqual(info["reason"], "invalid-host-icd")

    def test_missing_bare_soname_fails_closed(self):
        self.write_raw_icd("aurora_icd.json", "libvulkan_aurora.so")
        # Non-aarch64 multiarch dirs and directories matching the soname must not be accepted.
        self.install_host_lib("/usr/lib/x86_64-linux-gnu/libvulkan_aurora.so")
        (self.host_root / "usr/lib/aarch64-linux-gnu/libvulkan_aurora.so").mkdir(parents=True)

        self.assertIsNone(MOD.load_host_icd({}, host_root=self.host_root))

        err = io.StringIO()
        with redirect_stderr(err):
            rc = MOD.run_check({}, host_root=self.host_root)
        self.assertEqual(rc, 1)
        self.assertIn("host_icd: missing", err.getvalue())

        err = io.StringIO()
        with redirect_stderr(err):
            _, info = MOD.prepare_launch_env(self.fex_cmd(), self.base_env(), host_root=self.host_root)
        self.assertFalse(info["active"])
        self.assertEqual(info["reason"], "no-host-icd")

        # Stale aurora_icd.json with missing soname still falls back to a valid asahi_icd.json.
        asahi_icd = self.write_raw_icd("asahi_icd.json", "libvulkan_asahi.so")
        asahi_lib = self.install_host_lib("/usr/lib/aarch64-linux-gnu/libvulkan_asahi.so")
        icd_path, lib_path, _ = MOD.load_host_icd({}, host_root=self.host_root)
        self.assertEqual(icd_path, asahi_icd)
        self.assertEqual(lib_path, asahi_lib)

    def test_derives_manifests_outside_fex_dir_and_enables_thunks(self):
        self.install_host_icd("asahi")
        self.install_fex_thunks()
        orig_bytes = (self.fex_dir / "emulator.json").read_bytes()

        env = self.base_env(
            VK_INSTANCE_LAYERS="VK_LAYER_VALVE_rpo:VK_LAYER_USER_custom:VK_LAYER_VALVE_fdm_injection",
            ENABLE_VK_LAYER_VALVE_steam_fossilize_1="1",
            STEAM_COMPAT_FEX_CONFIG="TSOEnabled:1",
        )
        new_env, info = MOD.prepare_launch_env(self.fex_cmd(), env, host_root=self.host_root)

        self.assertTrue(info["active"])
        self.assertTrue(info["thunks_enabled"])
        # Valve's FEX-Emu directory is never modified.
        self.assertEqual((self.fex_dir / "emulator.json").read_bytes(), orig_bytes)
        self.assertEqual(sorted(p.name for p in self.fex_dir.iterdir()), ["emulator.json", "fex-compat-tool", "usr"])

        # Generated manifests live in private state dir with 0600 permissions.
        slr_icd = Path(info["slr_icd"])
        emu_json = Path(info["emulator_manifest"])
        self.assertEqual(slr_icd.parent, self.state_dir)
        self.assertEqual(emu_json.parent, self.state_dir)
        self.assertEqual(stat.S_IMODE(slr_icd.stat().st_mode), 0o600)
        self.assertEqual(stat.S_IMODE(emu_json.stat().st_mode), 0o600)

        emu = json.loads(emu_json.read_text())["emulator_v0"]
        self.assertEqual(emu["argv"], str(self.fex_dir / "usr/bin/FEX"))
        self.assertEqual(emu["container_argv"], str(self.fex_dir / "usr/bin/FEX"))
        self.assertEqual(emu["main_argv"], str(self.fex_dir / "FEXCompatTool"))
        self.assertEqual(emu["server_argv"], str(self.fex_dir / "usr/bin/FEXServerManager"))
        self.assertEqual(emu["container_environment"]["FEX_ROOTFS"], "")
        vk_list = emu["container_environment"]["VK_DRIVER_FILES"].split(":")
        self.assertEqual(vk_list[0], str(slr_icd))
        for guest_icd in MOD.SLR_GUEST_ICDS:
            self.assertIn(guest_icd, vk_list)
        self.assertEqual(
            emu["container_environment"]["VK_ICD_FILENAMES"],
            emu["container_environment"]["VK_DRIVER_FILES"],
        )

        self.assertEqual(new_env["PRESSURE_VESSEL_EMULATOR"], str(emu_json))
        self.assertIn(str(self.state_dir), new_env["PRESSURE_VESSEL_FILESYSTEMS_RO"].split(":"))
        self.assertEqual(new_env["STEAM_COMPAT_FEX_CONFIG"], "TSOEnabled:1,ThunksDB_Vulkan:1")
        self.assertEqual(new_env["FEX_PROFILESTATS"], "0")
        self.assertEqual(new_env["FEX_DISABLETELEMETRY"], "1")
        self.assertEqual(new_env["PRESSURE_VESSEL_GENERATE_LOCALES"], "0")
        self.assertEqual(new_env["PROTON_USE_XALIA"], "0")
        self.assertEqual(new_env["PROTON_ENABLE_NVAPI"], "0")
        self.assertEqual(new_env["DOTNET_EnableWriteXorExecute"], "0")
        self.assertEqual(new_env["MESA_VK_WSI_PRESENT_MODE"], "mailbox")
        self.assertEqual(new_env["VKD3D_CONFIG"], "force_host_cached")
        self.assertEqual(new_env["VK_INSTANCE_LAYERS"], "VK_LAYER_USER_custom")
        self.assertEqual(new_env["ENABLE_VK_LAYER_VALVE_steam_fossilize_1"], "0")

    def test_launch_perf_defaults_preserve_caller_overrides(self):
        self.install_host_icd("aurora")
        self.install_fex_thunks()
        env = self.base_env(
            FEX_DISABLETELEMETRY="0",
            PRESSURE_VESSEL_GENERATE_LOCALES="1",
            PROTON_USE_XALIA="1",
            PROTON_ENABLE_NVAPI="1",
            DOTNET_EnableWriteXorExecute="1",
            MESA_VK_WSI_PRESENT_MODE="fifo",
            VKD3D_CONFIG="dxr",
        )
        new_env, _ = MOD.prepare_launch_env(self.fex_cmd(), env, host_root=self.host_root)
        self.assertEqual(new_env["FEX_DISABLETELEMETRY"], "0")
        self.assertEqual(new_env["PRESSURE_VESSEL_GENERATE_LOCALES"], "1")
        self.assertEqual(new_env["PROTON_USE_XALIA"], "1")
        self.assertEqual(new_env["PROTON_ENABLE_NVAPI"], "1")
        self.assertEqual(new_env["DOTNET_EnableWriteXorExecute"], "1")
        self.assertEqual(new_env["MESA_VK_WSI_PRESENT_MODE"], "fifo")
        self.assertEqual(new_env["VKD3D_CONFIG"], "dxr,force_host_cached")

        empty_wx, _ = MOD.prepare_launch_env(
            self.fex_cmd(), self.base_env(DOTNET_EnableWriteXorExecute=""), host_root=self.host_root
        )
        self.assertEqual(empty_wx["DOTNET_EnableWriteXorExecute"], "")

        # Opt-outs for VKD3D_CONFIG force_host_cached.
        for opt_env, expected in (
            (self.base_env(VKD3D_CONFIG=""), ""),
            (self.base_env(VKD3D_CONFIG="force_host_cached,dxr"), "force_host_cached,dxr"),
            (self.base_env(VKD3D_CONFIG="no_force_host_cached"), "no_force_host_cached"),
            (self.base_env(AURORA_VKD3D_FORCE_HOST_CACHED="0"), None),
        ):
            res, _ = MOD.prepare_launch_env(self.fex_cmd(), opt_env, host_root=self.host_root)
            self.assertEqual(res.get("VKD3D_CONFIG"), expected)

    def test_no_thunks_keeps_layers_and_does_not_enable_thunks(self):
        self.install_host_icd("aurora")
        self.install_fex_thunks()
        env = self.base_env(
            VK_INSTANCE_LAYERS="VK_LAYER_VALVE_rpo",
            ENABLE_VK_LAYER_VALVE_steam_fossilize_1="1",
            FEX_PROFILESTATS="1",
        )
        new_env, info = MOD.prepare_launch_env(
            self.fex_cmd(), env, force_no_thunks=True, host_root=self.host_root
        )
        self.assertTrue(info["active"])
        self.assertFalse(info["thunks_enabled"])
        self.assertNotIn("STEAM_COMPAT_FEX_CONFIG", new_env)
        self.assertEqual(new_env["VK_INSTANCE_LAYERS"], "VK_LAYER_VALVE_rpo")
        self.assertEqual(new_env["ENABLE_VK_LAYER_VALVE_steam_fossilize_1"], "1")
        self.assertEqual(new_env["FEX_PROFILESTATS"], "1")

    def test_respects_explicit_thunks_off_and_keep_layers_override(self):
        self.install_host_icd("aurora")
        self.install_fex_thunks()
        env_off = self.base_env(STEAM_COMPAT_FEX_CONFIG="ThunksDB_Vulkan:0")
        new_off, info_off = MOD.prepare_launch_env(self.fex_cmd(), env_off, host_root=self.host_root)
        self.assertFalse(info_off["thunks_enabled"])
        self.assertEqual(new_off["STEAM_COMPAT_FEX_CONFIG"], "ThunksDB_Vulkan:0")

        env_keep = self.base_env(
            AURORA_FEX_VK_KEEP_VALVE_LAYERS="1",
            VK_INSTANCE_LAYERS="VK_LAYER_VALVE_rpo",
            ENABLE_VK_LAYER_VALVE_steam_fossilize_1="1",
        )
        new_keep, info_keep = MOD.prepare_launch_env(self.fex_cmd(), env_keep, host_root=self.host_root)
        self.assertTrue(info_keep["thunks_enabled"])
        self.assertEqual(new_keep["VK_INSTANCE_LAYERS"], "VK_LAYER_VALVE_rpo")
        self.assertEqual(new_keep["ENABLE_VK_LAYER_VALVE_steam_fossilize_1"], "1")

    def test_missing_fex_thunk_libs_leaves_thunks_off(self):
        self.install_host_icd("aurora")
        err = io.StringIO()
        with redirect_stderr(err):
            new_env, info = MOD.prepare_launch_env(self.fex_cmd(), self.base_env(), host_root=self.host_root)
        self.assertTrue(info["active"])
        self.assertFalse(info["thunks_available"])
        self.assertFalse(info["thunks_enabled"])
        self.assertNotIn("STEAM_COMPAT_FEX_CONFIG", new_env)
        self.assertIn("thunk libraries missing", err.getvalue())

    def test_non_fex_command_passes_through_unchanged(self):
        self.install_host_icd("aurora")
        self.install_fex_thunks()
        env = self.base_env(PROTON_USE_ARM64="1", STEAM_COMPAT_TOOL_PATHS="/opt/Aurora-Proton",
                            ENABLE_VK_LAYER_VALVE_steam_fossilize_1="1",
                            STEAM_COMPAT_SHADER_PATH="/library with spaces/shadercache/42",
                            MESA_DISK_CACHE_READ_ONLY_FOZ_DBS="steam_cache", MESA_SHADER_CACHE_DIR="/cache")
        new_env, info = MOD.prepare_launch_env(
            ["/usr/bin/aurora-proton", "waitforexitandrun", "game.exe"],
            env,
            host_root=self.host_root,
        )
        self.assertFalse(info["active"])
        self.assertEqual(info["reason"], "no-fex-tool")
        self.assertEqual(new_env, env)

    def test_missing_host_icd_passes_through_with_warning(self):
        self.install_fex_thunks()
        env = self.base_env()
        err = io.StringIO()
        with redirect_stderr(err):
            new_env, info = MOD.prepare_launch_env(self.fex_cmd(), env, host_root=self.host_root)
        self.assertFalse(info["active"])
        self.assertEqual(info["reason"], "no-host-icd")
        self.assertEqual(new_env, env)
        self.assertIn("host Borealis Vulkan ICD not found", err.getvalue())

    def test_aurora_provider_selected_when_unset(self):
        self.install_host_icd("aurora")
        self.install_fex_thunks()
        provider_dir = self.root / "aurora-fex-mesa"
        provider_dir.mkdir()
        (provider_dir / ".aurora-mesa-commit").write_text("deadbeef\n")

        env = self.base_env(AURORA_FEX_GRAPHICS_PROVIDER_DIR=str(provider_dir))
        new_env, _ = MOD.prepare_launch_env(self.fex_cmd(), env, host_root=self.host_root)
        self.assertEqual(new_env["PRESSURE_VESSEL_GRAPHICS_PROVIDER"], str(provider_dir))

        (provider_dir / "graphics_provider.json").write_text("{}\n")
        new_env2, _ = MOD.prepare_launch_env(self.fex_cmd(), env, host_root=self.host_root)
        self.assertEqual(new_env2["STEAM_COMPAT_GRAPHICS_PROVIDER"], str(provider_dir / "graphics_provider.json"))
        self.assertNotIn("PRESSURE_VESSEL_GRAPHICS_PROVIDER", new_env2)

    def test_list_argv_and_existing_vk_entries_are_preserved(self):
        src = {
            "emulator_v0": {
                "argv": ["./usr/bin/FEX", "--flag"],
                "container_argv": ["/abs/FEX"],
                "container_environment": {
                    "FEX_ROOTFS": "",
                    "VK_DRIVER_FILES": "/custom/extra.json",
                },
            }
        }
        derived = MOD.build_emulator_manifest(src, Path("/opt/fex"), Path("/state/slr.json"))
        emu = derived["emulator_v0"]
        self.assertEqual(emu["argv"], ["/opt/fex/usr/bin/FEX", "--flag"])
        self.assertEqual(emu["container_argv"], ["/abs/FEX"])
        vk = emu["container_environment"]["VK_DRIVER_FILES"].split(":")
        self.assertEqual(vk[0], "/state/slr.json")
        self.assertEqual(vk[-1], "/custom/extra.json")

    def test_refuses_symlink_state_target(self):
        self.state_dir.mkdir(mode=0o700)
        victim = self.root / "victim.json"
        victim.write_text("keep\n")
        target = self.state_dir / "borealis_icd.aarch64.slr.json"
        target.symlink_to(victim)
        with self.assertRaisesRegex(ValueError, "symlink"):
            MOD.write_json_atomic(target, {"hello": "world"})
        self.assertEqual(victim.read_text(), "keep\n")

    def test_cli_check_and_exec_end_to_end(self):
        icd = self.install_host_icd("aurora")
        self.install_fex_thunks()
        report = self.root / "report.json"
        fake_tool = self.fex_dir / "fex-compat-tool"
        fake_tool.write_text(
            "#!/usr/bin/env python3\n"
            "import json, os, sys\n"
            f"open({str(report)!r}, 'w').write(json.dumps({{'argv': sys.argv[1:], 'env': dict(os.environ)}}))\n"
        )
        fake_tool.chmod(0o755)

        out = io.StringIO()
        with redirect_stdout(out):
            rc = MOD.run_check(
                {"AURORA_FEX_VK_HOST_ICD": str(icd), "STEAM_COMPAT_TOOL_PATHS": str(self.fex_dir)},
                host_root=self.host_root,
            )
        self.assertEqual(rc, 0)
        self.assertIn("vulkan_thunks: available", out.getvalue())

        # Subprocess exec test against host_root-free override using real path.
        real_icd = self.root / "real_aurora_icd.json"
        real_lib = Path("/usr/lib64/libvulkan_asahi.so")
        if not real_lib.exists():
            real_lib = Path("/usr/lib64/libvulkan_aurora.so")
        if real_lib.exists():
            real_icd.write_text(
                json.dumps(
                    {
                        "file_format_version": "1.0.1",
                        "ICD": {"api_version": "1.4.363", "library_arch": "64", "library_path": str(real_lib)},
                    }
                )
            )
            sub_env = {
                "PATH": os.environ["PATH"],
                "AURORA_FEX_VK_HOST_ICD": str(real_icd),
                "AURORA_FEX_VK_STATE_DIR": str(self.state_dir),
                "VK_INSTANCE_LAYERS": "VK_LAYER_VALVE_rpo",
            }
            proc = subprocess.run(
                [str(TOOL), str(fake_tool), "waitforexitandrun", "--", "game"],
                env=sub_env,
                capture_output=True,
                text=True,
                timeout=15,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)
            recorded = json.loads(report.read_text())
            self.assertEqual(recorded["argv"], ["waitforexitandrun", "--", "game"])
            self.assertEqual(recorded["env"]["STEAM_COMPAT_FEX_CONFIG"], "ThunksDB_Vulkan:1")
            self.assertEqual(recorded["env"]["FEX_PROFILESTATS"], "0")
            self.assertEqual(recorded["env"]["VK_INSTANCE_LAYERS"], "")
            self.assertEqual(recorded["env"]["ENABLE_VK_LAYER_VALVE_steam_fossilize_1"], "0")
            self.assertTrue(Path(recorded["env"]["PRESSURE_VESSEL_EMULATOR"]).is_file())


class InstallScriptSkipTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.steam_root = self.root / "steam"
        self.compat_data = self.root / "compatdata/999999"
        self.install_dir = self.root / "game"
        (self.steam_root / "legacycompat").mkdir(parents=True)
        (self.compat_data / "pfx").mkdir(parents=True)
        self.install_dir.mkdir(parents=True)
        self.vdf_rel = "legacycompat\\evaluatorscript_999999.vdf"
        self.vdf_path = self.steam_root / "legacycompat/evaluatorscript_999999.vdf"
        self.reg_path = self.compat_data / "pfx/system.reg"
        self.env = {
            "STEAM_COMPAT_DATA_PATH": str(self.compat_data),
            "STEAM_COMPAT_CLIENT_INSTALL_PATH": str(self.steam_root),
        }
        self.cmd = [
            "/opt/fex/fex-compat-tool",
            "run",
            "--",
            "/opt/proton/proton",
            "run",
            "Z:\\steam\\legacycompat\\iscriptevaluator.exe",
            self.vdf_rel,
        ]

    def write_vdf(self, text):
        self.vdf_path.write_text(text)

    def write_reg(self, text):
        self.reg_path.write_text(text)

    def sample_vdf(self, *, mode="1", extra_sections="", steps=None):
        if steps is None:
            steps = (
                '                "VCRedist"\n'
                '                {\n'
                '                    "process 1" "%INSTALLDIR%\\\\redist\\\\vc_redist.x64.exe"\n'
                '                    "hasrunkey" "HKEY_LOCAL_MACHINE\\\\Software\\\\Valve\\\\Steam\\\\Apps\\\\999999"\n'
                '                }\n'
            )
        install_str = str(self.install_dir).replace("\\", "\\\\")
        return (
            '"evaluatorscript"\n'
            '{\n'
            '    "0"\n'
            '    {\n'
            f'        "mode" "{mode}"\n'
            f'        "install_path" "{install_str}"\n'
            '        "compat_installscript"\n'
            '        {\n'
            '            "run process"\n'
            '            {\n'
            f'{steps}'
            '            }\n'
            '            "run process on uninstall"\n'
            '            {\n'
            '                "Cleanup"\n'
            '                {\n'
            '                    "process 1" "%INSTALLDIR%\\\\cleanup.exe"\n'
            '                }\n'
            '            }\n'
            f'{extra_sections}'
            '        }\n'
            '    }\n'
            '}\n'
        )

    def test_satisfied_script_skips(self):
        self.write_vdf(self.sample_vdf())
        self.write_reg(
            'WINE REGISTRY Version 2\n'
            '[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999] 1700000000\n'
            '#time=1da000000000000\n'
            '"VCRedist"=dword:00000001\n'
        )
        self.assertTrue(MOD.can_skip_install_script(self.cmd, self.env))

    def test_wow6432node_registry_match_skips(self):
        self.write_vdf(self.sample_vdf())
        self.write_reg(
            '[Software\\\\Wow6432Node\\\\Valve\\\\Steam\\\\Apps\\\\999999] 1700000000\n'
            '"vcredist"=dword:00000001\n'
        )
        self.assertTrue(MOD.can_skip_install_script(self.cmd, self.env))

    def test_missing_hasrunkey_with_existing_binary_fails_closed(self):
        binary = self.install_dir / "redist/vc_redist.x64.exe"
        binary.parent.mkdir(parents=True)
        binary.write_bytes(b"MZ")
        self.write_vdf(self.sample_vdf())
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n')
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

    def test_case_mismatched_existing_binary_fails_closed(self):
        binary = self.install_dir / "redist/vc_redist.x64.exe"
        binary.parent.mkdir(parents=True)
        binary.write_bytes(b"MZ")
        step = (
            '                "VCRedist"\n'
            '                {\n'
            '                    "process 1" "%INSTALLDIR%\\\\Redist\\\\VC_Redist.X64.EXE"\n'
            '                    "hasrunkey" "HKEY_LOCAL_MACHINE\\\\Software\\\\Valve\\\\Steam\\\\Apps\\\\999999"\n'
            '                }\n'
        )
        self.write_vdf(self.sample_vdf(steps=step))
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n')
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

    def test_minimumhasrunkeyversion_enforced(self):
        binary = self.install_dir / "redist/vc_redist.x64.exe"
        binary.parent.mkdir(parents=True)
        binary.write_bytes(b"MZ")
        step = (
            '                "VCRedist"\n'
            '                {\n'
            '                    "process 1" "%INSTALLDIR%\\\\redist\\\\vc_redist.x64.exe"\n'
            '                    "hasrunkey" "HKEY_LOCAL_MACHINE\\\\Software\\\\Valve\\\\Steam\\\\Apps\\\\999999"\n'
            '                    "MinimumHasRunKeyVersion" "2"\n'
            '                }\n'
        )
        self.write_vdf(self.sample_vdf(steps=step))
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n"VCRedist"=dword:00000001\n')
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n"VCRedist"=dword:00000002\n')
        self.assertTrue(MOD.can_skip_install_script(self.cmd, self.env))

        bad_ver_step = step.replace('"2"', '"abc"')
        self.write_vdf(self.sample_vdf(steps=bad_ver_step))
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

    def test_extra_process_2_key_fails_closed_when_hasrunkey_unsatisfied(self):
        step = (
            '                "MultiStep"\n'
            '                {\n'
            '                    "process 1" "%INSTALLDIR%\\\\redist\\\\missing1.exe"\n'
            '                    "process 2" "%INSTALLDIR%\\\\redist\\\\missing2.exe"\n'
            '                    "hasrunkey" "HKEY_LOCAL_MACHINE\\\\Software\\\\Valve\\\\Steam\\\\Apps\\\\999999"\n'
            '                }\n'
        )
        self.write_vdf(self.sample_vdf(steps=step))
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n')
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

    def test_hasrunkey_zero_with_existing_binary_fails_closed(self):
        binary = self.install_dir / "redist/vc_redist.x64.exe"
        binary.parent.mkdir(parents=True)
        binary.write_bytes(b"MZ")
        self.write_vdf(self.sample_vdf())
        self.write_reg(
            '[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n'
            '"VCRedist"=dword:00000000\n'
        )
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

    def test_missing_hasrunkey_with_absent_binary_skips(self):
        self.write_vdf(self.sample_vdf())
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n')
        self.assertTrue(MOD.can_skip_install_script(self.cmd, self.env))

    def test_missing_install_dir_fails_closed_when_hasrunkey_missing(self):
        self.install_dir.rmdir()
        self.write_vdf(self.sample_vdf())
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n')
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

    def test_uninstall_and_non_install_modes_fail_closed(self):
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n"VCRedist"=dword:00000001\n')
        for mode in ("0", "2", "uninstall", ""):
            with self.subTest(mode=mode):
                self.write_vdf(self.sample_vdf(mode=mode))
                self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

    def test_unknown_section_and_empty_or_missing_run_process_fail_closed(self):
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n"VCRedist"=dword:00000001\n')
        self.write_vdf(self.sample_vdf(extra_sections='            "registry" { "k" "v" }\n'))
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

        self.write_vdf(self.sample_vdf(steps=""))
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

        no_proc1 = '                "Step" { "hasrunkey" "HKLM\\\\Software\\\\Valve\\\\Steam\\\\Apps\\\\999999" }\n'
        self.write_vdf(self.sample_vdf(steps=no_proc1))
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n')
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

    def test_malformed_vdf_and_unsafe_paths_fail_closed(self):
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n')
        for bad_vdf in (
            '"evaluatorscript" { "0" { "mode" "1" ',
            '"evaluatorscript" { "0" { } } }',
            '"evaluatorscript" { unquoted "1" }',
            '"evaluatorscript" { "0" { "mode" "1" "mode" "1" } }',
            "",
        ):
            with self.subTest(bad_vdf=bad_vdf[:24]):
                self.write_vdf(bad_vdf)
                self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

        for unsafe_proc in (
            "..\\outside.exe",
            "C:\\Windows\\setup.exe",
            "%WINDIR%\\setup.exe",
            "msiexec.exe",
            "cmd.exe",
            "regsvr32.exe",
            "redist\\setup.exe",
            '\\"%INSTALLDIR%\\\\redist\\\\setup.exe\\"',
        ):
            with self.subTest(unsafe_proc=unsafe_proc):
                step = f'                "Bad" {{ "process 1" "{unsafe_proc}" }}\n'
                self.write_vdf(self.sample_vdf(steps=step))
                self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

    def test_quoted_and_extensionless_installdir_paths_fail_closed(self):
        binary = self.install_dir / "redist/setup.exe"
        binary.parent.mkdir(parents=True)
        binary.write_bytes(b"MZ")
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n')
        for proc1 in (
            '\\"%INSTALLDIR%\\\\redist\\\\setup.exe\\"',
            "%INSTALLDIR%\\\\redist\\\\setup",
            "%INSTALLDIR%\\\\redist\\\\missing_no_ext",
            "%INSTALLDIR%\\\\redist\\\\setup.",
        ):
            with self.subTest(proc1=proc1):
                step = (
                    '                "Step"\n'
                    '                {\n'
                    f'                    "process 1" "{proc1}"\n'
                    '                    "hasrunkey" "HKEY_LOCAL_MACHINE\\\\Software\\\\Valve\\\\Steam\\\\Apps\\\\999999"\n'
                    '                }\n'
                )
                self.write_vdf(self.sample_vdf(steps=step))
                self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

    def test_deeply_nested_vdf_fails_closed_without_recursion_crash(self):
        depth = sys.getrecursionlimit() + 200
        deep_vdf = ('"a" { ' * depth) + ('} ' * depth)
        self.write_vdf(deep_vdf)
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n')
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

    def test_symlinked_vdf_or_system_reg_fails_closed(self):
        real_vdf = self.root / "real.vdf"
        real_vdf.write_text(self.sample_vdf())
        self.vdf_path.symlink_to(real_vdf)
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n"VCRedist"=dword:00000001\n')
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

        self.vdf_path.unlink()
        self.write_vdf(self.sample_vdf())
        real_reg = self.root / "real.reg"
        real_reg.write_text(self.reg_path.read_text())
        self.reg_path.unlink()
        self.reg_path.symlink_to(real_reg)
        self.assertFalse(MOD.can_skip_install_script(self.cmd, self.env))

    def test_opt_out_env_disables_skip(self):
        self.write_vdf(self.sample_vdf())
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n"VCRedist"=dword:00000001\n')
        for var in ("AURORA_SKIP_SATISFIED_INSTALLSCRIPT", "FEX_SKIP_SATISFIED_INSTALLSCRIPT"):
            with self.subTest(var=var):
                env = dict(self.env, **{var: "0"})
                self.assertFalse(MOD.can_skip_install_script(self.cmd, env))

    def test_cli_skips_satisfied_installscript_without_exec(self):
        self.write_vdf(self.sample_vdf())
        self.write_reg('[Software\\\\Valve\\\\Steam\\\\Apps\\\\999999]\n"VCRedist"=dword:00000001\n')
        marker = self.root / "should_not_run"
        fake_cmd = self.root / "fake-launcher"
        fake_cmd.write_text(f"#!/bin/sh\necho ran > {marker}\nexit 99\n")
        fake_cmd.chmod(0o755)
        proc = subprocess.run(
            [str(TOOL), str(fake_cmd), "run", "--", "iscriptevaluator.exe", self.vdf_rel],
            env=dict(self.env, PATH=os.environ["PATH"]),
            capture_output=True,
            text=True,
            timeout=15,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertFalse(marker.exists())


if __name__ == "__main__":
    unittest.main()
