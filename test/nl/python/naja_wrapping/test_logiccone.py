# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

import unittest

import naja


class LogicConeTest(unittest.TestCase):
  def setUp(self):
    universe = naja.NLUniverse.create()
    db = naja.NLDB.create(universe)
    designs = naja.NLLibrary.create(db, "designs")
    primitives = naja.NLLibrary.createPrimitives(db, "primitives")
    self.primitives = primitives

    flop = naja.SNLDesign.createPrimitive(primitives, "DFF")
    self.d = naja.SNLScalarTerm.create(
      flop, naja.SNLTerm.Direction.Input, "D")
    clock = naja.SNLScalarTerm.create(
      flop, naja.SNLTerm.Direction.Input, "CK")
    self.q = naja.SNLScalarTerm.create(
      flop, naja.SNLTerm.Direction.Output, "Q")
    naja.SNLDesign.addInputsToClockArcs(self.d, clock)
    naja.SNLDesign.addClockToOutputsArcs(clock, self.q)

    gate = naja.SNLDesign.createPrimitive(primitives, "AND2")
    self.i0 = naja.SNLScalarTerm.create(
      gate, naja.SNLTerm.Direction.Input, "I0")
    self.i1 = naja.SNLScalarTerm.create(
      gate, naja.SNLTerm.Direction.Input, "I1")
    self.o = naja.SNLScalarTerm.create(
      gate, naja.SNLTerm.Direction.Output, "O")
    naja.SNLDesign.addCombinatorialArcs([self.i0, self.i1], self.o)

    self.top = naja.SNLDesign.create(designs, "TOP")
    self.top_input = naja.SNLScalarTerm.create(
      self.top, naja.SNLTerm.Direction.Input, "IN")
    self.top_output = naja.SNLScalarTerm.create(
      self.top, naja.SNLTerm.Direction.Output, "OUT")
    self.upstream = naja.SNLInstance.create(
      self.top, flop, "upstream")
    self.gate = naja.SNLInstance.create(self.top, gate, "gate")
    self.downstream = naja.SNLInstance.create(
      self.top, flop, "downstream")

    q_net = naja.SNLScalarNet.create(self.top, "q")
    self.upstream.getInstTerm(self.q).setNet(q_net)
    self.gate.getInstTerm(self.i0).setNet(q_net)
    input_net = naja.SNLScalarNet.create(self.top, "input")
    self.top_input.setNet(input_net)
    self.gate.getInstTerm(self.i1).setNet(input_net)
    result_net = naja.SNLScalarNet.create(self.top, "result")
    self.gate.getInstTerm(self.o).setNet(result_net)
    self.downstream.getInstTerm(self.d).setNet(result_net)
    self.top_output.setNet(result_net)

  def tearDown(self):
    if naja.NLUniverse.get():
      naja.NLUniverse.get().destroy()

  def test_fanin_and_fanout(self):
    start = naja.SNLOccurrence(self.downstream.getInstTerm(self.d))
    fanin = naja.LogicCone(
      start, direction=naja.LogicCone.FanIn)
    self.assertEqual(naja.LogicCone.FanIn,
                     fanin.getDirection())
    self.assertEqual(4, fanin.getNodeCount())
    self.assertEqual(2, len(fanin.getLeaves()))
    self.assertEqual(
      {"flop", "ports"}, {node[2] for node in fanin.getLeaves()})

    nodes = fanin.getNodes()
    for _, occurrence, kind, _, _ in nodes:
      if kind in ("internal", "flop", "blackbox"):
        self.assertFalse(occurrence.isInstanceOccurrence())
        self.assertIsNotNone(occurrence.getInstTerm())
        self.assertIsNotNone(occurrence.getInstTerm().getInstance().getModel())
      else:
        self.assertFalse(occurrence.isInstanceOccurrence())
        self.assertIsNone(occurrence.getInstance())
        self.assertIsNotNone(occurrence.getNetComponent())
    root = fanin.getRoot()
    self.assertEqual("root", root[2])
    self.assertEqual(1, len(root[3]))
    gate = nodes[root[3][0]]
    self.assertEqual("internal", gate[2])
    self.assertEqual(2, len(gate[3]))
    for leaf_id in gate[3]:
      self.assertEqual((gate[0],), nodes[leaf_id][4])

    fanout = naja.LogicCone(
      naja.SNLOccurrence(self.upstream.getInstTerm(self.q)),
      "fanout")
    self.assertEqual(naja.LogicCone.FanOut,
                     fanout.getDirection())
    self.assertEqual(
      {"flop", "ports"}, {node[2] for node in fanout.getLeaves()})
    self.assertEqual("LogicCone(nodes=4)", repr(fanin))

  def test_mixed_terms_keep_separate_nodes(self):
    model = naja.SNLDesign.createPrimitive(self.primitives, "mixed")
    clock = naja.SNLScalarTerm.create(model, naja.SNLTerm.Direction.Input, "clock")
    data = naja.SNLScalarTerm.create(model, naja.SNLTerm.Direction.Input, "data")
    stored = naja.SNLScalarTerm.create(model, naja.SNLTerm.Direction.Output, "stored")
    passed = naja.SNLScalarTerm.create(model, naja.SNLTerm.Direction.Output, "passed")
    naja.SNLDesign.addCombinatorialArcs(clock, passed)
    naja.SNLDesign.addInputsToClockArcs(data, clock)
    naja.SNLDesign.addClockToOutputsArcs(clock, stored)
    instance = naja.SNLInstance.create(self.top, model, "mixed")
    sources = naja.SNLBusTerm.create(self.top, naja.SNLTerm.Direction.Input, 1, 0, "sources")
    outputs = naja.SNLBusTerm.create(self.top, naja.SNLTerm.Direction.Output, 1, 0, "outputs")
    for bit, term in enumerate((clock, data)):
      net = naja.SNLScalarNet.create(self.top)
      sources.getBusTermBit(bit).setNet(net)
      instance.getInstTerm(term).setNet(net)
    net = naja.SNLScalarNet.create(self.top)
    instance.getInstTerm(passed).setNet(net)
    outputs.getBusTermBit(0).setNet(net)
    stored_net = naja.SNLScalarNet.create(self.top)
    instance.getInstTerm(stored).setNet(stored_net)
    outputs.getBusTermBit(1).setNet(stored_net)
    for root, direction, combinatorial, sequential in (
        (outputs, naja.LogicCone.FanIn, passed, stored),
        (sources, naja.LogicCone.FanOut, clock, data)):
      cone = naja.LogicCone(naja.SNLOccurrence(root), direction)
      nodes = cone.getNodes()
      by_term = {node[1].getInstTerm(): node for node in nodes
                 if node[1].getInstTerm() is not None}
      internal = by_term[instance.getInstTerm(combinatorial)]
      boundary = by_term[instance.getInstTerm(sequential)]
      self.assertEqual("internal", internal[2])
      self.assertEqual("flop", boundary[2])
      self.assertEqual((), boundary[3])
      self.assertNotEqual(internal[0], boundary[0])
      self.assertIn(boundary, cone.getLeaves())
      self.assertNotIn(internal, cone.getLeaves())
      self.assertEqual(instance, internal[1].getInstTerm().getInstance())
      self.assertEqual(instance, boundary[1].getInstTerm().getInstance())

  def test_public_name(self):
    self.assertTrue(hasattr(naja, "LogicCone"))
    self.assertFalse(hasattr(naja, "SNL" "LogicalCone"))

  def test_blackbox_leaf(self):
    blackbox = naja.SNLDesign.createPrimitive(
      self.primitives, "BLACKBOX")
    blackbox_output = naja.SNLScalarTerm.create(
      blackbox, naja.SNLTerm.Direction.Output, "O")
    instance = naja.SNLInstance.create(self.top, blackbox, "blackbox")
    net = naja.SNLScalarNet.create(self.top, "blackbox_output")
    instance.getInstTerm(blackbox_output).setNet(net)
    output = naja.SNLScalarTerm.create(
      self.top, naja.SNLTerm.Direction.Output, "BLACKBOX_OUT")
    output.setNet(net)

    cone = naja.LogicCone(naja.SNLOccurrence(output), "fanin")
    self.assertEqual(("blackbox",), tuple(node[2] for node in cone.getLeaves()))
    blackbox_node = cone.getLeaves()[0]
    self.assertFalse(blackbox_node[1].isInstanceOccurrence())
    term = blackbox_node[1].getInstTerm()
    self.assertEqual(instance.getInstTerm(blackbox_output), term)
    self.assertEqual(instance, term.getInstance())
    self.assertEqual(blackbox, term.getInstance().getModel())

  def test_unbound(self):
    cone = naja.LogicCone.__new__(naja.LogicCone)
    self.assertEqual("LogicCone(unbound)", repr(cone))
    for method in (
        cone.getNodes,
        cone.getRoot,
        cone.getLeaves,
        cone.getDirection,
        cone.getNodeCount):
      with self.assertRaises(RuntimeError):
        method()

  def test_errors(self):
    bus = naja.SNLBusTerm.create(
      self.top, naja.SNLTerm.Direction.Input, 3, 0, "BUS")
    with self.assertRaises(RuntimeError):
      naja.LogicCone()
    with self.assertRaises(RuntimeError):
      naja.LogicCone(naja.SNLOccurrence(), "fanin")
    with self.assertRaises(RuntimeError):
      naja.LogicCone([naja.SNLOccurrence(self.top_output)],
                     naja.LogicCone.FanIn)
    with self.assertRaises(RuntimeError):
      naja.LogicCone(
        naja.SNLOccurrence(self.gate), naja.LogicCone.FanIn)
    bus_cone = naja.LogicCone(
      naja.SNLOccurrence(bus), naja.LogicCone.FanIn)
    self.assertEqual(naja.LogicCone.FanIn, bus_cone.getDirection())
    self.assertEqual(1 + bus.getWidth(), bus_cone.getNodeCount())
    self.assertEqual(bus, bus_cone.getRoot()[1].getNetComponent())
    self.assertEqual("root", bus_cone.getRoot()[2])
    self.assertEqual(0, len(bus_cone.getLeaves()))
    with self.assertRaises(RuntimeError):
      naja.LogicCone(
        naja.SNLOccurrence(self.top_output), "sideways")
    for direction in ("fan_in", "FanIn", "fan_out", "FanOut"):
      with self.assertRaises(RuntimeError):
        naja.LogicCone(naja.SNLOccurrence(self.top_output), direction)


if __name__ == "__main__":
  unittest.main()
