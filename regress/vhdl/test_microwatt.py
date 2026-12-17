# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

"""Elaborate the Microwatt CPU from an upstream checkout."""

import argparse
import re
from pathlib import Path

import naja


def core_source_paths(root):
    makefile = (root / "Makefile").read_text(encoding="utf-8").replace("\\\n", " ")
    core_files = re.search(r"^core_files[ \t]*=[ \t]*(.+)$", makefile, re.MULTILINE)
    if core_files is None:
        raise ValueError(f"Missing core_files in {root / 'Makefile'}")
    # Microwatt adds the synthesis implementation of random in fpga_files.
    filenames = core_files[1].split()
    filenames.append("nonrandom.vhdl")
    return [str(root / name) for name in filenames]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path, help="path to the Microwatt checkout")
    args = parser.parse_args()
    sources = core_source_paths(args.checkout)

    universe = naja.NLUniverse.create()
    try:
        db = naja.NLDB.create(universe)
        top = db.loadVHDL(sources, top="core", diagnostics_report_path=None)
        if top is None or top.getName() != "core":
            raise RuntimeError("Microwatt CPU top did not elaborate")
        for name in ("fetch1_0", "execute1_0", "icache_0", "dcache_0", "writeback_0"):
            instance = top.getInstance(name)
            if instance is None or not instance.getModel().hasInstances():
                raise RuntimeError(f"Microwatt core is missing elaborated instance {name}")
        print(f"Elaborated Microwatt core from {len(sources)} VHDL sources")
    finally:
        universe.destroy()


if __name__ == "__main__":
    main()
