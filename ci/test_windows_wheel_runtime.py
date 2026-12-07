# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

import copy
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch

from windows_wheel_runtime import patch_imports, pe_info, select_runtime, validate_loaded_runtime


class WindowsWheelRuntimeTest(unittest.TestCase):
    def setUp(self):
        self.package = r"C:\env\Lib\site-packages\najaeda"
        self.name = "najaeda_vcruntime140-0123456789abcdef.dll"
        self.version = [14, 52, 37029, 0]
        self.manifest = {"minimum": [14, 52], "dlls": {self.name: self.version}}
        self.modules = [{"Name": self.name.upper(), "Version": self.version,
                         "Path": rf"C:\env\Lib\site-packages\najaeda.libs\{self.name}"}]

    def test_python_older_vcruntime_can_coexist(self):
        self.modules.append({"Name": "VCRUNTIME140.dll", "Version": [14, 29, 30139, 0],
                             "Path": r"C:\Python310\VCRUNTIME140.dll"})
        validate_loaded_runtime(self.manifest, self.modules, self.package)

    def test_wrong_version_fails(self):
        self.modules[0]["Version"] = [14, 40, 33810, 0]
        with self.assertRaisesRegex(RuntimeError, "Incompatible loaded runtime"):
            validate_loaded_runtime(self.manifest, self.modules, self.package)

    def test_runtime_below_build_floor_fails_even_if_manifest_matches(self):
        self.manifest["minimum"] = [14, 53]
        with self.assertRaisesRegex(RuntimeError, "Incompatible loaded runtime"):
            validate_loaded_runtime(self.manifest, self.modules, self.package)

    def test_foreign_dll_with_same_name_and_version_fails(self):
        self.modules[0]["Path"] = rf"C:\unrelated\{self.name}"
        with self.assertRaisesRegex(RuntimeError, "loaded outside"):
            validate_loaded_runtime(self.manifest, self.modules, self.package)

    def test_missing_private_runtime_fails(self):
        with self.assertRaisesRegex(RuntimeError, "was not loaded"):
            validate_loaded_runtime(self.manifest, [], self.package)

    @unittest.skipUnless(sys.platform == "win32", "requires Windows runtime DLLs")
    def test_private_vcruntime_loads_alongside_python_runtime(self):
        import ctypes

        # Exercise actual PE rewriting and Windows loading with independently
        # named copies of the interpreter's runtime, without changing Python.
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            aliases = {name: "najaeda_" + name for name in
                       ("vcruntime140.dll", "vcruntime140_1.dll")}
            for old, new in aliases.items():
                source = next(p for p in Path(sys.base_prefix).glob("*.dll")
                              if p.name.lower() == old)
                shutil.copy2(source, directory / new)
            target = directory / aliases["vcruntime140_1.dll"]
            patch_imports(target, aliases)
            imports = pe_info(target)["imports"]
            self.assertNotIn("vcruntime140.dll", imports)
            self.assertIn("najaeda_vcruntime140.dll", imports)
            library = ctypes.WinDLL(str(target))
            ctypes.windll.kernel32.FreeLibrary.argtypes = [ctypes.c_void_p]
            self.assertTrue(ctypes.windll.kernel32.FreeLibrary(library._handle))

    def test_selects_complete_compatible_runtime_from_compiler_installation(self):
        with tempfile.TemporaryDirectory() as temporary:
            vc = Path(temporary) / "VC"
            compiler = vc / "Tools/MSVC/14.52.37025/bin/Hostx64/x64/cl.exe"
            infos = {}
            for release, version, machine in [
                    ("14.9.1", [14, 9, 1, 0], 0x8664),
                    ("14.52.37030", [14, 52, 37030, 0], 0x8664),
                    ("14.53.1", [14, 53, 1, 0], 0x8664),
                    ("14.54.1", [14, 54, 1, 0], 0xAA64)]:
                directory = vc / f"Redist/MSVC/{release}/x64/Microsoft.VC145.CRT"
                directory.mkdir(parents=True)
                for name in ("msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll"):
                    file = directory / name
                    file.touch()
                    infos[file] = {"version": version, "machine": machine}
            # A directory with one current DLL and stale siblings is rejected.
            mixed = copy.deepcopy(infos)
            for file in mixed:
                if "14.53.1" in str(file) and file.name == "vcruntime140_1.dll":
                    mixed[file]["version"] = [14, 29, 1, 0]
            with patch("windows_wheel_runtime.pe_info", side_effect=infos.__getitem__):
                selected = select_runtime(compiler, (14, 52))
                self.assertEqual(selected[0].parent.parts[-3], "14.53.1")
                with self.assertRaisesRegex(RuntimeError, "No x64 MSVC redistributable"):
                    select_runtime(compiler, (14, 55))
            with patch("windows_wheel_runtime.pe_info", side_effect=mixed.__getitem__):
                selected = select_runtime(compiler, (14, 52))
                self.assertEqual(selected[0].parent.parts[-3], "14.52.37030")


if __name__ == "__main__":
    unittest.main()
