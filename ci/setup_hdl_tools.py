# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0
"""Install the same checksum-pinned HDL tools locally and in CMake/Bazel CI."""

import argparse
import hashlib
import os
from pathlib import Path
import platform
import shlex
import subprocess
import tempfile
import urllib.request


# Updates are deliberate repository changes, never a lookup of releases/latest.
# Digests are the upstream GitHub release asset SHA-256 values.
RELEASE = '2026-11-30'
SHA256 = {
    'linux-x64': '854854d1763bfb4bd3bb8af99b6a04c0e9df86cf83f9c66e2616337e6c3130f5',
    'darwin-arm64': 'a53dd12b9fada4a1b973c0192d9aaf2a75bd17c2496d00423e81fb06fba8f7e0',
}
TOOLS = {'iverilog': '-V', 'vvp': '-V', 'verilator': '--version',
         'yosys': '-V', 'ghdl': '--version'}


def host_platform():
    system = platform.system().lower()
    machine = {'amd64': 'x64', 'x86_64': 'x64', 'aarch64': 'arm64'}.get(
        platform.machine().lower(), platform.machine().lower())
    target = f'{system}-{machine}'
    if target not in SHA256:
        raise RuntimeError(f'No validated HDL tool archive for {target}; supported: {list(SHA256)}')
    return target


def install(destination, target, archive=None):
    destination = destination.resolve()
    marker = destination / '.naja-hdl-sha256'
    digest = SHA256[target]
    if marker.is_file() and marker.read_text().strip() == digest:
        return
    if destination.exists():
        raise RuntimeError(f'{destination} exists without the matching pin; use a fresh directory')
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='naja-hdl-', dir=destination.parent) as directory:
        staging = Path(directory)
        if archive is None:
            name = f'oss-cad-suite-{target}-{RELEASE.replace("-", "")}.tgz'
            url = f'https://github.com/YosysHQ/oss-cad-suite-build/releases/download/{RELEASE}/{name}'
            archive = staging / name
            print(f'Downloading {url}', flush=True)
            urllib.request.urlretrieve(url, archive)
        actual = hashlib.sha256()
        with Path(archive).open('rb') as stream:
            for block in iter(lambda: stream.read(1024 * 1024), b''):
                actual.update(block)
        if actual.hexdigest() != digest:
            raise RuntimeError(f'SHA-256 mismatch for {archive}')
        # Extract only after checking the exact upstream archive bytes.
        unpacked = staging / 'unpacked'
        unpacked.mkdir()
        subprocess.run(['tar', '-xzf', str(archive), '-C', str(unpacked)], check=True)
        (unpacked / 'oss-cad-suite').rename(destination)
    marker.write_text(digest + '\n')


def expose_tools(destination):
    # Expose only HDL tools, preserving the caller's Python/compiler/toolchain.
    # Do not source the suite's environment or put its entire bin/ on PATH.
    tool_bin = destination / 'naja-bin'
    tool_bin.mkdir(exist_ok=True)
    for tool in TOOLS:
        executable = destination / 'bin' / tool
        if not executable.is_file():
            raise RuntimeError(f'Missing pinned tool: {executable}')
        launcher = tool_bin / tool
        script = '#!/bin/sh\n'
        loader = destination / 'lib' / 'ld-linux-x86-64.so.2'
        if tool == 'vvp' and loader.is_file():
            # The upstream launcher forces its bundled PYTHONHOME and
            # PYTHONEXECUTABLE, breaking cocotb with an external Python.
            # Keep its ELF runtime selection without replacing Python or PATH.
            native = destination / 'libexec' / 'vvp'
            if not native.is_file():
                raise RuntimeError(f'Missing pinned tool runtime: {native}')
            command = [loader, '--inhibit-cache', '--inhibit-rpath', '',
                       '--library-path', destination / 'lib', native]
            launcher.write_text(script + 'exec ' +
                                ' '.join(shlex.quote(str(arg)) for arg in command) + ' "$@"\n')
            launcher.chmod(0o755)
            continue
        if tool == 'ghdl' and loader.is_file():
            # The Linux LLVM backend links a simulation with the host compiler.
            # Its archived GRT was built against the suite's newer glibc, so
            # select that same libc and loader for the generated executable.
            library = destination / 'lib'
            options = [f'-Wl,-L{library}', f'-Wl,-Wl,-rpath,{library}',
                       f'-Wl,-Wl,--dynamic-linker={loader}', '-Wl,-l:libc.so.6',
                       f'-Wl,-l:{loader.name}']
            script += ('case "${1-}" in\n'
                       '  -e|elaborate|--elab-run|elab-run|-c|compile|-m|make|--link|link|--gen-makefile|gen-makefile)\n'
                       '    command=$1; shift\n'
                       '    set -- "$command" ' + ' '.join(map(shlex.quote, options)) + ' "$@";;\n'
                       'esac\n')
        launcher.write_text(script + 'exec ' + shlex.quote(str(executable)) + ' "$@"\n')
        launcher.chmod(0o755)
    return tool_bin


def verify(tool_bin):
    print(f'OSS CAD Suite {RELEASE} ({host_platform()})', flush=True)
    for tool, option in TOOLS.items():
        result = subprocess.run([str(tool_bin / tool), option], check=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        print(f'{tool}: {result.stdout.splitlines()[0]}', flush=True)
    smoke_test_ghdl(tool_bin)


def smoke_test_ghdl(tool_bin):
    # A version banner does not exercise the linker or simulation runtime.
    with tempfile.TemporaryDirectory(prefix='naja-ghdl-smoke-') as directory:
        work = Path(directory)
        (work / 'smoke.vhdl').write_text('''\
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
    write(row, string'("PINNED_GHDL_OK"));
    writeline(result_file, row);
    std.env.finish;
    wait;
  end process;
end;
''')
        for args in (('-a', '--std=08', 'smoke.vhdl'),
                     ('-e', '--std=08', 'smoke'), ('-r', '--std=08', 'smoke')):
            result = subprocess.run([str(tool_bin / 'ghdl'), *args], cwd=work,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, timeout=60)
            if result.returncode:
                raise RuntimeError(f'Pinned GHDL smoke test failed at {args[0]}:\n{result.stdout}')
        output = work / 'smoke.txt'
        if not output.is_file() or output.read_text().strip() != 'PINNED_GHDL_OK':
            raise RuntimeError('Pinned GHDL smoke test did not produce the expected simulation output')
    print('ghdl: analyze/elaborate/simulate smoke test passed', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--install-dir', type=Path)
    parser.add_argument('--archive', type=Path, help='Use a previously downloaded archive (still verified)')
    parser.add_argument('--cache-key', action='store_true')
    parser.add_argument('--github-actions', action='store_true')
    args = parser.parse_args()
    target = host_platform()
    if args.cache_key:
        print(f'naja-hdl-v1-{RELEASE}-{target}-{SHA256[target]}')
        return
    if args.install_dir is None:
        parser.error('--install-dir is required')
    destination = args.install_dir.resolve()
    install(destination, target, args.archive.resolve() if args.archive else None)
    tool_bin = expose_tools(destination)
    verify(tool_bin)
    if args.github_actions:
        with open(os.environ['GITHUB_PATH'], 'a') as stream:
            stream.write(str(tool_bin) + '\n')
        with open(os.environ['GITHUB_ENV'], 'a') as stream:
            stream.write(f'GHDL={tool_bin / "ghdl"}\nNAJA_HDL_TOOLS_RELEASE={RELEASE}\n')
    print('Local use: export PATH=' + shlex.quote(str(tool_bin)) + ':"$PATH"')


if __name__ == '__main__':
    main()
