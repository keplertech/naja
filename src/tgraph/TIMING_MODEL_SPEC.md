<!-- SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS> -->
<!-- SPDX-License-Identifier: Apache-2.0 -->

# Naja netlist timing model: requirements and specification

Status of this document: December 2026
Author: Christophe Alexandre (Keplertech)

## 1. Why this document

Naja needs a netlist timing model built inside the SNL framework. The idea is
a two-layer design: a high-level analysis core with multithreaded computation,
and a detailed layer tied to SNL, so that the model can work with different
flows and libraries and cover the key timing metrics.

This document gives the requirements and the specification for that work. It
explains what we are building and why, how the pieces fit together, what each
piece must do to be considered done, and what is still open. Where some code
already exists, I mention it so the spec stays grounded in reality, but the
point here is the specification, not a claim that the implementation is
finished.

## 2. Goal and scope

The Naja timing engine is meant to be an analysis engine that other Naja
algorithms and tools build on. It is not meant to be a standalone timing tool
competing with full sign-off STA tools.

Concretely, it has to serve three kinds of clients:

- **kepler-formal**: to compare designs with multiple clocks, the equivalence
  checker needs to know the clock domain of every sequential element in the
  netlist.
- **najaeda**: the Python API exposes the engine directly to users and to the
  tools they write.
- **naja-scope**: provides a simpler, higher-level API on top of it, aimed at
  AI agents exploring a design.

Because of that, the first priority is not numbers on paths. It is structure:
clock domain crossing (CDC) and reset domain crossing (RDC) information,
exposed as an API that tools and users can query.

The second step is to build a classic STA-style graph on top of the same
structure, constructed quickly from SNL through DNL, with multithreaded
construction and a first level of STA (delay propagation, arrival and required
times, slack). Clock and reset domain analysis remains the main use for this
first round.

## 3. Starting point

Naja already knows how leaf cells behave. The `SNLDesignModeling` API stores,
for each primitive or blackbox, which inputs influence which outputs, which
pins are clocks, how data relates to clocks, and similar information. It is
filled either by the Liberty parser or from Python through the naja API.

What is missing is the layer that connects all those leaf models together
following the netlist, so that questions can be asked about the design as a
whole. That is the timing graph: leaf elements become nodes, the netlist
connectivity becomes edges, and analysis algorithms run on the result.

## 4. Architecture

The design has two layers.

### Layer 1: the analysis core (generic, not tied to SNL)

- **`TGraph`**: the graph itself. Nodes, edges, clocks and capture
  relationships. It knows nothing about how a particular netlist database is
  organised.
- **`TClockPropagator`**: works out where each clock waveform comes from and
  which launch and capture domains apply to each element. Sequential
  boundaries, data dependencies and recognised clock-gating control are
  handled as separate views over the same graph.
- **`TConstantPropagator`**: gives a view of the data paths that takes
  constants into account (tied pins, for instance).
- **`TStaticTimingAnalysis`**: the numerical kernel. Given delays on edges and
  constraints at the boundaries, it computes min/max path delays, arrival
  times, required times and setup/hold slack. It runs serially or in
  parallel. The delays and constraints are supplied per analysis, so the
  graph and the primitive models are never modified by a timing run.

### Layer 2: the SNL implementation layer

- **`SNLDesignModeling`** (already exists, improved continuously): describes
  primitive and blackbox behaviour in terms of SNL bit terminals:
  combinational input-to-output dependencies, input-to-clock and
  clock-to-output relationships, pin roles and active levels. When a model
  depends on parameters, the right one is picked per instance. Liberty, C++
  declarations and Python primitive libraries all feed this one model.
- **`TSNLGraphConstructor`**: builds a `TGraph` from a processed DNL view of an
  SNL design. Each node is identified by its hierarchical occurrence, so two
  instances of the same model are always two distinct nodes. Nodes keep a
  link back to the SNL objects they come from. Inout pins are split into a
  driving side and a loading side. Anything the constructor cannot model, or
  can only approximate, is reported explicitly instead of being silently
  dropped.

### Ownership and lifetime rules

- The graph points to SNL objects, so those objects must outlive it.
- After an edit that changes the netlist, the analysis must be rebuilt. The
  Python API owns its analysis context and refuses queries on a stale one.
- Primitive models must be fully declared before several threads read them.
  Reading in parallel is supported; modifying models while other threads read
  them is not.

The C++ contract of the numerical kernel, with an example, is in
[README.rst](README.rst).

## 5. Requirements

Each requirement has an acceptance criterion (what "done" means) and a short
note on where things stand today.

### R1. Shared primitive model

- **Done when:** arcs, pin roles, active levels and parameter-based model
  selection can be queried in the same way from C++ and from the Python API.
- **Today:** in place (`SNLDesignModeling` and its tests).

### R2. Library integration

- **Done when:** Liberty and Python primitive definitions populate the same
  model, and anything they cannot express is visible to the caller instead of
  being hidden.
- **Today:** structural dependencies are supported. Conditional timing
  information from Liberty is not fully kept yet.

### R3. Hierarchical connectivity

- **Done when:** repeated hierarchy, buses, aliases, inouts and nets with
  several drivers are all represented with distinct occurrences and a defined
  behaviour.
- **Today:** implemented in `TSNLGraphConstructor`, with unit tests for the
  modelled cases and for coverage-report entries.

### R4. Clocks, resets and sequential behaviour (CDC/RDC)

- **Done when:** primary and generated clocks, resets, launch/capture domains
  and the supported clock-gate styles have a clear meaning. Loops and domains
  that cannot be resolved are reported as problems, never quietly given a
  "valid" answer.
- **Today:** implemented for the documented subset, exercised by graph,
  constructor and Python tests. On the reset side, reset domains can be
  declared and queried, and the Python tests cover synchronous and vector
  resets, a crossing between two asynchronous reset domains, reset
  synchronizers and reset gating.

### R5. Query interface

- **Done when:** a user can ask for clocks, endpoints, fan-in/fan-out cones,
  coverage and diagnostics without having to handle internal graph
  identifiers.
- **Today:** available in the raw Python API (section 6).

### R6. Determinism

- **Done when:** running the same inputs in the same order gives the same
  identities and the same results, across processes and across a save and
  reload of the design.
- **Today:** covered by the repository-wide determinism suite. Results should
  be recorded per revision rather than assumed from the fact that the tests
  exist.

### R7. Persistence

- **Done when:** primitive models saved in the native format (DB0) come back
  identical after loading them through NajaIF in a fresh process. Any extra
  timing data that needs to be saved gets its own explicit format support.
- **Today:** DB0 reconstruction works. Analysis caches and arbitrary user
  annotations are not saved, and are not expected to be.

### R8. Multithreading

- **Done when:** parallel runs give exactly the same results as serial runs,
  and scaling has been measured on representative designs.
- **Today:** DNL already uses TBB. The numerical kernel has serial and TBB
  versions that are tested against each other. Graph construction and clock
  propagation are still serial, and scaling measurements are still to be
  done.

### R9. Numerical timing

- **Done when:** cell and net delays, rise/fall transitions, arrival and
  required times, and setup/hold slack are defined and checked, with explicit
  units and corners.
- **Today:** the C++ kernel computes min/max delay, arrival, required time and
  slack from delays supplied by the caller, within one timing context. Still
  to do: loading delays from libraries, handling transitions, building clocks
  and checks automatically, and exposing all of it through SNL and Python.

### R10. Test coverage

- **Done when:** line and branch coverage are measured on a clearly defined
  set of production files, with the revision and commands recorded, and
  remaining gaps explained. Target is 100%.
- **Today:** C++ and Python test suites exist. No coverage figure is claimed
  until it has been measured.

### R11. Build systems

- **Done when:** CMake and Bazel builds of the same sources behave the same on
  the common tests.
- **Today:** both build the timing graph targets. Matching test results still
  need to be recorded.

## 6. How users will use it

From Python, through `najaeda.naja`:

1. declare clocks (and resets),
2. call `SNLDesign.analyzeTiming()`,
3. query occurrences, domains, cones and diagnostics.

The current analysis returns structural and clock-domain information. Note
that classifying an endpoint as a "setup endpoint" is a structural
classification, not a numerical setup check. When an element shows up as
"opaque" in the coverage report, it means the engine could not establish its
full behaviour, so results through that element should be read with care.

The raw API reference documents the primitive declarations, clock and reset
declarations, occurrence queries, cache invalidation, supported clock gates
and diagnostic records, with runnable examples. It lives in the repository at
[raw_api.rst](../najaeda/najaeda/docs/source/raw_api.rst) and is published at
<https://najaeda.readthedocs.io/en/latest/raw_api.html>.

## 7. Verification plan

### Tests to run

- graph and SNL constructor suites in [test/tgraph/](../../test/tgraph/)
- modelling tests in
  [SNLDesignModelingTest0.cpp](../../test/nl/snl/decorators/SNLDesignModelingTest0.cpp)
- Liberty tests in [test/nl/formats/liberty/](../../test/nl/formats/liberty/)
- Python tests `test_snldesign_modeling.py` and `test_timing_analysis.py` in
  [test/nl/python/naja_wrapping/](../../test/nl/python/naja_wrapping/)
- Python primitive-library tests (for example
  [test_najaeda_custom_primitives.py](../../test/najaeda/test_najaeda_custom_primitives.py)),
  when those models change
- the determinism suite
  ([test_najaeda_determinism.py](../../test/najaeda/test_najaeda_determinism.py)),
  when creation or traversal order changes
- fresh-process save/reload tests, when primitive capabilities change

### Coverage

Instrument the selected code and collect counters from the tests above. Files
that are never executed must still count. Report separately for the graph
core, the SNL adapter, primitive modelling and the Python bindings. Record
line, function and branch figures, the compiler and coverage tool versions,
any exclusions, test results and the exact revision.

### Numerical timing, once implemented

- small examples whose results are calculated by hand
- rising and falling transitions
- several corners
- sequential constraints
- missing or invalid model data
- comparison with an independent open-source STA tool on a synthetic library
  and netlist that can be redistributed (the reference tool is still to be
  chosen)
- same results serial vs parallel, with different thread counts
- benchmarks that state design size, hardware, runtime and memory

## 8. Open decisions before the numerical part

These need to be settled before the numerical side is implemented:

- Which timing metrics and checks are needed, and which ones define "done"
  for the numerical part.
- Units, precision, min/max corners, slew and load interpolation, net delay
  assumptions, conditional arcs, and how missing data is reported.
- How numerical arcs and constraints are represented, their public API, and
  whether they need to be saved. The existing structural arcs do not carry
  delay values, so the primitive model will need to grow; that change should
  be discussed before it is made.
- Where the boundary for parallel scheduling sits, how long inputs must stay
  unchanged, how parallel results are combined deterministically, and what
  performance targets we measure against.

None of these block the structural part. The CDC/RDC API and its tests are
useful on their own while these choices are being made.
