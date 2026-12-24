# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

"""Install the release wheels for one platform and exercise the native loader."""

import argparse
import json
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


SMOKE_TEST = """
from pathlib import Path

from najaeda import netlist

design = Path("smoke.v")
design.write_text("module smoke(input a, output y); assign y = a; endmodule\\n", encoding="utf-8")
top = netlist.load_gate_level_verilog(str(design))
assert top.get_model_name() == "smoke"
assert {term.get_name() for term in top.get_terms()} == {"a", "y"}
"""


def test_wheel(wheel: Path, code: str) -> None:
    version = f"{code[0]}.{code[1:]}"
    print(f"Installing and testing {wheel.name} with Python {version}", flush=True)
    with TemporaryDirectory() as workdir:
        venv = Path(workdir) / "venv"
        # A regular Python request can reuse a previously installed free-threaded interpreter.
        env = dict(os.environ, UV_PYTHON_INSTALL_DIR=str(Path(workdir) / "python"))
        subprocess.run(
            ["uv", "venv", "--managed-python", "--python", version, "--seed", str(venv)],
            cwd=workdir,
            env=env,
            check=True,
        )
        python = venv / ("Scripts/python.exe" if os.name == "nt" else "bin/python")
        pip = [str(python), "-I", "-m", "pip", "--isolated", "--disable-pip-version-check"]
        subprocess.run([*pip, "install", "--only-binary=:all:", str(wheel)], cwd=workdir, check=True)
        subprocess.run([*pip, "check"], cwd=workdir, check=True)
        subprocess.run([str(python), "-I", "-c", SMOKE_TEST], cwd=workdir, check=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("wheel_dir", type=Path)
    args = parser.parse_args()
    wheel_dir = args.wheel_dir.resolve()

    codes = json.loads(os.environ["WHEEL_PYTHONS"])
    wheels = set(wheel_dir.glob("*.whl"))
    jobs = []
    for code in codes:
        matches = list(wheel_dir.glob(f"najaeda-*-cp{code.removesuffix('t')}-cp{code}-*.whl"))
        if len(matches) != 1:
            parser.error(f"expected exactly one najaeda wheel for cp{code}, found {len(matches)}")
        jobs.append((matches[0], code))
        wheels.remove(matches[0])
    if wheels:
        parser.error("unexpected wheels: " + ", ".join(sorted(wheel.name for wheel in wheels)))
    if not jobs:
        parser.error("expected at least one wheel")

    for wheel, code in jobs:
        test_wheel(wheel, code)


if __name__ == "__main__":
    main()
