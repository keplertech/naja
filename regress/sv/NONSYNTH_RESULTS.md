<!--
SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
SPDX-License-Identifier: Apache-2.0
-->

# Non-synthesizable SystemVerilog in the Naja loader

Naja can load RTL with selected startup checks, simulation tasks and assertions.
It rejects common testbench drivers such as a free-running clock, timed stimulus
and a process that waits for an event. A successful load can still lose behavior.

## Findings

- **Timing.** The loader warned about the two procedural delays it discarded.
  The continuous assignment `assign #3 y = d;` loaded silently. Its design hash
  matched the undelayed control, and both Verilog exports contained `assign y = d;`.
- **Assertions.** With default options, the concurrent assertion produced a warning
  and the immediate assertion in `always_comb` disappeared silently. With
  `preserve_assertions=True`, both examples retained property text and signal
  connections. This measures source capture. [Assertion loading guide](../../src/najaeda/najaeda/docs/source/loading.rst#systemverilog-concurrent-assertions)
- **Startup checks.** A passing constant assertion loaded silently. A failing
  assertion stopped the load. The two plusarg guards show that Naja assumes
  simulator arguments are absent. The `translate_off` region also loaded silently.
- **Simulation behavior.** A startup `$display` produced a warning. A clocked
  display, a final display and a final assignment to the output all disappeared
  silently. A reachable `$finish` or `$fatal` stopped the load.
- **Verification objects.** An unused class declaration loaded silently.
  Creating an object failed at the class handle, so the constrained-random
  case gives no independent result for the constraint solver.

## Method and reproduction

Run from the repository root with the Python interpreter used to build or
install najaeda. For a CMake build with the Python test environment already
prepared, the following command uses the interpreter recorded in the cache.

```sh
python_exe=$(sed -n 's/^_Python3_EXECUTABLE:INTERNAL=//p' build/CMakeCache.txt)
PYTHONPATH=build/test/najaeda "$python_exe" regress/sv/nonsynth_report.py
```

The [runner](nonsynth_report.py) prints the results section as Markdown. Each
case uses a fresh universe, default loader options and a temporary diagnostics
file. Only the two capture cases enable assertion preservation. Most probes
add one construct to a single flip-flop. The continuous assignment uses a
separate wire-to-wire control. The memory probes read two four-bit words
from a temporary file.

- **Preserved** means the expected instance parameter was present. The runner
  also checks the connected net names for the flip-flop and captured properties.
- **Ignored with warning** and **Silent** mean the top design content hash
  matched the control without the construct. The distinction comes from the
  diagnostics. A silent result can reflect deliberate filtering, a successful
  static check or lost behavior. The hash includes wiring and explicit
  parameters. [Content hash specification](../../docs/content_hash.md)
- **Rejected** identifies the loader exception and gives the first error.
  Naja reports unsupported errors under the `naja_unsupported_error` stage
  even when the record has warning severity.
- **Loaded** records the models in an existing fixture. These fixtures have
  no paired control. The synthetic and fixture counts describe these inputs
  only. **Review** flags an unexpected design difference or metadata mismatch.

The [constructor tests](../../test/nl/formats/systemverilog/frontend/SNLSVConstructorTestSimple.cpp)
and [Python tests](../../test/najaeda/test_najaeda_system_verilog.py) cover
additional variants. The [CVFPU UVM](cvfpu_simulation.py) and
[Serial Link](serial_link_simulation.py) regressions exercise generated hardware
with a simulator running the testbench. This report measures direct loading
and does not establish simulation equivalence or full language coverage.

## Results

Naja 0.8.14 · build `1f208741`

## Synthetic probes

**39 cases** · 6 Ignored with warning · 9 Silent · 18 Rejected by Naja · 1 Rejected by Slang · 5 Preserved

| Case | Outcome | Evidence |
|---|---|---|
| Concurrent assertion | Ignored with warning | `ignored_concurrent_assertion` |
| Immediate assertion in always_comb | Silent | Same design as control, no diagnostics |
| Passing startup assertion | Silent | Same design as control, no diagnostics |
| Failing startup assertion | Rejected by Naja | statically failed immediate assertion in configuration-check initial block |
| Startup display | Ignored with warning | `discarded_configuration_check_system_task_display` |
| Startup warning | Ignored with warning | `discarded_configuration_check_system_task_warning` |
| Final display | Silent | Same design as control, no diagnostics |
| Final assignment to q | Silent | Same design as control, no diagnostics |
| Clocked display | Silent | Same design as control, no diagnostics |
| Fatal if plusarg present | Silent | Same design as control, no diagnostics |
| Fatal if plusarg absent | Rejected by Naja | statically reachable $fatal in configuration-check initial block |
| Translate-off region | Silent | Same design as control, no diagnostics |
| Forked displays | Ignored with warning | `ignored_delay_control`, `discarded_configuration_check_system_task_display` |
| Reachable finish | Rejected by Naja | statically reachable $finish in configuration-check initial block |
| Reachable fatal | Rejected by Naja | statically reachable $fatal in configuration-check initial block |
| Waveform dump | Rejected by Naja | unsupported system task '$dumpfile' in configuration-check initial block |
| Monitor | Rejected by Naja | unsupported system task '$monitor' in configuration-check initial block |
| User task at startup | Rejected by Naja | user task or function call is not representable |
| Event control | Rejected by Naja | timing, event, or arbitrary runtime behavior in initial block is not representable |
| Cycle delay | Rejected by Naja | timing, event, or arbitrary runtime behavior in initial block is not representable |
| Wait | Rejected by Naja | timing, event, or arbitrary runtime behavior in initial block is not representable |
| Clock generator | Rejected by Naja | Unsupported statement while extracting sequential timing control (kind=ExpressionStatement, expected timed '@(...)' statement) |
| Timed stimulus | Rejected by Naja | initial assignment target is not lowered as a register |
| Force and release | Rejected by Naja | timing, event, or arbitrary runtime behavior in initial block is not representable |
| Class declaration | Silent | Same design as control, no diagnostics |
| Class instance | Rejected by Naja | Unsupported SystemVerilog type not representable in SNL for net/variable: obj in module 'top' |
| Constrained random | Rejected by Naja | Unsupported SystemVerilog type not representable in SNL for net/variable: obj in module 'top' |
| Random call | Rejected by Naja | Unsupported RHS in continuous assign in module 'top': Call width=32 |
| Covergroup | Rejected by Naja | Unsupported SystemVerilog type not representable in SNL for net/variable: cov in module 'top' |
| DPI call | Rejected by Naja | Unsupported RHS in continuous assign in module 'top': Call width=32 |
| Statement delay after clock edge | Ignored with warning | `ignored_delay_control` |
| Intra-assignment delay | Ignored with warning | `ignored_delay_control` |
| Blocking delay in always_ff | Rejected by Slang | always_ff procedures cannot have blocking timing controls |
| Continuous assignment delay | Silent | Same design as control, no diagnostics |
| Register initialization | Preserved | `naja_dff` `INIT = 1'b1` on `clk, d, q` |
| Concurrent assertion, capture enabled | Preserved | `naja_formal_property` `PROPERTY_TEXT = @(posedge clk) d &#124;=> q` on `clk, d, q` |
| Immediate assertion, capture enabled | Preserved | `naja_formal_property` `PROPERTY_TEXT = d` on `d` |
| `$readmemh` | Preserved | `naja_mem` `INIT = 8'b10100011` |
| `$readmemb` | Preserved | `naja_mem` `INIT = 8'b10100011` |

## Existing benchmarks

**5 cases** · 2 Loaded · 3 Rejected by Naja

| Case | Outcome | Evidence |
|---|---|---|
| [`seq_concurrent_assertion_ignored`](../../test/nl/formats/systemverilog/benchmarks/seq_concurrent_assertion_ignored/seq_concurrent_assertion_ignored.sv) | Loaded | `naja_dffsr`, ignored_concurrent_assertion |
| [`seq_timing_list_timed_assertion_supported`](../../test/nl/formats/systemverilog/benchmarks/seq_timing_list_timed_assertion_supported/seq_timing_list_timed_assertion_supported.sv) | Loaded | `naja_dffsr` |
| [`seq_timing_delay_unsupported`](../../test/nl/formats/systemverilog/benchmarks/seq_timing_delay_unsupported/seq_timing_delay_unsupported.sv) | Rejected by Naja | Unsupported statement while extracting sequential timing control (kind=Conditional, expected timed '@(...)' statement) |
| [`always_no_timing_no_clk_skipped`](../../test/nl/formats/systemverilog/benchmarks/always_no_timing_no_clk_skipped/always_no_timing_no_clk_skipped.sv) | Rejected by Naja | Unsupported statement while extracting sequential timing control (kind=Conditional, expected timed '@(...)' statement) |
| [`dynamic_unpacked_variables_ignored`](../../test/nl/formats/systemverilog/benchmarks/dynamic_unpacked_variables_ignored/dynamic_unpacked_variables_ignored.sv) | Rejected by Naja | Unsupported SystemVerilog type not representable in SNL for net/variable: decode_queue (dynamic unpacked array/queue/associative array) in module 'dynamic_unpacked_variables_ignored_top' |
