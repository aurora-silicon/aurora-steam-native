#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Pinned local client inputs, using synthetic archives and no network or client execution."""
import hashlib
import importlib.util
import io
import os
import stat
from pathlib import Path
import tempfile
import unittest
from unittest import mock
import zipfile

spec = importlib.util.spec_from_file_location('steam_installer', Path(__file__).resolve().parents[1] / 'install-steam-arm64.py')
installer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(installer)


class OfflineInstallerTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.base = Path(self.temporary.name)
        self.cache = self.base / 'cache'
        self.cache.mkdir()
        self.root = self.base / 'fixture-client'
        self.manifest = self.base / installer.MANIFEST
        header = b'\x7fELF' + b'\0' * 14 + b'\xb7\0'
        archive = io.BytesIO()
        with zipfile.ZipFile(archive, 'w') as stream:
            for name in installer.NATIVE:
                stream.writestr(name, header)
        self.archive = self.cache / 'client.zip'
        self.archive.write_bytes(archive.getvalue())
        self.write_manifest()

    def write_manifest(self, filename='client.zip', size=None, digest=None, extra=''):
        size = len(self.archive.read_bytes()) if size is None else size
        digest = hashlib.sha256(self.archive.read_bytes()).hexdigest() if digest is None else digest
        self.manifest.write_text(f'"client" {{ "file" "{filename}" "size" "{size}" "sha2" "{digest}" }}{extra}')
        self.pin = hashlib.sha256(self.manifest.read_bytes()).hexdigest()

    def offline(self, pin=None):
        with mock.patch.object(installer.urllib.request, 'urlopen', side_effect=AssertionError('network forbidden')):
            installer.install_client(self.root, self.cache, offline=True,
                                     manifest_path=self.manifest, manifest_sha256=self.pin if pin is None else pin)

    def assert_untouched(self):
        self.assertFalse(self.root.exists())
        self.assertFalse(self.root.with_name(self.root.name + '.partial').exists())

    def test_complete_pinned_cache_installs_synthetic_native_payload_without_network(self):
        original = self.archive.read_bytes()
        self.offline()
        self.assertEqual((self.root / 'package' / installer.MANIFEST).read_bytes(), self.manifest.read_bytes())
        self.assertEqual(self.archive.read_bytes(), original)
        for name in installer.NATIVE:
            self.assertTrue((self.root / name).stat().st_mode & 0o111)

    def test_valve_shader_helpers_and_sibling_programs_get_0755(self):
        helpers = ("fossilize_replay", "vulkandriverquery", "gldriverquery", "steam_monitor",
                   "reaper", "gameoverlayui", "steamerrorreporter", "steamsysinfo",
                   "streaming_client", "vgui_panel_zoo", "cefsimple")
        with zipfile.ZipFile(self.archive, "a") as stream:
            for name in (*helpers, "libVkLayer_steam_fossilize.so"):
                info = zipfile.ZipInfo(f"steamrtarm64/{name}")
                info.external_attr = 0o100666 << 16
                stream.writestr(info, stream.read(installer.NATIVE[0]))
        self.write_manifest()
        self.offline()
        runtime = self.root / "steamrtarm64"
        for name in (*helpers, "steam", "steamwebhelper"):
            self.assertEqual(stat.S_IMODE((runtime / name).stat().st_mode), 0o755, name)
        self.assertFalse(os.access(runtime / "libVkLayer_steam_fossilize.so", os.X_OK))

    def test_reject_wrong_arch_replay_helper_before_publishing(self):
        with zipfile.ZipFile(self.archive, "a") as stream:
            stream.writestr("steamrtarm64/fossilize_replay", b"\x7fELF" + b"\0" * 14 + b"\x3e\0")
        self.write_manifest()
        with self.assertRaisesRegex(SystemExit, "fossilize_replay is not an AArch64"):
            self.offline()
        self.assertFalse(self.root.exists())

    def test_extraction_uses_verified_snapshot_not_later_cache_changes(self):
        extract = installer.extract
        def replace_cache_then_extract(archive, out):
            self.archive.write_bytes(b'changed after verification')
            extract(archive, out)
        with mock.patch.object(installer, 'extract', side_effect=replace_cache_then_extract):
            self.offline()
        self.assertEqual((self.root / installer.NATIVE[0]).read_bytes()[:4], b'\x7fELF')

    def test_manifest_pin_is_independent_and_required(self):
        for pin in ['0' * 64, 'not-a-hash']:
            with self.subTest(pin=pin), self.assertRaises(SystemExit):
                self.offline(pin)
            self.assert_untouched()
        with self.assertRaises(SystemExit):
            installer.install_client(self.root, self.cache, offline=True, manifest_path=self.manifest)
        self.assert_untouched()

    def test_incomplete_cache_and_partial_files_never_fetch(self):
        self.archive.rename(self.archive.with_suffix('.zip.part'))
        with self.assertRaisesRegex(SystemExit, 'complete offline cache'):
            self.offline()
        self.assert_untouched()

    def test_size_and_hash_failures_preserve_cache_and_destination(self):
        for data in [b'x', b'x' * len(self.archive.read_bytes()), self.archive.read_bytes() + b'x']:
            with self.subTest(size=len(data)):
                self.archive.write_bytes(data)
                with self.assertRaises(SystemExit):
                    self.offline()
                self.assertEqual(self.archive.read_bytes(), data)
                self.assert_untouched()

    def test_all_archives_are_checked_before_extraction(self):
        self.write_manifest(extra=' "missing" { "file" "missing.zip" "size" "1" "sha2" "' + 'a' * 64 + '" }')
        with self.assertRaises(SystemExit):
            self.offline()
        self.assert_untouched()

    def test_symlinked_manifest_or_archive_is_refused(self):
        original = self.manifest.read_bytes()
        target = self.base / 'actual-manifest'
        target.write_bytes(original)
        self.manifest.unlink()
        self.manifest.symlink_to(target)
        with self.assertRaises(SystemExit):
            self.offline()
        self.manifest.unlink()
        self.manifest.write_bytes(original)
        target = self.base / 'actual-archive'
        self.archive.rename(target)
        self.archive.symlink_to(target)
        with self.assertRaises(SystemExit):
            self.offline()
        self.assert_untouched()

    def test_nonregular_cached_input_fails_without_waiting(self):
        self.archive.unlink()
        os.mkfifo(self.archive)
        with self.assertRaisesRegex(SystemExit, 'not a regular file'):
            self.offline()
        self.assert_untouched()

    def test_pinned_malformed_archive_entries_are_refused(self):
        for name, size, digest in [('../client.zip', 1, 'a' * 64), ('client.zip', '-1', 'a' * 64),
                                   ('client.zip', 1, 'bad'), ('client.zip', 0, 'a' * 64)]:
            with self.subTest(name=name, size=size, digest=digest):
                self.write_manifest(name, size, digest)
                with self.assertRaises(SystemExit):
                    self.offline()
                self.assert_untouched()

    def test_hash_pinned_but_malformed_zip_reports_offline_failure(self):
        self.archive.write_bytes(b'not a ZIP')
        self.write_manifest()
        with self.assertRaisesRegex(SystemExit, 'Invalid offline client archive'):
            self.offline()
        self.assertFalse(self.root.exists())
        self.assertEqual(self.archive.read_bytes(), b'not a ZIP')

    def test_escaping_relative_symlink_and_child_cannot_write_outside(self):
        out = self.base / 'partial'
        out.mkdir()
        link = zipfile.ZipInfo('link')
        link.create_system = 3
        link.external_attr = (stat.S_IFLNK | 0o777) << 16
        with zipfile.ZipFile(self.archive, 'w') as stream:
            stream.writestr(link, '../outside')
            stream.writestr('link/written', 'must not escape')
        with self.assertRaisesRegex(SystemExit, 'symlink leaves extraction'):
            installer.extract(self.archive, out)
        self.assertFalse((self.base / 'outside').exists())
        # A link left by an earlier archive must also be checked at its parent.
        (out / 'link').symlink_to('../outside')
        with zipfile.ZipFile(self.archive, 'w') as stream:
            stream.writestr('link/written', 'must not escape')
        with self.assertRaisesRegex(SystemExit, 'path leaves extraction'):
            installer.extract(self.archive, out)
        self.assertFalse((self.base / 'outside').exists())

    def test_confined_relative_symlink_allows_later_children(self):
        out = self.base / 'partial'
        out.mkdir()
        link = zipfile.ZipInfo('nested/link')
        link.create_system = 3
        link.external_attr = (stat.S_IFLNK | 0o777) << 16
        with zipfile.ZipFile(self.archive, 'w') as stream:
            stream.writestr('real/', '')
            stream.writestr(link, '../real')
            stream.writestr('nested/link/written', 'confined')
        installer.extract(self.archive, out)
        self.assertTrue((out / 'nested/link').is_symlink())
        self.assertEqual((out / 'real/written').read_text(), 'confined')

    def test_online_default_still_fetches_manifest_and_checks_cached_archive(self):
        with mock.patch.object(installer.urllib.request, 'urlopen', return_value=io.BytesIO(self.manifest.read_bytes())) as urlopen:
            installer.install_client(self.root, self.cache)
        urlopen.assert_called_once_with(installer.CDN + 'steam_client_linuxarm64', timeout=60)
        self.assertTrue(self.root.exists())
        self.assertFalse((self.root / 'package/beta').exists())

    def test_beta_opt_in_selects_beta_manifest_and_writes_package_beta(self):
        with mock.patch.object(installer.urllib.request, 'urlopen', return_value=io.BytesIO(self.manifest.read_bytes())) as urlopen:
            installer.install_client(self.root, self.cache, beta='publicbeta')
        urlopen.assert_called_once_with(installer.CDN + 'steam_client_publicbeta_linuxarm64', timeout=60)
        self.assertEqual((self.root / 'package/beta').read_text(), 'publicbeta')
        self.assertTrue((self.root / 'package/steam_client_publicbeta_linuxarm64').exists())

    def test_invalid_beta_name_rejected(self):
        with self.assertRaises(SystemExit):
            installer.install_client(self.root, self.cache, beta='../evil')
        self.assert_untouched()

    def test_launcher_installs_remote_play_libraries_as_a_pair(self):
        prefix = self.base / 'prefix'
        source = self.base / 'source'
        (source / 'libexec').mkdir(parents=True)
        for name in ('bin', 'share'):
            (source / name).symlink_to(installer.HERE / name)
        for name in ('steam-native4k-launch-loop.sh', 'aurora-core-pinner', 'aurora-cpu-topology'):
            (source / 'libexec' / name).symlink_to(installer.HERE / 'libexec' / name)
        with mock.patch.object(installer, 'HERE', source), mock.patch.object(installer.shutil, 'which', return_value=None):
            (source / 'libexec/remote-play.so').write_bytes(b'shim')
            installer.install_launcher(self.root, prefix, self.base)
            self.assertTrue(os.access(prefix / 'libexec/aurora-cpu-topology', os.X_OK))
            self.assertFalse((prefix / 'libexec/remote-play.so').exists())
            self.assertFalse((prefix / 'libexec/steam-shader-cache.so').exists())
            self.assertFalse((prefix / 'libexec/appindicator/libappindicator.so.1').exists())
            (source / 'libexec/steam-shader-cache.so').write_bytes(b'cache')
            (source / 'libexec/remote-play-va.so').write_bytes(b'backend')
            (source / 'libexec/appindicator').mkdir()
            (source / 'libexec/appindicator/libappindicator.so.1').write_bytes(b'appind')
            installer.install_launcher(self.root, prefix, self.base)
            self.assertEqual((prefix / 'libexec/steam-shader-cache.so').read_bytes(), b'cache')
            self.assertEqual((prefix / 'libexec/remote-play.so').read_bytes(), b'shim')
            self.assertEqual((prefix / 'libexec/remote-play-va.so').read_bytes(), b'backend')
            self.assertEqual((prefix / 'libexec/appindicator/libappindicator.so.1').read_bytes(), b'appind')
            self.assertEqual(stat.S_IMODE((prefix / 'libexec/appindicator/libappindicator.so.1').stat().st_mode), 0o755)

    def run_main(self, home):
        """Install online into home with a synthetic client; returns the urlopen mock."""
        with mock.patch.object(installer.Path, 'home', return_value=home), \
                mock.patch.object(installer.os, 'geteuid', return_value=1000), \
                mock.patch.object(installer.shutil, 'which', return_value=None), \
                mock.patch.object(installer.urllib.request, 'urlopen',
                                  side_effect=lambda *_, **__: io.BytesIO(self.manifest.read_bytes())) as urlopen:
            self.urlopen = urlopen
            installer.main(['--root', str(self.root), '--downloads', str(self.cache),
                            '--prefix', str(self.base / 'prefix')])

    def test_root_invocation_is_refused_before_the_download(self):
        home = self.base / 'root-home'
        home.mkdir()
        with mock.patch.object(installer.Path, 'home', return_value=home), \
                mock.patch.object(installer.os, 'geteuid', return_value=0), \
                mock.patch.object(installer.urllib.request, 'urlopen') as urlopen, \
                self.assertRaisesRegex(SystemExit, 'Install as the desktop user, not root'):
            installer.main(['--root', str(self.root), '--downloads', str(self.cache),
                            '--prefix', str(self.base / 'prefix')])
        urlopen.assert_not_called()
        self.assert_untouched()

    def test_links_of_another_steam_are_refused_before_the_download(self):
        for number, name in enumerate(('root', 'steam', 'sdkarm64')):
            with self.subTest(name=name):
                home = self.base / f'home{number}'
                (home / '.steam').mkdir(parents=True)
                old = home / '.steam' / name
                old.symlink_to(self.base / 'removed-steam')
                with self.assertRaisesRegex(SystemExit, f'{old}'):
                    self.run_main(home)
                self.urlopen.assert_not_called()
                self.assert_untouched()
                self.assertEqual(os.listdir(home / '.steam'), [name])
        old.unlink()
        self.run_main(home)
        self.assertEqual((home / '.steam/sdkarm64').resolve(), self.root / 'linuxarm64')

    def test_second_run_finishes_the_links_of_a_complete_client(self):
        home = self.base / 'home'
        home.mkdir()
        with mock.patch.object(installer, 'install_launcher', side_effect=OSError('interrupted')), \
                self.assertRaises(OSError):
            self.run_main(home)
        self.assertTrue(self.root.exists())
        self.run_main(home)
        self.urlopen.assert_not_called()
        for name in ('root', 'steam'):
            self.assertEqual((home / '.steam' / name).resolve(), self.root)
        self.assertTrue((home / '.steam/sdkarm64').is_symlink())
        with self.assertRaisesRegex(SystemExit, 'refusing to overwrite'):
            self.run_main(home)

    def test_cli_refuses_incomplete_or_launcher_only_offline_options(self):
        for arguments in [['--manifest-sha256', self.pin], ['--offline-manifest', str(self.manifest)],
                          ['--offline-manifest', str(self.manifest), '--manifest-sha256', self.pin, '--launcher-only']]:
            with self.subTest(arguments=arguments), self.assertRaises(SystemExit) as error:
                installer.main(arguments)
            self.assertEqual(error.exception.code, 2)
        self.assert_untouched()


if __name__ == '__main__':
    unittest.main()
