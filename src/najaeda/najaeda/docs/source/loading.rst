Loading and Saving
==================

The top-level load and dump functions live in :mod:`najaeda.netlist`.

Session lifecycle
-----------------

.. code-block:: python

   from najaeda import netlist

   netlist.reset()
   top = netlist.create_top("top")

Call :func:`najaeda.netlist.reset` at the beginning of scripts and tests when
you need an empty universe.  Loading a design returns the top
:class:`najaeda.netlist.Instance` wrapper.

Compressed inputs
-----------------

Gate-level Verilog, Liberty, SystemVerilog and VHDL source files may be
gzip-compressed (``netlist.v.gz``, ``cells.lib.gz``, ``top.sv.gz``,
``pkg.vhd.gz``): a compressed file is recognized by its content, whatever its
name, and read as the text it holds. This includes gate-level Verilog
```include`` files and SystemVerilog files listed in a command file (``-f``).
A file cut short or corrupt is a load error, never read as if it ended early.
SystemVerilog ```include`` files and library directories (``-y``) must be
plain text. Liberty files may also be a zip archive holding one entry.

.. code-block:: python

   netlist.load_liberty(["cells.lib.gz"])
   netlist.load_gate_level_verilog(["netlist.v.gz"])
   netlist.load_system_verilog(["top.sv.gz"])

RTL specialization names
------------------------

The SystemVerilog and VHDL loaders share a specialization naming policy.
Instances with the same resolved parameters/generics share a model, including
explicit values equal to defaults. The selected top retains its source
module/entity name, including when its parameters are overridden. Its resolved
values remain available as metadata. A child model also keeps the source name
when it is the only distinct specialization of that source in its owning
library, even with non-default values or interface bindings. Multiple instances
of the same model do not require suffixes. Names are finalized after hierarchy
construction. If a later load introduces another specialization in that library,
the previously single model may acquire a suffix; instance references stay valid.
For multiple child models, the all-default specialization keeps the source name.
If a non-default top already owns that
name in a finite recursive hierarchy, the default-valued child uses the hash
fallback. If a VHDL default environment cannot be evaluated, naming uses all
resolved values; an unused overridden default does not prevent elaboration.
Other names list values differing from the declared
default environment, in declaration order: for example ``queue__DEPTH_12`` in
SystemVerilog or ``queue__depth_12`` in VHDL. SystemVerilog identifier case is
preserved; VHDL basic identifiers are canonicalized to lower case.

Integers use decimal with ``n`` for a minus sign, logic vectors use full-width
upper-case hexadecimal prefixed by ``h``, and vectors containing X/Z use binary
prefixed by ``b``. Scalar bits use ``0``/``1``, and VHDL booleans use
``true``/``false``. String values use readable names when sanitization preserves
all characters; otherwise they use hashes to avoid order-dependent collisions
between values such as ``"a-b"`` and ``"a b"``. A candidate longer than 64 characters, or an override without
a readable encoding, uses ``<module>__h<8 hex digits>`` from SHA-256 of a
versioned, length-prefixed canonical resolved environment. Digest-prefix
collisions promote both designs to 16 digits. Source module names are reserved
before elaboration; collisions with them use the hash form or report an error
if that is also occupied. Source identifiers themselves are never truncated.
SystemVerilog interface port bindings also contribute their resolved types and
alias relationships to identity; these implicit specializations use hash names
when more than one distinct model is needed.

Resolved values and the original source identifier are available from the raw
API; see :doc:`raw_api`. Names do not replace that metadata. Supported generic
types remain subject to each frontend's language subset. VHDL logic generics
preserve supported X/Z constants. VHDL logic generics use the synthesis mapping
``L`` to zero, ``H`` to one, and ``U``, ``W`` and ``-`` to X.
Static record and user-defined array generics use hash-based specialization
names when a suffix is needed. Array bounds and direction contribute to the
identity of unconstrained array generics.
VHDL real generics support finite static real expressions; they do not imply
real-valued hardware support. Enumeration generics use their declared literal names.

Gate-level Verilog
------------------

``load_gate_level_verilog`` and ``GateLevelVerilogConfig`` refer to **gate-level (structural)
Verilog**: modules, cell instances, nets, ports, and structural connections.
This loader does not provide general behavioral Verilog RTL support, such as
procedural ``always`` blocks or RTL arithmetic expressions.

With ``GateLevelVerilogConfig(blackbox_unknown_modules=True)``, the loader
infers the widths of named ports on unresolved cells from the connected nets,
including whole buses, slices, and concatenations. Named parameter overrides
are recorded on each instance. A port-only module can declare parameter defaults
in its body using numeric or string literals.

For Verilog or SystemVerilog RTL, use ``load_system_verilog`` with
``SystemVerilogConfig``, including for ``.v`` files. That frontend elaborates a
supported RTL subset through slang; it is not a full language implementation or
a simulator. Choose the loader by the source's contents, not its file extension.

Use the explicit gate-level names below. The high-level snake_case names remain
compatibility aliases and emit a visible ``FutureWarning`` naming the replacement.
The former raw camelCase aliases have been removed.

.. list-table:: Gate-level Verilog API migration
   :header-rows: 1
   :widths: 45 55

   * - Former name
     - Current name
   * - ``netlist.load_verilog``
     - ``netlist.load_gate_level_verilog``
   * - ``netlist.VerilogConfig``
     - ``netlist.GateLevelVerilogConfig``
   * - ``Instance.dump_verilog``
     - ``Instance.dump_gate_level_verilog``
   * - ``netlist.VerilogDumpConfig``
     - ``netlist.GateLevelVerilogDumpConfig``
   * - ``NLDB.loadVerilog``
     - ``NLDB.loadGateLevelVerilog``
   * - ``NLDB.dumpVerilog``
     - ``NLDB.dumpGateLevelVerilog``
   * - ``SNLDesign.dumpVerilog``
     - ``SNLDesign.dumpGateLevelVerilog``

The raw ``NLDB.loadVerilog``, ``NLDB.dumpVerilog`` and
``SNLDesign.dumpVerilog`` aliases have been removed; use their replacements
listed above. The high-level snake_case compatibility aliases remain available.

Arguments, defaults, return values and netlist behavior are unchanged. Existing
configuration objects work with the new methods, and the compatibility methods
also accept the new configuration classes. New calls do not emit compatibility
warnings internally. The CLI uses ``-f gate-level-verilog`` for gate-level input and
``-t gate-level-verilog`` for structural output. Both options still accept
``verilog`` as a compatibility alias and warn that it will be deprecated soon.
An inferred output format does not produce a second warning.
``-f systemverilog`` (or ``-f sv``) selects RTL elaboration.

.. code-block:: python

   from najaeda import netlist

   config = netlist.GateLevelVerilogConfig()
   top = netlist.load_gate_level_verilog(["cells.v", "design.v"], config)

Load Liberty or
primitive libraries first when the design instantiates standard cells or
technology primitives.

Liberty ``pg_pin`` groups (for example ``VDD`` and ``VSS``) are recorded on the
loaded cells with their ``pg_type``, but they are not created as terms. Gate-level
Verilog that connects them by name, such as LVS netlists or OpenROAD
``write_verilog -include_pwr_gnd`` output, still loads: named connections to a
cell's ``pg_pin`` are dropped. A named connection to any other port that the
cell does not define still raises an error.

Loader arguments are validated before native parsing starts.  A missing input
raises :class:`FileNotFoundError` with both the supplied and resolved path;
wrong argument and configuration types raise :class:`TypeError`; empty paths
or unsupported configuration values raise :class:`ValueError`.  Errors for a
list entry identify its zero-based index (for example, ``files[2]``).

Verilog syntax-error exceptions include the failing input file path alongside
the parser's line and column range, including when loading multiple files.
With preprocessing enabled, these positions refer to the preprocessed text.

Verilog dumps can opt into Verilator's packed-signal splitting with
``GateLevelVerilogDumpConfig(verilatorSplitPackedSignals=True)`` passed to
``Instance.dump_gate_level_verilog``. This adds ``/* verilator split_var */`` comments to
internal bus nets and child-module bus ports so Verilator can track dependencies
between separate packed sections. Public top-module ports are excluded. The
option defaults to ``False`` and adds no warning suppression or logic changes.
Genuine bit-level combinational loops still produce lint diagnostics.

Gate-netlist source references
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Structural Verilog loading records declarations for module headers, instance
names, explicit net declarations and ANSI/non-ANSI ports. An instance declaration
points at its instantiation; ``get_model_source_declaration()`` points at the
model header. References use provider ``naja-verilog`` and language ``verilog``;
representation stays unknown. Declaration spans describe the available grammar
production, rather than a full module or instance body. Implicit port nets share
the port declaration until an explicit net declaration is encountered. Generated
constant nets and unresolved model definitions have no textual declaration.
``get_source_range()`` continues to return the independent ``SourceLoc`` range.
It does not fall back to declarations or origins.

Select Yosys provenance explicitly when loading synthesized output::

   top = netlist.load_gate_level_verilog(
       "synthesized.v",
       netlist.GateLevelVerilogConfig(yosys_source_attributes=True))
   cell = top.get_child_instance("u")
   gate_location = cell.get_source_declaration()
   upstream_locations = cell.get_source_origins()

The option defaults to ``False``. A filename, banner or generic ``src`` attribute
never implicitly selects Yosys. With the option enabled, string ``src`` values
are decoded as ordered ``|``-separated upstream references with provider
``yosys``; language and representation remain unknown. Exact duplicates collapse
in first-occurrence order. Raw attributes remain unchanged by normalization.
The last colon starts the numeric suffix, preserving Windows drive letters and
other colons in paths. Accepted suffixes are ``line[.column][-end_line[.end_column]]``.
Missing coordinates and explicit zero remain unknown (zero). Coordinates above
``4294967295``, malformed or empty entries, non-string values, and known reversed
ranges produce warnings and are skipped; valid neighboring entries survive.
Columns use one-based inclusive byte offsets in the shared source API.

Yosys origin paths decode Verilog string escapes (backslash, quote, newline,
tab and up to three octal digits); the raw attribute spelling stays unchanged.
Unsupported escapes, NUL and out-of-byte-range octal escapes are diagnosed and
skipped per entry. Windows paths should use doubled backslashes in the Verilog
string literal. The parser scanner accepts escaped quotes in attribute strings.


Neither retained source text nor an AST is required. NajaIF preserves typed
references. Verilog export retains raw attributes but does not preserve the
typed source references. NajaIF does not currently persist general raw Verilog
attributes. Preprocessing lacks a
source map: automatic declarations are omitted when ``preprocess_enabled=True``;
explicit upstream Yosys references still work. Locating relocated
source files and linking origins to separately loaded RTL/ASTs are future work.

Verilog and SystemVerilog RTL
-----------------------------

.. code-block:: python

   from najaeda import netlist

   config = netlist.SystemVerilogConfig()
   top = netlist.load_system_verilog(["pkg.sv", "rtl.sv"], config)

``load_system_verilog`` accepts both Verilog (``.v``) and SystemVerilog (``.sv``)
RTL within the supported subset. It elaborates the design through slang and
then builds SNL objects. Frontend diagnostics are raised as native
``SystemVerilog*`` exceptions from :mod:`najaeda.naja`.

Interface ports with modports are flattened into scalar or packed member ports.
Net and variable members retain their identity across separate interface
instances, interface arrays and generated scopes. Forwarding a modport through
a module connects the flattened ports to that module's internal logic; connected
interface parameters determine member widths and packed ranges. Explicit modport
connection expressions, such as ``input .value(payload[2:0])``, are currently
rejected with an unsupported-construct diagnostic.

In a fresh universe, loading the same ordered sources and configuration with the
same Naja build reproduces instance and net names, IDs, and creation order,
including generated function-call temporaries. Verilog dumps match after
excluding their timestamp comment headers. NajaIF snapshots, including their
producer manifest, contain no timestamp and match byte for byte.

Blocking read-modify-write assignments to fixed unpacked array elements (including
nested arrays, packed struct fields and partial elements) use the value from
before the statement, including when the index is variable. Combinational cycles
in the logic emitted for a single ``always_comb`` or ``always @*`` block are
rejected with a ``combinational cycle inside procedural block`` diagnostic.

Variables incompletely assigned in ``always_comb`` or ``always @*`` retain
previous values through canonical D-latch primitives, with a separate enable
for each retained bit. The warning
``inferred_latch_in_combinational_block`` identifies the source location,
variable and affected bits. Later blocking reads use the same retained values.
A default assignment covering every bit avoids both the latch and this warning.
Coverage of a constant case selector considers only its selected arm, including
wildcard cases, case-inside ranges and constant indices in unrolled loops.
Blocking reads within each conditional or case branch observe that branch's
earlier writes. Branch values merge when control rejoins, avoiding false cycles
between mutually exclusive assignments.
Storage inference supports integral variables and fixed-size unpacked arrays,
including supported dynamic bit and element writes, and indexed slices within
nested packed elements and members. Each write's bit mask uses
the same indexing and bounds semantics as its data update. Unselected latch data
bits do not add feedback through retained outputs; later reads still see the
retained values. Blocking assignments are replayed in statement order;
nonblocking latch writes are accepted only
when scheduling analysis proves that no pending value is read later in the block,
including through function calls. Supported combinational statements can share
a block with retained variables, including local declarations, automatic local
initializers and standalone increment/decrement statements. Supported value
system functions, including constant sizing queries, use the existing expression
lowering. Constant sizing helpers may use nested automatic functions and local
values. Calls to supported automatic functions proven free of side effects use
the same blocking values as other expressions, including nested calls, case
ranges and static loops. Unsupported
patterns, including unsupported selection shapes, static function storage and
calls with output arguments or other side effects, raise an unsupported-construct
error instead of choosing a value.

Sequential dynamic writes to packed struct fields drive only the selected
field's bits; independent processes may drive disjoint fields. This also applies
to fields inside dynamically selected packed array elements. Dynamic sequential
selections without a supported lowering, including unsupported nested memory
selectors, raise an unsupported-construct diagnostic rather than dropping the write.

Backend-specific settings use the frontend-neutral ``frontend_options`` field.
It maps a frontend name to its ordered option tokens. The active SystemVerilog
frontend is currently ``"slang"``; other names raise an error, even with an empty
list. This namespace allows future frontends to define their own options without
interpreting Slang flags or silently ignoring them. ``None`` (the default), an
empty dictionary, or ``{"slang": []}`` adds no frontend options.

.. code-block:: python

   config = netlist.SystemVerilogConfig(
       frontend_options={"slang": ["--relax-enum-conversions"]})
   top = netlist.load_system_verilog(["source.sv"], config)

The Slang adapter passes each list entry as one driver argument, without shell
parsing. Use separate entries for an option and its value; do not shell-quote
paths containing spaces. Tokens must be nonempty strings without NUL bytes.
They are inserted after typed configuration options and before sources/filelists.
Slang handles repeated options and diagnoses invalid or unknown options. These
settings apply to direct inputs and ``flist`` sources alike. They change frontend
acceptance, without adding Naja lowering support for unsupported constructs.
Common loader settings such as ``top``, ``flist``, ``defines``, warning suppression,
blackboxing and diagnostic routing retain their typed fields.

When ``blackbox_unknown_modules=True``, SystemVerilog loading preserves named
integer, real, and string parameter overrides on each instance of an unresolved
module. The inferred model records the parameter names without defaults. Empty named
assignments leave the parameter unoverridden. Ordered overrides require the
module declaration so the loader can resolve their names.

Strict SystemVerilog checks remain the default. For Slang, the following options
are useful when loading sources written for more permissive tools:

* ``--relax-enum-conversions`` permits implicit integral-to-enum conversions,
  including unnamed values, using the enum base representation.
* ``--allow-use-before-declare`` permits variable references before declarations.
* ``--timescale=1ns/1ps`` supplies a fallback time unit and precision.
* ``--single-unit`` shares preprocessor macros across files in input order.

Each file is a separate compilation unit unless ``--single-unit`` is enabled.
Place macro definitions before their uses. This works with top selection and
filelists:

.. code-block:: python

   config = netlist.SystemVerilogConfig(
       frontend_options={"slang": ["--single-unit"]})
   top = netlist.load_system_verilog(["defs.sv", "use.sv"], config)

   config = netlist.SystemVerilogConfig(
       frontend_options={"slang": ["--single-unit"]}, flist="sources.f")
   top = netlist.load_system_verilog([], config)

Direct nonblocking indexed writes from multiple clocked processes now infer one
shared ``naja_mem`` primitive, including different clocks and true dual-port RAMs
with a shared clock. Each write action carries its own clock, enable, address,
data, and bit mask. Constant packed bit/part selections and statically unrolled
masked-write loops are supported. Positive and negative clock edges are
supported; negative edges use an inverted write-clock signal. No raw storage
array or flops with multiple clocks are created.

Memory inference also applies to constant-index writes and statically unrolled
loops. Reading an inferred array as a whole, including through an output port,
continuous assignment, aggregate expression, or submodule input, materializes
constant-address asynchronous read ports for its elements. These ports share
existing constant-index read ports. Element-only consumers keep the compact
memory representation; whole-array consumers require a flattened view of all
stored bits. Whole-array writes without indexed writes and fully packed arrays
continue to use ordinary registers.

Clocked array reads retain their output registers inside the memory primitive,
including recognized read enables and constant output resets. Unclocked reads
remain asynchronous. Nonblocking reads on a write edge observe the old data;
explicit same-clock forwarding and hold-on-write patterns preserve write-first
and no-change behavior. The Verilog dump emits concrete Verilog-2001 memory
modules, with an array and explicit per-port read/write processes.
Multiple writes within one process preserve source-order priority per bit;
untouched bits are masked, rather than written back from an earlier read.
Simultaneous writes from different processes to the same address and overlapping
bits are unspecified, as in the source RTL. No cross-process priority is added.
The ``multi_clock_memory_collision`` diagnostic states this limitation.

This inference supports fixed, one-dimensional unpacked memories whose lowest
index is zero, with at least one runtime write address. Initialization supports
the existing constant full-memory for-loop fill. Blocking updates within writer
processes, whole-array updates, and memory resets shared between independent
writers remain unsupported. Statically disjoint constant selections retain
normal generic lowering. Unsupported overlapping or dynamic writers are rejected
by default. To keep elaborating a larger design, explicitly opt into module
blackboxing for those unsupported cases:

.. code-block:: python

   config = netlist.SystemVerilogConfig(blackbox_multi_writer_memories=True)
   top = netlist.load_system_verilog("rtl.sv", config)

The entire elaborated module containing the unsupported memory becomes a
``UserBlackBox`` with its port names, widths, directions, and parent connections
preserved. All internal behavior is omitted, including logic unrelated to the
memory. The ``multi_writer_memory_blackbox`` warning identifies the memory and
module in the normal diagnostics report. Successfully inferred multi-port
memories retain their behavior even when this fallback option is enabled.

OpenTitan/Pavona's generic ``prim_ram_2p`` already guards its internal body with
``SYNTHESIS_MEMORY_BLACK_BOXING``. The existing define support is a workaround
that requires no fallback option:

.. code-block:: python

   config = netlist.SystemVerilogConfig(
       defines=["SYNTHESIS_MEMORY_BLACK_BOXING"])
   top = netlist.load_system_verilog(["prim_ram_2p_pkg.sv", "prim_ram_2p.sv"], config)

Supply the normal include paths/file list and dependencies for the source tree.
The macro removes the memory implementation before elaboration; the resulting
port-only module is detected as a blackbox. It affects every module honoring
that macro and leaves memory behavior unspecified.

Constant module-variable declaration initializers are supported when the variable
has no other writer: the frontend emits a constant driver and reports
``lowered_variable_declaration_init_constant``. Constant initializers on fully
assigned combinational destinations are ignored with
``ignored_variable_declaration_init_combinational``. Combinational destinations
with uncovered bits or paths, mixed drivers and observable nonconstant
initializers remain unsupported.
Initializers consumed by registers retain the existing DFF initialization policy.
Inferred RAMs accept a constant whole-array declaration initializer or a
whole-array assignment in an ``initial`` block, such as ``'{default:0}``.
The loader sets ``INIT_ENABLE=1`` and packs the words into ``INIT`` with the
lowest address in the least significant bits for either declaration direction.
These assignments require known bits and a single initialization source.

``initial`` blocks support constant assignments to several scalar
and unpacked-array targets, including statically bounded fill loops and
nonblocking assignments. Constant conditional guards select only the executed
branch, including parameter-controlled file loading and conditions inside static
loops. Reporting tasks retain their configuration-check warning behavior when
mixed with initialization; reachable fatal/termination tasks and runtime guards
are rejected. Inferred memories retain initialization images;
arrays lowered to registers carry per-register ``INIT`` metadata. Arrays written
only by these initial assignments become constant tables using the existing
mux lowering for dynamic reads. Unwritten table entries retain ``X``. Signed element reads retain their assignment
sizing conversions: widening a signed word sign-extends it, while unsigned
casts, part-selects and concatenations remain zero-extended.
Direct calls to ``$random`` and ``$urandom`` without arguments in initial
assignments emit ``ignored_random_initialization`` and leave the affected bits
unknown. A random-only fill leaves memory ``INIT_ENABLE`` disabled. A register
initialized only this way has no explicit ``INIT``. Other nonconstant values,
event controls and conflicting initial assignments remain unsupported.

``$readmemh`` and ``$readmemb`` in initial blocks support one-dimensional fixed
arrays of integral words, with constant filenames and
optional constant start/end addresses. Files support whitespace, line and block
comments, hexadecimal ``@address`` records, underscores, and ``X``/``Z`` digits.
Unspecified four-state words remain unknown; two-state words retain their zero
default and convert file ``X``/``Z`` digits to zero. Relative paths are searched from the working
directory first, then the directory containing the call, then the frontend's
include directories (including ``-I`` paths from file lists). Missing files emit
``readmem_file_not_found`` and leave the memory at its language-defined default. Invalid digits,
out-of-range addresses and excess words are errors identifying the file and line.
The SystemVerilog loader infers a read-only ``naja_mem`` for zero-based fixed
arrays of four-state integral words with no writes, including arrays loaded only
by ``$readmemh`` or ``$readmemb``. The primitive has ``WR_PORTS=0``. A loaded
file image is embedded in ``INIT`` with ``INIT_ENABLE=1`` and reported as
``lowered_readmem_memory_init``. When there is no
image, ``INIT_ENABLE`` remains disabled and ``uninitialized_read_only_memory``
reports that the contents are undefined. Out-of-range ROM reads return ``X``.
Initialized ROMs, inferred RAMs without reset, and arrays lowered to registers
preserve their initialization values. Arrays with both explicit initialization
and whole-array reset lower to registers, preserving independent initial and
reset values and the reset timing. Unspecified four-state locations remain
unknown before reset; no initial reset is assumed. This representation can
produce larger netlists than an inferred RAM.

Time-delay statement prefixes (``#delay statement``) and intra-assignment delays
(``q <= #delay value``) are ignored during synthesis and emit
``ignored_delay_control``. This policy also applies in initial blocks and in
inlined task bodies. Body event controls (``@``), ``wait`` and cycle delays
remain unsupported. A delay alone does not provide a clock event.

A single ``posedge`` or ``negedge`` event can use a side-effect-free ``iff``
condition to qualify its state updates. Event lists containing ``iff`` are
rejected. For startup checks, synthesis evaluates supported plusarg queries
with no simulation arguments. Blocking constant assignments in one initial
block update register initialization in source order.

Combinational blocks can mix blocking and nonblocking assignments provided no
blocking write follows an NBA to overlapping bits on any control-flow path.
They emit ``nonblocking_assignment_in_combinational_block`` and lower writes in
program order. Scheduling-sensitive reads after an NBA and NBA loops retain
their existing rejection policy. Clocked mixed-scheduling restrictions remain
unchanged.

Anonymous procedural blocks retain separate storage for same-spelled locals.
Disjoint constant slices compose without reading other bits of their destination.
Unread block-local values whose evaluation has no side effects produce no logic;
real combinational feedback remains an error.

Clocked and combinational assignments can combine an unpacked-array element
selection with an indexed packed slice, such as ``words[index][offset +: 3]``
or ``words[index][offset -: 3]``. Each update preserves the other words and bits;
overlapping writes combine in procedural order. Dynamic slice updates clip to
the selected word, so an out-of-range slice cannot modify a neighboring word.

Clocked blocks with one asynchronous reset event support ordered blocking and
nonblocking replay. A blocking variable whose reads are all preceded by a whole
blocking write, and which is unused outside the block, is a temporary. Other
blocking targets retain storage. A register omitted from the reset branch holds
its value while reset is asserted; only reset-branch assignments acquire the
asynchronous control. Existing mixed-scheduling diagnostics still apply.

When a clocked block consists entirely of ``for`` loops that provably execute
zero times, including in both reset and update branches, Naja emits
``zero_iteration_sequential_loops`` and creates no storage for the block.
Targets with no other driver remain undriven. This requires loop counters
whose initialization has no observable effect outside the block. A runtime
bound alone cannot establish that a loop is empty.

Constant out-of-range element writes in clocked and combinational blocks are
ignored. Partially out-of-range constant slices update only their valid bits,
retaining the original RHS bit positions. The warning
``ignored_out_of_range_constant_select_write`` reports the destination, folded
index and selected dimension's declared range. Ignored writes do not satisfy
combinational definite-assignment checks. If dropping a write leaves a written
combinational bit without an assignment on some path, loading fails.

Input and output port connections follow assignment sizing. Inputs truncate or
extend the actual expression; outputs truncate or extend the formal value into
the actual storage. Signed values use sign extension, unsigned values use zero
extension. Output formal bits beyond a narrower actual remain open. Width
mismatches report ``port_connection_width_mismatch`` alongside Slang diagnostics.
An explicit cast sets the actual width, so ``.p(W'(x))`` into a ``W``-bit port
is not a mismatch, whatever the width of ``x``.
Inout connections still require matching widths.

Continuous and sequential expressions can call combinational functions, including
calls nested in ternaries, binary operators, concatenations and conditions.
Functions can have a local register, nested calls, and results selected
by ``case``, ``casez``, or ``casex``, including functions with escaped names
and concatenated arguments. Wildcard patterns use
the frontend's two-state matching behavior; overlapping items retain source-order
priority. A result must be defined for every selector value; functions with an
uncovered path are rejected. Calls whose return values cannot be lowered,
including DPI imports used as values, are rejected rather than replaced by zero.

Case equality (``===``), case inequality (``!==``), and plain ``case`` compare
explicit ``X`` and ``Z`` bits by identity after operand sizing. Neither value
matches a binary bit. When the result depends on a runtime bit being binary,
an explicit X/Z comparison emits ``case_comparison_xz_constant``. Comparisons
between runtime bits that can carry X/Z emit ``case_comparison_two_state``.
Comparisons with binary patterns also use the two-state hardware model.

Wildcard equality (``==?``) and inequality (``!=?``) ignore ``X``, ``Z``, and
``?`` bits in constant right-hand patterns after operand sizing and extension.
This includes parameter, concatenation, replication, and cast expressions in
assignments and conditions. Left-hand unknown bits remain comparison inputs.
Runtime four-state right-hand patterns retain the frontend's two-state
comparison limitation and emit ``case_comparison_two_state``.

Automatic combinational functions can return fixed-size unpacked arrays of
integral elements, including multiple dimensions and ascending or descending bounds.
Explicit returns and assignments to the function's implicit result preserve
declaration order and blocking-write semantics. Unwritten automatic locals
use SystemVerilog default values (including X for four-state logic and zero
for two-state bits). Calls with constant values may be evaluated by Slang after
the function signature, locals, expressions and
nested calls have been checked for representable types. This path preserves
four-state constant bits and retains Slang's constant-expression restrictions
and evaluation limits; it does not enable string/real arguments, output arguments,
or runtime side effects. Calls depending on runtime inputs use normal function
inlining instead. Static function/local storage in runtime array-return functions
remains unsupported. Block-scoped locals in these runtime functions require an
explicit declaration initializer so that repeated block entry reinitializes them.

Combinational function input arguments can include fixed-size unpacked arrays
of integral elements. Actuals may be local or package parameters, or unpacked
variables; earlier blocking writes in a combinational block are visible to the
call. Selected read/modify/write operations and implicit return-variable partial
writes retain source-order semantics.

Pure combinational table reads and dynamic powers of two share lowered results
when their ordered input bits, result widths and selection shapes match within
a design. Reassigning a procedural value before a later read selects a distinct
expression. Power-of-two lowering combines upper exponent bits into a shared
overflow condition; integral negative exponents and exponents outside the result
width produce zero. Result sizing and signed exponent types remain significant
when deciding whether results can be shared.

Statically bounded ``foreach`` loops are unrolled in combinational and sequential
blocks and function bodies. Packed and unpacked dimensions iterate in declared
order (``[3:0]`` visits 3, 2, 1, 0; ``[0:3]`` visits 0, 1, 2, 3), with nested
iteration for multiple indices and support for omitted indices. Named blocks
and compound assignments use the same lowering as in ``for`` loops. Dynamically
sized iterated dimensions are rejected; the unroll limit is 4096 body executions.

In ``always_comb``, a ``for`` loop can use an unsigned integral variable or
net as a runtime upper bound. The loop must declare its index with a
nonnegative constant initializer and increment it by one without wrapping.
Naja uses the bound's bit width to limit unrolling to at most 4096 iterations.
Each iteration tests the original ``<`` or ``<=`` comparison, including the
equivalent reversed forms, against the current blocking values. The first
failed test prevents all later iterations, even when the body updates the
bound. The body must leave the index unchanged. Runtime-bounded loops with
``break`` or ``continue``, or loops whose bounds cannot be resolved, produce
a load diagnostic.

SystemVerilog addition, subtraction, multiplication and dynamic shifts
use compact canonical NLDB0 primitives. Arithmetic operands are sized and
sign-extended according to SystemVerilog before the primitive retains the low
result-width bits. Addition and subtraction compute modulo ``2**WIDTH``; their
operation is fixed by the canonical model identity. Dynamic shifts preserve
all count bits, including oversized counts, and signed arithmetic right-shift
fill behavior. These primitives retain combinational dependencies and survive
NajaIF snapshot round trips; structural Verilog exports include their models.
Ordinary dynamic packed bit and indexed slice writes can use the canonical
``naja_vector_update`` primitive. It preserves the full offset, leaves the
base value unchanged for unknown indices, and clips partially overlapping
writes. The primitive is language neutral and survives NajaIF save/load;
frontends normalize their own indexing and assignment rules before using it.
Dynamic whole-element writes to fixed-size unpacked arrays also use this
representation when lowered as registers, including arrays with partial reset.
Unknown or out-of-range indices leave the array unchanged. Declared index
direction and bounds are preserved, and sequential writes retain nonblocking
assignment ordering and the reset behavior of each storage bit.
The VHDL loader also uses it for supported simple combinational element writes
whose binary index domain is provably in bounds. Nested targets and compound
updates retain their existing lowering. Formal consumers need explicit support
for the ``VECTOR_UPDATE`` semantic model; dependency arcs alone are insufficient.

Dynamic indexed slice reads can use ``naja_vector_select``. Its output reads a
bit window from the full signed or unsigned offset; each out-of-range bit is X,
and an unknown offset produces an all-X result. X/Z data is preserved. Like
vector updates, the primitive is frontend independent and survives NajaIF
save/load. The VHDL loader uses the shared family for nonconstant vector bit
reads whose index domain is provably in bounds. Formal consumers need a
``VECTOR_SELECT`` encoder that handles invalid selections explicitly; its
binary evaluator returns no value for an out-of-range bit rather than inventing
a Boolean value. Constant propagation folds fully known, valid reads per output
bit, including windows wider than one bit; invalid bits remain dynamic.
Vector updates likewise fold each output whose dependent inputs are fully known.
Partially known vector operations remain conservative.

Both SystemVerilog and VHDL preserve word arithmetic in combinational and
clocked logic, including counter updates. The Verilog dump uses ``naja_add``,
``naja_sub`` and ``naja_mul`` with a ``WIDTH`` parameter and Verilog-2001
operator models in ``naja_primitives.v``. For binary bit-level analysis, call
:meth:`SNLDesign.lowerArithmetic() <najaeda.naja.SNLDesign.lowerArithmetic>`
on the loaded design before building a flattened view. This changes the
netlist in place.

Combinational procedural lowering supports compound shifts (``<<=``, ``>>=``,
``<<<=``, ``>>>=``), preserving the full shift-count width and signed arithmetic
right-shift behavior. Blocking assignments earlier in the block are visible to
subsequent shifts.

Sequential multi-assignment lowering preserves the bits written by each process:
replaying a whole vector to resolve overlapping assignments does not create
flops for untouched bits. Nested writes to the same target retain source-order
priority and share one driver per bit. Mixed binary asynchronous reset values
use separate reset/set cells in both sequential-chain and conditional
multi-assignment lowering, including active-low controls, negative-edge clocks,
and enabled registers. Reset events take effect while the clock is stopped.
Bits that are not assigned in the reset branch retain their value; partial
assignments preserve their original bit positions. Only those held bits may
use a clocked data mux to suppress updates during reset.

Nonconstant asynchronous reset values use the canonical ``naja_aldff__wN``
primitive. It samples the reset data on reset assertion and on each clock edge
while reset is active. Changes to reset data alone do not update the output.
Both clock edges, both reset polarities, enables, partial writes, and mixed
constant/dynamic reset vectors are supported; constant bits retain reset/set
cells and held bits retain ordinary flops. Initialization is retained in ``INIT``.
This represents event-sampled RTL behavior, without assuming that reset data is
stable or converting it to level-sensitive asynchronous set/reset logic.

A SystemVerilog process with one clock edge and separate set and reset assertion edges
can lower to ``naja_dff_async_sr``. The two leading branches must
nonblocking-assign all ones and all zeros to the same packed target, with
branch conditions matching the corresponding assertion edges. Either branch
can take priority. Releasing the dominant control while the other is still
asserted holds the output until the next listed edge.

VHDL can use the same event-sampled flop with three explicit ``'event`` and level
predicates in one guard, joined by ``or``. The clock must be an input, and all
three signals must be scalar ``bit`` signals in the sensitivity list. Inside
the guard, an ``if``/``elsif`` priority chain checks the two asserted control
levels and assigns opposite uniform values to the same whole binary signal.
Its ``else`` branch assigns the normal data.
The flop requires known binary transitions, so an initially low clock does
not produce a falling edge. A VHDL process that checks set and reset levels
outside the edge guard has different behavior when a control is released.

Asynchronous writes without a faithful mapping are rejected with an
``unable to preserve asynchronous reset`` diagnostic, including X/Z reset values
and reset conditions that do not match the asynchronous event polarity.

Functions whose bodies consist of returns, conditionals, and case statements
support nested early returns. The first executed return takes priority over
later statements, including inside an ``else`` branch.

Fixed unpacked structs with integral fields, including nested structs and fixed
arrays, are represented as flat SNL buses. Member reads, continuous member
assignments, whole-struct copies, and member conditions use the same storage.
Unpacked struct fields occupy successive slices starting with the first declared
field at the least significant end; packed structs retain SystemVerilog packed
bit ordering. Structs containing strings, real values, or dynamic arrays remain
unsupported. Streaming and bitstream casts of unpacked structs are also
rejected.

Fixed-size streaming targets in continuous assignments support both directions,
explicit slice sizes (including partial slices), and nested streams. A wider
source is consumed from its most significant end. Dynamic selections, target
``with`` clauses, and overlapping destination bits are rejected.

Fixed-size streaming assignment targets in ``always_comb`` support both stream
directions, explicit slice sizes (including partial slices), nested streams,
multiple targets, and fixed unpacked arrays. A wider source is consumed from its
most significant end. Dynamic target selections, target ``with`` clauses,
overlapping target bits, and sequential streaming assignments remain unsupported
and are rejected.

``always_latch`` also supports independent guarded writes in statement lists and
statically bounded, nested ``for`` loops. Targets may be fixed array elements or
static bit/part selections. Each written bit retains its value while disabled;
later writes take priority, and unconditional writes become combinational logic.
This path supports blocking or nonblocking assignments, but rejects mixing them
on one variable, reading a variable written in the same block, dynamic targets,
function calls, expression side effects, and timed assignments. Existing simple
latch patterns retain their separate support.

Input-only function calls capture actual argument bit values, including constant
packed values and fixed unpacked arrays. Constant bits remain visible inside the
function body, so bitwise AND with zero or one and XOR with zero fold during
elaboration, including accumulators initialized with ``'0``. Argument binding and
returned replay values do not require assign primitives. ``keep_assigns=True``
retains source-level connections; it does not require copies at function-call
boundaries. Set ``keep_assigns=False`` to merge remaining assign connections after
elaboration. Function-local variables written by earlier loops are replayed
before later loops read them, including partial writes and locally computed
indices. These dependencies must remain driven in the returned netlist.
Declaration initializers of automatic function locals execute on every call as
blocking assignments, including expressions using arguments or earlier locals,
packed vectors and structs, and declarations in named blocks. Later assignments
see and can overwrite the initialized value. Combinational automatic tasks with
output arguments use the same local replay behavior.

Functions ending in an explicit ``return``, or an ``if`` or ``case`` whose
paths all return, can return from earlier branches after blocking assignments. Each path returns its current
local values; statements after an early return execute only on paths that fall
through. Writes to packed-struct input members, including nested members,
update the function's local copy without changing the caller. Nested calls,
packed return layouts, and argument and return conversions retain their normal
SystemVerilog widths and signedness.

Automatic function arrays receive their type's default value when their
declaration executes, including repeated block entry. Declarations in separate
scopes retain separate storage even when their names match. Automatic integral
function results also start at their type's default value: unwritten four-state
bits remain X and unwritten two-state bits remain zero. Persistent static
function state and uncovered explicit-return paths remain unsupported.

Output arguments are copied back before subsequent statements read the caller's
locals, including nested calls. Input argument conversions use the formal
argument's width and signedness, including truncation and extension.
Output subroutines that write outside their local scope are rejected, including
calls whose explicit copy-out results are unused.

Connected bits of inlined locals and formal arguments which have no driver emit
an ``undriven_inlined_local`` elaboration warning with the declaration location.
This check runs after alias cleanup and mux-chain simplification. Connected
intermediate logic can also cause an undriven local to produce the warning.
The normal warning suppression and diagnostics-report settings apply.

By default, an incremental diagnostics report is written to
``naja_sv_diagnostics.log`` in the current directory. Pass a path to write the
report elsewhere, or ``None`` / ``""`` to create no report file and retain console
diagnostics. This option is available directly on ``load_system_verilog`` and
``NLDB.loadSystemVerilog``, and in :class:`najaeda.netlist.SystemVerilogConfig`.
An explicit loader keyword overrides the config without modifying it; omitting
the keyword uses the config's value. The logged summary identifies the report
path or states that no report file was written.

.. code-block:: python

   top = netlist.load_system_verilog("design.sv", diagnostics_report_path=None)
   # Or write all diagnostics to a chosen path:
   top = netlist.load_system_verilog("design.sv", diagnostics_report_path="logs/sv.log")

When inlining fails inside a SystemVerilog function, the primary diagnostic
points to the failing construct. Each distinct source location counts once
in the exception header and ``count.naja_unsupported_error.occurrences``.
The ``diagnostic`` record uses the inner ``file``, ``line`` and ``column``.
Each ``function_frame`` record repeats these keys and names the failing
``function``. Group frames by this location and ``chain``, then read them in
``depth`` order. Both numbers start at one, with the module caller first.
``caller_file``, ``caller_line`` and ``caller_column`` locate the call.
``caller`` names its enclosing module or function and ``context`` identifies
the construct, such as ``continuous assign``, ``always_ff`` or ``function``.
Additional chains can appear later in the report. The summary retains
``report.path``, ``count.naja_unsupported_error.codes`` and the escaped
exception text in ``failure.reason``.

C++ callers use ``SNLSVConstructor::ConstructOptions::diagnosticsReportPath``:
a path selects the destination; ``std::nullopt`` or an empty path disables the
file. The default remains ``naja_sv_diagnostics.log`` for every entry point.

Set ``SystemVerilogConfig(frontend_options={"slang": ["--timescale=1ns/1ps"]})``
to supply the default
time unit and precision for design elements that do not specify a time scale.
Explicit source ``timeunit`` / ``timeprecision`` declarations and `` `timescale``
directives retain their normal precedence over this fallback. Omitting this option leaves the frontend default unchanged. Slang validates the
``<unit>/<precision>`` value during loading and reports invalid values as
``SystemVerilogSyntaxError``. This setting does not add simulation or delay
support to Naja.

``SystemVerilogConfig`` validates path, boolean, define, and warning-suppression
fields when it is created and again when loading begins.  Entries in
``suppress_warnings`` are warning names such as ``"width-trunc"``; omit the
``-W`` or ``-Wno-`` command-line prefix.  To load only from a command file,
pass an empty file list and set ``flist``.

SystemVerilog concurrent assertions
-----------------------------------

Concurrent assertions are ignored by default during netlist construction.
The diagnostic code ``ignored_concurrent_assertion`` records discarded
assertions. Slang still parses and elaborates source, so malformed assertions
can still be errors. Enable source capture explicitly:

.. code-block:: python

   config = netlist.SystemVerilogConfig(preserve_assertions=True)
   top = netlist.load_system_verilog("checked.sv", config=config)

The raw loader accepts ``NLDB.loadSystemVerilog(..., preserve_assertions=True)``;
C++ uses ``SNLSVConstructor::ConstructOptions::preserveAssertions``. All default
to false. There is no direct Python property-creation API.

Capture creates one input-only NLDB0 ``naja_formal_property`` instance per
module-level ``assert property``, ``assume property`` or ``cover property``.
The former temporal expression graph has been removed. Property content is
stored as string parameters declared on the shared canonical model, with
separate parameter overrides on each instance:

.. list-table:: Source capture parameters
   :header-rows: 1

   * - Parameter
     - Content
   * - ``PROPERTY_TEXT``
     - For directly written assertions, the exact bytes between the outer property parentheses, including whitespace and comments.
   * - ``TEXT_ORIGIN``
     - ``0`` for original source; ``1`` for a macro-expanded property token stream.
   * - ``STATEMENT_TEXT``
     - Expanded assertion syntax, including labels and pass/fail action blocks.
   * - ``ORIGINAL_TEXT``
     - The original assertion source; for macros, the invocation printed from retained syntax trivia.
   * - ``CONTEXT_TEXT``
     - Referenced property/sequence declarations, resolved lexical parameters, and inherited clocking/disable context.
   * - ``SOURCE_FORMAT``
     - ``systemverilog`` for this frontend. The primitive contract itself is language-neutral.
   * - ``KIND``
     - ``0`` for assert, ``1`` for assume, ``2`` for cover.
   * - ``BINDINGS``
     - Versioned source-symbol names relative to the containing model, types, DATA offsets/widths, signedness and four-state flags.

``DATA[width-1:0]`` connects the referenced packed signals, including clock,
reset, predicate and action-block references. Each symbol occupies one
contiguous slice, with its least significant bit at the slice's lowest DATA
index. References are ordered by deterministic AST traversal, not pointer or
hash order. A constant-only property uses one dummy DATA bit tied to zero.
There are no separate CLK/DISABLE ports and no parsed temporal CONFIG parameter.
The C++ API ``NLDB0::getFormalProperty(instance)`` returns the source capture
and its binding table; existing Python instance/parameter traversal can inspect
these same values without a new property-specific API.

Four-state ``logic`` signals, case equality/inequality, history functions,
sequence delays/repetitions, multiclock expressions, and reporting action blocks
can now be retained as text without interpreting their semantics. This does
not mean Naja can execute or prove them. No monitor registers, truth table,
sequential-cell model or solver logic is created. A consumer must explicitly
recognize this opaque source representation and implement its own semantics.

The capture includes named declarations and resolved parameters. For calls
to module-local automatic functions with input arguments, it retains the
function declarations and binds packed signals read by the functions,
including reads in nested calls. Capture also includes the declarations and
signal bindings for named and global clocking events within the module.
Functions that write outside their scope,
procedural assertion activation contexts, hierarchical signal taps, and
other references without a faithful local packed net binding are diagnosed
when capture is enabled.

Labels, source locations, generate scopes and hierarchical instance occurrences
are retained. NajaIF saves the text and bindings verbatim and reconstructs the
canonical model in a fresh process; malformed or unconfigured captures are
rejected. The binding string uses the canonical grammar
``FPB1 count "name" "type" offset width signed four_state ...``. Strings use
C++ quoted-string escaping, counts/offsets/widths are unsigned decimal integers,
and flags are zero or one. Model WIDTH is immutable per canonical width.
Dead-logic removal retains the observation and its feeding cones. Verilog dumps
escape quotes, backslashes and line breaks in string parameters.

The current DB0 identity version is 7; older snapshots must be regenerated.
Verilog/DOT exports preserve structure and text,
not executable assertion behavior.

VHDL
----

.. code-block:: python

   from najaeda import netlist

   top = netlist.load_vhdl("design.vhd")

For a supported structural file containing multiple design units, select the
top entity explicitly:

.. code-block:: python

   top = netlist.load_vhdl("hierarchy.vhd", top="soc_top")

To load a design that declares external cells as VHDL components, enable
``blackbox_unknown_components`` on the load that elaborates the instances.
By default an unbound component raises a missing-entity error.

.. code-block:: python

   top = netlist.load_vhdl(["parts.vhd", "top.vhd"], blackbox_unknown_components=True)

The loader first looks for an entity or a primitive. If neither matches, it
creates a leaf black box in the library that owns the visible component
declaration. Direct entity references still require a binding.

Instances of the same component share a model. Its scalar and one-dimensional
logic ports preserve the declared directions and bounds. Omitted or explicitly
open inputs use their declared defaults. Generic defaults become model
parameters and generic map actuals become instance parameters. Required
generics still require actuals. If instances resolve to different port bounds,
the loader reports an interface mismatch.

Python VHDL loading emits a :class:`RuntimeWarning` on each parser invocation
because the frontend is in Beta mode. Its supported language subset and behavior
may change between releases.

The RTL path can infer the top when exactly one entity is not instantiated by
another design unit, including instances inside nested generate statements.
If there are several roots or no root, pass ``top`` explicitly.

VHDL loading is experimental and implements a bounded, two-state RTL subset.
It supports integer and boolean generic defaults and explicit generic maps, constrained
arrays, static indexing and slices, nested ``for`` loops, ``for generate`` and
static ``if``/``elsif``/``else generate`` statements, component instances, vector registers, synchronous reset/enable,
asynchronous reset/set,
and immediate process variables. Generated instances can bind indexed or sliced
ports; integer constant tables can supply their generic values. Architecture
and package constants may use positional array aggregates, including
unconstrained array types with ``natural``, ``positive``, or ``integer`` indices.
Constrained arrays also support static index choices, ranges, grouped choices
(``|``), and a final ``others`` association, including nested arrays and integer
constant tables. Positional elements follow declaration order and may precede
``others``, but cannot be mixed with named index choices. Overlapping or out-of-range choices, missing elements, and
associations after ``others`` are rejected. Named array aggregates require
explicit bounds; unconstrained bound inference remains positional-only.

Static-range ``for`` loops in runtime functions, procedures, and processes support
unlabeled ``exit`` and ``next``, optionally followed by ``when`` and a condition.
``exit`` stops the innermost loop; ``next`` skips the rest of its current
iteration. Conditions may depend on signals or local variables. Lowering guards
later variable updates and scheduled signal assignments, including transfers
inside nested ``if`` and ``case`` branches. Loop bounds retain their declared
direction, and null ranges execute no iterations. Static function and initializer
loops also support these transfers. Labeled transfers and runtime ``while``
loops remain unsupported; transfers outside a loop are diagnosed.

Null internal array signals and variables retain their declared type, bounds,
and attributes while creating no hardware nets. Loops over their ranges execute no iterations;
indexing a null array is an error. Null top-level ports remain unsupported.
Architecture-local constants hide imported package constants, while duplicate
declarations within the same local scope remain errors. Package functions
continue to use their package's declarations.

Boolean signals, ports, and arrays use one bit per element while retaining
boolean type checking. Boolean array constants support static indexing in
constants and generate conditions, and dynamic indexing through the existing
read-only memory representation. Nested and enumeration-indexed constants are
supported. Architecture-local scalar functions can capture integer-indexed
boolean arrays; static package-function array lookups remain unsupported.
Intermediate integer addition/subtraction retains the supported 32-bit width;
assignments to constrained hardware integers use their declared width.

Pure functions returning a scalar integer or boolean may also accept
one-dimensional integer-array constants or forward integer-array parameters.
Array type identity and element subtypes are checked. Unconstrained formals
retain the actual bounds; constrained formals map elements by position into
their declared bounds and direction. Indexing, scalar bounds attributes, and
``for`` loops over the parameter's ``'range`` are evaluated statically.
Architecture-local functions capture preceding integer-array constants, including
for default arguments. Array actuals currently must be names; array-valued
returns, local array variables, aggregate/slice actuals, and enumeration-indexed
integer-array parameters remain unsupported.

Simple signal wiring assignments such as ``y <= a;`` use canonical DB0 Assign
instances, one per bit. ``Equipotential.Mode.TRAVERSE_ASSIGNS`` crosses these
connections, including slices and positional vector mappings. Constants remain
net driving types; logic gates, multiplexers, and registers remain traversal
boundaries.

Conditional generates select the first true branch at elaboration time, using
static boolean expressions built from integer/boolean generics, constants, enclosing
loop parameters, and supported static package functions. Only the selected
branch creates hardware. Generate bodies may contain assignments, instances,
clocked processes, and nested conditional or loop generates. Instance names
retain generate scope prefixes. Generate-local signals, constants, array types,
record types, subtypes, and pure subprograms are elaborated in declaration order. Each loop iteration has
independent local nets and register initialization; local names do not escape
their body. Eligible generate-local arrays use the same RAM inference as
architecture-local arrays; other arrays retain register/mux lowering. Shadowing an outer name,
local components, alternative labels, and explicit branch-body
``end`` statements remain unsupported and are diagnosed.

Unguarded VHDL blocks accept optional ``is``, local signals, constants, types
and supported subprograms. A block can contain assignments, processes, instances,
generates and nested blocks. Local signals and instances retain the block label
as a name prefix, and local signal and constant bindings end at ``end block``.
Block guards and block generic and port clauses are rejected with diagnostics.
Local component and alias declarations are unsupported. A block declaration
cannot hide the target of an outer alias or an outer record with inferred memory.

Record types declared in packages or architectures support nested records,
arrays of records, field selection, whole-record and field assignments, and
positional or named record aggregates. Named aggregates must supply every field
exactly once; a sole ``others`` association is also supported when its value
matches every field type. Record ports are flattened to one SNL bus in declaration
order, recursively, with the first field at the most significant end. Original
vector directions determine the order of bits within each field. Record type
names remain distinct for assignment checking. ``std_ulogic`` and
``std_ulogic_vector`` use the same lowering as their resolved counterparts;
multiple drivers remain unsupported. ``std_logic`` and ``std_ulogic`` literals
preserve ``X`` and ``Z`` as SNL constant nets, including vector strings,
binary/octal/hex bit strings, aggregates, constants, mux inputs, and register
data. All nine logic literals are accepted: ``L`` maps to zero, ``H`` to one,
and ``U``, ``W`` and ``-`` to X. This strength-free synthesis mapping also
applies to generic and port defaults, signal initializers, expressions,
equality/inequality and case choices; for example, ``enable = 'H'`` tests
for one. Lowercase logic letters are accepted too. ``bit`` and ``bit_vector``
remain binary. Equality and case choices use RTL logic operations with the
mapped values; X is an unknown operand, not a wildcard. Choices that map to
the same value are diagnosed as duplicates. Explicit ``X``/``Z`` operands in
numeric arithmetic and ordering comparisons remain unsupported.
Nine-valued simulation is unsupported. Asynchronous reset values must remain binary.

Defaults on ``out`` and ``buffer`` ports are supported for scalars, vectors
and records, including package constants. Each undriven bit receives its
default value; locally registered bits retain it as DFF ``INIT``, and
combinationally driven bits ignore it. This applies independently to fields
and slices of partially driven ports. Defaults on input ports apply to omitted
or explicitly ``open`` associations, including package component declarations,
and are evaluated in the interface's declaration scope. Top-level input ports
remain external inputs.

Scalar and constrained vector ``inout`` ports become bidirectional SNL terminals.
Port maps connect them to the same signal for driving and readback. A concurrent
conditional assignment that selects between data and ``'Z'`` uses an NLDB0
tri-state driver.
The inactive driver releases the shared net so readback can see an external
driver. This uses the strength-free RTL value domain described above.
``inout`` defaults, multiple drivers on the same bit within one architecture,
and ``linkage`` ports remain unsupported.

Array objects and constrained user-defined array types support ``'left``,
``'right``, ``'low``, ``'high``, ``'length``, and ``'ascending``. Bounds and
direction come from the declared subtype, including ascending and nonzero-based
ranges. Record fields, slices, and statically indexed nested arrays retain their
own bounds. Attribute queries do not read signal or variable values, so output
ports and uninitialized process variables can supply bounds without introducing
hardware reads or sensitivity-list dependencies.
``'range`` and ``'reverse_range`` may supply port, signal, and variable bounds,
process-loop ranges, generate ranges, and array slices. Constrained array subtype
prefixes retain their declared bounds, including inside runtime functions. The optional dimension argument must
be the static integer ``1``. Enumeration-indexed arrays support ``'length`` and
``'ascending``; enumeration-valued bounds and ranges remain unsupported.
Unconstrained type prefixes, runtime-indexed prefixes, and array attributes
inside static function bodies remain unsupported and are diagnosed.

Vector conversions between ``std_logic_vector``, ``std_ulogic_vector``,
``unsigned``, and ``signed`` preserve bit order and width, including ascending
source ranges. Logic-vector conversions require ``std_logic_1164``.
The ``signed`` and ``unsigned`` types from ``numeric_std`` and
``std_logic_arith`` are distinct. An unqualified type mark requires exactly
one declaration of that type name to be visible. These type conversions
preserve the operand width. Constrained vector subtype marks check the length
and supply the result bounds.

The visible ``std_logic_1164`` functions ``to_bit``, ``to_stdulogic``,
``to_bitvector``, ``to_stdlogicvector``, and ``to_stdulogicvector`` support
positional and named arguments. Vector results have normalized bounds
``length-1 downto 0`` and preserve element order. ``to_bit`` and ``to_bitvector``
map explicit nonbinary literal values to the ``xmap`` argument (default ``'0'``),
including X/Z constants; literal ``'L'`` and ``'H'`` map to zero and one.
Dynamic inputs follow the frontend's two-state synthesis subset. Local
subprograms with the same names retain normal name hiding and call semantics.

Explicit conversions through visible scalar type or subtype marks preserve
values and nominal type identity: ``std_logic`` and ``std_ulogic`` are
interchangeable, while ``bit``, ``boolean``, and user-defined enumeration types
accept operands of their own base type. Unrelated enumeration types are rejected.

Identifier-based enumerated types declared in packages, architectures, and
generate bodies support internal signals, variables, constants, record fields,
and arrays. Literals are encoded by declaration position using at least one bit;
explicit initializers are preserved. Type identity is retained for assignment and
equality/inequality and ordering checks. Cases may cover all declared literals without an
``others`` branch, including types whose literal count is not a power of two.
Enum ports and overloaded identifier literals are supported when their nominal
type is unambiguous from context. A literal may share a name with a function.
Enumeration ``'pos`` preserves ordinal values, and ``'val`` converts integer
ordinals back to the nominal enum type. Invalid static ordinals are errors;
invalid runtime ordinals produce X rather than wrapping onto valid literals.
Character literals, enumeration subtype constraints, other enum attributes, and
enum-valued static functions remain unsupported. Implicit enum initialization is not synthesized.

Pure package functions with static integer and boolean arguments can compute
constants, generic defaults, vector bounds, and constant expressions. The
supported bodies contain local scalar variables/constants, variable assignments,
``if``/``elsif``/``else``, bounded ``for`` and ``while`` loops, nested function calls, and early
``return`` statements. Unlabeled ``exit`` and ``exit when`` leave the innermost
function loop; labeled exits and process-loop exits remain unsupported. Positional and named actuals and default arguments are
supported. Defaults and function bodies resolve package declarations rather
than caller-local names. Integer arithmetic includes division, ``mod``, ``rem``,
exponentiation, and ``abs``; boolean comparisons and logical operators preserve
short-circuit evaluation. Subtype violations, overflow, missing returns,
ambiguous overloads, and excessive recursion or evaluation work are diagnosed.
Static ``boolean(...)`` conversions accept boolean operands, including comparisons
and nested conversions, in constants, generic defaults, and function bodies.
Short-circuited operands are type-checked without evaluating their values;
integer-to-boolean conversions are rejected.
Pure package and architecture-local functions can also lower binary scalar and
vector arguments and results to combinational hardware. Unconstrained vector
formals retain actual bounds; constrained formals bind by position. Calls support
positional/named arguments and declaration-scope defaults, nested pure calls,
local binary variables/constants, variable initializers, bounded ``for`` loops,
array attributes, ``if`` statements, and ``case`` alternatives. Early returns
may occur inside runtime branches and bounded loops, with remaining statements
providing a fallback return. Every reachable path must return a value. Function
scopes resolve package or captured declaration constants rather than caller-local names.
Integer and boolean function arguments may be static or runtime values. String
evaluation, impure functions, branch-dependent return bounds, ``exit`` statements,
local declarations conflicting with formal parameters, and shadowed loop
parameters remain unsupported and are diagnosed. Locals may hide imported or
captured outer names.
Missing returns, incompatible types/widths, function reads before definite assignment,
excessive recursion, and excessive elaboration work are errors.

Architecture-local pure functions also support static integer/boolean evaluation.
Bodies and default arguments use declarations visible at the function declaration,
including enclosing generics and scalar constants. Binary runtime functions also
capture visible binary constants. Overloading and architecture function forward
declarations remain unsupported.

Input port maps accept character, string, and binary/octal/hex bit-string
literals in positional or named associations, for direct entities and components.
The formal port supplies the type and bit order, including ``X``/``Z`` for logic
types. Input actuals also accept supported expressions, function calls, and aggregates
with the formal type as context. Output actuals must select writable signals.
Width/type mismatches and unsupported values are rejected.

Named port associations may select vector elements, slices, and record fields
on the formal side, for example ``data_i(0) => data_bit``. Individual associations
must be consecutive and cover every scalar subelement exactly once. Overlaps,
missing elements, invalid directions or bounds, and type/width mismatches are
errors. Formal index expressions currently support integer literals, locally
static integer constants, and predefined arithmetic; generics and generate
iterators cannot be used as formal indices. Actual selections may still use
elaboration-time generic or generate values. Component selections use the
component's bounds and bind to the entity by position. Whole output ports may be associated with ``open``, including scalar,
vector, and record ports in positional or named maps. Their instance terminals
remain unconnected, matching SV empty output connections, without a warning.
Whole output ports may also be omitted from named maps or left off the end of
positional maps, with the same unconnected result. Inputs without defaults must
be associated; explicit ``open`` inputs remain unsupported. Individual formal
elements or slices cannot be associated with ``open``, and partially associated
ports must still cover every element.
As with connected record ports, their type package currently needs to be visible
in the instantiating scope as well as the child entity.

Processes may repeat their opening label in ``end process label;``, including
combinational, clocked, and asynchronous-reset processes inside generates.
The closing label is optional; when present it must match the opening label.
Basic identifiers are case-insensitive, while extended identifiers retain case.

Arrays may use an enumeration as their index type, for example
``type requests_t is array(device_t) of request_t;``. Element order follows the
enumeration declaration, with nominal index-type checks. Enum literals and
constants select elements directly, including record elements in port maps.
Explicit enum ranges, descending slices, and unconstrained enum-indexed arrays
with explicit object bounds are supported. Runtime enum indices use mux reads
and decoded signal writes; clocked enum-indexed arrays retain register lowering
rather than RAM inference. Integer-indexed arrays reject enum indices, and
enum-indexed arrays reject integer or unrelated-enum indices. Enumeration-indexed
integer constant tables and enumeration subtype declarations remain unsupported.


Concurrent selected assignments (``with ... select``) support static choices,
grouped choices, and a final ``others`` alternative, including inside generates.
They share case-statement type, duplicate-choice, and coverage checks and lower
to combinational multiplexers. Delays and matching selections remain unsupported.

The netlist loader honors case-insensitive ``translate_off`` / ``translate_on``
comment directives, such as ``-- pragma translate_off`` and
``-- pragma translate_on``.
Excluded simulation code contributes no hardware; source locations are preserved.
Nested, unmatched, and unterminated regions are rejected. Ordinary lexer/parser
calls retain simulation code unless their synthesis option is enabled. Unmarked
file declarations and other simulation operations remain unsupported.
In synthesis mode, assertion and report statements are parsed but ignored,
including their conditions, messages, and severity (even ``failure``).
Configuration assertions therefore do not validate generic values for now.
Elaboration can compare unconstrained ``string`` constants from packages and
local declarations in ``if ... generate`` conditions. Supported initializers
are string literals, static string names, and concatenations of those values.
RTL elaboration keeps undriven output bits and undriven bits read from internal
signals connected to their nets without adding a driver. The
``undriven-signal`` warning identifies the declaration and counts the affected
bits. Explicit declaration initializers still supply a value when no driver is
present.

Each load emits one console warning per code. All occurrences, including source
locations, are written to ``naja_vhdl_diagnostics.log``, overwritten per load.
Internal re-parsing of retained dependencies does not repeat their parser
warnings. Unsupported hardware constructs still fail loading. Choose a report
path or select console-only output:

.. code-block:: python

   top = netlist.load_vhdl("design.vhd", diagnostics_report_path="logs/vhdl.log")
   # Alternatively: diagnostics_report_path=None for console-only warnings.


Additional VHDL RTL constructs
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Subtypes retain their base type and static bounds in packages, architectures,
and generate scopes. Sized and signed/unsigned binary, octal, hexadecimal, and
decimal bit-string literals preserve VHDL padding and truncation rules. Integer
literals support based notation and nonnegative exponents; static ``minimum``
and ``maximum`` accept integer and boolean operands. Logic-vector reduction
operators preserve their scalar element type.

Entity interfaces, architecture signals, and subprogram locals can hide imported
names. Duplicate direct declarations remain errors. Procedures support
constant inputs and variable or signal parameters in modes ``in``, ``out``,
and ``inout``. Variable writes take effect immediately. Writable variable
actuals must be definitely assigned when read, and variable outputs must be
assigned before returning. Signal parameters bind to signals, including record
fields and static selections. A signal assignment schedules a write to the
actual, and reads still see the current signal value. A concurrent procedure
call uses a combinational process with sensitivity derived from its input
actuals. Overlapping writable actuals are rejected. Signal-class function
parameters and file-class subprogram parameters remain unsupported.
Unconstrained array formals, including arrays of records, take their static
bounds and direction from the actual at each call. A positional aggregate
passed directly to an unconstrained user-defined array input takes its lower
bound from the array's index subtype.
Unconstrained logic-vector constants in architectures and processes take their
bounds and direction from the initializer. String and bit-string literals use
ascending bounds starting at zero. These declarations require a static value.
Procedures can initialize local unconstrained logic-vector constants from
vector values and local scalar constants from runtime integer or boolean
expressions.
Unconstrained integer process temporaries use signed 32-bit arithmetic; static
values assigned during loop unrolling may supply slice bounds. Numeric-vector
unary plus, minus, and ``abs`` and addition/subtraction with a scalar logic carry
are supported. ``shift_left`` and ``shift_right`` accept static natural counts
or runtime counts represented by nonnegative integer subtypes (including
``to_integer(unsigned_value)``). Runtime shifts use the canonical NLDB0 shift
primitive and retain every count bit; oversized counts produce zero for logical
shifts and the sign bit for signed right shifts. ``rotate_left`` and
``rotate_right`` currently require static natural counts.

Fixed-width vector slices may have runtime positions when their endpoint
expressions prove a constant width. They use canonical table-select primitives;
out-of-range reads produce X. Their results may be assigned by position or
returned from functions. A function can also return vectors with different
bounds on different branches when their widths match. Indexing runtime-bound
results or passing them to unconstrained function formals remains unsupported.
Constrained formals fix the bounds. Nested dynamic writes can select array
dimensions and record fields in signals or definitely assigned variables.
Hardware integer multiplication and ``mod`` by a static positive power of two
are supported.

``numeric_std.std_match`` supports a typed logic operand and a binary/don't-care
literal pattern in either order, scalar operands, and static logic values.
Untyped pairs of vector literals are ambiguous and rejected; unconstrained
``others`` comparison aggregates are also rejected. Concatenated aggregates
infer their own positional or explicit-choice bounds.

IEEE ``is_X`` uses synthesis semantics: a fully constant operand detects X/Z,
while a dynamic operand folds to false. No unknown-detection hardware primitive
is created. Synthesis attribute declarations/specifications for mapping hints
emit ``ignored-attribute`` warnings; attribute values do not affect the netlist.
Foreign subprogram attributes remain unsupported. Unused ``ieee.math_real.all``
imports are accepted; real constants and functions are not implemented.
Array dimensions remain bounded to 65,536 elements, with an aggregate limit
of 1,048,576 bits for arrays and records.

The NEORV32 default ``neorv32_top`` configuration remains a development target.
The complete core file list parses and resolves its named-library imports when
loaded into ``library="neorv32"``. Boolean/vector generics, array attributes,
and pure binary vector helpers now elaborate within the supported subset.
Additional ``numeric_std`` overloads and further constructs are still needed;
the complete top has not been validated.

Dynamic reads of constant arrays lower to read-only ``naja_mem`` instances
with ``WR_PORTS=0`` and ``INIT_ENABLE=1``. The instance ``INIT`` parameter
stores the contents, with address zero in the least-significant word. Binary
images use sized hexadecimal literals; images containing X/Z use sized binary
literals. Asynchronous ROM reads have read address/data terminals and
combinational timing arcs. Registered ROM reads additionally carry a clock and
optional output enable/reset controls, with sequential timing arcs. Both HDL
frontends use the same representation. The raw ``getMemoryInterface()`` query
exposes each read port's clocked status, clock, enables, reset and collision mode;
see :doc:`raw_api` for the dictionary fields. General signal or variable arrays use
``naja_table_select``, including signals whose constant drivers are encountered
after the read is lowered. Identical
lookups within a design share the primitive. Nonnegative ascending and descending
bounds are supported, including nonzero lower bounds. Indices can use
``conv_integer`` on a ``std_logic_arith.unsigned`` vector, on a
``std_logic_vector`` with both ``std_logic_arith`` and ``std_logic_unsigned``
visible, or on an integer. The integer overload
returns its argument unchanged, including signed values. The vector overloads
and ``numeric_std.to_integer(unsigned(...))`` accept up to 31 input bits.
Address bits are preserved so
out-of-range or unknown addresses produce X in exported Verilog rather than
wrapping to a valid entry. Dynamic negative bounds and signed ``to_integer``
remain unsupported. Inferred writable memories retain their existing memory
primitive lowering. Directly indexed array fields of signal records use the
same memory inference as standalone arrays, including inside generate scopes.
Whole-record state updates continue through the existing register lowering.

The RTL path supports ``numeric_std.unsigned`` and ``numeric_std.signed`` addition, subtraction,
multiplication, equality/inequality, ordering comparisons and concatenation. Arithmetic
and comparisons accept integer operands on either side: static signed 32-bit
integers, or hardware integers with supported nonnegative ranges. Unsigned
operations require natural operands. Scalar arithmetic converts the integer to
the vector's width; addition/subtraction retain that width, while multiplication
produces twice that width. Comparisons preserve the integer's full value, even
when it lies outside the vector's representable range. Static
``to_unsigned(value, size)`` and ``to_signed(value, size)`` calls and conversions between ``unsigned``, ``signed``,
and ``std_logic_vector`` are supported. ``to_unsigned`` also accepts dynamic integers with a supported nonnegative
representation, including enum positions. Signed arithmetic extends the sign bit.
``std_logic_signed`` vector addition, subtraction, multiplication and
equality/inequality are also supported.
The loader extends each operand to the result width before creating a word
operator. This also applies to ranged integer expressions and supported
``std_logic_unsigned`` addition and subtraction, including sources that
also import ``std_logic_arith``.
``std_logic_arith`` addition and subtraction support both vector types, as
well as ``integer`` and ``std_ulogic`` on either side of a vector. The
result can be used as a numeric vector or assigned directly to a
``std_logic_vector``. With one vector, the result has that vector's width.
With two vectors, the result has the larger width after reserving a sign
bit for the unsigned operand in a mixed signed/unsigned operation.
Vector literals in these overloads require an explicit type. Explicit X/Z
operands are rejected.
Static ``resize(vector, size)`` calls support unsigned zero extension and
truncation, and signed sign extension and sign-preserving truncation. Unsigned
resize and static selections of expression results propagate the required width
through arithmetic, conversions and nested expressions, so discarded high
arithmetic bits are not elaborated. Signed resize retains the original sign bit,
which may require the full arithmetic result width. Assignment alone does not
implicitly truncate numeric vectors: use ``resize`` or an explicit slice to
match the target length.
Loading preserves unused RTL signals and registers, and slicing an intermediate
signal does not propagate a smaller width back to its driver. Such designs may
still contain dead logic. For a pruned netlist, set the loaded design as the top
and run ``naja.NLUniverse.get().applyDLE()`` after loading; this also removes
unused RTL registers. Loading does not run DLE automatically.
VHDL signal wiring can retain explicit Assign
primitives; traverse Assigns when comparing arithmetic connectivity.
Explicit constant logic signal initializers on locally clocked registers are preserved
as DFF ``INIT`` parameters. Combinational drivers determine the synthesized
value of the bits they drive. The loader emits an
``ignored-combinational-initializer`` warning when dropping a declaration
initializer may change startup behavior. It omits the warning when the
initializer matches the proved startup value or affects only registered
data and enable paths after combinational settling. Bits without a driver
retain their declaration values, including in partially driven signals.

Arrays with one dynamically indexed, whole-word clocked write
site are inferred as canonical RAM primitives. Conditional write enables are
preserved, and clocked read assignments retain a separate output register,
including its enable and read-before-write behavior on address collisions.
Resetting address registers does not reset the RAM contents. Both ascending and
descending arrays with nonnegative 32-bit bounds are supported. Static initial
contents are preserved in the RAM initialization parameters. Arrays with
multiple syntactic write sites, whole-word writes inside loops,
writes in asynchronous-reset processes, or direct connections to child-instance
ports retain the register/mux lowering.

Partial-word RAM writes use the existing canonical per-bit mask representation.
A single syntactic write site may be unrolled across static loops when every
write uses the same decoded address. Disabled lanes retain their contents;
later assignments take priority for overlapping bits. Different simultaneous
addresses in this profile are rejected. Output ports may be read using
VHDL-2008 signal semantics, including pre-edge register values.

An architecture-level shared variable can infer a single-port or true dual-port
RAM from the legacy synthesis idiom for unprotected shared arrays. Each
rising-edge process writes one whole word, optionally under an enable
condition, and reads one word into a signal. An unconditional read after the
variable assignment sees the new word on a same-port address match. An
unconditional read before the assignment sees the old word. A read in the
write guard's ``else`` branch holds its previous output on any write by that
port, even when the read and write addresses differ. Each port keeps its own
clock. Inferred RAM depth can exceed the 65,536-element array expansion limit.
An ``others`` initializer for a shared array evaluates the repeated word once
and can also exceed that limit. Addresses must be provably within the array
bounds. For dual-port RAM, the ``multi_clock_memory_collision`` warning identifies
that results are unspecified when coincident edges access the same address and
either port writes.

Combinational processes accept ``process(all)`` or an explicit sensitivity list
covering every signal bit read. Explicit entries may name whole signals, nested
record fields, or static array elements and slices, such as
``process(packet.inner.data(3 downto 1), flags(2))``. Each entry covers exactly
the bits it selects. The same coverage check
applies to assignments outside a clock guard. Their bodies support ordered signal assignments,
immediate variables, static loops, and nested ``if``/``elsif``/``else`` and ``case`` branches.
Default assignments followed by partial conditional overrides preserve the last
assignment to each bit. Every driven bit must be assigned on every path; latch
inference is rejected. Variables must be assigned before use. Assignment proofs retain repeated ``if``
guards and ``case`` selections across intervening statements; unrelated guards
do not establish definite assignment. Reads of signals driven by the same process retain scheduled signal semantics.
They are accepted only when the local combinational dependency can be proved
acyclic; feedback cycles and unsupported dependency models are rejected.
Active ``wait`` statements remain unsupported.
Process constants and local shadowing are supported. Clocked process variables
retain values across activations, including individual record fields and vector
bits. Only incoming values used by the observable data path acquire DFF storage;
values overwritten before use remain immediate temporaries. Binary initializers
are preserved; implicit logic defaults become unknown hardware state, while
bit, Boolean, and enumeration defaults are zero. Retained integer values require
explicit initializers; retained Z initializers are currently rejected.
Scalar ``bit`` and ``std_ulogic`` conditions use VHDL-2008 condition conversion
in processes, runtime functions, and conditional expressions; explicit ``??``
is supported for these types. Binary inputs use their logic value, and static
X/Z conditions are false. Vectors require an explicit scalar test.
Combinational process variables must still be definitely assigned before use.
Processes used only for ignored assertions/reports and temporary calculations
create no hardware. Signal reads retain VHDL's scheduled
assignment semantics and are not replaced by earlier assignments in the body.

Sequential ``case`` statements support binary scalar/vector, boolean, and
nonnegative integer or enumerated selectors, grouped static choices (``|``), integer ranges,
and a final ``others`` alternative. ``null`` preserves the incoming assignment
state. Duplicate or overlapping choices and runtime choices are rejected.
Without ``others``, binary alternatives must cover the entire selector domain;
integer selectors require ``others`` in this profile. Choice expansion is bounded
to 4096 values. Cases in static package-function bodies remain unsupported.

Clock guards accept ``rising_edge(clk)`` or ``clk'event and clk = '1'``,
including parentheses around the guard or its operands, in both simple and
structured processes. An additional Boolean condition joined with ``and`` acts
as an enable and preserves the register value while false.
The clock can be an input port, an internal scalar signal, or a statically
selected scalar element such as ``clocks(3)``. The sensitivity list can name the
selected element or the enclosing vector. An explicit ``'event`` and level
comparison must refer to the same scalar element.

Asynchronous reset accepts a scalar equality to ``'0'`` or ``'1'`` before
the edge guard: ``if rst = '0' then ... elsif rising_edge(clk) then ...``.
Both reset and clock must appear in the sensitivity list. Reset values must
resolve to binary constants per bit; mixed reset-to-zero and reset-to-one values
are supported. Bits omitted from the reset branch hold their state while reset
is active, including at clock edges. Enables and explicit register initializers
are preserved. Dynamic asynchronous loads, multiple reset sources, and assignments
outside the clock/reset guard are rejected. General event-driven processes,
unsupported nonbinary values, multiple drivers, dynamic ``to_unsigned`` conversions and
general VHDL remain unsupported and are diagnosed. Argument and path errors
use the same Python exception categories as the other high-level loaders.
Frontend or lowering failures are reported as :class:`RuntimeError`.
RTL lowering errors include the original file, line, and column.

Both ``netlist.load_vhdl`` and ``najaeda.naja.NLDB.loadVHDL`` accept a single
path or a list of files in any order. All files are parsed before elaboration;
package declarations and entity/architecture dependencies resolve internally.
Omit ``top`` to infer the unique uninstantiated entity in the destination
library, or specify it explicitly when there are several roots. Missing units
and dependency cycles include the file, line, and column of the reference.

.. code-block:: python

   top = netlist.load_vhdl(
       ["firdec.vhd", "fir16.vhd", "types.vhd"], top="firdec_DSP")

Both loaders accept ``generics`` to specialize the selected or inferred top entity.
The C++ equivalent is ``VHDLConstructor::ConstructOptions::generics``.

.. code-block:: python

   top = netlist.load_vhdl("counter.vhd", top="counter", generics={
       "WIDTH": "16", "RESET_ACTIVE": "true", "LABEL_TEXT": "main",
       "MASK": 'x"00FF"',
   })

Use a dictionary of strings. Names are case-insensitive and values are static
VHDL expressions checked against the declared types and constraints. For a
``string`` generic, plain text is used verbatim. A value starting with a double
quote is parsed as a VHDL expression, so ``'"a""b"'`` supplies ``a"b``.
Omitted generics use their defaults. Child instances still use their own
generic maps and defaults. Unknown names, duplicate names differing only in
case, invalid values and missing required values raise errors.

Separate incremental calls on the same database remain supported. A single file with one entity that
requires generic values returns ``None`` when both ``top`` and generic overrides
are omitted. Its source is retained for later elaboration by its parent.
An explicit ``top`` or a nonempty ``generics`` dictionary requires immediate elaboration. The raw API
also supports package-only files returning ``None``; the high-level loader
expects a completed top design.

Boolean generic defaults and actuals use typed static expressions, including
references to earlier generics and supported pure scalar functions. Positional
and named maps work for both direct entity instances and component bindings.
Boolean values remain distinct from integers: ``0``/``1`` cannot replace
``false``/``true``. Boolean specializations have separate cached models, and
conditions can select generate branches or drive supported boolean expressions.
Required boolean generics follow the same deferred dependency-loading convention
as required integer generics.

VHDL generics also accept constrained logic vectors and supported static
records and user-defined arrays, including arrays of records. An unconstrained
array generic takes its bounds and direction from its actual or default.
A positional aggregate derives bounds from the index subtype. A named aggregate
derives its bounds from its explicit choices, including for a single element.
An aggregate containing ``others`` requires a constrained context. A constrained
formal uses its declared bounds and binds values by position. During elaboration,
array attributes can size ports or set generate ranges, and record fields can
supply constant operands. Null composite generic values and runtime actuals are
rejected.

Default component binding resolves each component generic from the instance's
actual or, when omitted, its component declaration default. Those values bind to
entity generics by name, regardless of declaration order or grouping. Entity
generics absent from the component use their entity defaults; a component generic
without an actual or default is an error even if the entity supplies a default.
Direct entity instantiation continues to use entity defaults. Component defaults
can reference earlier component generics and visible package constants. Effective
values appear on the specialized model's parameters, with model names based on
values that differ from the entity defaults. Configuration declarations and
explicit component binding indications are unsupported and produce errors.

VHDL semantic intent through the raw API
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

For source-aware tools, ``najaeda.naja.NLDB.loadVHDL`` accepts
``keep_ast_link=True``. This opt-in retains copied facts from VHDL RTL
elaboration: enum identity and ordinal encoding, declared signal/port types,
record fields, resolved array bounds and widths, generic defaults and overrides,
constants and supported declaration dependencies. It does not retain a Slang
compilation and does not identify FSMs from enum declarations.

.. code-block:: python

   from najaeda import naja

   universe = naja.NLUniverse.create()
   db = naja.NLDB.create(universe)
   top = db.loadVHDL(files=["types.vhd", "design.vhd"], top="top",
                     keep_ast_link=True, diagnostics_report_path=None)
   intent = naja.intentDescribe(top)
   if intent["status"] == "available":
       for declaration in intent["declarations"]:
           print(declaration["id"], declaration["name"])

Use ``intentDescribe`` for explicit availability and ownership, ``intentTypeOf``
for a retained signal or port's resolved type, and ``intentParametersOf`` for
elaborated generic and constant values. VHDL response fields are documented in
:ref:`raw-vhdl-intent`; existing SV response dictionaries remain unchanged.
The high-level VHDL loader does not yet expose intent retention.

Every attempted raw VHDL load invalidates the previous VHDL intent session in
that database. Failed loads, disabled retention, reset and destruction cannot
return old intent as live data. NajaIF snapshots preserve structural source
references but do not serialize semantic intent. Recover intent by re-elaborating
the original inputs in a fresh database with retention enabled. The same applies
to designs reused from the model cache without new elaboration.

Package-only loads can expose a declaration catalogue on their destination
library; values requiring elaboration report unavailable. Incremental loads
retain source ownership and ``work`` semantics, with effective values captured
in each newly elaborated specialization. Calls and selected-name dependency
resolution, some overridden defaults and unelaborated package constraints have
explicit limitations described in the raw reference.

VHDL source references
~~~~~~~~~~~~~~~~~~~~~~

VHDL loading records source declarations for entities, explicit instances, ports,
and signals, including bus bits. A model declaration identifies the entity;
its origins identify the architecture. Generated logic has source origins for
its expressions or processes, rather than textual declarations. Shared generated
logic can have several origins. Generic specializations and generate iterations
retain references to their original source syntax.

Use ``get_source_declaration()``, ``get_model_source_declaration()``, and
``get_source_origins()`` on high-level objects, or the equivalent expert methods
in :doc:`raw_api`. References carry ``provider="naja-vhdl"``, ``language="vhdl"``,
and ``representation="rtl"``. File coordinates remain local to each original
input across batch and incremental loads and logical libraries. Coordinates are
one-based, inclusive byte positions. Anonymous C++ string inputs use
``<source>`` as their filename.

The loader also populates the legacy ``get_source_range()`` location. Typed
references survive NajaIF snapshot round trips without retaining the AST or
requiring the source files to remain available. Live VHDL AST links are not
currently exposed.

HDL destination libraries
-------------------------

Both loaders accept a keyword-only ``library`` name, defaulting to ``"DESIGN"``:

.. code-block:: python

   top = netlist.load_vhdl("top.vhd", library="neorv32")
   top = netlist.load_system_verilog("top.sv", library="implementation")

The destination is a root ``NLLibrary`` in the current database. Basic names
match case-insensitively; extended names retain their case. Missing destinations
are created, while multiple matching roots are an error. Nested libraries and
other databases are not searched. This option chooses where SV designs are
stored; it does not add cross-library SV source binding.

For VHDL, named references such as ``cells.leaf`` and ``cells.types.all`` resolve
against these roots after a corresponding ``library cells;`` clause. ``work``
means the defining library of the current entity or package. Dependencies retain
their own library context, and identically named units in different libraries
remain distinct. ``std.standard`` and supported IEEE packages use built-in
providers; general standard-library source compilation is not supported.

Use ``use cells.types.word_t;`` or ``use work.defaults.width;`` to make an
individual package declaration visible. Selected imports also work for
supported IEEE types and functions, for example
``use ieee.numeric_std.to_unsigned;``. The
``ieee.std_logic_arith.conv_std_logic_vector`` integer overload accepts a
static positive size and produces a descending logic vector of that width,
using the low bits of the integer and sign-extending when needed.

Load package-only or generic-dependent files through the raw API first:

.. code-block:: python

   db.loadVHDL("types.vhd", library="cells")
   db.loadVHDL("leaf.vhd", library="cells")
   top_design = db.loadVHDL("top.vhd", top="top", library="DESIGN")

Liberty and primitive libraries
-------------------------------

.. code-block:: python

   from najaeda import netlist

   netlist.load_liberty(["NangateOpenCellLibrary_typical.lib"])
   netlist.load_primitives("xilinx")

The primitives library is available through
:func:`najaeda.netlist.get_primitives_library` for scripts that need to inspect
or create primitive-backed models.

Built-in Python primitive libraries attach combinational/sequential timing
arcs and characterize clock, data, enable, reset/set, and memory terms.  When
authoring a custom primitive loader, use the raw timing-model API described in
:ref:`Primitive timing modeling <primitive-timing-modeling>`.

Naja interchange
----------------

.. code-block:: python

   from najaeda import netlist

   top = netlist.load_naja_if("design.naja")
   netlist.dump_naja_if("roundtrip.naja")

Naja interchange preserves the SNL database more directly than Verilog and is
useful for round-tripping internal analyses and transformations. Since schema 0.3.0, it
preserves attributes on designs, scalar/bus ports and nets, individual bus bits,
instances, and instance terminals, including attribute order, duplicate names,
and string/number value types. This also preserves the attributes returned by
``get_attributes()`` after a dump/load round trip.

Snapshots written with older schema revisions must be regenerated from the
original input. Older dumps omitted attributes; upgrading cannot recover them.
The loader checks the schema revision and producer identity before reading the
payloads.

Verilog output
--------------

Generated flop and memory read-register models omit initialization when the
initial value is entirely unknown. Explicit known and partially unknown initial
values are preserved. Unused memory control inputs receive neutral constants.
A missing required input on an NLDB0 primitive raises an error identifying the
instance and pin; connect those inputs before exporting. Unconnected outputs
and unused ports on user modules remain permitted.

Use native dump methods when you need Verilog output from the underlying SNL
database.  The high-level package currently exposes Naja interchange directly;
for raw Verilog dump control, see :doc:`raw_api`.

Canonical primitive snapshot round trips
----------------------------------------

NajaIF snapshots include ``db0_interface.snl``, encoded with the existing
NajaIF database-interface schema. It preserves the canonical NLDB0 model
interfaces and parameter defaults independently of explicit instance parameters.
Loading recreates those models through NLDB0 before restoring instances, so
inherited memory reset settings, shift dimensions and table-select dimensions
survive a fresh-universe reload. Initialization data and other explicit instance
parameters remain attached to their instances; shared models remain shared.

The payload includes unused canonical models already created in DB0, because
compound-model IDs follow creation order. This retains original IDs even when
instances first reference models in a different order. The loader validates
recreated interfaces and rejects conflicting identities in an existing universe;
use ``netlist.reset()`` before loading an independent snapshot. It also rejects
missing definitions or incomplete signatures instead of guessing defaults.
Regenerate snapshots that do not contain the DB0 payload.

C++ callers using the separate interface/implementation operations must dump
DB0's interface as well as the user database and load DB0's interface first.
Canonical primitive terminals, timing arcs, roles and sequential/memory modeling
are reconstructed by Naja's existing primitive constructors.


VHDL RAM inference and initialization
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Supported clocked array signals can infer RAMs deeper than 65,536 words.
Indexed accesses use the RAM primitive with its declared depth. Array
initializers, whole-array reads and arrays lowered into individual nets still
have static elaboration limits.

VHDL signal and constant initializers can call supported impure functions that
read local text files during elaboration. Supported operations are read-only
``text`` file declarations inside functions, local ``line`` variables,
``endfile``, and two-positional-argument ``readline``, ``read`` and ``hread`` calls
for logic vectors. String arguments, static loops, conditionals and local array
updates are evaluated before constructing the memory. Runtime file I/O and
unsupported TextIO overloads remain errors.

Relative filenames resolve against the process working directory. File errors
and malformed data are diagnosed; initialization is never silently discarded.
The initializer function controls zero-fill, address order and EOF handling.
Arrays accepted by memory inference keep their contents in the writable memory's
initialization parameters instead of becoming register banks. Their data is
embedded in NajaIF snapshots, so reloading a snapshot does not require the file.
If an initialization file changes after its design has been cached in a library,
load into a fresh library rather than reusing the cached design. Existing array
size and elaboration-step limits continue to apply.

Clock-gate structure
--------------------

SystemVerilog and VHDL loaders preserve clock gates as unit primitives: a latch
captures the enable during the low clock phase, and an AND gate combines the
held enable with the clock. Test-enable OR logic remains explicit. Loading
preserves the original wrapper hierarchy and shared models, including when a
wrapper is used in both clock and data paths.

Removing the composite primitive also removes its library ID slot. Later
primitive families are renumbered, and snapshots with the previous DB0 identity
version must be regenerated.

Timing analysis recognizes supported decomposed clock-gate patterns without
rewriting this structure. See :doc:`raw_api` for analysis queries.

VHDL can express the source latch as a single ``if`` without ``else`` in a
sensitivity-list or ``process(all)`` process. This subset accepts uninitialized
scalar ``std_logic`` / ``std_ulogic`` signal targets with plain assignments;
process variables, indexed targets, ``bit`` defaults and explicit latch
initializers remain unsupported. The guard and all read signals must obey the
normal sensitivity checks. This preserves the existing hardware value subset;
it does not introduce a nine-state VHDL simulation model.


Progress reporting and cancellation
-----------------------------------

``load_gate_level_verilog``, ``load_system_verilog``, ``load_vhdl``,
``load_liberty`` and ``load_naja_if`` accept an optional ``progress=`` callable.
The raw ``NLDB.loadGateLevelVerilog``, ``loadSystemVerilog``, ``loadVHDL``,
``loadLibertyPrimitives`` and ``loadNajaIF`` entry points accept the same keyword.
Existing calls without a callback retain their behavior and netlist content.

.. code-block:: python

   from queue import SimpleQueue
   from threading import Event
   from najaeda import naja, netlist

   updates = SimpleQueue()
   cancel = Event()

   def progress(*, stage, detail, current, total):
       updates.put((stage, detail, current, total))
       return not cancel.is_set()

   # Run this load on the application's worker thread; drain updates on its UI thread.
   try:
       top = netlist.load_system_verilog("design.sv", progress=progress)
   except naja.NajaCancelled:
       pass

Callbacks run synchronously on the thread that called the loader. Naja never
invokes UI code or dispatches to a UI thread. Keep callbacks short and use a queue
or an application-specific dispatcher to update a UI. Python callbacks execute
with the GIL acquired; these entry points retain their existing GIL policy for
loading itself. Progress reporting does not make concurrent access to the Naja
database safe. Do not modify the database or re-enter a loader from a callback.

The callable receives four keyword arguments:

* ``stage``: a stable string from the table below.
* ``detail``: informational text such as a file, module or design name; may be empty.
* ``current`` and ``total``: work counts local to the stage. ``total == 0`` means
  indeterminate, even when ``current`` is nonzero. When ``total > 0``,
  ``current <= total``. Counts are not a percentage of the whole load.

.. list-table:: Stages in execution order
   :header-rows: 1
   :widths: 20 80

   * - Loader
     - Stages and units
   * - Gate-level Verilog
     - ``parse`` (setup), ``first_pass`` and ``second_pass`` (module visits,
       indeterminate total), ``done``. Parsing and object creation occur together
       within each pass.
   * - SystemVerilog
     - ``parse`` (slang source parsing), ``elaborate`` (slang compilation),
       ``construct`` (design visits, indeterminate total), ``done``.
   * - VHDL
     - ``parse`` (input files, or one in-memory source), ``construct`` (designs,
       indeterminate total), ``done``. Recursive child construction belongs to
       the outer construction stage.
   * - Liberty
     - ``parse`` (one file), ``liberty`` (cells in that file), repeated for each
       input file, then ``done``.
   * - NajaIF
     - ``parse`` (manifest), ``construct`` (interfaces, then connectivity;
       design counts with indeterminate total), ``done``.

Stage starts and completions are reported even for small loads. Intermediate
reports require both 64 work checks and approximately 50 ms since the previous
report. A large design can emit repeated counts while its contents are built.
Opaque parser and elaborator calls may remain indeterminate until they return;
there is no maximum cancellation latency. ``done`` is emitted only after success.

Returning the singleton ``False`` requests cancellation at that report and raises
``naja.NajaCancelled`` (a ``RuntimeError`` subclass). Other return values continue
loading. An exception raised by the Python callback propagates unchanged.
Cancellation is not transactional: some libraries, designs and connectivity may
already exist. The database and universe remain safe to destroy; discard them
before retrying a cancelled load. No ``done`` follows cancellation or failure.

C++ applications include ``NajaProgress.h`` and call
``setProgressCallback(naja::NajaProgressCallback)`` on any HDL or Liberty
constructor. For snapshots, set ``SNLCapnP::LoadingConfiguration::progress``.
The callback receives ``const naja::NajaProgress&`` and returns ``bool``;
cancellation throws ``naja::NajaCancelled``. The ``stage`` and ``detail`` string
views are valid only during the callback: copy them before queuing an update.
An empty callback disables reporting without clock reads or progress allocations.


Receiving native log messages
-----------------------------

Native loader warnings and diagnostic summaries can be forwarded to Python
logging with the opt-in ``najaeda.forward_native_logging()`` helper. Attach an
application handler to ``najaeda.native`` first. Python logging levels and
handler filters apply normally; ``trace`` is mapped to ``DEBUG``.

.. code-block:: python

   import logging
   import najaeda

   logger = logging.getLogger("najaeda.native")
   logger.addHandler(logging.StreamHandler())  # or your application's handler
   logger.setLevel(logging.INFO)
   handle = najaeda.forward_native_logging(level="info")
   najaeda.naja.set_console_logging(False)
   try:
       # Load or process a design here.
       ...
   finally:
       najaeda.naja.remove_log_callback(handle)
       najaeda.naja.set_console_logging(True)

Forwarding is synchronous on the native logging thread. Schedule UI changes on
your application's UI thread. The helper marks native records so the default
``NativeLogHandler`` does not send them back to the native console or file sinks.
Each helper call creates a registration; remove its handle when finished.
See :doc:`raw_api` for direct callback integration and callback lifetime details.

.. autofunction:: najaeda.forward_native_logging

Liberty cells in RTL designs
----------------------------

Load Liberty before elaborating SystemVerilog or VHDL. Instances bind directly
into the loaded primitive library, retaining its logic, sequential and timing
modeling; no cell HDL implementations are required.

.. code-block:: python

   netlist.load_liberty("cells.lib")
   top = netlist.load_system_verilog("design.sv")

In a fresh universe, the corresponding VHDL workflow is:

.. code-block:: python

   netlist.load_liberty("cells.lib")
   top = netlist.load_vhdl("design.vhd")

SystemVerilog uses exact cell and pin names. VHDL basic identifiers match cell
and pin names ignoring ASCII case; extended identifiers match exactly. Ambiguous
matches are errors, including names differing only in case for a VHDL basic
reference. Search is confined to root primitive libraries in the current database.

A visible VHDL component declaration binds automatically to a unique matching
primitive. Its declared types, array bounds and port order govern association
checking. Direct ``entity cell_library.cell_name`` references search only the
named logical library; ``work`` retains its normal source-library meaning.
Without an explicit entity declaration, direct primitive references use
``std_logic`` / constrained ``std_logic_vector`` ports and named associations.
Component declarations can use the frontend's supported bit or logic types.

Named SystemVerilog connections work without HDL stubs. Positional connections
require an explicit port-only HDL declaration. VHDL positional component maps
use the component declaration's order. Interface mismatches, behavioral HDL
collisions and unsupported bundle interfaces are errors.
Library declarations synthesized for elaboration never
become inferred top modules.

For a SystemVerilog primitive instantiated without an HDL stub, named
``#(.PARAM(value))`` overrides bind to the corresponding primitive parameters
by exact name. The loader stores the elaborated values on the instance.
Binary overrides retain the width of the elaborated expression and are stored
as sized binary literals. Omitted overrides use the model defaults. Unknown
names and positional overrides are errors.

For a VHDL primitive instance, a component or entity generic declaration
provides the type and default for each generic. Static actuals and effective
HDL defaults are stored on the instance as parameters. Each generic must
match a parameter declared by the primitive, using the same case rules as
ports. Named maps can also supply values directly when there is no HDL generic
declaration. In that case, the matching parameter determines the kind of
value expected, and a binary actual must supply its own width. Omitted
parameters with no corresponding HDL declaration keep their primitive defaults.

Logic values are stored as sized binary literals such as ``4'b1001`` or
``1'b1``, with vector bits in declaration order. Integers use decimal text,
declared real generics use real-literal text, strings store their contents,
and booleans use ``TRUE`` or ``FALSE``. Unsupported types, nonstatic
actuals, and unknown or ambiguous parameter names are errors.

The same workflows are available from the command line:

.. code-block:: console

   naja_edit -f systemverilog -p cells.lib -i design.sv --sv_top top -t snl -o snapshot
   naja_edit -f vhdl -p cells.lib -i design.vhd --vhdl_top top -t snl -o snapshot

Repeat ``-i`` to provide multiple VHDL files. ``--vhdl_diagnostics_report`` sets
its diagnostics path; an empty value disables file output. VHDL output is not
supported; select gate-level Verilog, SNL or DOT output explicitly.

Liberty modeling and NajaIF
~~~~~~~~~~~~~~~~~~~~~~~~~~~

NajaIF does not yet save all Liberty modeling. Keep the Liberty sources and
load them again before loading the snapshot:

.. code-block:: python

   netlist.load_liberty("cells.lib")
   netlist.load_naja_if("snapshot")

.. code-block:: console

   naja_edit -f snl -p cells.lib -i snapshot -t gate-level-verilog -o result.v

Use the same ordered primitive inputs and database layout as when the snapshot
was created. Snapshot references contain numeric library, model and terminal
IDs. Source-loaded primitive libraries are reused only when their serialized
interfaces agree with the snapshot; incompatible interfaces are rejected.
Loading a snapshot alone retains its stored interfaces and truth tables but
cannot restore Liberty sequential/timing modeling that was not serialized.

Word comparisons
----------------

Supported binary equality and ordered comparisons are retained as word-level
``naja_eq`` and ``naja_lt`` models by the SystemVerilog and VHDL frontends.
Operand extension follows the source language. Verilog dumps include portable
Verilog-2001 operator models, allowing downstream synthesis to choose the
implementation. Formal consumers must support the corresponding comparison
modeling metadata. Specialized wildcard and explicit nonbinary comparisons
retain their frontend-specific handling and diagnostics.
