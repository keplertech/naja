# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0
"""Build and verify a checksum-pinned NVC release for Linux and macOS CI."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shlex
import subprocess
import tempfile
import urllib.request

VERSION = '1.23.1'
SHA256 = '6e3d1551a3fce8087c96daf9bb8a5514be68850f1c4a30a5e05b8ee2be03acdd'
CONFIGURE_FLAGS = ('--disable-lto', '--disable-vital', '--disable-tcl')


def output(command):
    return subprocess.check_output(command, text=True, stderr=subprocess.STDOUT, timeout=30).strip()


def cache_key(destination, llvm_config):
    # Cached binaries retain their prefix and link against these host libraries.
    identity = [str(destination.resolve()), platform.system(), platform.machine(),
                platform.release(), CONFIGURE_FLAGS, SHA256,
                output([llvm_config, '--version']), output([llvm_config, '--libdir']),
                output([*shlex.split(os.environ.get('CC', 'cc')), '--version']),
                output(['pkg-config', '--modversion', 'zlib', 'libffi', 'libzstd']),
                output(['pkg-config', '--libs', 'zlib', 'libffi', 'libzstd']),
                {key: os.environ.get(key, '') for key in
                 ('CC', 'CXX', 'CFLAGS', 'CPPFLAGS', 'CXXFLAGS', 'LDFLAGS', 'PKG_CONFIG_PATH')}]
    digest = hashlib.sha256(json.dumps(identity, sort_keys=True).encode()).hexdigest()
    return f'naja-nvc-v1-{VERSION}-{digest}'


def verify(destination):
    executable = str(destination / 'bin' / 'nvc')
    version = output([executable, '--version'])
    if not version.startswith(f'nvc {VERSION} '):
        raise RuntimeError(f'Unexpected NVC version: {version}')
    print(version, flush=True)
    with tempfile.TemporaryDirectory(prefix='naja-nvc-smoke-') as directory:
        work = Path(directory)
        (work / 'smoke.vhd').write_text('''\
-- SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
-- SPDX-License-Identifier: Apache-2.0
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use std.textio.all;
entity smoke is end;
architecture test of smoke is begin
  process
    file result_file : text open write_mode is "smoke.txt";
    variable row : line;
  begin
    wait for 1 ns;
    assert to_integer(unsigned'("0110")) = 6 severity failure;
    write(row, string'("PINNED_NVC_OK"));
    writeline(result_file, row);
    std.env.finish;
    wait;
  end process;
end;
''')
        for args in (('-a', 'smoke.vhd'), ('-e', 'smoke'), ('-r', 'smoke')):
            result = subprocess.run([executable, '--std=2008', *args], cwd=work,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, timeout=60)
            if result.returncode:
                raise RuntimeError(f'Pinned NVC smoke test failed at {args[0]}:\n{result.stdout}')
        result_file = work / 'smoke.txt'
        if not result_file.is_file() or result_file.read_text().strip() != 'PINNED_NVC_OK':
            raise RuntimeError('Pinned NVC smoke test did not produce the expected simulation output')
    print('nvc: analyze/elaborate/simulate smoke test passed', flush=True)


def install(destination, llvm_config, key, archive=None, jobs=2):
    destination = destination.resolve()
    marker = destination / '.naja-nvc-pin'
    if marker.is_file() and marker.read_text().strip() == key:
        verify(destination)
        return
    if destination.exists():
        raise RuntimeError(f'{destination} exists without the matching NVC pin; use a fresh directory')
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='naja-nvc-build-', dir=destination.parent) as directory:
        staging = Path(directory)
        if archive is None:
            name = f'nvc-{VERSION}.tar.gz'
            url = f'https://github.com/nickg/nvc/releases/download/r{VERSION}/{name}'
            archive = staging / name
            print(f'Downloading {url}', flush=True)
            urllib.request.urlretrieve(url, archive)
        actual = hashlib.sha256(Path(archive).read_bytes()).hexdigest()
        if actual != SHA256:
            raise RuntimeError(f'SHA-256 mismatch for {archive}')
        subprocess.run(['tar', '-xzf', str(archive), '-C', str(staging)], check=True)
        build = staging / 'build'
        build.mkdir()
        configure = staging / f'nvc-{VERSION}' / 'configure'
        subprocess.run([str(configure), f'--prefix={destination}',
                        f'--with-llvm={llvm_config}', *CONFIGURE_FLAGS], cwd=build, check=True)
        subprocess.run(['make', f'-j{jobs}'], cwd=build, check=True)
        subprocess.run(['make', 'install'], cwd=build, check=True)
    # Incomplete or nonfunctional installs must never become reusable caches.
    verify(destination)
    marker.write_text(key + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--install-dir', required=True, type=Path)
    parser.add_argument('--llvm-config', default='llvm-config')
    parser.add_argument('--archive', type=Path, help='Use a previously downloaded source archive (still verified)')
    parser.add_argument('--jobs', type=int, default=min(os.cpu_count() or 2, 8))
    parser.add_argument('--cache-key', action='store_true')
    parser.add_argument('--github-actions', action='store_true')
    args = parser.parse_args()
    if platform.system() not in ('Linux', 'Darwin'):
        parser.error('NVC setup supports Linux and macOS')
    if args.jobs < 1:
        parser.error('--jobs must be positive')
    destination = args.install_dir.resolve()
    key = cache_key(destination, args.llvm_config)
    if args.cache_key:
        print(key)
        return
    install(destination, args.llvm_config, key,
            args.archive.resolve() if args.archive else None, args.jobs)
    tool_bin = destination / 'bin'
    if args.github_actions:
        with open(os.environ['GITHUB_PATH'], 'a') as stream:
            stream.write(str(tool_bin) + '\n')
        with open(os.environ['GITHUB_ENV'], 'a') as stream:
            stream.write(f'NVC={tool_bin / "nvc"}\nNAJA_NVC_VERSION={VERSION}\n')
    print('Local use: export PATH=' + shlex.quote(str(tool_bin)) + ':"$PATH"')


if __name__ == '__main__':
    main()
