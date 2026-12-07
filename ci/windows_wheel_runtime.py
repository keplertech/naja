# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

"""Repair Windows wheels against the redistributable of their actual compiler.

Use public delvewheel commands. Private VCRUNTIME names avoid both delvewheel's
Python-runtime exclusion and reuse of an older DLL already loaded by Python.
The UCRT remains an operating-system dependency.
"""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


MANIFEST = "_windows_runtime.json"
PRIVATE_PREFIX = "najaeda_"
CRT = re.compile(r"(?:msvcp140\w*|vcruntime140\w*|concrt140)\.dll", re.I)


def pe_info(path):
    import pefile

    with pefile.PE(str(path)) as pe:
        version = None
        if hasattr(pe, "VS_FIXEDFILEINFO"):
            fixed = pe.VS_FIXEDFILEINFO[0]
            version = [fixed.FileVersionMS >> 16, fixed.FileVersionMS & 65535,
                       fixed.FileVersionLS >> 16, fixed.FileVersionLS & 65535]
        imports = []
        for table in ("DIRECTORY_ENTRY_IMPORT", "DIRECTORY_ENTRY_DELAY_IMPORT"):
            imports.extend(entry.dll.decode("ascii").lower()
                           for entry in getattr(pe, table, []))
        return {"version": version, "imports": imports,
                "machine": pe.FILE_HEADER.Machine,
                "toolset": (pe.OPTIONAL_HEADER.MajorLinkerVersion,
                            pe.OPTIONAL_HEADER.MinorLinkerVersion)}


def select_runtime(compiler, minimum):
    # cl.exe is under VC/Tools/MSVC/<version>/bin/Host*/<arch>.
    vc = next((p for p in compiler.parents if p.name.lower() == "vc"), None)
    if vc is None:
        raise RuntimeError(f"Not a Visual C++ compiler path: {compiler}")
    toolset = next(p.name for p in compiler.parents
                   if p.parent.name.lower() == "msvc" and p.parent.parent.name.lower() == "tools")
    toolset_version = tuple(map(int, toolset.split(".")))
    candidates = []
    for directory in (vc / "Redist" / "MSVC").glob("*/x64/Microsoft.VC*.CRT"):
        # Compare package versions as well as each DLL's toolset family. DLL
        # servicing versions can differ within one Microsoft runtime package.
        release = directory.parent.parent.name
        if not re.fullmatch(r"\d+(?:\.\d+)+", release):
            continue
        if tuple(map(int, release.split("."))) < toolset_version:
            continue
        files = sorted(p for p in directory.iterdir() if CRT.fullmatch(p.name))
        names = {p.name.lower() for p in files}
        if not {"msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll"} <= names:
            continue
        infos = [pe_info(p) for p in files]
        if any(i["machine"] != 0x8664 or not i["version"] or
               tuple(i["version"][:2]) < tuple(minimum) for i in infos):
            continue
        candidates.append((min(tuple(i["version"]) for i in infos), str(directory), files))
    if not candidates:
        raise RuntimeError(f"No x64 MSVC redistributable >= {minimum} under {vc}")
    return max(candidates)[2]


def validate_loaded_runtime(manifest, modules, package):
    """Check Naja's private runtime; Python's original VCRUNTIME may coexist."""
    from pathlib import PureWindowsPath

    library = PureWindowsPath(str(package)).parent / "najaeda.libs"
    loaded = {m["Name"].lower(): m for m in modules}
    if not any(n.startswith(PRIVATE_PREFIX + "vcruntime140-") for n in manifest["dlls"]):
        raise RuntimeError("Private VCRUNTIME is missing from the wheel manifest")
    for name, version in manifest["dlls"].items():
        module = loaded.get(name.lower())
        if module is None:
            raise RuntimeError(f"Wheel runtime DLL was not loaded: {name}")
        if PureWindowsPath(module["Path"]).parent != library:
            raise RuntimeError(f"Wheel runtime DLL loaded outside {library}: {module}")
        if module["Version"] != version or tuple(version[:2]) < tuple(manifest["minimum"]):
            raise RuntimeError(f"Incompatible loaded runtime DLL: {module}; expected {version}")


def run(module, *args, env=None):
    subprocess.run([sys.executable, "-m", module, *map(str, args)], check=True, env=env)


def patch_imports(path, aliases):
    changes = []
    for name in sorted(set(pe_info(path)["imports"]) & aliases.keys()):
        changes.extend(["-change", name, aliases[name]])
    if changes:
        run("delvewheel", "replace-needed", *changes, path)


def pack(root, output):
    output.mkdir(parents=True, exist_ok=True)
    run("wheel", "pack", root, "--dest-dir", output)
    return next(output.glob("*.whl"))


def repair(wheel, destination, build, dependencies):
    compiler_files = sorted(build.glob("**/CMakeCXXCompiler.cmake"))
    compilers = set()
    for file in compiler_files:
        match = re.search(r'set\(CMAKE_CXX_COMPILER "([^"]+)"\)', file.read_text(encoding="utf-8"))
        if match:
            compilers.add(match[1])
    if len(compilers) != 1:
        raise RuntimeError(f"Expected one build compiler under {build}: {compilers}")
    compiler = Path(compilers.pop())
    compiler_version = pe_info(compiler)["version"]
    if compiler.name.lower() != "cl.exe" or not compiler_version or compiler_version[0] != 19:
        raise RuntimeError(f"Unsupported compiler: {compiler}")
    minimum = (14, compiler_version[1])
    with tempfile.TemporaryDirectory(prefix="naja-wheel-") as temporary:
        work = Path(temporary)
        unpacked = work / "unpacked"
        run("wheel", "unpack", wheel, "--dest", unpacked)
        root, = unpacked.iterdir()
        binaries = sorted(p for p in root.rglob("*") if p.suffix.lower() in {".pyd", ".dll", ".exe"})
        dependency_dlls = sorted(p for p in dependencies.glob("*.dll") if not CRT.fullmatch(p.name))
        if not dependency_dlls:
            raise RuntimeError(f"No dependency DLLs found under {dependencies}")
        for binary in binaries + dependency_dlls:
            info = pe_info(binary)
            if info["machine"] != 0x8664:
                raise RuntimeError(f"Expected x64 binary: {binary}")
            minimum = max(minimum, info["toolset"])
        runtime = select_runtime(compiler, minimum)
        print(f"Compiler: {compiler}; minimum runtime: {minimum}; CRT: {runtime[0].parent}", flush=True)
        stage = work / "dlls"
        stage.mkdir()
        # Stage dependency DLLs too: their VCRUNTIME imports must be rewritten.
        for source in dependency_dlls:
            shutil.copy2(source, stage / source.name)
        for source in runtime:
            shutil.copy2(source, stage / source.name)
        aliases = {p.name.lower(): PRIVATE_PREFIX + p.name.lower()
                   for p in runtime if p.name.lower().startswith("vcruntime")}
        for binary in binaries + sorted(stage.glob("*.dll")):
            patch_imports(binary, aliases)
        for old, new in aliases.items():
            source = next(p for p in stage.iterdir() if p.name.lower() == old)
            source.rename(stage / new)
        prepared = pack(root, work / "prepared")
        # No fallback to Java, ImageMagick or any other incidental runner DLLs.
        environment = os.environ.copy()
        environment["PATH"] = str(stage)
        run("delvewheel", "repair", "-v", "--ignore-existing", "--analyze-existing",
            "--analyze-existing-exes", "--with-mangle", "--include-imports",
            "--add-path", stage, "-w", work / "repaired", prepared, env=environment)
        repaired, = (work / "repaired").glob("*.whl")
        run("wheel", "unpack", repaired, "--dest", work / "verified")
        final, = (work / "verified").iterdir()
        dlls = {}
        for binary in sorted(final.rglob("*")):
            if binary.suffix.lower() not in {".dll", ".pyd", ".exe"}:
                continue
            info = pe_info(binary)
            if any(CRT.fullmatch(name) for name in info["imports"]):
                raise RuntimeError(f"Unisolated MSVC runtime import in {binary}: {info['imports']}")
            if binary.parent.name == "najaeda.libs" and (
                    binary.name.lower().startswith(PRIVATE_PREFIX + "vcruntime") or
                    binary.name.lower().startswith(("msvcp140-", "msvcp140_", "concrt140-"))):
                version = info["version"]
                if not version or tuple(version[:2]) < minimum:
                    raise RuntimeError(f"Incompatible runtime: {binary}: {version}")
                dlls[binary.name.lower()] = version
        if not any(n.startswith(PRIVATE_PREFIX + "vcruntime140-") for n in dlls):
            raise RuntimeError("Private VCRUNTIME was not bundled")
        (final / "najaeda" / MANIFEST).write_text(
            json.dumps({"minimum": minimum,
                        "redistributable": runtime[0].parent.parent.parent.name,
                        "dlls": dlls}, indent=2) + "\n", encoding="utf-8")
        pack(final, destination)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("wheel", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--dependencies", type=Path, required=True)
    args = parser.parse_args()
    repair(args.wheel, args.destination, args.build, args.dependencies)
