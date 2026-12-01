# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0
"""Offline checks for archive integrity and isolation of the HDL tool setup."""

import hashlib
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


if __name__ == '__main__':
    unittest.main()
