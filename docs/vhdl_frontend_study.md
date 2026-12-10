# VHDL frontend and shared HDL elaboration study

Status: architecture proposal, not an implementation commitment. Repository
baseline: `51461f00`. Research date: 2026-09-20.

Feasibility status: the [boundary contract](vhdl_frontend_contract.md) and
[semantic probes](../src/vhdl/README.md) record the first evidence. Historical
corpus and reuse experiment conclusions are summarized below; their saved
study records are not maintained as test inputs. Shared mux/register construction
is implemented.
Phase 0 is partially complete; native VHDL parsing and elaboration, a
pinned-revision notice audit before source redistribution, and contributor/API
decisions remain open. Exact source revisions and file-level notices must be
reviewed before redistributing any external corpus. The semantic probe
corpus has now been run with a second independent runtime simulator; see the
reference-runner instructions alongside the GHDL baseline. Phase 1 has started with a
standalone C++20 lexer, bounded recursive-descent parser, and initial name
binding pass under `src/vhdl/`; design elaboration is not implemented yet.

## Recommendation

Develop a C++20 VHDL language library inside the Naja repository, with a
handwritten lexer and recursive-descent parser. Keep its syntax, semantic model,
diagnostics, and public interfaces independent of Naja and SNL from the first
milestone. In-tree development is temporary: extracting this library into its
own repository is a required deliverable, not an optional packaging choice.
Naja will own the elaboration workflow and the shared hardware construction
pipeline. Extract reusable services from the existing SystemVerilog frontend
incrementally, with both languages exercising each extracted service.

The long-term deliverable is an embeddable compiler frontend: source management,
recoverable parsing, semantic analysis, library management, hierarchy inspection,
diagnostics, and documented APIs. A parser alone does not meet that objective.
Standalone users must be able to analyze VHDL without loading a netlist database.
VHDL-specific services needed for elaboration belong to that independent library;
Naja owns their orchestration, shared SV/VHDL hardware lowering and SNL integration.
The independent repository must be useful to clients other than Naja.

Use VHDL-2008 as the initial language target, with a published, narrower RTL
support profile. Track 1993/2002 compatibility and later revisions separately;
do not advertise full revision support based on successful parsing. Treat mixed
SV/VHDL hierarchy as a subsequent milestone, not a prerequisite for the first
single-language frontend.

## Existing Naja boundaries

The knowledge graph was used for orientation, followed by source inspection.
The following are observations about the baseline, not proposed new APIs:

| Existing location | Observation and consequence |
| --- | --- |
| [SNLSVConstructor.cpp](../src/nl/formats/systemverilog/frontend/SNLSVConstructor.cpp) | `construct()` obtains an elaborated compilation root before `buildDesign()` creates SNL. Expression lowering, process analysis, primitive emission, diagnostics, and source tracking coexist in this implementation. There is no ready-made general HDL elaborator to plug VHDL into. |
| [SNLSVConstructor.h](../src/nl/formats/systemverilog/frontend/SNLSVConstructor.h) | Construction options and retained AST links are language-specific. Retained compiler state is owned through an NLDB property. Preserve this lifetime discipline while introducing neutral source/symbol handles. |
| [NLDB0.h](../src/nl/netlist/core/NLDB0.h) | Canonical gates, sequential elements, memory and arithmetic primitives already provide common hardware targets. Reuse their identities and reconstruction rules. |
| [SNLDesignModeling.h](../src/nl/netlist/decorators/SNLDesignModeling.h) | Timing and sequential model metadata provide shared primitive semantics. New primitives must remain aligned with C++ and Python loaders. |
| [SNLRTLInfos.h](../src/nl/netlist/snl/SNLRTLInfos.h) and [SNLSVIntent.h](../src/nl/formats/systemverilog/frontend/SNLSVIntent.h) | There is existing source/RTL metadata and language-specific intent inspection. Preserve source relationships without making the VHDL API inherit SV type assumptions. |
| [SV frontend tests](../test/nl/formats/systemverilog/frontend/CMakeLists.txt) | Existing elaboration, combinational, sequential overlap, memory, and intent tests are regression gates for extraction. |

For example, `createDFFInstance()` already performs generally useful primitive
construction, but also accepts frontend-specific source ranges and symbols and
reads active lowering state. Extraction requires explicit inputs and ownership,
not simply moving that function to another file.

## Architecture and meaning of elaboration

Separate three responsibilities:

1. **Language analysis:** declarations, scopes, overload resolution, types,
   constraints, legality, and static expression semantics.
2. **Design elaboration:** top selection, generic/parameter specialization,
   binding, generate expansion, instance hierarchy, and concrete object shapes.
3. **Hardware lowering:** convert supported process semantics and expressions
   into dataflow, next-state functions, storage, and finally SNL primitives.

Elaboration runs in Naja, using language services in-process. The common
elaboration engine owns traversal, specialization caches, dependency scheduling,
resource limits, and the instance graph. VHDL services determine VHDL binding,
staticness, constraints, and generic evaluation. SV services retain their
existing semantic implementation during migration. Moving all SV semantic
elaboration into a new engine is a separate, much larger project; it is not
necessary to share hardware lowering or the orchestration API.

```mermaid
flowchart TD
  V[VHDL sources] --> P[VHDL lexer and syntax tree]
  P --> A[VHDL semantic analysis]
  S[SV sources] --> B[Existing SV semantic frontend]
  A --> E[Naja elaboration coordinator]
  B --> E
  E --> H[Elaborated hierarchy and typed bodies]
  H --> N[Language-specific process normalization]
  N --> R[Shared hardware IR and validation]
  R --> L[Shared hardware lowering]
  L --> O[SNL backend and NLDB0]
  A --> Q[Standalone analysis and tooling API]
```

The SV adapter initially imports an already elaborated hierarchy; the VHDL
adapter participates in specialization directly. This asymmetry is intentional
and must be visible in the API. A future mixed-language resolver will require
callbacks across language boundaries; importing two complete hierarchies alone
will not implement mixed-language elaboration.

### Share machinery where semantics have been made explicit

| Area | Shared machinery | Language-specific responsibility |
| --- | --- | --- |
| Source and diagnostics | File buffers, ranges, diagnostic records, rendering, provenance | Lexical conventions and diagnostic rules |
| Constants | Arbitrary precision storage, resource accounting, memoization | VHDL universal values, enumeration/physical values, staticness, range checks, operator meaning |
| Hierarchy | Instance graph, dependency traversal, specialization cache | Architecture/configuration selection, library visibility, generic/parameter legality |
| Expressions | Typed dataflow nodes, explicit conversions, hardware builders | Overload resolution, result bounds, sizing, signedness and conversion insertion |
| Processes | Guards, control flow utilities, next-state merging, storage emission | Signal/variable semantics, scheduling and legal clock templates |
| Backend | Gates, muxes, registers, memories, connectivity checks, source attachment | Language adapters supply fully specified operations |

Measure reuse by common passes actually used by both languages and shared bug
fixes, not a target percentage of source lines. Do not force a universal syntax
tree or a universal overload resolver merely to increase that percentage.

### Intermediate representation contract

Introduce a small typed hardware IR, growing it only with tested consumers.
It sits after language-specific name/type analysis and process normalization,
before SNL mutation. Keep the richer VHDL semantic tree available for tooling.

The initial IR needs explicit widths, signedness, constants, bit ordering,
extract/insert/concatenate, conversions, arithmetic, comparisons, muxes,
connections, instances, and register next-state descriptions. Registers carry
clock edge, enable, reset polarity/value/priority, and initialization metadata.
Later additions include latches and memory ports with read/write behavior.

Maintain source shapes alongside flattened values: bounds, direction, null
ranges, record fields, and the mapping between source indices and hardware bits.
Do not mistake VHDL array direction for arithmetic signedness. A semantic type
identifier must retain declared type identity even when two values share a
hardware representation.

Keep nine-valued logic in VHDL analysis and constant evaluation. SNL nets are
currently two-state; the supported hardware profile must therefore state its
binary-domain assumptions. Dynamic logic values requiring resolution, strengths,
or observable unknown-state behavior cannot be silently collapsed. Reject them
until represented faithfully or covered by an explicitly selected, documented
synthesis policy. Initialization metadata is a separate capability, not proof of
multi-valued net support.

Each IR node has stable provenance handles; each pass either consumes a construct
or reports it as unsupported. Validation precedes backend publication. Build
into staging state and publish only a complete successful design; establish the
exact rollback mechanism during the first backend extraction.

## Frontend library design

Use a handwritten scanner, recursive descent for declarations/statements, and
precedence-based expression parsing constrained by the VHDL grammar. Introduce
no Flex, Bison, or Yacc build dependency for this frontend. Small generators for
token tables, visitors, or diagnostic identifiers are acceptable if their output
is deterministic and the parser remains directly understandable.

The lexer must handle case-insensitive basic identifiers while preserving source
spelling, case-sensitive extended identifiers, character literals versus
attribute apostrophes, based literals, bit-string literals, comments, and
revision-dependent keywords. Parsing must preserve ambiguous name/application
forms until semantic analysis can distinguish indexing, slicing, conversion,
and function calls.

Store tokens, trivia, and source spans in an immutable syntax tree with explicit
missing/error nodes. Recover at declaration and statement boundaries with a
bounded token budget and guaranteed forward progress. Recovery enables editor
use but never authorizes elaborating erroneous syntax. Fuzz malformed input and
deep nesting from the first parser milestone.

Keep syntax and semantic objects separate. Semantic analysis requires scopes,
visibility, declaration identity, overload candidate sets, expected-type
propagation, deferred constants, package declarations/bodies, and subtype
constraints. Implement constant function evaluation under recursion/step/memory
limits. Cache keys include revision, library identity, dependencies, generic
values/types, and relevant compilation options.

VHDL design libraries are first-class inputs. `work` denotes the current working
library, not a process-global literal library name. Model dependencies between
design units, invalidate dependent analysis on changes, and diagnose missing or
ambiguous bindings. The MVP can require an explicit source order; automatic
ordering must handle declaration/body dependencies rather than sorting filenames.

Analyze the selected standard packages as real declarations. Recognize hardware
intrinsics through resolved declaration identity and supported signatures, never
through text such as an unqualified `rising_edge` or `resize` alone. Pin package
sources and record provenance and redistribution notices. Type-check package
interfaces even when a validated intrinsic implements their operation.

### Packaging and API boundaries

Target layout; `src/vhdl/` currently contains the semantic probes, and
`src/nl/formats/hdl/` contains the first shared primitive builders:

| Location | Responsibility |
| --- | --- |
| `src/vhdl/` | Self-contained future repository root, with its own public headers, sources, tests, documentation and build entry point |
| `src/vhdl/support/` | Frontend-owned source buffers, diagnostics and neutral identifiers; extracted with the library |
| `src/hdl/elaboration/` | Common orchestration, hierarchy, specialization infrastructure |
| `src/hdl/ir/` | Typed hardware representation and independent validation |
| `src/nl/formats/hdl/` | Shared SNL lowering/backend |
| `src/nl/formats/vhdl/` | VHDL-to-Naja integration and constructor |

Dependency direction is from Naja integration toward frontend libraries. Public
frontend headers must not include SNL, Python bindings, netlist serialization,
or SV compiler types. Independence applies to implementation files, tests and
build scripts as well as public headers: the library must not link any Naja
target or depend on Naja's source tree, generated headers or runtime. Its own
namespace and public object model must not require Naja classes. Neutral external
dependencies are acceptable when explicitly declared and independently available.

The eventual public API should expose sessions, source loading, parsing,
analysis, symbol/type queries, diagnostics and visitors. Elaborated hierarchy
inspection is an optional module. Make ownership, thread safety and handle
invalidation explicit. Start with a C++ API; defer stable binary ABI and a C ABI
until real external consumers establish requirements. Keep any AST JSON format
versioned and distinct from the supported in-process API.

Initially build all components in-tree with CMake. From Phase 1, CI must copy or
export only the future repository root into an isolated directory, configure it
without the parent project, run its tests, install its exported CMake package,
and compile a separate consumer. This catches dependencies hidden by the Naja
superbuild. Maintain Bazel smoke coverage once targets exist. Keep development
APIs explicitly unstable until that consumer is proven.

The extraction boundary is explicit: lexer, parser, syntax/semantic trees, type
checking, constant evaluation, VHDL library/binding services, diagnostics,
frontend support code, and their tests/documentation move together. Naja's
elaboration coordinator, shared hardware IR/lowering, SNL backend, and Naja
CLI/Python integration remain in Naja. Translate frontend objects into Naja IR
inside the Naja adapter; the frontend does not depend on that IR. Any utility
needed on both sides must be frontend-owned or an independent dependency, never
a reverse dependency on Naja.

After extraction, Naja consumes a pinned release/commit of the external library,
with CMake and Bazel dependency pins kept in sync. Integration tests remain in
Naja; language conformance and standalone API tests live with the frontend.
The external repository owns its releases, CI, documentation and issue tracking.
There must be one maintained implementation, not an external copy that drifts
from an in-tree version. Extraction does not wait for complete VHDL coverage or
mixed-language elaboration.

Future Python loading/configuration belongs in both the raw bindings and the
high-level package where appropriate, with the corresponding API documentation.
No Python API change is proposed by this study itself.

## Semantic traps that must drive the design

**Signals and variables.** In a clocked process, `s <= d; q <= s;` reads the old
signal `s` for `q`, while `v := d; q <= v;` observes the updated variable. Maintain
distinct environments for immediate variable updates, current signal reads, and
scheduled signal updates. Partial writes and branch priority must be normalized
before common next-state merging. Variables can also retain state across process
activations; they are not invariably temporary wires.

**Process activation.** Sensitivity lists, `process(all)`, event attributes and
wait statements affect execution. Initially accept a documented combinational
profile and recognized edge-triggered processes. Diagnose incomplete sensitivity
lists under the strict profile rather than silently changing simulation behavior.
Reject unsupported waits, delayed waveforms, transport/inertial timing, and
feedback requiring delta-cycle execution. A general event simulator is outside
the initial deliverable.

**Arrays and arithmetic.** Ascending, descending, nonzero-based, unconstrained
and null arrays must preserve positional association and index mappings.
Overloaded numeric operations determine result widths and bounds; assignment
does not inherit SV truncation/extension rules. Cover negative operands,
division, `mod` versus `rem`, shifts, bounds checks, and integer range overflow
before claiming those operations supported.

**Drivers and binding.** Diagnose illegal multiple drivers on unresolved signals.
Resolved multi-driver signals need a real resolution implementation or rejection.
Do not infer missing entity/component interfaces as permissive blackboxes.
Provide explicit blackbox declarations with validated ports. Architecture
selection must be reproducible; require an explicit selection when the supported
binding policy cannot resolve it unambiguously.

**Initialization.** Signal and variable initial values may affect observed
behavior before reset. Preserve supported initialization using existing primitive
metadata or reject it with a precise diagnostic. Do not drop it on the assumption
that reset always occurs.

## Feature progression

Maintain separate columns for parsed, analyzed, elaborated and lowered in the
eventual conformance matrix. Every feature outside the selected profile gets a
specific diagnostic, including features accepted for standalone analysis.

| Stage | Intended positive support | Explicit boundaries |
| --- | --- | --- |
| Vertical proof | Entities/architectures, explicitly selected top, scalar and constrained vector ports, constants, simple concurrent expressions, one edge-triggered process | Narrow declared type/operator set; no implicit claim to general VHDL support |
| Useful RTL alpha | Integer generics, hierarchy, direct entity instantiation, static generate/loops, packages, constrained integer/enum/array/record types, selected `std_logic_1164` and `numeric_std` operations, combinational and reset/enable clocked processes | Single-driver binary hardware profile; reject unsupported timing, resolution and binding |
| RTL expansion | Component/configuration binding, unconstrained interfaces, richer functions/aggregates, memory inference, generic packages as separately gated features | Every expansion requires semantic and backend tests; no catch-all fallback |
| Tooling and interoperability | Broader syntax/analysis, standalone clients, mixed-language binding | Simulation-only constructs may be analyzable without hardware lowering |

The complete alpha feature list must follow a real corpus inventory. Records,
packages and overload resolution are important practical requirements, but should
not all be prerequisites for the first end-to-end proof.

## Existing VHDL implementations: evidence and options

These sources inform alternatives and validation. GHDL was used for semantic
probes and small, medium and large RTL corpus samples. The VHDL-LS command-line
release was used for a bounded static-analysis comparison; no external
implementation was integrated or benchmarked for throughput.

| Option | Evidence | Assessment for this project |
| --- | --- | --- |
| Native C++ library | Fits the repository's C++20 build and the proposed public API | Recommended working hypothesis; largest semantic implementation effort, best control over common Naja elaboration |
| GHDL integration | Its documented architecture includes reusable components through `libghdl`; its synthesis frontend can produce netlists | Evaluate as a differential reference and an optional import path. Importing a completed netlist does not provide the requested shared elaboration architecture. Direct reuse needs an API, dependency and license assessment. |
| VHDL-LS analysis library | Rust frontend separates parsing and semantic analysis and supports tooling-oriented diagnostics | Version 0.88.0 accepted/rejected the 35 probe sources at the expected analysis stage. Its public crate is Rust and supplies no C ABI or hardware-lowering interface; an FFI or process boundary and further specialization/API study would be required. Static agreement does not establish runtime behavior or suitability as the standalone C++ library. |
| NVC | VHDL compiler/simulator with separate analysis/elaboration/execution; explicitly not a synthesizer | Independent runtime comparison completed for all 35 semantic probes with NVC 1.23.0; 32 cases matched the GHDL harness stage and diagnostic rules exactly, and three showed diagnostic wording or detection-stage differences while still rejecting the intended invalid constructs. Regenerate an untracked report with `python3 src/vhdl/tests/semantic/run_nvc.py --report /tmp/naja-vhdl-nvc-report.json`. |

Primary sources: [GHDL architecture](https://ghdl.github.io/ghdl/internals/index.html),
[GHDL synthesis](https://ghdl.github.io/ghdl/using/Synthesis.html),
[VHDL-LS project](https://github.com/VHDL-LS/rust_hdl), and
[NVC project](https://github.com/nickg/nvc).

Repository notices inspected: GHDL's
[GPL version 2 text](https://github.com/ghdl/ghdl/blob/master/COPYING.md),
VHDL-LS's [MPL-2.0 notice](https://github.com/VHDL-LS/rust_hdl/blob/master/LICENSE.txt),
and NVC's GPL-3.0-or-later declaration in its project documentation. These are
dependency-selection inputs, not a conclusion about every file or integration
mode. Before adopting source, review the actual pinned files and package notices.
For new native code, propose Apache-2.0 consistent with Naja's source headers.

The language reference is
[IEEE 1076-2019](https://standards.ieee.org/ieee/1076/5179/), with the relevant
revision's clauses governing each supported mode. This study has not performed
a clause-by-clause standards audit. Compiler agreement is evidence, not the
definition of language semantics. The current reference pins the VHDL-2008
`std_logic_1164` and `numeric_std` source files used by probes; selecting the
supported package subset and policy for redistribution remain open.

## Work plan and acceptance gates

The next step is a bounded feasibility phase, followed by implementation only as
each architecture assumption is demonstrated. Effort below is a planning estimate
for an engineer familiar with compiler and HDL semantics, not a delivery promise.

### Phase 0: feasibility and decisions — approximately 2–4 engineer-weeks

- Select representative small, medium and large RTL projects with usable test
  rights; inventory revisions, packages, configurations and vendor dependencies.
- Pin reference-tool versions and standard packages. Create a matrix of roughly
  30–50 semantic probes covering overloads, bounds, scheduling and binding.
- Specify the minimal typed IR and adapter contract, including value domain,
  provenance, specialization identity and failure handling.
- Prototype the dependency boundary around one mux or arithmetic builder and one
  register builder, retaining the existing SV path as the regression baseline.
- Compare VHDL-LS static-analysis disposition on the same 35 probes and record
  API/build boundaries; defer diagnostic-quality and throughput conclusions.
- Record repository-level corpus licenses and notice conditions; define the
  binary hardware profile and any explicit treatment of non-binary constructs.
  Check exact pinned-file notices before redistribution.

Exit: the current artifacts establish a provisional native C++ direction, a
narrow shared-construction boundary, successful GHDL analysis/hierarchy checks
for small, medium and large RTL samples, a second runtime oracle, and a
repository-level review of corpus licenses for reference/test use. Phase 0
now has a preliminary corpus-based binary-profile review, but remains open
until its policy for non-binary constructs, contributor capacity, and the
first public API are agreed. Check exact pinned-file notices before
redistributing source.
Standard-package source hashes and notices are recorded in the reference
manifest. The proposed
initial hardware domain is binary: permit single-source `std_logic` signals as
binary hardware values, but reject multiple drivers and behavior that depends
on `U`, `X`, `Z`, weak values or resolution. In the historical preliminary
profile review, GHDL synthesis completed for the UART, RPU and
NEORV32 selected tops. The UART and RPU source scopes showed no explicit
non-binary scalar logic literals in the reviewed scan. NEORV32 contains
explicit undefined `X` results, don't-care `-` assignments, and weak `L`/`H`
input defaults. Its use of `std_ulogic` prevents resolved multi-driver nets
but does not make the type binary. Therefore this corpus does not support a
claim that all three designs fit a strict binary profile. The initial frontend
should preserve nine-valued VHDL semantics through analysis and reject
unsupported non-binary hardware behavior, unless and until a deliberate
synthesis policy defines which constructs may be treated as don't-cares and
under what conditions. These source scans and synthesis runs do not establish
full driver counts, reachability, observability, or equivalence.

### Phase 1: vertical proof

Build the frontend-only target, source/diagnostic infrastructure, minimal parser
and analyzer. The parser now preserves conditional signal assignments and the
analyzer resolves names in their conditions. A narrow Naja adapter lowers one
single-bit conditional assignment over `bit` ports into the shared mux builder;
tests confirm its SNL wiring and that an equivalent SV design uses the same
canonical mux model. The adapter rejects `std_logic` and unsupported port or
assignment shapes before design creation. This is a lowering proof, not general
VHDL type analysis. Scalar registers, internal-signal pipeline scheduling, and
retained scalar process-variable storage, type-checked scalar logical
expressions, and constrained ascending/descending `bit_vector` expressions are
now implemented (see below). A one-level, explicitly selected hierarchy using
direct `work` entity instantiation and positional name associations completes
the current vertical proof.

Exit: expected connectivity and cycle behavior agree; unsupported constructs
fail with source locations; malformed input terminates; failed loads publish no
partial design. A separate frontend client parses/analyzes without SNL linkage.

### Phase 2: practical RTL alpha

Add library/package semantics, numeric operations, generic specialization,
generate expansion and the chosen process profile. Introduce new shared lowering
passes only alongside SV regression coverage. Add Naja CLI/Python integration,
documented options, feature matrix and deterministic diagnostics.

Exit: selected real designs elaborate without silent omissions, representative
behavioral comparisons pass, initialization is preserved, snapshot round trips
work, and unsupported corpus features are individually reported.

### Phase 3: consolidation and broader reuse

Expand arrays/records/functions and binding according to corpus demand; add memory
inference with explicit read-during-write semantics. Move more SV hardware lowering
onto shared passes without replacing its semantic frontend wholesale. Validate
the configured behavior under negative tests and resource limits.

Exit: both languages demonstrably exercise shared lowering for the claimed
feature set; performance and peak memory are measured against fixed baselines;
there is no unexplained SV correctness or performance regression.

### Required extraction milestone: after Phase 2, or earlier once ready

Move the self-contained VHDL library into its own repository, preserving history
where practical. Publish its build/install instructions and external-consumer
examples; define release/version policy and source API guarantees. Replace the
temporary in-tree implementation with a pinned dependency and keep the Naja
adapter in this repository. This milestone can precede the RTL alpha if the
dependency boundary is already proven; Phase 3 expansion should use the external
repository.

Exit: a clean checkout of the frontend builds, tests and installs without any
Naja checkout; a separate client analyzes VHDL using only its documented API;
Naja builds against the pinned external dependency and passes its integration
tests. No duplicated frontend implementation remains in Naja. Record and verify
the corresponding CMake/Bazel pins.

### Phase 4: mixed-language work and broader standalone APIs

Treat mixed-language elaboration as a distinct workstream: explicitly define
library lookup, identifier casing, generic/parameter conversion, port direction,
array mapping, logic-value conversion, bidirectional ports and recursive binding.
Reject ambiguous or unsupported boundaries. A flat netlist merger is insufficient.

Exit: an external analysis client and an external hierarchy consumer work through
documented APIs; supported mixed-language examples bind deterministically and have
behavioral checks. Full language coverage and simulation remain separately scoped.

## Verification and risk management

Use lexer/parser fixtures and fuzzing; semantic positive and negative cases;
elaboration hierarchy/type checks; IR invariants; and SNL connectivity checks.
For small combinational designs, use exhaustive truth tables. For sequential
designs, compare reset, enable, initialization and several-cycle behavior with
independent simulation. Add formal equivalence where the common supported model
allows it. Netlist text equality is not a semantic test.

Use GHDL and NVC as separately installed reference tools, with pinned versions,
options and reproducible inputs. Investigate disagreement against the relevant
language rules. Use synthesized-netlist comparisons only within their supported
profiles. Explicitly test analysis failures and expected unsupported diagnostics;
a suite of successful examples cannot detect silently ignored constructs.

During shared-code extraction, run the existing SV constructor suites and focused
NLDB0, serialization and intent tests. Changes to Python APIs require raw and
high-level documentation and a Sphinx build. New primitive timing capabilities
require matching C++/Python modeling tests. CMake remains the primary validation
path; Bazel smoke and dependency-pin checks apply when targets/dependencies change.

Record parse, analysis, elaboration and lowering times independently, plus peak
memory, specialization counts and emitted primitive counts. Establish thresholds
from the selected corpus rather than inventing throughput claims. Include repeated
loads and teardown to detect stale handles and retained AST memory.

The largest risks are semantic completeness, standard-package evaluation,
two-state backend assumptions, accidental SV coupling, and an overlarge initial
feature set. Address them with the explicit profiles, neutral interfaces, semantic
probes and phased gates above. A usable RTL frontend is a substantial compiler
project; standalone maturity and broad language compatibility require sustained
work beyond a parser prototype.

## Decisions still to settle

The working defaults are C++20, handwritten parsing, VHDL-2008 RTL first,
strict rejection of unsupported hardware semantics, and an independently
buildable library temporarily hosted within the repository, followed by mandatory
extraction into its own repository. Phase 0 must settle the first real
design corpus, precise package/revision profile, reuse experiment outcome,
binary-domain policy, contributor capacity, and scope of the first public API.
None of these requires rewriting the current SV semantic engine before VHDL
development begins.

## Scalar clocked scheduling proof

The Phase 1 adapter accepts one positive-edge process over scalar `bit`
ports and internal scalar `bit` signals, including grouped declarations:

```vhdl
entity pipeline is
  port (clk, d : in bit; q : out bit);
end;
architecture rtl of pipeline is
  signal stage : bit;
begin
  process(clk) begin
    if clk'event and clk = '1' then
      stage <= d;
      q <= stage;
    end if;
  end process;
end;
```

The clock may use `rising_edge(clk)` or the equivalent
`clk'event and clk = '1'` guard. The sensitivity, event and level names must
resolve to the same input port.
Each assignment targets a distinct output port or internal signal; its RHS is
an input port, internal signal or assigned local variable name (parentheses are accepted). Every internal
signal must have exactly one assignment in this process. Basic names are case
insensitive. Output-port reads remain unsupported. Multiple processes and mixing
concurrent assignments with the process are rejected, even for disjoint drivers.

The standalone parser retains declaration groups, ordered assignments and source
spans; the analyzer resolves every internal name and diagnoses duplicates and
missing declarations without importing Naja/SNL. The adapter validates all types,
names, modes and supported driver patterns before creating any design. It creates
all signal nets first, then calls `SNLRTLPrimitives::createDFF()` for each write.
Signal reads connect to the current signal net; local variable reads use the
immediate-value environment described below.
Consequently `q` captures the previous `stage` value in either source order.
Repeated writes to one target are rejected rather than implementing VHDL's
last-write scheduling rule incorrectly.

`PipelineConnectivityAndCycles` verifies both canonical DFF models, shared clock,
and data/output connectivity, reversed writes, case variations, parentheses and
multiple internal signals. A small test evaluator samples all canonical DFF data
nets together. `VHDLPipelineReference` compares its output against NVC for both
source orders using the same `pipeline.vhd` fixture and eight input cycles; the
reference also checks stability on data changes and falling edges. CMake enables
this comparison when NVC and Python are available. From the Naja repository root, run it explicitly with:

```sh
python3 test/nl/formats/vhdl/compare_pipeline.py --nvc /path/to/nvc \
  --adapter build-vhdl-feasibility/test/nl/formats/vhdl/snlVHDLConstructorTests
```

This proof promises clocked behavior after the pipeline fills, not power-up
state equivalence. VHDL `bit` defaults to `'0'`; the canonical hardware DFF has
no initialization guarantee. The evaluator begins with unknown register values
and the reference comparison starts after two rising edges. Explicit initializers
(including `'0'`) are rejected. No initialization metadata is silently discarded.

Unsupported forms include asynchronous reset or nested control flow beyond the
supported active-high enable and synchronous reset-to-zero profiles, falling-edge
registers, active-low controls, unassigned
retained variables, repeated targets, multiple drivers, undriven internal
signals, timing/waveforms (`after`, `transport`, `reject`, `wait`), vector and
nine-valued types, clocked assignment expressions beyond names, and function
calls other than the supported `rising_edge` clock guard. Parser errors or adapter diagnostics reject these before design
publication. This remains a narrow scheduling proof; vectors and one-level
hierarchy are covered separately below, while general type analysis and
source-rich adapter diagnostics remain future work.

Validation (2026-09-21): 29 focused CMake tests passed in
`build-vhdl-feasibility`, including the NVC 1.23.0 reference comparison for both
write orders and the existing SV mux/register checks. All 18 standalone tests
passed from a temporary copy, followed by installation and a separate client
linked only to the exported `vhdl::frontend` target. The local LLVM build used
`-DCMAKE_CXX_SCAN_FOR_MODULES=OFF` to avoid a stale dependency-scanner path.

## Immediate process-variable proof

The clocked scalar proof accepts process-local `variable` declarations and
ordered `:=` assignments. Variables assigned before every read in the same
activation remain temporary values. For example:

```vhdl
process(clk)
  variable temp, copy : bit;
begin
  if clk'event and clk = '1' then
    stage <= d;
    temp := stage;
    copy := temp;
    delayed <= copy;
    temp := d;
    immediate <= temp;
    captured <= copy;
    copy := d;
  end if;
end process;
```

`delayed` and `captured` receive the previous `stage`; `immediate` receives `d`
on this edge. Reassigning `temp` does not change the value already copied into
`copy`, and reassigning `copy` does not change an earlier scheduled signal RHS.
The four signal destinations use canonical DFFs; these temporary variables
introduce no nets or additional storage.

The standalone AST distinguishes signal and variable assignments and preserves
source order, declaration groups and spans. Name analysis checks local scope,
duplicates and assignment object class (`<=` for signals, `:=` for variables).
`Analyzer::schedule()` uses a separate immediate-value environment and returns
frozen source/target names for signal writes. The adapter validates scalar types
and input/internal-signal reads before creating the design, then consumes that
schedule through the shared DFF builder. No Naja/SNL dependency was added to the
frontend.

VHDL process variables that are read before assignment use the retained-state
profile below. Explicit initializers, shared variables, local shadowing, non-`bit`
types, control flow and timing remain rejected. Variable reassignment is allowed;
repeated signal targets remain unsupported. Reads of output ports remain outside
this proof. Variable-only processes without a scheduled signal write are rejected.

`VariableSchedulingConnectivityAndCycles` checks the four DFFs and compares a
simultaneous-sampling evaluator against the shared `variables.vhd` fixture run
by NVC. The testbench checks immediate and delayed values and stability between
rising edges. `VHDLVariableReference` is enabled alongside the pipeline reference
when NVC and Python are available. Comparisons retain the existing post-fill
boundary; hardware power-up state is not promised.

Variable-proof validation (2026-09-21): all 37 focused CMake tests passed,
including pipeline and variable comparisons against NVC 1.23.0. All 23 standalone
frontend tests passed from a temporary copy. An installed-target client also
parsed, analyzed and scheduled `v := d; q <= v;` using only `vhdl::frontend`.

## Retained process-variable proof

A scalar `bit` variable read before its first assignment in an activation is now
identified as retained state. For `q <= retained; retained := d;`, the scheduler
freezes `q`'s source as the variable's current value and emits one final state
write for `retained`. The adapter creates a private scalar net and canonical DFF
for that variable, alongside the DFF for `q`; temporary variables still create no
storage. Retained variables must be assigned on every supported activation, and
the straight-line, single-process profile means that assignment is unconditional.
Their final next value must resolve to a non-retained scalar name; retained-state
self-feedback and cycles remain rejected because implicit initialization is not
yet represented in hardware.

`RetainedVariableConnectivityAndCycles` checks both DFFs and simultaneous edge
sampling. `VHDLRetainedVariableReference` compares the post-fill output sequence
and between-edge stability with NVC 1.23.0. Implicit VHDL `bit` initialization is
not claimed: the hardware evaluator begins with unknown state and comparison starts
after the retained pipeline has filled. Initializers, conditional state updates,
non-name expressions, and retained variable state of non-`bit` types remain
rejected before design publication.

Retained-state validation (2026-09-21): all 40 focused lexer, parser, analyzer,
adapter and NVC reference tests passed. All 24 standalone tests also passed from
an isolated copy, followed by installation and a separate client linked only to
the exported `vhdl::frontend` target.

## Typed scalar expression proof

The standalone analyzer records scalar expression types for `bit`, `boolean`,
`integer`, `real` and `string` declarations and literals. It checks assignment
compatibility, boolean conditional guards, equality operands, `not`, and matching
`bit` or `boolean` operands for `and`, `nand`, `or`, `nor`, `xor` and `xnor`.
Unsupported operators, types and ambiguous character literals are diagnosed.

The Naja adapter lowers nested scalar `bit` names, `'0'`/`'1'` literals and those
logical operators through `SNLRTLPrimitives::createScalarGate()`. Conditional branches
may contain the same expressions and still use the shared mux builder; the narrow
condition profile remains `name = '1'`. A SystemVerilog fixture verifies use of
the same canonical And, Not and Xor models, while NVC supplies the truth-table
reference. Boolean hardware, arithmetic, general equality lowering, logical
expressions in clocked assignments, vector selection and conversions remain unsupported
and are rejected before design publication.

Scalar-expression validation (2026-09-21): all 52 focused lexer, parser,
analyzer, shared-primitive, adapter, SystemVerilog and NVC reference tests
passed. All 26 standalone tests passed from an isolated copy; installation and
a separate client using `ScalarType` through only `vhdl::frontend` also passed.

## Constrained ascending/descending vector proof

The analyzer recognizes one-dimensional constrained `bit_vector` declarations,
preserves left/right bounds and direction, and accepts logical, conditional and
assignment operands when their lengths match. Direction and index values may
differ because VHDL array assignment is positional; mismatched lengths,
unconstrained or null arrays and non-binary vector types are rejected.

The adapter creates SNL buses with the source bounds intact. Shared
`createScalarBitwiseGates()` lowering maps each rightmost source element to hardware
position zero for both `to` and `downto`; `createMux()` consumes the same
least-significant-bit-first boundary. NVC checks the positional mapping and an
equivalent SystemVerilog fixture checks the canonical width-four mux model. This
slice supports concurrent vector expressions only. Vector clocked state,
indexing, slicing, concatenation, aggregates and string-literal hardware remain
future work.

Vector validation (2026-09-21): all 59 focused frontend, primitive, adapter,
SystemVerilog and NVC reference tests passed. All 27 standalone tests passed
from an isolated copy, followed by installation and a separate client reading
the preserved vector range through only `vhdl::frontend`.

## One-level direct-entity hierarchy proof

The parser retains labeled `entity work.<name> port map (...)` statements with
positional, name-only actuals. The analyzer binds the target entity, checks
instance-label uniqueness, arity, declarations and scalar/vector width
compatibility. `VHDLConstructor::construct(source, top)` requires an explicit
top, one architecture per used entity and leaf children. It creates each leaf
with the existing behavioral adapter, then creates the structural top and
connects whole SNL terms to top ports or internal nets by position.

The proof supports one hierarchy level, `bit` and constrained non-null
`bit_vector` ports/signals, `in`/`out` modes, and the `work` library only. Named
associations, `open`, components/configurations, nested hierarchy, behavioral
logic in the structural top, multiple drivers and undriven structural signals
are rejected before publication. Unexpected construction failures roll back all
designs created by that call. NVC independently checks a two-instance vector
chain whose bounds and directions differ at every boundary.

Hierarchy validation (2026-09-21): all 60 VHDL lexer, parser, analyzer,
adapter and NVC reference tests passed in the integrated build. All 31
standalone frontend tests passed from a separate build tree.

## Standard rising-edge clock proof

The first bounded Phase 2 process-profile increment accepts
`if rising_edge(clk) then` alongside the explicit event-and-level guard. The AST
retains the source form, but both paths resolve the same scalar `bit` clock and
use the already proven canonical DFF lowering. Malformed calls and compound
conditions are rejected rather than treated as a generic function expression.
The pipeline fixture now exercises `rising_edge` through the existing NVC cycle
comparison, while explicit `'event` tests remain. The synchronous reset profile
is covered below; asynchronous reset, falling-edge, active-low control and
general function-call semantics remain future work.

Rising-edge validation (2026-09-21): all 63 integrated VHDL tests passed,
including the NVC pipeline comparison. All 33 standalone frontend tests passed
from a separate build tree.

## Active-high clock-enable proof

The next bounded process-profile increment accepts exactly one nested
`if en = '1' then ... end if;` around all writes in a supported positive-edge
process. The parser retains the enable name and level, analysis requires a
scalar `bit`, and construction requires an input port with level `'1'` before
publishing a design.

The shared RTL primitive layer now exposes `createDFFE()`, which connects the
canonical NLDB0 DFFE C/D/E/Q pins. Every scheduled signal and retained-variable
state element uses that same enable, giving hardware hold semantics directly
rather than synthesizing a feedback mux. The `enabled.vhd` NVC fixture exercises
enabled update, disabled hold and re-enabled update and produces `1, 1, 0` in
both implementations. Active-low enables, deeper nesting and other enable
expressions remain explicit rejection boundaries. Reset-priority combination is
accepted only by the profile below.

Clock-enable validation (2026-09-22): all 68 integrated VHDL tests passed,
including the NVC comparison; all 36 standalone frontend tests passed. The
shared primitive and SystemVerilog regression passed all 1,119 tests.

## Active-high synchronous reset proof

The next bounded process-profile increment accepts one nested
`if rst = '1' then ... else ... end if;` in a positive-edge process. The reset
branch must assign `'0'` to exactly the same scalar signal targets as the data
branch. The parser preserves both branches, analysis binds and type-checks the
reset control and assignments, and the adapter validates the target-set and
reset-value invariants before creating a design.

The shared primitive layer exposes `createDFFSR()` over the canonical NLDB0
DFFSR C/D/R/Q model. A two-target construction test proves the rule applies to
all scheduled writes. The `reset.vhd` NVC comparison distinguishes synchronous
from asynchronous behavior by asserting reset between edges; Q holds until the
next rising edge and the complete trace is `1, 1, 0, 1`. Active-low,
asynchronous, reset-to-one and process-variable forms remain explicit rejection
boundaries.

Synchronous-reset validation (2026-09-22): all 72 integrated VHDL tests passed,
including the NVC comparison; all 38 standalone frontend tests passed. The
shared primitive and SystemVerilog regression passed all 1,120 tests.

## Synchronous reset with active-high clock enable proof

The next bounded process-profile increment accepts the standard reset-priority
shape `if rst = '1' then ... elsif en = '1' then ... end if;` inside a supported
positive-edge process. The parser preserves both controls and branches,
analysis binds both controls as scalar `bit`, and the adapter requires active-high
input ports while retaining the reset-only branch invariants.

The shared primitive layer exposes `createDFFSRE()` over the canonical NLDB0
DFFSRE C/D/E/R/Q model. The `reset_enable.vhd` NVC comparison checks enabled
update, disabled hold, synchronous reset, reset-over-enable priority and
re-enabled update, producing `1, 1, 1, 0, 0, 1`. Active-low controls, an
additional else branch, deeper control flow and process-variable reset remain
explicit rejection boundaries.

Combined reset-enable validation (2026-09-22): all 81 focused VHDL/frontend and
shared-primitive tests passed, including all nine NVC comparisons. The broad
shared primitive and SystemVerilog regression passed all 1,137 tests.

## Library context and nine-valued analysis foundation

The first package-semantics increment preserves `library` and `use` context per
design unit rather than treating file-level visibility as global. It recognizes
whole-package imports of `ieee.std_logic_1164.all` and
`ieee.numeric_std.all`, and reports missing library clauses, partial imports and
unsupported packages. This establishes the visibility boundary without copying
or redistributing IEEE package source.

Imported `std_logic` and constrained `std_logic_vector` values have semantic
types distinct from the built-in two-state types. Logical/equality analysis and
typed literals preserve the nine-value domain, including unknown, high-impedance
and weak values. The adapter still rejects these types before SNL publication;
there is no implicit conversion to `bit`. `numeric_std` visibility is retained,
but resolving its types and overloads remains future work. This moves the package
and value-domain foundation into Phase 2 while leaving the Phase 0 synthesis
policy decision explicit.

Context/type validation (2026-09-22): all 76 VHDL tests passed—36 integrated
constructor/NVC tests and 40 standalone parser/analyzer tests. The previously run
1,137-test shared primitive/SystemVerilog regression remains unchanged because
this slice touches only the VHDL syntax and semantic layers.

## `numeric_std` vector arithmetic analysis foundation

The next package-semantics increment resolves constrained `unsigned` and
`signed` type marks only where `ieee.numeric_std.all` is visible. It resolves
vector-vector `+` and `-` overloads for matching numeric types, computes the
standard result width as the maximum operand length, and records the canonical
`width - 1 downto 0` result range. Operator visibility is checked independently
in each architecture; visibility attached to an entity does not leak into its
architecture.

Mixed `signed`/`unsigned` operands, invisible types or operators, unconstrained
or null numeric arrays, and the remaining scalar/vector overloads are diagnosed
rather than guessed. The Naja adapter continues to reject numeric arrays before
SNL publication: their `std_logic` element domain and arithmetic lowering
policy remain deliberate later work.

Numeric-vector validation (2026-09-22): all 83 focused VHDL tests passed—37
integrated constructor/NVC tests and all 46 lexer/parser/analyzer tests. The
standalone suite also passed from an isolated source copy. The shared
primitive/SystemVerilog implementation is unaffected by this semantic-only
increment.

## `numeric_std` vector comparison analysis

The next overload-resolution increment accepts vector-vector `=`, `/=`, `<`,
`<=`, `>` and `>=` for matching `unsigned` or matching `signed` operands when
`ieee.numeric_std.all` is visible in the architecture. Operand lengths and
directions may differ, as permitted by the package overloads, and every result
is typed as `boolean`.

Mixed signedness, missing operator visibility and null operands are diagnosed.
At this increment, other relational overload families remain unsupported rather
than inheriting a numeric interpretation accidentally; the later scalar/vector
comparison increment adds the IEEE integer overloads. This is still semantic
analysis only; numeric arrays remain outside SNL publication.

Numeric-comparison validation (2026-09-22): all 85 focused VHDL tests
passed—37 integrated constructor/NVC tests and all 48 standalone
lexer/parser/analyzer tests. The standalone suite also passed from an isolated
source copy.

## `numeric_std` vector multiplication analysis

The next arithmetic increment resolves vector-vector `*` for matching
`unsigned` or matching `signed` operands. The result follows the package
contract exactly: its length is the sum of both operand lengths and its range is
canonical `length - 1 downto 0`, independent of the operands' bounds and
directions.

The analyzer rejects mixed signedness, missing architecture-local package
visibility, null operands and result widths outside its representable range.
At this increment the vector-scalar overloads, division, remainder and modulo
remain separate work; the later scalar/vector multiplication increment adds the
IEEE integer overloads. Multiplication remains semantic-only; the adapter still
publishes no numeric-array hardware.

Numeric-multiplication validation (2026-09-22): all 87 focused VHDL tests
passed—37 integrated constructor/NVC tests and all 50 standalone
lexer/parser/analyzer tests. The standalone suite also passed from an isolated
source copy.

## `numeric_std` vector division-family analysis

The next arithmetic increment resolves vector-vector `/`, `rem` and `mod` for
matching `unsigned` or matching `signed` operands. It preserves the distinct
IEEE result shapes: division uses the dividend length, while remainder and
modulo use the divisor length; every result has canonical descending bounds.

The same architecture-local package visibility, matching-signedness, non-null
operand and representable-range checks apply. A zero divisor remains a runtime
value error governed by `numeric_std`, not a type-analysis decision. Scalar
overloads remain outside this increment and are added by the later scalar/vector
division-family milestone; SNL lowering remains separate work.

Numeric-division validation (2026-09-22): all 89 focused VHDL tests passed—37
integrated constructor/NVC tests and all 52 standalone lexer/parser/analyzer
tests. The standalone suite also passed from an isolated source copy.

## `numeric_std` signed unary-negation analysis

The next arithmetic increment resolves unary `-` for a `signed` vector when
`ieee.numeric_std.all` is visible in the architecture. The result retains the
operand length with canonical `length - 1 downto 0` bounds, including for an
ascending or nonzero-based operand.

Unsigned, null, invisible and unrepresentably wide operands are diagnosed. This
establishes signed unary arithmetic without conflating it with integer unary
arithmetic or authorizing numeric-array SNL publication; the later absolute-value
increment completes the other signed unary arithmetic overload.

Signed-negation validation (2026-09-22): all 91 focused VHDL tests passed—37
integrated constructor/NVC tests and all 54 standalone lexer/parser/analyzer
tests. The standalone suite also passed from an isolated source copy.

## `numeric_std` scalar/vector addition and subtraction

The next overload-resolution increment distinguishes the predefined `natural`
subtype from `integer`, including contextual resolution of nonnegative integer
literals. Vector/scalar and scalar/vector `+` and `-` now resolve for
`unsigned` with `natural`, and for `signed` with `integer` or its `natural`
subtype. Results retain the vector operand length with canonical descending
bounds, matching the IEEE package declarations.

An arbitrary `integer` object is not accepted where the unsigned overload
requires `natural`; this avoids assuming a nonnegative runtime value. Missing
visibility, null vectors and incompatible scalar types are diagnosed. This is
still analysis-only and does not authorize numeric arrays for SNL publication.

Scalar-add/subtract validation (2026-09-22): all 93 focused VHDL tests
passed—37 integrated constructor/NVC tests and all 56 standalone
lexer/parser/analyzer tests. The standalone suite also passed from an isolated
source copy.

## `numeric_std` scalar/vector comparisons

The next overload-resolution increment extends `=`, `/=`, `<`, `<=`, `>` and
`>=` to scalar/vector and vector/scalar operands. As required by the package,
`unsigned` compares with `natural`, while `signed` compares with `integer` or
its `natural` subtype. Every result is `boolean`, and nonnegative integer
literals resolve contextually to `natural` for unsigned comparisons.

An unrestricted integer object cannot satisfy an unsigned comparison overload.
Missing architecture-local visibility, null vectors and incompatible scalar
types are diagnosed. The Naja adapter still rejects numeric arrays before SNL
publication.

Scalar-comparison validation (2026-09-22): all 95 focused VHDL tests
passed—37 integrated constructor/NVC tests and all 58 standalone
lexer/parser/analyzer tests. The standalone suite also passed from an isolated
source copy.

## `numeric_std` scalar/vector multiplication

The next arithmetic increment resolves `*` in both operand orders between
`unsigned` and `natural`, or between `signed` and `integer` (including
`natural`). The scalar is converted to the numeric vector's length before
multiplication, so the result has twice the vector operand's length and uses
canonical descending bounds. Nonnegative integer literals resolve contextually
to `natural` for unsigned multiplication.

An unrestricted integer object cannot satisfy the unsigned overload. Missing
architecture-local visibility, null vectors, incompatible scalar types and
unrepresentable doubled widths are diagnosed. Numeric arrays remain outside SNL
publication.

Scalar-multiplication validation (2026-09-22): all 97 focused VHDL tests
passed—37 integrated constructor/NVC tests and all 60 standalone
lexer/parser/analyzer tests. The standalone suite also passed from an isolated
source copy.

## `numeric_std` scalar/vector division family

The next arithmetic increment resolves `/`, `rem` and `mod` in both operand
orders between `unsigned` and `natural`, or between `signed` and `integer`
(including `natural`). Each scalar form returns the numeric vector operand's
length with canonical descending bounds. Nonnegative integer literals resolve
contextually to `natural` for unsigned operations.

An unrestricted integer object cannot satisfy an unsigned overload. Missing
architecture-local visibility, null vectors and incompatible scalar types are
diagnosed. A literal zero divisor remains type-correct because divide-by-zero is
a runtime value error governed by `numeric_std`; the analyzer does not evaluate
it. Numeric arrays remain outside SNL publication.

Scalar-division validation (2026-09-22): all 99 focused VHDL tests passed—37
integrated constructor/NVC tests and all 62 standalone lexer/parser/analyzer
tests. The standalone suite also passed from an isolated source copy.

## `numeric_std` signed absolute value

The next unary-arithmetic increment parses and resolves `abs` for a non-null
`signed` vector when `ieee.numeric_std.all` is visible. Like unary negation, the
result retains the operand length and uses canonical descending bounds,
independent of the source bounds and direction.

Unsigned, invisible, null and unrepresentably wide operands are diagnosed.
Predefined scalar absolute value remains outside this package-specific increment,
and numeric arrays remain outside SNL publication.

Signed-absolute validation (2026-09-22): all 101 focused VHDL tests passed—37
integrated constructor/NVC tests and all 64 standalone lexer/parser/analyzer
tests. The standalone suite also passed from an isolated source copy.

## `numeric_std` vector logical operators

The next operator-family increment resolves unary `not` and binary `and`, `or`,
`nand`, `nor`, `xor` and `xnor` for `unsigned` and `signed` vectors when
`ieee.numeric_std.all` is visible. Binary operands must have matching numeric
types and lengths; directions and bounds may differ. Each result retains the
operand length with canonical descending bounds.

Mixed signedness, unequal or null vectors, and missing architecture-local
visibility are diagnosed. The package's scalar `std_ulogic` broadcast overloads
remain separate work rather than being silently treated as binary `bit`, and
numeric arrays remain outside SNL publication.

Numeric-logical validation (2026-09-22): all 103 focused VHDL tests passed—37
integrated constructor/NVC tests and all 66 standalone lexer/parser/analyzer
tests. The standalone suite also passed from an isolated source copy.

## Python loading integration

The bounded VHDL adapter is available through raw
``najaeda.naja.NLDB.loadVHDL(file, top=None)`` and high-level
``najaeda.netlist.load_vhdl(file, top=None)`` APIs. Both load one source file;
the optional top name selects the supported multi-unit structural hierarchy.
The high-level helper validates path-like input and top selection before native
loading and returns the standard top ``Instance`` wrapper. This completes the
first Python loading slice without expanding the frontend's language profile.
