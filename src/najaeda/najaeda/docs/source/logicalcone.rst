Logical Cone Class
==================

Logical Cone Overview
---------------------

``naja.LogicCone`` builds the combinational fan-in or fan-out cone of a
net-component occurrence.  The result is a rooted DAG whose internal nodes are
crossed leaf-cell occurrences and whose frontier contains sequential term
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
An instance reached through both sequential and combinational paths is shared
as one ``"internal"`` node and is omitted from ``getLeaves()``. A term with
sequential timing and no combinational continuation produces a ``"flop"``
node when its instance has no crossed combinational path in this cone.
