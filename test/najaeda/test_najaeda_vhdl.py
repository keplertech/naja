# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

from najaeda import netlist


class NajaEDAVHDLTest(unittest.TestCase):
    def tearDown(self):
        netlist.reset()

    def test_unbound_package_component(self):
        from najaeda import naja

        with tempfile.TemporaryDirectory() as directory:
            package = Path(directory) / "parts.vhd"
            package.write_text("""
library ieee;
use ieee.std_logic_1164.all;
package parts is
  constant idle : std_logic := '0';
  component SourceCell is
    generic (Mask : bit_vector(3 downto 0) := "1000"; Enable : bit := '1');
    port (A : in std_logic; B : in std_logic := idle;
          Y : out std_logic_vector(2 to 3));
  end component;
end;
""", encoding="utf-8")
            source = Path(directory) / "top.vhd"
            source.write_text("""
library ieee;
use ieee.std_logic_1164.all;
library cells;
use cells.parts.all;
entity top is port(a : in std_logic; q : out std_logic); end;
architecture rtl of top is
  signal clocks : std_logic_vector(2 to 3);
begin
  first_i: sourcecell generic map(mask => "0011", enable => '0')
    port map(a => a, y => clocks);
  second_i: SourceCell generic map("0110") port map(a, open, open);
  third_i: sourcecell port map(a, open, open);
  process(clocks(2)) begin
    if rising_edge(clocks(2)) then q <= a; end if;
  end process;
end;
""", encoding="utf-8")
            db = naja.NLDB.create(naja.NLUniverse.create())
            db.loadVHDL(str(package), library="cells")
            with self.assertRaisesRegex(RuntimeError, "missing entity: sourcecell"):
                db.loadVHDL(str(source), library="work")
            report = Path(directory) / "warnings.log"
            top = db.loadVHDL(files=[str(source)], library="work", blackbox_unknown_components=True,
                              diagnostics_report_path=str(report))
            first = top.getInstance("first_i")
            model = first.getModel()
            self.assertTrue(model.isBlackBox())
            self.assertTrue(model.isLeaf())
            self.assertEqual(model.getName(), "SourceCell")
            self.assertEqual(model.getLibrary().getName(), "cells")
            self.assertEqual((model.getTerm("Y").getMSB(), model.getTerm("Y").getLSB()), (2, 3))
            self.assertEqual(first.getInstTerm(model.getTerm("Y").getBusTermBit(2)).getNet(),
                             top.getNet("clocks").getBit(2))
            self.assertEqual({p.getName(): p.getValue() for p in model.getParameters()},
                             {"Mask": "4'b1000", "Enable": "1'b1"})
            for name, expected in (("first_i", {"Mask": "4'b0011", "Enable": "1'b0"}),
                                   ("second_i", {"Mask": "4'b0110"}), ("third_i", {})):
                instance = top.getInstance(name)
                self.assertEqual(instance.getModel(), model)
                self.assertEqual({p.getName(): p.getValue() for p in instance.getInstParameters()}, expected)
                self.assertTrue(instance.getInstTerm(model.getTerm("B")).getNet().isConstant0())
            self.assertNotIn("undriven", report.read_text().lower())
            with self.assertRaisesRegex(RuntimeError, "missing entity: sourcecell"):
                db.loadVHDL(str(source), library="work", diagnostics_report_path=None)

    def test_unbound_local_component(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "top.vhd"
            source.write_text("""
entity top is port(a : in bit; y : out bit); end;
architecture rtl of top is
  component device is port(x : in bit; z : out bit); end component;
begin
  u: device port map(a, y);
end;
""", encoding="utf-8")
            top = netlist.load_vhdl(source, blackbox_unknown_components=True, diagnostics_report_path=None)
            self.assertTrue(top.get_child_instance("u").is_blackbox())

    def test_component_generic_defaults(self):
        from najaeda import naja

        source = """
entity leaf is generic(enabled : boolean := false; count : natural := 2);
  port(a : in bit; y : out bit); end;
architecture rtl of leaf is begin
  yes_g: if enabled generate y <= not a; end generate;
  no_g: if not enabled generate y <= a; end generate;
end;
entity top is port(a : in bit; y0, y1, y2 : out bit); end;
architecture rtl of top is
  component leaf is generic(enabled : boolean := true; count : natural := 7);
    port(a : in bit; y : out bit); end component;
begin
  first_i: leaf port map(a, y0);
  second_i: leaf generic map(enabled => false) port map(a, y1);
  direct_i: entity work.leaf port map(a, y2);
end;
"""
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "input.vhd"
            path.write_text(source, encoding="utf-8")
            db = naja.NLDB.create(naja.NLUniverse.create())
            top = db.loadVHDL(str(path), top="top", diagnostics_report_path=None)
            expected = {
                "first_i": {"enabled": "true", "count": "7"},
                "second_i": {"enabled": "false", "count": "7"},
                "direct_i": {"enabled": "false", "count": "2"},
            }
            for instance in top.getNonPrimitiveInstances():
                self.assertEqual(expected[instance.getName()], {
                    parameter.getName(): parameter.getValue()
                    for parameter in instance.getModel().getParameters()})

    def test_dump_defaulted_bus_constants(self):
        from najaeda import naja

        for value in ("0", "1"):
            for internal in (False, True):
                with self.subTest(value=value, internal=internal):
                    netlist.reset()
                    target = "lane" if internal else "y"
                    source = f"""
entity top is port(s : in bit; a : in bit_vector(2 downto 0);
  b : in bit_vector(3 downto 0); y : out bit_vector(10 downto 0)); end;
architecture rtl of top is
  {"signal lane : bit_vector(10 downto 0);" if internal else ""}
begin
  process(s, a, b) begin
    {target} <= (others => '{value}');
    if s = '1' then
      {target}(2 downto 0) <= a;
      {target}(10 downto 7) <= b;
    end if;
  end process;
  {"y <= lane;" if internal else ""}
end;
"""
                    with tempfile.TemporaryDirectory() as directory:
                        path = Path(directory) / "input.vhd"
                        path.write_text(source, encoding="utf-8")
                        universe = naja.NLUniverse.create()
                        db = naja.NLDB.create(universe)
                        db.loadVHDL(str(path), top="top", diagnostics_report_path=None)
                        top = next(iter(db.getLibraries())).getSNLDesign("top")
                        bus = top.getNet(target)
                        self.assertIsNotNone(bus)
                        if internal:
                            for bit in range(3, 7):
                                self.assertEqual("Assign" + value, bus.getBit(bit).getTypeAsString())
                        top.dumpGateLevelVerilog(directory, "output.v")
                        text = (Path(directory) / "output.v").read_text()
                        drivers = {bit: [] for bit in range(11)}
                        pattern = (rf"assign {target}\[(\d+)(?::(\d+))?\]"
                                   r"\s*=\s*(\d+)'b([01]+);")
                        for match in re.finditer(pattern, text):
                            first = int(match[1])
                            last = int(match[2]) if match[2] else first
                            bits = range(first, last - 1, -1)
                            self.assertEqual(len(bits), int(match[3]))
                            self.assertEqual(len(bits), len(match[4]))
                            for bit, constant in zip(bits, match[4]):
                                drivers[bit].append(constant)
                        for bit in range(11):
                            self.assertEqual([value] if 3 <= bit <= 6 else [], drivers[bit])

    def test_load_vhdl(self):
        source = """\
entity inverter is port(a : in bit; y : out bit); end;
architecture rtl of inverter is begin y <= not a; end;
"""
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "inverter.vhd"
            path.write_text(source, encoding="utf-8")
            with self.assertWarnsRegex(RuntimeWarning, "VHDL parser is in Beta mode"):
                top = netlist.load_vhdl(path)

        self.assertEqual("inverter", top.get_model_name())
        self.assertEqual(2, top.count_terms())
        self.assertEqual(1, top.count_input_terms())
        self.assertEqual(1, top.count_output_terms())

    @unittest.skipUnless(shutil.which("iverilog") and shutil.which("vvp"),
                         "Icarus Verilog is required for RAM simulation")
    def test_shared_variable_ram_holds_outputs_on_writes(self):
        source = """
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
entity top is port(c0, c1, store0, store1 : in std_logic;
  a, b : in unsigned(0 downto 0); d0, d1 : in bit_vector(1 downto 0);
  q0, q1 : out bit_vector(1 downto 0)); end;
architecture rtl of top is
  type words is array (0 to 1) of bit_vector(1 downto 0);
  shared variable buffer_mem : words := ("01", "10");
begin
  process(c0) begin
    if rising_edge(c0) then
      if store0 = '1' then buffer_mem(to_integer(a)) := d0;
      else q0 <= buffer_mem(to_integer(b)); end if;
    end if;
  end process;
  process(c1) begin
    if rising_edge(c1) then
      if store1 = '1' then buffer_mem(to_integer(b)) := d1;
      else q1 <= buffer_mem(to_integer(b)); end if;
    end if;
  end process;
end;
"""
        bench = """
module tb;
  reg c0 = 0, c1 = 0, store0 = 0, store1 = 0, a = 0, b = 0;
  reg [1:0] d0 = 3, d1 = 0;
  wire [1:0] q0, q1;
  top dut(c0, c1, store0, store1, a, b, d0, d1, q0, q1);
  task tick0; begin #1 c0 = 1; #1 c0 = 0; end endtask
  task tick1; begin #1 c1 = 1; #1 c1 = 0; end endtask
  initial begin
    tick0; tick1;
    if ({q0, q1} !== 4'b0101) $fatal(1, "initial words");
    store0 = 1; b = 1; tick0;
    if ({q0, q1} !== 4'b0101) $fatal(1, "hold on different-address write");
    store1 = 1; tick1;
    if ({q0, q1} !== 4'b0101) $fatal(1, "hold on same-address write");
    store0 = 0; tick0;
    if ({q0, q1} !== 4'b0001) $fatal(1, "read back port 1 write");
    store1 = 0; b = 0; tick1;
    if ({q0, q1} !== 4'b0011) $fatal(1, "read back port 0 write");
    $finish;
  end
endmodule
"""
        with tempfile.TemporaryDirectory() as directory:
            directory = Path(directory)
            path = directory / "input.vhd"
            path.write_text(source, encoding="utf-8")
            top = netlist.load_vhdl(path, diagnostics_report_path=None)
            dump = directory / "design.v"
            top.dump_gate_level_verilog(str(dump))
            tb = directory / "tb.v"
            tb.write_text(bench, encoding="utf-8")
            simulator = directory / "simulation"
            sources = [dump, tb, *directory.glob("naja_primitives.v")]
            subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", simulator, *sources], check=True)
            result = subprocess.run(["vvp", simulator], text=True, capture_output=True)
            self.assertEqual(0, result.returncode, result.stdout + result.stderr)

    def test_source_references_across_libraries_and_snapshot(self):
        leaf_source = """\
-- File-local coordinates, independent of library concatenation.
library ieee; use ieee.std_logic_1164.all;
entity leaf is generic(n : positive);
  port(clk, a : in std_logic; y : out std_logic_vector(n-1 downto 0));
end;
library ieee; use ieee.std_logic_1164.all;
architecture rtl of leaf is begin
  lanes: for i in 0 to n-1 generate
    process(clk) begin
      if rising_edge(clk) then y(i) <= not a; end if;
    end process;
  end generate;
end;
"""
        top_source = """\
-- This file must keep its own line numbering.
library ieee; use ieee.std_logic_1164.all;
entity top is port(clk, a : in std_logic; y : out std_logic_vector(1 downto 0)); end;
library ieee; use ieee.std_logic_1164.all;
library cells;
architecture rtl of top is begin
  u: entity cells.leaf generic map(2) port map(clk, a, y);
end;
"""
        with tempfile.TemporaryDirectory() as directory:
            leaf = Path(directory) / "leaf.vhd"
            top_file = Path(directory) / "top.vhd"
            leaf.write_text(leaf_source, encoding="utf-8")
            top_file.write_text(top_source, encoding="utf-8")
            universe = netlist.naja.NLUniverse.create()
            db = netlist.naja.NLDB.create(universe)
            db.loadVHDL(str(leaf), library="cells", diagnostics_report_path=None)
            top = netlist.load_vhdl(top_file, diagnostics_report_path=None)
            self.assertEqual(str(top_file), top.get_source_declaration().range.file)
            self.assertEqual(3, top.get_source_declaration().range.line)
            child = top.get_child_instance("u")
            self.assertEqual(7, child.get_source_declaration().range.line)
            self.assertEqual(str(top_file), child.get_source_declaration().range.file)
            self.assertEqual([], child.get_source_origins())
            self.assertEqual(3, child.get_model_source_declaration().range.line)
            self.assertEqual(str(leaf), child.get_model_source_declaration().range.file)
            port = child.get_term("y").get_source_declaration()
            self.assertEqual(4, port.range.line)
            self.assertEqual("naja-vhdl", port.provider)
            self.assertEqual("vhdl", port.language)
            self.assertEqual("rtl", port.representation)
            model = db.getLibrary("cells").getSNLDesign(child.get_model_name())
            gates = list(model.getInstances())
            self.assertTrue(gates)
            for gate in gates:
                self.assertIsNone(gate.getSourceDeclaration())
                self.assertTrue(gate.getSourceOrigins())
                for origin in gate.getSourceOrigins():
                    self.assertEqual(str(leaf), origin[0][0])
                    self.assertIn(origin[0][1], (9, 10))
            def source_state(model):
                objects = ([model] + list(model.getInstances()) + list(model.getNets()) +
                           list(model.getBitNets()) + list(model.getTerms()) + list(model.getBitTerms()))
                return [(obj.getNLID().toTuple(), obj.getSourceLoc(),
                         obj.getSourceDeclaration(), obj.getSourceOrigins()) for obj in objects]

            expected = source_state(model)
            snapshot = Path(directory) / "snapshot"
            netlist.dump_naja_if(str(snapshot))
            leaf.unlink()
            top_file.unlink()
            netlist.reset()
            netlist.load_naja_if(str(snapshot))
            child = netlist.get_top().get_child_instance("u")
            self.assertEqual(port, child.get_term("y").get_source_declaration())
            model = netlist.naja.NLUniverse.get().getTopDesign().getInstance("u").getModel()
            self.assertEqual(expected, source_state(model))

    def test_source_references_batch_and_cached_logic(self):
        with tempfile.TemporaryDirectory() as directory:
            leaf = Path(directory) / "a_leaf.vhd"
            top_file = Path(directory) / "z_top.vhd"
            leaf.write_bytes(b"-- first unit\r\nentity leaf is port(a : in bit; y : out bit); end;\r\n"
                             b"architecture rtl of leaf is begin y <= not a; end;")
            top_file.write_text("-- second unit\nentity top is port(a : in bit; y : out bit); end;\n"
                                "architecture rtl of top is begin\n"
                                "  u: entity work.leaf port map(a, y);\nend;")
            for files in ([leaf, top_file], [top_file, leaf]):
                top = netlist.load_vhdl(files, diagnostics_report_path=None)
                self.assertEqual(str(top_file), top.get_source_declaration().range.file)
                self.assertEqual(2, top.get_source_declaration().range.line)
                child = top.get_child_instance("u")
                self.assertEqual(4, child.get_source_declaration().range.line)
                self.assertEqual(str(leaf), child.get_model_source_declaration().range.file)
                self.assertEqual(2, child.get_model_source_declaration().range.line)
                netlist.reset()
            top_file.write_text("entity top is port(a, b : in bit; y, z : out bit); end;\n"
                                "architecture rtl of top is begin\n"
                                "  y <= a and b;\n  z <= a and b;\nend;")
            netlist.load_vhdl(top_file, diagnostics_report_path=None)
            model = netlist.naja.NLUniverse.get().getTopDesign()
            gates = [gate for gate in model.getInstances()
                     if gate.getModel().isWordBitwiseGate()
                     and gate.getModel().getWordBitwiseGateType() == "and"]
            self.assertEqual(1, len(gates))
            self.assertEqual([3, 4], [ref[0][1] for ref in gates[0].getSourceOrigins()])

    def test_load_vhdl_batch(self):
        with tempfile.TemporaryDirectory() as directory:
            leaf = Path(directory) / "leaf.vhd"
            top_file = Path(directory) / "top.vhd"
            leaf.write_text("entity leaf is port(a : in bit; y : out bit); end; "
                            "architecture rtl of leaf is begin y <= not a; end;")
            top_file.write_text("entity top is port(a : in bit; y : out bit); end; "
                                "architecture rtl of top is begin "
                                "u: entity work.leaf port map(a, y); end;")
            for files in ([leaf, top_file], [top_file, leaf]):
                top = netlist.load_vhdl(files, diagnostics_report_path=None)
                self.assertEqual(top.get_model_name(), "top")
                self.assertEqual(top.count_child_instances(), 1)
                self.assertEqual(next(top.get_child_instances()).get_model_name(), "leaf")
                netlist.reset()
        with self.assertRaises(ValueError):
            netlist.load_vhdl([])
        with self.assertRaises(TypeError):
            netlist.load_vhdl([1])

    def test_hdl_destination_library(self):
        with tempfile.TemporaryDirectory() as directory:
            vhdl = Path(directory) / "leaf.vhd"
            sv = Path(directory) / "leaf.sv"
            vhdl.write_text("entity leaf is port(a : in bit; y : out bit); end; "
                            "architecture rtl of leaf is begin y <= a; end;")
            sv.write_text("module leaf(input a, output y); assign y = a; endmodule")
            for loader, path in ((netlist.load_vhdl, vhdl),
                                 (netlist.load_system_verilog, str(sv))):
                with self.subTest(loader=loader.__name__):
                    for invalid in (None, 1):
                        with self.assertRaises(TypeError):
                            loader(path, library=invalid)
                    with self.assertRaises(ValueError):
                        loader(path, library="")
                    top = loader(path, library="Cells")
                    self.assertEqual(top.get_model_name(), "leaf")
                    self.assertIsNotNone(netlist.naja.NLUniverse.get().getTopDB().getLibrary("Cells"))
                    netlist.reset()

    def test_top_generics(self):
        from najaeda import naja

        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "top.vhd"
            path.write_text("""
entity top is
  generic(n : integer range 1 to 5; tag : string := ""; flag : boolean := false;
          mask : bit_vector(n-1 downto 0) := (others => '0'));
  port(y : out bit_vector(n-1 downto 0));
end;
architecture rtl of top is begin y <= (others => '0'); end;
""")
            db = naja.NLDB.create(naja.NLUniverse.create())
            self.assertIsNone(db.loadVHDL(str(path), diagnostics_report_path=None))
            for overrides, name in [
                ({"unknown": "1"}, "unknown"), ({"n": "6"}, "generic n"),
                ({"n": "2", "N": "3"}, "duplicate"), ({"n": "2", "flag": "1"}, "flag"),
                ({"n": "2", "tag": '"unterminated'}, "tag"), ({"flag": "true"}, "missing generic value: n"),
                ({"n": "2; 3"}, "generic n"), ({"n": "2", "mask": '"001"'}, "mask"),
            ]:
                with self.subTest(overrides=overrides), self.assertRaisesRegex(RuntimeError, name):
                    db.loadVHDL(str(path), generics=overrides, diagnostics_report_path=None)
            for invalid in ([], {1: "2"}, {"n": 2}):
                with self.assertRaises(TypeError):
                    db.loadVHDL(str(path), generics=invalid)
            top = db.loadVHDL(str(path), generics={"N": "3", "tag": '"a""b"'}, diagnostics_report_path=None)
            self.assertEqual(top.getParameter("tag").getValue(), '"a""b"')
            self.assertEqual(top.getParameter("n").getValue(), "3")

    def test_generic_on_entity_without_generics(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "plain.vhd"
            path.write_text("entity plain is port(y : out bit); end; "
                            "architecture rtl of plain is begin y <= '0'; end;")
            with self.assertRaisesRegex(RuntimeError, "unknown generic.*width"):
                netlist.load_vhdl(path, top="plain", generics={"width": "4"}, diagnostics_report_path=None)

    def test_inferred_top_generics(self):
        with tempfile.TemporaryDirectory() as directory:
            leaf = Path(directory) / "leaf.vhd"
            root = Path(directory) / "root.vhd"
            leaf.write_text("""
entity leaf is generic(n : positive := 2); port(y : out bit_vector(n-1 downto 0)); end;
architecture rtl of leaf is begin y <= (others => '0'); end;
""")
            root.write_text("""
entity root is generic(n : positive := 1); port(y : out bit_vector(n-1 downto 0)); end;
architecture rtl of root is begin
  u: entity work.leaf port map(y(1 downto 0));
  y(n-1 downto 2) <= (others => '1');
end;
""")
            top = netlist.load_vhdl([root, leaf], generics={"N": "4"}, diagnostics_report_path=None)
            self.assertEqual(top.get_model_name(), "root")
            design = netlist.naja.NLUniverse.get().getTopDesign()
            self.assertEqual(design.getTerm("y").getWidth(), 4)
            self.assertEqual(design.getInstance("u").getModel().getParameter("n").getValue(), "2")

    def test_load_boolean_generic_default(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "boolean.vhd"
            path.write_text("entity top is generic(enabled : boolean := true); "
                            "port(a : in bit; y : out bit); end; "
                            "architecture rtl of top is begin y <= a when enabled else not a; end;")
            top = netlist.load_vhdl(path, library="BooleanCells", diagnostics_report_path=None)
            self.assertEqual(top.get_model_name(), "top")
            self.assertEqual(top.count_terms(), 2)

    def test_load_vhdl_warning_report(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "diagnostic.vhd"
            report = Path(directory) / "reports" / "warnings.log"
            path.write_text("entity e is port(y : out bit); end; "
                            "architecture rtl of e is begin assert false; "
                            "assert false; y <= '1'; end;", encoding="utf-8")
            top = netlist.load_vhdl(path, diagnostics_report_path=report)
            self.assertEqual(top.get_model_name(), "e")
            report_bytes = report.read_bytes()
            self.assertEqual(report_bytes.count(b"[ignored-assertion]"), 2,
                             f"Unexpected VHDL diagnostics report: {report_bytes!r}")
            netlist.reset()
            netlist.load_vhdl(path, diagnostics_report_path=None)
            with self.assertRaises(TypeError):
                netlist.load_vhdl(path, diagnostics_report_path=1)
            with self.assertRaises(ValueError):
                netlist.load_vhdl(path, diagnostics_report_path="")

    def test_load_vhdl_hierarchy_with_explicit_top(self):
        source = """\
entity leaf is port(a : in bit; y : out bit); end;
architecture rtl of leaf is begin y <= not a; end;
entity top is port(a : in bit; y : out bit); end;
architecture structural of top is begin
  u0: entity work.leaf port map(a, y);
end;
"""
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "hierarchy.vhdl"
            path.write_text(source, encoding="utf-8")
            top = netlist.load_vhdl(path, top="TOP")

        self.assertEqual("top", top.get_model_name())
        self.assertEqual(1, top.count_child_instances())
        self.assertEqual("leaf", next(top.get_child_instances()).get_model_name())

    def test_load_vhdl_validates_arguments_before_native_loading(self):
        with self.assertRaisesRegex(TypeError, "VHDL file must be a path string"):
            netlist.load_vhdl(1)
        with self.assertRaisesRegex(ValueError, "VHDL file must not be empty"):
            netlist.load_vhdl(" ")
        with self.assertRaisesRegex(TypeError, "top must be a str or None"):
            netlist.load_vhdl("missing.vhd", top=1)
        with self.assertRaisesRegex(ValueError, "top must not be empty"):
            netlist.load_vhdl("missing.vhd", top=" ")

        missing = Path(tempfile.gettempdir()) / "najaeda-missing-vhdl-file.vhd"
        with self.assertRaises(FileNotFoundError) as context:
            netlist.load_vhdl(missing)
        self.assertIn(repr(str(missing)), str(context.exception))
        self.assertIn("resolved to", str(context.exception))

        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaisesRegex(ValueError, "VHDL input path is not a file"):
                netlist.load_vhdl(directory)

    def test_load_vhdl_rejects_bytes_source_pathlike(self):
        class BytesPath:
            def __fspath__(self):
                return b"source.vhd"

        for source in (BytesPath(), [BytesPath()]):
            with self.subTest(source=source):
                with self.assertRaisesRegex(TypeError, "^VHDL file must be a path string$"):
                    netlist.load_vhdl(source)

    def test_load_vhdl_rejects_bytes_report_pathlike(self):
        class BytesPath:
            def __fspath__(self):
                return b"warnings.log"

        with self.assertRaisesRegex(TypeError, "diagnostics_report_path must be a path string"):
            netlist.load_vhdl("missing.vhd", diagnostics_report_path=BytesPath())


if __name__ == "__main__":
    unittest.main()
