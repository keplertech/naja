<!-- SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS> -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# CVDP SystemVerilog frontend regression

Loads the RTL shipped in the prompts of the NVIDIA
[CVDP benchmark](https://github.com/NVlabs/cvdp_benchmark)
([dataset](https://huggingface.co/datasets/nvidia/cvdp-benchmark-dataset)) through the najaeda
SystemVerilog frontend, and reports which designs load.

The dataset is **not** stored in this repository. It is downloaded at a pinned revision and checked
against SHA-256 digests (see `REVISION` and `FILES` in `cvdp_benchmarks.py`). Its datapoints carry
mixed licenses, so only summaries (`summary.json`, `summary.md`) are published by CI, never RTL.

## Selection

- Every datapoint whose prompt context contains RTL under `rtl/` (testbenches under `verif/` are
  ignored). cid002 (RTL completion) is skipped: its modules are incomplete on purpose.
- The top is the harness `TOPLEVEL`. When it is not defined in the provided RTL (spec-to-RTL tasks
  where the module is to be written), the datapoint is reported as `no_top` and excluded from the rate.
- Explicit `VERILOG_SOURCES` entries for the selected `rtl/` files compile in harness order,
  including `.vh` and `.svh` files used as standalone compilation inputs. Project-root prefixes
  such as `/code/` are mapped to the supplied context files. Remaining `.v` and `.sv` files
  follow in sorted order. Unlisted headers remain include-only; files outside the selected
  RTL and unavailable files are not added. The runner parses source lists without executing
  shell commands or expanding environment variables.

## Gating

`cvdp_baseline.json` lists the datapoints that are expected to load. A listed datapoint that no
longer loads fails the run; newly loading datapoints are reported so the baseline can be refreshed.
`--update-baseline` only keeps passes faster than a third of `--timeout`, to keep CI stable.

## Running locally

```sh
export PYTHONPATH=<build>/test/najaeda   # najaeda package with naja.so
python3 regress/cvdp/cvdp_benchmarks.py --jobs 8 --timeout 180
python3 regress/cvdp/cvdp_benchmarks.py --case gcd_0038 --work /tmp/cvdp-work   # keep RTL and logs
python3 regress/cvdp/cvdp_benchmarks.py --update-baseline                       # refresh the baseline
python3 -m unittest discover -s regress/cvdp/tests                               # offline runner tests
```

CI: `.github/workflows/cvdp-sv-regress.yml` (pull requests touching the frontend, pushes to main,
nightly, manual dispatch).
