.. SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
.. SPDX-License-Identifier: Apache-2.0

Netlist timing model: requirements and specification
====================================================

Scope and status
----------------

This specification consolidates the existing structural timing model and
identifies requirements for its extension to numerical timing analysis.
It describes implementation status as of December 2026. It is not evidence
that numerical static timing analysis or every requirement below is complete.

The intended architecture has two layers: a reusable analysis core and an
SNL-specific model and connectivity adapter. The current implementation
provides primitive dependencies, clock and reset declarations, an
occurrence-aware graph, clock-domain propagation and structural cone queries.
A separate C++ graph-level kernel, ``TStaticTimingAnalysis``, now computes
min/max path delays, arrival times, required bounds and setup/hold slack from
caller-supplied numerical annotations. It supports serial and parallel
execution. This kernel has no delay loading or SNL/Python numerical integration;
the existing raw Python analysis remains structural.

Architecture and ownership
--------------------------

``SNLDesignModeling`` describes primitive and blackbox dependencies using
SNL bit terminals. It records combinational input/output dependencies,
input-to-clock and clock-to-output relationships, terminal roles and active
levels. Parameter-dependent declarations select the appropriate model for
each instance. Liberty loading, direct C++ declarations and Python primitive
libraries feed this same model.

``TSNLGraphConstructor`` adapts a processed DNL view of SNL into ``TGraph``.
Node identity includes the hierarchy occurrence, so repeated instances of a
shared model remain distinct. Proxies preserve SNL provenance while the graph
core represents nodes, edges, clocks and capture relationships. Split inouts
have separate drive and load roles. Construction reports unsupported or
approximated elements explicitly.

``TClockPropagator`` computes waveform origins and launch/capture domains.
State boundaries, data dependencies and recognized clock-gate control
relationships use separate analysis views of the same structure.
``TConstantPropagator`` supports a constant-sensitive data view. These
algorithms do not assign numerical delay to edges. ``TStaticTimingAnalysis``
accepts analysis-local edge delays and boundary constraints separately, leaving
the graph and primitive model unchanged. Its C++ contract and usage example are
documented in ``src/tgraph/README.rst``.

The graph retains references to SNL objects: those objects must outlive it.
Clients must rebuild analysis after edits that invalidate the graph. The raw
Python API owns its analysis context and rejects stale queries. Model
declarations must be finished before concurrent readers use them; this is
not a guarantee of safe concurrent mutation.

Requirements and acceptance criteria
------------------------------------

The following criteria distinguish delivered behavior from remaining work.
The list of numerical metrics is a proposed minimum for a future numerical
implementation; it does not amend any externally agreed project scope.

.. list-table::
   :header-rows: 1
   :widths: 18 47 35

   * - Requirement
     - Acceptance criterion
     - Current status and evidence
   * - Shared primitive model
     - Equivalent arcs, roles, active levels and parameter selection are
       queryable from C++ and the raw Python API.
     - Implemented; ``SNLDesignModeling``, raw modeling tests and
       :ref:`primitive-timing-modeling`.
   * - Library integration
     - Liberty and Python primitive definitions populate the common model;
       unsupported semantics remain visible to consumers.
     - Structural dependencies are supported. Liberty conditional timing
       information is not fully retained; consult the raw API limitations.
   * - Hierarchical connectivity
     - Repeated hierarchy, buses, aliases, inouts and multiple drivers retain
       distinct occurrences and explicit treatment.
     - Implemented in ``TSNLGraphConstructor``; constructor unit tests cover
       modeled cases and coverage-report entries.
   * - Clock and state semantics
     - Primary/generated clocks, launch/capture domains and supported clock
       gates have explicit semantics. Cycles and unresolved domains are
       diagnosed rather than silently assigned a valid result.
     - Implemented for the documented subset; graph, constructor and Python
       timing-analysis tests exercise these cases.
   * - Query interfaces
     - Users can query clocks, endpoints, cones, coverage and diagnostics
       without manipulating internal graph identities.
     - Implemented in the raw Python API; see
       :ref:`netlist-timing-query-specification` below.
   * - Determinism
     - Identical ordered inputs reproduce live identities and results across
       processes, including supported snapshot round trips.
     - Repository-wide contract and determinism suite apply. Test presence
       alone is not a recorded successful run for a given revision.
   * - Persistence
     - Canonical DB0 models reconstruct after a fresh-process NajaIF load.
       Any additional persistent timing data needs explicit schema support.
     - Canonical DB0 reconstruction is supported. Do not infer persistence
       of arbitrary user decorators or analysis caches from that support.
   * - Multithreaded computation
     - Parallel execution preserves serial results and deterministic identity;
       representative scaling measurements document the supported workload.
     - DNL contains TBB parallel work. The annotated numerical kernel has
       serial and TBB execution policies tested for agreement. Graph
       construction and clock-domain propagation remain serial; representative
       scaling evidence remains outstanding.
   * - Numerical timing
     - Define and verify cell/net delays, rise/fall transitions, arrival and
       required times, and setup/hold slack, with explicit units and corners.
     - The C++ graph kernel computes scalar min/max, arrival, required and
       slack values from explicit annotations within one timing context.
       Numerical library loading, transition mapping, automatic clock/check
       construction and SNL/Python integration remain outstanding.
   * - Test coverage
     - Measure line and branch coverage of an explicit production-code scope,
       record the revision and commands, and explain remaining gaps. Target
       100%; report achieved values and exclusions separately.
     - Focused C++ and Python suites exist. This specification makes no
       unmeasured percentage claim.
   * - Build equivalence
     - Common observable behavior agrees between CMake and source-based Bazel
       for the same sources and features.
     - Both provide timing graph targets. Successful compilation alone does
       not establish parity; record common test results before claiming it.

.. _netlist-timing-query-specification:

User-facing behavior
--------------------

Use the raw ``najaeda.naja`` API to declare clocks, call
``SNLDesign.analyzeTiming()``, then query occurrences and diagnostics. The
analysis returns structural and clock-domain information. A setup endpoint
classification is not a numerical setup-time check. An opaque coverage entry
means analysis cannot establish complete behavior through that element.

The :doc:`raw_api` reference specifies primitive timing declarations, clock
and reset declarations, occurrence queries, cache invalidation, supported
clock gates, and diagnostic records, with runnable usage examples.

Verification plan
-----------------

Run the graph and SNL constructor suites in ``test/tgraph/``, the modeling
suite in ``test/nl/snl/decorators/SNLDesignModelingTest0.cpp``, Liberty tests,
and the raw Python suites ``test_snldesign_modeling.py`` and
``test_timing_analysis.py``. Include the affected Python primitive-library
tests when their models change. Run the determinism suite for changes to
creation or traversal order and fresh-process serialization tests for changes
to canonical primitive capabilities.

For coverage, instrument the selected code and collect counters from these
tests. The denominator must include unexecuted production sources; separate
the graph core, adapter, primitive modeling and Python bindings. Record
line/function/branch totals, compiler and coverage-tool versions, exclusions,
test results and the exact source revision. Source counts and passing tests
do not establish 100% coverage.

Future numerical verification must include independently calculated small
examples, rising and falling transitions, multiple corners, sequential
constraints, invalid or missing model data, and comparison with an independent
reference for a redistributable synthetic library and netlist. Serial and
parallel results must agree under varied thread counts. Benchmark results
must identify workload sizes, hardware, runtime and memory consumption.

Decisions required before numerical implementation
--------------------------------------------------

* Agree which metrics and timing checks are required and which constitute
  acceptance of the numerical timing deliverable.
* Define units, precision, min/max corners, slew/load interpolation, net
  delay assumptions, conditional arcs and missing-data diagnostics.
* Choose numerical arc and constraint representations, their public APIs and
  persistence requirements. Existing structural arcs do not contain these
  values. Discuss required primitive capabilities before extending the model.
* Specify the parallel scheduling boundary, immutable input lifetime,
  deterministic reduction rules and measurable performance criteria.

These are open implementation decisions. The structural API and its tests
remain useful deliverables while those decisions are resolved.

Terminal-level graph construction
---------------------------------

The SNL timing graph retains independently declared terminal-to-terminal
combinational arcs even when a cell also has sequential timing relationships or
an incomplete state model. A timing-only cell with a clock-to-output
combinational arc therefore remains traversable on that arc. Unrelated enable
checks do not turn it into a storage boundary. An explicit supported state model
is still required to derive state and capture relationships; missing behavior
is never inferred from the cell name or its global sequential classification.

Coverage is reported by instance. The ``partial`` treatment means some terminal
relationships are available while other pins or relationships remain opaque.
A report entry does not suppress valid arcs elsewhere in that instance.
