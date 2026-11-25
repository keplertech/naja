# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

import os
from pathlib import Path
import unittest

import naja


class AdderCellTest(unittest.TestCase):
    def setUp(self):
        self.db = naja.NLDB.create(naja.NLUniverse.create())
        self.primitives = naja.NLLibrary.createPrimitives(self.db)

    def tearDown(self):
        if naja.NLUniverse.get():
            naja.NLUniverse.get().destroy()

    def test_liberty(self):
        formats = Path(os.environ.get("FORMATS_PATH", Path(__file__).resolve().parents[2] / "formats"))
        self.db.loadLibertyPrimitives([str(formats / "liberty/benchmarks/tests/adder_cells.lib")])
        library = self.db.getLibrary("adder_cells")
        for name in ("half", "full_factored", "full_expanded", "carry_inverted", "sum_inverted", "carry_first"):
            with self.subTest(cell=name):
                cell = library.getSNLDesign(name)
                self.assertEqual({
                    "kind": "half" if name == "half" else "full",
                    "inputs": [cell.getScalarTerm(pin) for pin in ("PQ" if name == "half" else "PQR")],
                    "sum": cell.getScalarTerm("Y"), "sum_inverted": name == "sum_inverted",
                    "carry": cell.getScalarTerm("Z"), "carry_inverted": name == "carry_inverted",
                }, cell.getAdderCell())
        for name in ("other", "unused", "single", "sequential", "inverted_input"):
            self.assertIsNone(library.getSNLDesign(name).getAdderCell(), name)

    def test_python_tables(self):
        for count in (2, 3):
            for variant in range(8):
                with self.subTest(count=count, variant=variant):
                    cell = naja.SNLDesign.createPrimitive(self.primitives, f"cell_{count}_{variant}")
                    inputs = [naja.SNLScalarTerm.create(cell, naja.SNLTerm.Direction.Input, pin)
                              for pin in "PQR"[:count]]
                    carry_first = bool(variant & 4)
                    first, second = ("Z", "Y") if carry_first else ("Y", "Z")
                    naja.SNLScalarTerm.create(cell, naja.SNLTerm.Direction.Output, first)
                    naja.SNLScalarTerm.create(cell, naja.SNLTerm.Direction.Output, second)
                    self.assertIsNone(cell.getAdderCell())
                    all_rows = 0xf if count == 2 else 0xff
                    sum_mask = (0x6 if count == 2 else 0x96) ^ (all_rows if variant & 1 else 0)
                    carry_mask = (0x8 if count == 2 else 0xe8) ^ (all_rows if variant & 2 else 0)
                    cell.setTruthTables([count, carry_mask, count, sum_mask] if carry_first else
                                        [count, sum_mask, count, carry_mask])
                    self.assertEqual({"kind": "half" if count == 2 else "full", "inputs": inputs,
                                      "sum": cell.getScalarTerm("Y"), "sum_inverted": bool(variant & 1),
                                      "carry": cell.getScalarTerm("Z"), "carry_inverted": bool(variant & 2)},
                                     cell.getAdderCell())
                    cell.addInputsToClockArcs([inputs[0]], inputs[1])
                    self.assertIsNone(cell.getAdderCell())

    def test_parameter_tables(self):
        cell = naja.SNLDesign.createPrimitive(self.primitives, "parameter")
        inputs = [naja.SNLScalarTerm.create(cell, naja.SNLTerm.Direction.Input, pin) for pin in "PQ"]
        sum_pin = naja.SNLScalarTerm.create(cell, naja.SNLTerm.Direction.Output, "Y")
        carry_pin = naja.SNLScalarTerm.create(cell, naja.SNLTerm.Direction.Output, "Z")
        sum_init = naja.SNLParameter.createBinary(cell, "SUM_INIT", 4, 0x6)
        carry_init = naja.SNLParameter.createBinary(cell, "CARRY_INIT", 4, 0x8)
        cell.setTruthTableFromParameter(sum_pin, inputs, sum_init)
        cell.setTruthTableFromParameter(carry_pin, inputs, carry_init)
        self.assertIsNone(cell.getAdderCell())

    def test_db0_full_adder(self):
        db0 = naja.NLUniverse.get().getDB(0)
        def designs(library):
            yield from library.getSNLDesigns()
            for child in library.getLibraries():
                yield from designs(child)
        adders = [cell for library in db0.getLibraries() for cell in designs(library)
                  if cell.getAdderCell() is not None]
        self.assertEqual(1, len(adders))
        result = adders[0].getAdderCell()
        self.assertEqual("full", result["kind"])
        self.assertEqual(3, len(result["inputs"]))
        self.assertFalse(result["sum_inverted"])
        self.assertFalse(result["carry_inverted"])
