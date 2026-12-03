.. SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
.. SPDX-License-Identifier: Apache-2.0

Numerical timing at graph level
===============================

``TStaticTimingAnalysis`` computes early/late arrival, minimum/maximum path
delay, setup/hold required times and slack over a ``TGraph`` data DAG.
It accepts numerical annotations directly from C++ callers. It has no delay
loader, Liberty characterization, SNL model decoration or Python binding.

Example
-------

All values below use nanoseconds; the engine does no unit conversion.

.. code-block:: cpp

   #include "TStaticTimingAnalysis.h"

   using namespace naja::TG;
   TGraph graph;
   auto source = graph.createNode(nullptr);
   auto sink = graph.createNode(nullptr);
   auto edge = graph.createEdge(source, sink, nullptr);

   TStaticTimingAnalysis::Inputs inputs;
   inputs.delays[edge] = {2.0, 5.0};
   inputs.arrivals[source] = {1.0, 2.0};
   inputs.required[sink] = {6.0, 4.0}; // setup deadline, hold lower bound
   auto result = TStaticTimingAnalysis::run(graph, inputs);
   const auto& timing = *result.nodes[sink];
   // timing.arrival: [3, 7]; timing.pathDelay: [2, 5]
   // timing.required.setup: 6; timing.required.hold: 4
   // timing.setupSlack: -1; timing.holdSlack: -1

Inputs and results
------------------

One run represents one caller-defined comparable timing context. All values
must use the same time unit and reference event. Analyze unrelated launch
clocks, corners and transition classes in separate runs. Each ordinary edge
has one scalar min/max delay interval for the run; there is no internal
rise/fall transition mapping or automatic clock-edge scheduling.

Provide a finite nonnegative delay interval with ``min <= max`` for every
enabled data edge, including connectivity and unreachable edges. Zero delays
are permitted only when explicitly supplied. Additional annotations on live
excluded edges are validated but unused. Missing annotations and invalid or
removed edge/node IDs raise ``std::invalid_argument``. Annotation maps belong
to the caller and must be rebuilt or updated after graph edits; numeric IDs
alone cannot detect that a removed slot has since been reused.

Explicit arrival intervals seed data roots only. Signed arrival offsets are
allowed. An arrival seed on a node with incoming data is an error; disable
upstream edges explicitly to analyze a bounded subgraph. Unseeded roots and
their unreached descendants have no arrival or path-delay result. An additional
unseeded root may feed a reached node: that node's extrema cover only seeded
paths, not an inferred timing value for the unseeded input. Callers must supply
every relevant launch/input boundary for complete timing analysis.

``Required::setup`` is an upper bound and ``Required::hold`` a lower bound;
either may be omitted and both may be signed. They may be declared at an
endpoint or an intermediate node. Local bounds combine with tighter downstream
bounds. Bounds are propagated even through unreachable nodes, but slack exists
only where both an arrival and its corresponding bound exist. A contradictory
setup/hold window is retained so violations remain visible.

``Result::nodes`` is a value snapshot indexed by the input graph's node slots.
Removed slots are ``nullopt``; each live slot contains a ``NodeTiming`` with
individually optional results. Zero is a valid result, distinct from absence.
No graph references or persistent annotations are retained by a result; later
runs or graph edits do not change it. After edits, its IDs describe the old
graph, not any replacement node with the same slot number.

Propagation
-----------

For eligible data edges u -> v:

.. code-block:: text

   early(v) = min(early(u) + delay_min(u,v))
   late(v)  = max(late(u)  + delay_max(u,v))
   setup_required(u) = min(setup_required(v) - delay_max(u,v))
   hold_required(u)  = max(hold_required(v)  - delay_min(u,v))
   setup_slack = setup_required - late
   hold_slack  = early - hold_required

Path-delay propagation uses zero at each explicit startpoint rather than its
arrival offset, then accumulates edge delays. Its extrema summarize all seeded
paths reaching that node. With several startpoints, the path-delay extrema and
arrival extrema can belong to different paths. There is no source-specific
path report or predecessor reconstruction in this increment.

Negative slack means a violation. If a node has several fanouts, setup selects
the smallest propagated upper bound while hold selects the largest lower bound.
These are aggregate bounds within the run's timing context, not separate
per-endpoint reports. Users needing distinct capture checks can run separate
constraint sets. Supply register-Q arrivals, clock-to-Q offsets and capture
deadlines explicitly; no period, setup/hold library value, skew or uncertainty
is inferred from structural clock masks or capture associations.

Disabled and data-disabled edges, explicit State edges, and legacy arcs entering
flop data-output nodes are excluded. DataOnly and ClockPass dependencies remain
ordinary numerical data edges. Capture associations are not traversed. No latch
transparency or time borrowing is modeled. The pass neither changes existing
edge flags nor runs the lossy loop breaker. An enabled data cycle, even in an
unreachable component, raises ``std::logic_error``. Arithmetic overflow raises
``std::overflow_error`` instead of returning an infinite timing result.

Performance monitoring
----------------------

TGraph passes use ``naja::NajaPerf`` to report elapsed wall time, process RSS,
peak RSS and memory deltas for graph construction, constant propagation, loop
breaking, clock propagation and numerical timing analysis. The no-argument
constructor scope includes DNL acquisition; its nested ``construct(DNL)`` scope
measures graph construction from the processed DNL. Measurements cover whole
passes, including parallel timing propagation, without logging per-node work.
Memory figures describe the process, not allocations owned by the graph.

In Python, set ``NAJA_PERF=1`` before importing Naja to write ``naja_perf.log``,
or set ``NAJA_PERF`` to a report path. For example:

.. code-block:: sh

   NAJA_PERF=/tmp/timing_perf.log python timing_analysis.py

C++ callers initialize the same logger before invoking the passes:

.. code-block:: cpp

   #include "NajaPerf.h"

   naja::NajaPerf::create(
     naja::NajaPerf::getLogPathFromEnv("NAJA_PERF", "naja_perf.log"),
     "timing_analysis");

Unset or empty ``NAJA_PERF`` disables logging in these examples. An existing
logger receives the scopes automatically. Scopes close on normal return and
exception unwinding; a completed scope does not imply a successful pass.
Reports are flushed at scope boundaries and summarized at process exit.
The logger uses one process-wide scope stack: instrumented calls must not
overlap across caller threads. Internal TBB workers do not create scopes.

``bench/TGraphBench.cpp`` provides 54 synthetic regression cases for construction,
constant and clock propagation, loop breaking, and numerical timing analysis.
The ``tgraph_bench`` target is available through CMake and Bazel and runs in
the advisory CodSpeed CPU simulation workflow. See ``bench/README.md`` for
workload shapes, measurement boundaries, validation and local commands.

Execution and verification
--------------------------

The default execution policy is ``Execution::Serial``. Pass
``Execution::Parallel`` to process independent nodes of each topological level
with TBB. Each node owns its result; parallel workers read only completed
predecessor/successor levels. The graph and input maps must remain unchanged
throughout a run. Complexity is O(V + E) for propagation plus ordered annotation
lookup and level sorting, with O(V + E) storage. Tall narrow DAGs may benefit
from serial execution; no speedup is promised by choosing parallel execution.

``test/tgraph/TStaticTimingAnalysisTests.cpp`` includes hand-calculated cases,
an exhaustive path oracle on small DAGs, serial/parallel comparisons under
different thread limits, state/disabled-edge boundaries, missing/invalid data,
unreachable nodes, overflow, slot reuse and deep iterative traversal.

.. code-block:: sh

   cmake --build build --target tgraphTests -j 4
   ctest --test-dir build -R '^TStaticTimingAnalysisTests' --output-on-failure --no-tests=error
   bazel test //test/tgraph:tgraphTests --test_output=errors
