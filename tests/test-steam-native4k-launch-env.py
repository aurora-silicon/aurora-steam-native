# SPDX-License-Identifier: MIT
"""The launch loop's process contract: open-file limit, FEX graphics provider, the exported
userpages launcher and the host libpng preload."""
import json
import os
from pathlib import Path
import resource
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

LOOP = Path(__file__).parents[1] / "libexec/steam-native4k-launch-loop.sh"


class LaunchEnvironment(unittest.TestCase):
    def run_loop(self, provider_exists=True, caller_provider=None, soft_nofile=None, launcher_from_path=False,
                 libpng=None, caller_preload=None, beta=None, extra_args=(), sdk=(),
                 fex_profilestats=None, extra_env=None, expect_rc=0, bridge=(), runtime_files=(),
                 ldconfig_output=None):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            steam = root / "steam/steamrtarm64/steam"
            steam.parent.mkdir(parents=True)
            for name in runtime_files:
                (steam.parent / name).touch(mode=0o755)
            loop = LOOP
            if bridge:
                loop = root / LOOP.name
                shutil.copy2(LOOP, loop)
                (steam.parent / "streaming_client").touch(mode=0o755)
                for lib in bridge:
                    target = root / lib
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.touch()
            report = root / "report"
            # Stands in for the client: record the preload and args it starts with, its library path, and
            # the environment of a host program it starts with the same assignments as the real client.
            steam.write_text("""#!/bin/sh
exec >> "$REPORT"
echo "preload=${LD_PRELOAD-<unset>}"
echo "args=$*"
echo "client_libs=$LD_LIBRARY_PATH"
echo "appindicator_dir=${AURORA_STEAM_APPINDICATOR_DIR-<unset>}"
LD_LIBRARY_PATH="${SYSTEM_LD_LIBRARY_PATH-${LD_LIBRARY_PATH}}" PATH="${SYSTEM_PATH-${PATH}}" \\
    /bin/sh -c 'echo "host_libs=$LD_LIBRARY_PATH"; echo "host_path=$PATH"'
echo "system_path=${SYSTEM_PATH-<unset>}"
""")
            steam.chmod(0o755)
            for runtime in ("ubuntu12_32", "ubuntu12_64"):
                (root / "steam" / runtime).mkdir()
            for bits in sdk:
                library = root / f"steam/linux{bits}/steamclient.so"
                library.parent.mkdir()
                library.write_bytes(b"fake")
            # Stands in for userpages: record what the loop exported, then run the restart
            # loop it was given (without the page-size argument), as userpages does.
            launcher = root / "userpages"
            launcher.write_text("#!/bin/bash\n{ echo \"nofile=$(ulimit -Sn) $(ulimit -Hn)\";"
                                " echo \"provider=${STEAM_COMPAT_GRAPHICS_PROVIDER-<unset>}\";"
                                " echo \"proton_wayland=${PROTON_ENABLE_WAYLAND-<unset>}\";"
                                " echo \"pv_provider=${PRESSURE_VESSEL_GRAPHICS_PROVIDER-<unset>}\";"
                                " echo \"fex_profilestats=${FEX_PROFILESTATS-<unset>}\";"
                                " echo \"fex_disabletelemetry=${FEX_DISABLETELEMETRY-<unset>}\";"
                                " echo \"pv_locales=${PRESSURE_VESSEL_GENERATE_LOCALES-<unset>}\";"
                                " echo \"proton_xalia=${PROTON_USE_XALIA-<unset>}\";"
                                " echo \"proton_nvapi=${PROTON_ENABLE_NVAPI-<unset>}\";"
                                " echo \"vkd3d_config=${VKD3D_CONFIG-<unset>}\";"
                                " echo \"launcher=${AURORA_USERPAGES_LAUNCHER-<unset>}\";"
                                " echo \"umask=$(umask)\";"
                                " echo \"launcher_preload=${LD_PRELOAD-<unset>}\"; } > \"$REPORT\"\n"
                                "shift\nexec \"$@\"\n")
            launcher.chmod(0o755)
            # The loop checks that the client is an AArch64 ELF with python3; the stand-in
            # client is a script, so a python3 on PATH records its preload and accepts it.
            tools = root / "tools"; tools.mkdir()
            (tools / "python3").write_text("#!/bin/sh\n"
                                           f'if [ "$1" != -c ]; then exec "{sys.executable}" "$@"; fi\n'
                                           "echo \"check_preload=${LD_PRELOAD-<unset>}\" >> \"$REPORT\"\n")
            (tools / "python3").chmod(0o755)
            # The stand-in userpages does not change the page size, so on a 16 KiB host the
            # loop's 4K check would fail: report 4096, as it reads under the real `userpages 4k`.
            getconf = shutil.which("getconf") or "/usr/bin/getconf"
            (tools / "getconf").write_text("#!/bin/sh\ncase \"$1\" in PAGE_SIZE|PAGESIZE) echo 4096;;"
                                           f" *) exec {getconf} \"$@\";; esac\n")
            (tools / "getconf").chmod(0o755)
            if ldconfig_output is not None:
                (tools / "ldconfig").write_text(f"#!/bin/sh\nprintf '%s\\n' {shlex.quote(ldconfig_output)}\n")
                (tools / "ldconfig").chmod(0o755)
            provider = root / "aurora-fex-mesa/graphics_provider.json"
            if provider_exists:
                provider.parent.mkdir()
                provider.write_text("{}\n")
            env = {"PATH": str(tools) + os.pathsep + os.environ["PATH"], "HOME": str(root), "REPORT": str(report),
                   "AURORA_STEAM_ROOT": str(root / "steam"), "AURORA_USERPAGES_LAUNCHER": str(launcher),
                   "AURORA_FEX_GRAPHICS_PROVIDER": str(provider),
                   "AURORA_STEAM_CONSOLE_LOG": str(root / "console.log")}
            # "fake" stands in for a host libpng; any other value is passed through as given.
            if libpng == "fake":
                libpng = str(root / "libpng16.so.16")
                Path(libpng).write_text("")
            if libpng is not None:
                env["AURORA_STEAM_LIBPNG"] = libpng
            if caller_preload is not None:
                env["LD_PRELOAD"] = caller_preload
            if caller_provider is not None:
                env["STEAM_COMPAT_GRAPHICS_PROVIDER"] = caller_provider
            if beta is not None:
                env["AURORA_STEAM_BETA"] = beta
            if fex_profilestats is not None:
                env["FEX_PROFILESTATS"] = fex_profilestats
            if extra_env:
                env.update(extra_env)
            if launcher_from_path:
                # No caller choice: the loop must find `userpages` on PATH and export it itself.
                bindir = root / "bin"; bindir.mkdir()
                (bindir / "userpages").symlink_to(launcher)
                del env["AURORA_USERPAGES_LAUNCHER"]
                env["PATH"] = str(bindir) + os.pathsep + env["PATH"]
            def limit():
                if soft_nofile is not None:
                    hard = resource.getrlimit(resource.RLIMIT_NOFILE)[1]
                    resource.setrlimit(resource.RLIMIT_NOFILE, (soft_nofile, hard))
            proc = subprocess.run([str(loop), *extra_args], env=env, preexec_fn=limit, timeout=30)
            self.assertEqual(proc.returncode, expect_rc)
            values = dict(line.split("=", 1) for line in report.read_text().splitlines()) if report.exists() else {}
            values["_console_log"] = (root / "console.log").read_text() if (root / "console.log").exists() else ""
            return values, str(provider), str(root / "bin/userpages"), libpng

    def test_installed_aurora_provider_is_exported(self):
        values, provider, _, _ = self.run_loop()
        self.assertEqual(values["provider"], provider)

    def test_caller_choice_of_provider_wins(self):
        values, _, _, _ = self.run_loop(caller_provider="/elsewhere/graphics_provider.json")
        self.assertEqual(values["provider"], "/elsewhere/graphics_provider.json")

    def test_pressure_vessel_provider_prevents_a_second_default(self):
        provider = "/custom graphics"
        values, _, _, _ = self.run_loop(extra_env={"PRESSURE_VESSEL_GRAPHICS_PROVIDER": provider})
        self.assertEqual(values["pv_provider"], provider)
        self.assertEqual(values["provider"], "<unset>")

    def test_absent_provider_leaves_steam_default(self):
        values, _, _, _ = self.run_loop(provider_exists=False)
        self.assertEqual(values["provider"], "<unset>")

    def test_soft_open_file_limit_is_raised_to_the_hard_limit(self):
        hard = resource.getrlimit(resource.RLIMIT_NOFILE)[1]
        if hard != resource.RLIM_INFINITY and hard <= 256:
            self.skipTest("hard open-file limit too low to observe a raise")
        values, _, _, _ = self.run_loop(soft_nofile=256)
        soft, reported_hard = values["nofile"].split()
        self.assertEqual(soft, reported_hard)
        self.assertNotEqual(soft, "256")

    def test_userpages_launcher_is_exported_to_steam_children(self):
        # Proton tools launched by Steam read AURORA_USERPAGES_LAUNCHER from their environment.
        values, _, found, _ = self.run_loop(launcher_from_path=True)
        self.assertEqual(values["launcher"], found)

    def test_complete_remote_play_pair_keeps_libpng_and_caller_preloads(self):
        values, _, _, png = self.run_loop(libpng="fake", caller_preload="/opt/other.so",
                                          bridge=("remote-play.so", "remote-play-va.so"))
        self.assertEqual(values["preload"], f"{png}:/opt/other.so:{Path(png).parent}/remote-play.so")
        self.assertEqual(values["launcher_preload"], "/opt/other.so")
        self.assertEqual(values["check_preload"], "/opt/other.so")

    def test_remote_play_with_libpng_disabled(self):
        values, _, _, _ = self.run_loop(libpng="", bridge=("remote-play.so", "remote-play-va.so"))
        self.assertTrue(values["preload"].endswith("/remote-play.so"))
        self.assertNotIn(":", values["preload"])

    def test_incomplete_remote_play_pair_is_ignored(self):
        values, _, _, _ = self.run_loop(libpng="", bridge=("remote-play.so",))
        self.assertEqual(values["preload"], "<unset>")

    def test_shader_cache_preload_is_last_and_client_only(self):
        values, _, _, png = self.run_loop(
            libpng="fake", caller_preload="/opt/other.so",
            bridge=("remote-play.so", "remote-play-va.so", "steam-shader-cache.so"),
            runtime_files=("fossilize_replay",))
        lib = Path(png).parent
        self.assertEqual(values["preload"], f"{png}:/opt/other.so:{lib}/remote-play.so:{lib}/steam-shader-cache.so")
        self.assertEqual(values["launcher_preload"], "/opt/other.so")
        self.assertEqual(values["check_preload"], "/opt/other.so")

    def test_shader_cache_preload_needs_no_other_bridge(self):
        values, _, _, _ = self.run_loop(libpng="", bridge=("steam-shader-cache.so",),
                                        runtime_files=("fossilize_replay",))
        self.assertTrue(values["preload"].endswith("/steam-shader-cache.so"))
        self.assertNotIn(":", values["preload"])
        for bridge, files in ((("steam-shader-cache.so",), ()), (("remote-play.so",), ("fossilize_replay",))):
            values, _, _, _ = self.run_loop(libpng="", bridge=bridge, runtime_files=files)
            self.assertEqual(values["preload"], "<unset>")

    def test_arm64_fossilize_layer_uses_valve_entry_points_and_switches(self):
        with tempfile.TemporaryDirectory() as data:
            env = {"XDG_DATA_HOME": data}
            layers = Path(data) / "vulkan/implicit_layer.d"
            manifest = layers / "aurora-steamfossilize_arm64.json"
            lib = "libVkLayer_steam_fossilize.so"
            self.run_loop(extra_env=env)
            self.assertFalse(manifest.exists())
            _, provider, _, _ = self.run_loop(extra_env=env, runtime_files=(lib, "steamoverlayvulkanlayer.so"))
            self.assertTrue((layers / "aurora-steamoverlay_arm64.json").is_file())
            obj = json.loads(manifest.read_text())
            self.assertEqual(obj["file_format_version"], "1.0.0")
            layer = obj["layer"]
            self.assertEqual(layer["name"], "VK_LAYER_VALVE_steam_fossilize_arm64")
            self.assertEqual(layer["type"], "GLOBAL")
            self.assertEqual(Path(layer["library_path"]), Path(provider).parents[1] / "steam/steamrtarm64" / lib)
            self.assertEqual(layer["enable_environment"], {"ENABLE_VK_LAYER_VALVE_steam_fossilize_1": "1"})
            self.assertEqual(layer["disable_environment"], {"DISABLE_VK_LAYER_VALVE_steam_fossilize_1": "1"})
            self.assertEqual(layer["functions"], {
                "vkGetInstanceProcAddr": "VK_LAYER_fossilize_GetInstanceProcAddr",
                "vkGetDeviceProcAddr": "VK_LAYER_fossilize_GetDeviceProcAddr",
            })
            vendor = layers / "steamfossilize_arm64.json"
            vendor.write_text("preserve")
            self.run_loop(extra_env=env, runtime_files=(lib,))
            self.assertEqual(vendor.read_text(), "preserve")
            self.assertFalse(manifest.exists())

    def test_fossilize_layer_works_alone_and_tracks_client_changes(self):
        with tempfile.TemporaryDirectory() as data:
            env = {"XDG_DATA_HOME": data}
            manifest = Path(data) / "vulkan/implicit_layer.d/aurora-steamfossilize_arm64.json"
            for _ in range(2):
                _, provider, _, _ = self.run_loop(extra_env=env, runtime_files=("libVkLayer_steam_fossilize.so",))
                path = json.loads(manifest.read_text())["layer"]["library_path"]
                self.assertEqual(Path(path).parents[2], Path(provider).parents[1])
            self.run_loop(extra_env=env)
            self.assertFalse(manifest.exists())

    def test_host_libpng_is_preloaded(self):
        # The client's exported private libpng must not mix with the host copy SDL3_image loads.
        values, _, _, libpng = self.run_loop(libpng="fake")
        self.assertEqual(values["preload"], libpng)

    def test_libpng_preload_is_given_to_the_client_alone(self):
        # The launcher and the checks before the client run without it.
        values, _, _, _ = self.run_loop(libpng="fake")
        self.assertEqual(values["launcher_preload"], "<unset>")
        self.assertEqual(values["check_preload"], "<unset>")

    def test_libpng_preload_keeps_the_callers_preload(self):
        values, _, _, libpng = self.run_loop(libpng="fake", caller_preload="/opt/other.so")
        self.assertEqual(values["preload"], libpng + ":/opt/other.so")

    def test_empty_libpng_choice_turns_the_preload_off(self):
        values, _, _, _ = self.run_loop(libpng="")
        self.assertEqual(values["preload"], "<unset>")

    def test_missing_libpng_leaves_preload_alone(self):
        values, _, _, _ = self.run_loop(libpng="/nonexistent/libpng16.so.16", caller_preload="/opt/other.so")
        self.assertEqual(values["preload"], "/opt/other.so")

    def test_host_programs_do_not_get_the_client_libraries(self):
        values, provider, _, _ = self.run_loop()
        runtime = Path(provider).parents[1] / "steam/steamrtarm64"
        self.assertEqual(values["client_libs"], f"{runtime}:{runtime}/libs")
        self.assertEqual(values["host_libs"], "")
        self.assertEqual(values["system_path"], values["host_path"])

    def test_host_programs_keep_the_callers_library_path(self):
        # Inherited SYSTEM_ values describe the session of an outer client, not this one.
        values, provider, _, _ = self.run_loop(extra_env={
            "LD_LIBRARY_PATH": "/opt/a b:/opt/c", "SYSTEM_LD_LIBRARY_PATH": "/stale", "SYSTEM_PATH": "/stale"})
        runtime = Path(provider).parents[1] / "steam/steamrtarm64"
        self.assertEqual(values["client_libs"], f"{runtime}:{runtime}/libs:/opt/a b:/opt/c")
        self.assertEqual(values["host_libs"], "/opt/a b:/opt/c")
        self.assertNotIn("/stale", values["system_path"])

    def test_appindicator_shim_appended_when_host_lacks_libappindicator(self):
        values, provider, _, _ = self.run_loop(
            bridge=("appindicator/libappindicator.so.1",),
            extra_env={"LD_LIBRARY_PATH": "/opt/custom", "AURORA_STEAM_HOST_APPINDICATOR": ""})
        root = Path(provider).parents[1]
        runtime = root / "steam/steamrtarm64"
        shim_dir = root / "appindicator"
        self.assertEqual(values["client_libs"], f"{runtime}:{runtime}/libs:/opt/custom:{shim_dir}")
        self.assertEqual(values["host_libs"], "/opt/custom")
        self.assertNotIn("appindicator", values["host_libs"])
        self.assertEqual(values["appindicator_dir"], "<unset>")

    def test_appindicator_shim_omitted_when_host_has_native_libappindicator(self):
        with tempfile.TemporaryDirectory() as hostdir:
            native = Path(hostdir) / "libappindicator.so.1"
            native.write_bytes(b"")
            values, provider, _, _ = self.run_loop(
                bridge=("appindicator/libappindicator.so.1",),
                extra_env={"AURORA_STEAM_HOST_APPINDICATOR": str(native)})
        runtime = Path(provider).parents[1] / "steam/steamrtarm64"
        self.assertEqual(values["client_libs"], f"{runtime}:{runtime}/libs")
        self.assertEqual(values["host_libs"], "")
        self.assertEqual(values["appindicator_dir"], "<unset>")

    def test_appindicator_shim_respects_ldconfig_and_ignores_stale_env(self):
        # Stale outer AURORA_STEAM_APPINDICATOR_DIR must not leak when shim is absent.
        values, provider, _, _ = self.run_loop(extra_env={"AURORA_STEAM_APPINDICATOR_DIR": "/stale/appind"})
        runtime = Path(provider).parents[1] / "steam/steamrtarm64"
        self.assertEqual(values["client_libs"], f"{runtime}:{runtime}/libs")
        self.assertEqual(values["appindicator_dir"], "<unset>")

        # If the test host itself has no standard-path libappindicator.so.1, verify ldconfig probing.
        std_paths = (
            "/usr/lib64/libappindicator.so.1",
            "/usr/lib/aarch64-linux-gnu/libappindicator.so.1",
            "/usr/lib/libappindicator.so.1",
            "/run/current-system/sw/lib/libappindicator.so.1",
        )
        if not any(os.access(p, os.R_OK) for p in std_paths):
            with tempfile.TemporaryDirectory() as hostdir:
                native = Path(hostdir) / "libappindicator.so.1"
                native.write_bytes(b"")
                # AArch64 entry in ldconfig -> omit shim.
                found, provider, _, _ = self.run_loop(
                    bridge=("appindicator/libappindicator.so.1",),
                    ldconfig_output=f"\tlibappindicator.so.1 (libc6,AArch64) => {native}")
                runtime = Path(provider).parents[1] / "steam/steamrtarm64"
                self.assertEqual(found["client_libs"], f"{runtime}:{runtime}/libs")
                # Only non-AArch64 entry in ldconfig -> append shim.
                other_arch, provider, _, _ = self.run_loop(
                    bridge=("appindicator/libappindicator.so.1",),
                    ldconfig_output=f"\tlibappindicator.so.1 (libc6) => {native}")
                root = Path(provider).parents[1]
                runtime = root / "steam/steamrtarm64"
                self.assertEqual(other_arch["client_libs"], f"{runtime}:{runtime}/libs:{root / 'appindicator'}")

    def test_default_channel_does_not_force_publicbeta(self):
        values, _, _, _ = self.run_loop(extra_args=("-silent",))
        self.assertEqual(values["args"], "-silent")

    def test_opt_in_beta_passes_beta_flag(self):
        values, _, _, _ = self.run_loop(beta="publicbeta", extra_args=("-silent",))
        self.assertEqual(values["args"], "-beta publicbeta -silent")

    def test_invalid_beta_name_is_rejected(self):
        values, _, _, _ = self.run_loop(beta="bad channel!", expect_rc=2)
        self.assertIn("Invalid AURORA_STEAM_BETA", values["_console_log"])

    def test_missing_x86_sdk_logs_warning_and_first_start_links_it(self):
        missing, _, _, _ = self.run_loop()
        self.assertIn("sdk64/steamclient.so does not resolve", missing["_console_log"])
        # A new home has no ~/.steam/sdk64: the loop makes the link before it checks.
        present, _, _, _ = self.run_loop(sdk=(32, 64))
        self.assertNotIn("sdk64/steamclient.so does not resolve", present["_console_log"])

    def test_sdk_links_follow_this_client(self):
        with tempfile.TemporaryDirectory() as home:
            aliases = Path(home) / ".steam"
            aliases.mkdir()
            for bits in (32, 64):
                other = Path(home) / f"other/linux{bits}"
                other.mkdir(parents=True)
                (other / "steamclient.so").write_bytes(b"other")
                (aliases / f"sdk{bits}").symlink_to(other)
            _, provider, _, _ = self.run_loop(extra_env={"HOME": home}, sdk=(32, 64))
            steam = Path(provider).parents[1] / "steam"
            for bits in (32, 64):
                self.assertEqual((aliases / f"sdk{bits}").readlink(), steam / f"linux{bits}")

    def test_client_without_x86_sdk_keeps_a_working_link(self):
        with tempfile.TemporaryDirectory() as home:
            other = Path(home) / "other/linux64"
            other.mkdir(parents=True)
            (other / "steamclient.so").write_bytes(b"other")
            link = Path(home) / ".steam/sdk64"
            link.parent.mkdir()
            link.symlink_to(other)
            values, _, _, _ = self.run_loop(extra_env={"HOME": home})
            self.assertEqual(link.readlink(), other)
            self.assertNotIn("sdk64/steamclient.so does not resolve", values["_console_log"])

    def test_runtime_links_are_created_and_refreshed(self):
        with tempfile.TemporaryDirectory() as home:
            aliases = Path(home) / ".steam"
            self.run_loop(extra_env={"HOME": home})
            for bits in ("32", "64"):
                link = aliases / f"bin{bits}"
                self.assertEqual(link.readlink().name, f"ubuntu12_{bits}")
                link.unlink()
                link.symlink_to("/old/steam")
            self.run_loop(extra_env={"HOME": home})
            for bits in ("32", "64"):
                self.assertEqual((aliases / f"bin{bits}").readlink().name, f"ubuntu12_{bits}")

    def test_runtime_links_leave_real_files_and_directories_alone(self):
        with tempfile.TemporaryDirectory() as home:
            aliases = Path(home) / ".steam"
            (aliases / "bin32").mkdir(parents=True)
            (aliases / "bin64").write_text("keep")
            (aliases / "sdk64").mkdir()
            values, _, _, _ = self.run_loop(extra_env={"HOME": home}, sdk=(32, 64))
            self.assertIn("args", values)
            self.assertEqual(list((aliases / "bin32").iterdir()), [])
            self.assertEqual((aliases / "bin64").read_text(), "keep")
            self.assertEqual(list((aliases / "sdk64").iterdir()), [])
            self.assertIn("sdk64 is not a symlink", values["_console_log"])

    def test_proton_enable_wayland_defaults_unset_and_preserves_caller_override(self):
        default_values, _, _, _ = self.run_loop()
        self.assertEqual(default_values["proton_wayland"], "<unset>")
        opt_in_values, _, _, _ = self.run_loop(extra_env={"PROTON_ENABLE_WAYLAND": "1"})
        self.assertEqual(opt_in_values["proton_wayland"], "1")
        opt_out_values, _, _, _ = self.run_loop(extra_env={"PROTON_ENABLE_WAYLAND": "0"})
        self.assertEqual(opt_out_values["proton_wayland"], "0")
        empty_opt_out, _, _, _ = self.run_loop(extra_env={"PROTON_ENABLE_WAYLAND": ""})
        self.assertEqual(empty_opt_out["proton_wayland"], "")

    def test_fex_profilestats_defaults_off_and_preserves_caller_override(self):
        default_values, _, _, _ = self.run_loop()
        self.assertEqual(default_values["fex_profilestats"], "0")
        opt_in_values, _, _, _ = self.run_loop(fex_profilestats="1")
        self.assertEqual(opt_in_values["fex_profilestats"], "1")

    def test_uma_slr4_and_proton_defaults_and_overrides(self):
        default_values, _, _, _ = self.run_loop()
        self.assertEqual(default_values["fex_disabletelemetry"], "1")
        self.assertEqual(default_values["pv_locales"], "0")
        self.assertEqual(default_values["proton_xalia"], "0")
        self.assertEqual(default_values["proton_nvapi"], "0")
        self.assertEqual(default_values["vkd3d_config"], "force_host_cached")

        overridden, _, _, _ = self.run_loop(extra_env={
            "FEX_DISABLETELEMETRY": "0",
            "PRESSURE_VESSEL_GENERATE_LOCALES": "1",
            "PROTON_USE_XALIA": "1",
            "PROTON_ENABLE_NVAPI": "1",
            "VKD3D_CONFIG": "dxr,nodxr12",
        })
        self.assertEqual(overridden["fex_disabletelemetry"], "0")
        self.assertEqual(overridden["pv_locales"], "1")
        self.assertEqual(overridden["proton_xalia"], "1")
        self.assertEqual(overridden["proton_nvapi"], "1")
        self.assertEqual(overridden["vkd3d_config"], "dxr,nodxr12,force_host_cached")

        # Already present, empty opt-out, no_force_host_cached, and kill switch are respected.
        dedup, _, _, _ = self.run_loop(extra_env={"VKD3D_CONFIG": "dxr,force_host_cached"})
        self.assertEqual(dedup["vkd3d_config"], "dxr,force_host_cached")
        empty_optout, _, _, _ = self.run_loop(extra_env={"VKD3D_CONFIG": ""})
        self.assertEqual(empty_optout["vkd3d_config"], "")
        neg_optout, _, _, _ = self.run_loop(extra_env={"VKD3D_CONFIG": "no_force_host_cached"})
        self.assertEqual(neg_optout["vkd3d_config"], "no_force_host_cached")
        kill_optout, _, _, _ = self.run_loop(extra_env={"AURORA_VKD3D_FORCE_HOST_CACHED": "0"})
        self.assertEqual(kill_optout["vkd3d_config"], "<unset>")


    LOG_LIMIT = 8 * 1024 * 1024

    def run_with_log(self, content=None, extra_env=None, before=None):
        """Run the loop on a log that outlives it; returns the values and the log's path."""
        state = tempfile.TemporaryDirectory()
        self.addCleanup(state.cleanup)
        log = Path(state.name) / "aurora-steam-native4k/console.log"
        if content is not None:
            log.parent.mkdir(mode=0o700)
            log.touch(mode=0o600)
            log.write_bytes(content)
        if before:
            before(log)
        values, _, _, _ = self.run_loop(extra_env={"AURORA_STEAM_CONSOLE_LOG": str(log), **(extra_env or {})})
        return values, log

    def test_steam_keeps_the_callers_umask_and_the_log_stays_private(self):
        for mask in (0o022, 0o002, 0o027):
            with self.subTest(umask=oct(mask)), tempfile.TemporaryDirectory() as home:
                caller = os.umask(mask)
                try:
                    values, log = self.run_with_log(extra_env={"HOME": home})
                finally:
                    os.umask(caller)
                self.assertEqual(int(values["umask"], 8), mask)
                self.assertEqual(log.stat().st_mode & 0o777, 0o600)
                self.assertEqual(log.parent.stat().st_mode & 0o777, 0o700)
                # A directory made next to the client gets the caller's mode too.
                self.assertEqual((Path(home) / ".steam").stat().st_mode & 0o777, 0o777 & ~mask)

    def test_small_log_is_appended_to(self):
        _, log = self.run_with_log(b"earlier session\n")
        self.assertTrue(log.read_bytes().startswith(b"earlier session\n"))
        self.assertIn(b"Aurora native Steam parent_pid=", log.read_bytes())
        self.assertFalse(log.with_name("console.log.1").exists())

    def test_large_log_is_cut_to_its_end(self):
        def stale(log):
            log.with_name("console.log.1").write_bytes(b"two sessions ago")
            log.with_name("console.log.1").chmod(0o644)
        _, log = self.run_with_log(b"oldest\n" + b"x" * (2 * self.LOG_LIMIT) + b"\nnewest\n", before=stale)
        previous = log.with_name("console.log.1")
        self.assertEqual(previous.stat().st_size, self.LOG_LIMIT)
        self.assertTrue(previous.read_bytes().endswith(b"x\nnewest\n"))
        self.assertEqual(previous.stat().st_mode & 0o777, 0o600)
        self.assertNotIn(b"newest", log.read_bytes())
        self.assertIn(b"Aurora native Steam parent_pid=", log.read_bytes())
        self.assertEqual(log.stat().st_mode & 0o777, 0o600)

    def test_running_client_keeps_writing_to_the_cut_log(self):
        # A steam:// link starts the loop again while the first client still has the log open.
        streams = []
        def client(log):
            streams.append(open(log, "ab", buffering=0))
            self.addCleanup(streams[0].close)
        _, log = self.run_with_log(b"x" * (self.LOG_LIMIT + 1), before=client)
        streams[0].write(b"still running\n")
        self.assertTrue(log.read_bytes().endswith(b"still running\n"))
        self.assertLess(log.stat().st_size, 4096)

    def test_large_log_is_emptied_when_its_end_cannot_be_kept(self):
        def blocked(log):
            log.with_name("console.log.1").mkdir()
        values, log = self.run_with_log(b"x" * (self.LOG_LIMIT + 1), before=blocked)
        self.assertIn("args", values)
        self.assertLess(log.stat().st_size, 4096)

    def test_log_can_be_a_device(self):
        values, _, _, _ = self.run_loop(extra_env={"AURORA_STEAM_CONSOLE_LOG": os.devnull})
        self.assertIn("args", values)
        self.assertFalse(Path(os.devnull + ".1").exists())

    def test_full_disk_does_not_stop_the_launch(self):
        # /dev/full fails every write with ENOSPC, as the log on a full disk does.
        values, _, _, _ = self.run_loop(extra_env={"AURORA_STEAM_CONSOLE_LOG": "/dev/full"})
        self.assertIn("args", values)

    def test_large_log_that_cannot_be_emptied_does_not_stop_the_launch(self):
        if os.geteuid() == 0:
            self.skipTest("root bypasses 0400 read-only permissions on console.log")
        values, log = self.run_with_log(b"x" * (self.LOG_LIMIT + 1), before=lambda log: log.chmod(0o400))
        self.assertIn("args", values)
        self.assertEqual(log.stat().st_size, self.LOG_LIMIT + 1)

    def test_failed_links_and_overlay_layer_do_not_stop_the_launch(self):
        with tempfile.TemporaryDirectory() as home:
            # Files where the directories should go: neither can be written.
            (Path(home) / ".steam").write_text("")
            (Path(home) / "vulkan").write_text("")
            values, _, _, _ = self.run_loop(extra_env={"HOME": home, "XDG_DATA_HOME": home},
                                            runtime_files=("steamoverlayvulkanlayer.so",))
            self.assertIn("args", values)
            self.assertIn("cannot register the ARM64 Steam overlay layer", values["_console_log"])


if __name__ == "__main__":
    unittest.main()
