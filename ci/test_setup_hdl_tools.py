# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0
"""Offline checks for archive integrity and isolation of the HDL tool setup."""

import hashlib
import os
from pathlib import Path
import subprocess
import tarfile
import tempfile
import unittest
from unittest.mock import patch

import setup_hdl_tools as setup


class HDLToolSetupTest(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        source = self.root / 'source' / 'oss-cad-suite' / 'bin'
        source.mkdir(parents=True)
        for tool in (*setup.TOOLS, 'python3', 'gcc'):
            executable = source / tool
            executable.write_text('#!/bin/sh\necho pinned-' + tool + '\n')
            executable.chmod(0o755)
        self.archive = self.root / 'suite.tgz'
        with tarfile.open(self.archive, 'w:gz') as archive:
            archive.add(source.parent, arcname='oss-cad-suite')
        self.digest = hashlib.sha256(self.archive.read_bytes()).hexdigest()
        self.target = 'test-platform'
        self.destination = self.root / 'installation with spaces'

    def test_checksum_is_checked_before_extraction(self):
        with patch.dict(setup.SHA256, {self.target: '0' * 64}), \
             patch.object(setup.subprocess, 'run') as extract:
            with self.assertRaisesRegex(RuntimeError, 'SHA-256 mismatch'):
                setup.install(self.destination, self.target, self.archive)
            extract.assert_not_called()
            self.assertFalse(self.destination.exists())

    def test_install_cache_and_only_selected_tools(self):
        with patch.dict(setup.SHA256, {self.target: self.digest}):
            setup.install(self.destination, self.target, self.archive)
            tool_bin = setup.expose_tools(self.destination)
            self.assertEqual(set(setup.TOOLS), {p.name for p in tool_bin.iterdir()})
            for tool in setup.TOOLS:
                output = subprocess.check_output([str(tool_bin / tool)], text=True)
                self.assertEqual(f'pinned-{tool}\n', output)
            # A matching cache must work with neither network nor archive.
            setup.install(self.destination, self.target, self.root / 'missing.tgz')
        with patch.dict(setup.SHA256, {self.target: '0' * 64}):
            with self.assertRaisesRegex(RuntimeError, 'use a fresh directory'):
                setup.install(self.destination, self.target, self.archive)

    def test_version_success_does_not_hide_link_failure(self):
        tool_bin = self.root / 'source' / 'oss-cad-suite' / 'bin'
        (tool_bin / 'ghdl').write_text('''#!/bin/sh
case "$1" in
  --version) echo 'GHDL test version';;
  -a) exit 0;;
  -e) echo 'link failed' >&2; exit 7;;
  *) exit 99;;
esac
''')
        with patch.object(setup, 'host_platform', return_value='linux-x64'):
            with self.assertRaisesRegex(RuntimeError, 'failed at -e:\\nlink failed'):
                setup.verify(tool_bin)

    def test_linux_launcher_preserves_arguments_and_uses_bundled_runtime(self):
        suite = self.root / 'source' / 'oss-cad-suite'
        library = suite / 'lib'
        library.mkdir()
        (library / 'ld-linux-x86-64.so.2').touch()
        (suite / 'libexec').mkdir()
        (suite / 'libexec' / 'vvp').touch()
        (suite / 'bin' / 'ghdl').write_text('#!/bin/sh\nprintf "%s\\n" "$@"\n')
        launcher = setup.expose_tools(suite) / 'ghdl'
        for args in (('--version',), ('-a', '--std=08', 'source with spaces.vhd')):
            output = subprocess.check_output([str(launcher), *args], text=True).splitlines()
            self.assertEqual(list(args), output)
        for command in ('-e', '--elab-run', '-c', '-m', '--link'):
            args = [command, '--std=08', 'top']
            output = subprocess.check_output([str(launcher), *args], text=True).splitlines()
            self.assertEqual(command, output[0])
            self.assertEqual(args[1:], output[-2:])
            self.assertIn(f'-Wl,-Wl,--dynamic-linker={library / "ld-linux-x86-64.so.2"}', output)
            self.assertIn('-Wl,-l:libc.so.6', output)
            self.assertIn('-Wl,-l:ld-linux-x86-64.so.2', output)

    def test_linux_vvp_preserves_external_python_and_loader_arguments(self):
        suite = (self.root / 'source' / 'oss-cad-suite').rename(self.root / 'suite with spaces')
        library = suite / 'lib'
        library.mkdir()
        loader = library / 'ld-linux-x86-64.so.2'
        # Exercise the generated launcher's actual argument passing, including
        # its empty rpath and paths/arguments containing spaces.
        loader.write_text('''#!/bin/sh
test "$1" = --inhibit-cache || exit 11
test "$2" = --inhibit-rpath && test "$3" = "" || exit 12
test "$4" = --library-path && test -d "$5" || exit 13
shift 5
exec "$@"
''')
        loader.chmod(0o755)
        native = suite / 'libexec' / 'vvp'
        native.parent.mkdir()
        native.write_text('''#!/bin/sh
printf '%s\\n' "$PYTHONHOME" "$PYTHONEXECUTABLE" "$PATH" "$@"
''')
        native.chmod(0o755)
        (suite / 'bin' / 'vvp').write_text('#!/bin/sh\nexit 99\n')
        launcher = setup.expose_tools(suite) / 'vvp'
        env = dict(os.environ, PYTHONHOME='/external python',
                   PYTHONEXECUTABLE='/external python/bin/python')
        args = ['-M', '/plugin path', 'simulation with spaces.vvp']
        output = subprocess.check_output([str(launcher), *args], env=env, text=True).splitlines()
        self.assertEqual([env['PYTHONHOME'], env['PYTHONEXECUTABLE'], env['PATH'], *args], output)
        native.unlink()
        with self.assertRaisesRegex(RuntimeError, 'Missing pinned tool runtime'):
            setup.expose_tools(suite)

    def test_smoke_requires_output_from_running_simulation(self):
        tool_bin = self.root / 'source' / 'oss-cad-suite' / 'bin'
        with self.assertRaisesRegex(RuntimeError, 'expected simulation output'):
            setup.smoke_test_ghdl(tool_bin)
        (tool_bin / 'ghdl').write_text('''#!/bin/sh
case "$1" in
  -a) touch analyzed;;
  -e) test -f analyzed && touch elaborated;;
  -r) test -f elaborated && echo PINNED_GHDL_OK > smoke.txt;;
  *) exit 99;;
esac
''')
        setup.smoke_test_ghdl(tool_bin)


class NVCToolSetupTest(unittest.TestCase):
    def setUp(self):
        import setup_nvc
        self.nvc = setup_nvc
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        self.destination = self.root / 'nvc installation'
        self.archive = self.root / 'nvc.tar.gz'
        self.archive.write_bytes(b'archive bytes')

    def test_checksum_is_checked_before_extraction_or_build(self):
        with patch.object(self.nvc.subprocess, 'run') as command:
            with self.assertRaisesRegex(RuntimeError, 'SHA-256 mismatch'):
                self.nvc.install(self.destination, 'llvm-config', 'pin', self.archive)
            command.assert_not_called()
            self.assertFalse(self.destination.exists())

    def test_cache_restore_still_runs_simulation(self):
        self.destination.mkdir()
        (self.destination / '.naja-nvc-pin').write_text('pin\n')
        with patch.object(self.nvc, 'verify', side_effect=RuntimeError('simulation failed')) as verify, \
             patch.object(self.nvc.subprocess, 'run') as build:
            with self.assertRaisesRegex(RuntimeError, 'simulation failed'):
                self.nvc.install(self.destination, 'llvm-config', 'pin', self.archive)
            verify.assert_called_once_with(self.destination.resolve())
            build.assert_not_called()

    def test_failed_install_is_not_marked_as_cached(self):
        def command(args, **kwargs):
            if args[:2] == ['make', 'install']:
                self.destination.mkdir()
        digest = hashlib.sha256(self.archive.read_bytes()).hexdigest()
        with patch.object(self.nvc, 'SHA256', digest), \
             patch.object(self.nvc.subprocess, 'run', side_effect=command), \
             patch.object(self.nvc, 'verify', side_effect=RuntimeError('simulation failed')):
            with self.assertRaisesRegex(RuntimeError, 'simulation failed'):
                self.nvc.install(self.destination, 'llvm-config', 'pin', self.archive)
            self.assertFalse((self.destination / '.naja-nvc-pin').exists())

    def test_successful_install_is_cached_without_rebuilding(self):
        def command(args, **kwargs):
            if args[:2] == ['make', 'install']:
                self.destination.mkdir()
        digest = hashlib.sha256(self.archive.read_bytes()).hexdigest()
        with patch.object(self.nvc, 'SHA256', digest), \
             patch.object(self.nvc.subprocess, 'run', side_effect=command) as build, \
             patch.object(self.nvc, 'verify') as verify:
            self.nvc.install(self.destination, '/llvm config', 'pin', self.archive)
            self.assertEqual('pin\n', (self.destination / '.naja-nvc-pin').read_text())
            self.assertEqual(4, build.call_count)
            self.assertIn('--with-llvm=/llvm config', build.call_args_list[1].args[0])
            self.nvc.install(self.destination, '/llvm config', 'pin', self.root / 'absent')
            self.assertEqual(4, build.call_count)
            self.assertEqual(2, verify.call_count)

    def test_cache_key_distinguishes_build_environment_and_prefix(self):
        with patch.object(self.nvc, 'output', return_value='dependency identity'):
            original = self.nvc.cache_key(self.destination, 'llvm-config')
            self.assertNotEqual(original, self.nvc.cache_key(self.root / 'another prefix', 'llvm-config'))
            with patch.dict(os.environ, {'CFLAGS': '-O0'}):
                self.assertNotEqual(original, self.nvc.cache_key(self.destination, 'llvm-config'))
        with patch.object(self.nvc, 'output', return_value='updated dependency'):
            self.assertNotEqual(original, self.nvc.cache_key(self.destination, 'llvm-config'))

    def test_version_banner_does_not_replace_simulation(self):
        with patch.object(self.nvc, 'output', return_value=f'nvc {self.nvc.VERSION} (LLVM)'), \
             patch.object(self.nvc.subprocess, 'run', return_value=subprocess.CompletedProcess([], 0)):
            with self.assertRaisesRegex(RuntimeError, 'expected simulation output'):
                self.nvc.verify(self.destination)
        with patch.object(self.nvc, 'output', return_value='nvc 0.0 (LLVM)'):
            with self.assertRaisesRegex(RuntimeError, 'Unexpected NVC version'):
                self.nvc.verify(self.destination)


if __name__ == '__main__':
    unittest.main()
