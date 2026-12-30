Expert Raw API
==============

Design parameters returned by
:meth:`SNLDesign.getParameters() <najaeda.naja.SNLDesign.getParameters>` and overrides returned
by :meth:`SNLInstance.getInstParameters() <najaeda.naja.SNLInstance.getInstParameters>`
iterate in lexical parameter-name order.
This order is independent of name interning and is preserved across fresh-process
NajaIF reloads.

Elaborated RTL specializations
------------------------------

SystemVerilog and VHDL elaborated designs expose every resolved non-local
parameter/generic through
:meth:`SNLDesign.getParameters() <najaeda.naja.SNLDesign.getParameters>`.
The selected top retains
its source name even with non-default parameters. A child model retains the
source name if it is the only distinct specialization in its owning library;
multiple instances sharing that model do not require a suffix. When additional
specializations are loaded, existing model names may change while object and
instance references remain valid. All models expose the resolved values.
:meth:`getValue() <najaeda.naja.SNLParameter.getValue>` returns
source-language literal text (including quotes on string literals), rather than
an instance override. These parameters describe fixed elaborated circuitry;
changing an instance parameter does not re-elaborate it.
:meth:`getInstParameters() <najaeda.naja.SNLInstance.getInstParameters>`
therefore remains empty for these RTL instances. Use the raw API directly when
inspecting specialization metadata; high-level instance traversal still returns
the same specialized model.

The design attribute ``naja.source_module`` records the original module/entity
identifier. It is available without retaining source intent or a live AST:

.. code-block:: python

   model = instance.getModel()
   source_module = next(a.getValue() for a in model.getAttributes()
                        if a.getName() == "naja.source_module")
   resolved = {p.getName(): p.getValue() for p in model.getParameters()}

The ``naja.elaboration_signature`` attribute is a versioned internal identity
record; callers should treat it as opaque. ``naja.elaboration_name`` is an
internal naming hint used to restore qualified names when a later load adds
another specialization. Consumers should use
:meth:`getName() <najaeda.naja.SNLDesign.getName>` for the current name.
These attributes and resolved values
survive NajaIF save/load, cloning and fresh-process reloads. Gate-level Verilog
uses the specialized design names directly and omits these informational
parameter declarations, including VHDL literal text.

``najaeda`` ships two Python API levels:

* :mod:`najaeda.netlist` is the supported high-level API for most tools.
* :mod:`najaeda.naja` is the raw compiled extension module, historically also
  importable as top-level ``naja`` in some build layouts.

The raw layer is useful, but it is intentionally not the first documentation
entry point.  It exposes native SNL objects directly and assumes that callers
understand database ownership, object lifetimes, uniquification, and the SNL
hierarchy model.

Raw methods and module functions use camelCase, for example
:meth:`isClock() <najaeda.naja.SNLBitTerm.isClock>`,
:meth:`getNodes() <najaeda.naja.LogicCone.getNodes>`,
:meth:`createBinary() <najaeda.naja.SNLParameter.createBinary>`,
:meth:`fromString() <najaeda.naja.NLID.fromString>`, and
:func:`snapshotManifest() <najaeda.naja.snapshotManifest>`.
The source-intent helpers follow the same convention:
:func:`liveCompilation() <najaeda.naja.liveCompilation>`,
:func:`astSymbolOf() <najaeda.naja.astSymbolOf>`,
:func:`snlObjectsOf() <najaeda.naja.snlObjectsOf>`,
:func:`intentAvailable() <najaeda.naja.intentAvailable>`,
:func:`intentTypeOf() <najaeda.naja.intentTypeOf>`,
:func:`intentParametersOf() <najaeda.naja.intentParametersOf>`, and
:func:`intentPackageMember() <najaeda.naja.intentPackageMember>`.
Callers of the former snake_case spellings must switch to these names; those spellings are no longer exported. High-level
:mod:`najaeda.netlist` methods continue to use snake_case, such as
:meth:`Term.is_clock() <najaeda.netlist.Term.is_clock>`.
Dictionary keys returned by raw functions retain their
existing spellings.

.. _native-python-operations:

Python operations on native objects
-----------------------------------

``najaeda.operations`` provides Python operations on native objects from
``najaeda.naja``. Use it when your code already holds a native object and
should supply its own starting design.

.. code-block:: python

   from najaeda import netlist, operations

   # Starting from an SNLDesign:
   total = operations.count_leaf_instances(design)
   by_model = operations.count_leaf_instances_by_model(design)

   # Starting from the current project's top occurrence:
   total = netlist.get_top().count_leaf_instances()

Both functions take an ``SNLDesign`` and accept the keyword
``exclude_assigns`` (default ``True``). They count descendant primitive and
black-box occurrences, excluding the starting design. The histogram uses
``(database_id, library_id, design_id)`` keys. Recursive hierarchies raise
``ValueError``. For code using ``netlist.Instance``, the methods in :doc:`api`
use the same counting implementation.

Name and path lookup
~~~~~~~~~~~~~~~~~~~~

.. code-block:: python

   from najaeda import operations

   cell = operations.get_design(library, "cell")
   pin = operations.get_bit_term(cell, "input[-1]")
   wire = operations.get_bit_net(cell, "data[3]")
   if wire is not None:
       print(operations.bit_name(wire))  # data[3]

   result = operations.get_net_by_path(top, "u0/u1/data[3]")
   if result is not None:
       path, net = result

The bit lookups return a scalar or a bus bit. They check the literal name
first, so a scalar named ``data[3]`` takes precedence over bit 3 of ``data``.
Use a signed decimal index in brackets for a bus bit. A bare bus name,
missing bit or out-of-range index returns ``None``. ``bit_name(bit)`` formats
the local name of a bit net or bit term and raises ``TypeError`` for a whole bus.

Paths are relative to the supplied ``SNLDesign``. Separate instance names
with ``/`` and use exact spelling. Empty components raise ``ValueError``.
Both path helpers return ``None`` for a missing object. On success they return
a pair with an ``SNLPath`` first.

* ``get_instance_by_path(top, "u0/u1")`` returns the full path through
  ``u1`` and the ``SNLInstance`` for ``u1``.
* ``get_net_by_path(top, "u0/u1/data")`` returns the path to the containing
  instance and the scalar net, whole bus or indexed bit. A net directly in
  ``top`` has an empty path.

``get_design(library, name, case_insensitive=True)`` searches one library
using the native case-insensitive rules below. Pass ``case_insensitive=False``
for exact spelling. A missing design returns ``None``.

Case-insensitive name lookup
----------------------------

``NLDB.getLibraryCaseInsensitive(name)``,
``NLLibrary.getSNLDesignCaseInsensitive(name)`` and
``SNLDesign.getTermCaseInsensitive(name)`` accept a string and return a unique
matching object, or ``None``. They fold ASCII case independently of the process
locale and raise ``RuntimeError`` on ambiguity, even if one spelling matches
exactly. Existing lookup methods remain case-sensitive. Queries inspect current
names after creation, renaming or deletion and never rename native objects.
Library lookup searches database roots; design and terminal lookup search only
the receiver's immediate contents.

Use these raw methods directly for expert tools that explicitly need folded
lookup. No high-level instance lookup semantics change. HDL loaders select the
appropriate matching rule themselves: VHDL basic identifiers use folded lookup,
while extended identifiers and SystemVerilog names use exact lookup.

When to use the raw API
-----------------------

Use :mod:`najaeda.naja` when you need to:

* construct SNL objects using native factory methods;
* call a native method that is not wrapped by :mod:`najaeda.netlist`;
* inspect exact SNL IDs, paths, occurrences, libraries, or databases;
* use live SystemVerilog frontend intent helpers;
* debug the high-level API or compare wrapper behavior against native state.

Prefer :mod:`najaeda.netlist` for application code that edits hierarchical
designs.  If you edit raw objects directly, automatic high-level
uniquification does not protect you.

Importing the raw module
------------------------

Use the package export in user code:

.. code-block:: python

   from najaeda import naja

   print(naja.getVersion())
   universe = naja.NLUniverse.get()

Some development and test layouts also place the extension on ``PYTHONPATH``
as top-level ``naja``.  Prefer ``from najaeda import naja`` in documentation
and reusable scripts because it works with bundled package layouts too.  The
package-local extension takes precedence over a top-level module with the same
name, so an application file such as ``naja.py`` cannot shadow it.

Importing the native module does not write a performance report by default.
Set ``NAJA_PERF=1`` to write ``naja_perf.log``, or set ``NAJA_PERF`` to a file
path to select another destination. An unset or empty value disables the
performance report, which is appropriate when embedding Naja in a host Python
process.

Timing analysis also writes native TGraph pass measurements to this report:
graph construction (with DNL acquisition shown separately), constant propagation
when reset constraints are present, and clock propagation. C++ loop breaking and
numerical timing analysis use the same logger when invoked. Each scope reports
elapsed wall time and process memory, including memory deltas; these are not
hardware timing values or graph-specific allocation counts. Scopes close even
when a pass raises an exception. Enable the report before importing the native
module, for example ``NAJA_PERF=/tmp/timing_perf.log python analysis.py``.

Constant propagation
--------------------

``NLUniverse.applyConstantPropagation()`` evaluates combinational cells per
output bit when every output has a truth table. This includes word muxes, full
adders, and multi-output Liberty cells. Each proven constant output is rewired
independently; dynamic outputs retain their drivers. Vector select/update
evaluators require all inputs in the output's dependency set to be constant.
Metadata-only arithmetic, divmod and table-select tables currently remain
dynamic because they have no constant-reduction evaluator. Sequential models
and memories are excluded from this per-output path. Cells with a ``Q`` output
retain the legacy dispatch.

Multi-output cells are excluded from single-output cell reduction. Constant
propagation retains the instance; ``NLUniverse.applyDLE()`` can remove it once
all of its outputs are unused.

Content hashes
--------------

:meth:`getContentHash() <najaeda.naja.SNLDesign.getContentHash>` is available on
:class:`~najaeda.naja.NLUniverse`, :class:`~najaeda.naja.NLDB`,
:class:`~najaeda.naja.NLLibrary`, :class:`~najaeda.naja.SNLDesign`,
:class:`~najaeda.naja.SNLInstance`, :class:`~najaeda.naja.SNLTerm`,
:class:`~najaeda.naja.SNLNet` and their scalar/bus/bit
subclasses. It returns a 64-character lowercase SHA-256 string. Every call
computes from live objects, with per-call design memoization and no persistent
cache. Cyclic model hierarchies raise ``RuntimeError``. Physical PNL designs in
included libraries are unsupported and rejected.

:func:`naja.getContentHashVersion() <najaeda.naja.getContentHashVersion>` returns 1.
:func:`naja.getContentHashAttributeNames() <najaeda.naja.getContentHashAttributeNames>`
returns a fresh list containing
``dont_touch``, ``keep``, ``keep_hierarchy``. Matching is exact and case-sensitive;
attribute insertion order does not matter, duplicates do.
:func:`naja.getContentHashPropertyNames() <najaeda.naja.getContentHashPropertyNames>`
returns an empty list in version 1.
Source/RTL metadata, unregistered attributes/properties and private caches are
excluded. The manifest and producer identity are never read.

Primitive definitions, including truth tables and timing/sequential modeling,
are excluded; DB0 and primitive libraries are omitted during traversal. A DB
containing only primitive libraries is omitted too. Direct primitive design or
primitive-library hashes describe identity only. Instance hashes still include
the model reference, its identity digest, explicit parameter values and all
instance-pin connections/registered attributes. Primitive default parameters
are part of the excluded definition. Users must identify primitive semantics
separately when necessary; changing the model's ID or name changes its identity.

Term/net hashes include their IDs, names, types, bus bounds/bits and registered
attributes. Connectivity is included in design/instance hashes. A bus-bit hash
includes its ID, bit, direction/type and registered attributes. Scalar public
hashes include the scalar name. Hashes preserve the loaded ID namespace and
are not an equivalence test for differently named or numbered designs.

Use raw :meth:`SNLInstance.getContentHash() <najaeda.naja.SNLInstance.getContentHash>`
to identify a placement and its wiring in its parent. High-level
:meth:`netlist.Instance.get_content_hash() <najaeda.netlist.Instance.get_content_hash>`
deliberately returns its model design hash instead.
:func:`netlist.get_content_hash() <najaeda.netlist.get_content_hash>` is the
high-level universe wrapper. The frozen byte specification and golden fixture
are in `docs/content_hash.md <https://github.com/najaeda/naja/blob/main/docs/content_hash.md>`_
in the source repository.

Verilog dumps and primitive models
----------------------------------

:meth:`SNLDesign.dumpGateLevelVerilog <najaeda.naja.SNLDesign.dumpGateLevelVerilog>` and :meth:`NLDB.dumpGateLevelVerilog <najaeda.naja.NLDB.dumpGateLevelVerilog>` emit ``naja_primitives.v``
beside the structural output when Naja primitive models are needed. Include
that generated file when linting or simulating the dump. Use the models from
the same dump rather than a separately maintained primitive library.

For built-in Naja primitives, the dump preserves effective parameter values:
instance overrides take precedence over model defaults, and parameters are
emitted when those values differ from the generated module's defaults. This
applies to mux and sequential widths, flop initialization, memory dimensions
and controls, table-select dimensions, and division/remainder width and
signedness. Explicit overrides equal to a generated module default may be
omitted even when the specialized model has a different default. Ordinary
modules retain their own declared defaults.

Memory dumps contain one Verilog-2001 module per effective configuration used
in that dump. Each module declares an unpacked register array, explicit write
processes, and the configured asynchronous or registered reads. Read registers
and their initialization, enables, and resets are inside the memory module.
The modules are emitted in ``naja_primitives.v`` with the other built-in models.
Initialization contents remain instance parameters; equal configurations share
a module. Clocked reads sample pre-write contents unless their port specifies
write-first forwarding or no-change behavior. Independent write clocks retain
read-first collision semantics; coincident conflicting writes across different
clock domains have no defined priority.

Read-only memories use the canonical NLDB0 memory family with ``WR_PORTS=0``.
Asynchronous ROM models expose ``RADDR`` and ``RDATA``. Registered read ports
also expose ``RCLK``, ``REN``, and ``RRST`` buses; only configured controls are
used. :meth:`isSequential() <najaeda.naja.SNLDesign.isSequential>` returns true
when any read port is clocked. Instance ``INIT_ENABLE=1``
and sized ``INIT`` literals hold the contents, with address zero occupying the
least-significant word. Binary images use hexadecimal; X/Z images use binary.
The existing :meth:`getInstParameter <najaeda.naja.SNLInstance.getInstParameter>` API exposes these values. The model is shared
by equal memory dimensions, while contents belong to each instance. NajaIF
snapshots and Verilog dumps preserve the initialization. Unknown or out-of-range
ROM read addresses produce X in the generated model. C++ ``MemoryInterface``
accepts read-only interfaces with no write ports; NLDB0 clock/reset/write-term
getters return null for these models.

The generated division/remainder model implements signed and unsigned
quotient and remainder operations separately. The high-level
:meth:`najaeda.netlist.Instance.dump_gate_level_verilog` uses the same dumper; raw API
calls are not required for this behavior.

Deprecated names
----------------

Some raw names were renamed to camelCase to match the rest of the API.  The old
names still work, but they emit a ``DeprecationWarning`` saying they will be
removed in the next release, and forward to the new name:

* :meth:`naja.SNLParameter.create_string <najaeda.naja.SNLParameter.create_string>`, :meth:`create_decimal <najaeda.naja.SNLParameter.create_decimal>`, :meth:`create_binary <najaeda.naja.SNLParameter.create_binary>`,
  :meth:`create_boolean <najaeda.naja.SNLParameter.create_boolean>` ->
  :meth:`createString <najaeda.naja.SNLParameter.createString>`,
  :meth:`createDecimal <najaeda.naja.SNLParameter.createDecimal>`,
  :meth:`createBinary <najaeda.naja.SNLParameter.createBinary>`,
  :meth:`createBoolean <najaeda.naja.SNLParameter.createBoolean>`
* :meth:`naja.NLID.from_string <najaeda.naja.NLID.from_string>` -> :meth:`fromString <najaeda.naja.NLID.fromString>`
* ``naja.snapshot_manifest`` -> :func:`snapshotManifest <najaeda.naja.snapshotManifest>`
* ``naja.live_compilation`` -> :func:`liveCompilation <najaeda.naja.liveCompilation>`
* ``naja.ast_symbol_of`` -> :func:`astSymbolOf <najaeda.naja.astSymbolOf>`
* ``naja.snl_objects_of`` -> :func:`snlObjectsOf <najaeda.naja.snlObjectsOf>`
* ``naja.intent_available`` -> :func:`intentAvailable <najaeda.naja.intentAvailable>`
* ``naja.intent_type_of`` -> :func:`intentTypeOf <najaeda.naja.intentTypeOf>`
* ``naja.intent_parameters_of`` -> :func:`intentParametersOf <najaeda.naja.intentParametersOf>`
* ``naja.intent_package_member`` -> :func:`intentPackageMember <najaeda.naja.intentPackageMember>`

Memory interface inspection
---------------------------

Experts can inspect existing memory models through the raw API only:
:meth:`design.hasMemoryInterface() <najaeda.naja.SNLDesign.hasMemoryInterface>` returns a boolean, and
:meth:`design.getMemoryInterface() <najaeda.naja.SNLDesign.getMemoryInterface>` and :meth:`instance.getMemoryInterface() <najaeda.naja.SNLInstance.getMemoryInterface>` return
fresh dictionaries. These delegate to ``SNLDesignModeling``; they do not infer
memory behavior from terminal or design names. Use them for primitive modeling
and downstream tools that need the native memory interface. There is no
high-level :mod:`najaeda.netlist <najaeda.netlist>` wrapper.

The dictionary has the following fields (keys follow the C++ member names):

* ``width``, ``depth``, ``abits``: Python integers.
* ``resetMode``: one of ``"none"``, ``"async_low"``, ``"async_high"``,
  ``"sync_low"``, or ``"sync_high"``.
* ``clock``, ``reset``: raw :class:`SNLBitTerm <najaeda.naja.SNLBitTerm>` objects, or ``None`` when absent.
* ``readPorts``: an ordered list of dictionaries with ``address``, ``data``,
  and ``enables``, each an ordered list of raw :class:`SNLBitTerm <najaeda.naja.SNLBitTerm>` objects.
  Each port also has ``clocked`` (boolean), ``clock`` and ``reset`` (raw bit terms
  or ``None``), ``enable`` (an alias of the ``enables`` list),
  ``enableActiveLow`` (boolean), ``resetMode`` (the reset-mode strings above), and
  ``mode`` (``"read_first"``, ``"write_first"``, or ``"no_change"``).
  Read controls belong to that port, independently of the shared write clock
  and array reset. An absent enable means an unconditional read.
* ``writePorts``: an ordered list of dictionaries with ``address``, ``data``,
  ``mask``, and ``enables`` (ordered bit-term lists), ``extraWriteInputs``
  (an ordered list of ordered bit-term lists), and ``clock`` (a raw bit term
  or ``None``). A port clock of ``None`` inherits the shared ``clock``.

Empty collections remain empty lists. All port and bit ordering is preserved
exactly from C++; there is no sorting or conversion to names or IDs. In
particular, Liberty bus order and canonical DB0 memory bus order can differ.
Read-only memories have an empty ``writePorts`` list and may have no clock or
reset. The interface describes terminals and dimensions, not stored contents.

The instance getter uses the C++ **instance overload**: it resolves canonical
DB0 memory parameter overrides for dimensions and reset mode, clears an
unconnected shared clock/reset, and omits ports whose required terminals are
not connected. Consequently its interface may differ from the model's.
The returned terminals still belong to the **model design**, including for the
instance getter; they are not :class:`SNLInstTerm <najaeda.naja.SNLInstTerm>` objects or parent-design nets.
Parameter overrides do not resize or replace these model terminals. To obtain
an instance connection, use :meth:`instance.getInstTerm(term) <najaeda.naja.SNLInstance.getInstTerm>`. Wrappers retain the
usual raw-object lifetime rules; dictionaries do not take ownership of designs
or terminals. Editing the returned lists/dictionaries does not alter C++ metadata.

For a non-memory design :meth:`hasMemoryInterface() <najaeda.naja.SNLDesign.hasMemoryInterface>` returns ``False``. Both getters
raise ``RuntimeError`` if the design/model has no memory interface; they do not
return ``None`` or an empty interface. Native modeling errors (including invalid
instance parameters) are translated to Python exceptions using the standard raw
binding exception handling.

.. code-block:: python

   if instance.getModel().hasMemoryInterface():
       memory = instance.getMemoryInterface()
       for port in memory["readPorts"]:
           connections = [instance.getInstTerm(bit) for bit in port["data"]]

Object identity and hashing
---------------------------

Raw SNL objects returned by repeated accessor calls are not guaranteed to be
the same Python wrapper object.  Do not use ``id(obj)`` to identify nets,
terms, instances, paths, occurrences, or other wrapped SNL objects across
calls.  Use ``==`` for equality and use the wrapped object itself as a
``dict`` key or ``set`` element when the object is hashable.  Objects with a
native :class:`NLID <najaeda.naja.NLID>` hash from that :class:`NLID <najaeda.naja.NLID>`.  :class:`SNLPath <najaeda.naja.SNLPath>` and :class:`SNLOccurrence <najaeda.naja.SNLOccurrence>`
are hashable by composing the :class:`NLID <najaeda.naja.NLID>` values of their referenced objects.
:class:`SNLAttribute <najaeda.naja.SNLAttribute>` is hashable from its name and typed value.  Other raw value
wrappers without an :class:`NLID <najaeda.naja.NLID>` are intentionally unhashable.

Relationship to high-level wrappers
-----------------------------------

High-level wrappers store or recover native objects internally:

.. list-table::
   :header-rows: 1
   :widths: 28 36 36

   * - High-level object
     - Typical raw object
     - Notes
   * - :class:`najaeda.netlist.Instance`
     - :class:`najaeda.naja.SNLInstance` plus :class:`najaeda.naja.SNLPath`
     - Carries occurrence context; edits may uniquify.
   * - :class:`najaeda.netlist.Term`
     - :class:`najaeda.naja.SNLTerm`, :class:`najaeda.naja.SNLBitTerm`, or
       :class:`najaeda.naja.SNLInstTerm`
     - May represent top terms or instance terms.
   * - :class:`najaeda.netlist.Net`
     - :class:`najaeda.naja.SNLNet`, :class:`najaeda.naja.SNLBitNet`, or
       concatenated bits
     - Use high-level wrappers for hierarchical net edits.
   * - :class:`najaeda.netlist.Equipotential`
     - :class:`najaeda.naja.SNLEquipotential`
     - Native object used for flat connectivity.
   * - :class:`najaeda.netlist.Attribute`
     - :class:`najaeda.naja.SNLAttribute`
     - Metadata attached to SNL design objects.

Raw construction example
------------------------

The exact factory signatures are native CPython bindings.  The following
pattern shows the intended ownership flow:

.. code-block:: python

   from najaeda import naja

   universe = naja.NLUniverse.create()
   db = naja.NLDB.create(universe)
   lib = naja.NLLibrary.create(db, "work")
   design = naja.SNLDesign.create(lib, "top")
   universe.setTopDesign(design)

   a = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Input, "a")
   y = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Output, "y")
   n = naja.SNLScalarNet.create(design, "n")

   a.setNet(n)
   y.setNet(n)

For Verilator verification, :meth:`SNLDesign.dumpGateLevelVerilog(path, top_file_name,
verilatorSplitPackedSignals=True) <najaeda.naja.SNLDesign.dumpGateLevelVerilog>` annotates internal bus nets and packed
child-module ports with ``/* verilator split_var */``. Public top-module ports
are excluded. The keyword defaults to ``False``; comments affect Verilator's
dependency tracking and do not change the netlist logic or suppress warnings.
The high-level API exposes the same option through
:class:`najaeda.netlist.GateLevelVerilogDumpConfig <najaeda.netlist.GateLevelVerilogDumpConfig>`. Library-only dumps annotate internal nets
but leave module ports unannotated because no single public top is specified.

Object lifetime and safety
--------------------------

Raw objects are views of native C++ objects.  After calling :meth:`destroy() <najaeda.naja.SNLDesign.destroy>` or
after resetting/destroying the owning universe, database, library, or design,
do not keep using Python objects that referenced the destroyed native object.

The raw API also exposes shared model state.  Renaming, reconnecting, or
destroying an object through a raw handle mutates the underlying SNL object
directly.  If the same model is instantiated in multiple places, that change
can affect all occurrences unless you explicitly uniquify first.

SystemVerilog frontend intent helpers
-------------------------------------

The raw module includes expert helpers for live SystemVerilog frontend data:

* :func:`najaeda.naja.intentAvailable`
* :func:`najaeda.naja.liveCompilation`
* :func:`najaeda.naja.astSymbolOf`
* :func:`najaeda.naja.snlObjectsOf`
* :func:`najaeda.naja.intentParametersOf`
* :func:`najaeda.naja.intentTypeOf`
* :func:`najaeda.naja.intentPackageMember`

These helpers return plain Python data or capsules tied to the latest retained
SystemVerilog frontend state.  Treat capsules as opaque handles.

.. _raw-vhdl-intent:

VHDL semantic intent (first increment)
--------------------------------------

Use the raw API directly when a tool needs source declaration identities and
elaboration values. There is currently no high-level wrapper for these queries.
Existing SystemVerilog query dictionaries and Slang capsules are unchanged.

.. code-block:: python

   from najaeda import naja

   universe = naja.NLUniverse.create()
   db = naja.NLDB.create(universe)
   top = db.loadVHDL(files=["types.vhd", "design.vhd"], top="top",
                     keep_ast_link=True, diagnostics_report_path=None)
   catalogue = naja.intentDescribe(top)
   if catalogue["status"] == "available":
       declarations = catalogue["declarations"]  # ordered list, not a name-keyed map
   signal = top.getNet("current_phase")
   declared = naja.intentDescribe(signal)["declared_type"]
   resolved = naja.intentTypeOf(signal)
   parameters = naja.intentParametersOf(top)

``keep_ast_link`` defaults to ``False``. For VHDL it retains copied semantic
records, not a parser AST or a Slang compilation. This reuses the existing
source-intent retention option without introducing a second public option.
Capture reads the RTL elaborator's resolved shapes, declaration bindings and
values; Python does not parse or search source text to reconstruct semantics.

:func:`intentDescribe(object) <najaeda.naja.intentDescribe>` accepts an :class:`SNLDesign <najaeda.naja.SNLDesign>`, an ``SNLDesignObject`` or
an :class:`NLLibrary <najaeda.naja.NLLibrary>`. It returns an explicit ``status`` envelope. A retained design
has ``language="vhdl"``, ``entity``, ``architecture``, a specialization
``context`` and an ordered ``declarations`` list. An explicit instance also
has ``instance``, ``model_context`` and ``generic_actuals``; its context is
relative to its owning design. Compose parent instance contexts when walking
occurrences. Instances with identical actuals may share a model; distinct
specializations carry their own effective values. A signal or port has its
declaration record, ``declared_type`` and ``resolved_type``. Querying a bus bit
returns the whole declaration's intent, rather than inventing a VHDL bit type.
Generated helper objects without a declaration report ``status="unavailable"``.
This new envelope query currently provides VHDL data only; use the existing
intent queries for SystemVerilog.

Declaration records separate ``id`` from ``name``, ``canonical_name``, ``source``
and ownership (``library``, ``owner_kind``, ``owner``). IDs are opaque,
session-local identifiers for parser declarations, shared by specializations
of that declaration. They are not filenames, display names, persistent IDs or
SNL IDs. Use a declaration ID together with its elaboration context. Do not key
catalogues by display name: process-local declarations can shadow outer ones.
``lexical_scopes`` identifies enclosing processes and subprograms; ``scope``
contains the elaborated generate prefix where applicable. Basic identifiers
retain the frontend's case-insensitive canonical spelling; extended identifiers
retain case. Library ownership and ``work`` resolution use the same root-library
bindings as elaboration, including package imports.

For VHDL, :func:`intentTypeOf(signal_or_port) <najaeda.naja.intentTypeOf>` returns the resolved shape, for example
(the declaration and source dictionaries are omitted here):

.. code-block:: python

   {"status": "available", "name": "phase_t", "kind": "enumeration",
    "width": 2, "ranges": [], "encoding": "unsigned_binary_ordinal",
    "literals": [{"name": "resting", "ordinal": 0, "representation": 0},
                 {"name": "working", "ordinal": 1, "representation": 1},
                 {"name": "finished", "ordinal": 2, "representation": 2}]}

Enumeration encoding describes Naja's lowering, not a user-specified VHDL
encoding attribute. An enum type alone is not evidence of an FSM. Record shapes
contain ordered ``fields``, each with a resolved ``type`` and a ``declared_type``
where retained. Array shapes contain ordered ``ranges`` with ``left``, ``right``,
``direction`` (``to`` or ``downto``), ``length`` and ``index_kind`` (and an ``index_type`` declaration for enum indices), plus a
recursive ``element_type``. Widths come from resolved shapes, not from guessing
nominal types from SNL bus widths. The declared type preserves subtype aliases;
``subtype_constraint`` contains resolved subtype bounds when retained.

:func:`intentParametersOf(design_or_instance) <najaeda.naja.intentParametersOf>` returns
``{"status": "available", "language": "vhdl", "params": [...]}`` with generic
and constant declaration records. It does not use SV-specific ``localparam``
fields. For example, a generic overridden from 3 to 5 has:

.. code-block:: python

   {"name": "width", "kind": "generic", "overridden": True,
    "default_value": 3, "effective_value": 5,
    "default_expression": {"text": "3", "dependencies": [], "source": {...}},
    ...}

Defaults are evaluated in the declaration's effective preceding-generic
environment. Additional evaluation of an overridden default is restricted to
side-effect-free scalar expressions and supported string expressions. Other
defaults carry ``default_value_status``. Non-overridden defaults reuse the value
already computed by elaboration. Vector/record/enum constants carry bits in
Naja's declaration order, identified by ``value_format``; integer and boolean
values remain Python integers and booleans. Evaluated string constants carry a
Python string in ``effective_value``. Composite generics carry their
effective bits in the same declaration order and include ``resolved_type``
with the effective array bounds and record fields. ``expression`` and
``default_expression`` retain parser-delimited source and source coordinates.
Dependencies use declaration IDs when the elaborator's active binding is
retained. Calls, selected names and unavailable bindings report
``unsupported`` or ``unresolved`` explicitly; these are not text-search guesses.

Lifecycle and limits
~~~~~~~~~~~~~~~~~~~~

* The database owns a load session; private properties on live objects own the
  copied records and hold weak session references. No AST, netlist or Python
  pointers occur in returned dictionaries. Record storage is released with its
  owner. Returned Python dictionaries are independent historical copies.
* Every attempted raw VHDL load invalidates the previous VHDL session in that
  database, including argument errors, missing files and elaboration failures.
  A later non-retained load reports intent unavailable. Database/universe
  destruction (including reset) invalidates the session; querying a destroyed
  Python wrapper raises ``RuntimeError``. Object deletion removes its record.
* Incremental sources and package declarations still follow normal VHDL library
  retention. Each retained load describes its newly elaborated hierarchy.
  Package-only loads return ``None``; query the destination library for its
  declaration catalogue. Enum declarations and declared type/field information
  are available there, but constants and constraints needing elaboration carry
  an explicit unavailable status. Required-generic units deferred without a top
  have no elaborated intent until instantiated.
* An unchanged design returned from the existing model cache is not re-elaborated
  and its previous intent stays invalid. To enable intent for an existing
  non-retained or cached model, elaborate the source inputs in a fresh database
  with ``keep_ast_link=True``. Do not treat a cache hit as renewed semantic data.
* Semantic records are not serialized in NajaIF. Cold reload reports unavailable,
  even though source references survive. Re-elaborate the original VHDL sources
  in a fresh database with retention enabled to recover intent. Snapshot payloads,
  manifests, SNL ordering, IDs and connectivity are unaffected by retention.
* :func:`intentAvailable() <najaeda.naja.intentAvailable>` is a global availability hint across retained SV and VHDL
  data; use :func:`intentDescribe(object)["status"] <najaeda.naja.intentDescribe>` for VHDL object availability.
  :func:`intentTypeOf <najaeda.naja.intentTypeOf>` and :func:`intentParametersOf <najaeda.naja.intentParametersOf>` retain their legacy ``None`` result
  when no applicable live metadata exists. :func:`intentPackageMember <najaeda.naja.intentPackageMember>` remains an SV
  query; VHDL packages are selected explicitly through library catalogues and
  their ownership fields. Slang compilation/symbol capsule APIs remain SV-only.
* The supported VHDL language subset is unchanged. Unelaborated package records,
  function-local temporary evaluation frames, static integer tables, constrained
  enum subtypes and arbitrary dependency graphs are not a complete semantic model.
  The legacy unnamed-library C++ structural lowering path has no intent provider.

Integration for external intent tools
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

A VHDL ``load_intent`` implementation should retain its own ordered input and
library load configuration, create a fresh raw database, and call :meth:`loadVHDL <najaeda.naja.NLDB.loadVHDL>`
with ``keep_ast_link=True`` for the final hierarchy elaboration. For package-only
loads it should query the destination library. A VHDL ``get_intent`` implementation
can resolve its structural target, call :func:`intentDescribe <najaeda.naja.intentDescribe>` and, when available,
use :func:`intentTypeOf <najaeda.naja.intentTypeOf>` or :func:`intentParametersOf <najaeda.naja.intentParametersOf>`. Keep declaration IDs, occurrence
paths, model contexts and source references separate. Propagate unavailable and
unsupported fields; do not fabricate SV schema fields or infer FSMs. After a
snapshot reload or cached/non-retained session, offer source re-elaboration in a
fresh database. No external-tool implementation is included in Naja.

.. _primitive-timing-modeling:

Primitive timing modeling
--------------------------

Use the raw API when defining a primitive library in Python.  The high-level
:mod:`najaeda.netlist` API loads and consumes primitive libraries, while the
raw objects expose the definition-time timing decorators.

:meth:`SNLDesign.addCombinatorialArcs(inputs, outputs) <najaeda.naja.SNLDesign.addCombinatorialArcs>` declares every input/output
pair. Large declarations are stored as compact shared groups, including for
parameter-selected timing. Queries on designs and instances enumerate the same
dependencies in stable term-ID order without expanding the whole timing graph.
Duplicate arc declarations still raise ``RuntimeError``. Canonical DB0 primitives
reconstruct their timing groups when a NajaIF snapshot is loaded.

Primitive designs are hierarchy leaves.  Their interface, parameters, and
timing metadata can be defined directly, but they cannot contain instances.
Accordingly, :meth:`SNLInstance.create(owner, model, name) <najaeda.naja.SNLInstance.create>` raises
``RuntimeError`` when ``owner`` is primitive.  Passing a primitive as
``model`` remains the normal way to instantiate that primitive in a
non-primitive design.

VHDL and SystemVerilog loading can produce canonical ``naja_add__w...``,
``naja_sub__w...``, ``naja_mul__w...`` and ``naja_shift__...`` models.
Addition, subtraction and multiplication retain the low ``WIDTH`` result
bits after frontend operand sizing. All three have ``WIDTH``-bit ``A``,
``B`` and ``Y`` ports. The model family identifies the operation.
These word-level models expose conservative
combinational dependencies through :meth:`SNLDesign.getCombinatorialInputs <najaeda.naja.SNLDesign.getCombinatorialInputs>` and
:meth:`getCombinatorialOutputs <najaeda.naja.SNLDesign.getCombinatorialOutputs>`; they do not expose Boolean truth tables. Inspect
these models through the raw API when working on primitive-level analysis;
normal loading and exporting use the high-level API.

Sampled asynchronous loads
~~~~~~~~~~~~~~~~~~~~~~~~~~

Gate terminology distinguishes the representation from the Boolean operation:
SystemVerilog and VHDL RTL loading creates word-level bitwise primitives,
including width-one control logic. A normalized vector operation shares one
word gate across its lanes; constant folding and reuse of existing lane results
may reduce the width of newly created hardware. Logical operators and reductions
first form Boolean conditions, then use width-one word gates. Scalar gate
primitives remain available through direct construction and structural Verilog
loading. Gate-level Verilog export emits structural gates per lane, so a
structural Verilog reload can contain scalar gates. Code inspecting RTL instances should use ``isWordBitwiseGate()`` and
``getWordBitwiseGateSignature()`` instead of relying on scalar gate shapes.

``design.isScalarGate()`` identifies the existing one-bit gate family. An
``and_4`` reduces four individual bits to one bit; ``buf_4`` and ``not_4``
replicate one input bit to four outputs. The bus term in this family groups
separate one-bit operands or outputs. ``design.isWordBitwiseGate()`` identifies
one operation on equally wide operand buses, producing an equally wide output.
This remains the word family at width one. The C++ ``NLDB0::GateType`` is shared
because AND, OR, NOT and the other Boolean operations apply to either family.

``naja.getOrCreateWordBitwiseGate(type, nbOperands, width)`` creates or reuses a
canonical word-level bitwise primitive in an existing universe. Types are the
lowercase strings ``and``, ``nand``, ``or``, ``nor``, ``xor``, ``xnor`` (at least
two operands), and ``buf``, ``not`` (exactly one). Width must be positive.
Every pin is a bus ``[width-1:0]``, including width one. Output ``Y`` has term
ID 0; operands ``A0``, ``A1``, ... have IDs 1, 2, ... . Each output bit depends
only on the corresponding bit of each operand.

Use ``design.isWordBitwiseGate()``, ``design.getWordBitwiseGateType()``, and
``design.getWordBitwiseGateSignature()`` to identify these models; the signature
is a tuple ``(type, nbOperands, width)``. ``design.getWordBitwiseGateOperand(index)``
and ``design.getWordBitwiseGateOutput()`` return bus terms. Connect their bits using
``instance.getInstTerm(term.getBusTermBit(bit)).setNet(net)``.
Invalid native signatures
raise ``RuntimeError``; nonpositive Python constructor dimensions raise
``ValueError``. Width-one truth tables match the existing scalar gates;
wider models expose a separate truth table for each output bit.

The former gate API spellings are removed. Callers must use the explicit
``ScalarGate`` and ``WordBitwiseGate`` names shown above.

The terminology change preserves model and pin names, canonical IDs, signatures
and netlist behavior. It does not introduce another snapshot identity version.

These constructors are intended for experts building or inspecting primitive
netlists through the raw API. A high-level wrapper is deferred until the HDL
lowering adopts the family. Frontend lowering continues to create scalar gates.
NajaIF snapshots reconstruct these models from their parameters. Canonical
library identity version 9 supersedes version 8; existing snapshots must be
regenerated, and the current exact-build producer check also rejects snapshots
from other builds.

``naja.getOrCreateALDFF(width)`` returns a canonical NLDB0 primitive after an
``NLUniverse`` has been created. Use it directly when constructing or inspecting
storage with an asynchronous runtime load value; ordinary high-level design
loading creates it automatically, so a high-level construction wrapper is not
required. Width must be positive and is structural. Pins are scalar ``C`` and
``L``, and descending ``D``, ``AD``, ``Q`` buses of that width (including width
one). ``INIT`` is an instance-overridable binary literal, initially all X.

On a rising edge of ``C`` or ``L``, the primitive samples ``AD`` if ``L`` is high,
otherwise ``D``. Changes to ``AD`` alone and falling edges of ``L`` do not update
state. This is sampled-load semantics, not a transparent asynchronous load.
SystemVerilog lowering normalizes negative clock edges and active-low load
controls with inverters. NajaIF reconstructs the canonical model, roles, timing
arcs and sequential expressions in a fresh process.

The load control has role ``SNLTermRole.AsyncLoad`` with active level ``High``;
``AD`` bits have role ``SNLTermRole.AsyncLoadData`` and satisfy ``isDataInput()``.
Data setup dependencies are retained relative to both the load and clock events.
No combinational path from ``AD`` to ``Q`` is implied. The timing graph analyzer
currently reports sampled asynchronous loads as unsupported in its coverage
report and leaves them opaque rather than treating them as ordinary single-clock
flops.

Sequential-state dictionaries accept paired optional ``async_load`` and
``async_load_data`` Boolean expression strings in ``setSequentialModel`` and
``setSequentialModelFromParameters``. The former defines an additional rising-edge
sampling event and selects the latter over ``next_state`` on either sampling
event while active. Both fields require a flip-flop without clear/preset.
``getSequentialModel()`` exposes these fields as expression trees for states
with a sampled load. Existing state dictionaries without a load retain their
shape. Custom modeling decorations have the serialization limits described
below; the canonical DB0 ALDFF model is reconstructed on snapshot load.

Formal-consumer contract
^^^^^^^^^^^^^^^^^^^^^^^^

Read the instance-selected ``SequentialModel`` rather than inferring behavior
from the primitive name or timing arcs. For state bit ``i``, let ``C`` be
``clockedOn``, ``L`` be ``states[i].asyncLoad``, ``A`` be
``states[i].asyncLoadData``, and ``D`` be ``states[i].nextState``. The corresponding
Python keys are ``clocked_on``, ``async_load``, ``async_load_data``, and
``next_state``. In a two-state event model, the exact transition relation is::

   event = rising(C) or rising(L)
   state_i' = event ? (L ? A : D) : state_i

Evaluate all expressions against the same pre-update state and commit state
updates simultaneously. A simultaneous clock and load assertion performs one
update with load priority. Falling load edges and changes to ``A`` alone do not
update state. Do not form an event by taking a rising edge of ``C | L``: that
would hide clock edges while load is high, and load edges while clock is high.

An encoder must include the terminal and state dependencies of all four
expressions, resolve instance parameter overrides before consuming the model,
and apply the model's ``SequentialOutput.function`` expressions to stored state.
``INIT`` is an initial-state constraint, not the asynchronous load value;
unknown INIT bits must not be assumed zero. For canonical ALDFF, state ordering
is given by the output expressions, not an assumed correspondence between state
index and numeric bus index.

An encoder with only one sampling event per state must explicitly report this
model as unsupported until it can represent both events. Neither ignoring the
load fields nor replacing them with asynchronous set/reset or a level-sensitive
load is equivalent for arbitrary input traces. Any stable-during-load assumption
must be explicit in the proof environment.

Consumer conformance checks should cover load assertion with a stopped clock,
clock edges during load, load-data changes between sampling events, deassertion
without a clock edge, simultaneous assertions, both clock and load polarities,
feedback/enable paths, vector bit ordering, and fresh-process NajaIF reloads.

Sampled asynchronous set and reset
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Use :func:`najaeda.naja.getOrCreateAsyncSetResetDFF` to instantiate a canonical
NLDB0 flop directly. Its ports are scalar clock ``C``, set ``S`` and reset ``R``,
and vector data ``D`` and output ``Q``. Width, clock edge, control polarities,
priority and edge semantics are structural. ``INIT`` can be set on each
instance. The HDL loaders construct the primitive for supported SystemVerilog
and VHDL forms.

The optional state-dictionary field ``sample_clear_preset_on_assertion=True``
requires a flip-flop with both ``clear`` and ``preset`` expressions.
``getSequentialModel()`` exposes the field when enabled. The rising edge of
each expression is an independent sampling event, alongside the rising edge
of ``clocked_on``. On any of these events, an active clear selects zero, an
active preset selects one and two active controls select ``clear_preset_value``.
With both inactive, the state samples ``next_state``. With no event it retains
its value. In particular, releasing the dominant control while the other
control is already active leaves the state unchanged until another sampling
event. Formal consumers must evaluate each edge independently. Static timing
analysis reports these sampled set/reset flops as unsupported.

``binary_edges=True`` requires a known zero-to-one transition on each sampling
expression, including the clock. An unknown previous level followed by a known
active level leaves the state unchanged. This mode is used for VHDL ``bit``
edge guards. SystemVerilog uses Verilog edge semantics. The flag is also
available on ``setSequentialModel`` and parameterized model dictionaries, and
``getSequentialModel()`` exposes it when enabled.

NajaIF reconstructs the canonical NLDB0 model, timing arcs and terminal roles
on load. Custom modeling decorations follow the serialization limits below.

Defining sequential primitives
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Sequential primitives should declare both their timing arcs and the role of
each bit term:

.. code-block:: python

   from najaeda import naja

   dff = naja.SNLDesign.createPrimitive(primitives, "DFFRN")
   clk = naja.SNLScalarTerm.create(
       dff, naja.SNLTerm.Direction.Input, "CLK")
   data = naja.SNLScalarTerm.create(
       dff, naja.SNLTerm.Direction.Input, "D")
   reset_n = naja.SNLScalarTerm.create(
       dff, naja.SNLTerm.Direction.Input, "RESET_N")
   output = naja.SNLScalarTerm.create(
       dff, naja.SNLTerm.Direction.Output, "Q")

   naja.SNLDesign.addInputsToClockArcs([data, reset_n], clk)
   naja.SNLDesign.addClockToOutputsArcs(clk, output)
   clk.setRole(naja.SNLTermRole.Clock)
   data.setRole(naja.SNLTermRole.DataInput)
   reset_n.setRole(
       naja.SNLTermRole.AsyncReset, naja.SNLActiveLevel.Low)
   output.setRole(naja.SNLTermRole.DataOutput)

:class:`SNLActiveLevel <najaeda.naja.SNLActiveLevel>` applies to asynchronous and synchronous reset/set roles.
The role and active level are inherited by instance terms.  Use
:meth:`getClockTerms() <najaeda.naja.SNLDesign.getClockTerms>`, the other role-based design iterators, and the
``is_*`` term predicates to inspect the resulting model.

Parameter-dependent term roles
------------------------------

For vendor primitives whose pin meaning changes with instance parameters,
use :meth:`SNLDesign.setRolesFromParameters(parameters, roles) <najaeda.naja.SNLDesign.setRolesFromParameters>`. Each entry has
an ordered unsigned integer ``values`` list and a ``roles`` dictionary
mapping scalar terms or bus bits to ``(SNLTermRole, SNLActiveLevel)`` or
``None``. ``None`` explicitly removes the role, resolving to
:class:`SNLTermRole.Other <najaeda.naja.SNLTermRole>` and :class:`SNLActiveLevel.NA <najaeda.naja.SNLActiveLevel>` even if the static term has
a control role. Omitted terms retain their static role.

.. code-block:: python

   from itertools import product

   names = ["reset_present", "reset_synchronous", "reset_sets_value", "enable_present"]
   for name in names:
       naja.SNLParameter.createBinary(cell, name, 1, 0)
   reset = cell.getScalarTerm("R")
   load = cell.getScalarTerm("L")
   role, level = naja.SNLTermRole, naja.SNLActiveLevel
   entries = []
   for init, sync, typ, use_load in product((0, 1), repeat=4):
       reset_role = ((role.SyncSet if typ else role.SyncReset) if sync
                     else (role.AsyncSet if typ else role.AsyncReset))
       entries.append({
           "values": [init, sync, typ, use_load],
           "roles": {
               reset: (reset_role, level.High) if init else None,
               load: (role.Enable, level.NA) if use_load else None,
           },
       })
   cell.setRolesFromParameters(names, entries)

Selectors must be distinct names of Binary, Boolean, or Decimal parameters
on a primitive design. Instance overrides take precedence over defaults;
numeric HDL literals are resolved using the same parser as parameterized
sequential models. Missing required values, invalid literals, and unmatched
configurations raise ``RuntimeError`` on instance queries. Duplicate keys,
foreign terms, invalid enums, and malformed declarations are rejected without
replacing the existing table. Calling the setter again replaces the table.
:meth:`hasRolesFromParameters() <najaeda.naja.SNLDesign.hasRolesFromParameters>` reports whether a table is present.

:meth:`SNLInstTerm.getRole() <najaeda.naja.SNLInstTerm.getRole>`, :meth:`getResetActiveLevel() <najaeda.naja.SNLInstTerm.getResetActiveLevel>`, and all ``is_*`` role
predicates resolve the current instance parameters on every query.
:meth:`SNLOccurrence.getRole() <najaeda.naja.SNLOccurrence.getRole>` and :meth:`getResetActiveLevel() <najaeda.naja.SNLOccurrence.getResetActiveLevel>` do the same when
the occurrence references an instance term; bit-term occurrences report
static roles, and non-term occurrences report ``Other`` / ``NA``.
:meth:`SNLBitTerm.getRole() <najaeda.naja.SNLBitTerm.getRole>` and design role iterators still report static roles.
Without a table, existing static-role behavior is preserved.

Declare tables through the raw API even when traversing with the high-level
API: :meth:`najaeda.netlist.Term.get_role() <najaeda.netlist.Term.get_role>`, :meth:`get_reset_active_level() <najaeda.netlist.Term.get_reset_active_level>`, and
:meth:`is_clock() <najaeda.netlist.Term.is_clock>`, :meth:`is_reset() <najaeda.netlist.Term.is_reset>`, :meth:`is_enable() <najaeda.netlist.Term.is_enable>`, and the other role predicates
use the resolved instance term. There is no high-level declaration wrapper.
These tables are independent of sequential models; setting a sequential
model does not infer or replace roles. Like existing primitive modeling
metadata, custom role tables are runtime declarations; reattach them when
reconstructing primitive models after loading a snapshot.

The native equivalent is
``SNLDesignModeling::setRolesFromParameters(design, names, table)`` using
``TermRoleTable`` (numeric key vectors mapping to ``TermRoles``). An empty
``TermRole{}`` expresses Python's ``None``. Query through the
``SNLDesignModeling`` instance-term overloads.

Parameterized combinational timing selects one design parameter and records
an arc set for each value.  Two-argument :meth:`addCombinatorialArcs <najaeda.naja.SNLDesign.addCombinatorialArcs>` calls record
the default value's arcs; the three-argument form takes the parameter value
first:

.. code-block:: python

   naja.SNLParameter.createString(cell, "MODE", "NORMAL")
   cell.setTimingModelParameter("MODE", "NORMAL")
   naja.SNLDesign.addCombinatorialArcs(input_a, output_a)
   naja.SNLDesign.addCombinatorialArcs(
       "CROSS", input_a, output_b)

The built-in primitive libraries loaded by :func:`najaeda.netlist.load_primitives`
use the same API, so
Python-defined primitives expose the same arc, role, and active-level
metadata as primitives constructed by the C++ DB0 and Liberty paths.

For primitives such as FPGA lookup tables whose function is held in an
instance parameter, use :meth:`setTruthTableFromParameter(output, inputs,
parameter, bit_offset=0) <najaeda.naja.SNLDesign.setTruthTableFromParameter>`. The input list must follow design order and may
contain up to six terms. Naja resolves the instance override on first use and
caches the resulting truth table for that instance.

Liberty loading preserves every distinct sequential dependency declared by
setup, hold, or edge timing groups.  Consequently,
:meth:`getInputRelatedClocks() <najaeda.naja.SNLDesign.getInputRelatedClocks>` and :meth:`getOutputRelatedClocks() <najaeda.naja.SNLDesign.getOutputRelatedClocks>` can return more
than one clock for a term; repeated groups for the same term and clock are
deduplicated.  The generic timing-arc model does not retain Liberty ``when``
expressions, so conditionally enabled arcs are exposed conservatively as
unconditional dependencies.  The generic ``MemoryInterface`` remains a
single-clock abstraction: per-port clocks on a fully modeled multi-clock
memory are not represented by that interface.

Parameter-dependent sequential models
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Use :meth:`SNLDesign.setSequentialModelFromParameters(parameters, models) <najaeda.naja.SNLDesign.setSequentialModelFromParameters>` when
instance parameters select sequential behavior. ``parameters`` is an ordered
list of numeric parameter names declared on the primitive. ``models`` is a
list of dictionaries with ``values`` (unsigned integers in the same order),
``clocked_on``, ``states``, ``outputs``, and optional ``kind``. The latter four
fields use the same syntax as :meth:`setSequentialModel <najaeda.naja.SNLDesign.setSequentialModel>`. Duplicate keys, invalid
expressions, foreign terms, and undeclared/string parameters are rejected.
A declaration replaces the previous static model or table atomically after
validation. A partial table is allowed; an unmatched instance is an error.

This table design reuses ordinary Boolean expression trees and supports both
clock polarities and optional asynchronous controls without callbacks or a new
expression language. C++ callers use
``SNLDesignModeling::setSequentialModelFromParameters(design, names, table)``;
``SequentialModelTable`` maps ``std::vector<uint64_t>`` keys to
``SequentialModel`` values. :meth:`hasSequentialModel(design) <najaeda.naja.SNLDesign.hasSequentialModel>` includes tables;
:meth:`hasSequentialModelFromParameters(design) <najaeda.naja.SNLDesign.hasSequentialModelFromParameters>` (Python
:meth:`design.hasSequentialModelFromParameters() <najaeda.naja.SNLDesign.hasSequentialModelFromParameters>`) distinguishes them. Resolve with
``SNLDesignModeling::getSequentialModel(instance)`` or Python
:meth:`instance.getSequentialModel() <najaeda.naja.SNLInstance.getSequentialModel>`. The C++ instance getter returns the exact
stored static model when no table is present. The design getter raises for a
table, preventing accidental use of a single model for every instance.

An instance override takes precedence over its parameter's default. A required
parameter without an override, unknown bits, malformed/overflowing unsigned
values, and an unmatched key raise ``NLException`` (Python ``RuntimeError``).
Diagnostics identify the primitive and instance, selector name and raw value,
whether the value came from an override or default, and available keys for an
unmatched selection. Declaration errors identify the model key, field, state,
output, node or operand index, expected counts/ranges, and conflicting term
ownership. Python parsing errors also include the supplied model entry and
field location while retaining the underlying parser error.
Numeric values accept decimal and Verilog based literals such as ``1'b1``;
unbased ``'0``/``'1`` denote zero/one. The selected table entry is cached per
instance under a mutex. Creating, changing, or destroying an override,
changing the instance model, destroying the instance, and redeclaring the
sequential model invalidate the selection. References remain valid until the
primitive's model is replaced or destroyed; finish declarations before parallel
read access and do not mutate the netlist concurrently with readers.

Python design and instance getters return fresh dictionaries with ``kind``,
``clocked_on``, ``states``, and ``outputs``. Expressions are trees: Boolean
constants, ``("term", SNLBitTerm)``, ``("state", index)``,
``("not", expression)``, or ``("and" | "or" | "xor", left, right)``.
State dictionaries contain ``next_state``, optional ``clear``/``preset``
(``None`` when absent), and ``clear_preset_value``. Outputs are
``(SNLBitTerm, expression)`` tuples. Term leaves refer to the primitive's
terms; use :meth:`instance.getInstTerm(term) <najaeda.naja.SNLInstance.getInstTerm>` for connections. State indices refer
to the returned state list. These getters expose parsed trees rather than the
original declaration strings. This feature belongs in the raw API for primitive
library authors; general instance traversal uses :mod:`najaeda.netlist <najaeda.netlist>`.

The following generic flip-flop example supports both clock edges, optional
load enable, and synchronous or asynchronous reset/set. ``FALLING_EDGE=0``
selects rising edges; ``USE_RESET`` and ``USE_ENABLE`` enable R and L;
``SYNC_RESET=0`` selects asynchronous reset; ``RESET_VALUE`` selects zero or
one. R is active high, and reset/set takes priority over load enable.

.. code-block:: python

   from itertools import product
   from najaeda import naja

   def create_parameterized_dff(primitives):
       ff = naja.SNLDesign.createPrimitive(primitives, "PARAM_DFF")
       pins = {}
       for name in ("I", "CK", "L", "R", "O"):
           direction = (naja.SNLTerm.Direction.Output if name == "O"
                        else naja.SNLTerm.Direction.Input)
           pins[name] = naja.SNLScalarTerm.create(ff, direction, name)
       names = ["FALLING_EDGE", "USE_RESET", "USE_ENABLE", "SYNC_RESET", "RESET_VALUE"]
       for name in names:
           naja.SNLParameter.createBinary(ff, name, 1, 0)
       models = []
       for edge, init, load, sync, typ in product((0, 1), repeat=5):
           next_state = "(L & I) | (!L & IQ)" if load else "I"
           state = {"name": "IQ"}
           if init:
               if sync:
                   next_state = (f"R | (!R & ({next_state}))" if typ
                                 else f"!R & ({next_state})")
               else:
                   state["preset" if typ else "clear"] = "R"
           state["next_state"] = next_state
           models.append({
               "values": [edge, init, load, sync, typ],
               "clocked_on": "!CK" if edge else "CK",
               "states": [state], "outputs": [(pins["O"], "IQ")],
           })
       ff.setSequentialModelFromParameters(names, models)
       ff.addClockToOutputsArcs(pins["CK"], [pins["O"]])
       ff.addInputsToClockArcs([pins[n] for n in ("I", "L", "R")], pins["CK"])
       return ff

Timing arcs describe conservative structural/timing relationships across all
configurations; they do not assert that every related pin updates every
instance. CK→O remains present so consumers can identify state outputs.
I/L/R→CK remains present even when an instance ignores L or R. Consumers must
use the resolved model's reachable expression term leaves to determine update
pins: an arc-only L (USE_ENABLE=0) or R (USE_RESET=0) is unused, not an unsupported update
pin. Include asynchronous clear/preset leaves in this analysis. Arc and term-role
queries remain primitive metadata; they do not change reset mode per instance.

As with static sequential models, these decorations are currently private
in-memory properties and are not serialized by NajaIF; reattach primitive
models after loading snapshots. Cloning a containing design retains its shared
primitive and parameter overrides, so its instances resolve the same models.
Primitive design cloning itself remains unsupported.

Raw module reference
--------------------

The compiled extension exposes the following public objects in the current
binding. Use this grouped index to find the detailed reference entries.
The C++ SNL API remains the semantic source of truth.

:exc:`NajaCancelled <najaeda.naja.NajaCancelled>`
    ``RuntimeError`` subclass raised when a loader progress callback returns ``False``; see :doc:`loading`.

:class:`~najaeda.naja.SNLParameter`
    * :meth:`createDecimal <najaeda.naja.SNLParameter.createDecimal>`,
      :meth:`createBinary <najaeda.naja.SNLParameter.createBinary>`,
      :meth:`createBoolean <najaeda.naja.SNLParameter.createBoolean>`,
      :meth:`createString <najaeda.naja.SNLParameter.createString>`,
      :meth:`hasDefaultValue <najaeda.naja.SNLParameter.hasDefaultValue>`.

    * :meth:`getValue <najaeda.naja.SNLParameter.getValue>`,
      :meth:`getName <najaeda.naja.SNLParameter.getName>`,
      :meth:`getDesign <najaeda.naja.SNLParameter.getDesign>`,
      :meth:`destroy <najaeda.naja.SNLParameter.destroy>`.

    The factory methods accept an optional default value.

:class:`~najaeda.naja.NLClock`
    * :meth:`createPrimary <najaeda.naja.NLClock.createPrimary>`,
      :meth:`createGenerated <najaeda.naja.NLClock.createGenerated>`,
      :meth:`getName <najaeda.naja.NLClock.getName>`,
      :meth:`getKind <najaeda.naja.NLClock.getKind>`,
      :meth:`getDesign <najaeda.naja.NLClock.getDesign>`.

    * :meth:`getPeriod <najaeda.naja.NLClock.getPeriod>`,
      :meth:`getFrequency <najaeda.naja.NLClock.getFrequency>`,
      :meth:`getTimeUnit <najaeda.naja.NLClock.getTimeUnit>`,
      :meth:`getRiseAt <najaeda.naja.NLClock.getRiseAt>`,
      :meth:`getFallAt <najaeda.naja.NLClock.getFallAt>`.

    * :meth:`setWaveform (primary only) <najaeda.naja.NLClock.setWaveform>`,
      :meth:`getSources <najaeda.naja.NLClock.getSources>`,
      :meth:`getMaster <najaeda.naja.NLClock.getMaster>`,
      :meth:`getMasterSource <najaeda.naja.NLClock.getMasterSource>`,
      :meth:`getDivideBy <najaeda.naja.NLClock.getDivideBy>`.

    * :meth:`getMultiplyBy <najaeda.naja.NLClock.getMultiplyBy>`,
      :meth:`isInverted <najaeda.naja.NLClock.isInverted>`,
      :meth:`getRootClock <najaeda.naja.NLClock.getRootClock>`,
      :meth:`isSynchronousWith <najaeda.naja.NLClock.isSynchronousWith>`,
      :meth:`destroy <najaeda.naja.NLClock.destroy>`.

:class:`NLReset <najaeda.naja.NLReset>`
    * :meth:`create() <najaeda.naja.NLReset.create>`,
      :meth:`getName() <najaeda.naja.NLReset.getName>`,
      :meth:`getDesign() <najaeda.naja.NLReset.getDesign>`,
      :meth:`getSources() <najaeda.naja.NLReset.getSources>`,
      :meth:`getActiveLevel() <najaeda.naja.NLReset.getActiveLevel>`.

    * :meth:`getInactiveValue() <najaeda.naja.NLReset.getInactiveValue>`,
      :meth:`getAssertion() <najaeda.naja.NLReset.getAssertion>`,
      :meth:`getDeassertion() <najaeda.naja.NLReset.getDeassertion>`,
      :meth:`destroy() <najaeda.naja.NLReset.destroy>`.

:class:`SNLResetDomain <najaeda.naja.SNLResetDomain>`
    * :meth:`getNLReset() <najaeda.naja.SNLResetDomain.getNLReset>`,
      :meth:`getSources() <najaeda.naja.SNLResetDomain.getSources>`.

:class:`SNLDesign <najaeda.naja.SNLDesign>` timing analysis
    * :meth:`analyzeTiming() <najaeda.naja.SNLDesign.analyzeTiming>`,
      :meth:`getResets() <najaeda.naja.SNLDesign.getResets>`,
      :meth:`getResetDomains() <najaeda.naja.SNLDesign.getResetDomains>`,
      :meth:`getClockDomains() <najaeda.naja.SNLDesign.getClockDomains>`,
      :meth:`getEndpoints() <najaeda.naja.SNLDesign.getEndpoints>`.

    * :meth:`getTimingCoverageReport() <najaeda.naja.SNLDesign.getTimingCoverageReport>`,
      :meth:`getTimingCoverageCounts() <najaeda.naja.SNLDesign.getTimingCoverageCounts>`,
      :meth:`getTimingDiagnostics() <najaeda.naja.SNLDesign.getTimingDiagnostics>`.

:class:`SNLOccurrence <najaeda.naja.SNLOccurrence>` timing queries
    * :meth:`getLaunchClocks() <najaeda.naja.SNLOccurrence.getLaunchClocks>`,
      :meth:`getCaptureClocks() <najaeda.naja.SNLOccurrence.getCaptureClocks>`,
      :meth:`getClocks() <najaeda.naja.SNLOccurrence.getClocks>`,
      :meth:`getResets() <najaeda.naja.SNLOccurrence.getResets>`,
      :meth:`getFaninStartpoints() <najaeda.naja.SNLOccurrence.getFaninStartpoints>`.

    * :meth:`getFanoutEndpoints() <najaeda.naja.SNLOccurrence.getFanoutEndpoints>`.

:class:`SNLClockDomain <najaeda.naja.SNLClockDomain>`, :exc:`SNLTimingCycleError <najaeda.naja.SNLTimingCycleError>`
    * Domain: :meth:`getNLClock() <najaeda.naja.SNLClockDomain.getNLClock>`,
      :meth:`getSources() <najaeda.naja.SNLClockDomain.getSources>`.

    Cycle errors expose ``occurrence``, ``description`` and ``role``.

:class:`~najaeda.naja.NLUniverse`
    * :meth:`getContentHash <najaeda.naja.NLUniverse.getContentHash>`,
      :meth:`create <najaeda.naja.NLUniverse.create>`,
      :meth:`destroy <najaeda.naja.NLUniverse.destroy>`,
      :meth:`get <najaeda.naja.NLUniverse.get>`,
      :meth:`getDB <najaeda.naja.NLUniverse.getDB>`.

    * :meth:`getTopDB <najaeda.naja.NLUniverse.getTopDB>`,
      :meth:`setTopDB <najaeda.naja.NLUniverse.setTopDB>`,
      :meth:`getTopDesign <najaeda.naja.NLUniverse.getTopDesign>`,
      :meth:`setTopDesign <najaeda.naja.NLUniverse.setTopDesign>`,
      :meth:`getUserDBs <najaeda.naja.NLUniverse.getUserDBs>`.

    * :meth:`getSNLDesign <najaeda.naja.NLUniverse.getSNLDesign>`,
      :meth:`getObject <najaeda.naja.NLUniverse.getObject>`,
      :meth:`applyDLE <najaeda.naja.NLUniverse.applyDLE>`,
      :meth:`applyConstantPropagation <najaeda.naja.NLUniverse.applyConstantPropagation>`,
      :meth:`getMaxFanout <najaeda.naja.NLUniverse.getMaxFanout>`.

    * :meth:`getMaxLogicLevel <najaeda.naja.NLUniverse.getMaxLogicLevel>`.

:class:`~najaeda.naja.NLDB`
    * :meth:`getLibraryCaseInsensitive <najaeda.naja.NLDB.getLibraryCaseInsensitive>`: unique ASCII case-insensitive name lookup.

    * :meth:`getContentHash <najaeda.naja.NLDB.getContentHash>`,
      :meth:`create <najaeda.naja.NLDB.create>`,
      :meth:`destroy <najaeda.naja.NLDB.destroy>`,
      :meth:`getID <najaeda.naja.NLDB.getID>`,
      :meth:`getNLID <najaeda.naja.NLDB.getNLID>`.

    * :meth:`isTopDB <najaeda.naja.NLDB.isTopDB>`,
      :meth:`getLibraries <najaeda.naja.NLDB.getLibraries>`,
      :meth:`getLibrary <najaeda.naja.NLDB.getLibrary>`,
      :meth:`getGlobalLibraries <najaeda.naja.NLDB.getGlobalLibraries>`,
      :meth:`getPrimitiveLibraries <najaeda.naja.NLDB.getPrimitiveLibraries>`.

    * :meth:`getTopDesign <najaeda.naja.NLDB.getTopDesign>`,
      :meth:`loadGateLevelVerilog <najaeda.naja.NLDB.loadGateLevelVerilog>`,
      :meth:`loadSystemVerilog <najaeda.naja.NLDB.loadSystemVerilog>`,
      :meth:`loadVHDL <najaeda.naja.NLDB.loadVHDL>`,
      :meth:`loadLibertyPrimitives <najaeda.naja.NLDB.loadLibertyPrimitives>`.

    * :meth:`loadNajaIF <najaeda.naja.NLDB.loadNajaIF>`,
      :meth:`dumpNajaIF <najaeda.naja.NLDB.dumpNajaIF>`,
      :meth:`dumpGateLevelVerilog <najaeda.naja.NLDB.dumpGateLevelVerilog>`,
      :meth:`getClocks <najaeda.naja.NLDB.getClocks>`,
      :meth:`getResets <najaeda.naja.NLDB.getResets>`.

:class:`~najaeda.naja.NLLibrary`
    * :meth:`getSNLDesignCaseInsensitive <najaeda.naja.NLLibrary.getSNLDesignCaseInsensitive>`: unique ASCII case-insensitive name lookup.

    * :meth:`getContentHash <najaeda.naja.NLLibrary.getContentHash>`,
      :meth:`create <najaeda.naja.NLLibrary.create>`,
      :meth:`createPrimitives <najaeda.naja.NLLibrary.createPrimitives>`,
      :meth:`getDB <najaeda.naja.NLLibrary.getDB>`,
      :meth:`getID <najaeda.naja.NLLibrary.getID>`.

    * :meth:`getNLID <najaeda.naja.NLLibrary.getNLID>`,
      :meth:`getName <najaeda.naja.NLLibrary.getName>`,
      :meth:`setName <najaeda.naja.NLLibrary.setName>`,
      :meth:`isStandard <najaeda.naja.NLLibrary.isStandard>`,
      :meth:`isPrimitives <najaeda.naja.NLLibrary.isPrimitives>`.

    * :meth:`getSNLDesign <najaeda.naja.NLLibrary.getSNLDesign>`,
      :meth:`getSNLDesigns <najaeda.naja.NLLibrary.getSNLDesigns>`,
      :meth:`getLibrary <najaeda.naja.NLLibrary.getLibrary>`,
      :meth:`getLibraries <najaeda.naja.NLLibrary.getLibraries>`.

:class:`~najaeda.naja.SNLDesign`
    * ``isScalarGate()``, ``isWordBitwiseGate()``, ``getWordBitwiseGateType()``,
      ``getWordBitwiseGateSignature()``, ``getWordBitwiseGateOperand(index)``,
      ``getWordBitwiseGateOutput()``; created by ``naja.getOrCreateWordBitwiseGate``.

    * :meth:`getTermCaseInsensitive <najaeda.naja.SNLDesign.getTermCaseInsensitive>`: unique ASCII case-insensitive name lookup.

    * :meth:`getContentHash <najaeda.naja.SNLDesign.getContentHash>`,
      :meth:`create <najaeda.naja.SNLDesign.create>`,
      :meth:`createPrimitive <najaeda.naja.SNLDesign.createPrimitive>`,
      :meth:`clone <najaeda.naja.SNLDesign.clone>`,
      :meth:`destroy <najaeda.naja.SNLDesign.destroy>`.

    * :meth:`getName <najaeda.naja.SNLDesign.getName>`,
      :meth:`setName <najaeda.naja.SNLDesign.setName>`,
      :meth:`getDB <najaeda.naja.SNLDesign.getDB>`,
      :meth:`getLibrary <najaeda.naja.SNLDesign.getLibrary>`,
      :meth:`getID <najaeda.naja.SNLDesign.getID>`.

    * :meth:`isPrimitive <najaeda.naja.SNLDesign.isPrimitive>`,
      :meth:`isBlackBox <najaeda.naja.SNLDesign.isBlackBox>`,
      :meth:`isUserBlackBox <najaeda.naja.SNLDesign.isUserBlackBox>`,
      :meth:`isAutoBlackBox <najaeda.naja.SNLDesign.isAutoBlackBox>`,
      :meth:`isLeaf <najaeda.naja.SNLDesign.isLeaf>`.

    * :meth:`getNLID <najaeda.naja.SNLDesign.getNLID>`,
      :meth:`getRevisionCount <najaeda.naja.SNLDesign.getRevisionCount>`,
      :meth:`getTerms <najaeda.naja.SNLDesign.getTerms>`,
      :meth:`getTerm <najaeda.naja.SNLDesign.getTerm>`,
      :meth:`getTermByID <najaeda.naja.SNLDesign.getTermByID>`.

    * :meth:`getScalarTerms <najaeda.naja.SNLDesign.getScalarTerms>`,
      :meth:`getBusTerms <najaeda.naja.SNLDesign.getBusTerms>`,
      :meth:`getBundleTerms <najaeda.naja.SNLDesign.getBundleTerms>`,
      :meth:`getNets <najaeda.naja.SNLDesign.getNets>`,
      :meth:`getNet <najaeda.naja.SNLDesign.getNet>`.

    * :meth:`getNetByID <najaeda.naja.SNLDesign.getNetByID>`,
      :meth:`getScalarNets <najaeda.naja.SNLDesign.getScalarNets>`,
      :meth:`getBusNets <najaeda.naja.SNLDesign.getBusNets>`,
      :meth:`getInstances <najaeda.naja.SNLDesign.getInstances>`,
      :meth:`getInstance <najaeda.naja.SNLDesign.getInstance>`.

    * :meth:`getInstanceByID <najaeda.naja.SNLDesign.getInstanceByID>`,
      :meth:`getInstanceByIDList <najaeda.naja.SNLDesign.getInstanceByIDList>`,
      :meth:`getParameters <najaeda.naja.SNLDesign.getParameters>`,
      :meth:`getParameter <najaeda.naja.SNLDesign.getParameter>`,
      :meth:`addCombinatorialArcs <najaeda.naja.SNLDesign.addCombinatorialArcs>`.

    * :meth:`addInputsToClockArcs <najaeda.naja.SNLDesign.addInputsToClockArcs>`,
      :meth:`addClockToOutputsArcs <najaeda.naja.SNLDesign.addClockToOutputsArcs>`,
      :meth:`setTimingModelParameter <najaeda.naja.SNLDesign.setTimingModelParameter>`,
      :meth:`getCombinatorialInputs <najaeda.naja.SNLDesign.getCombinatorialInputs>`,
      :meth:`getCombinatorialOutputs <najaeda.naja.SNLDesign.getCombinatorialOutputs>`.

    * :meth:`getClockRelatedInputs <najaeda.naja.SNLDesign.getClockRelatedInputs>`,
      :meth:`getClockRelatedOutputs <najaeda.naja.SNLDesign.getClockRelatedOutputs>`,
      :meth:`getInputRelatedClocks <najaeda.naja.SNLDesign.getInputRelatedClocks>`,
      :meth:`getOutputRelatedClocks <najaeda.naja.SNLDesign.getOutputRelatedClocks>`,
      :meth:`getClockTerms <najaeda.naja.SNLDesign.getClockTerms>`.

    * :meth:`getAsyncResetTerms <najaeda.naja.SNLDesign.getAsyncResetTerms>`,
      :meth:`getAsyncSetTerms <najaeda.naja.SNLDesign.getAsyncSetTerms>`,
      :meth:`getSyncResetTerms <najaeda.naja.SNLDesign.getSyncResetTerms>`,
      :meth:`getSyncSetTerms <najaeda.naja.SNLDesign.getSyncSetTerms>`,
      :meth:`getDataInputTerms <najaeda.naja.SNLDesign.getDataInputTerms>`.

    * :meth:`getOutputTerms <najaeda.naja.SNLDesign.getOutputTerms>`,
      :meth:`setTruthTable <najaeda.naja.SNLDesign.setTruthTable>`,
      :meth:`SNLBitTerm.getFunction <najaeda.naja.SNLBitTerm.getFunction>`,
      :meth:`SNLBitTerm.setFunction <najaeda.naja.SNLBitTerm.setFunction>`,
      :meth:`setSequentialModel <najaeda.naja.SNLDesign.setSequentialModel>`,
      :meth:`setSequentialModelFromParameters <najaeda.naja.SNLDesign.setSequentialModelFromParameters>`,
      :meth:`setRolesFromParameters <najaeda.naja.SNLDesign.setRolesFromParameters>`.

    * :meth:`hasRolesFromParameters <najaeda.naja.SNLDesign.hasRolesFromParameters>`,
      :meth:`hasSequentialModel <najaeda.naja.SNLDesign.hasSequentialModel>`,
      :meth:`hasSequentialModelFromParameters <najaeda.naja.SNLDesign.hasSequentialModelFromParameters>`,
      :meth:`getSequentialModel <najaeda.naja.SNLDesign.getSequentialModel>`,
      :meth:`hasMemoryInterface <najaeda.naja.SNLDesign.hasMemoryInterface>`.

    * :meth:`getMemoryInterface <najaeda.naja.SNLDesign.getMemoryInterface>`,
      :meth:`setTruthTableFromParameter <najaeda.naja.SNLDesign.setTruthTableFromParameter>`,
      :meth:`setTruthTables <najaeda.naja.SNLDesign.setTruthTables>`,
      :meth:`getTruthTable <najaeda.naja.SNLDesign.getTruthTable>`,
      :meth:`getTruthTableByOutputID <najaeda.naja.SNLDesign.getTruthTableByOutputID>`.

    * :meth:`isConst0 <najaeda.naja.SNLDesign.isConst0>`,
      :meth:`isConst1 <najaeda.naja.SNLDesign.isConst1>`,
      :meth:`isConst <najaeda.naja.SNLDesign.isConst>`,
      :meth:`isBuf <najaeda.naja.SNLDesign.isBuf>`,
      :meth:`isInv <najaeda.naja.SNLDesign.isInv>`.

    * :meth:`getAdderCell <najaeda.naja.SNLDesign.getAdderCell>`,
      :meth:`getMuxInputs <najaeda.naja.SNLDesign.getMuxInputs>`,
      :meth:`getInvertedInputGate <najaeda.naja.SNLDesign.getInvertedInputGate>`,
      :meth:`getGatePolarity <najaeda.naja.SNLDesign.getGatePolarity>`,
      :meth:`isAnd <najaeda.naja.SNLDesign.isAnd>`,
      :meth:`isNand <najaeda.naja.SNLDesign.isNand>`,
      :meth:`isOr <najaeda.naja.SNLDesign.isOr>`,
      :meth:`isNor <najaeda.naja.SNLDesign.isNor>`.

    * :meth:`isXor <najaeda.naja.SNLDesign.isXor>`,
      :meth:`isXnor <najaeda.naja.SNLDesign.isXnor>`,
      :meth:`isMux <najaeda.naja.SNLDesign.isMux>`,
      :meth:`isAddSub <najaeda.naja.SNLDesign.isAddSub>`,
      :meth:`isSubtract <najaeda.naja.SNLDesign.isSubtract>`.

    * :meth:`isCompare <najaeda.naja.SNLDesign.isCompare>`,
      :meth:`isEquality <najaeda.naja.SNLDesign.isEquality>`,
      :meth:`isSignedCompare <najaeda.naja.SNLDesign.isSignedCompare>`.

    * :meth:`isMultiply <najaeda.naja.SNLDesign.isMultiply>`,
      :meth:`isShift <najaeda.naja.SNLDesign.isShift>`,
      :meth:`isDivMod <najaeda.naja.SNLDesign.isDivMod>`,
      :meth:`isShiftRight <najaeda.naja.SNLDesign.isShiftRight>`,
      :meth:`isShiftArithmetic <najaeda.naja.SNLDesign.isShiftArithmetic>`.

    * :meth:`lowerArithmetic <najaeda.naja.SNLDesign.lowerArithmetic>`,
      :meth:`dumpGateLevelVerilog <najaeda.naja.SNLDesign.dumpGateLevelVerilog>`,
      :meth:`dumpFullDotFile <najaeda.naja.SNLDesign.dumpFullDotFile>`,
      :meth:`dumpContextDotFile <najaeda.naja.SNLDesign.dumpContextDotFile>`,
      :meth:`getClocks <najaeda.naja.SNLDesign.getClocks>`.

:class:`~najaeda.naja.SNLInstance`

    * :meth:`getContentHash <najaeda.naja.SNLInstance.getContentHash>`,
      :meth:`create <najaeda.naja.SNLInstance.create>`,
      :meth:`destroy <najaeda.naja.SNLInstance.destroy>`,
      :meth:`getName <najaeda.naja.SNLInstance.getName>`,
      :meth:`setName <najaeda.naja.SNLInstance.setName>`.

    * :meth:`getID <najaeda.naja.SNLInstance.getID>`,
      :meth:`getNLID <najaeda.naja.SNLInstance.getNLID>`,
      :meth:`getDesign <najaeda.naja.SNLInstance.getDesign>`,
      :meth:`getModel <najaeda.naja.SNLInstance.getModel>`,
      :meth:`getSequentialModel <najaeda.naja.SNLInstance.getSequentialModel>`.

    * :meth:`getMemoryInterface <najaeda.naja.SNLInstance.getMemoryInterface>`,
      :meth:`getInstTerm <najaeda.naja.SNLInstance.getInstTerm>`,
      :meth:`getInstTerms <najaeda.naja.SNLInstance.getInstTerms>`,
      :meth:`getInstParameter <najaeda.naja.SNLInstance.getInstParameter>`,
      :meth:`getInstParameters <najaeda.naja.SNLInstance.getInstParameters>`.

    * :meth:`getCombinatorialInputs <najaeda.naja.SNLInstance.getCombinatorialInputs>`,
      :meth:`getCombinatorialOutputs <najaeda.naja.SNLInstance.getCombinatorialOutputs>`,
      :meth:`getClockRelatedInputs <najaeda.naja.SNLInstance.getClockRelatedInputs>`,
      :meth:`getClockRelatedOutputs <najaeda.naja.SNLInstance.getClockRelatedOutputs>`,
      :meth:`getInputRelatedClocks <najaeda.naja.SNLInstance.getInputRelatedClocks>`.

    * :meth:`getOutputRelatedClocks <najaeda.naja.SNLInstance.getOutputRelatedClocks>`.

:class:`~najaeda.naja.SNLTerm` and term subclasses
    * :class:`Direction <najaeda.naja.SNLTerm.Direction>`,
      :meth:`getName <najaeda.naja.SNLTerm.getName>`,
      :meth:`setName <najaeda.naja.SNLTerm.setName>`,
      :meth:`getDirection <najaeda.naja.SNLTerm.getDirection>`,
      :meth:`getDesign <najaeda.naja.SNLTerm.getDesign>`.

    * :meth:`getNet <najaeda.naja.SNLTerm.getNet>`,
      :meth:`setNet <najaeda.naja.SNLTerm.setNet>`,
      :meth:`getBits <najaeda.naja.SNLTerm.getBits>`,
      :meth:`getWidth <najaeda.naja.SNLTerm.getWidth>`,
      :meth:`getNLID <najaeda.naja.SNLTerm.getNLID>`.

    * :meth:`getSourceLoc <najaeda.naja.SNLTerm.getSourceLoc>`,
      :meth:`hasSourceLoc <najaeda.naja.SNLTerm.hasSourceLoc>`,
      :meth:`setRole <najaeda.naja.SNLBitTerm.setRole>`,
      :meth:`getRole <najaeda.naja.SNLBitTerm.getRole>`,
      :meth:`getActiveLevel <najaeda.naja.SNLBitTerm.getActiveLevel>`,
      :meth:`getResetActiveLevel <najaeda.naja.SNLBitTerm.getResetActiveLevel>`.

    * :meth:`isInvertedInput <najaeda.naja.SNLBitTerm.isInvertedInput>`,
      :meth:`isMuxSelect <najaeda.naja.SNLBitTerm.isMuxSelect>`,
      :meth:`isClock <najaeda.naja.SNLBitTerm.isClock>`,
      :meth:`isAsyncReset <najaeda.naja.SNLBitTerm.isAsyncReset>`,
      :meth:`isAsyncSet <najaeda.naja.SNLBitTerm.isAsyncSet>`,
      :meth:`isSyncReset <najaeda.naja.SNLBitTerm.isSyncReset>`,
      :meth:`isSyncSet <najaeda.naja.SNLBitTerm.isSyncSet>`.

    * :meth:`isReset <najaeda.naja.SNLBitTerm.isReset>`,
      :meth:`isEnable <najaeda.naja.SNLBitTerm.isEnable>`,
      :meth:`isData <najaeda.naja.SNLBitTerm.isData>`,
      :meth:`isDataInput <najaeda.naja.SNLBitTerm.isDataInput>`,
      :meth:`isDataOutput <najaeda.naja.SNLBitTerm.isDataOutput>`.

    Role setters and predicates apply to bit terms.

:class:`~najaeda.naja.SNLNet` and net subclasses
    * :class:`Type <najaeda.naja.SNLNet.Type>`,
      :meth:`getID <najaeda.naja.SNLNet.getID>`,
      :meth:`getName <najaeda.naja.SNLNet.getName>`,
      :meth:`setName <najaeda.naja.SNLNet.setName>`,
      :meth:`getDesign <najaeda.naja.SNLNet.getDesign>`.

    * :meth:`getBits <najaeda.naja.SNLNet.getBits>`,
      :meth:`getWidth <najaeda.naja.SNLNet.getWidth>`,
      :meth:`getType <najaeda.naja.SNLBitNet.getType>`,
      :meth:`setType <najaeda.naja.SNLNet.setType>`,
      :meth:`getTypeAsString <najaeda.naja.SNLBitNet.getTypeAsString>`.

    * :meth:`isConstant <najaeda.naja.SNLNet.isConstant>`,
      :meth:`isConstant0 <najaeda.naja.SNLNet.isConstant0>`,
      :meth:`isConstant1 <najaeda.naja.SNLNet.isConstant1>`,
      :meth:`getComponents <najaeda.naja.SNLBitNet.getComponents>`,
      :meth:`getInstTerms <najaeda.naja.SNLBitNet.getInstTerms>`.

    * :meth:`getBitTerms <najaeda.naja.SNLBitNet.getBitTerms>`.

:class:`~najaeda.naja.SNLInstTerm`
    * :meth:`getInstance <najaeda.naja.SNLInstTerm.getInstance>`,
      :meth:`getBitTerm <najaeda.naja.SNLInstTerm.getBitTerm>`,
      :meth:`getNet <najaeda.naja.SNLInstTerm.getNet>`,
      :meth:`setNet <najaeda.naja.SNLInstTerm.setNet>`,
      :meth:`getDirection <najaeda.naja.SNLInstTerm.getDirection>`.

    * :meth:`getRole <najaeda.naja.SNLInstTerm.getRole>`,
      :meth:`getActiveLevel <najaeda.naja.SNLInstTerm.getActiveLevel>`,
      :meth:`getResetActiveLevel <najaeda.naja.SNLInstTerm.getResetActiveLevel>`,
      :meth:`isInvertedInput <najaeda.naja.SNLInstTerm.isInvertedInput>`,
      :meth:`isMuxSelect <najaeda.naja.SNLInstTerm.isMuxSelect>`,
      :meth:`isClock <najaeda.naja.SNLInstTerm.isClock>`,
      :meth:`isAsyncReset <najaeda.naja.SNLInstTerm.isAsyncReset>`,
      :meth:`isAsyncSet <najaeda.naja.SNLInstTerm.isAsyncSet>`.

    * :meth:`isSyncReset <najaeda.naja.SNLInstTerm.isSyncReset>`,
      :meth:`isSyncSet <najaeda.naja.SNLInstTerm.isSyncSet>`,
      :meth:`isReset <najaeda.naja.SNLInstTerm.isReset>`,
      :meth:`isEnable <najaeda.naja.SNLInstTerm.isEnable>`,
      :meth:`isData <najaeda.naja.SNLInstTerm.isData>`.

    * :meth:`isDataInput <najaeda.naja.SNLInstTerm.isDataInput>`,
      :meth:`isDataOutput <najaeda.naja.SNLInstTerm.isDataOutput>`.

:class:`~najaeda.naja.SNLTermRole`
    * :attr:`Clock <najaeda.naja.SNLTermRole.Clock>`,
      :attr:`DataInput <najaeda.naja.SNLTermRole.DataInput>`,
      :attr:`DataOutput <najaeda.naja.SNLTermRole.DataOutput>`,
      :attr:`AsyncReset <najaeda.naja.SNLTermRole.AsyncReset>`,
      :attr:`AsyncSet <najaeda.naja.SNLTermRole.AsyncSet>`.

    * :attr:`SyncReset <najaeda.naja.SNLTermRole.SyncReset>`,
      :attr:`SyncSet <najaeda.naja.SNLTermRole.SyncSet>`,
      :attr:`Enable <najaeda.naja.SNLTermRole.Enable>`,
      :attr:`ScanInput <najaeda.naja.SNLTermRole.ScanInput>`,
      :attr:`ScanEnable <najaeda.naja.SNLTermRole.ScanEnable>`.

    * :attr:`MemoryReadAddress <najaeda.naja.SNLTermRole.MemoryReadAddress>`,
      :attr:`MemoryReadData <najaeda.naja.SNLTermRole.MemoryReadData>`,
      :attr:`MemoryWriteAddress <najaeda.naja.SNLTermRole.MemoryWriteAddress>`,
      :attr:`MemoryWriteData <najaeda.naja.SNLTermRole.MemoryWriteData>`,
      :attr:`MemoryWriteEnable <najaeda.naja.SNLTermRole.MemoryWriteEnable>`.

    * :attr:`Other <najaeda.naja.SNLTermRole.Other>`.

:class:`~najaeda.naja.SNLActiveLevel`
    * :attr:`High <najaeda.naja.SNLActiveLevel.High>`,
      :attr:`Low <najaeda.naja.SNLActiveLevel.Low>`,
      :attr:`NA <najaeda.naja.SNLActiveLevel.NA>`.

:class:`~najaeda.naja.SNLPath`
    * :meth:`empty <najaeda.naja.SNLPath.empty>`,
      :meth:`size <najaeda.naja.SNLPath.size>`,
      :meth:`getInstances <najaeda.naja.SNLPath.getInstances>`,
      :meth:`getInstanceIDs <najaeda.naja.SNLPath.getInstanceIDs>`,
      :meth:`getHeadInstance <najaeda.naja.SNLPath.getHeadInstance>`.

    * :meth:`getTailInstance <najaeda.naja.SNLPath.getTailInstance>`,
      :meth:`getHeadPath <najaeda.naja.SNLPath.getHeadPath>`,
      :meth:`getTailPath <najaeda.naja.SNLPath.getTailPath>`,
      :meth:`getDesign <najaeda.naja.SNLPath.getDesign>`,
      :meth:`getModel <najaeda.naja.SNLPath.getModel>`.

:class:`~najaeda.naja.SNLOccurrence`
    * :meth:`getRole <najaeda.naja.SNLOccurrence.getRole>`,
      :meth:`getResetActiveLevel <najaeda.naja.SNLOccurrence.getResetActiveLevel>`,
      :meth:`isInstanceOccurrence <najaeda.naja.SNLOccurrence.isInstanceOccurrence>`,
      :meth:`getPath <najaeda.naja.SNLOccurrence.getPath>`,
      :meth:`getInstance <najaeda.naja.SNLOccurrence.getInstance>`.

    * :meth:`getInstTerm <najaeda.naja.SNLOccurrence.getInstTerm>`,
      :meth:`getNetComponent <najaeda.naja.SNLOccurrence.getNetComponent>`,
      :meth:`getObject <najaeda.naja.SNLOccurrence.getObject>`,
      :meth:`getDesign <najaeda.naja.SNLOccurrence.getDesign>`.

:class:`~najaeda.naja.SNLEquipotential`
    * :class:`EdgeKind <najaeda.naja.SNLEquipotential.EdgeKind>`,
      :meth:`getGraph <najaeda.naja.SNLEquipotential.getGraph>`,
      :class:`Mode <najaeda.naja.SNLEquipotential.Mode>`,
      :meth:`getTerms <najaeda.naja.SNLEquipotential.getTerms>`,
      :meth:`getInstTermOccurrences <najaeda.naja.SNLEquipotential.getInstTermOccurrences>`.

    * :meth:`isConst0 <najaeda.naja.SNLEquipotential.isConst0>`,
      :meth:`isConst1 <najaeda.naja.SNLEquipotential.isConst1>`,
      :meth:`dumpDotFile <najaeda.naja.SNLEquipotential.dumpDotFile>`.

:class:`~najaeda.naja.NLID`
    * :meth:`fromString <najaeda.naja.NLID.fromString>`,
      :meth:`toTuple <najaeda.naja.NLID.toTuple>`,
      :meth:`getType <najaeda.naja.NLID.getType>`,
      :meth:`getDBID <najaeda.naja.NLID.getDBID>`,
      :meth:`getLibraryID <najaeda.naja.NLID.getLibraryID>`.

    * :meth:`getDesignID <najaeda.naja.NLID.getDesignID>`,
      :meth:`getDesignObjectID <najaeda.naja.NLID.getDesignObjectID>`,
      :meth:`getInstanceID <najaeda.naja.NLID.getInstanceID>`,
      :meth:`getBit <najaeda.naja.NLID.getBit>`,
      :meth:`isDesign <najaeda.naja.NLID.isDesign>`.

    * :meth:`isInstance <najaeda.naja.NLID.isInstance>`,
      :meth:`isNet <najaeda.naja.NLID.isNet>`,
      :meth:`isTerm <najaeda.naja.NLID.isTerm>`.

:class:`~najaeda.naja.LogicCone`
    Traverses combinational dependencies per term, including combinational
    paths within cells that also have sequential timing. See :doc:`logicalcone`
    for term-occurrence node and frontier semantics. Internal and boundary
    nodes expose ``SNLInstTerm`` occurrences; obtain their owning instance using
    ``node[1].getInstTerm().getInstance()``. Node counts count encountered terms,
    including both ends of each crossed combinational arc and hierarchy pins.
    Connections retain adjacent pins, allowing reconstruction of each crossed
    pin path. Separate combinational and sequential pins on one cell retain
    their individual nodes and kinds.

    * :attr:`FanIn <najaeda.naja.LogicCone.FanIn>`,
      :attr:`FanOut <najaeda.naja.LogicCone.FanOut>`,
      :meth:`getDirection <najaeda.naja.LogicCone.getDirection>`,
      :meth:`getRoot <najaeda.naja.LogicCone.getRoot>`,
      :meth:`getNodes <najaeda.naja.LogicCone.getNodes>`.

    * :meth:`getLeaves <najaeda.naja.LogicCone.getLeaves>`,
      :meth:`getNodeCount <najaeda.naja.LogicCone.getNodeCount>`.

Module functions
    * Canonical word-level bitwise gates: ``getOrCreateWordBitwiseGate(type, nbOperands, width)``.

    * Canonical sampled storage: ``getOrCreateALDFF(width)`` and
      :func:`najaeda.naja.getOrCreateAsyncSetResetDFF`.
    * Build and snapshots: :func:`najaeda.naja.getVersion`,
      :func:`najaeda.naja.getGitHash`,
      :func:`najaeda.naja.snapshotManifest`,
      :func:`najaeda.naja.getContentHashVersion`,
      :func:`najaeda.naja.getContentHashAttributeNames`,
      :func:`najaeda.naja.getContentHashPropertyNames`.

    * Logging: :func:`najaeda.naja.setLogLevel`,
      :func:`najaeda.naja.addLogFile`,
      :func:`najaeda.naja.clearLogSinks`,
      :func:`najaeda.naja.add_log_callback`,
      :func:`najaeda.naja.remove_log_callback`,
      :func:`najaeda.naja.set_console_logging`,
      :func:`najaeda.naja.installLoggingHandler`,
      :func:`najaeda.naja.log`,
      :func:`najaeda.naja.logInfo`,
      :func:`najaeda.naja.logWarn`,
      :func:`najaeda.naja.logCritical`.

    * Source intent: :func:`najaeda.naja.intentDescribe`.

    See the source intent helpers listed above.

Detailed raw reference
----------------------

The following class and method references are generated from the compiled
extension. Building this documentation requires an importable extension from
the same checkout.

.. py:module:: najaeda.naja

Core database objects
~~~~~~~~~~~~~~~~~~~~~

.. autosummary::

   NLUniverse
   NLDB
   NLLibrary
   SNLDesign

.. autoclass:: najaeda.naja.NLUniverse
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.NLDB
   :members:
   :undoc-members:
   :inherited-members:

The former ``NLDB.loadVerilog``, ``NLDB.dumpVerilog`` and
``SNLDesign.dumpVerilog`` aliases have been removed. Use
:meth:`NLDB.loadGateLevelVerilog <najaeda.naja.NLDB.loadGateLevelVerilog>`, :meth:`NLDB.dumpGateLevelVerilog <najaeda.naja.NLDB.dumpGateLevelVerilog>` and
:meth:`SNLDesign.dumpGateLevelVerilog <najaeda.naja.SNLDesign.dumpGateLevelVerilog>`, respectively. See the migration table in
:doc:`loading`.

:meth:`NLDB.loadGateLevelVerilog <najaeda.naja.NLDB.loadGateLevelVerilog>` loads **gate-level (structural) Verilog netlists**; it does
not provide general behavioral Verilog RTL support. For Verilog or SystemVerilog
RTL, including ``.v`` files, use :meth:`NLDB.loadSystemVerilog <najaeda.naja.NLDB.loadSystemVerilog>` within its supported
RTL subset. The normal high-level equivalents are :func:`netlist.load_gate_level_verilog <najaeda.netlist.load_gate_level_verilog>` and
:func:`netlist.load_system_verilog <najaeda.netlist.load_system_verilog>`; see :doc:`loading`. :meth:`NLDB.dumpGateLevelVerilog <najaeda.naja.NLDB.dumpGateLevelVerilog>` and
:meth:`SNLDesign.dumpGateLevelVerilog <najaeda.naja.SNLDesign.dumpGateLevelVerilog>` export structural netlists rather than reconstructing
the original behavioral RTL.

Generated flop and memory read-register models omit initialization when the
initial value is entirely unknown. Explicit known and partially unknown initial
values are preserved. Unused memory control inputs receive neutral constants.
A missing required input on an NLDB0 primitive raises an error identifying the
instance and pin; connect those inputs before exporting. Unconnected outputs
and unused ports on user modules remain permitted.

:meth:`NLDB.loadSystemVerilog(..., preserve_assertions=False) <najaeda.naja.NLDB.loadSystemVerilog>` ignores concurrent
assertions during netlist construction by default and reports discarded
assertions with code ``ignored_concurrent_assertion``. Set
``preserve_assertions=True`` to capture module-level concurrent assertion source
text and referenced packed signals in NLDB0 property instances. The property
text replaces the former temporal graph; no assertion execution or proof is
performed. References that cannot be bound faithfully are diagnosed. The corresponding
high-level loader option is :attr:`netlist.SystemVerilogConfig.preserve_assertions <najaeda.netlist.SystemVerilogConfig.preserve_assertions>`;
this does not provide direct Python property construction. Immediate assertion
handling remains unchanged. See the loading guide for supported property forms.

:meth:`NLDB.loadSystemVerilog(..., frontend_options={"slang": ["--relax-enum-conversions"]}) <najaeda.naja.NLDB.loadSystemVerilog>`
passes backend-specific options through a frontend-neutral mapping. The high-level
counterpart is :attr:`netlist.SystemVerilogConfig.frontend_options <najaeda.netlist.SystemVerilogConfig.frontend_options>`. The default is
``None``; an empty dictionary or ``{"slang": []}`` adds no options. Currently only
the active frontend ``"slang"`` is accepted; unknown or inactive frontend names
raise an error rather than being silently ignored. Future adapters can define
their own option tokens in their own namespace.

For Slang each nonempty string is one ordered driver argument, without shell
parsing or quoting, and must contain no NUL bytes. Arguments follow typed options
and precede sources/filelists; Slang diagnoses unknown options and handles
repeated options. Use separate tokens for an option and its value, including
paths containing spaces. The example permits integral-to-enum conversions using
the enum base representation, including unnamed values. Other useful Slang
options are ``--allow-use-before-declare``, ``--timescale=1ns/1ps`` and
``--single-unit``. Strict frontend defaults remain in effect when no options are
supplied. These settings do not add unsupported Naja lowering capabilities.
Experts can pass them directly without creating a command file solely for
additional frontend settings. Common loader settings retain their typed APIs;
see :doc:`loading` for configuration examples.

:meth:`NLDB.loadSystemVerilog <najaeda.naja.NLDB.loadSystemVerilog>` writes incremental frontend diagnostics to
``naja_sv_diagnostics.log`` in the current directory by default. Pass
``diagnostics_report_path="logs/sv.log"`` to choose a destination, or
``diagnostics_report_path=None`` / ``diagnostics_report_path=""`` to disable
file output and keep console diagnostics. The logged summary names the report
path or states that no report file was written. The high-level
:func:`netlist.load_system_verilog <najaeda.netlist.load_system_verilog>` keyword and ``SystemVerilogConfig`` field provide
the same option.

Catch ``naja.SystemVerilogUnsupportedError`` and inspect its
``unsupported_elements`` list to display errors without parsing text. Each
dictionary has ``message`` and ``code``. For ``sv.unsupported.function_body``,
``file``, ``line``, ``column`` and ``function`` identify the inner failure.
``call_chains`` is a list of distinct paths to it. Each path is an outermost-first
list of dictionaries with ``file``, ``line``, ``column``, ``caller`` and ``context``.
Locations use one-based lines and columns. The high-level loader propagates
the exception, so callers can use these fields at either API level.

With ``blackbox_unknown_modules=True``, use ``SNLInstance.getInstParameters()``
to inspect a missing module's named constant overrides. Each instance
parameter's ``getValue()`` returns a Verilog literal. The inferred model
parameters have no known default, so their ``getValue()`` returns ``None``.
The Verilog dumper uses ``1'bx`` as the default in the generated stub.

:meth:`NLDB.loadSystemVerilog <najaeda.naja.NLDB.loadSystemVerilog>` infers shared memories for direct nonblocking indexed
writes from multiple clocked processes, with the same supported forms and
collision restrictions as :doc:`loading`. No opt-in flag is required. Experts
can inspect the inferred primitive through :meth:`SNLInstance.getModel() <najaeda.naja.SNLInstance.getModel>`:
``MULTI_CLOCK=1`` selects independent write clocks and masks, with ``WCLK``
(one bit per write action) and ``WMASK`` (``WR_PORTS * WIDTH`` bits).
``WADDR``/``WDATA``/``WMASK`` use port 0 in the least-significant slice;
write port i uses ``WE[i]``, with port 0 at bit 0, consistent with that
least-significant slice convention. ``CLK`` and ``RST`` are tied off for this variant.
In C++, ``SNLDesignModeling::MemoryInterface.clock`` is null for this variant;
clients must use each ``MemoryWritePort.clock`` instead of assuming one clock.
A write port with a null clock inherits the common interface clock. ``RADDR``/``RDATA``
remain asynchronous read ports; registered reads are separate flops.
Existing generic parameter, bus-term, and modeling queries expose this model;
no new Python construction API is required. ``WCLK`` bits have the ``Clock``
role and ``WMASK`` bits the ``MemoryWriteEnable`` role. Timing queries relate
each write port's address, data, enable and mask only to its own clock, while
all read outputs depend on every write clock. The model and connections survive
NajaIF snapshot round trips. Existing shared-clock memory signatures keep their
interface and identity.

:meth:`NLDB.loadSystemVerilog(..., blackbox_multi_writer_memories=True) <najaeda.naja.NLDB.loadSystemVerilog>` preserves
unsupported multi-writer memory modules as port-only ``UserBlackBox`` models
and emits ``multi_writer_memory_blackbox`` diagnostics. The default is ``False``
(strict rejection). This omits the entire containing module's behavior for both
shared-clock and independent-clock writers. Experts can use the raw keyword
directly; the high-level ``SystemVerilogConfig`` exposes the same option.
``defines=["SYNTHESIS_MEMORY_BLACK_BOXING"]`` also works with OpenTitan/Pavona
memory models that honor this macro. See :doc:`loading` for examples and limits.

The same loader supports combinational ``casez``/``casex`` result-selection
functions in continuous assignments, including escaped function names and
concatenated arguments. Combinational compound shifts and fixed-size streaming
assignment targets are also supported, with the same supported forms and
explicit rejection of dynamic/overlapping streaming targets described in
:doc:`loading`.
Independent guarded ``always_latch`` writes also support static nested loops,
array elements, partial writes, and source-order priority, subject to the
dependency and scheduling restrictions in :doc:`loading`.
The high-level :func:`netlist.load_system_verilog <najaeda.netlist.load_system_verilog>` API exposes the same support;
using the raw API is not required. See :doc:`loading` for matching semantics.

   Both :meth:`NLDB.loadSystemVerilog <najaeda.naja.NLDB.loadSystemVerilog>` and :meth:`NLDB.loadVHDL <najaeda.naja.NLDB.loadVHDL>` accept
   ``library="DESIGN"`` to select a root :class:`NLLibrary <najaeda.naja.NLLibrary>` in this database. Missing
   destinations are created. Basic names match case-insensitively, extended
   names exactly; ambiguous matches fail. Existing positional arguments retain
   their meaning. The high-level loaders expose the same keyword-only option.
   VHDL named-library references resolve only within these roots; ``work`` is
   the library owning the source unit, including imported packages. SV uses
   this option for destination storage, without cross-library source binding.

   :meth:`NLDB.loadVHDL(file, top=None, diagnostics_report_path="naja_vhdl_diagnostics.log", library="DESIGN", keep_ast_link=False, progress=None, blackbox_unknown_components=False, *, generics=None) <najaeda.naja.NLDB.loadVHDL>` accepts a single path or a ``list[str]`` and returns the selected top's
   :class:`SNLDesign <najaeda.naja.SNLDesign>`. ``files=`` is an alias for the legacy ``file=`` keyword; the
   legacy positional argument order is unchanged. All files are parsed before
   elaboration, and packages, entities, and architectures resolve independently
   of file order. With ``top=None``, a batch must have one uninstantiated entity
   in the destination library; multiple roots require an explicit ``top``.
   Missing dependencies and dependency cycles report the referencing file, line,
   and column after all inputs have been considered.
   With ``blackbox_unknown_components=True``, a visible component declaration
   without a matching entity or primitive creates a shared automatic black box.
   Use ``instance.getModel().getParameters()`` to inspect declared defaults and
   ``instance.getInstParameters()`` to inspect overrides. Logic values use
   width-qualified binary literals in declaration order. The high-level
   ``netlist.load_vhdl`` accepts the same option.
   The keyword-only ``generics`` dictionary maps case-insensitive top entity
   generic names to strings, for example ``{"WIDTH": "16", "ENABLE": "true"}``.
   Values are checked as static VHDL expressions against the formal types
   and constraints. String generics also accept unquoted text. Inspect the
   effective values with ``top.getParameters()``. The high-level
   ``netlist.load_vhdl`` exposes the same option.
   A package-only load without overrides returns ``None`` and preserves the current top design.
   A file containing one entity with required generic values also returns
   ``None`` when ``top`` and generic overrides are omitted. Its source is retained until a parent
   supplies those values through a generic map. Pass ``top`` or nonempty ``generics`` to
   require immediate elaboration and diagnose any missing generic values.
   Arithmetic feeding unsigned ``resize`` or a static expression slice is
   elaborated at the required width. Loading preserves dead RTL objects and
   can retain unused logic across intermediate signals; call
   :meth:`NLUniverse.get().applyDLE() <najaeda.naja.NLUniverse.get>` after selecting the top for a pruned netlist.
   Vector casts also accept ``std_ulogic_vector`` and preserve operand width and
   bit order. Static ``boolean(...)`` conversions require boolean operands and
   retain short-circuit evaluation, including in generic defaults and package
   functions. See :doc:`loading` for conversion visibility, resize semantics,
   and the remaining limits.
   Array bounds, length, direction, range, and reverse-range attributes use
   declared subtype metadata without reading signal values. These attributes
   also support bounds derived from vector generics in direct-entity and component
   interfaces. See :doc:`loading` for supported prefixes and index-type limits.
   Pure binary scalar/vector functions lower to combinational hardware, including
   local variables, bounded loops, nested calls, and named/default arguments.
   Package and architecture declaration scopes are preserved. Integer/boolean
   actuals must be static; unsupported return paths and dynamic result bounds
   are diagnosed. See :doc:`loading` for the runtime function subset.
   Each Python call emits a ``RuntimeWarning`` because the VHDL parser is in
   Beta mode; its supported subset and behavior may change between releases.
   RTL source files and package declarations are retained in the live design
   library for subsequent loads; they are not serialized in NajaIF. Load these
   dependencies through the raw API; the high-level loader expects a completed
   top design. RTL lowering errors include the original source file, line, and
   column, including errors in a dependency elaborated by a later load.
   Package function declarations and bodies are also retained for later loads.
   Pure integer/boolean helpers can elaborate constants and bounds with static
   arguments; overload resolution and runtime/vector function evaluation are
   not yet supported. A package-only load validates parsing, not every function
   body's evaluability. Unsupported calls are diagnosed when elaboration needs
   them. The high-level loader uses the same evaluator once a top is available.
   Supported record ports become single :class:`SNLBusTerm <najaeda.naja.SNLBusTerm>` objects with descending
   indices from total width minus one to zero. Fields occupy consecutive bits in
   declaration order, recursively; record field metadata is not exposed as raw
   SNL objects. Use :doc:`loading` for the supported record and unresolved-logic
   subset and current NEORV32 limitations.
   The RTL path infers a unique uninstantiated root entity, including references
   inside nested generate statements. Otherwise, specify ``top`` explicitly.
   The basic structural hierarchy path still requires an explicit ``top``.

   Architecture-local pure functions also support static integer/boolean evaluation.
   Bodies and default arguments use declarations visible at the function declaration,
   including enclosing generics and scalar constants. Runtime/vector evaluation,
   overloading, and architecture function forward declarations remain unsupported.
   Static function loops support unlabeled ``exit`` and ``exit when``; labeled
   exits and process-loop exits remain unsupported.

   The loader excludes simulation regions marked by ``translate_off/on``
   comments, such as ``-- pragma translate_off``, and preserves source locations.
   Assertion and report statements are ignored, including conditions and
   ``severity failure``; configuration assertions do not validate generics.
   Each load logs the first occurrence of each warning code to the console.
   The diagnostics report records all occurrences with source path, line, and
   column, and is overwritten per load. Set ``diagnostics_report_path`` to a
   string path to choose the report, or ``None`` for console-only output.
   Warning codes currently include ``ignored-assertion`` and ``ignored-report``.
   Retained dependency sources are not reported again during internal re-parsing.
   The high-level :func:`netlist.load_vhdl <najaeda.netlist.load_vhdl>` exposes the same option and also accepts
   ``os.PathLike`` paths.
   Nested or unbalanced exclusion directives are errors.

   Concurrent ``with ... select`` assignments support static/grouped choices
   and ``others``, with the same coverage checks as case statements.

   Input port maps accept binary character, string, and binary/octal/hex
   bit-string literals, checked against the formal port type and width.
   Output literals and general expression/aggregate actuals remain unsupported.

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
   Whole output ports may also be omitted from named maps or left off the end
   of positional maps. Inputs without defaults must be associated; explicit
   ``open`` inputs remain unsupported. Individual formal elements or slices
   cannot be associated with ``open``, and partial associations must cover every
   element of the port.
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

   A single dynamically indexed whole-word clocked write site can infer an
   uninitialized array as an NLDB0 RAM primitive. Read registers remain explicit
   DFFs, preserving enables and old-data read/write collisions. Address reset
   leaves memory contents intact. See :doc:`loading` for inference limits and
   cases that retain register/mux lowering.

   The experimental two-state RTL subset supports constrained arrays, package
   array types and constant aggregates, binary/octal/hex literals,
   static slices and loops, nested ``for generate`` and static
   ``if``/``elsif``/``else generate`` statements containing assignments, clocked
   processes, and component/direct-entity instances. Generate-local signals,
   constants, arrays, records, and enumerations have separate bindings and nets per elaborated
   body; local arrays use register/mux lowering. Internal enum signals, record
   fields, and arrays preserve nominal type checking and explicit initialization;
   enum-valued ports are not yet supported. The subset also supports
   nested sequential cases with static choices, ranges, and ``others``, plus
   combinational processes with complete assignment coverage and explicit or
   ``all`` sensitivity. Explicit sensitivity entries accept nested record fields
   and validate coverage per signal bit. The subset includes integer-indexed
   ROM/RAM reads and clocked writes, and multiple clocked
   processes with synchronous reset/enable and constant asynchronous reset/set.
   Asynchronous state uses canonical NLDB0 DFFRN, DFFR, or DFFS primitives;
   bits omitted from the reset branch hold while reset is active. See
   :doc:`loading` for the supported reset idiom and restrictions.
   Both simple and structured processes
   accept ``rising_edge(clk)`` and ``clk'event and clk = '1'`` guards, including
   parentheses around the guard or its event/level operands. The event and level
   names must match the same scalar input clock in the sensitivity list; falling
   edges and extra Boolean conditions on the guard are rejected.
   Nonnegative constrained integer
   counters, ``std_logic_unsigned`` addition/subtraction and
   ``conv_integer(std_logic_vector)`` (with ``std_logic_arith`` and
   ``std_logic_unsigned`` imported) are supported. ``std_logic_arith.conv_integer``
   also accepts static and runtime integers and ``std_logic_arith.unsigned``
   vectors up to 31 bits.
   Component binding requires a matching visible declaration and
   supports named or positional ports (including static indices and slices)
   and integer/boolean generic specialization. Boolean defaults and actuals retain
   their type (integers are not implicitly converted), including across logical
   libraries. A generic can omit its default when its
   value is supplied by the instance. Architecture/package integer constants
   and one-dimensional integer constant tables are evaluated statically.
   Positional aggregates can constrain an otherwise unconstrained array type;
   inferred indices begin at the index subtype's left bound (0 for ``natural``,
   1 for ``positive``, and -2147483648 for the supported 32-bit ``integer``).
   Explicit bounds preserve their direction and are checked against the subtype.
   Constrained array aggregates accept positional elements or named static
   index/range choices (including grouped choices with ``|``), with an optional
   final ``others`` association. Positional and named index choices cannot mix.
   This also applies to nested arrays and integer constant tables.
   Index choices follow the declared bounds and direction; overlapping choices,
   missing coverage, and invalid association ordering are rejected. Named
   aggregates require explicit bounds rather than inferred unconstrained bounds.
   Boolean scalar/array objects retain their language type and use one hardware
   bit per element. Boolean array constant selections can drive scalar constant
   expressions and generate conditions; dynamic selections use read-only memory
   primitives. Nested and enumeration-indexed constants are supported.
   Architecture-local scalar functions can capture integer-indexed boolean
   arrays; static package-function array lookups remain unsupported. Intermediate
   integer addition/subtraction retains 32-bit width before assignment to a
   constrained hardware integer.
   Scalar-returning pure functions also accept named one-dimensional integer-array
   constants and forwarded array parameters. Array type identity, element subtypes,
   and constrained-formal lengths are checked; constrained formals map by position,
   while unconstrained formals retain actual bounds. Parameter indexing, bounds
   attributes, and ``'range`` loops are evaluated statically. Architecture-local
   functions capture preceding integer-array constants, including in defaults.
   Array-valued returns, local array variables, aggregate/slice actuals, and
   enumeration-indexed integer-array parameters remain unsupported.
   Hardware operates on legal subtype/index values; simulation bounds checks
   and nine-valued initialization are not implemented. Unsupported nonbinary literals,
   conflicting drivers, unsupported package bodies, and unsupported operations
   are rejected. ``numeric_std.to_signed`` and ``numeric_std.to_unsigned`` accept
   runtime integers and require a static positive size. A negative runtime
   argument to ``to_unsigned`` produces X bits in the synthesized netlist.
   ``numeric_std.unsigned`` and ``numeric_std.signed`` vector addition, subtraction,
   multiplication, equality/inequality, ordering comparisons and concatenation are supported, including
   mixed operand widths for arithmetic and comparisons. Multiplication produces
   the sum of operand widths; addition/subtraction produce their maximum width.
   Arithmetic and comparisons also accept integer operands on either side:
   static signed 32-bit integers or supported nonnegative hardware integers.
   Unsigned operations require natural operands. Scalar arithmetic converts the
   integer to the vector width, giving that width for addition/subtraction and
   twice that width for multiplication. Comparisons retain the full integer value.
   The separate ``std_logic_arith.signed`` and ``std_logic_arith.unsigned``
   types support addition and subtraction with vectors, integers and
   ``std_ulogic`` scalars. A mixed signed/unsigned vector operation reserves
   an extra sign bit for the unsigned operand before selecting the result width.
   ``std_logic``/``std_ulogic`` literals preserve ``X`` and ``Z`` as SNL constant
   nets in scalar/vector assignments, aggregates, constants, input port actuals,
   mux inputs, and register data. All nine logic literals are accepted, including
   lowercase letters: ``L`` maps to zero, ``H`` to one, and ``U``, ``W`` and ``-``
   to X. This synthesis mapping also applies in defaults, initializers,
   equality/inequality and case choices (``enable = 'H'`` tests for one).
   X remains an unknown operand, not a wildcard; mapped duplicate case choices
   are rejected. ``bit`` remains binary. Explicit ``X``/``Z`` operands in
   numeric arithmetic and ordering comparisons are rejected. Asynchronous reset
   parameters require binary values.
   Explicit constant logic signal initializers on locally clocked registers
   become DFF ``INIT`` parameters. Undriven signals retain their initial values;
   combinational signal initializers require the startup-value proof described
   in :doc:`loading`.
   ``out`` and ``buffer`` port defaults support scalar, vector and record values,
   including package constants. Defaults initialize locally registered bits,
   supply constant drivers for undriven bits, and are ignored for combinational
   drivers. Partially driven ports apply these rules per bit. Input defaults
   apply to omitted and explicitly ``open`` associations, including component
   ports, in the interface's declaration scope. Top-level inputs stay external.
   Unsupported ``inout``/``linkage`` ports are diagnosed by name at their declaration.
   Static ``numeric_std.to_unsigned(value, size)`` accepts natural values through
   2147483647 and sizes from 1 through 65536; values wider than the result retain
   their low bits, as specified by the conversion. Dynamic conversions and null
   vectors are rejected. Conversions between ``unsigned``, ``signed``, and
   ``std_logic_vector`` preserve bit positions. Signed arithmetic sign-extends
   operands; mixed signed/unsigned operands require explicit conversions.
   With ``std_logic_signed`` visible, vector addition, subtraction, multiplication
   and equality/inequality use signed operands;
   ambiguous numeric operations importing both signed and unsigned overloads
   are rejected.
   Component declarations can also appear in the architecture declarative part,
   and port declarations may explicitly specify the ``signal`` class.

   These features are also available through the high-level
   :func:`najaeda.netlist.load_vhdl <najaeda.netlist.load_vhdl>` loader.

   The raw :class:`NLDB <najaeda.naja.NLDB>` Verilog, SystemVerilog, VHDL, and Liberty loaders report malformed
   Python arguments with standard :class:`TypeError` or :class:`ValueError`
   exceptions.  List-entry errors include the option name and index, such as
   ``files[1]`` or ``defines[0]``.  Native parser and elaboration failures
   remain ``RuntimeError`` subclasses; SystemVerilog failures use the more
   specific ``SystemVerilog*`` exception classes and expose structured
   diagnostic details where available.
   Verilog syntax errors include the failing input path and the parser's line
   and column range (positions in preprocessed text when preprocessing is enabled).

.. autoclass:: najaeda.naja.NLLibrary
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLDesign
   :members:
   :undoc-members:
   :inherited-members:

:meth:`SNLDesign.getInstanceByID <najaeda.naja.SNLDesign.getInstanceByID>`,
:meth:`SNLDesign.getTermByID <najaeda.naja.SNLDesign.getTermByID>` and
:meth:`SNLDesign.getNetByID <najaeda.naja.SNLDesign.getNetByID>` accept a
design-local integer ID from 0 through 4,294,967,295 inclusive. Each returns
``None`` if the design has no object of the requested kind with that ID.
Non-integer arguments and IDs outside this range raise ``RuntimeError``.

Design objects
~~~~~~~~~~~~~~

.. autosummary::

   SNLInstance
   SNLTerm
   SNLScalarTerm
   SNLBusTerm
   SNLBundleTerm
   SNLBitTerm
   SNLBusTermBit
   SNLNet
   SNLScalarNet
   SNLBusNet
   SNLBitNet
   SNLBusNetBit
   SNLInstTerm
   SNLInstParameter
   SNLParameter
   NLClock
   SNLAttribute

.. autoclass:: najaeda.naja.SNLInstance
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLTerm
   :exclude-members: Direction
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLScalarTerm
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLBusTerm
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLBundleTerm
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLBitTerm
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLBusTermBit
   :members:
   :undoc-members:
   :inherited-members:

Use :meth:`SNLDesign.getNetByID(id) <najaeda.naja.SNLDesign.getNetByID>` to retrieve a scalar or bus net by its
design-object ID, including anonymous nets. It returns ``None`` if the ID is
absent from that design. :meth:`SNLScalarNet.getID() <najaeda.naja.SNLScalarNet.getID>` and :meth:`SNLBusNet.getID() <najaeda.naja.SNLBusNet.getID>`
inherit :meth:`SNLNet.getID() <najaeda.naja.SNLNet.getID>` and return the same value as
:meth:`net.getNLID().getDesignObjectID() <najaeda.naja.NLID.getDesignObjectID>`. These IDs are local to the owning design.
A bus bit uses its bus ID together with :meth:`getBit() <najaeda.naja.SNLBusNetBit.getBit>`; resolve it with
:meth:`design.getNetByID(bus_id).getBit(bit_index) <najaeda.naja.SNLDesign.getNetByID>`.

.. autoclass:: najaeda.naja.SNLNet
   :exclude-members: Type
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLScalarNet
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLBusNet
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLBusNetBit
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLBitNet
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLInstTerm
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLInstParameter
   :members:
   :undoc-members:
   :inherited-members:

Use the raw API to declare model parameters and set instance values; these
operations do not currently have high-level :mod:`najaeda.netlist <najaeda.netlist>` wrappers.
The final value argument of :meth:`createDecimal(design, name[, value]) <najaeda.naja.SNLParameter.createDecimal>`,
:meth:`createString(design, name[, value]) <najaeda.naja.SNLParameter.createString>`,
:meth:`createBoolean(design, name[, value]) <najaeda.naja.SNLParameter.createBoolean>`, and
:meth:`createBinary(design, name, size[, value]) <najaeda.naja.SNLParameter.createBinary>` is optional. Omitting it creates
a required parameter with no default. The binary creator retains its existing
``size`` argument.

.. code-block:: python

   width = naja.SNLParameter.createDecimal(model, "WIDTH")
   assert not width.hasDefaultValue()
   naja.SNLInstParameter.create(instance, width, "8")

:meth:`hasDefaultValue() <najaeda.naja.SNLParameter.hasDefaultValue>` distinguishes an absent default from an explicit zero,
false, or empty string. :meth:`getValue() <najaeda.naja.SNLParameter.getValue>` returns the default as a string, or
``None`` if there is none. Instance values are obtained separately with
:meth:`SNLInstParameter.getValue() <najaeda.naja.SNLInstParameter.getValue>`. Cloning and NajaIF snapshots preserve default
presence, including empty string defaults.

Instances may be constructed before their required values are attached. Verilog
export rejects an instance missing a required value, and always emits supplied
values for required parameters. The current Verilog writer cannot emit a model
declaration without a default and reports an error for such declarations;
it does not emit SystemVerilog parameter port lists. A model supplied externally
may still be instantiated when its declaration is excluded from the export.
Parameter-derived truth tables require a model default. Changing an instance
parameter does not re-elaborate the model's ports or topology.

.. autoclass:: najaeda.naja.SNLParameter
   :members:
   :undoc-members:
   :inherited-members:

Clocks
~~~~~~

An :class:`NLClock <najaeda.naja.NLClock>` is an SDC-style clock definition owned by the :class:`SNLDesign <najaeda.naja.SNLDesign>` it
belongs to.  :meth:`najaeda.naja.SNLDesign.getClocks` lists the clocks of one
design, and :meth:`najaeda.naja.NLDB.getClocks` lists every clock in the
database.

:meth:`createPrimary <najaeda.naja.NLClock.createPrimary>` follows SDC ``create_clock``: a period in a time unit, and
ordered sources. Primary clocks own their period, unit and waveform, initially
``(0, period / 2)``. :meth:`setWaveform(rise, fall) <najaeda.naja.NLClock.setWaveform>` requires finite values with
``0 <= rise < fall <= period``.

:meth:`createGenerated <najaeda.naja.NLClock.createGenerated>` represents the supported SDC ``create_generated_clock``
subset: master, master-source terminal, positive integer divide/multiply
factors, inversion and ordered sources. It stores only these declaration
inputs. Period, time unit and waveform are derived on every read, including
through generated-clock chains. :meth:`setWaveform <najaeda.naja.NLClock.setWaveform>` on a generated clock raises
``RuntimeError`` (``NLException`` in C++); change the primary master's waveform
instead. :meth:`isSynchronousWith <najaeda.naja.NLClock.isSynchronousWith>` continues to compare root primary clocks.

Naja uses edge-based division anchored at the master's first rise.
For the immediate master's period ``P`` and edges ``(R, F)``, divide factor
``D`` and multiply factor ``M``, the resulting period is ``Q = P * D / M``.
The high time ``H`` is ``Q / 2`` for even ``D``, or
``(F - R) * D / M`` for odd ``D`` (including one). Multiplication preserves
the duty cycle produced by division. The waveform is ``(R, R + H)``;
inversion then gives ``(R + H, R + Q)``. Chains apply this rule at each master
reference, so division and multiplication must not be canceled before deriving
the waveform.

For example, a 12 ns primary with waveform ``(3, 7)`` produces ``(3, 15)``
when divided by two, ``(3, 9)`` when divided by three and multiplied by two,
and ``(9, 21)`` when that last result is inverted. A later primary waveform
change is immediately reflected by all derived getters.

:meth:`getRiseAt() <najaeda.naja.NLClock.getRiseAt>` and :meth:`getFallAt() <najaeda.naja.NLClock.getFallAt>` describe a chronological rise and its next
fall, without reducing timestamps modulo the period. Generated timestamps can
exceed their period, particularly after inversion or in chains. Inverting a
full-period high pulse produces coincident edges (zero high time). Values
outside the finite floating-point range raise rather than being stored as
invalid derived timing. The master must outlive its generated clocks.
There are no explicit edge lists, edge shifts, duty-cycle or phase controls.

First-pass restrictions: sources and the master source must be top-level
terminals (:class:`SNLBitTerm <najaeda.naja.SNLBitTerm>`) of the owning design.  Instance terminals are
rejected until instance-terminal occurrences are supported.  The master clock
must belong to the same design.  Clock names are unique within a design.

.. autoclass:: najaeda.naja.NLClock
   :members:
   :undoc-members:
   :inherited-members:

Timing analysis on netlist occurrences
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The raw API exposes timing queries directly on :class:`SNLDesign <najaeda.naja.SNLDesign>` and
:class:`SNLOccurrence <najaeda.naja.SNLOccurrence>`. Call :meth:`top.analyzeTiming() <najaeda.naja.SNLDesign.analyzeTiming>` once, then query many occurrences.
The initial implementation provides clock-domain propagation and capture
information; it does not calculate delays, arrival times or slack.

:meth:`analyzeTiming() <najaeda.naja.SNLDesign.analyzeTiming>` returns ``None``. It prepares a private C++ timing-analysis
context owned by the active top design. That context owns the graph and cached
propagation results; Python does not expose graph construction, nodes, edges,
indices or graph mutation. This API is available through
``from najaeda import naja`` in the existing extension and wheel. No high-level
:mod:`najaeda.netlist <najaeda.netlist>` wrapper is required.

Declare clocks before analysis, through :class:`NLClock <najaeda.naja.NLClock>` only. For example, if
``design.sv`` has top port ``clk`` and PLL instance ``u_pll`` with output ``clk_o``:

.. code-block:: python

   from najaeda import naja
   universe = naja.NLUniverse.create()
   db = naja.NLDB.create(universe)
   top = db.loadSystemVerilog(["design.sv"], blackbox_unknown_modules=True)
   core = naja.NLClock.createPrimary(top, "core", 10.0, "ns", [top.getScalarTerm("clk")])
   model = top.getInstance("u_pll").getModel()
   pll = naja.NLClock.createPrimary(model, "pll", 8.0, "ns", [model.getScalarTerm("clk_o")])
   top.analyzeTiming()
   for occurrence in top.getEndpoints():
       launch = occurrence.getLaunchClocks()
       capture = occurrence.getCaptureClocks()
       if launch and capture and launch != capture:
           print(occurrence,
                 [domain.getNLClock().getName() for domain in launch],
                 [domain.getNLClock().getName() for domain in capture])

The example uses the existing nonempty, differing-domain-set rule. It does not
classify crossings between related clocks.

Occurrence queries
^^^^^^^^^^^^^^^^^^

The following no-argument methods return frozensets of :class:`SNLClockDomain <najaeda.naja.SNLClockDomain>`:

* :meth:`getLaunchClocks() <najaeda.naja.SNLOccurrence.getLaunchClocks>` returns launch domains whose data reaches the terminal
  or bit-net occurrence. State outputs launch according to their clock's
  waveform origins; upstream data domains do not flow through a state element.
* :meth:`getCaptureClocks() <najaeda.naja.SNLOccurrence.getCaptureClocks>` returns domains of downstream state elements that
  capture data reached from this terminal. At a data-capture pin it includes the
  capture clocks of that pin. Traversal stops at state boundaries. At a bit-net
  occurrence it unions the capture domains of the net's consumers.
* :meth:`getClocks() <najaeda.naja.SNLOccurrence.getClocks>` returns clock-waveform origins, independently of data
  launch/capture. Use this to inspect clock pins and inferred divided clocks.

Queries accept single-bit top ports, instance terminals, internal hierarchical
port aliases and bit nets, with their :class:`SNLPath <najaeda.naja.SNLPath>`. A terminal query refers to
that pin: a top output port is a sink, so its receiving set can be empty even
when other consumers of its connected net capture data. Query the bit net or
the driving instance output to inspect those downstream consumers. Split inout
roles are combined internally; callers need not select a graph role.

An empty set means no known domain. Missing/stale analysis, invalid occurrences,
occurrences absent from the analyzed hierarchy, buses and whole-instance
occurrences raise ``RuntimeError``. A bare terminal of a shared model refers to
that model as a root; supply its hierarchy path to query it in the analyzed top.

Clock declarations and domains
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

:class:`NLClock <najaeda.naja.NLClock>` is the declaration; :class:`SNLClockDomain <najaeda.naja.SNLClockDomain>` identifies its occurrence in
the analyzed hierarchy. :meth:`domain.getNLClock() <najaeda.naja.SNLClockDomain.getNLClock>` returns the original declaration.
:meth:`domain.getSources() <najaeda.naja.SNLClockDomain.getSources>` returns its source :class:`SNLOccurrence <najaeda.naja.SNLOccurrence>` objects. Domains
compare and hash by their identity within one analysis, so separate queries
produce comparable sets. They expose no graph indices.

All four declaration cases are supported:

* A top-port primary clock belongs to the top design.
* A PLL-output clock belongs to the PLL model and names that model's ``clk_o``
  terminal. Unknown modules loaded with ``blackbox_unknown_modules=True`` have
  inferred inout pins; the native constructor seeds the drive role internally.
* A shared model instantiated in different hierarchies produces one domain per
  occurrence, sharing an :class:`NLClock <najaeda.naja.NLClock>` but with distinct source occurrences.
* Generated declarations use :meth:`NLClock.createGenerated <najaeda.naja.NLClock.createGenerated>` as usual.
  :meth:`domain.getNLClock().getMaster() <najaeda.naja.NLClock.getMaster>` and :meth:`isSynchronousWith() <najaeda.naja.NLClock.isSynchronousWith>` remain available.
  Analysis does not merge domains based on clock relationships.

There is no additional Python clock-creation path. Internal nets and individual
instance terminals (including a mux output) cannot be selected directly as
:class:`NLClock <najaeda.naja.NLClock>` sources. A model-terminal declaration seeds every occurrence of
that model. Selecting one occurrence or an internal net needs an :class:`NLClock <najaeda.naja.NLClock>`
extension.

Design-level results
^^^^^^^^^^^^^^^^^^^^

After :meth:`analyzeTiming() <najaeda.naja.SNLDesign.analyzeTiming>`, the analyzed :class:`SNLDesign <najaeda.naja.SNLDesign>` exposes:

* :meth:`getClockDomains() <najaeda.naja.SNLDesign.getClockDomains>`: domains in deterministic declaration/occurrence order.
* :meth:`getEndpoints(check=None) <najaeda.naja.SNLDesign.getEndpoints>`: a list of :class:`SNLOccurrence <najaeda.naja.SNLOccurrence>` objects.
  ``check="setup"`` selects data-capture pins of flops/latches and memory
  write-side inputs (the original endpoint set). ``check="recovery"`` selects
  asynchronous set/reset pins for recovery/removal checks. ``None`` returns
  both in deterministic order. Clock-gate enables are excluded. Other values
  raise ``RuntimeError``. No per-edge Python objects are created.
* :meth:`getTimingCoverageReport() <najaeda.naja.SNLDesign.getTimingCoverageReport>`: dictionaries containing ``occurrence``, ``model``
  (model name), ``reason``, ``treatment`` and ``detail``. Reasons are ``memory``,
  ``inout``, ``blackbox``, ``unsupported_latch``, ``multiple_drivers``,
  ``incomplete_modeling`` and ``ambiguous_clock_gate``. Treatments are ``opaque``, ``partial``,
  ``approximated``, ``bidirectional`` and ``all_drivers``. Fully modeled memories
  have no entry; ordinary latches report the existing approximation without
  time borrowing. ``partial`` means independently supported terminal arcs remain
  available while unsupported relationships stay opaque. Coverage describes the
  instance; it does not prevent traversal through its modeled terminals.
* :meth:`getTimingCoverageCounts() <najaeda.naja.SNLDesign.getTimingCoverageCounts>`: entry counts by reason, including zeros.
* :meth:`getTimingDiagnostics() <najaeda.naja.SNLDesign.getTimingDiagnostics>`: ``noClock`` (flop clock-pin occurrences),
  ``generatedClocks`` and ``clockControls`` (lists of dictionaries with
  ``clockPin``, ``output`` occurrences and ``clocks``, a domain frozenset).
  Inferred generated-clock relationships are distinct from explicit generated
  :class:`NLClock <najaeda.naja.NLClock>` declarations. Control diagnostics retain their existing
  conservative meaning; they do not prove a synchronizer or enable function.

A rejected combinational cycle raises :exc:`SNLTimingCycleError <najaeda.naja.SNLTimingCycleError>` (a ``RuntimeError``)
with ``occurrence``, ``description`` and diagnostic ``role`` attributes.
No loop-breaking policy is applied.

Reset declarations and the two analysis views
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

:class:`NLReset <najaeda.naja.NLReset>` is owned by its :class:`SNLDesign <najaeda.naja.SNLDesign>`, like :class:`NLClock <najaeda.naja.NLClock>`. Declare a reset
before analysis::

   reset = naja.NLReset.create(top, "domain_a", [top.getScalarTerm("rst_a_n")],
                              naja.SNLActiveLevel.Low,
                              assertion="async", deassertion="sync")

:meth:`create(design, name, sources, activeLevel, assertion="async",
deassertion="sync") <najaeda.naja.NLReset.create>` requires a nonempty unique name, a nonempty list of
unique owning-design bit terminals, and ``Low`` or ``High``. Foreign terminals,
whole buses, instance terminals and internal nets are rejected. Assertion and
deassertion each accept ``"async"`` or ``"sync"``; these are checker metadata
and do not alter propagation. A terminal cannot be both a clock source and a
reset source; either declaration order rejects that overlap. This avoids
forcing a clock source constant while retaining its waveform interpretation.

The native C++ API uses ``NLReset::Timing::Async`` and ``NLReset::Timing::Sync``
for both arguments and for the return values of :meth:`getAssertion() <najaeda.naja.NLReset.getAssertion>` and
:meth:`getDeassertion() <najaeda.naja.NLReset.getDeassertion>`. Its defaults are ``Timing::Async`` for assertion and
``Timing::Sync`` for deassertion. The Python binding validates and converts
``"async"``/``"sync"`` at the boundary; its accessors continue to return strings.

Accessors are :meth:`getName() <najaeda.naja.NLReset.getName>`, :meth:`getDesign() <najaeda.naja.NLReset.getDesign>`, :meth:`getSources() <najaeda.naja.NLReset.getSources>`,
:meth:`getActiveLevel() <najaeda.naja.NLReset.getActiveLevel>`, :meth:`getInactiveValue() <najaeda.naja.NLReset.getInactiveValue>` (1 for active-low, 0 for active-high),
:meth:`getAssertion() <najaeda.naja.NLReset.getAssertion>` and :meth:`getDeassertion() <najaeda.naja.NLReset.getDeassertion>`. :meth:`destroy() <najaeda.naja.NLReset.destroy>` removes the declaration;
:meth:`design.getResets() <najaeda.naja.SNLDesign.getResets>` lists declarations in insertion order;
:meth:`db.getResets() <najaeda.naja.NLDB.getResets>` lists declarations across all libraries of the database. Declarations must
outlive their analyses and source terminals. Like clocks, they are analysis
constraints and must be recreated after a snapshot reload. Creating or destroying
a reset invalidates the Python timing cache and all views from that analysis.

:meth:`top.getResetDomains() <najaeda.naja.SNLDesign.getResetDomains>` returns :class:`SNLResetDomain <najaeda.naja.SNLResetDomain>` objects, ordered by hierarchy
occurrence and then declaration name, independently of reset declaration order.
:meth:`domain.getNLReset() <najaeda.naja.SNLResetDomain.getNLReset>` returns the declaration; :meth:`domain.getSources() <najaeda.naja.SNLResetDomain.getSources>` returns
its source occurrences. Equality and hashing refer to one analysis's domain
identity, as for :class:`SNLClockDomain <najaeda.naja.SNLClockDomain>`. A declaration on a shared model creates one
domain per occurrence. This also works on a blackbox controller's output with
``blackbox_unknown_modules=True``; hidden inout drive/load roles remain internal.

With at least one reset declared, the **data view** forces declared source bits
to their inactive values, includes binary net constants, and propagates 0, 1 or
unknown forward through DB0 combinational truth tables, separately for each output
bit. Finite tables, generic gates, arithmetic, shifts, table selects and indexed
vector operations use their truth-table semantics. Propagation stops at storage,
blackboxes and uncovered functions. A combinational input arc is disabled when
its source is constant or when the output's restricted function is independent
of that input. Connectivity and hierarchy ports remain physical wires.

:meth:`getLaunchClocks() <najaeda.naja.SNLOccurrence.getLaunchClocks>`, :meth:`getCaptureClocks() <najaeda.naja.SNLOccurrence.getCaptureClocks>`, :meth:`getFaninStartpoints() <najaeda.naja.SNLOccurrence.getFaninStartpoints>` and
:meth:`getFanoutEndpoints() <najaeda.naja.SNLOccurrence.getFanoutEndpoints>` use the remaining data arcs. ``direct`` accepts a live
cell arc whose restricted function is identity or inversion, including a mux
with an inactive reset select and an AND with reset held at 1. Vector muxes
retain bit-to-bit mapping in ``registerOutputs``. Canonical synchronous-reset RTL
may already use a native DB0 synchronous-reset flop, so it can be direct even
without a declaration; explicit reset muxes require the data-view reduction.
There is no case-analysis API yet; the constant engine takes explicit seeds
so another constraint provider can reuse it later. :meth:`getClocks() <najaeda.naja.SNLOccurrence.getClocks>` keeps the
original waveform propagation, independently of data pruning.

The **reset view** propagates each declared domain over all physical
combinational and connectivity arcs, including both sides of hierarchy ports,
ignoring inactive-value pruning. It stops at blackboxes and state elements,
except inferred reset synchronizers. A state output is derived from reset R
when R reaches its asynchronous reset/set control and all physical data-cone
startpoints are constants or outputs already inferred as derived from R.
Inference reaches a fixed point; stage 1 has constant data, and a later stage
is one plus the maximum predecessor stage for that domain. Ordinary data-driven
reset signals do not meet this rule. :meth:`SNLOccurrence.getResets() <najaeda.naja.SNLOccurrence.getResets>` returns a
frozenset of :class:`SNLResetDomain <najaeda.naja.SNLResetDomain>` reaching that pin or bit net in this reset view.
It is independent of the pin's data-view fanin.

With reset declarations, :meth:`getTimingDiagnostics() <najaeda.naja.SNLDesign.getTimingDiagnostics>` adds two lists:

* ``resetSynchronizers``: dictionaries with ``output`` (state-output occurrence),
  ``resets`` (reset-domain frozenset) and ``stage`` (1-based chain index).
* ``resetControls``: dictionaries with ``occurrence`` (combinational cell),
  ``resets`` and ``nonResetInputs`` (tuple of input-pin occurrences without a
  reset domain). Literal constant inputs do not count as non-reset controls.

Recovery endpoints are retained even when reset-inactive evaluation makes them
constant. For example, recovery fanin of ``rst_n & other`` contains ``other``'s
startpoints, while :meth:`getResets() <najaeda.naja.SNLOccurrence.getResets>` still identifies ``rst_n``'s domain. A declared
reset source reached through wires/hierarchy with no disabled arc is a fanin
record of kind ``"reset"``: ``launchPin == startpoint``, empty ``launchClocks``
and a ``resets`` frozenset. With reset declarations present, register fanin rows
also carry ``asyncResets`` and ``syncResets`` for the launching state output.
Register and recovery fanout rows carry those fields for the capturing/owning
state output(s). ``asyncResets`` unions the domains at asynchronous controls;
``syncResets`` unions domains reaching disabled arcs in the physical D cone up
to its startpoints, plus domains at native synchronous-reset/set controls.
Without declarations, existing record shapes, diagnostic keys and traversal
behavior are retained.

For a declared synchronous reset, count direct same-domain hops through
``registerOutputs`` (each starting output below is an occurrence)::

   naja.NLReset.create(top, "reset", [top.getScalarTerm("rst_n")],
                       naja.SNLActiveLevel.Low)
   top.analyzeTiming()
   dst = next(c for c in top.getClockDomains() if c.getNLClock().getName() == "dst")

   def depth(output, visited=frozenset()):
       if output in visited:
           return 0
       return max((1 + depth(q, visited | {output})
                   for row in output.getFanoutEndpoints()
                   if row["kind"] == "register" and row["direct"]
                   and row["captureClocks"] == {dst}
                   for q in row["registerOutputs"]), default=0)

   # source_q is the launching Q occurrence. This reports 2 or 3 for those chains.
   stages = depth(source_q)

A checker can flag a reset-domain difference on a register-to-register path
without walking the reset cones again::

   for endpoint in top.getEndpoints(check="setup"):
       for launch in endpoint.getFaninStartpoints():
           if launch["kind"] != "register":
               continue
           launch_resets = launch["asyncResets"] | launch["syncResets"]
           for capture in launch["launchPin"].getFanoutEndpoints():
               if capture["endpoint"] != endpoint or capture["kind"] != "register":
                   continue
               capture_resets = capture["asyncResets"] | capture["syncResets"]
               if launch_resets and capture_resets and launch_resets != capture_resets:
                   print("reset-domain difference", launch["launchPin"], endpoint)

This reports structural information for checkers; it does not assign CDC/RDC
verdicts, reset sequencing guarantees, clock relationships or X-propagation rules.

.. autoclass:: najaeda.naja.NLReset
   :members:

.. autoclass:: najaeda.naja.SNLResetDomain
   :members:

.. _structural-timing-cones:

Structural data cones
^^^^^^^^^^^^^^^^^^^^^

:meth:`occurrence.getFaninStartpoints(withCells=True) <najaeda.naja.SNLOccurrence.getFaninStartpoints>` and
:meth:`occurrence.getFanoutEndpoints(withCells=True) <najaeda.naja.SNLOccurrence.getFanoutEndpoints>` return deterministic lists of
record dictionaries. They accept the same single-bit terminals, hierarchical
port aliases and bit nets as the clock queries. Missing, invalid or stale
analysis raises ``RuntimeError``. No graph objects or hidden inout roles are
returned: sources use drive roles and destinations use load roles.

Both walks follow net connectivity, assign glue, hierarchy ports and explicit
combinational dependencies. They never cross storage. Combinational arcs of
state cells, including independently declared combinational outputs and
asynchronous memory read address/enable dependencies, are followed even when
another part of the cell has incomplete modeling. Latch D-to-Q transparency is not introduced. The walks mirror the launch view: live enabled ``Combinational``,
``ClockPass`` and ``DataOnly`` edges are traversed, including clock buffers,
clock-gate dependencies and hierarchy connectivity. ``State`` edges are
boundaries; generated-clock clock-to-Q arcs are never traversed mid-walk.
Mux-specific classification and tests await the separate mux update.

Every record contains ``direct``, a boolean, and, when ``withCells=True``,
``cells``, a frozenset of instance occurrences on any path to that record.
Buffers and inverters are included; assign glue and hierarchy boundaries are
excluded. Without declared resets, ``direct`` is true only if this union is empty
or consists entirely of canonical DB0 buffers and inverters. With declarations,
it also accepts cells whose live bit function reduces to identity or inversion. ``withCells=False`` omits ``cells`` and
skips allocating the cell-union DAG; it still computes ``direct``.
Shared models in different hierarchies have distinct cell occurrences.

Fanin records contain:

* ``launchPin``: a register/latch Q bit, state memory read-data bit, top input,
  opaque/uncovered cell output, or constant driver. A typed constant bit net
  serves as the driver occurrence when no physical output pin represents it.
* ``startpoint``: the associated clock/gate pin for storage, otherwise
  ``launchPin``.
* ``kind``: ``register`` (including latches and memories), ``clock`` (an
  explicit clock-source seed), ``input``, ``blackbox`` (including uncovered
  cells), or ``constant``. A clock source has ``launchPin = startpoint`` and
  the domains seeded there. Model-level declarations retain occurrence-specific
  source identities. Register Q outputs, including dividers carrying generated
  clocks, remain ``register`` startpoints.
* ``launchClocks``: a frozenset of :class:`SNLClockDomain <najaeda.naja.SNLClockDomain>`. Storage records use the
  associated clock/gate waveform origins. Undeclared inputs, unclocked storage,
  constants and undeclared opaque outputs have empty sets.
* ``cells`` and ``direct``, as above.

An asynchronous memory read contributes one stored-data record per
``(launchPin, startpoint)`` pair, with that write port's clock domains. Read
address/enable startpoints also contribute through the read arcs; their cell
union includes the memory instance and is never direct. The stored-data record
itself does not include the memory in ``cells``. A registered read instead
launches its data on its own read clock. Its address, enable, and synchronous
reset pins are capture endpoints on that clock, and there is no combinational
address-to-output traversal across the read register. Write inputs retain
capture relationships to their write clocks.

Fanout records contain:

* ``endpoint``: the stop-pin occurrence.
* ``kind``: ``register`` (flop/latch data, memory write inputs, and clocked read controls),
  ``recovery`` (asynchronous set/reset), ``clock_gating`` (recognized gate
  enable), ``clock`` (state clock/gate reached by data), ``output`` (top output),
  or ``blackbox`` (opaque/uncovered cell input).
* ``captureClocks``: the endpoint's capture domains for ``register``; waveform
  origins at the owning clock/gate for ``recovery`` and ``clock_gating``;
  otherwise an empty frozenset.
* ``registerClock``: the associated clock/gate pin, or ``None``. For a memory
  write input it is that port's clock. At a ``clock`` stop it is the endpoint
  itself. Output and blackbox stops have no associated register.
* ``registerOutputs``: a tuple of outputs affected by that endpoint. Explicit
  sequential state dependencies preserve per-bit D-to-Q mapping, including
  multi-bit DB0 registers. Reset/set inputs name the outputs they affect.
  Memory write inputs name the associated read-data bits. Clock stops name
  the outputs associated with that clock/gate. Output and blackbox stops have
  an empty tuple.
* ``cells`` and ``direct``, as above.

A fanout query starting at a register clock/gate pin first selects all its
state outputs; starting at a Q bit selects exactly that bit. A memory write
clock similarly selects the read-data bits associated with that port. Subsequent
walking never follows state arcs. Starting from a clock source reports the clock
pins it reaches and any reached data endpoints, without traversing clock-to-Q
arcs. Clock-gate clock pins are reported and traversal continues through their
explicit clock-pass arcs to downstream clock pins; enable and test-enable
capture pins remain traversal boundaries. A clean clock pin's fanin contains
its clock-source startpoint, preserving equality with :meth:`getLaunchClocks() <najaeda.naja.SNLOccurrence.getLaunchClocks>`.
A clock used as data similarly appears as a ``clock`` startpoint.
Write inputs that also serve as asynchronous
read addresses are reported as captures and also traversed through their read
arcs. Asynchronous read-only addresses/enables are pass-through pins.

To follow a synchronizer chain, call :meth:`getFanoutEndpoints() <najaeda.naja.SNLOccurrence.getFanoutEndpoints>` on each occurrence
in ``registerOutputs``. Do not restart from ``registerClock``: on a multi-bit
register that would expand the whole register and lose bit precision. These
queries expose structure, without classifying synchronizers or protocols.

The consistency contract for data cones is:

* Unioning ``launchClocks`` over fanin records reproduces :meth:`getLaunchClocks() <najaeda.naja.SNLOccurrence.getLaunchClocks>`.
* For a launch pin and a stop pin, forward and backward records agree on
  reachability, ``cells`` and ``direct``. Multiple memory write clocks can
  produce several backward records for the same launch pin.
* Empty launch masks imply only input, blackbox, constant, or unclocked storage
  startpoints.
* Record order and cell sets do not depend on query order. Lists use occurrence
  names for ordering, preserving distinct hierarchical occurrences.

The analysis shares per-node adjacency, boundary information and cell identities
between both walk directions. Each visited node also has a lazy symbolic cone
summary for its direction and ``withCells`` mode. Connectivity-only nodes alias
an existing child summary. Distinct endpoint pins on a shared trunk therefore
reuse its intermediate summary and cached results, even in a different query
order. These summaries retain topology/provenance in O(nodes + arcs) storage;
they do not store an expanded transitive cell set at every intermediate pin.
Summaries survive eviction of materialized query results. If a materialized
result is available for an intermediate summary, evaluation stops there and
combines that cached suffix with the current path's cells and directness.
Overlapping queries therefore reuse both symbolic and evaluated work.

Traversal memoizes summary nodes rather than enumerating paths. Cell unions use
a DAG with shared subexpressions, expanded only for returned records.
Materialized results have a separate bounded cache (65,536 records plus cell
memberships); oversized results are not retained. Thus repeated queries cannot
accumulate an unbounded collection of transitive cell sets. Traversal is linear
in cone nodes/arcs; materializing separate per-result cell sets additionally
costs their provenance and output size. ``withCells=False`` summaries carry
only reachability and directness, without building a cell-union DAG.

For an end-to-end example, save this design as ``crossing.sv``. Exporting the
state bits keeps the example independent of dead-state elimination:

.. code-block:: systemverilog

   module sample(input clka, clkb, in,
                 output reg s, x, f1, f2, y, r, output out);
     always @(posedge clka) s <= in;
     always @(posedge clka) x <= s;
     always @(posedge clkb) f1 <= s;
     always @(posedge clkb) f2 <= f1;
     always @(posedge clkb) y <= f2 & x;
     always @(posedge clkb or negedge s)
       if (!s) r <= 1'b0; else r <= 1'b1;
     assign out = y;
   endmodule

Then run:

.. code-block:: python

   from najaeda import naja
   universe = naja.NLUniverse.create()
   db = naja.NLDB.create(universe)
   top = db.loadSystemVerilog(["crossing.sv"])
   universe.setTopDesign(top)
   for name, port in (("a", "clka"), ("b", "clkb")):
       naja.NLClock.createPrimary(top, name, 10.0, "ns",
                                 [top.getScalarTerm(port)])
   top.analyzeTiming()

   # Count consecutive direct stages in a domain. Memoize shared suffixes.
   # State feedback is reported as undefined depth; no safety verdict is made.
   memo, active = {}, set()
   def depth(outputs, domain):
       best = 0
       for output in outputs:
           key = (output, domain)
           if key in active:
               raise ValueError("state feedback: stage depth is undefined")
           if key not in memo:
               active.add(key)
               following = [edge for edge in output.getFanoutEndpoints(False)
                            if edge["kind"] == "register" and edge["direct"]
                            and edge["captureClocks"] == domain]
               memo[key] = max((1 + depth(edge["registerOutputs"], domain)
                                for edge in following), default=0)
               active.remove(key)
           best = max(best, memo[key])
       return best

   for endpoint in top.getEndpoints():
       launch = endpoint.getLaunchClocks()
       capture = endpoint.getCaptureClocks()
       # Recovery capture domains live in the structural record.
       rows = endpoint.getFaninStartpoints()
       for source in rows:
           stops = [r for r in source["launchPin"].getFanoutEndpoints()
                    if r["endpoint"] == endpoint]
           for stop in stops:
               capture = stop["captureClocks"]
               if launch and capture and launch != capture:
                   stages = (1 + depth(stop["registerOutputs"], capture)
                             if stop["kind"] == "register" else None)
                   print(endpoint, source["launchPin"],
                         "direct=", source["direct"], "depth=", stages)

In the reference design this lists ``f1.D`` from ``s.Q`` (direct, depth 2),
``y.D`` from ``f2.Q`` and ``x.Q`` (each through the AND, depth 1), and the
asynchronous reset of ``r`` from ``s.Q`` (direct, no data-stage depth). The
printed primitive pin is ``RN`` for the active-low reset; clock pins are ``C``.
Names depend on elaboration. Neither the depth nor directness assigns a verdict.

Lifetime and rebuilding
^^^^^^^^^^^^^^^^^^^^^^^

The C++ context is attached to the design, independent of its Python wrapper's
lifetime. Raw Python netlist editing calls invalidate cached analyses, including
clock declarations or waveform changes after analysis. Attempted edits
conservatively invalidate even when they fail or affect unrelated objects.
Queries raise until :meth:`top.analyzeTiming() <najaeda.naja.SNLDesign.analyzeTiming>` is called again. This operation
refreshes DNL, builds and propagates internally, and publishes a replacement
only on success. Earlier domain and analysis-returned occurrence views then
raise. An unsuccessful rebuild leaves the previous cache in place, subject to
normal netlist invalidation. Destroying the design/universe invalidates retained
views, including when a new universe is subsequently created. Analysis is a
transient cache and is not serialized or copied by design cloning.

Caller-created occurrences also retain destruction guards for their referenced
object and path instances. Timing queries raise if those objects were destroyed.
Recreate caller-created hierarchical occurrences after editing, because hierarchy
edits can invalidate their stored paths. Independently returned raw SNL objects
retain their usual ownership rules. Native embedders must not edit SNL behind the binding while using cached
analysis. Analysis retains the GIL because existing raw writers have no common
native read/write lock; it makes no Python callbacks.

Source-register tracing, synchronizer detection, delay/slack calculations and
crossing classification remain outside this initial API.

.. autoclass:: najaeda.naja.SNLClockDomain
   :members:

.. autoexception:: najaeda.naja.NajaCancelled

.. autoexception:: najaeda.naja.SNLTimingCycleError

Attributes
~~~~~~~~~~

Since schema 0.3.0, NajaIF preserves :class:`SNLAttribute <najaeda.naja.SNLAttribute>` values on designs, terms, nets,
bus bits, instances, and instance terminals. Attribute order, duplicate names,
and string/number types survive :meth:`NLDB.dumpNajaIF() <najaeda.naja.NLDB.dumpNajaIF>` / :meth:`NLDB.loadNajaIF() <najaeda.naja.NLDB.loadNajaIF>`.
As in the live SNL model, empty string values and valueless attributes both have
:meth:`hasValue() <najaeda.naja.SNLAttribute.hasValue>` == ``False``. Use the existing high-level :meth:`Instance.get_attributes() <najaeda.netlist.Instance.get_attributes>`, :meth:`Term.get_attributes() <najaeda.netlist.Term.get_attributes>`, :meth:`Net.get_attributes() <najaeda.netlist.Net.get_attributes>` methods
for routine queries; no raw API calls are needed to retain attributes in a
snapshot. Older snapshots must be regenerated from their original inputs.

.. autoclass:: najaeda.naja.SNLAttribute
   :members:
   :undoc-members:
   :inherited-members:

Hierarchy and connectivity
~~~~~~~~~~~~~~~~~~~~~~~~~~

.. autosummary::

   SNLPath
   SNLOccurrence
   SNLEquipotential
   SNLNetComponent
   NLID
   LogicCone

.. autoclass:: najaeda.naja.SNLPath
   :members:
   :undoc-members:
   :inherited-members:

:meth:`SNLOccurrence.getObject() <najaeda.naja.SNLOccurrence.getObject>` returns the referenced net, term, or instance
with its concrete Python type (including :class:`SNLBusNetBit <najaeda.naja.SNLBusNetBit>` and :class:`SNLBusTermBit <najaeda.naja.SNLBusTermBit>`),
or ``None`` for an empty occurrence. Use it to inspect net occurrences in
:meth:`SNLEquipotential.getGraph() <najaeda.naja.SNLEquipotential.getGraph>` nodes, including nodes without leaf pins.
This expert operation is available through the raw API; no high-level wrapper
is needed to inspect a raw equipotential graph.

.. autoclass:: najaeda.naja.SNLOccurrence
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLEquipotential
   :exclude-members: Mode, EdgeKind
   :members:
   :undoc-members:
   :inherited-members:

   Pass :class:`mode=SNLEquipotential.Mode.TraverseAssigns <najaeda.naja.SNLEquipotential.Mode>` to the constructor
   to cross Assign instances and omit their instance terminals.  The
   default is :class:`SNLEquipotential.Mode.Standard <najaeda.naja.SNLEquipotential.Mode>`.

   Experts building hierarchical schematic views can pass ``keep_graph=True``
   independently of ``mode``. :meth:`getGraph() <najaeda.naja.SNLEquipotential.getGraph>` then returns ``(nodes, edges)``;
   otherwise it returns ``None``. Each node is
   ``(net_occurrence, [leaf_inst_term_occurrences], [top_bit_terms])``.
   Nodes follow net discovery order, with the starting net first; leaves and
   terms retain the order of the existing collections. Each crossing is recorded
   once, including crossings that close a cycle. Each edge is
   ``(kind, crossing_occurrence, from_index, to_index)``:

   * :class:`SNLEquipotential.EdgeKind.Port <najaeda.naja.SNLEquipotential.EdgeKind>` uses the non-leaf instance terminal
     occurrence in the parent path, directed from the outer net to the inner net.
   * :class:`SNLEquipotential.EdgeKind.Assign <najaeda.naja.SNLEquipotential.EdgeKind>` uses the assign input instance terminal
     occurrence, directed from input net to output net at the same path. These
     edges appear only in ``TraverseAssigns`` mode.

   Unconnected port or assign sides do not form edges. The graph is derived
   data: retaining it does not change equipotential equality or ordering.
   Copies share an immutable native graph; the returned Python lists are views
   copied from that graph and can be edited without changing it. :meth:`dumpDotFile <najaeda.naja.SNLEquipotential.dumpDotFile>`
   shows net nodes, their leaves and top terms, and labeled crossings when the
   graph is kept. The high-level :class:`najaeda.netlist.Equipotential <najaeda.netlist.Equipotential>` wrapper does
   not yet expose this option; use the raw API for hierarchical routing.

.. autoclass:: najaeda.naja.SNLNetComponent
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.NLID
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.LogicCone
   :members:
   :undoc-members:
   :inherited-members:

Enum-like values
~~~~~~~~~~~~~~~~

.. autosummary::

   SNLTerm.Direction
   SNLNet.Type
   SNLEquipotential.Mode
   SNLEquipotential.EdgeKind
   SNLTermRole
   SNLActiveLevel

.. autoclass:: najaeda.naja.SNLTerm.Direction
   :members:
   :undoc-members:

.. autoclass:: najaeda.naja.SNLNet.Type
   :members:
   :undoc-members:

.. autoclass:: najaeda.naja.SNLEquipotential.Mode
   :members:
   :undoc-members:

.. autoclass:: najaeda.naja.SNLEquipotential.EdgeKind
   :members:
   :undoc-members:

:class:`SNLNet.Type.AssignX <najaeda.naja.SNLNet.Type>` and :class:`SNLNet.Type.AssignZ <najaeda.naja.SNLNet.Type>` represent structural
four-state constants.  Use :meth:`SNLNet.isConstantX() <najaeda.naja.SNLNet.isConstantX>` and
:meth:`SNLNet.isConstantZ() <najaeda.naja.SNLNet.isConstantZ>` to distinguish them; :meth:`isConstant() <najaeda.naja.SNLNet.isConstant>` accepts all
four assign values while the zero and one predicates remain binary-only.

.. autoclass:: najaeda.naja.SNLTermRole
   :members:
   :undoc-members:
   :inherited-members:

.. autoclass:: najaeda.naja.SNLActiveLevel
   :members:
   :undoc-members:
   :inherited-members:

Module functions
~~~~~~~~~~~~~~~~

.. autosummary::

   getOrCreateALDFF
   getOrCreateAsyncSetResetDFF
   getOrCreateWordBitwiseGate
   getVersion
   getGitHash
   getContentHashVersion
   getContentHashAttributeNames
   getContentHashPropertyNames
   snapshotManifest
   setLogLevel
   addLogFile
   clearLogSinks
   add_log_callback
   remove_log_callback
   set_console_logging
   installLoggingHandler
   log
   logInfo
   logWarn
   logCritical
   intentAvailable
   intentDescribe
   liveCompilation
   astSymbolOf
   snlObjectsOf
   intentParametersOf
   intentTypeOf
   intentPackageMember

.. autofunction:: najaeda.naja.getContentHashVersion

.. autofunction:: najaeda.naja.getContentHashAttributeNames

.. autofunction:: najaeda.naja.getContentHashPropertyNames

.. autofunction:: najaeda.naja.getOrCreateWordBitwiseGate

.. autofunction:: najaeda.naja.getOrCreateALDFF

.. autofunction:: najaeda.naja.getOrCreateAsyncSetResetDFF

.. autofunction:: najaeda.naja.getVersion
.. autofunction:: najaeda.naja.getGitHash

CMake and root source Bazel builds report the checkout's abbreviated Git
revision through :func:`getGitHash() <najaeda.naja.getGitHash>`. Bazel collects it before build actions and
configures the version header with hermetic Python. Source archives without
Git use ``unknown`` unless an explicit fallback identity is supplied. Dependency
builds use their module-derived producer identity, never the consuming project's
workspace identity. Matching source builds can exchange snapshots when their
producer and primitive-layout identities agree; semantic intent still requires
source re-elaboration after cold reload.

:func:`snapshotManifest(path) <najaeda.naja.snapshotManifest>` reads only a snapshot's ``snl.mf`` manifest;
it does not load the Cap'n Proto payload or create an :class:`NLUniverse <najaeda.naja.NLUniverse>`.  It
returns the schema version and the Naja producer version / Git hash.  At
present, loading a snapshot requires an exact match of both producer
values with the reader build; regenerate snapshots after changing builds.
The manifest also records ``D <db0-library-id-version>``. Loading requires
this canonical primitive library ID layout to match the reader; snapshots
without this record use the legacy layout and must be regenerated. This
layout version is independent of the wire schema version owned by ``naja-if``.

.. autofunction:: najaeda.naja.snapshotManifest
.. autofunction:: najaeda.naja.setLogLevel
.. autofunction:: najaeda.naja.addLogFile

**Native logging callbacks**

:func:`add_log_callback(fn, level="info") <najaeda.naja.add_log_callback>` registers a callable and returns an integer
handle. The callable receives ``fn(level, message)`` synchronously on the native
logging thread, with the GIL acquired. ``message`` is the formatted payload,
without timestamps, logger names or other pattern fields. Level names are
``trace``, ``debug``, ``info``, ``warning``, ``error`` and ``critical``; the minimum
level also accepts ``warn`` and ``off``, as with :func:`log() <najaeda.naja.log>`. The global
:func:`setLogLevel() <najaeda.naja.setLogLevel>` filter still applies before individual sink thresholds.

:func:`remove_log_callback(handle) <najaeda.naja.remove_log_callback>` stops delivery and releases the callable.
Unknown handles are ignored. A call already executing may finish; a callback
may remove itself. :func:`clearLogSinks() <najaeda.naja.clearLogSinks>` also unregisters callbacks and restores
the default console sink. Keep callbacks short and dispatch UI work to the UI
thread yourself. Exceptions are reported through ``sys.unraisablehook`` using
``PyErr_WriteUnraisable`` and do not interrupt native loading. Callback delivery
is suppressed for nested logs and for messages sent by Python through :func:`log() <najaeda.naja.log>`,
:func:`logInfo() <najaeda.naja.logInfo>`, :func:`logWarn() <najaeda.naja.logWarn>` or :func:`logCritical() <najaeda.naja.logCritical>`, preventing feedback loops.

:func:`set_console_logging(False) <najaeda.naja.set_console_logging>` disables native console sinks while preserving
callbacks and file sinks. ``True`` restores one console sink at its default
``info`` threshold. Console logging is enabled by default. Console output follows
the current standard-output destination, including redirection after logger
creation on Windows.

Experts can use callbacks directly to integrate with an application UI. For
standard Python logging, use :func:`najaeda.forward_native_logging` instead.

.. autofunction:: najaeda.naja.add_log_callback
.. autofunction:: najaeda.naja.remove_log_callback
.. autofunction:: najaeda.naja.set_console_logging

.. autofunction:: najaeda.naja.clearLogSinks
.. autofunction:: najaeda.naja.installLoggingHandler
.. autofunction:: najaeda.naja.log
.. autofunction:: najaeda.naja.logInfo
.. autofunction:: najaeda.naja.logWarn
.. autofunction:: najaeda.naja.logCritical
.. autofunction:: najaeda.naja.intentAvailable
.. autofunction:: najaeda.naja.intentDescribe
.. autofunction:: najaeda.naja.liveCompilation
.. autofunction:: najaeda.naja.astSymbolOf
.. autofunction:: najaeda.naja.snlObjectsOf
.. autofunction:: najaeda.naja.intentParametersOf
.. autofunction:: najaeda.naja.intentTypeOf
.. autofunction:: najaeda.naja.intentPackageMember

Memory reset roles
------------------

For DB0 ``naja_mem__*`` primitives and other designs with a memory interface,
:meth:`SNLBitTerm.getRole() <najaeda.naja.SNLBitTerm.getRole>` reports :class:`SNLTermRole.SyncReset <najaeda.naja.SNLTermRole>` for synchronous
resets and :class:`SNLTermRole.AsyncReset <najaeda.naja.SNLTermRole>` for asynchronous resets. Both satisfy
:meth:`isReset() <najaeda.naja.SNLBitTerm.isReset>`; synchronous resets also satisfy :meth:`isSyncReset() <najaeda.naja.SNLBitTerm.isSyncReset>`.
:meth:`getResetActiveLevel() <najaeda.naja.SNLBitTerm.getResetActiveLevel>` returns :class:`SNLActiveLevel.Low <najaeda.naja.SNLActiveLevel>` for either active-low
reset mode and :class:`SNLActiveLevel.High <najaeda.naja.SNLActiveLevel>` for either active-high mode. With no
reset enabled, the reset pin has role ``Other`` and active level ``NA``.
The same queries on :class:`SNLInstTerm <najaeda.naja.SNLInstTerm>` follow the model's bit term.

DB0 memory parameters ``RST_ENABLE``, ``RST_ASYNC``, ``RST_ACTIVE_LOW``,
``INIT_ENABLE``, and ``MULTI_CLOCK`` (when present) have Boolean type, as does
``SIGNED`` on DB0 division/remainder models. Their canonical values are the
strings ``"0"`` and ``"1"``. Verilog export emits numeric flags for DB0
primitives, while Boolean parameters on ordinary models retain the existing
``"FALSE"``/``"TRUE"`` string convention.

Word-level operator predicates
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

:meth:`SNLDesign.isAddSub() <najaeda.naja.SNLDesign.isAddSub>` identifies NLDB0 addition and subtraction models;
:meth:`isSubtract() <najaeda.naja.SNLDesign.isSubtract>` distinguishes subtraction. :meth:`isMultiply() <najaeda.naja.SNLDesign.isMultiply>`, :meth:`isShift() <najaeda.naja.SNLDesign.isShift>`,
and :meth:`isDivMod() <najaeda.naja.SNLDesign.isDivMod>` identify multiplication, shifts, and division/modulo.
:meth:`isShiftRight() <najaeda.naja.SNLDesign.isShiftRight>` and :meth:`isShiftArithmetic() <najaeda.naja.SNLDesign.isShiftArithmetic>` expose shift direction and
arithmetic mode. All seven return booleans and return ``False`` for unrelated
models, including Liberty cells, gates, blackboxes, and hierarchical designs.
The shift-detail predicates also return ``False`` for invalid shift metadata.

Use the raw predicates when a viewer needs shift direction or arithmetic mode.
For instance classification, the high-level API provides :meth:`Instance.is_add() <najaeda.netlist.Instance.is_add>`,
:meth:`is_sub() <najaeda.netlist.Instance.is_sub>`, :meth:`is_mul() <najaeda.netlist.Instance.is_mul>`, :meth:`is_shift() <najaeda.netlist.Instance.is_shift>`, and :meth:`is_divmod() <najaeda.netlist.Instance.is_divmod>`.
:meth:`is_add() <najaeda.netlist.Instance.is_add>` excludes subtraction.

Explicit arithmetic lowering
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Use the raw :meth:`SNLDesign.lowerArithmetic() <najaeda.naja.SNLDesign.lowerArithmetic>`
method when a binary analysis requires individual carry nets or partial
products. Call it after loading and before creating a DNL view. For example,
``replaced = top.lowerArithmetic()`` replaces reachable DB0 add, subtract
and multiply instances with full adders, single-bit gates and wiring. It
returns the number of instances replaced. A second call returns zero.

This is an in-place edit to each reachable design, including models shared
with other hierarchies. Handles to replaced instances and their pins become
invalid. Save a snapshot first if you need both representations. The pass
assumes binary signals and rejects disconnected inputs and explicit X/Z
operands before making changes. It does not preserve four-state propagation.
The high-level instance API provides operator queries. Use the raw design
for this hierarchy-wide edit.

Gate predicates and truth-table errors
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

:meth:`SNLDesign.isConst0() <najaeda.naja.SNLDesign.isConst0>`, :meth:`isConst1() <najaeda.naja.SNLDesign.isConst1>`, :meth:`isConst() <najaeda.naja.SNLDesign.isConst>`, :meth:`isInv() <najaeda.naja.SNLDesign.isInv>`,
:meth:`isBuf() <najaeda.naja.SNLDesign.isBuf>`, and the gate-family predicates return ``False`` when a model
has per-output truth tables instead of a single truth table (for example,
a full adder). :meth:`getTruthTable() <najaeda.naja.SNLDesign.getTruthTable>` requires a single truth table; native
errors raise ``RuntimeError`` with the native diagnostic preserved.
Use :meth:`getTruthTableByOutputID() <najaeda.naja.SNLDesign.getTruthTableByOutputID>` to query an individual output. Its native
errors also raise ``RuntimeError``.


:meth:`SNLDesign.getGatePolarity() <najaeda.naja.SNLDesign.getGatePolarity>` recognizes AND, NAND, OR, NOR, XOR and XNOR
functions with optional input inversions. It returns ``None`` or
``(type_name, inverted_inputs)``, where ``type_name`` is ``"and"``, ``"nand"``,
``"or"``, ``"nor"``, ``"xor"`` or ``"xnor"`` and ``inverted_inputs`` is a list
of :class:`SNLBitTerm <najaeda.naja.SNLBitTerm>` objects in design input-term order. The existing
:meth:`isAnd() <najaeda.naja.SNLDesign.isAnd>` / :meth:`isNand() <najaeda.naja.SNLDesign.isNand>` / :meth:`isOr() <najaeda.naja.SNLDesign.isOr>` / :meth:`isNor() <najaeda.naja.SNLDesign.isNor>` / :meth:`isXor() <najaeda.naja.SNLDesign.isXor>` / :meth:`isXnor() <najaeda.naja.SNLDesign.isXnor>`
predicates remain strict and do not recognize inverted-input variants.

For AND/NAND/OR/NOR with two through six inputs, this query uses
:meth:`getInvertedInputGate() <najaeda.naja.SNLDesign.getInvertedInputGate>` as described below. Other supported
forms retain the minimum-bubble choice, preferring an inverted output on ties.
Parity functions return XOR or XNOR with an empty list. Generic gate tables also
return an empty list. The query returns ``None`` for missing or multiple truth
tables, sequential cells, parameter-dependent tables, fewer than two inputs, and
functions outside these six families (unused inputs are ignored for bounded
AND/NAND/OR/NOR tables).

:meth:`SNLDesign.getInvertedInputGate() <najaeda.naja.SNLDesign.getInvertedInputGate>` returns ``None`` or
``(type_name, inverted_inputs)``, restricted to ``"and"``, ``"nand"``, ``"or"``
and ``"nor"``. It uses the same C++ modeling query as native clients. The Liberty
loader records literal AND/OR chains (including input negations and an optional
output negation), after checking the result against the truth table. For example,
``!(!P*Q)`` is NAND with ``[P]``, ``!(P+!Q)`` is NOR with ``[Q]``, and
``!(!P*!Q)`` remains NAND with ``[P, Q]``. Input names have no role in detection.
The recorded form survives NajaIF save/load, including in a fresh process.

Without recorded intent, a truth table with a single one gives AND with bubbles
on the zero bits of that row, or NOR with bubbles on its one bits. A single zero
gives NAND with bubbles on the zero bits, or OR with bubbles on its one bits.
The form with fewer bubbles wins; ties choose AND/NAND. Thus a directly constructed
``P*!Q`` returns ``("and", [Q])``. Row bits enumerate the set dependency-mask
positions in flat-term order; the returned terms follow that order. Plain gates
return an empty inverted-input list, and the existing exact-gate predicates are
unchanged. Missing/multiple tables or outputs, sequential cells,
parameter-dependent tables, non-input dependencies, generic tables, tables
outside two through six inputs, XOR, AO/OA and mux functions return ``None``.

:meth:`SNLBitTerm.isInvertedInput() <najaeda.naja.SNLBitTerm.isInvertedInput>` and
:meth:`SNLInstTerm.isInvertedInput() <najaeda.naja.SNLInstTerm.isInvertedInput>` test membership in this query's
inverted-input list. Output pins return ``False``. Experts should use these raw
queries to select schematic symbols and bubbles; there is currently no high-level
:mod:`najaeda.netlist <najaeda.netlist>` wrapper.


Mux inputs
----------

:meth:`SNLDesign.isMux() <najaeda.naja.SNLDesign.isMux>` recognizes built-in
``mux2`` models of any width and single-output truth tables implementing a
2:1 mux in any input order. The table dependencies identify the actual pins.

:meth:`SNLBitTerm.isMuxSelect() <najaeda.naja.SNLBitTerm.isMuxSelect>` and
:meth:`SNLInstTerm.isMuxSelect() <najaeda.naja.SNLInstTerm.isMuxSelect>` return
``True`` only for the select bit of a recognized mux. For schematic labels or
connectivity analysis, use the raw :meth:`SNLDesign.getMuxInputs() <najaeda.naja.SNLDesign.getMuxInputs>`
to get ``(select, data0, data1)`` or ``None`` for a non-mux. Each data list contains
the bits selected at the corresponding select value, in output bit order.
The high-level lowering efficiency report uses these roles automatically.


Language-neutral source references
----------------------------------

:class:`SNLDesign <najaeda.naja.SNLDesign>` and all ``SNLDesignObject`` subclasses (instances, nets, terms and
bits) expose the following expert APIs. These require no retained source or AST.

.. list-table:: Source reference methods
   :header-rows: 1

   * - Method
     - Contract
   * - :meth:`hasSourceReferences() <najaeda.naja.SNLDesign.hasSourceReferences>`
     - Allocation-free presence check for a declaration, origins or a statement.
   * - :meth:`getSourceDeclaration() <najaeda.naja.SNLDesign.getSourceDeclaration>`
     - Reference for this object's declaration, or ``None``.
   * - :meth:`getSourceOrigins() <najaeda.naja.SNLDesign.getSourceOrigins>`
     - List of upstream references, in insertion order.
   * - ``getSourceStatement()`` (design objects only)
     - ``(kind, reference)`` of the source statement the object was built from, or ``None``.

A reference is ``((file, line, column, end_line, end_column), provider, language,
representation)``. All identifiers are strings; empty strings mean unknown.
Lines and columns fit unsigned 32-bit integers (maximum 4,294,967,295). Coordinates
are one-based byte positions with inclusive ends; zero means unknown. Paths are
kept verbatim, and language/representation are never inferred from a path or src
attribute. References are populated by native loaders and are read-only in Python.
For example::

   declaration = gate.getSourceDeclaration()
   origins = gate.getSourceOrigins()

The instance's declaration identifies its instantiation; query
:meth:`instance.getModel().getSourceDeclaration() <najaeda.naja.SNLInstance.getModel>` for its model definition.
:meth:`hasSourceLoc() <najaeda.naja.SNLDesign.hasSourceLoc>` and :meth:`getSourceLoc() <najaeda.naja.SNLDesign.getSourceLoc>` retain their independent legacy meaning;
new roles neither reclassify nor overwrite that slot. SystemVerilog loading
dual-writes the legacy slot and typed declarations for module definitions, ports,
named signals and source instantiations; lowered logic gets origins labelled
``slang`` / ``systemverilog`` / ``rtl``. Retaining an AST is optional.
VHDL loading populates the same roles, labelled ``naja-vhdl`` / ``vhdl`` /
``rtl``. Designs point to entity declarations; their origins identify architecture
bodies. Explicit instances point to instantiations, and generated logic points
to expressions or processes. High-level query wrappers are documented in
:doc:`api`. Python does not expose source metadata mutation APIs.

References are deep-copied by supported SNL clones and preserved by NajaIF,
including bus-term bits and instance terminals. Legacy locations remain
independent from declarations and origins after loading. Metadata-enabled
Verilog export does not synthesize source-reference carriers from declarations,
origins, bus-bit references, or instance-terminal references. Use NajaIF for source
metadata persistence. Existing raw attributes are exported normally, and legacy
source locations retain their established compact/verbose export behavior.

Source statements
~~~~~~~~~~~~~~~~~

A loader records, on every instance it builds from one source statement, the
same ``(kind, reference)`` pair: the reference spans the whole statement, and
``kind`` says what the statement is (an empty string means unknown). The
instances of a design built from one statement are those with equal statements,
so a tool can gather the gates lowered from one assignment without comparing
the ranges of their sub-expression origins. Statements are recorded per design:
two instances of a module share its statements, and a tool scopes them to the
instance path itself. Both HDL loaders record continuous assignments, with the
language-neutral kind ``continuous_assignment``: SystemVerilog ``assign``
statements and net declaration assignments, and VHDL concurrent signal
assignments outside processes. Assignments inside procedural blocks and
processes are not recorded yet. An instance shared by several statements keeps
the first one. For example::

   statement = gate.getSourceStatement()
   if statement:
       kind, ((file, line, column, end_line, end_column), provider, language, _) = statement

Statements are preserved by NajaIF (schema revision 0.4.0) and supported clones.
No high-level ``najaeda.netlist`` wrapper is provided yet: the raw query is meant
for tools that group lowered logic, such as schematic viewers.

Custom source-reference attributes have no special import or export handling.
Native loaders populate the source queries used by viewers such as naja-schematic.


Source coordinate width
~~~~~~~~~~~~~~~~~~~~~~~

Both legacy :meth:`getSourceLoc() <najaeda.naja.SNLDesign.getSourceLoc>` and new source-reference ranges support 32-bit
columns; their Python tuple shapes are unchanged. Native C++ consumers must
rebuild for the widened ``SNLSourceLoc`` layout. SystemVerilog loading and
legacy source-location Verilog export preserve columns above 65,535.

NajaIF schemas since 0.2.0 preserve the full coordinate width;
the original 16-bit fields retain their wire types. The manifest revision is
now sourced from naja-if. Snapshot loading still requires an exact schema and
producer match, so snapshots from earlier revisions must be regenerated.


Source presence and legacy population
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Use :meth:`object.hasSourceReferences() <najaeda.naja.SNLDesign.hasSourceReferences>` to compute viewer source-availability flags
without constructing reference tuples or lists. It checks declarations and
origins. The independent legacy location is excluded.
This matches C++ ``SNLRTLInfos::hasSourceReferences()``.
The check concerns the queried object; it does not traverse descendants or fall
back from an instance to its model definition.

Source locations and references are populated by native loaders and restored
from NajaIF. Python exposes query methods only.


Term-role compatibility
~~~~~~~~~~~~~~~~~~~~~~~

Raw :class:`SNLBitTerm <najaeda.naja.SNLBitTerm>` (scalar terms and bus bits) and :class:`SNLInstTerm <najaeda.naja.SNLInstTerm>` expose canonical
camelCase predicates such as :meth:`isClock() <najaeda.naja.SNLBitTerm.isClock>` and :meth:`isAsyncReset() <najaeda.naja.SNLBitTerm.isAsyncReset>`. The pre-0.7.29
snake_case spellings remain compatibility aliases: :meth:`is_clock <najaeda.naja.SNLBitTerm.is_clock>`, :meth:`is_async_reset <najaeda.naja.SNLBitTerm.is_async_reset>`,
:meth:`is_async_set <najaeda.naja.SNLBitTerm.is_async_set>`, :meth:`is_sync_reset <najaeda.naja.SNLBitTerm.is_sync_reset>`, :meth:`is_sync_set <najaeda.naja.SNLBitTerm.is_sync_set>`, :meth:`is_reset <najaeda.naja.SNLBitTerm.is_reset>`, :meth:`is_enable <najaeda.naja.SNLBitTerm.is_enable>`,
:meth:`is_data <najaeda.naja.SNLBitTerm.is_data>`, :meth:`is_data_input <najaeda.naja.SNLBitTerm.is_data_input>` and :meth:`is_data_output <najaeda.naja.SNLBitTerm.is_data_output>`. New raw callers should use
camelCase. Each alias emits ``DeprecationWarning`` and will be removed in a
future release; no removal version is scheduled. Python normally hides this
warning in imported code; use ``-Wd`` to display it. The high-level ``Term`` API
keeps its snake_case convention and is not deprecated.

User and auto black boxes
~~~~~~~~~~~~~~~~~~~~~~~~~

:meth:`isBlackBox() <najaeda.naja.SNLDesign.isBlackBox>` is true for both kinds of black box, which
:meth:`isUserBlackBox() <najaeda.naja.SNLDesign.isUserBlackBox>` and :meth:`isAutoBlackBox() <najaeda.naja.SNLDesign.isAutoBlackBox>` tell apart.
A user black box is a module the design declares, with its ports and their
directions, and no contents. An auto black box is what a loader creates, with
``blackbox_unknown_modules=True``, for an instance of a module nothing
defines. The structural Verilog loader infers the widths of named terms from
their connections, including whole buses, slices, and concatenations, and
leaves their direction ``SNLTerm.Direction.Undefined`` (a term tied to a
constant becomes an input). Tools that draw or traverse such a netlist should
check for it rather than read ``Undefined`` as an input.

For an auto black box, ``getParameter()`` exposes parameters inferred from
named overrides. Their defaults are unknown, and ``getInstParameter()``
returns any override on the selected instance. The Verilog dumper uses
placeholder defaults when it emits the inferred module as a stub. A port-only
module with literal ``parameter`` declarations in its body loads as a user
black box with those declared defaults.

Structural Verilog provenance
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

:meth:`NLDB.loadGateLevelVerilog(files, keep_assigns=True, blackbox_unknown_modules=False,
preprocess_enabled=False, conflicting_design_name_policy=None,
yosys_source_attributes=False) <najaeda.naja.NLDB.loadGateLevelVerilog>` appends an explicit Yosys provenance option.
Existing positional arguments keep their meanings. Use the high-level
:class:`GateLevelVerilogConfig(yosys_source_attributes=True) <najaeda.netlist.GateLevelVerilogConfig>` for normal loading workflows.
Experts can use the raw option with :meth:`getSourceDeclaration() <najaeda.naja.SNLDesign.getSourceDeclaration>` and
:meth:`getSourceOrigins() <najaeda.naja.SNLDesign.getSourceOrigins>` directly; no extra high-level source wrapper is needed.

Unpreprocessed structural inputs populate declarations (provider
``naja-verilog``, language ``verilog``, unknown representation) without touching
the legacy source slot. Instance declarations and model header declarations
remain separate. With the option enabled, string ``src`` attributes add ordered,
exactly deduplicated Yosys origins. Their language and representation remain
empty strings; generic attributes are opaque by default. Numeric suffixes are
parsed after the last colon; absent/zero coordinates remain unknown, invalid or
overflowing entries warn and are skipped independently. Raw attribute values
remain available unchanged. See :doc:`loading` for span and persistence limits.

Decomposed clock gates
~~~~~~~~~~~~~~~~~~~~~~

Clock gates remain ordinary latch, inverter, OR and AND instances in the SNL
netlist. HDL loading does not fuse them into a composite primitive or specialize
wrappers according to clock use. The raw ``SNLDesign.isClockGate()`` predicate
has been removed; inspect unit primitive models through the ordinary APIs.
Snapshots containing the retired composite primitive must be regenerated from
the source HDL.

Timing analysis recognizes supported low-phase latch-and-AND compositions
without modifying the netlist. It propagates clocks through the AND path and
reports the latch data input as a clock-gating capture boundary. Functional and
test enables remain connected through their explicit OR logic.


Loader progress and cancellation
--------------------------------

:meth:`NLDB.loadGateLevelVerilog <najaeda.naja.NLDB.loadGateLevelVerilog>`, :meth:`NLDB.loadSystemVerilog <najaeda.naja.NLDB.loadSystemVerilog>`, :meth:`NLDB.loadVHDL <najaeda.naja.NLDB.loadVHDL>`,
:meth:`NLDB.loadLibertyPrimitives <najaeda.naja.NLDB.loadLibertyPrimitives>` and static :meth:`NLDB.loadNajaIF <najaeda.naja.NLDB.loadNajaIF>` accept
``progress=None`` or a callable receiving ``stage``, ``detail``, ``current`` and
``total`` as keyword arguments. The callback runs on the loading thread with
the GIL acquired. Returning ``False`` raises :exc:`naja.NajaCancelled <najaeda.naja.NajaCancelled>`, a public
``RuntimeError`` subclass. Callback exceptions propagate unchanged. Partially
loaded databases are safe to destroy, but cancellation does not roll back work.
See :doc:`loading` for stage order, units, throttling and threading restrictions.
The corresponding high-level ``netlist.load_*`` wrappers support this contract;
experts need the raw API only when managing a particular database directly.

General term active levels
~~~~~~~~~~~~~~~~~~~~~~~~~~

:meth:`SNLBitTerm.getActiveLevel() <najaeda.naja.SNLBitTerm.getActiveLevel>` returns the level stored by
:meth:`setRole(role, active_level) <najaeda.naja.SNLBitTerm.setRole>` for any role, including ``ScanEnable`` and
``Enable``. :meth:`SNLInstTerm.getActiveLevel() <najaeda.naja.SNLInstTerm.getActiveLevel>` resolves instance parameter role
tables and falls back to the model term's level for omitted entries.
:meth:`getResetActiveLevel() <najaeda.naja.SNLBitTerm.getResetActiveLevel>` retains its reset/set-only behavior and returns
:attr:`SNLActiveLevel.NA <najaeda.naja.SNLActiveLevel.NA>` for other roles. Use these raw methods when inspecting
primitive modeling; no high-level wrapper is required to read this metadata.

Liberty loading recognizes scan roles from ``nextstate_type`` and from
``test_cell`` pin ``signal_type`` attributes. Test groups supply metadata only;
they never replace functional terms, sequential models or timing arcs.
A ``test_scan_in_inverted`` test-cell pin is reported with a warning and contributes no scan role.
Disagreeing scan roles are cleared with a warning. For metadata-identified scan
muxes, the functional next-state model determines the scan-enable active level,
including muxes that invert both data branches. Uncheckable muxes retain their
roles with level ``NA`` and a warning. Pin names never infer scan roles.

Written combinational functions
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

:meth:`SNLBitTerm.getFunction() <najaeda.naja.SNLBitTerm.getFunction>` returns
``None`` or the library's written Boolean expression. Boolean constants are
Python ``bool`` values; other nodes are ``("term", input_term)``,
``("not", expression)``, or ``("and"|"or"|"xor", operand, operand, ...)``.
Associative operators are flattened in operand order. Negations (including
double negations), constants, and mixed operators retain their written structure.
Sequential outputs return ``None``; use
:meth:`SNLDesign.getSequentialModel() <najaeda.naja.SNLDesign.getSequentialModel>`
for their output expressions.

:meth:`SNLBitTerm.setFunction(expr) <najaeda.naja.SNLBitTerm.setFunction>` accepts
that tuple representation, or a string using the sequential setters' Boolean
parser. It requires an output of a leaf, non-sequential design and an existing
truth table for that output. Every term must be an input of the same design;
state nodes and parameter-driven tables are rejected. Evaluation must agree
with every truth-table row, including inputs omitted from a reduced table.
The expression describes the table and never replaces it. Setting a function
does not alter combinational dependency queries or explicit timing arcs. Invalid expressions
raise ``RuntimeError``. For example, experts building a primitive directly can
call ``cell.setTruthTable(8)`` followed by
``output.setFunction(("and", ("term", p), ("term", q)))`` for two input pins.
High-level users loading Liberty obtain these expressions automatically; a
high-level setter is unnecessary for this primitive-modeling operation.

Written functions are retained in memory only and are not stored in NajaIF
snapshots. Load the Liberty library to obtain them again. Existing truth-table
snapshot behavior is unchanged.

Word comparisons
----------------

SV and VHDL loading retain binary equality and ordering as canonical NLDB0
primitives: ``naja_eq`` and ``naja_lt``. Both have equally sized ``A`` and ``B``
inputs, a scalar ``Y`` output, and a ``WIDTH`` parameter. ``naja_lt`` additionally
has ``SIGNED`` for two's-complement ordering. Frontends apply their own operand
sizing before creating a comparison. Other relations use operand swapping and
inversion; SV wildcard comparisons retain their specialized handling.

Expert users inspecting raw models can call ``SNLDesign.isCompare()``,
``isEquality()`` and ``isSignedCompare()``. No high-level wrapper is required
for loading or dumping these operators. Formal consumers use the per-output
modeling metadata to obtain the operation, width, signedness and ordered input
dependencies; the supplied Verilog models also preserve comparison operators
for downstream synthesis. NajaIF snapshots preserve the canonical models.

Adder-cell recognition
~~~~~~~~~~~~~~~~~~~~~~

:meth:`SNLDesign.getAdderCell() <najaeda.naja.SNLDesign.getAdderCell>` returns
``None`` or a dictionary with ``kind`` (``"half"`` or ``"full"``),
``inputs`` (raw terms in design input-term order), ``sum``, ``sum_inverted``,
``carry``, and ``carry_inverted``. Recognition uses both output truth tables,
so equivalent Liberty carry expressions produce the same result. Output
pins may be declared in either order, and either output may be complemented.
It also recognizes the built-in full-adder primitive.

A match requires two scalar outputs with independent, non-parameter truth
tables and two or three inputs, all used by both functions. Sequential cells
and cells with extra unused inputs do not match. The sum must be parity and
the carry AND2 or three-input majority, up to output complementation.
Input inversions are not recognized. Extending this would require checking
a shared input-inversion mask against both functions and exposing the input
polarities in the result. This raw query is useful to schematic viewers and
experts inspecting primitive libraries; existing gate predicates and
``getGatePolarity()`` retain their behavior.
