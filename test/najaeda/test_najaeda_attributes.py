# SPDX-FileCopyrightText: 2023 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

import os
import unittest
import faulthandler
import tempfile
from najaeda import netlist
from najaeda import naja

# Get the PYTHONPATH environment variable
pythonpath = os.environ.get('PYTHONPATH')
if not pythonpath:
    print("PYTHONPATH is not set.")

liberty_benchmarks = os.environ.get('LIBERTY_BENCHMARKS_PATH')
verilog_benchmarks = os.environ.get('VERILOG_BENCHMARKS_PATH')

class NajaEDANetlistTestAttributes(unittest.TestCase):
    def setUp(self):
        design_files = [os.path.join(verilog_benchmarks, "test_attributes.v")]
        #primitives = [os.path.join(liberty_benchmarks, "asap7_excerpt" , "test0.lib")]
        #netlist.load_liberty(primitives)
        netlist.load_gate_level_verilog(design_files)

    def tearDown(self):
        netlist.reset()
    
    def test_snapshot_attributes(self):
        def attributes():
            top = netlist.get_top()
            objects = [top, top.get_child_instance("and2_inst"),
                       top.get_term("a"), top.get_net("and_wire")]
            return [[(attribute.get_name(), attribute.get_value(), attribute.has_value())
                     for attribute in obj.get_attributes()] for obj in objects]

        before = attributes()
        self.assertTrue(all(before))
        with tempfile.TemporaryDirectory() as directory:
            snapshot = os.path.join(directory, "snapshot")
            netlist.dump_naja_if(snapshot)
            netlist.reset()
            netlist.load_naja_if(snapshot)
            self.assertEqual(before, attributes())
            self.assertEqual((0, 4, 0), naja.snapshotManifest(snapshot)["schema_version"])

    def test_source_references(self):
        top = netlist.get_top()
        child = top.get_child_instance("and2_inst")
        self.assertIsNotNone(child.get_source_declaration())
        self.assertIsNotNone(child.get_model_source_declaration())
        self.assertIsNone(child.get_source_range())
        for obj in (top, child, top.get_term("a"), top.get_net("and_wire")):
            self.assertTrue(obj.has_source_references())
            self.assertIsNotNone(obj.get_source_declaration())
            self.assertEqual([], obj.get_source_origins())
        concat = netlist.Net([], net_concat=[top.get_net("and_wire")])
        self.assertIsNone(concat.get_source_declaration())
        self.assertEqual([], concat.get_source_origins())
        self.assertFalse(concat.has_source_references())

    def test_missing_source_declarations(self):
        netlist.reset()
        top = netlist.create_top("top")
        term = top.create_input_term("a")
        net = top.create_net("n")
        for obj in (top, term, net):
            self.assertIsNone(obj.get_source_declaration())
            self.assertEqual([], obj.get_source_origins())
            self.assertFalse(obj.has_source_references())
        self.assertIsNone(top.get_model_source_declaration())

    def test_yosys_cross_probing(self):
        import tempfile
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "yosys.v")
            with open(path, "w", encoding="utf-8") as output:
                output.write('(* src="definition.sv:1.1-2.1" *) module cell(input a, output y); endmodule\n'
                             'module top(input a, output y);\n'
                             '(* src="rtl.sv:8.70000-8.80000|rtl.sv:8.70000-8.80000" *) cell u(a,y);\n'
                             'endmodule\n')
            netlist.reset()
            top = netlist.load_gate_level_verilog(path, netlist.GateLevelVerilogConfig(yosys_source_attributes=True))
            child = top.get_child_instance("u")
            self.assertEqual(path, child.get_source_declaration().range.file)
            self.assertEqual(3, child.get_source_declaration().range.line)
            self.assertEqual(1, child.get_model_source_declaration().range.line)
            self.assertEqual(path, child.get_model_source_declaration().range.file)
            origins = child.get_source_origins()
            self.assertEqual(1, len(origins))
            self.assertEqual("yosys", origins[0].provider)
            self.assertIsNone(origins[0].language)
            self.assertIsNone(origins[0].representation)
            self.assertEqual(70000, origins[0].range.column)
            self.assertIsNone(child.get_source_range())
            os.unlink(path)
            self.assertEqual("rtl.sv", child.get_source_origins()[0].range.file)
        with self.assertRaises(TypeError):
            netlist.GateLevelVerilogConfig(yosys_source_attributes="yes")

    def test(self):
        top = netlist.get_top()
        self.assertIsNotNone(top)
        top_attributes = list(top.get_attributes())
        self.assertEqual(3, len(top_attributes))
        # (* MODULE_ATTRIBUTE = "Top level simple_netlist module", MODULE_VERSION = "1.0" *)
        # (* VERSION = 3 *)
        self.assertEqual('MODULE_ATTRIBUTE', top_attributes[0].get_name())
        self.assertEqual('Top level simple_netlist module', top_attributes[0].get_value())
        self.assertEqual('MODULE_VERSION', top_attributes[1].get_name())
        self.assertEqual('1.0', top_attributes[1].get_value())
        self.assertEqual('VERSION', top_attributes[2].get_name())
        self.assertEqual('3', top_attributes[2].get_value())

        and2_inst = top.get_child_instance('and2_inst')
        self.assertIsNotNone(and2_inst)
        self.assertEqual(3, and2_inst.count_attributes())
        and2_attributes = list(and2_inst.get_attributes())
        self.assertEqual(3, len(and2_attributes))
        self.assertEqual('INSTANCE_ATTRIBUTE_AND', and2_attributes[0].get_name())
        self.assertTrue(and2_attributes[0].has_value())
        self.assertEqual('and2_inst', and2_attributes[0].get_value())
        self.assertEqual('description', and2_attributes[1].get_name())
        self.assertTrue(and2_attributes[1].has_value())
        self.assertEqual('2-input AND gate instance', and2_attributes[1].get_value())
        self.assertEqual('VERSION', and2_attributes[2].get_name())
        self.assertTrue(and2_attributes[2].has_value())
        self.assertEqual('3', and2_attributes[2].get_value())

        #   get attributes on term
        # (* INPUT_ATTRIBUTE_A = "Input signal A" *)
        top_a = top.get_term('a')
        self.assertIsNotNone(top_a)
        top_a_attributes = list(top_a.get_attributes())
        self.assertEqual(1, len(top_a_attributes))
        self.assertEqual(1, top_a.count_attributes())
        self.assertEqual("INPUT_ATTRIBUTE_A", top_a_attributes[0].get_name())
        self.assertEqual("Input signal A", top_a_attributes[0].get_value())

        # (* WIRE_ATTRIBUTE = "Wire connecting AND gate output to top output" *)
        top_and_wire = top.get_net('and_wire')
        self.assertIsNotNone(top_and_wire)
        top_and_wire_attributes = list(top_and_wire.get_attributes())
        self.assertEqual(1, len(top_and_wire_attributes))
        self.assertEqual(1, top_and_wire.count_attributes())
        self.assertEqual("WIRE_ATTRIBUTE", top_and_wire_attributes[0].get_name())
        self.assertEqual("Wire connecting AND gate output to top output", top_and_wire_attributes[0].get_value())

if __name__ == '__main__':
    faulthandler.enable()
    unittest.main()
