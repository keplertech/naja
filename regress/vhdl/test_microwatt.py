# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

"""Elaborate the Microwatt CPU or SoC from an upstream checkout."""

import argparse
import os
import re
import subprocess
from pathlib import Path

import naja


def source_list(makefile, variable):
    files = re.search(rf"^{variable}[ \t]*=[ \t]*(.+)$", makefile, re.MULTILINE)
    if files is None:
        raise ValueError(f"Missing {variable} in the Microwatt Makefile")
    return files[1].split()


def check_instances(design, names):
    for name in names:
        instance = design.getInstance(name)
        if instance is None or not instance.getModel().hasInstances():
            raise RuntimeError(f"{design.getName()} is missing elaborated instance {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkout", type=Path, help="path to the Microwatt checkout")
    parser.add_argument("--soc", action="store_true", help="elaborate the SoC configuration")
    args = parser.parse_args()
    root = args.checkout.resolve()
    makefile = (root / "Makefile").read_text(encoding="utf-8").replace("\\\n", " ")
    filenames = source_list(makefile, "core_files")
    # Microwatt adds the synthesis implementation of random in fpga_files.
    filenames.append("nonrandom.vhdl")
    top_name = "core"
    if args.soc:
        subprocess.run(["bash", "scripts/make_version.sh", "git.vhdl"], cwd=root, check=True)
        filenames.extend(source_list(makefile, "soc_files"))
        filenames.extend([
            "fpga/pp_fifo.vhd", "fpga/pp_soc_uart.vhd", "fpga/main_bram.vhdl",
            "dmi_dtm_dummy.vhdl",
        ])
        top_name = "microwatt_soc_probe"
    sources = [str(root / name) for name in filenames]
    if args.soc:
        sources.append(str(Path(__file__).resolve().with_name("microwatt_soc_probe.vhdl")))
        # The SoC's BRAM initializer opens its firmware relative to the process.
        os.chdir(root)

    universe = naja.NLUniverse.create()
    try:
        db = naja.NLDB.create(universe)
        top = db.loadVHDL(sources, top=top_name, diagnostics_report_path=None)
        if top is None or top.getName() != top_name:
            raise RuntimeError(f"Microwatt {top_name} did not elaborate")
        if args.soc:
            check_instances(top, ("dut",))
            check_instances(top.getInstance("dut").getModel(),
                            ("wishbone_arbiter_0", "syscon0", "xics_icp"))
        else:
            check_instances(top, ("fetch1_0", "execute1_0", "icache_0", "dcache_0", "writeback_0"))
        print(f"Elaborated Microwatt {top_name} from {len(sources)} VHDL sources")
    finally:
        universe.destroy()


if __name__ == "__main__":
    main()
