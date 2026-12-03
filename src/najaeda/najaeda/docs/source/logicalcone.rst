Logical Cone Class
==================

Logical Cone Overview
---------------------

``naja.LogicCone`` builds the combinational fan-in or fan-out cone of a
net-component occurrence.  The result is a rooted DAG whose internal nodes are
encountered bit-term occurrences and whose frontier contains sequential term
boundaries, top-level ports, and opaque black boxes. Traversal follows the
encountered term's combinational arcs, even when its cell also has sequential
timing. For example, a clock-gating cell's combinational clock path is crossed
while its sequential control paths stop.

Python API
----------

Construct a cone with ``LogicCone(start, direction)``.  ``start`` is one
``SNLOccurrence`` referencing a scalar term, one bit of a bus, or a bus term.
A bus-term start builds one shared cone for all of its bits.  Direction is
``LogicCone.FanIn`` or ``LogicCone.FanOut``.

``getNodes()``, ``getRoot()``, and ``getLeaves()`` return node tuples:

``(node_id, occurrence, kind, next_ids, prev_ids)``

Kinds are ``"root"``, ``"internal"``, ``"flop"``, ``"ports"``, and
``"blackbox"``.  Edges point away from the root toward the cone frontier.
Internal, flop, and blackbox nodes carry ``SNLInstTerm`` occurrences. Two
encountered terms of the same instance are distinct nodes; repeated visits to
that same term occurrence share one node. Thus a registered output remains a
``"flop"`` leaf even when another output of that instance is crossed through
an ``"internal"`` node. Independent combinational outputs also retain separate
paths. Hierarchy paths distinguish repeated occurrences of a shared model.

For those nodes, retrieve the owning instance with::

    inst_term = occurrence.getInstTerm()
    instance = inst_term.getInstance()

This replaces the previous instance-occurrence payload: callers should use
``getInstTerm()`` rather than ``getInstance()`` directly on the occurrence.
The tuple shape is unchanged. Node counts now count encountered terms, so one
cell can contribute several nodes. Count unique instance occurrences explicitly
when a cell count is needed, including the hierarchy path in the identity.

Root occurrences retain the supplied start; port frontier nodes carry bit-term
occurrences. A bus root groups its bit roots. Bus results merge in bit-declaration
order, giving the same node IDs and adjacency order across worker schedules.

The graph remains compact: an edge to the next encountered term crosses the
current term's selected combinational dependency and its connected net. It does
not materialize every intermediate input/output pin or every hierarchy port.
Sequential clock relationships classify boundaries and are never traversed.
