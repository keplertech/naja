<!-- SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS> -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# najaeda

[![PyPI version](https://img.shields.io/pypi/v/najaeda)](https://pypi.org/project/najaeda/)
[![Apache 2.0 License](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](https://opensource.org/licenses/Apache-2.0)
[![Join the Matrix chat](https://img.shields.io/badge/Matrix-Join%20Chat-success?logo=matrix)](https://matrix.to/#/#naja:fossi-chat.org)

---

**najaeda** is a Python package for loading, elaborating, navigating, editing,
and analysing hardware designs from gate-level Verilog netlists to large
SystemVerilog RTL cores.

```python
from najaeda import netlist

# Load a gate-level Verilog design with a Liberty standard-cell library
netlist.load_liberty(['NangateOpenCellLibrary.lib'])
top = netlist.load_gate_level_verilog('my_design.v')

# Navigate the hierarchy
for inst in top.get_child_instances():
    print(f'{inst.get_name()} → {inst.get_model_name()}')

# Flat connectivity across hierarchy boundaries
for iterm in top.get_term('clk').get_equipotential().get_inst_terms():
    print(iterm)

# Edit: rename, reconnect, delete
top.get_net('old_name').set_name('new_name')
```

## What you can do

- **Load** gate-level Verilog netlists and elaborate supported
  Verilog/SystemVerilog RTL, with or without Liberty standard-cell libraries.
  Experimental [VHDL loading](https://najaeda.readthedocs.io/en/latest/loading.html#vhdl)
  supports a bounded, two-state RTL subset. The loader rejects multiple drivers
  and general event-driven processes.
- **Navigate** hierarchy, nets, and ports at any level of detail —
  instance-by-instance or flat via equipotentials
- **Edit** netlists: rename instances and nets, disconnect and reconnect
  signals, delete logic
- **Analyse** designs with the visitor API and export results to pandas
  for further processing or visualisation

## Installation

```bash
pip install najaeda
```

For the optional [schematic viewer](https://github.com/keplertech/naja-schematic),
run `pip install "najaeda[schematic]"`. In a notebook, use
`from najaeda.schematic import show; show()` to display the currently loaded design.
Without a display, `from najaeda.schematic import export_svg` draws part of it to a file
(`export_svg(["u1"], "u1.svg")`).

Requires Python 3.10 or later. Pre-built wheels are published for:

* Linux x86_64 and AArch64 (`manylinux_2_28`; glibc 2.28 or later)
* macOS Apple Silicon (arm64), macOS 11 or later
* Windows x86_64

The release matrix includes wheels for free-threaded CPython 3.14 and 3.15 on
all four platforms. The native extension uses the GIL.

## Use with an AI agent

Install [naja-scope](https://github.com/keplertech/naja-scope) to let an
MCP-compatible agent explore the design hierarchy and trace signal drivers.

```bash
pip install naja-scope
```

To edit the netlist, use najaeda in Python as shown above.

## Building from a checkout

Initialize the submodules, install the native build dependencies (including Flex
and Bison), then run `python -m pip wheel .`. Parser-source selection is automatic:
a Git checkout generates the Verilog parser, while release source distributions
with bundled generated parser files use those files. An explicit
`-C cmake.define.PREGENERATED_PARSER_SOURCES=ON` or `OFF` still overrides the
selection; `ON` requires the bundled files to exist.

## Tutorials

Six hands-on notebooks — open any of them in Google Colab with no local
install needed:

| # | Topic | Colab |
| --- | --- | --- |
| 1 | Getting started — load Verilog, navigate hierarchy, visualize | [![Open in Colab](https://colab.research.google.com/assets/colab-badge.svg)](https://colab.research.google.com/github/keplertech/naja/blob/main/tutorials/notebooks/01_getting_started.ipynb) |
| 2 | Liberty primitives — load a synthesised design with standard cells | [![Open in Colab](https://colab.research.google.com/assets/colab-badge.svg)](https://colab.research.google.com/github/keplertech/naja/blob/main/tutorials/notebooks/02_liberty_primitives_design.ipynb) |
| 3 | Editing a netlist — rename, disconnect, reconnect, delete | [![Open in Colab](https://colab.research.google.com/assets/colab-badge.svg)](https://colab.research.google.com/github/keplertech/naja/blob/main/tutorials/notebooks/03_editing_a_netlist.ipynb) |
| 4 | SystemVerilog elaboration — load and browse an elaborated SV design | [![Open in Colab](https://colab.research.google.com/assets/colab-badge.svg)](https://colab.research.google.com/github/keplertech/naja/blob/main/tutorials/notebooks/04_systemverilog_elaborated_netlist.ipynb) |
| 5 | ibex RISC-V core — explore a real-world SV core, collect module stats | [![Open in Colab](https://colab.research.google.com/assets/colab-badge.svg)](https://colab.research.google.com/github/keplertech/naja/blob/main/tutorials/notebooks/05_ibex_riscv_core.ipynb) |
| 6 | Fanout analysis — compute fanout for every net, trace drivers, export to pandas | [![Open in Colab](https://colab.research.google.com/assets/colab-badge.svg)](https://colab.research.google.com/github/keplertech/naja/blob/main/tutorials/notebooks/06_fanout_analysis.ipynb) |

## Links

- [API documentation](https://najaeda.readthedocs.io/en/latest/)
- [GitHub repository](https://github.com/keplertech/naja)
- [Issue tracker](https://github.com/keplertech/naja/issues)
- [Matrix chat](https://matrix.to/#/#naja:fossi-chat.org)
- [contact@keplertech.io](mailto:contact@keplertech.io)

## License

Apache License 2.0.
See the [LICENSE](https://github.com/keplertech/naja/blob/main/LICENSE) file for details.
