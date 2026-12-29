# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

from collections import Counter
from pathlib import Path
import tempfile
import unittest

from najaeda import naja, netlist, operations


class NameLookupTest(unittest.TestCase):
    def setUp(self):
        universe = naja.NLUniverse.create()
        self.library = naja.NLLibrary.create(naja.NLDB.create(universe), "designs")
        self.top = naja.SNLDesign.create(self.library, "top")
        universe.setTopDesign(self.top)
        self.addCleanup(netlist.reset)

    def test_bit_names(self):
        direction = naja.SNLTerm.Direction.Input
        net = naja.SNLBusNet.create(self.top, 2, -1, "data")
        term = naja.SNLBusTerm.create(self.top, direction, -1, 2, "data")
        scalar = naja.SNLScalarNet.create(self.top, "data[0]")
        port = naja.SNLScalarTerm.create(self.top, direction, "enable")
        for lookup, bits in (
            (operations.get_bit_net, [scalar, net.getBit(-1), net.getBit(2)]),
            (operations.get_bit_term, [port, term.getBusTermBit(-1), term.getBusTermBit(2)]),
        ):
            for bit in bits:
                self.assertEqual(bit, lookup(self.top, operations.bit_name(bit)))
            for name in ("data", "data[3]", "data[-2]", "data[1:0]", "data[4294967296]"):
                self.assertIsNone(lookup(self.top, name))
        self.assertEqual("data[-1]", operations.bit_name(net.getBit(-1)))
        self.assertEqual("enable", operations.bit_name(port))
        with self.assertRaises(TypeError):
            operations.bit_name(net)

    def test_shared_model_paths(self):
        parent = naja.SNLDesign.create(self.library, "parent")
        child = naja.SNLDesign.create(self.library, "child")
        bus = naja.SNLBusNet.create(child, 3, 0, "data")
        port = naja.SNLBusTerm.create(child, naja.SNLTerm.Direction.Input, 3, 0, "in")
        inner = naja.SNLInstance.create(parent, child, "u")
        root_net = naja.SNLScalarNet.create(self.top, "clock")
        self.assertEqual((naja.SNLPath(), root_net), operations.get_net_by_path(self.top, "clock"))
        for name in ("left", "right"):
            outer = naja.SNLInstance.create(self.top, parent, name)
            path = naja.SNLPath(naja.SNLPath(outer), inner)
            self.assertEqual((path, inner), operations.get_instance_by_path(self.top, f"{name}/u"))
            self.assertEqual((path, bus), operations.get_net_by_path(self.top, f"{name}/u/data"))
            self.assertEqual(
                (path, bus.getBit(3)), operations.get_net_by_path(self.top, f"{name}/u/data[3]")
            )
            wrapped = netlist.get_top().get_child_instance([name, "u"])
            self.assertEqual(netlist.Net(path, bus.getBit(3)), wrapped.get_bit_net("data[3]"))
            self.assertEqual(
                netlist.Term(path.getInstanceIDs(), port.getBusTermBit(1)),
                wrapped.get_bit_term("in[1]"),
            )
            self.assertIsNone(wrapped.get_bit_term("in[4]"))
        for lookup in (operations.get_net_by_path, operations.get_instance_by_path):
            self.assertIsNone(lookup(self.top, "missing/u"))
            self.assertIsNone(lookup(self.top, "left/missing"))
            for path in ("", "/left", "left//u", "left/"):
                with self.assertRaises(ValueError):
                    lookup(self.top, path)

    def test_design_case(self):
        self.assertEqual(self.top, operations.get_design(self.library, "TOP"))
        self.assertIsNone(operations.get_design(self.library, "TOP", case_insensitive=False))
        other = naja.SNLDesign.create(self.library, "TOP")
        with self.assertRaisesRegex(RuntimeError, "ambiguous"):
            operations.get_design(self.library, "TOP")
        self.assertEqual(other, operations.get_design(self.library, "TOP", case_insensitive=False))


class LeafInstanceCountTest(unittest.TestCase):
    def tearDown(self):
        netlist.reset()

    def test_raw_and_high_level_counts(self):
        source = """
module stage(input a, output z);
  assign z = a;
endmodule
module branch(input a, output z);
  stage u(a, z);
endmodule
module top(input a, output x, y);
  branch p(a, x);
  stage q(a, y);
endmodule
"""
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "design.v"
            path.write_text(source)
            top = netlist.load_gate_level_verilog(str(path))

        design = naja.NLUniverse.get().getTopDesign()
        stage = design.getInstance("q").getModel()
        library = naja.NLLibrary.createPrimitives(design.getDB(), "cells")
        cell = naja.SNLDesign.createPrimitive(library, "cell")
        naja.SNLInstance.create(stage, cell, "logic")
        naja.SNLInstance.create(stage, cell, "other")

        self.assertEqual(2, top.count_child_instances())
        self.assertEqual(4, top.count_leaf_instances())
        self.assertEqual(6, top.count_leaf_instances(exclude_assigns=False))
        for exclude_assigns in (True, False):
            with self.subTest(exclude_assigns=exclude_assigns):
                expected = Counter(
                    leaf.get_model_id() for leaf in top.get_leaf_children()
                    if not (exclude_assigns and leaf.is_assign())
                )
                options = {"exclude_assigns": exclude_assigns}
                self.assertEqual(
                    expected, operations.count_leaf_instances_by_model(design, **options)
                )
                self.assertEqual(expected, top.count_leaf_instances_by_model(**options))
                self.assertEqual(
                    sum(expected.values()), operations.count_leaf_instances(design, **options)
                )

        nested = top.get_child_instance(["p", "u"])
        self.assertEqual(2, nested.count_leaf_instances())
        self.assertEqual(0, nested.get_child_instance("logic").count_leaf_instances())

    def test_model_identity_and_edits(self):
        universe = naja.NLUniverse.create()
        db = naja.NLDB.create(universe)
        other_db = naja.NLDB.create(universe)
        library = naja.NLLibrary.create(db, "designs")
        top = naja.SNLDesign.create(library, "top")
        libraries = [
            naja.NLLibrary.createPrimitives(database, "cells")
            for database in (db, other_db)
        ]
        models = [naja.SNLDesign.createPrimitive(cells, "cell") for cells in libraries]
        first = naja.SNLInstance.create(top, models[0], "first")
        naja.SNLInstance.create(top, models[1], "second")
        ids = [
            (model.getDB().getID(), model.getLibrary().getID(), model.getID())
            for model in models
        ]
        self.assertEqual({ids[0]: 1, ids[1]: 1}, operations.count_leaf_instances_by_model(top))
        first.destroy()
        self.assertEqual({ids[1]: 1}, operations.count_leaf_instances_by_model(top))

    def test_recursive_hierarchy(self):
        universe = naja.NLUniverse.create()
        library = naja.NLLibrary.create(naja.NLDB.create(universe), "designs")
        top = naja.SNLDesign.create(library, "top")
        child = naja.SNLDesign.create(library, "child")
        naja.SNLInstance.create(top, child, "u")
        back = naja.SNLInstance.create(child, top, "back")
        with self.assertRaisesRegex(ValueError, "acyclic design hierarchy"):
            operations.count_leaf_instances(top)
        back.destroy()
        self.assertEqual(0, operations.count_leaf_instances(top))
