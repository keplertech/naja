# SPDX-FileCopyrightText: 2026 The Naja authors
#
# SPDX-License-Identifier: Apache-2.0

import doctest
import os
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import faulthandler
from pathlib import Path

from najaeda import netlist, naja

systemverilog_benchmarks = os.environ.get("SYSTEMVERILOG_BENCHMARKS_PATH")
if not systemverilog_benchmarks:
    verilog_benchmarks = os.environ.get("VERILOG_BENCHMARKS_PATH")
    if verilog_benchmarks:
        systemverilog_benchmarks = str(
            Path(verilog_benchmarks).parent.parent / "systemverilog" / "benchmarks")
najaeda_test_path = os.environ.get("NAJAEDA_TEST_PATH")
if not najaeda_test_path:
    najaeda_test_path = os.getcwd()


class NajaEDASystemVerilogTest(unittest.TestCase):
    def tearDown(self):
        netlist.reset()

    def test_netlist_module_example(self):
        examples = doctest.DocTestFinder(recurse=False).find(netlist)
        self.assertEqual(len(examples), 1)
        doctest.DebugRunner().run(examples[0])

    @unittest.skipUnless(shutil.which("iverilog") and shutil.which("vvp"),
                         "Icarus Verilog is required for RTL comparison")
    def test_always_comb_runtime_loop_bound(self):
        rtl = """
module top(input logic [1:0] count, offset, input logic [13:0] data,
           output logic [7:0] selected, output logic [3:0] flags,
           output logic [2:0] total, rebound);
  always_comb begin
    selected = 8'h35;
    for (int unsigned i = 0; i <= count; i++)
      selected[i * 2 +: 2] = data[(offset + i) * 2 +: 2];
  end
  always_comb begin
    flags = 4'b1010;
    for (int j = 1; count >= j; ++j)
      flags[j] = 1'b1;
  end
  always_comb begin
    logic [1:0] limit;
    total = '0;
    limit = count;
    for (int k = 0; k < limit; ++k) begin
      total = total + 1;
      limit = limit - 1;
    end
    rebound = '0;
    limit = 1;
    for (int k = 0; k <= limit; ++k) begin
      rebound = rebound + 1;
      limit = count;
    end
  end
endmodule
"""
        bench = """
module tb;
  logic [1:0] count, offset;
  logic [13:0] data;
  wire [17:0] actual, expected;
  top dut(count, offset, data, actual[17:10], actual[9:6], actual[5:3], actual[2:0]);
  reference_rtl ref_dut(count, offset, data,
                       expected[17:10], expected[9:6], expected[5:3], expected[2:0]);
  initial begin
    for (int i = 0; i < 16; ++i) begin
      {count, offset} = i[3:0];
      for (int bit_index = 0; bit_index < 14; ++bit_index) begin
        data = 14'b1 << bit_index;
        #1;
        if (actual !== expected)
          $fatal(1, "count=%0d offset=%0d data=%h actual=%h expected=%h",
                 count, offset, data, actual, expected);
      end
    end
    $finish;
  end
endmodule
"""
        with tempfile.TemporaryDirectory() as directory:
            directory = Path(directory)
            source = directory / "source.sv"
            source.write_text(rtl)
            design = netlist.load_system_verilog(str(source), diagnostics_report_path=None)
            dump = directory / "design.v"
            design.dump_gate_level_verilog(str(dump))
            tb = directory / "tb.sv"
            tb.write_text(rtl.replace("module top(", "module reference_rtl(") + bench)
            simulator = directory / "simulation"
            sources = [str(dump), str(tb)]
            primitives = directory / "naja_primitives.v"
            if primitives.exists():
                sources.append(str(primitives))
            subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", str(simulator), *sources],
                           check=True)
            result = subprocess.run(["vvp", str(simulator)], text=True, capture_output=True)
            self.assertEqual(0, result.returncode, result.stdout + result.stderr)

    @unittest.skipUnless(shutil.which("iverilog") and shutil.which("vvp"),
                         "Icarus Verilog is required for RTL comparison")
    def test_runtime_loop_assignment_steps(self):
        rtl = """
module top(input logic [1:0] count, input logic [4:0] data,
           output logic [4:0] a, b, c);
  always_comb begin
    logic [1:0] limit;
    limit = count ^ 2'b01;
    a = data;
    for (int i = 0; i <= limit; i = i + 1)
      a[i] = ~data[i];
    b = data;
    for (int i = 0; i < count; i = 1 + i)
      b[i] = 1'b0;
    c = data;
    for (int i = 1; count >= i; i += 1)
      c[i] = 1'b1;
  end
endmodule
"""
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "source.sv"
            path.write_text(rtl)
            design = netlist.load_system_verilog(str(path), diagnostics_report_path=None)
            dump = path.with_suffix(".v")
            design.dump_gate_level_verilog(str(dump))
            bench = path.with_name("bench.sv")
            bench.write_text(rtl.replace("module top(", "module reference_rtl(") + """
module tb;
  logic [1:0] count;
  logic [4:0] data;
  wire [14:0] actual, expected;
  top dut(count, data, actual[14:10], actual[9:5], actual[4:0]);
  reference_rtl original(count, data, expected[14:10], expected[9:5], expected[4:0]);
  initial begin
    for (int i = 0; i < 128; i++) begin
      {count, data} = i[6:0];
      #1;
      if (actual !== expected) $fatal(1, "input=%d got=%h expected=%h", i, actual, expected);
    end
    $finish;
  end
endmodule
""")
            simulator = path.with_name("simulation")
            sources = [str(dump), str(bench)]
            primitives = path.with_name("naja_primitives.v")
            if primitives.exists():
                sources.append(str(primitives))
            subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", str(simulator), *sources],
                           check=True)
            subprocess.run(["vvp", str(simulator)], check=True)

    def test_runtime_loop_rejects_unsafe_assignment_steps(self):
        for step in ("i = i + 2", "i = i + stride", "i = 2'(i + 1)", "i -= 1"):
            with self.subTest(step=step), tempfile.TemporaryDirectory() as directory:
                path = Path(directory) / "source.sv"
                path.write_text(f"""
module top(input logic [1:0] count, stride, output logic value);
  always_comb begin
    value = 0;
    for (int i = 0; i <= count; {step})
      value = ~value;
  end
endmodule
""")
                with self.assertRaisesRegex(RuntimeError, "unsupported non-constant for-loop bound"):
                    netlist.load_system_verilog(str(path), diagnostics_report_path=None)
                netlist.reset()

    def test_always_comb_rejects_unsupported_runtime_loop_bound(self):
        cases = (
            ("logic [31:0]", "int", "value = ~value;",
             "unsupported non-constant for-loop bound expression"),
            ("logic [1:0]", "logic [1:0]", "value = ~value;",
             "unsupported non-constant for-loop bound expression"),
            ("logic [1:0]", "int", "if (value) break;",
             "unsupported break or continue in a runtime-bounded for-loop"),
            ("logic [1:0]", "int", "++i;",
             "unsupported write to the control variable of a runtime-bounded for-loop"),
        )
        for bound_type, index_type, body, diagnostic in cases:
            with self.subTest(bound=bound_type, index=index_type, body=body):
                with tempfile.TemporaryDirectory() as directory:
                    source = Path(directory) / "source.sv"
                    source.write_text(f"""
module top(input {bound_type} count, output logic value);
  always_comb begin
    value = 0;
    for ({index_type} i = 0; i <= count; ++i) begin
      {body}
    end
  end
endmodule
""")
                    with self.assertRaisesRegex(RuntimeError, diagnostic):
                        netlist.load_system_verilog(str(source), diagnostics_report_path=None)
                netlist.reset()

    def test_inlined_branch_local_replay(self):
        for branch in (
            "if (select) result = data; else begin WORK end",
            "case (select) 1'b1: result = data; default: begin WORK end endcase",
        ):
            for declaration, work in (
                ("", "for (int i = 0; i < 3; i++) result[i] = data[2-i];"),
                ("", "int temp = int'(data); result = {temp[0], temp[1], temp[2]};"),
                ("int temp;", "temp = int'(data); result = {temp[0], temp[1], temp[2]};"),
            ):
                with (self.subTest(branch=branch, declaration=declaration, work=work),
                      tempfile.TemporaryDirectory() as directory):
                    path = Path(directory) / "source.sv"
                    path.write_text(f"""
module top(input logic sel, input logic [2:0] a, output logic [2:0] y);
  function automatic logic [2:0] choose(logic select, logic [2:0] data);
    logic [2:0] result;
    {declaration}
    {branch.replace("WORK", work)}
    return result;
  endfunction
  assign y = choose(sel, a);
endmodule
""")
                    report = Path(directory) / "diagnostics.log"
                    config = netlist.SystemVerilogConfig(
                        keep_assigns=False, diagnostics_report_path=report)
                    netlist.reset()
                    netlist.load_system_verilog(str(path), config)
                    self.assertFalse("undriven_inlined_local" in report.read_text(),
                                     "branch-local storage has an undriven reader")
                    design = naja.NLUniverse.get().getTopDesign()
                    muxes = [inst for inst in design.getInstances()
                             if inst.getModel().getName().startswith("naja_mux2")]
                    self.assertEqual(["naja_mux2__w1"] * 2,
                                     [mux.getModel().getName() for mux in muxes])
                    def mux_net(mux, name):
                        bit = mux.getModel().getBusTerm(name).getBusTermBit(0)
                        return mux.getInstTerm(bit).getNet()

                    data = design.getBusTerm("a")
                    output = design.getBusTerm("y")
                    for bit in (0, 2):
                        mux, = [mux for mux in muxes
                                if mux_net(mux, "Y") == output.getBusTermBit(bit).getNet()]
                        self.assertEqual(data.getBusTermBit(2 - bit).getNet(), mux_net(mux, "A"))
                        self.assertEqual(data.getBusTermBit(bit).getNet(), mux_net(mux, "B"))
                    self.assertEqual(data.getBusTermBit(1).getNet(), output.getBusTermBit(1).getNet())

    def test_inlined_constant_index_writes(self):
        rtl = """module top(input logic [3:0] data, input logic discard,
                             output logic [-3:0] scattered, output logic [3:0] clipped);
          typedef logic signed [39:0] index_t;
          function automatic logic [-3:0] route(
              logic [3:0] value, logic [4:0][39:0] positions, logic unused);
            logic [-3:0] result;
            for (int j = 0; j < 4; j++)
              result[index_t'(positions[j])] = value[j];
            result[index_t'(positions[4])] = unused;
            return result;
          endfunction
          function automatic logic [3:0] write_slice(
              logic [3:0] value, logic [1:0][39:0] positions);
            logic [3:0] result = value;
            result[index_t'(positions[0]) -: 2] = {value[3], value[2]};
            return result;
          endfunction
          assign scattered = route(
              data, {40'h1000000000, -40'sd1, 40'sd0, -40'sd3, -40'sd2}, discard);
          assign clipped = write_slice(data, {40'd5, 40'd0});
        endmodule
"""
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "source.sv"
            path.write_text(rtl)
            report = Path(directory) / "diagnostics.log"
            config = netlist.SystemVerilogConfig(
                keep_assigns=False, diagnostics_report_path=report)
            netlist.load_system_verilog(str(path), config)
            self.assertNotIn("Undriven net", report.read_text())

        design = naja.NLUniverse.get().getTopDesign()
        self.assertEqual([], list(design.getInstances()))
        data = design.getBusTerm("data")
        for port, output_bits, input_bits in (
            ("scattered", (-2, -3, 0, -1), (0, 1, 2, 3)),
            ("clipped", (0, 1, 2, 3), (3, 1, 2, 3)),
        ):
            output = design.getBusTerm(port)
            for output_bit, input_bit in zip(output_bits, input_bits):
                with self.subTest(port=port, bit=output_bit):
                    self.assertEqual(data.getBusTermBit(input_bit).getNet(),
                                     output.getBusTermBit(output_bit).getNet())

    def run_verilator(self, directory):
        for command in (["verilator", "--binary", "--timing", "-Wno-fatal",
                         "--top-module", "bench", "source.v", "naja_primitives.v", "bench.sv"],
                        ["obj_dir/Vbench"]):
            result = subprocess.run(command, cwd=directory, text=True,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            self.assertEqual(0, result.returncode, result.stdout)

    def test_enum_case_with_empty_default(self):
        for last_arm, default_body, qualifier, latches in (
            ("D: next_state = A;", ";", "unique ", 0),
            ("D: next_state = A;", "begin end", "", 0),
            ("", ";", "unique ", 2),
            ("D: ;", ";", "unique ", 2),
        ):
            with self.subTest(last_arm=last_arm, default_body=default_body,
                              qualifier=qualifier), tempfile.TemporaryDirectory() as directory:
                netlist.reset()
                path = Path(directory) / "dut.sv"
                path.write_text(f"""module dut(input logic clk, reset_n, advance,
                                               output logic [1:0] y);
                  typedef enum logic [1:0] {{A, B, C, D}} state_t;
                  state_t state, next_state;
                  always_comb
                    {qualifier}case (state)
                      A: next_state = advance ? B : A;
                      B: next_state = C;
                      C: next_state = D;
                      {last_arm}
                      default: {default_body}
                    endcase
                  always_ff @(posedge clk or negedge reset_n)
                    if (!reset_n) state <= A;
                    else state <= next_state;
                  assign y = state;
                endmodule""")
                netlist.load_system_verilog(str(path), diagnostics_report_path=None)
                models = [instance.getModel().getName()
                          for instance in naja.NLUniverse.get().getTopDesign().getInstances()]
                self.assertEqual(latches, models.count("naja_dlatch"), models)
                self.assertEqual(1, models.count("naja_dffrn__w2"), models)

    def test_enum_offset_in_unrolled_struct_array_write(self):
        rtl = """
        module source(input logic a, output logic y);
          assign y = a;
        endmodule
        module dut(input logic a, input logic [2:0] b, output logic [3:0] y);
          typedef enum logic [2:0] {START = 1} offset_t;
          typedef struct packed {logic value; logic flag;} item_t;
          item_t items[4];
          source u(a, items[0].value);
          always_comb begin
            for (int unsigned i = 0; i < 3; i++)
              items[INDEX].value = b[i];
          end
          assign y = {items[3].value, items[2].value, items[1].value, items[0].value};
        endmodule
        """
        for index in ("1 + i", "START + i", "i + START"):
            with self.subTest(index=index), tempfile.TemporaryDirectory() as directory:
                netlist.reset()
                path = Path(directory) / "dut.sv"
                path.write_text(rtl.replace("INDEX", index))
                netlist.load_system_verilog(str(path), diagnostics_report_path=None)
                design = naja.NLUniverse.get().getTopDesign()
                models = [inst.getModel().getName() for inst in design.getInstances()]
                self.assertFalse(any(name.startswith(("naja_add", "naja_dlatch", "naja_mux2"))
                                     for name in models), models)
                items = design.getBusNet("items")
                for bit_index in range(1, 8, 2):
                    drivers = [term for term in items.getBit(bit_index).getComponents()
                               if isinstance(term, naja.SNLInstTerm) and
                               term.getDirection() == naja.SNLTerm.Direction.Output]
                    self.assertEqual(1, len(drivers), bit_index)
                    if bit_index == 7:
                        self.assertEqual("u", drivers[0].getInstance().getName())

    def test_inferred_latch_drives_automatic_blackbox_port(self):
        rtl = """
        module dut(input logic enable, input logic [1:0] data);
          logic [1:0] held;
          unavailable_cell u(.value(held));
          always @* begin
            if (enable) held = data;
          end
        endmodule
        """
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "dut.sv"
            path.write_text(rtl, encoding="utf-8")
            netlist.load_system_verilog(
                str(path), diagnostics_report_path=None,
                config=netlist.SystemVerilogConfig(blackbox_unknown_modules=True))

            design = naja.NLUniverse.get().getTopDesign()
            blackbox = design.getInstance("u")
            self.assertTrue(blackbox.getModel().isAutoBlackBox())
            port = blackbox.getModel().getTerm("value")
            self.assertEqual(naja.SNLTerm.Direction.InOut, port.getDirection())
            held = design.getBusNet("held")
            for index in range(2):
                with self.subTest(index=index):
                    bit = held.getBit(index)
                    port_bit = port.getBusTermBit(index)
                    self.assertEqual(bit, blackbox.getInstTerm(port_bit).getNet())
                    drivers = [term for term in bit.getComponents()
                               if isinstance(term, naja.SNLInstTerm) and
                               term.getDirection() == naja.SNLTerm.Direction.Output]
                    self.assertEqual(1, len(drivers))
                    self.assertEqual("naja_dlatch", drivers[0].getInstance().getModel().getName())

    def test_dynamic_struct_array_write_with_external_driver(self):
        rtl = """
        module source(input logic a, output logic y);
          assign y = a;
        endmodule
        module dut(input logic a, sel, output logic [1:0] y);
          typedef struct packed {logic data; logic flag;} pair_t;
          pair_t items[2];
          always_comb items[sel].data = a;
          DRIVER
          assign y = {items[1].data, items[0].data};
        endmodule
        """
        cases = (
            ("source u(a, items[0].flag);", False),
            ("source u(a, items[0].data);", True),
            ("always_comb items[0].data = sel;", True),
        )
        for driver, conflicting in cases:
            with self.subTest(driver=driver), tempfile.TemporaryDirectory() as directory:
                netlist.reset()
                path = Path(directory) / "dut.sv"
                path.write_text(rtl.replace("DRIVER", driver))
                if conflicting:
                    with self.assertRaisesRegex(naja.SystemVerilogUnsupportedError,
                                                "Multiple drivers on latch output"):
                        netlist.load_system_verilog(str(path), diagnostics_report_path=None)
                else:
                    netlist.load_system_verilog(str(path), diagnostics_report_path=None)
                    design = naja.NLUniverse.get().getTopDesign()
                    latches = [inst for inst in design.getInstances()
                               if inst.getModel().getName() == "naja_dlatch"]
                    self.assertEqual(2, len(latches))

    def test_word_compare_widths(self):
        for expression, cell in (
            ("a > b", "naja_lt__w3"),
            ("a > 3'd5", "naja_lt__w3"),
            ("a > 3'(P)", "naja_lt__w3"),
            ("a > 5", "naja_lt__w3"),
            ("a > P", "naja_lt__w3"),
            ("int'(a) > P", "naja_lt__w3"),
            ("a > 9", None),
            ("int'(a) >= 0", None),
            ("int'(a) > -1", None),
            ("$signed(a) > -3'sd1", "naja_lt__w3_s"),
            ("{29'b0, a} <= P", "naja_lt__w3"),
            ("int'(a) == P", "naja_eq__w3"),
            ("int'(a) != 9", None),
        ):
            with self.subTest(expression=expression), tempfile.TemporaryDirectory() as directory:
                netlist.reset()
                path = Path(directory) / "source.sv"
                path.write_text(f"""module dut(input logic [2:0] a, b, output logic y);
                  localparam int P = 5;
                  assign y = {expression};
                endmodule""")
                netlist.load_system_verilog(str(path))
                models = [i.getModel().getName()
                          for i in naja.NLUniverse.get().getTopDesign().getInstances()
                          if not i.getModel().isAssign()]
                if cell is None:
                    self.assertEqual([], models)
                else:
                    self.assertEqual([cell], [name for name in models if name.startswith(
                        ("naja_lt__", "naja_eq__"))])

    def test_narrow_word_operator_equivalence(self):
        rtl = """module dut(input logic [2:0] a, b, output logic [175:0] y);
          localparam int P = 5;
          assign y[13:0] = {a > b, a > 3'd5, a > 3'(P), a > 5, a > P, int'(a) > P,
                            a > 9, int'(a) >= 0, int'(a) > -1, $signed(a) > -3'sd1,
                            int'(a) == P, a != 9, {29'b0, a} <= P,
                            int'(3'($signed(a) + $signed(b))) >= 0};
          assign y[45:14] = int'(a) + int'(b);
          assign y[77:46] = int'(a) - int'(b);
          assign y[109:78] = (32'd24 | {29'b0, a}) - int'(b);
          assign y[141:110] = int'(a) << b;
          assign y[144:142] = 3'(int'(a) - int'(b));
          assign y[146:145] = 2'(int'(a) << b);
          assign y[147] = (int'(a) + int'(b)) > 7;
          assign y[148] = (int'(a) + (1 << b)) > 6;
          assign y[149] = 4 >= ((1 << a) + int'(b));
          assign y[150] = (int'(a) + (1 << {b, a})) > 6;
          assign y[161:151] = (1 << (1 << b)) - 1;
          assign y[164:162] = 3'(int'(a) + int'(b));
          assign y[166:165] = {int'(a) - int'(b)}[2:1];
          assign y[168:167] = {int'(a) + int'(b)}[0+:2];
          assign y[169] = {int'(a) << b}[2];
          always_comb begin
            for (int j = 5; j < 8; ++j) begin
              y[170+j-5] = int'(2'(j)) < 0;
              y[173+j-5] = int'(2'(j)) == -1;
            end
          end
        endmodule"""
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "source.sv"
            path.write_text(rtl)
            top = netlist.load_system_verilog(str(path))
            models = [i.getModel().getName()
                      for i in naja.NLUniverse.get().getTopDesign().getInstances()]
            for model in ("naja_add__w4", "naja_add__w3", "naja_sub__w32",
                          "naja_sub__w6", "naja_sub__w3",
                          "naja_shift__w10_c3_r0_a0", "naja_shift__w2_c3_r0_a0"):
                self.assertIn(model, models)
            self.assertEqual(1, models.count("naja_add__w32"))
            self.assertEqual(1, models.count("naja_sub__w32"))
            self.assertIn("naja_add__w2", models)
            with self.assertWarns(FutureWarning):
                top.dump_verilog(str(path.with_suffix(".v")))
            if not shutil.which("verilator"):
                self.skipTest("Verilator is required for RTL comparison")
            (Path(directory) / "bench.sv").write_text(
                rtl.replace("module dut", "module reference_dut") + """
                  module bench;
                    logic [2:0] a, b;
                    wire [175:0] actual, expected;
                    dut lowered(a, b, actual);
                    reference_dut original(a, b, expected);
                    initial begin
                      for (int i = 0; i < 64; ++i) begin
                        {a, b} = 6'(i);
                        #1;
                        if (actual !== expected)
                          $fatal(1, "a=%h b=%h actual=%h expected=%h", a, b, actual, expected);
                      end
                      $finish;
                    end
                  endmodule
                """)
            self.run_verilator(directory)

    def test_function_loop_transfers(self):
        # Exercise every input to all three package specializations in one run.
        packages = []
        calls = []
        for width in (32, 64, 128):
            packages.append(f"""
              package p{width};
                localparam int N = {width}/8;
                localparam int K = $clog2(N);
                localparam int W = $clog2(K+1);
                function automatic logic [W-1:0] measure(input logic [N-1:0] v);
                  int unsigned count;
                  count = $countones(v);
                  for (int unsigned k = 0; k <= K; ++k)
                    if (count == (1 << k)) return W'(k);
                  return '0;
                endfunction
              endpackage
            """)
            calls.append(f"p{width}::measure(x[{width//8-1}:0])")
        rtl = "".join(packages) + f"""
          module dut(input logic clk, input logic [15:0] x,
                     output logic [6:0] sizes, output logic [2:0] acc,
                     output logic [2:0] comb, registered, output logic [35:0] y);
            function automatic logic [2:0] accumulate(input logic [15:0] v);
              logic [2:0] r;
              r = 0;
              for (int k = 0; k <= 4; ++k)
                if ($countones(v) == (1 << k)) r = 3'(k);
              return r;
            endfunction
            function automatic logic [2:0] first(input logic [3:0] v);
              for (int k = 0; k < 4; ++k) if (v[k]) return k;
              return 4;
            endfunction
            function automatic logic signed [2:0] change(input logic [3:0] v);
              logic signed [1:0] t;
              t = v[2:1];
              if (v[0]) return t;
              t = ~t;
              return t;
            endfunction
            function automatic logic signed [2:0] signed_pick(input logic [3:0] v);
              logic signed [1:0] t;
              t = v[3:2];
              for (int i = 0; i < 2; ++i) begin
                if (v[i]) return t;
                t = ~t;
              end
              return -1;
            endfunction
            function automatic logic [2:0] pick(input logic [3:0] v);
              case (v[1:0])
                0: return 6;
                1: return first(v);
                default: v = ~v;
              endcase
              return v[2:0];
            endfunction
            function automatic logic [2:0] nested(input logic [3:0] v);
              for (int i = 0; i < 2; ++i)
                for (int j = 0; j < 2; ++j)
                  if (v[2*i+j]) return 2*i+j;
              return 4;
            endfunction
            function automatic logic [2:0] stop(input logic [3:0] v);
              int n;
              n = 0;
              for (int i = 0; i < 4; ++i) begin
                if (v[i]) break;
                n = i + 1;
              end
              return n;
            endfunction
            function automatic logic [2:0] mixed(input logic [5:0] v);
              logic [2:0] n;
              n = 0;
              for (int i = 0; i < 3; ++i) begin
                case (v[2*i+:2])
                  0: continue;
                  1: break;
                  2: return n;
                  default: n = n + 1;
                endcase
                n = n + 1;
              end
              return n + 1;
            endfunction
            function logic [3:0] guarded(input logic [5:0] v);
              integer i;
              logic found;
              logic [3:0] value;
              begin
                found = 0;
                value = 0;
                for (i = 5; i >= 0 && found == 0; i = i - 1) begin
                  if (v[i]) found = 1;
                  value = value + 1;
                end
                guarded = value;
              end
            endfunction
            function automatic logic [3:0] prefix(input logic [5:0] v);
              int i;
              for (i = 0; v[i] && (4 > i && v[5]); ++i)
                if (v[4] && i == 2) return 9;
              return i;
            endfunction
            function automatic logic [2:0] position(input logic [3:0] v);
              int i;
              for (i = 0; i < 4; ++i) if (v[i]) break;
              return i;
            endfunction
            function automatic logic [2:0] skip(input logic [3:0] v);
              skip = 0;
              for (int i = 0; i < 4; ++i) begin
                if (v[i]) continue;
                skip = i + 1;
              end
            endfunction
            assign sizes = {{{', '.join(calls)}}};
            assign acc = accumulate(x);
            always_comb comb = pick(x[3:0]);
            always_ff @(posedge clk) registered <= p128::measure(x);
            wire signed [4:0] extended = change(x[3:0]);
            wire signed [4:0] loop_extended = signed_pick(x[3:0]);
            assign y = {{guarded(x[5:0]), prefix(x[5:0]), loop_extended, extended,
                         first(x[3:0]), nested(x[3:0]), stop(x[3:0]),
                         skip(x[3:0]), position(x[3:0]), mixed(x[5:0])}};
          endmodule
        """
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "source.sv"
            path.write_text(rtl)
            top = netlist.load_system_verilog(str(path))
            with self.assertWarns(FutureWarning):
                top.dump_verilog(str(path.with_suffix(".v")))
            if not shutil.which("verilator"):
                self.skipTest("Verilator is required for RTL comparison")
            (path.parent / "bench.sv").write_text(rtl.replace("module dut", "module reference_dut") + """
              module bench;
                logic clk;
                logic [15:0] x;
                wire [6:0] sizes, rs;
                wire [2:0] acc, comb, q, ra, rc, rq;
                wire [35:0] y, ry;
                dut netlist(clk, x, sizes, acc, comb, q, y);
                reference_dut original(clk, x, rs, ra, rc, rq, ry);
                initial begin
                  for (int i = 0; i < 65536; ++i) begin
                    clk = 0; x = 16'(i); #1; clk = 1; #1;
                    if ({sizes,acc,comb,q,y} !== {rs,ra,rc,rq,ry} || sizes[2:0] !== acc)
                      $fatal(1, "x=%h got %h expected %h", x,
                             {sizes,acc,comb,q,y}, {rs,ra,rc,rq,ry});
                  end
                  $finish;
                end
              endmodule
            """)
            self.run_verilator(directory)

    def test_function_runtime_loop_bounds(self):
        rtl = """
          module dut(input logic [3:0] x, output logic [2:0] first, last);
            function automatic logic [2:0] first_set(input logic [3:0] v);
              for (int i = 0; i < v; ++i) if (v[i]) return 3'(i);
              return 0;
            endfunction
            function automatic logic [2:0] last_index(input logic [3:0] v);
              int n;
              n = 0;
              for (int i = 0; i < v; ++i) n = i;
              return 3'(n);
            endfunction
            assign first = first_set(x);
            assign last = last_index(x);
          endmodule
        """
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "source.sv"
            path.write_text(rtl)
            top = netlist.load_system_verilog(str(path))
            top.dump_gate_level_verilog(str(path.with_suffix(".v")))
            if not shutil.which("verilator"):
                self.skipTest("Verilator is required for RTL comparison")
            (path.parent / "bench.sv").write_text(rtl.replace("module dut", "module reference_dut") + """
              module bench;
                logic [3:0] x;
                wire [2:0] first, last, expected_first, expected_last;
                dut lowered(x, first, last);
                reference_dut original(x, expected_first, expected_last);
                initial begin
                  for (int i = 0; i < 16; ++i) begin
                    x = 4'(i);
                    #1;
                    if ({first,last} !== {expected_first,expected_last})
                      $fatal(1, "x=%h got %h expected %h", x,
                             {first,last}, {expected_first,expected_last});
                  end
                  $finish;
                end
              endmodule
            """)
            self.run_verilator(directory)

    def test_function_loop_diagnostics(self):
        for statement, reason in (
            ("for (int i = 0; i < v && v[0]; ++i) n = i;", "non-constant"),
            ("while (v[n]) n++;", "while loop is not supported"),
            ("do n++; while (v[n]);", "do-while loop is not supported"),
            ("forever if (v[n]) return n;", "forever loop is not supported"),
            ("for (int i = 0; i < 4; ++i) if (v[i]) return $countbits(v, 1'b0);",
             r"\$countbits is not supported"),
        ):
            with self.subTest(statement=statement), tempfile.TemporaryDirectory() as directory:
                netlist.reset()
                path = Path(directory) / "failure.sv"
                path.write_text(f"""module top(input logic [3:0] x, output logic [2:0] y);
                  function automatic logic [2:0] f(input logic [3:0] v);
                    int n; n = 0;
                    {statement}
                    return n;
                  endfunction
                  assign y = f(x);
                endmodule""")
                with self.assertRaisesRegex(naja.SystemVerilogUnsupportedError,
                                            rf"failure[.]sv:4:[0-9]+: .*{reason}"):
                    netlist.load_system_verilog(str(path))

    def test_constant_clog2(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "constant.sv"
            path.write_text("""module top(output logic [$clog2(13)-1:0] y);
              localparam int K = $clog2(29);
              assign y = K;
            endmodule""")
            top = netlist.load_system_verilog(str(path))
            self.assertEqual(4, top.get_term("y").get_width())
            self.assertEqual([], [i for i in top.get_child_instances() if not i.is_assign()])
            dump = path.with_suffix(".v")
            top.dump_gate_level_verilog(str(dump))
            self.assertIn("assign y = 4'b0101;", dump.read_text())

    def test_runtime_clog2(self):
        # Share a stimulus bus and one Verilator build across all widths.
        widths = (1, 2, 3, 4, 5, 8)
        direct = ", ".join(f"$clog2(x[{w-1}:0])" for w in widths)
        functions = []
        calls = []
        result_width = 32 * len(widths)
        for width in (4, 8, 16):
            size = (width.bit_length() - 1).bit_length()
            result_width += size
            functions.append(f"""
              function automatic logic [{size-1}:0] measure{width}(input logic [{width-1}:0] v);
                int n;
                n = $countones(v);
                if (!n || (n & (n - 1)) != 0) return '0;
                return {size}'($clog2(n));
              endfunction""")
            calls.append(f"measure{width}(x[{width-1}:0])")
        rtl = f"""
            module dut(input logic clk, input logic [64:0] x, input int i,
                       output logic [{result_width - 1}:0] y,
                       output logic [31:0] a, b, output logic [1:0] c,
                       output logic [1:0] d, e, output logic [31:0] q, nested);
              {''.join(functions)}
              assign y = {{{direct}, {', '.join(calls)}}};
              assign a = $clog2(i);
              assign nested = $clog2($countones(x[7:0]));
              always_comb b = $clog2(x);
              assign c = 2'($clog2(x[3:0]));
              always_comb d = measure8(x[7:0]);
              always_ff @(posedge clk) e <= measure4(x[3:0]);
              always_ff @(posedge clk) q <= $clog2(i);
            endmodule
        """
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "source.sv"
            path.write_text(rtl)
            top = netlist.load_system_verilog(str(path))
            with self.assertWarns(FutureWarning):
                top.dump_verilog(str(path.with_suffix(".v")))
            if not shutil.which("verilator"):
                self.skipTest("Verilator is required for RTL comparison")
            bench = Path(directory) / "bench.sv"
            bench.write_text(rtl.replace("module dut", "module reference_dut") + f"""
                module bench;
                  logic clk;
                  logic [64:0] x;
                  wire [{result_width - 1}:0] y, ry;
                  wire [31:0] a, b, q, ra, rb, rq;
                  wire [1:0] c, rc;
                  wire [1:0] d, e, rd, re;
                  wire [31:0] nested, rn;
                  dut netlist(clk, x, x[31:0], y, a, b, c, d, e, q, nested);
                  reference_dut original(clk, x, x[31:0], ry, ra, rb, rc, rd, re, rq, rn);
                  task automatic check(input logic [64:0] value);
                    clk = 0; x = value; #1; clk = 1; #1;
                    if ({{y,a,b,c,d,e,q,nested}} !== {{ry,ra,rb,rc,rd,re,rq,rn}})
                      $fatal(1, "clog2 mismatch for %h", x);
                  endtask
                  initial begin
                    for (int j = 0; j < 65536; ++j) check(65'(j));
                    for (int k = 0; k < 65; ++k) begin
                      check((65'd1 << k) - 1);
                      check(65'd1 << k);
                      check((65'd1 << k) + 1);
                    end
                    check('1);
                    $finish;
                  end
                endmodule
            """)
            self.run_verilator(directory)

    def test_assertion_preservation_is_opt_in(self):
        self.assertFalse(netlist.SystemVerilogConfig().preserve_assertions)
        with self.assertRaises(TypeError):
            netlist.SystemVerilogConfig(preserve_assertions="yes")
        sources = {
            True: """module top(input bit clk, a, b, output bit y);
              assign y = a;
              check: assert property (@(posedge clk) a |=> b);
            endmodule""",
            False: """module top(input logic clk, reset, a, b, output logic y);
              assign y = a;
              check: assert property (@(posedge clk) disable iff (reset !== 1'b0) a |-> b)
                else begin $error("check failed"); end
            endmodule""",
        }
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "source.sv"
            for raw in (False, True):
                for supported, source in sources.items():
                    for preserve in (False, True):
                        with self.subTest(raw=raw, supported=supported, preserve=preserve):
                            netlist.reset()
                            path.write_text(source)
                            if raw:
                                db = naja.NLDB.create(naja.NLUniverse.create())
                                load = lambda: db.loadSystemVerilog([str(path)],
                                    preserve_assertions=preserve, diagnostics_report_path=None)
                            else:
                                config = netlist.SystemVerilogConfig(
                                    preserve_assertions=preserve, diagnostics_report_path=None)
                                load = lambda: netlist.load_system_verilog(str(path), config=config)
                            load()
                            top = naja.NLUniverse.get().getTopDesign()
                            checks = [i for i in top.getInstances()
                                      if i.getModel().getName().startswith("naja_formal_property__")]
                            self.assertEqual(int(preserve), len(checks))
                            if preserve:
                                self.assertIsNone(checks[0].getModel().getParameter("CONFIG"))
                                self.assertIn("a |", checks[0].getInstParameter("PROPERTY_TEXT").getValue())
                                if not supported:
                                    self.assertIn('$error("check failed")',
                                                  checks[0].getInstParameter("STATEMENT_TEXT").getValue())
                            self.assertIsNotNone(top.getScalarTerm("y").getNet())

    def test_lowering_efficiency_report(self):
        with tempfile.TemporaryDirectory(dir=najaeda_test_path) as directory:
            path = Path(directory) / "source.sv"
            path.write_text("""module leaf(input logic [7:0] a,b, input s, output logic [7:0] y);
              assign y = s ? b : a;
            endmodule
            module top(input logic [7:0] a,b, input s, output wire [7:0] y,z);
              leaf u(a,b,s,y); leaf v(a,b,s,z);
            endmodule""")
            top = netlist.load_system_verilog(str(path))
            report = top.get_lowering_efficiency_report(warn_threshold=None)
            self.assertEqual(16, report["expanded_mux_bits"])
            self.assertFalse(any(row["findings"] for row in report["models"]))
            model = naja.NLUniverse.get().getTopDesign().getInstance("u").getModel()
            original = next(child for child in model.getInstances() if child.getModel().isMux())
            mux = original.getModel()
            outputs = {bit.getBit(): original.getInstTerm(bit).getNet()
                       for bit in mux.getTerm("Y").getBits()}
            children = []
            for index in range(3):
                child = naja.SNLInstance.create(model, mux, "unused" + str(index))
                children.append(child)
                output = naja.SNLBusNet.create(model, 7, 0, "unused_output" + str(index))
                for name in ("A", "B", "S"):
                    term = mux.getTerm(name)
                    if name == "S":
                        child.getInstTerm(term).setNet(model.getScalarNet("s"))
                    else:
                        source = model.getBusNet("a" if name == "A" or index == 0 else "b")
                        for bit in term.getBits():
                            value = (outputs[bit.getBit()]
                                     if index == 2 and name == "A" else source.getBit(bit.getBit()))
                            child.getInstTerm(bit).setNet(value)
                for bit in mux.getTerm("Y").getBits():
                    child.getInstTerm(bit).setNet(output.getBit(bit.getBit()))
                if index == 1:
                    outputs = {bit.getBit(): output.getBit(bit.getBit())
                               for bit in mux.getTerm("Y").getBits()}
            with self.assertLogs("najaeda.stats", level="WARNING") as captured:
                report = top.get_lowering_efficiency_report(warn_threshold=16)
            self.assertEqual(4, len(captured.output))
            leaf = next(row for row in report["models"] if row["model"] == "leaf")
            self.assertEqual(2, leaf["occurrences"])
            self.assertEqual(32, leaf["mux_bits"])
            counts = {finding["code"]: finding["expanded_bits"] for finding in leaf["findings"]}
            self.assertEqual({"identical_mux_inputs": 16, "duplicate_mux": 16,
                              "repeated_mux_arm": 16, "unconsumed_mux": 48}, counts)
            with patch("najaeda.stats.logger.warning") as warning:
                top.get_lowering_efficiency_report(warn_threshold=49)
                top.get_lowering_efficiency_report(warn_threshold=None)
            warning.assert_not_called()
            for invalid in (0, -1, True, "10"):
                with self.assertRaises(ValueError):
                    top.get_lowering_efficiency_report(warn_threshold=invalid)
            # The dual common-A pattern is audited too; a select-pin use
            # of the same intermediate prevents either rewrite.
            for node in children[1:]:
                for a_bit, b_bit in zip(mux.getTerm("A").getBits(), mux.getTerm("B").getBits()):
                    a_term, b_term = node.getInstTerm(a_bit), node.getInstTerm(b_bit)
                    av, bv = a_term.getNet(), b_term.getNet()
                    a_term.setNet(bv)
                    b_term.setNet(av)
            dual = top.get_lowering_efficiency_report(warn_threshold=None)
            self.assertEqual(16, sum(f["expanded_bits"] for row in dual["models"]
                                     for f in row["findings"] if f["code"] == "repeated_mux_arm"))
            children[2].getInstTerm(mux.getTerm("S")).setNet(outputs[0])
            connected = top.get_lowering_efficiency_report(warn_threshold=None)
            self.assertFalse(any(f["code"] == "repeated_mux_arm" for row in connected["models"]
                                 for f in row["findings"]))

    def test_lowering_efficiency_source_and_snapshot(self):
        with tempfile.TemporaryDirectory(dir=najaeda_test_path) as directory:
            path = Path(directory) / "source.sv"
            path.write_text("""module top(input logic [1:0] a, input s, output logic [1:0] y);
              always_comb begin
                y = s ? a : ~a;
              end
            endmodule""")
            top = netlist.load_system_verilog(str(path))
            # Direct editing can introduce dead logic after loader cleanup.
            model = naja.NLUniverse.get().getTopDesign()
            mux = next(inst for inst in model.getInstances() if inst.getModel().isMux())
            unused = naja.SNLBusNet.create(model, 1, 0, "unused")
            for bit in mux.getModel().getTerm("Y").getBits():
                mux.getInstTerm(bit).setNet(unused.getBit(bit.getBit()))
            for bit in model.getTerm("y").getBits():
                bit.setNet(model.getBusNet("a").getBit(bit.getBit()))
            with self.assertLogs("najaeda.stats", level="WARNING") as logs:
                report = top.get_lowering_efficiency_report(warn_threshold=1)
            finding = report["models"][0]["findings"][0]
            self.assertEqual("unconsumed_mux", finding["code"])
            self.assertEqual(3, finding["source"][1])
            self.assertIn("source.sv:3:", logs.output[0])
            snapshot = str(Path(directory) / "snapshot")
            netlist.dump_naja_if(snapshot)
            netlist.reset()
            netlist.load_naja_if(snapshot)
            self.assertEqual(report, netlist.get_top().get_lowering_efficiency_report(warn_threshold=None))

    def test_word_level_operator_predicates(self):
        source = """module ops(
            input logic [3:0] a, b, input logic [1:0] n, input logic s,
            output logic [3:0] sum, diff, prod, shl, shr, sra, m, q, r);
          assign sum = a + b; assign diff = a - b; assign prod = a * b;
          assign shl = a << n; assign shr = a >> n;
          assign sra = $signed(a) >>> n;
          assign m = s ? a : b; assign q = a / b; assign r = a % b;
        endmodule
        """
        raw_methods = ("isAddSub", "isSubtract", "isMultiply", "isShift",
                       "isDivMod", "isShiftRight", "isShiftArithmetic")
        high_methods = ("is_add", "is_sub", "is_mul", "is_shift", "is_divmod")
        expected = {
            "sum": {"isAddSub"}, "diff": {"isAddSub", "isSubtract"},
            "prod": {"isMultiply"}, "shl": {"isShift"},
            "shr": {"isShift", "isShiftRight"},
            "sra": {"isShift", "isShiftRight", "isShiftArithmetic"},
            "q": {"isDivMod"}, "r": {"isDivMod"}, "m": set(),
        }

        def check(model, positives=()):
            for method in raw_methods:
                with self.subTest(model=model.getName(), method=method):
                    self.assertIs(getattr(model, method)(), method in positives)

        with tempfile.TemporaryDirectory(dir=najaeda_test_path) as directory:
            path = Path(directory) / "operators.sv"
            path.write_text(source, encoding="utf-8")
            top = netlist.load_system_verilog(str(path))
            raw_top = naja.NLUniverse.get().getTopDesign()
            check(raw_top)
            for method in high_methods:
                self.assertIs(getattr(top, method)(), False)

            instances = list(raw_top.getInstances())
            checked = set()
            for output, positives in expected.items():
                output_net = raw_top.getTerm(output).getBusTermBit(0).getNet()
                drivers = [instance for instance in instances
                           if any(term.getDirection() == naja.SNLTerm.Direction.Output
                                  and term.getNet() == output_net
                                  for term in instance.getInstTerms())]
                self.assertEqual(1, len(drivers), output)
                instance = drivers[0]
                model = instance.getModel()
                check(model, positives)
                checked.add(instance.getID())
                child = next(child for child in top.get_child_instances()
                             if child.pathIDs[-1] == instance.getID())
                high_positive = {
                    "sum": "is_add", "diff": "is_sub", "prod": "is_mul",
                    "shl": "is_shift", "shr": "is_shift", "sra": "is_shift",
                    "q": "is_divmod", "r": "is_divmod",
                }.get(output)
                for method in high_methods:
                    self.assertIs(getattr(child, method)(), method == high_positive)
            for instance in instances:
                if instance.getID() not in checked:
                    check(instance.getModel())

        # Exercise unrelated DB0 models and a blackbox loaded through the frontend.
        with tempfile.TemporaryDirectory(dir=najaeda_test_path) as directory:
            path = Path(directory) / "unrelated.sv"
            path.write_text(
                "module other(input a, b, output y, z);"
                "assign y = a; assign z = a & b;"
                "missing u(.a(a)); endmodule", encoding="utf-8")
            netlist.reset()
            netlist.load_system_verilog(str(path),
                config=netlist.SystemVerilogConfig(blackbox_unknown_modules=True))
            models = [instance.getModel() for instance in
                      naja.NLUniverse.get().getTopDesign().getInstances()]
            self.assertTrue(any(model.isAssign() for model in models))
            self.assertTrue(any(model.isAnd() for model in models))
            self.assertTrue(any(model.isBlackBox() for model in models))
            for model in models:
                check(model)

    def test_source_roles_and_model_definitions(self):
        with tempfile.TemporaryDirectory(dir=najaeda_test_path) as directory:
            path = os.path.join(directory, "source.sv")
            with open(path, "w", encoding="utf-8") as output:
                output.write("module leaf(input logic a, b, output logic y);\n"
                             "  assign y = a & b;\nendmodule\n"
                             "module top(input logic a, b, output logic y);\n"
                             "  leaf u(.a(a), .b(b), .y(y));\nendmodule\n")
            for keep_ast_link in (False, True):
                netlist.reset()
                top = netlist.load_system_verilog(path, config=netlist.SystemVerilogConfig(
                    keep_ast_link=keep_ast_link))
                self.assertEqual(4, top.get_source_declaration().range.line)
                instance = top.get_child_instance("u")
                self.assertEqual(5, instance.get_source_declaration().range.line)
                self.assertEqual(1, instance.get_model_source_declaration().range.line)
                self.assertEqual([], instance.get_source_origins())
                self.assertEqual("slang", instance.get_source_declaration().provider)
                self.assertEqual("systemverilog", instance.get_source_declaration().language)
                self.assertEqual("rtl", instance.get_source_declaration().representation)
                self.assertEqual(1, instance.get_term("a").get_source_declaration().range.line)
                model = naja.NLUniverse.get().getTopDesign().getInstance("u").getModel()
                gates = list(model.getInstances())
                self.assertTrue(gates)
                for gate in gates:
                    self.assertIsNone(gate.getSourceDeclaration())
                    self.assertTrue(gate.getSourceOrigins())
                    self.assertTrue(any(origin[0][1] == 2 for origin in gate.getSourceOrigins()))
                net_declaration = top.get_net("a").get_source_declaration()
                term_declaration = top.get_term("a").get_source_declaration()
                model_declaration = instance.get_model_source_declaration()
                gate_origins = {gate.getName(): gate.getSourceOrigins() for gate in gates}
                # Every gate of the continuous assignment carries its statement.
                gate_statements = {gate.getName(): gate.getSourceStatement() for gate in gates}
                for statement in gate_statements.values():
                    self.assertIsNotNone(statement)
                    kind, (location, provider, language, representation) = statement
                    self.assertEqual("continuous_assignment", kind)
                    self.assertEqual(2, location[1])
                    self.assertEqual(("slang", "systemverilog", "rtl"), (provider, language, representation))
                self.assertEqual(1, len(set(gate_statements.values())))
                snapshot = os.path.join(directory, "source.snl")
                netlist.dump_naja_if(snapshot)
                netlist.reset()
                netlist.load_naja_if(snapshot)
                loaded = netlist.get_top().get_child_instance("u")
                self.assertEqual("leaf", loaded.get_model_name())
                self.assertEqual(5, loaded.get_source_declaration().range.line)
                self.assertEqual(1, loaded.get_model_source_declaration().range.line)

                top = netlist.get_top()
                self.assertEqual(net_declaration, top.get_net("a").get_source_declaration())
                self.assertEqual(term_declaration, top.get_term("a").get_source_declaration())
                self.assertEqual(model_declaration, loaded.get_model_source_declaration())
                model = naja.NLUniverse.get().getTopDesign().getInstance("u").getModel()
                for gate in model.getInstances():
                    self.assertIsNone(gate.getSourceDeclaration())
                    self.assertEqual(gate_origins[gate.getName()], gate.getSourceOrigins())
                    self.assertEqual(gate_statements[gate.getName()], gate.getSourceStatement())

                # Verilog exports legacy attributes, not the new source roles.
                # Reloading records declarations in the exported structural input.
                exported = os.path.join(directory, "source.v")
                for dump_metadata in (False, True):
                    top.dump_gate_level_verilog(exported, config=netlist.GateLevelVerilogDumpConfig(
                        dumpRTLInfosAsAttributes=dump_metadata))
                    netlist.reset()
                    reloaded = netlist.load_gate_level_verilog(exported)
                    for declaration in (
                            reloaded.get_source_declaration(),
                            reloaded.get_net("a").get_source_declaration(),
                            reloaded.get_term("a").get_source_declaration(),
                            reloaded.get_child_instance("u").get_source_declaration(),
                            reloaded.get_child_instance("u").get_model_source_declaration()):
                        self.assertEqual(exported, declaration.range.file)
                        self.assertEqual("naja-verilog", declaration.provider)
                        self.assertEqual("verilog", declaration.language)
                        self.assertIsNone(declaration.representation)
                    model = naja.NLUniverse.get().getTopDesign().getInstance("u").getModel()
                    for gate in model.getInstances():
                        self.assertEqual([], gate.getSourceOrigins())
                    netlist.reset()
                    netlist.load_naja_if(snapshot)
                    top = netlist.get_top()

    def test_unsupported_multi_writer_memory_blackboxing(self):
        # Exercise both Python API levels, independent clocks and a shared clock.
        for raw in (False, True):
            for clock_b in ("clk_b", "clk_a"):
                for mode in ("strict", "fallback", "define"):
                    with self.subTest(raw=raw, clock_b=clock_b, mode=mode):
                        netlist.reset()
                        with tempfile.TemporaryDirectory(dir=najaeda_test_path) as directory:
                            source = os.path.join(directory, "dp_ram.sv")
                            report = os.path.join(directory, "diagnostics.log")
                            with open(source, "w") as stream:
                                stream.write("""module dp_ram(input logic clk_a, clk_b, we_a, we_b,
              input logic [2:0] addr_a, addr_b,
              input logic [7:0] wd_a, wd_b,
              output logic [7:0] rd_a, rd_b);
`ifndef SYNTHESIS_MEMORY_BLACK_BOXING
  logic [7:0] mem [8];
  always @(posedge clk_a) begin
    if (we_a) mem[addr_a] = wd_a;
    rd_a <= mem[addr_a];
  end
  always @(posedge CLOCK_B) begin
    if (we_b) mem[addr_b] = wd_b;
    rd_b <= mem[addr_b];
  end
`endif
endmodule
module top(input logic clk_a, clk_b, we_a, we_b,
           input logic [2:0] addr_a, addr_b,
           input logic [7:0] wd_a, wd_b,
           output logic [7:0] rd_a, rd_b, output logic alive);
  dp_ram ram(.*);
  assign alive = we_a & we_b;
endmodule
""".replace("CLOCK_B", clock_b))
                            options = dict(
                                diagnostics_report_path=report,
                                blackbox_multi_writer_memories=(mode == "fallback"),
                                defines=(["SYNTHESIS_MEMORY_BLACK_BOXING"]
                                         if mode == "define" else []))
                            if raw:
                                db = naja.NLDB.create(naja.NLUniverse.create())
                                load = lambda: db.loadSystemVerilog([source], **options)
                            else:
                                load = lambda: netlist.load_system_verilog(
                                    source, netlist.SystemVerilogConfig(**options))
                            if mode == "strict":
                                with self.assertRaisesRegex(
                                        RuntimeError, "multiple sequential writers"):
                                    load()
                                continue
                            load()
                            top = naja.NLUniverse.get().getTopDesign()
                            self.assertFalse(top.isBlackBox())
                            ram = top.getInstance("ram")
                            self.assertIsNotNone(ram)
                            model = ram.getModel()
                            self.assertTrue(model.isBlackBox())
                            self.assertEqual(0, len(list(model.getInstances())))
                            self.assertEqual(0 if mode == "fallback" else 10,
                                             len(list(model.getNets())))
                            self.assertEqual(10, len(list(model.getTerms())))
                            for name, width in (("addr_a", 3), ("addr_b", 3),
                                                ("wd_a", 8), ("wd_b", 8),
                                                ("rd_a", 8), ("rd_b", 8)):
                                term = model.getBusTerm(name)
                                self.assertEqual(width, term.getWidth())
                                self.assertEqual(naja.SNLTerm.Direction.Output
                                                 if name.startswith("rd")
                                                 else naja.SNLTerm.Direction.Input,
                                                 term.getDirection())
                            for term in ram.getInstTerms():
                                self.assertIsNotNone(term.getNet())
                            self.assertGreater(len(list(top.getInstances())), 1)
                            with open(report) as stream:
                                diagnostics = stream.read()
                            if mode == "fallback":
                                self.assertIn("multi_writer_memory_blackbox", diagnostics)
                                self.assertIn("Memory 'mem'", diagnostics)
                                self.assertIn("blackboxing entire module 'dp_ram'", diagnostics)
                            else:
                                self.assertNotIn("multi_writer_memory_blackbox", diagnostics)

    def test_multi_clock_memory_inference_and_snapshot(self):
        for raw in (False, True):
            for clock_b in ("clk_b", "clk_a"):
                with self.subTest(raw=raw, clock_b=clock_b):
                    netlist.reset()
                    with tempfile.TemporaryDirectory(dir=najaeda_test_path) as directory:
                        source = os.path.join(directory, "dp_ram.sv")
                        with open(source, "w") as stream:
                            stream.write("""module dp_ram(input logic clk_a, clk_b, we_a, we_b,
              input logic [2:0] addr_a, addr_b,
              input logic [7:0] wd_a, wd_b,
              output logic [7:0] rd_a, rd_b);
  logic [7:0] mem [8];
  always @(posedge clk_a) begin
    if (we_a) mem[addr_a] <= wd_a;
    rd_a <= mem[addr_a];
  end
  always @(posedge CLOCK_B) begin
    if (we_b) mem[addr_b] <= wd_b;
    rd_b <= mem[addr_b];
  end
endmodule
""".replace("CLOCK_B", clock_b))
                        report = os.path.join(directory, "diagnostics.log")
                        if raw:
                            db = naja.NLDB.create(naja.NLUniverse.create())
                            db.loadSystemVerilog([source], diagnostics_report_path=report)
                        else:
                            netlist.load_system_verilog(source, netlist.SystemVerilogConfig(
                                diagnostics_report_path=report))
                        top = naja.NLUniverse.get().getTopDesign()
                        self.assertFalse(top.isBlackBox())
                        snapshot = os.path.join(directory, "snapshot")
                        for restored in (False, True):
                            if restored:
                                top.getLibrary().getDB().dumpNajaIF(snapshot)
                                netlist.reset()
                                naja.NLDB.loadNajaIF(snapshot)
                                top = naja.NLUniverse.get().getTopDesign()
                            memories = [inst for inst in top.getInstances()
                                        if inst.getModel().getName().startswith("naja_mem__")]
                            self.assertEqual(1, len(memories))
                            memory = memories[0]
                            model = memory.getModel()
                            self.assertEqual("1", model.getParameter("MULTI_CLOCK").getValue())
                            self.assertEqual(2, model.getBusTerm("WCLK").getWidth())
                            self.assertEqual(16, model.getBusTerm("WMASK").getWidth())
                            reads = memory.getMemoryInterface()["readPorts"]
                            self.assertEqual(2, len(reads))
                            for port in range(2):
                                clock = model.getBusTerm("WCLK").getBusTermBit(port)
                                self.assertTrue(clock.isClock())
                                self.assertEqual(20, len(list(
                                    naja.SNLDesign.getClockRelatedInputs(clock))))
                                self.assertEqual(0, len(list(
                                    naja.SNLDesign.getClockRelatedOutputs(clock))))
                                read = reads[port]
                                self.assertTrue(read["clocked"])
                                self.assertEqual("read_first", read["mode"])
                                self.assertEqual([], read["enables"])
                                self.assertIsNone(read["reset"])
                                read_clock = model.getBusTerm("RCLK").getBusTermBit(port)
                                self.assertEqual(read_clock, read["clock"])
                                self.assertTrue(read_clock.isClock())
                                self.assertEqual(set(read["address"]), set(
                                    naja.SNLDesign.getClockRelatedInputs(read_clock)))
                                self.assertEqual(3, len(read["address"]))
                                self.assertEqual(set(read["data"]), set(
                                    naja.SNLDesign.getClockRelatedOutputs(read_clock)))
                                self.assertEqual(8, len(read["data"]))
                                self.assertEqual(memory.getInstTerm(clock).getNet(),
                                                 memory.getInstTerm(read_clock).getNet())
                                for bit in range(8):
                                    mask = model.getBusTerm("WMASK").getBusTermBit(port * 8 + bit)
                                    self.assertEqual(naja.SNLTermRole.MemoryWriteEnable,
                                                     mask.getRole())
                            inactive_controls = {
                                model.getBusTerm(name).getBusTermBit(port)
                                for name in ("REN", "RRST") for port in range(2)
                            }
                            self.assertEqual(inactive_controls, {
                                term.getBitTerm() for term in memory.getInstTerms()
                                if term.getNet() is None
                            })
                            self.assertIsNone(top.getNet("mem"))
                        with open(report) as stream:
                            diagnostics = stream.read()
                        self.assertIn("multi_clock_memory_collision", diagnostics)
                        self.assertNotIn("multi_writer_memory_blackbox", diagnostics)

    def test_multi_writer_memory_option_validation(self):
        self.assertFalse(netlist.SystemVerilogConfig().blackbox_multi_writer_memories)
        with self.assertRaisesRegex(TypeError, "blackbox_multi_writer_memories"):
            netlist.SystemVerilogConfig(blackbox_multi_writer_memories="true")

    def test_memory_sync_reset_role(self):
        for condition, level in (("rst", naja.SNLActiveLevel.High),
                                 ("~rst", naja.SNLActiveLevel.Low)):
            with self.subTest(condition=condition):
                netlist.reset()
                with tempfile.TemporaryDirectory(dir=najaeda_test_path) as temp_dir:
                    source = os.path.join(temp_dir, "memory.sv")
                    with open(source, "w") as stream:
                        stream.write("""module memory(input logic clk, rst,
              input logic [1:0] addr, input logic [7:0] data,
              output logic [7:0] q);
  logic [7:0] mem_q [0:3];
  logic [7:0] mem_d [0:3];
  always_comb begin
    mem_d = mem_q;
    mem_d[addr] = data;
  end
  always_ff @(posedge clk) begin
    if (CONDITION) mem_q <= '{8'h10, 8'h21, 8'h32, 8'h43};
    else mem_q <= mem_d;
  end
  assign q = mem_q[addr];
endmodule
""".replace("CONDITION", condition))
                    netlist.load_system_verilog(source)
                    top = naja.NLUniverse.get().getTopDesign()
                    memories = [inst.getModel() for inst in top.getInstances()
                                if inst.getModel().getName().startswith("naja_mem__")]
                    self.assertEqual(1, len(memories))
                    reset = memories[0].getScalarTerm("RST")
                    self.assertIsNotNone(reset)
                    self.assertEqual(naja.SNLTermRole.SyncReset, reset.getRole())
                    self.assertTrue(reset.isReset())
                    self.assertTrue(reset.isSyncReset())
                    self.assertFalse(reset.isAsyncReset())
                    self.assertEqual(level, reset.getResetActiveLevel())

    def test_system_verilog_config_diagnostics_default(self):
        config = netlist.SystemVerilogConfig()
        self.assertEqual(
            "naja_sv_diagnostics.log", config.diagnostics_report_path)

    def test_system_verilog_relax_enum_conversions(self):
        self.assertIsNone(netlist.SystemVerilogConfig().frontend_options)
        for value in ([], {1: []}, {"slang": "--relax-enum-conversions"}, {"slang": [1]}):
            with self.subTest(value=value), self.assertRaisesRegex(TypeError, "frontend_options"):
                netlist.SystemVerilogConfig(frontend_options=value)
        for value in ({"other": []}, {"slang": [""]}, {"slang": ["--top=bad\0name"]}):
            with self.subTest(value=value), self.assertRaisesRegex(ValueError, "frontend_options"):
                netlist.SystemVerilogConfig(frontend_options=value)
        config = netlist.SystemVerilogConfig()
        config.frontend_options = []
        with self.assertRaisesRegex(TypeError, "frontend_options"):
            netlist.load_system_verilog([], config)
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "source.sv")
            flist = os.path.join(directory, "sources.f")
            with open(path, "w", encoding="utf-8") as source:
                source.write("module top(input logic d, output logic q);\n"
                             "typedef enum logic { A=0, B=1 } kind_t; kind_t state;\n"
                             "assign state=d; assign q=state; endmodule\n")
            with open(flist, "w", encoding="utf-8") as output:
                output.write(f'"{path}"\n')
            for use_flist in (False, True):
                for relax in (False, True):
                    netlist.reset()
                    config = netlist.SystemVerilogConfig(
                        flist=flist if use_flist else None,
                        diagnostics_report_path=None, keep_assigns=False,
                        frontend_options={"slang": ["--relax-enum-conversions"] if relax else []})
                    files = [] if use_flist else [path]
                    if relax:
                        top = netlist.load_system_verilog(files, config)
                        self.assertEqual(top.get_term("d").get_lower_net(), top.get_term("q").get_lower_net())
                    else:
                        with self.assertRaisesRegex(naja.SystemVerilogSyntaxError, "no implicit conversion"):
                            netlist.load_system_verilog(files, config)

    def test_system_verilog_allow_use_before_declare(self):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "source.sv")
            flist = os.path.join(directory, "sources.f")
            with open(path, "w", encoding="utf-8") as source:
                source.write("module top(input logic d, output logic q);\n"
                             "typedef struct packed { logic flag; } item_t;\n"
                             "assign q = state.flag; item_t state;\n"
                             "assign state.flag = d; endmodule\n")
            with open(flist, "w", encoding="utf-8") as output:
                output.write(f'"{Path(path).as_posix()}"\n')
            for use_flist in (False, True):
                for allow in (False, True):
                    netlist.reset()
                    config = netlist.SystemVerilogConfig(
                        flist=flist if use_flist else None, keep_assigns=False,
                        frontend_options={"slang": ["--allow-use-before-declare"] if allow else []})
                    files = [] if use_flist else path
                    if allow:
                        top = netlist.load_system_verilog(files, config)
                        self.assertIsNotNone(top.get_term("d").get_lower_net())
                        self.assertEqual(top.get_term("d").get_lower_net(),
                                         top.get_term("q").get_lower_net())
                    else:
                        with self.assertRaisesRegex(naja.SystemVerilogSyntaxError,
                                                    "used before its declaration"):
                            netlist.load_system_verilog(files, config)

    def test_system_verilog_default_timescale(self):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "source.sv")
            flist = os.path.join(directory, "sources.f")
            with open(path, "w", encoding="utf-8") as source:
                source.write("module leaf(output wire y);\n"
                             "localparam integer UNIT = 1ns; assign y = (UNIT == 1000);\n"
                             "endmodule\n"
                             "module top(output wire a, b); timeunit 1ns/1ps;\n"
                             "localparam integer UNIT = 1ns; assign a = (UNIT == 1);\n"
                             "leaf u(b); endmodule\n")
            with open(flist, "w", encoding="utf-8") as output:
                output.write(f'"{Path(path).as_posix()}"\n')
            with self.assertRaisesRegex(naja.SystemVerilogSyntaxError, "time scale"):
                netlist.load_system_verilog(path)
            for use_flist in (False, True):
                netlist.reset()
                top = netlist.load_system_verilog([] if use_flist else path,
                    netlist.SystemVerilogConfig(frontend_options={"slang": ["--timescale=1ps/1ps"]}, keep_assigns=False,
                        flist=flist if use_flist else None, top="top"))
                self.assertTrue(top.get_term("a").get_lower_net().is_const1())
                self.assertTrue(top.get_child_instance("u").get_term("y").get_lower_net().is_const1())
            netlist.reset()
            with self.assertRaises(naja.SystemVerilogSyntaxError):
                netlist.load_system_verilog(path,
                    netlist.SystemVerilogConfig(frontend_options={"slang": ["--timescale=invalid"]}))

    def test_load_system_verilog_cross_file_macros(self):
        with tempfile.TemporaryDirectory(prefix="sv inputs ") as directory:
            defs = os.path.join(directory, "defs.sv")
            use = os.path.join(directory, "use.sv")
            flist_path = os.path.join(directory, "sources.f")
            with open(defs, "w", encoding="utf-8") as source:
                source.write("`define CHECK(x) assign x = 1'b1;\n")
            with open(use, "w", encoding="utf-8") as source:
                source.write("module macro_top(output logic o); `CHECK(o) endmodule\n")
            with open(flist_path, "w", encoding="utf-8") as flist:
                flist.write(f'"{Path(defs).as_posix()}"\n"{Path(use).as_posix()}"\n')
            for use_flist in (False, True):
                for single_unit in (False, True):
                    for top_name in (None, "macro_top"):
                        with self.subTest(flist=use_flist, single_unit=single_unit,
                                          top=top_name):
                            netlist.reset()
                            config = netlist.SystemVerilogConfig(
                                frontend_options={"slang": ["--single-unit"] if single_unit else []}, top=top_name,
                                flist=flist_path if use_flist else None,
                                diagnostics_report_path=None,
                                keep_assigns=False)
                            files = [] if use_flist else [defs, use]
                            if single_unit:
                                top = netlist.load_system_verilog(files, config)
                                self.assertEqual("macro_top", top.get_model_name())
                                self.assertTrue(top.get_term("o").get_lower_net().is_const1())
                            else:
                                with self.assertRaisesRegex(
                                        naja.SystemVerilogSyntaxError,
                                        "unknown macro or compiler directive '`CHECK'"):
                                    netlist.load_system_verilog(files, config)

    def test_load_system_verilog(self):
        design_files = [os.path.join(systemverilog_benchmarks, "simple", "simple.sv")]
        top = netlist.load_system_verilog(design_files)
        self.assertIsNotNone(top)
        self.assertEqual("top", top.get_model_name())
        self.assertEqual(3, top.count_terms())
        self.assertEqual(2, top.count_input_terms())
        self.assertEqual(1, top.count_output_terms())
        source_range = top.get_source_range()
        self.assertIsInstance(source_range, netlist.SourceRange)
        self.assertTrue(Path(source_range.file).as_posix().endswith(
            "systemverilog/benchmarks/simple/simple.sv"))
        self.assertGreaterEqual(source_range.line, 1)
        self.assertGreaterEqual(source_range.column, 1)
        self.assertGreaterEqual(source_range.end_line, source_range.line)
        self.assertGreaterEqual(source_range.end_column, 1)

        term_range = top.get_term("a").get_source_range()
        self.assertIsInstance(term_range, netlist.SourceRange)
        self.assertTrue(Path(term_range.file).as_posix().endswith(
            "systemverilog/benchmarks/simple/simple.sv"))

        net_range = top.get_net("y").get_source_range()
        self.assertIsInstance(net_range, netlist.SourceRange)
        self.assertTrue(Path(net_range.file).as_posix().endswith(
            "systemverilog/benchmarks/simple/simple.sv"))

    def test_source_columns_above_16_bits(self):
        with tempfile.TemporaryDirectory(dir=najaeda_test_path) as directory:
            path = os.path.join(directory, "wide.sv")
            source = " " * 70000 + "module top(input a, output y); assign y = a; endmodule"
            with open(path, "w", encoding="utf-8") as output:
                output.write(source + "\n")
            for keep_ast_link in (False, True):
                with self.subTest(keep_ast_link=keep_ast_link):
                    netlist.reset()
                    top = netlist.load_system_verilog(path, config=netlist.SystemVerilogConfig(
                        keep_ast_link=keep_ast_link))
                    source_range = top.get_source_range()
                    self.assertEqual(70001, source_range.column)
                    self.assertEqual(len(source), source_range.end_column)
                    self.assertEqual(source_range.column,
                                     naja.NLUniverse.get().getTopDesign().getSourceLoc()[2])
                    self.assertGreater(top.get_term("a").get_source_range().column, 65535)
                    self.assertGreater(top.get_net("y").get_source_range().column, 65535)
                    dumped = os.path.join(directory, "wide_export.v")
                    top.dump_gate_level_verilog(dumped, config=netlist.GateLevelVerilogDumpConfig(
                        dumpRTLInfosAsAttributes=True))
                    with open(dumped, encoding="utf-8") as exported:
                        self.assertIn("70001", exported.read())
                    snapshot = os.path.join(directory, "snapshot")
                    netlist.dump_naja_if(snapshot)
                    netlist.reset()
                    netlist.load_naja_if(snapshot)
                    self.assertEqual(source_range, netlist.get_top().get_source_range())

    def test_diagnostics_report_destinations(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "source.sv"
            source.write_text("module top; endmodule\n", encoding="utf-8")
            original_cwd = os.getcwd()
            try:
                os.chdir(directory)
                for via_config in (True, False):
                    for destination in (None, "", Path("reports/diagnostics.log")):
                        with self.subTest(via_config=via_config, destination=destination):
                            netlist.reset()
                            config = netlist.SystemVerilogConfig(
                                diagnostics_report_path=destination if via_config else "unused.log")
                            kwargs = {} if via_config else {"diagnostics_report_path": destination}
                            self.assertIsNotNone(netlist.load_system_verilog(source, config, **kwargs))
                            self.assertFalse(Path("naja_sv_diagnostics.log").exists())
                            self.assertFalse(Path("unused.log").exists())
                            self.assertEqual(
                                destination if via_config else "unused.log", config.diagnostics_report_path)
                            if destination:
                                report = Path(destination)
                                self.assertIn("summary.status=success", report.read_text())
                                report.unlink()
                                report.parent.rmdir()
                            else:
                                self.assertEqual(["source.sv"], os.listdir(directory))
            finally:
                os.chdir(original_cwd)

    def test_load_system_verilog_single_arg(self):
        design_file = os.path.join(systemverilog_benchmarks, "simple", "simple.sv")
        top = netlist.load_system_verilog(design_file)
        self.assertIsNotNone(top)
        self.assertEqual("top", top.get_model_name())

    def test_load_system_verilog_with_ast_link_option(self):
        design_file = os.path.join(systemverilog_benchmarks, "simple", "simple.sv")
        top = netlist.load_system_verilog(
            design_file,
            config=netlist.SystemVerilogConfig(keep_ast_link=True),
        )
        self.assertIsNotNone(top)
        self.assertEqual("top", top.get_model_name())

    def test_source_range_absent(self):
        top = netlist.create_top("top")
        self.assertIsNone(top.get_source_range())

        concat_net = netlist.Net([], net_concat=[])
        self.assertIsNone(concat_net.get_source_range())

    def test_load_system_verilog_with_ast_json_dump(self):
        design_files = [os.path.join(systemverilog_benchmarks, "simple", "simple.sv")]
        json_path = os.path.join(najaeda_test_path, "simple_elaborated_ast_najaeda.json")
        diagnostics_path = os.path.join(najaeda_test_path, "simple_diagnostics_najaeda.txt")
        top = netlist.load_system_verilog(
            design_files,
            config=netlist.SystemVerilogConfig(
                elaborated_ast_json_path=json_path,
                diagnostics_report_path=diagnostics_path),
        )
        self.assertIsNotNone(top)
        self.assertTrue(os.path.exists(json_path))
        self.assertTrue(os.path.exists(diagnostics_path))

    def test_dump_gate_level_verilog_with_config(self):
        design_files = [os.path.join(systemverilog_benchmarks, "simple", "simple.sv")]
        top = netlist.load_system_verilog(design_files)
        self.assertIsNotNone(top)

        with tempfile.TemporaryDirectory(dir=najaeda_test_path) as dump_dir:
            without_rtl_infos = os.path.join(dump_dir, "simple_default_no_rtl_infos.v")
            top.dump_gate_level_verilog(without_rtl_infos)
            with open(without_rtl_infos, "r", encoding="utf-8") as dumped_file:
                dumped_text = dumped_file.read()
            self.assertNotIn("sv_src_file", dumped_text)

            with_rtl_infos = os.path.join(dump_dir, "simple_with_rtl_infos.v")
            top.dump_gate_level_verilog(
                with_rtl_infos,
                config=netlist.GateLevelVerilogDumpConfig(dumpRTLInfosAsAttributes=True),
            )
            with open(with_rtl_infos, "r", encoding="utf-8") as dumped_file:
                dumped_text = dumped_file.read()
            self.assertNotIn("sv_src_file", dumped_text)
            self.assertIn('naja_sv_src="', dumped_text)

            with_verbose_rtl_infos = os.path.join(
                dump_dir, "simple_with_verbose_rtl_infos.v"
            )
            top.dump_gate_level_verilog(
                with_verbose_rtl_infos,
                config=netlist.GateLevelVerilogDumpConfig(
                    dumpRTLInfosAsAttributes=True,
                    rtlInfoDumpMode="VerboseAttributes",
                ),
            )
            with open(with_verbose_rtl_infos, "r", encoding="utf-8") as dumped_file:
                dumped_text = dumped_file.read()
            self.assertIn("sv_src_file", dumped_text)
            self.assertNotIn('naja_sv_src="', dumped_text)

            with_assign_instances = os.path.join(dump_dir, "simple_with_assign_instances.v")
            top.dump_gate_level_verilog(
                with_assign_instances,
                config=netlist.GateLevelVerilogDumpConfig(dumpAssignsAsInstances=True),
            )
            with open(with_assign_instances, "r", encoding="utf-8") as dumped_file:
                dumped_text = dumped_file.read()
            self.assertIn("assign_module", dumped_text)

    def test_dump_gate_level_verilog_split_packed_signals(self):
        with tempfile.TemporaryDirectory(dir=najaeda_test_path) as directory:
            source = os.path.join(directory, "packed.sv")
            with open(source, "w", encoding="utf-8") as stream:
                stream.write("module child(input [3:0] a, output [3:0] y); "
                             "assign y = a; endmodule\n"
                             "module top(input [3:0] a, output [3:0] y); "
                             "child i(a,y); endmodule\n")
            top = netlist.load_system_verilog([source], config=netlist.SystemVerilogConfig(top="top"))
            path = os.path.join(directory, "split.v")
            top.dump_gate_level_verilog(path, config=netlist.GateLevelVerilogDumpConfig(verilatorSplitPackedSignals=True))
            with open(path, encoding="utf-8") as stream:
                text = stream.read()
            child_text, top_text = text.split("module top(")
            self.assertIn("split_var", child_text)
            self.assertNotIn("split_var", top_text.split(");", 1)[0])

    def test_dump_gate_level_verilog_config_rejects_invalid_rtl_info_mode(self):
        with self.assertRaises(ValueError) as context:
            netlist.GateLevelVerilogDumpConfig(rtlInfoDumpMode="Invalid")
        self.assertIn("Invalid rtlInfoDumpMode", str(context.exception))

    def test_load_system_verilog_with_flist(self):
        design_file = os.path.join(systemverilog_benchmarks, "simple", "simple.sv")
        flist_path = os.path.join(najaeda_test_path, "simple_najaeda.f")
        with open(flist_path, "w", encoding="utf-8") as flist:
            flist.write(f'"{Path(design_file).as_posix()}"\n')
        top = netlist.load_system_verilog(
            [],
            config=netlist.SystemVerilogConfig(flist=flist_path),
        )
        self.assertIsNotNone(top)
        self.assertEqual("top", top.get_model_name())

    def test_load_system_verilog_alias(self):
        design_files = [os.path.join(systemverilog_benchmarks, "simple", "simple.sv")]
        top = netlist.load_system_verilog(design_files)
        self.assertIsNotNone(top)
        self.assertEqual("top", top.get_model_name())

    def test_load_system_verilog_with_top(self):
        with tempfile.TemporaryDirectory(dir=najaeda_test_path) as temp_dir:
            generic_sv = os.path.join(temp_dir, "generic.sv")
            with open(generic_sv, "w", encoding="utf-8") as generic_file:
                generic_file.write(
                    "module generic #(parameter type T = logic) "
                    "(input T i, output logic y);\n"
                    "  assign y = i.foo;\n"
                    "endmodule\n")

            top_sv = os.path.join(temp_dir, "top2.sv")
            with open(top_sv, "w", encoding="utf-8") as top_file:
                top_file.write(
                    "module top2(input logic a, output logic y);\n"
                    "  assign y = a;\n"
                    "endmodule\n")

            top = netlist.load_system_verilog(
                [generic_sv, top_sv],
                config=netlist.SystemVerilogConfig(top="top2"),
            )
            self.assertIsNotNone(top)
            self.assertEqual("top2", top.get_model_name())

    def test_load_system_verilog_with_non_string_top_raises(self):
        design_files = [os.path.join(systemverilog_benchmarks, "simple", "simple.sv")]
        with self.assertRaisesRegex(
                TypeError,
                r"SystemVerilogConfig\.top must be a str or None \(got int\)"):
            netlist.load_system_verilog(
                design_files,
                config=netlist.SystemVerilogConfig(top=123),
            )

    def test_load_system_verilog_with_empty_top_raises(self):
        design_files = [os.path.join(systemverilog_benchmarks, "simple", "simple.sv")]
        with self.assertRaisesRegex(
                ValueError,
                r"SystemVerilogConfig\.top must not be empty"):
            netlist.load_system_verilog(
                design_files,
                config=netlist.SystemVerilogConfig(top=""),
            )

    def test_load_system_verilog_with_invalid_ast_link_option_raises(self):
        design_files = [os.path.join(systemverilog_benchmarks, "simple", "simple.sv")]
        with self.assertRaisesRegex(
                TypeError,
                r"SystemVerilogConfig\.keep_ast_link must be a bool \(got str\)"):
            netlist.load_system_verilog(
                design_files,
                config=netlist.SystemVerilogConfig(keep_ast_link="true"),
            )

    def test_load_system_verilog_with_invalid_blackbox_unknown_modules_raises(self):
        design_files = [os.path.join(systemverilog_benchmarks, "simple", "simple.sv")]
        with self.assertRaisesRegex(
                TypeError,
                r"SystemVerilogConfig\.blackbox_unknown_modules "
                r"must be a bool \(got str\)"):
            netlist.load_system_verilog(
                design_files,
                config=netlist.SystemVerilogConfig(blackbox_unknown_modules="true"),
            )

    def test_load_system_verilog_with_invalid_defines_raises(self):
        design_files = [os.path.join(systemverilog_benchmarks, "simple", "simple.sv")]
        cases = [
            (
                "SYNTHESIS",
                TypeError,
                r"SystemVerilogConfig\.defines must be a list\[str\] or None "
                r"\(got str\)",
            ),
            (
                [1],
                TypeError,
                r"SystemVerilogConfig\.defines\[0\] must be a str \(got int\)",
            ),
            (
                [""],
                ValueError,
                r"SystemVerilogConfig\.defines\[0\] must not be empty",
            ),
            (
                ["HAS SPACE"],
                ValueError,
                r"SystemVerilogConfig\.defines\[0\] must not contain whitespace",
            ),
        ]
        for defines, exception_type, message in cases:
            with self.subTest(defines=defines):
                with self.assertRaisesRegex(exception_type, message):
                    netlist.load_system_verilog(
                        design_files,
                        config=netlist.SystemVerilogConfig(defines=defines),
                    )

    def test_load_system_verilog_configuration_errors_are_actionable(self):
        design_files = [os.path.join(systemverilog_benchmarks, "simple", "simple.sv")]
        cases = [
            (
                {"suppress_warnings": [1]},
                TypeError,
                r"suppress_warnings\[0\] must be a str \(got int\)",
            ),
            (
                {"suppress_warnings": ["-Wno-width-trunc"]},
                ValueError,
                r"without a -W/-Wno- prefix; got '-Wno-width-trunc'",
            ),
        ]
        for kwargs, exception_type, message in cases:
            with self.subTest(kwargs=kwargs):
                with self.assertRaisesRegex(exception_type, message):
                    netlist.load_system_verilog(
                        design_files,
                        config=netlist.SystemVerilogConfig(**kwargs),
                    )

        missing_flist = os.path.join(
            najaeda_test_path, "missing-systemverilog-command-file.f")
        with self.assertRaises(FileNotFoundError) as context:
            netlist.load_system_verilog(
                [],
                config=netlist.SystemVerilogConfig(flist=missing_flist),
            )
        self.assertIn("SystemVerilogConfig.flist", str(context.exception))
        self.assertIn(repr(missing_flist), str(context.exception))

    def test_load_system_verilog_with_flist_top_and_define(self):
        with tempfile.TemporaryDirectory(dir=najaeda_test_path) as temp_dir:
            design_sv = os.path.join(temp_dir, "define_selects_top.sv")
            with open(design_sv, "w", encoding="utf-8") as design_file:
                design_file.write(
                    "`ifdef SYNTHESIS\n"
                    "module synth_top(input logic a, output logic y);\n"
                    "  assign y = a;\n"
                    "endmodule\n"
                    "`else\n"
                    "module sim_top(input logic a, output logic y);\n"
                    "  assign y = ~a;\n"
                    "endmodule\n"
                    "`endif\n")

            source_flist = os.path.join(temp_dir, "sources.f")
            with open(source_flist, "w", encoding="utf-8") as flist:
                flist.write(f'"{Path(design_sv).as_posix()}"\n')

            top = netlist.load_system_verilog(
                [],
                config=netlist.SystemVerilogConfig(
                    flist=source_flist,
                    top="synth_top",
                    defines=["SYNTHESIS"]),
            )
            self.assertIsNotNone(top)
            self.assertEqual("synth_top", top.get_model_name())

    def test_load_system_verilog_with_flist_and_top(self):
        with tempfile.TemporaryDirectory(dir=najaeda_test_path) as temp_dir:
            generic_sv = os.path.join(temp_dir, "generic.sv")
            with open(generic_sv, "w", encoding="utf-8") as generic_file:
                generic_file.write(
                    "module generic #(parameter type T = logic) "
                    "(input T i, output logic y);\n"
                    "  assign y = i.foo;\n"
                    "endmodule\n")

            top_sv = os.path.join(temp_dir, "top2.sv")
            with open(top_sv, "w", encoding="utf-8") as top_file:
                top_file.write(
                    "module top2(input logic a, output logic y);\n"
                    "  assign y = a;\n"
                    "endmodule\n")

            source_flist = os.path.join(temp_dir, "sources.f")
            with open(source_flist, "w", encoding="utf-8") as flist:
                flist.write(f'"{Path(generic_sv).as_posix()}"\n')
                flist.write(f'"{Path(top_sv).as_posix()}"\n')

            top = netlist.load_system_verilog(
                [],
                config=netlist.SystemVerilogConfig(
                    flist=source_flist,
                    top="top2"),
            )
            self.assertIsNotNone(top)
            self.assertEqual("top2", top.get_model_name())


if __name__ == "__main__":
    faulthandler.enable()
    unittest.main()
