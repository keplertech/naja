# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

from collections import Counter
from pathlib import Path
import tempfile
import unittest

from najaeda import naja, netlist, operations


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
