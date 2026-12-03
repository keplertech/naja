# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

import os
import unittest
from unittest.mock import patch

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
    self.assertEqual(6, fanin.getNodeCount())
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
    for pin_id in gate[3]:
      pin = nodes[pin_id]
      self.assertEqual((gate[0],), pin[4])
      self.assertEqual("internal", pin[2])
      self.assertEqual(self.gate, pin[1].getInstTerm().getInstance())
      self.assertEqual(1, len(pin[3]))
      self.assertEqual((pin_id,), nodes[pin[3][0]][4])
    by_term = {node[1].getObject(): node for node in nodes}
    self.assertEqual({self.gate.getInstTerm(self.i0), self.gate.getInstTerm(self.i1)},
                     {nodes[pin][1].getInstTerm() for pin in gate[3]})
    self.assertEqual(self.upstream.getInstTerm(self.q),
                     nodes[by_term[self.gate.getInstTerm(self.i0)][3][0]][1].getObject())

    fanout = naja.LogicCone(
      naja.SNLOccurrence(self.upstream.getInstTerm(self.q)),
      "fanout")
    self.assertEqual(naja.LogicCone.FanOut,
                     fanout.getDirection())
    self.assertEqual(
      {"flop", "ports"}, {node[2] for node in fanout.getLeaves()})
    self.assertEqual("LogicCone(nodes=6)", repr(fanin))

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
      crossed_term = clock if direction == naja.LogicCone.FanIn else passed
      crossed = by_term[instance.getInstTerm(crossed_term)]
      self.assertEqual((crossed[0],), internal[3])
      self.assertEqual("internal", crossed[2])
      self.assertNotEqual(internal[0], boundary[0])
      self.assertIn(boundary, cone.getLeaves())
      self.assertNotIn(internal, cone.getLeaves())
      self.assertEqual(instance, internal[1].getInstTerm().getInstance())
      self.assertEqual(instance, boundary[1].getInstTerm().getInstance())

  def test_each_hierarchy_pin_and_shared_model_occurrence(self):
    wrapper = naja.SNLDesign.create(self.top.getLibrary(), "wrapper")
    source = naja.SNLScalarTerm.create(wrapper, naja.SNLTerm.Direction.Input, "a")
    result = naja.SNLScalarTerm.create(wrapper, naja.SNLTerm.Direction.Output, "y")
    inner = naja.SNLInstance.create(wrapper, self.gate.getModel(), "inner")
    net = naja.SNLScalarNet.create(wrapper)
    source.setNet(net)
    inner.getInstTerm(self.i0).setNet(net)
    inner.getInstTerm(self.i1).setNet(net)
    net = naja.SNLScalarNet.create(wrapper)
    inner.getInstTerm(self.o).setNet(net)
    result.setNet(net)
    output = naja.SNLBusTerm.create(self.top, naja.SNLTerm.Direction.Output, 1, 0, "wrapped")
    expected_paths = []
    for bit in (0, 1):
      instance = naja.SNLInstance.create(self.top, wrapper, "wrapper" + str(bit))
      instance.getInstTerm(source).setNet(self.top_input.getNet())
      net = naja.SNLScalarNet.create(self.top)
      instance.getInstTerm(result).setNet(net)
      output.getBusTermBit(bit).setNet(net)
      path = naja.SNLPath(instance)
      expected_paths.append([
        naja.SNLOccurrence(output.getBusTermBit(bit)),
        naja.SNLOccurrence(instance.getInstTerm(result)),
        naja.SNLOccurrence(path, inner.getInstTerm(self.o)),
        naja.SNLOccurrence(path, inner.getInstTerm(self.i0)),
        naja.SNLOccurrence(instance.getInstTerm(source)),
        naja.SNLOccurrence(self.top_input)])
    for direction in (naja.LogicCone.FanIn, naja.LogicCone.FanOut):
      start = output if direction == naja.LogicCone.FanIn else self.top_input
      cone = naja.LogicCone(naja.SNLOccurrence(start), direction)
      nodes = cone.getNodes()
      lookup = {node[1]: node for node in nodes}
      self.assertEqual(len(nodes), len(lookup))
      for path in expected_paths:
        if direction == naja.LogicCone.FanOut:
          path = list(reversed(path))
        for source_occ, target_occ in zip(path, path[1:]):
          source_node, target_node = lookup[source_occ], lookup[target_occ]
          self.assertIn(target_node[0], source_node[3])
          self.assertIn(source_node[0], target_node[4])
      inner_outputs = [node for node in nodes if node[1].getInstTerm() == inner.getInstTerm(self.o)]
      self.assertEqual(2, len(inner_outputs))
      self.assertNotEqual(inner_outputs[0][1].getPath(), inner_outputs[1][1].getPath())

  def test_shared_bus_net_cache_preserves_hierarchy_and_order(self):
    wrapper = naja.SNLDesign.create(self.top.getLibrary(), "shared_wrapper")
    source = naja.SNLScalarTerm.create(wrapper, naja.SNLTerm.Direction.Input, "a")
    results = naja.SNLBusTerm.create(wrapper, naja.SNLTerm.Direction.Output, 31, 0, "y")
    inner = naja.SNLInstance.create(wrapper, self.gate.getModel(), "inner")
    net = naja.SNLScalarNet.create(wrapper)
    source.setNet(net)
    inner.getInstTerm(self.i0).setNet(net)
    inner.getInstTerm(self.i1).setNet(net)
    shared = naja.SNLScalarNet.create(wrapper)
    inner.getInstTerm(self.o).setNet(shared)
    for bit in results.getBits():
      bit.setNet(shared)

    inputs = naja.SNLBusTerm.create(self.top, naja.SNLTerm.Direction.Input, 1, 0, "sources")
    outputs = naja.SNLBusTerm.create(self.top, naja.SNLTerm.Direction.Output, 63, 0, "results")
    paths = []
    for index in range(2):
      instance = naja.SNLInstance.create(self.top, wrapper, "block" + str(index))
      net = naja.SNLScalarNet.create(self.top)
      inputs.getBusTermBit(index).setNet(net)
      instance.getInstTerm(source).setNet(net)
      for lane in range(32):
        shared_output = naja.SNLScalarNet.create(self.top)
        output = outputs.getBusTermBit(32 * index + lane)
        pin = instance.getInstTerm(results.getBusTermBit(lane))
        pin.setNet(shared_output)
        output.setNet(shared_output)
        for gate_input in (self.i0, self.i1):
          paths.append([
            naja.SNLOccurrence(output), naja.SNLOccurrence(pin),
            naja.SNLOccurrence(naja.SNLPath(instance), inner.getInstTerm(self.o)),
            naja.SNLOccurrence(naja.SNLPath(instance), inner.getInstTerm(gate_input)),
            naja.SNLOccurrence(instance.getInstTerm(source)),
            naja.SNLOccurrence(inputs.getBusTermBit(index))])

    for direction, start in ((naja.LogicCone.FanIn, outputs), (naja.LogicCone.FanOut, inputs)):
      expected = set()
      for path in paths:
        if direction == naja.LogicCone.FanOut:
          path = list(reversed(path))
        expected.update(zip(path, path[1:]))
        expected.add((naja.SNLOccurrence(start), path[0]))
      with patch.dict(os.environ, {"NON_MT": "1"}):
        serial = naja.LogicCone(naja.SNLOccurrence(start), direction)
      with patch.dict(os.environ):
        os.environ.pop("NON_MT", None)
        for _ in range(5):
          parallel = naja.LogicCone(naja.SNLOccurrence(start), direction)
          self.assertEqual(serial.getNodes(), parallel.getNodes())
          self.assertEqual(serial.getLeaves(), parallel.getLeaves())
      nodes = serial.getNodes()
      actual = {(node[1], nodes[next_id][1]) for node in nodes for next_id in node[3]}
      self.assertEqual(expected, actual)
      self.assertEqual({occ for edge in expected for occ in edge}, {node[1] for node in nodes})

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
