# SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

import unittest
import tempfile
from pathlib import Path
import naja

class SNLDesignTest(unittest.TestCase):
  def setUp(self):
    universe = naja.NLUniverse.create()
    db = naja.NLDB.create(universe)
    self.lib = naja.NLLibrary.create(db)
    self.libP = naja.NLLibrary.createPrimitives(db)

  def tearDown(self):
    if naja.NLUniverse.get():
      naja.NLUniverse.get().destroy()
      del self.lib

  def testDesignObjectByID(self):
    design = naja.SNLDesign.create(self.lib, "top")
    model = naja.SNLDesign.create(self.lib, "model")
    objects = (
      (design.getInstanceByID, naja.SNLInstance.create(design, model, "i")),
      (design.getTermByID, naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Input, "t")),
      (design.getNetByID, naja.SNLScalarNet.create(design, "n")),
    )
    for getter, obj in objects:
      with self.subTest(getter=getter.__name__):
        self.assertIs(obj, getter(obj.getID()))
        for value in (2**31 - 1, 2**31, 2**32 - 1):
          self.assertIsNone(getter(value))
        for value in (-1, 2**32, 2**64):
          with self.assertRaisesRegex(RuntimeError, "out of range"):
            getter(value)
        with self.assertRaisesRegex(RuntimeError, "integer"):
          getter(1.5)

  def test_dump_gate_level_verilog_split_packed_signals(self):
    top = naja.SNLDesign.create(self.lib, "top")
    child = naja.SNLDesign.create(self.lib, "child")
    naja.SNLBusTerm.create(top, naja.SNLTerm.Direction.Input, 3, 0, "public_i")
    naja.SNLBusTerm.create(child, naja.SNLTerm.Direction.Input, 3, 0, "child_i")
    naja.SNLInstance.create(top, child, "instance")
    with tempfile.TemporaryDirectory() as directory:
      top.dumpGateLevelVerilog(directory, "plain.v")
      self.assertNotIn("split_var", Path(directory, "plain.v").read_text())
      top.dumpGateLevelVerilog(directory, "split.v", verilatorSplitPackedSignals=True)
      text = Path(directory, "split.v").read_text()
      self.assertIn("child_i /* verilator split_var */", text)
      self.assertNotIn("public_i /* verilator split_var */", text)

  def test_blackbox_kinds(self):
    source = (
      "module declared(input a, output y);\n"
      "endmodule\n"
      "module top(input i, output o, output p);\n"
      "  declared u_declared (.a(i), .y(o));\n"
      "  unknown u_unknown (.A(i), .Y(p), .T(1'b0));\n"
      "endmodule\n")
    with tempfile.TemporaryDirectory() as directory:
      path = Path(directory, "design.v")
      path.write_text(source)
      db = self.lib.getDB()
      db.loadGateLevelVerilog([str(path)], blackbox_unknown_modules=True)
    designs = {d.getName(): d for lib in db.getLibraries() for d in lib.getSNLDesigns()}
    for lib in db.getLibraries():
      for sub in lib.getLibraries():
        designs.update({d.getName(): d for d in sub.getSNLDesigns()})
    declared, unknown, top = designs["declared"], designs["unknown"], designs["top"]
    self.assertTrue(declared.isBlackBox())
    self.assertTrue(declared.isUserBlackBox())
    self.assertFalse(declared.isAutoBlackBox())
    self.assertTrue(unknown.isBlackBox())
    self.assertTrue(unknown.isAutoBlackBox())
    self.assertFalse(unknown.isUserBlackBox())
    self.assertFalse(top.isBlackBox())
    self.assertFalse(top.isUserBlackBox())
    self.assertFalse(top.isAutoBlackBox())
    # Known by name only: no direction, except a term tied to a constant.
    self.assertEqual(naja.SNLTerm.Direction.Undefined, unknown.getScalarTerm("A").getDirection())
    self.assertEqual(naja.SNLTerm.Direction.Undefined, unknown.getScalarTerm("Y").getDirection())
    self.assertEqual(naja.SNLTerm.Direction.Input, unknown.getScalarTerm("T").getDirection())
    self.assertEqual(naja.SNLTerm.Direction.Input, declared.getScalarTerm("a").getDirection())

  def assertNLID(self, obj):
    nlid = obj.getNLID()
    self.assertIsInstance(nlid, naja.NLID)
    self.assertEqual(7, len(nlid.toTuple()))
    for field in nlid.toTuple():
      self.assertIsInstance(field, int)

  def test_get_nlid_exports(self):
    for cls in (
      naja.NLDB,
      naja.NLLibrary,
      naja.SNLDesign,
      naja.SNLDesignObject,
      naja.SNLInstance,
      naja.SNLNet,
      naja.SNLBitNet,
      naja.SNLScalarNet,
      naja.SNLBusNet,
      naja.SNLBusNetBit,
      naja.SNLNetComponent,
      naja.SNLTerm,
      naja.SNLBitTerm,
      naja.SNLScalarTerm,
      naja.SNLBusTerm,
      naja.SNLBusTermBit,
      naja.SNLBundleTerm,
      naja.SNLInstTerm,
    ):
      self.assertTrue(hasattr(cls, "getNLID"))

    db = self.lib.getDB()
    model = naja.SNLDesign.create(self.lib, "MODEL")
    scalar_term = naja.SNLScalarTerm.create(model, naja.SNLTerm.Direction.Input, "I")
    bus_term = naja.SNLBusTerm.create(model, naja.SNLTerm.Direction.Output, 3, 0, "O")
    bus_term_bit = list(bus_term.getBits())[0]
    scalar_net = naja.SNLScalarNet.create(model, "n")
    bus_net = naja.SNLBusNet.create(model, 3, 0, "b")
    bus_net_bit = list(bus_net.getBits())[0]
    top = naja.SNLDesign.create(self.lib, "TOP")
    instance = naja.SNLInstance.create(top, model, "u0")
    inst_term = instance.getInstTerm(scalar_term)

    for obj in (
      db,
      self.lib,
      model,
      scalar_term,
      bus_term,
      bus_term_bit,
      scalar_net,
      bus_net,
      bus_net_bit,
      top,
      instance,
      inst_term,
    ):
      self.assertNLID(obj)

  def test0(self):
    self.assertIsNotNone(self.lib)
    self.assertFalse(any(self.lib.getSNLDesigns()))
    self.assertEqual(0, sum(1 for d in self.lib.getSNLDesigns()))
    design = naja.SNLDesign.create(self.lib, "DESIGN")
    self.assertIsNotNone(design)
    self.assertFalse(design.hasTerms())
    self.assertFalse(design.hasInstances())
    self.assertFalse(design.hasPrimitiveInstances())
    self.assertFalse(design.hasNonPrimitiveInstances())
    self.assertEqual("DESIGN", design.getName())
    self.assertEqual(0, design.getID())
    self.assertFalse(design.isPrimitive())
    self.assertEqual(self.lib, design.getLibrary())
    self.assertEqual(self.lib.getDB(), design.getDB())
    self.assertIsNotNone(self.lib.getSNLDesign("DESIGN"))
    self.assertEqual(design, self.lib.getSNLDesign("DESIGN"))
    self.assertEqual(design, self.lib.getSNLDesign(0))
    self.assertTrue(any(self.lib.getSNLDesigns()))
    self.assertEqual(1, sum(1 for d in self.lib.getSNLDesigns()))
    designs = [d for d in self.lib.getSNLDesigns()]
    self.assertEqual(1, len(designs))
    self.assertEqual(design, designs[0])
    self.assertFalse(any(design.getTerms()))
    self.assertEqual(0, sum(1 for d in design.getTerms()))
    design_id_list = (design.getDB().getID(), design.getLibrary().getID(), design.getID())
    self.assertEqual(design, naja.NLUniverse.get().getSNLDesign(design_id_list))
    self.assertEqual(design, naja.NLUniverse.get().getSNLDesign(design.getName()))
    self.assertIsNone(naja.NLUniverse.get().getSNLDesign((10, 100, 1000)))
    self.assertIsNone(naja.NLUniverse.get().getSNLDesign("ERROR"))

    i0 = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Input, "I0")
    self.assertEqual(design, i0.getDesign())
    self.assertEqual(i0, design.getTerm("I0"))
    self.assertEqual(i0, design.getScalarTerm("I0"))
    self.assertIsNone(design.getBusTerm("I0"))
    self.assertTrue(any(design.getTerms()))
    self.assertEqual(1, sum(1 for d in design.getTerms()))
    terms = [t for t in design.getTerms()]
    self.assertEqual(1, len(terms))
    self.assertEqual(i0, terms[0])
    with self.assertRaises(RuntimeError) as context: naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Input, "I0")
    self.assertIsInstance(i0, naja.SNLScalarTerm)
    self.assertIsInstance(i0, naja.SNLTerm)
    self.assertIsInstance(i0, naja.SNLNetComponent)
    self.assertIsInstance(i0, naja.SNLDesignObject)
    self.assertTrue(design.hasTerms())

    i1 = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Input, "I1")
    self.assertEqual(i1, design.getTerm("I1"))
    self.assertEqual(i1, design.getScalarTerm("I1"))
    self.assertIsNone(design.getBusTerm("I1"))
    self.assertEqual(design, i1.getDesign())
    self.assertEqual(2, sum(1 for d in design.getTerms()))
    terms = [t for t in design.getTerms()]
    self.assertEqual(2, len(terms))
    self.assertEqual(i0, terms[0])
    self.assertEqual(i1, terms[1])
    self.assertEqual(0, terms[0].getID())

    i2 = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Input, "I2")
    self.assertEqual(i2, design.getTerm("I2"))
    self.assertEqual(i2, design.getScalarTerm("I2"))
    self.assertEqual(2, design.getScalarTerm("I2").getID())
    self.assertIsNone(design.getBusTerm("I2"))
    self.assertEqual(design, i2.getDesign())
    self.assertEqual(3, sum(1 for t in design.getTerms()))
    terms = [t for t in design.getTerms()]
    self.assertEqual(3, len(terms))
    self.assertEqual(i0, terms[0])
    self.assertEqual(i1, terms[1])
    self.assertEqual(i2, terms[2])

    i3 = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Input, "I3")
    self.assertEqual(design, i3.getDesign())
    self.assertEqual(4, sum(1 for t in design.getTerms()))
    terms = [t for t in design.getTerms()]
    self.assertEqual(4, len(terms))
    self.assertEqual(i0, terms[0])
    self.assertEqual(i1, terms[1])
    self.assertEqual(i2, terms[2])
    self.assertEqual(i3, terms[3])

    o = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Output, "O")
    self.assertEqual(design, o.getDesign())
    self.assertEqual(5, sum(1 for t in design.getTerms()))
    self.assertEqual(5, sum(1 for t in design.getBitTerms()))
    self.assertEqual(5, sum(1 for t in design.getScalarTerms()))
    self.assertEqual(0, sum(1 for t in design.getBusTerms()))
    self.assertEqual(1, sum(1 for t in o.getBits()))
    terms = [t for t in design.getTerms()]
    self.assertEqual(5, len(terms))
    self.assertEqual(i0, terms[0])
    self.assertEqual(i1, terms[1])
    self.assertEqual(i2, terms[2])
    self.assertEqual(i3, terms[3])
    self.assertEqual(o, terms[4])

    self.assertIsNotNone(naja.NLUniverse.get())
    self.assertIsNone(naja.NLUniverse.get().getTopDB())
    self.assertIsNone(naja.NLUniverse.get().getTopDesign())
    naja.NLUniverse.get().setTopDesign(design)
    self.assertTrue(design.isTopDesign())
    self.assertEqual(design, naja.NLUniverse.get().getTopDesign())
    self.assertEqual(design.getDB(), naja.NLUniverse.get().getTopDB())
    with self.assertRaises(RuntimeError) as context: naja.NLUniverse.get().setTopDesign(self.lib)
    self.assertEqual(7, len(design.getNLID().toTuple()))

  def test1(self):
    self.assertIsNotNone(self.lib)
    design = naja.SNLDesign.create(self.lib, "DESIGN")
    with self.assertRaises(RuntimeError) as context: design.getInstanceByIDList()
    with self.assertRaises(RuntimeError) as context: design.getInstanceByIDList("ERROR")
    self.assertIsNotNone(design)
    self.assertEqual("DESIGN", design.getName())
    self.assertEqual(self.lib, design.getLibrary())

    i0 = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Input, "I0")
    self.assertEqual(i0, design.getTerm("I0"))
    self.assertEqual(i0, design.getScalarTerm("I0"))
    self.assertIsNone(design.getBusTerm("I0"))
    self.assertEqual(design, i0.getDesign())
    self.assertEqual(i0.getDirection(), naja.SNLTerm.Direction.Input)
    i1 = naja.SNLBusTerm.create(design, naja.SNLTerm.Direction.Input, -5, 4, "I1")
    self.assertEqual(i1, design.getTerm("I1"))
    self.assertEqual(i1, design.getBusTerm("I1"))
    self.assertEqual(1, design.getBusTerm("I1").getID())
    self.assertIsNone(design.getScalarTerm("I1"))
    self.assertEqual(design, i1.getDesign())
    self.assertEqual(-5, i1.getMSB())
    self.assertEqual(4, i1.getLSB())
    self.assertEqual(10, i1.getWidth())
    o = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Output, "O")
    self.assertEqual(design, o.getDesign())
    self.assertEqual(o.getDirection(), naja.SNLTerm.Direction.Output)
    
    self.assertEqual(3, sum(1 for t in design.getTerms()))
    self.assertEqual(1+10+1, sum(1 for b in design.getBitTerms()))
    self.assertEqual(1+1, sum(1 for t in design.getScalarTerms()))
    inputs = filter(lambda t: t.getDirection() == naja.SNLTerm.Direction.Input, design.getTerms())
    self.assertEqual(2, sum(1 for t in inputs))
    outputs = filter(lambda t: t.getDirection() == naja.SNLTerm.Direction.Output, design.getTerms())
    self.assertEqual(1, sum(1 for t in outputs))
    
  def testCompare(self):
    self.assertIsNotNone(self.lib)
    design0 = naja.SNLDesign.create(self.lib, "DESIGN0")
    design1 = naja.SNLDesign.create(self.lib, "DESIGN1")
    self.assertNotEqual(design0, design1)
    self.assertGreater(design1, design0)
    self.assertGreaterEqual(design1, design0)

  def testRequiredParameters(self):
    design = naja.SNLDesign.create(self.lib, "MODEL")
    top = naja.SNLDesign.create(self.lib, "TOP")
    instance = naja.SNLInstance.create(top, design, "inst")
    cases = [
      (naja.SNLParameter.createDecimal, (), 0, "0"),
      (naja.SNLParameter.createBinary, (8,), 0, "0"),
      (naja.SNLParameter.createBoolean, (), False, "0"),
      (naja.SNLParameter.createString, (), "", ""),
    ]
    for index, (creator, args, default, expected) in enumerate(cases):
      name = "P" + str(index)
      required = creator(design, name, *args)
      self.assertFalse(required.hasDefaultValue())
      self.assertIsNone(required.getValue())
      actual = naja.SNLInstParameter.create(instance, required, expected)
      self.assertEqual(expected, actual.getValue())
      supplied = creator(design, name + "_DEFAULT", *args, default)
      self.assertTrue(supplied.hasDefaultValue())
      self.assertEqual(expected, supplied.getValue())
      with self.assertRaises(RuntimeError):
        creator(design, name, *args)
    clone = design.clone("CLONE")
    self.assertFalse(clone.getParameter("P3").hasDefaultValue())
    self.assertTrue(clone.getParameter("P3_DEFAULT").hasDefaultValue())
    self.assertEqual("", clone.getParameter("P3_DEFAULT").getValue())

  def testParameters(self):
    self.assertIsNotNone(self.lib)
    design = naja.SNLDesign.create(self.lib, "DESIGN")
    self.assertIsNotNone(design)

    p0 = naja.SNLParameter.createDecimal(design, "REG", 34)
    p1 = naja.SNLParameter.createBinary(design, "INIT", 16, 0x0000)
    p2 = naja.SNLParameter.createString(design, "MODE", "DEFAULT")
    p3 = naja.SNLParameter.createBoolean(design, "INVERTED", True)
    self.assertIsNotNone(p0)
    self.assertEqual("REG", p0.getName())
    self.assertEqual(design, p0.getDesign())
    self.assertIsNotNone(p1)
    self.assertEqual("INIT", p1.getName())
    self.assertEqual(design, p1.getDesign())
    self.assertIsNotNone(p2)
    self.assertEqual("MODE", p2.getName())
    self.assertEqual(design, p2.getDesign())
    self.assertIsNotNone(p3)
    self.assertEqual("INVERTED", p3.getName())
    self.assertEqual(design, p3.getDesign())
    self.assertEqual(4, sum(1 for t in design.getParameters()))
    test_p0 = design.getParameter("REG")
    self.assertEqual(p0, test_p0)
    test_p1 = design.getParameter("INIT")
    self.assertEqual(p1, test_p1)
    p0.destroy()
    p1.destroy()
    test_p0 = design.getParameter("REG")
    self.assertIsNone(test_p0)
    test_p1 = design.getParameter("INIT")
    self.assertIsNone(test_p1)

  def testCreationError(self):
    self.assertIsNotNone(self.lib)
    d = naja.SNLDesign.create(self.lib, "DESIGN")
    with self.assertRaises(RuntimeError) as context: self.lib.getSNLDesign(self.lib)
    with self.assertRaises(RuntimeError) as context: naja.SNLDesign.create("ERROR", "ERROR", "ERROR")
    with self.assertRaises(RuntimeError) as context: naja.SNLDesign.create(d, "DESIGN")
    with self.assertRaises(RuntimeError) as context: naja.SNLDesign.create(self.lib, "DESIGN")
    with self.assertRaises(RuntimeError) as context: naja.SNLDesign.createPrimitive("ERROR", "ERROR", "ERROR")
    with self.assertRaises(RuntimeError) as context: naja.SNLDesign.createPrimitive(d, "PRIMITIVE")
    with self.assertRaises(RuntimeError) as context: naja.SNLScalarTerm.create(d)
    with self.assertRaises(RuntimeError) as context: naja.SNLScalarTerm.create(self.lib, naja.SNLTerm.Direction.Output, "O")
    with self.assertRaises(RuntimeError) as context: naja.SNLBusTerm.create(d)
    with self.assertRaises(RuntimeError) as context: naja.SNLBusTerm.create(self.lib, naja.SNLTerm.Direction.Output, 3, 2, "O")
    with self.assertRaises(RuntimeError) as context: naja.SNLScalarNet.create(self.lib)
    with self.assertRaises(RuntimeError) as context: naja.SNLScalarNet.create(self.lib, "O")
    with self.assertRaises(RuntimeError) as context: naja.SNLBusNet.create(self.lib)
    with self.assertRaises(RuntimeError) as context: naja.SNLBusNet.create(self.lib, naja.SNLTerm.Direction.Output, 3, 2, "O")
    with self.assertRaises(TypeError) as context: naja.NLUniverse.get().getSNLDesign()
    with self.assertRaises(RuntimeError) as context: naja.NLUniverse.get().getSNLDesign(self.lib)
    with self.assertRaises(TypeError) as context: naja.NLUniverse.get().getSNLDesign((0, 1, "error"))

  def testParametersError(self):
    self.assertIsNotNone(self.lib)
    d = naja.SNLDesign.create(self.lib, "DESIGN")
    n = naja.SNLScalarNet.create(d, "net")
    with self.assertRaises(RuntimeError) as context: naja.SNLParameter.createDecimal(d)
    with self.assertRaises(RuntimeError) as context: naja.SNLParameter.createBinary(d)
    with self.assertRaises(RuntimeError) as context: naja.SNLParameter.createString(d)
    with self.assertRaises(RuntimeError) as context: naja.SNLParameter.createBoolean(d)

    with self.assertRaises(RuntimeError) as context: naja.SNLParameter.createDecimal(n, "ERROR", 10)
    with self.assertRaises(RuntimeError) as context: naja.SNLParameter.createBinary(n, "ERROR", 4, 0)
    with self.assertRaises(RuntimeError) as context: naja.SNLParameter.createString(n, "ERROR", "ERROR")
    with self.assertRaises(RuntimeError) as context: naja.SNLParameter.createBoolean(n, "ERROR", False)

  def testParameterClashErrors(self):
    self.assertIsNotNone(self.lib)
    design = naja.SNLDesign.create(self.lib, "DESIGN")
    self.assertFalse(design.isSequential())
    self.assertIsNotNone(design)
    p0 = naja.SNLParameter.createDecimal(design, "REG", 34)
    p1 = naja.SNLParameter.createBinary(design, "INIT", 16, 0x0000)
    p2 = naja.SNLParameter.createString(design, "MODE", "DEFAULT")
    p3 = naja.SNLParameter.createBoolean(design, "INVERTED", True)
    self.assertIsNotNone(p0)
    self.assertIsNotNone(p1)
    self.assertIsNotNone(p2)
    self.assertIsNotNone(p3)
    with self.assertRaises(RuntimeError) as context: naja.SNLParameter.createDecimal(design, "REG", 34)
    with self.assertRaises(RuntimeError) as context: naja.SNLParameter.createBinary(design, "INIT", 16, 0x0000)
    with self.assertRaises(RuntimeError) as context: naja.SNLParameter.createString(design, "MODE", "DEFAULT")
    with self.assertRaises(RuntimeError) as context: naja.SNLParameter.createBoolean(design, "INVERTED", True)

  def testSetTopErrors(self):
    with self.assertRaises(RuntimeError) as context: naja.NLUniverse.get().setTopDesign(self.lib)

  def testDumpVerilogError(self):
    self.assertIsNotNone(self.lib)
    design = naja.SNLDesign.create(self.lib, "DESIGN")
    with self.assertRaises(RuntimeError) as context: design.dumpGateLevelVerilog("ERROR")

  def testDestroy(self):
    design = naja.SNLDesign.create(self.lib, "DESIGN")
    design.destroy()
  
  # testing truth table setting and getting
  def testTruthTable(self):
    design = naja.SNLDesign.createPrimitive(self.libP, "DESIGN")
    
    i0 = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Input, "I0")
    i1 = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Input, "I1")
    o = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Output, "O")
    self.assertEqual(None, design.getTruthTableByOutputID(o.getID()))
    # list of truth tables
    tables = [2, 1]
    # set truth table for output
    design.setTruthTables(tables)
    
    # check truth table
    self.assertEqual([2, 1], design.getTruthTableByOutputID(o.getID()))

  # testing setting truth table with more than 6 inputs
  def testTruthTableError(self):
    design = naja.SNLDesign.createPrimitive(self.libP, "DESIGN")
    i0 = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Input, "I0")
    i1 = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Input, "I1")
    o = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Output, "O")
    o1 = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Output, "O1")
    # list of truth tables with more than 6 inputs
    tables = [6, 1, 6, 1]
    design.setTruthTables(tables)
    self.assertEqual(design.isConst(), False)
    
  def testTruthTableByOutputIDExceptions(self):
    design = naja.SNLDesign.create(self.lib, "DESIGN")
    
    # Invalid types
    with self.assertRaises(RuntimeError): design.getTruthTableByOutputID()
    with self.assertRaises(RuntimeError): design.getTruthTableByOutputID("invalid")
    with self.assertRaises(RuntimeError): design.getTruthTableByOutputID(None)
    with self.assertRaises(RuntimeError): design.getTruthTableByOutputID(3.14)
    with self.assertRaises(RuntimeError): design.getTruthTableByOutputID([1, 2, 3])
  
  def testSetTruthTablesExceptions(self):
    design = naja.SNLDesign.create(self.lib, "DESIGN")
    # add output
    o = naja.SNLScalarTerm.create(design, naja.SNLTerm.Direction.Output, "O")
    # Missing argument
    with self.assertRaises(RuntimeError): design.setTruthTables()
    # Incorrect type: None
    with self.assertRaises(RuntimeError): design.setTruthTables(None)
    # Incorrect type: string
    with self.assertRaises(RuntimeError): design.setTruthTables("not a list")
    # Incorrect type: dict
    with self.assertRaises(RuntimeError): design.setTruthTables({"size": 4, "mask": 0b1010})
    # Incorrect structure: flat list
    with self.assertRaises(RuntimeError): design.setTruthTables([4, 0b1010])
    # Incorrect item types: list of floats
    with self.assertRaises(RuntimeError): design.setTruthTables([4.0, 0b1010])
    # Incorrect item types: list of mixed types
    with self.assertRaises(RuntimeError): design.setTruthTables([4, "0b1010"])
    # Uneven number of elements in list (incomplete size/mask pair)
    with self.assertRaises(RuntimeError): design.setTruthTables([4])
    with self.assertRaises(RuntimeError): design.setTruthTable(4)

def test_object_clashes(self):
  universe = naja.NLUniverse.create()
  db = naja.NLDB.create(universe)
  design = naja.SNLDesign.create(self.lib, "DESIGN")
  bus_term1 = naja.SNLBusTerm.create(design, naja.SNLTerm.Direction.Input, "TERM", 31, 0)
  with unittest.TestCase().assertRaises(RuntimeError):
    naja.SNLBusTerm.create(design, naja.SNLTerm.Direction.Input, "TERM", 31, 0)

if __name__ == '__main__':
  unittest.main()
