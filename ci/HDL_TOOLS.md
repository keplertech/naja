<!-- SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS> -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Controlled HDL validation tools

Ordinary CMake and Bazel HDL validation uses the **2026-11-30 OSS CAD Suite**
snapshot selected in `ci/setup_hdl_tools.py`. Each platform archive has an exact
SHA-256 pin. CI never resolves `latest`, builds a moving branch, or installs HDL
tools from apt/Homebrew. The installer verifies the archive before extraction,
and checks and logs all tool versions even when restored from the cache. GHDL
must also analyze, elaborate and run a VHDL-2008 smoke test that writes a checked
output file. A successful version banner alone does not establish compatibility.

This is a deliberately selected development snapshot, not a collection of stable
releases. The macOS ARM64 archive reports Yosys 0.71+140 (`0aea618d4`),
Verilator 5.055 development (`0697660a6`), Icarus 14.0 development (`837b0c0e5`),
and GHDL 7.0.0 development (`39bd39022`). The archive checksum is the authoritative
pin; version banners, including upstream build modifications, are logged verbatim.
Linux x86-64 and macOS ARM64 cover the current CI runner matrix. Other platforms
fail explicitly until their archives and runtime support are validated.

For local use, with the system Python (3.9 or newer):

```sh
python3 ci/setup_hdl_tools.py --install-dir /tmp/naja-hdl-tools
export PATH="/tmp/naja-hdl-tools/naja-bin:$PATH"
```

The command prints the absolute PATH to use. `--archive /path/to/archive.tgz`
allows an offline installation with the same checksum verification. Use a fresh
installation directory when changing the pin. The installer exposes only
`iverilog`, `vvp`, `verilator`, `yosys`, and `ghdl`; it preserves the caller's
Python, C/C++ compiler and library environment. Do not source the suite's global
`environment` file for a Naja build.

On Linux, GHDL's LLVM backend invokes the host compiler to link simulations.
The launcher explicitly selects the suite's bundled libc, library search path
and ELF interpreter for those executables. This keeps its GHDL runtime linked
against the C library it was built for, including on Ubuntu 22.04. It does not
change the host C library or export a global `LD_LIBRARY_PATH`. The pinned
archive stays unmodified; launchers are regenerated and the smoke test reruns
on cache restores. Keep the suite installed while running its simulation
executables, since they refer to its runtime by absolute path.

The Linux `vvp` launcher also selects the bundled ELF loader and libraries
directly. The upstream shell wrapper forces its own `PYTHONHOME` and
`PYTHONEXECUTABLE`; bypassing that wrapper lets cocotb use the Python executable
and shared library selected by `cocotb-config`. The Borg adapter clears inherited
Python home and executable overrides before querying that configuration and
starting simulation. The suite's binaries and archive remain unmodified.
The SV regression workflow runs `ci/smoke_cocotb.py` with its cocotb Python
environment before building Naja. This checks Python initialization, the base
installation identity, a simulated output and a fresh passing results file.

## What each tool checks

- Icarus and Verilator compare source RTL and Naja-emitted Verilog over the same
  stimulus, including the dump after a NajaIF round trip.
- GHDL provides the independent VHDL simulation reference and VHDL smoke checks.
- Yosys checks synthesis inference of the emitted Verilog in
  `test/nl/python/naja_wrapping/memory_models.py`. The test reads the dump and
  primitive modules, runs `proc; opt; memory_dff; memory_collect`, writes JSON,
  and checks memory counts before and after flattening. Before flattening it
  also checks that clocked read ports are retained inside memory modules.
  Storage-wide reset cases are simulated but excluded from RAM inference checks.

Yosys is a validation dependency here; it does not elaborate the source RTL into
Naja. The Yosys primitive library and source-attribute support are separate
interoperability features and do not require running the Yosys executable.
The optional `naja_edit` example Makefiles also invoke Yosys through `YOSYS` to
synthesize input netlists, and the `arm_core` example uses its equivalence passes
to compare input and Naja-emitted netlists. Set `YOSYS` to the installed
`naja-bin/yosys` for those examples.

Memory validation disables Verilator's optional compiler cache through
`OBJCACHE`, so host ccache configuration cannot write outside a Bazel sandbox.
The checker accepts legacy `$mem` and current `$mem_v2` cells and integer or
binary-string clock masks for users running older tools locally. Memory validation
always requires Icarus (`iverilog` and `vvp`), Verilator, Yosys, and either GHDL or
NVC. Missing tools fail the suite; simulation and inference checks never skip
because a tool is absent.

The suite is registered separately as CTest `MemoryModels` and Bazel
`//test/nl/python/naja_wrapping:memory_models_tests`, and runs by default with
both full test suites. Run it locally with `ctest --test-dir build -R
'^MemoryModels$' --no-tests=error --output-on-failure` or `bazel test
//test/nl/python/naja_wrapping:memory_models_tests --test_env=PATH
--test_output=errors`. To run CMake tests without this suite, explicitly use
`ctest --test-dir build -E '^MemoryModels$'`. The Alpine and Rocky Linux packaging
builds use that exclusion: they validate packaging and Icarus-based tests without
installing the full HDL tool suite. Full memory validation runs in the CMake and
Bazel HDL CI jobs.

## Updating and exceptions

Choose a recent dated upstream snapshot and review its tool revisions. Update
the release date and each platform's SHA-256 from the GitHub release assets in
one repository change. Never automate a lookup of the latest release during CI.
The pin is part of the cache key. Run source/dump simulations and memory
inference with the new suite, and run common CMake/Bazel tests before claiming
build-path equivalence. Include Linux runtime verification in CI; a macOS run
does not validate the Linux archive.

Some external CPU regressions have their own explicit Verilator version/commit
pins in `pulp-sv-regress.yml`, `ibex-cheriot-cosim.yml`, `regress/sv/cases.yml`,
and `docker/Dockerfile.sv-sim`. `Dockerfile.regress` is a separate legacy recipe
with explicit Yosys/Verilator versions. Keep these exceptions explicit until
their full-system simulations pass with a replacement. They must not inherit
the host HDL tools or pull a mutable `latest` image. The CVA6 job builds the
checked-out simulation recipe with layer caching and a commit-specific local
image name. Publishing an image does not silently change the tested toolset.

The HDL archive does not pin OS build packages such as GCC, CMake, or ccache, nor
Python packages or RISC-V firmware toolchains. Those are separate toolchains;
this change controls the HDL validation binaries.

## Pinned NVC reference simulator

The shared `setup-hdl-tools` action also builds **NVC 1.23.1** from the
[upstream release archive](https://github.com/nickg/nvc/releases/tag/r1.23.1),
independently of OSS CAD Suite. `ci/setup_nvc.py` verifies its
SHA-256 (`6e3d1551a3fce8087c96daf9bb8a5514be68850f1c4a30a5e05b8ee2be03acdd`)
before extraction. No moving branch or package-manager NVC version is used.
The source release is identical on Linux and macOS. VITAL and the optional Tcl
shell are disabled; the LLVM code generator and standard VHDL libraries are
included.

Linux installs the host build dependencies `flex`, `llvm-dev`, `pkg-config`,
`zlib1g-dev`, `libffi-dev`, `libzstd-dev`, and `libdw-dev`. macOS uses Homebrew
`flex`, `llvm@21`, `pkgconf`, `zlib`, `libffi`, and `zstd`. These are build/runtime
dependencies, not unpinned HDL simulators. Their identities, compiler settings,
platform, and installation prefix participate in the separate NVC cache key.
The action exposes only NVC's bin directory and does not change the project's
compiler or global library environment.

Every installation and cache restore checks the NVC version, analyzes and
elaborates a VHDL-2008 design using IEEE packages, runs it, and checks its output
file. A failed simulation fails setup rather than enabling a test skip. This
makes the CMake NVC reference wrappers and the initialized-memory Python
reference check available in all jobs using the shared action. The standalone
`WordBitwiseNativeReference` GTest helper still skips without its reference-file
environment variable; `VHDLVectorReference` supplies that file and runs the
helper with NVC-generated data.

For local use, install the build dependencies and select an LLVM installation:

```sh
python3 ci/setup_nvc.py --install-dir /tmp/naja-nvc --llvm-config /path/to/llvm-config
export PATH="/tmp/naja-nvc/bin:$PATH"
```

`--archive /path/to/nvc-1.23.1.tar.gz` enables the same build offline, with checksum
verification. Use a fresh install directory after changing the pin or build
environment. NVC installs remain local test tools, outside Naja packages.
