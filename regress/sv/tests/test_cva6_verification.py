# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

CVA6 = Path(__file__).resolve().parents[1] / "cases" / "cva6"
sys.path.insert(0, str(CVA6))
import cva6_testharness as harness


class CVA6VerificationTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which("c++"), "C++ compiler required")
    def test_process_status_requires_successful_completion(self):
        source = r'''
#include <cstdio>
#include <cstdlib>
struct Top { unsigned exit_o; void final() {} };
int main(int argc, char **argv) {
  Top state{static_cast<unsigned>(std::strtoul(argv[1], nullptr, 0))};
  Top *top=&state;
  char **htif_argv=argv;
  unsigned long main_time=100;
  int ret=0;
''' + harness.simulation_result_cpp() + "\nreturn ret;\n}\n"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cpp = root / "result.cpp"
            cpp.write_text(source)
            exe = root / "result"
            subprocess.run(["c++", "-std=c++17", str(cpp), "-o", str(exe)], check=True, capture_output=True)
            for encoded, expected in ((1, 0), (0, 1), (3, 1), (513, 1), (2675, 1), (0xffffffff, 1)):
                with self.subTest(encoded=encoded):
                    result = subprocess.run([str(exe), str(encoded)], capture_output=True, text=True)
                    self.assertEqual(expected, result.returncode, result.stderr)

    def test_rv64_pointer_spill_adaptation_is_guarded(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            custom = root / "custom"
            source = custom / "isacov" / "seq_hazard.S"
            source.parent.mkdir(parents=True)
            original = "# public upstream attribution\n  sw         a1, 0(s2)\n  lw         a1, 0(s2)\n"
            source.write_text(original)
            adapted, = harness.program_sources(custom, root, "corev_isacov_seq_hazard")
            self.assertEqual(original, source.read_text())
            self.assertEqual(original.replace("  sw ", "  sd ").replace("  lw ", "  ld "), adapted.read_text())
            source.write_text(original.replace("  lw ", "  lwu "))
            with self.assertRaisesRegex(SystemExit, "review RV64 adaptation"):
                harness.program_sources(custom, root, "corev_isacov_seq_hazard")

    @unittest.skipUnless(shutil.which("iverilog") and shutil.which("vvp"), "Icarus required")
    def test_completion_requires_written_bytes_and_preserves_failure(self):
        bench = r'''
module tb;
reg clk=0, rst=0, req=0, we=0;
reg [63:0] addr=64'h40, data=0, tohost=64'h40;
reg [7:0] be=0;
wire [31:0] result;
naja_cva6_tohost_monitor dut(clk,rst,req,we,addr,data,tohost,be,result);
task tick; begin #1; clk=1; #1; clk=0; #1; end endtask
task reset; begin rst=0; tick; rst=1; req=0; we=0; be=0; tick; end endtask
task check(input [31:0] expected); begin
  if(result !== expected) $fatal(1,"completion %h expected %h",result,expected);
end endtask
initial begin
 reset;
 req=1; we=1; data=1; be=0; tick; check(0); // broken byte enable
 be=255; req=0; tick; check(0);
 req=1; we=0; tick; check(0); // read
 we=1; addr=64'h48; tick; check(0); // wrong word
 addr=64'h40; tohost=0; tick; check(0); // missing symbol
 tohost=64'h40; be=1; tick; check(1); // byte write into initialized zero word
 reset;
 req=1; we=1; data=0; be=255; tick; check(0); // not HTIF completion
 data=64'd513; tick; check(513); // failure code 256 must fail at process exit
 reset;
 req=1; we=1; data=64'h100000001; be=255; tick; check(32'hffffffff);
 reset;
 req=1; we=1; addr=64'h44; data=64'hffffffff00000000; be=240; tick; check(0);
 addr=64'h40; data=1; be=15; tick; check(32'hffffffff); // high lanes are retained
 $display("MONITOR_PASS"); $finish;
end
endmodule
'''
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tb = root / "tb.sv"
            tb.write_text(bench)
            exe = root / "sim"
            subprocess.run(["iverilog", "-g2012", "-s", "tb", "-o", str(exe),
                            str(CVA6 / "cva6_tohost_monitor.sv"), str(tb)], check=True, capture_output=True)
            result = subprocess.run(["vvp", str(exe)], check=True, capture_output=True, text=True)
            self.assertIn("MONITOR_PASS", result.stdout)


if __name__ == "__main__":
    unittest.main()
