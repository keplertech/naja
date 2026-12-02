# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0
"""Cycle comparisons of source RTL and every emitted memory configuration."""
import json
import os
from pathlib import Path
import random
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import naja


def run(args, work):
    # Verilator's generated Makefiles may default to host ccache, whose cache
    # and temporary directories are not writable inside a Bazel sandbox.
    env = dict(os.environ, OBJCACHE='')
    result = subprocess.run(args, cwd=work, env=env, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=120)
    if result.returncode:
        raise AssertionError(f"{args[0]} failed:\n{result.stdout[-8000:]}")
    return result.stdout


def sv_source(kind):
    header = """module top(input clk, other, we, en, reset, input [3:0] a,b,
      input [7:0] d,e, output reg [7:0] q, output [7:0] r);
      reg [7:0] cells[0:15];
    """
    if kind.startswith('storage_'):
        header = header.replace('reg [7:0] cells[0:15];',
                                'reg [7:0] cells_q[0:15], cells_d[0:15];')
        asynchronous = kind != 'storage_sync_reset'
        low = kind == 'storage_async_low'
        event = ' or negedge reset' if low else ' or posedge reset' if asynchronous else ''
        active = '!reset' if low else 'reset'
        return header + f"""
          always_comb begin
            for(integer k=0;k<16;k=k+1) cells_d[k]=cells_q[k];
            if (we) cells_d[a]=d;
          end
          always @(posedge clk{event}) begin
            if ({active}) begin
              for(integer k=0;k<16;k=k+1) cells_q[k]<=8'h00;
            end else begin
              for(integer k=0;k<16;k=k+1) cells_q[k]<=cells_d[k];
            end
          end
          always @(posedge clk) q<=cells_q[a];
          assign r=cells_q[b];
          endmodule
        """
    if kind == 'generate':
        header = header.replace('reg [7:0] cells[0:15];', '')
        return header + """genvar lane; generate for(lane=0;lane<2;lane=lane+1) begin:g
          reg [3:0] cells[0:15];
          always @(posedge clk) begin
            if (we) cells[a]<=d[lane*4 +: 4];
            q[lane*4 +: 4]<=cells[a];
          end
          assign r[lane*4 +: 4]=cells[b];
        end endgenerate endmodule
        """
    write = "always @(posedge clk) if (we) cells[a] <= d;\n"
    read = "always @(posedge clk) q <= cells[a];\n"
    async_read = "assign r = cells[b];\n"
    if kind == 'write_first':
        read = "always @(posedge clk) if (we) q <= d; else q <= cells[a];\n"
    elif kind == 'no_change':
        read = "always @(posedge clk) if (!we) q <= cells[a];\n"
    elif kind == 'simple_dual':
        read = "always @(posedge clk) q <= cells[b];\n"
        async_read = "assign r = cells[a];\n"
    elif kind == 'enabled':
        read = "always @(posedge clk) if (en) q <= cells[a];\n"
    elif kind == 'reset':
        read = "always @(posedge clk) if (reset) q <= 8'h2d; else if (en) q <= cells[a];\n"
    elif kind == 'reset_combined':
        write = '''always @(posedge clk) begin
          if (we) cells[a] <= d;
          if (reset) q <= 8'h2d; else if (en) q <= cells[a];
        end
        '''
        read = ''
    elif kind == 'shared_read_clocks':
        async_read = "reg [7:0] second; assign r=second; always @(posedge other) second<=cells[a];\n"
    elif kind == 'dual_clock':
        read = "always @(posedge other) q <= cells[a];\n"
    elif kind == 'async':
        read = "always @* q = cells[a];\n"
    elif kind == 'masked':
        write = """always @(posedge clk) begin
          if (we) cells[a][3:0] <= d[3:0];
          if (en) cells[a][7:4] <= d[7:4]; end
        """
    elif kind in ('true_dual', 'true_dual_same'):
        write += "always @(posedge other) if (en) cells[b] <= e;\n"
        async_read = "reg [7:0] second; assign r=second; always @(posedge other) second<=cells[b];\n"
        if kind == 'true_dual_same':
            write = write.replace('posedge other', 'posedge clk')
            async_read = async_read.replace('posedge other', 'posedge clk')
    elif kind in ('rom', 'async_rom'):
        content = ''.join(f'{i*11+3:02x}' for i in reversed(range(16)))
        # Icarus does not support packed array parameters. Both branches read
        # the same constant image; Slang and Verilator use the array syntax.
        header = header.replace('reg [7:0] cells[0:15];', f"""
          `ifdef __ICARUS__
            localparam [127:0] image=128'h{content};
            `define READ_WORD(addr) image[(addr)*8 +: 8]
          `else
            localparam [15:0][7:0] cells=128'h{content};
            `define READ_WORD(addr) cells[addr]
          `endif
        """)
        read = read.replace('cells[a]', '`READ_WORD(a)')
        write = ''
        async_read = "assign r = 8'b0;\n"
        if kind == 'async_rom':
            read = "assign q = `READ_WORD(a);\n"
    return header + write + read + async_read + 'endmodule\n' + ('`undef READ_WORD\n' if 'rom' in kind else '')


def testbench():
    rng = random.Random(181)
    rows = []
    for cycle in range(4032):
        a = cycle % 16 if cycle < 32 else rng.randrange(16)
        b = (a+1) % 16 if cycle < 32 else a if cycle % 4 == 0 else rng.randrange(16)
        we = int(cycle != 31) if cycle < 32 else rng.randrange(2)
        en = 1 if cycle < 32 else rng.randrange(2)
        # Simultaneous writes to the same location are outside the RTL contract.
        if a == b and we:
            en = 0
        values = (a << 23) | (b << 19) | (rng.randrange(256) << 11) | (rng.randrange(256) << 3) | (we << 2) | (en << 1) | int(cycle % 29 == 0)
        rows.append(f"{values:07x}")
    return '\n'.join(rows) + '\n'


BENCH = """module tb;
  reg clk=0,other=0,we=0,en=0,reset=0;
  reg [3:0] a=0,b=0; reg [7:0] d=0,e=0; wire [7:0] q,r;
  reg [26:0] stimulus[0:4031]; integer cycle;
  top dut(clk,other,we,en,reset,a,b,d,e,q,r);
  initial begin
    $readmemh("stim.txt", stimulus);
    for(cycle=0;cycle<4032;cycle=cycle+1) begin
      {a,b,d,e,we,en,reset}=stimulus[cycle];
      clk=0; other=0; #5; clk=1; #2; other=1; #3;
      $display("TRACE %0d %h %h",cycle,q,r);
    end
    $finish;
  end
endmodule
"""



def vhdl_source(kind):
    prefix = """library ieee; use ieee.std_logic_1164.all; use ieee.numeric_std.all;
entity top is port(clk, other, we, en, reset : in std_logic;
  a,b : in std_logic_vector(3 downto 0); d,e : in std_logic_vector(7 downto 0);
  q,r : out std_logic_vector(7 downto 0)); end;
architecture rtl of top is
  type words is array(0 to 15) of std_logic_vector(7 downto 0);
  signal cells : words;
begin
"""
    write = "if we='1' then cells(to_integer(unsigned(a))) <= d; end if;"
    read = "q <= cells(to_integer(unsigned(a)));"
    clock = 'other' if kind == 'dual_clock' else 'clk'
    if kind == 'write_first':
        read = "if we='1' then q <= d; else q <= cells(to_integer(unsigned(a))); end if;"
    elif kind == 'no_change':
        read = "if we='0' then q <= cells(to_integer(unsigned(a))); end if;"
    elif kind == 'simple_dual':
        read = "q <= cells(to_integer(unsigned(b)));"
    elif kind == 'enabled':
        read = "if en='1' then q <= cells(to_integer(unsigned(a))); end if;"
    elif kind == 'reset':
        read = "if reset='1' then q <= x\"2d\"; elsif en='1' then q <= cells(to_integer(unsigned(a))); end if;"
    elif kind == 'masked':
        write = """for lane in 0 to 1 loop
          if (lane=0 and we='1') or (lane=1 and en='1') then
            cells(to_integer(unsigned(a)))(lane*4+3 downto lane*4) <= d(lane*4+3 downto lane*4);
          end if; end loop;"""
    elif kind in ('rom', 'async_rom'):
        content = ','.join(f'x"{i*11+3:02x}"' for i in range(16))
        prefix = prefix.replace('signal cells : words;', f'constant cells : words := ({content});')
        write = ''
    body = (f"process(clk) begin if rising_edge(clk) then {write} end if; end process;\n" if write else '')
    body += ("q <= cells(to_integer(unsigned(a)));\n" if kind in ('async', 'async_rom') else
             f"process({clock}) begin if rising_edge({clock}) then {read} end if; end process;\n")
    body += "r <= (others=>'0');\nend;\n" if 'rom' in kind else "r <= cells(to_integer(unsigned(b)));\nend;\n"
    if kind == 'shared_read_clocks':
        body = body.replace("r <= cells(to_integer(unsigned(b)));",
                            "process(other) begin if rising_edge(other) then r <= cells(to_integer(unsigned(a))); end if; end process;")
    if kind == 'record':
        prefix = prefix.replace('signal cells : words;',
            'type bank_t is record cells : words; tag : std_logic; end record; signal bank : bank_t;')
        body = body.replace('cells(', 'bank.cells(').replace('r <= bank.cells(to_integer(unsigned(b)));',
            "bank.tag <= we; r <= bank.cells(to_integer(unsigned(b))) when bank.tag='1' else (others=>'0');")
    if kind in ('generate', 'generate_record'):
        prefix = prefix.replace('signal cells : words;', '')
        body = """g: for lane in 0 to 1 generate
          type lane_words is array(0 to 15) of std_logic_vector(3 downto 0);
          signal cells : lane_words;
        begin
          process(clk) begin if rising_edge(clk) then
            if we='1' then cells(to_integer(unsigned(a))) <= d(lane*4+3 downto lane*4); end if;
            q(lane*4+3 downto lane*4) <= cells(to_integer(unsigned(a)));
          end if; end process;
          r(lane*4+3 downto lane*4) <= cells(to_integer(unsigned(b)));
        end generate; end;
        """
        if kind == 'generate_record':
            body = body.replace('signal cells : lane_words;',
                'type bank_t is record cells : lane_words; end record; signal bank : bank_t;')
            body = body.replace('cells(', 'bank.cells(')
    return prefix + body


VHDL_BENCH = """library ieee; use ieee.std_logic_1164.all; use ieee.numeric_std.all;
use std.textio.all;
entity tb is end;
architecture test of tb is
  signal clk, other, we, en, reset : std_logic := '0';
  signal a,b : std_logic_vector(3 downto 0) := (others=>'0');
  signal d,e,q,r : std_logic_vector(7 downto 0) := (others=>'0');
begin
  dut: entity work.top port map(clk,other,we,en,reset,a,b,d,e,q,r);
  process
    file stimulus : text open read_mode is "stim_dec.txt";
    file trace : text open write_mode is "reference.txt";
    variable row, result : line;
    variable av,bv,dv,ev,wv,nv,rv : integer;
  begin
    for cycle in 0 to 4031 loop
      readline(stimulus,row);
      read(row,av); read(row,bv); read(row,dv); read(row,ev);
      read(row,wv); read(row,nv); read(row,rv);
      a<=std_logic_vector(to_unsigned(av,4)); b<=std_logic_vector(to_unsigned(bv,4));
      d<=std_logic_vector(to_unsigned(dv,8)); e<=std_logic_vector(to_unsigned(ev,8));
      if wv=1 then we<='1'; else we<='0'; end if;
      if nv=1 then en<='1'; else en<='0'; end if;
      if rv=1 then reset<='1'; else reset<='0'; end if;
      clk<='0'; other<='0'; wait for 5 ns;
      clk<='1'; wait for 2 ns; other<='1'; wait for 3 ns;
      write(result,string'("TRACE ")); write(result,cycle);
      write(result,string'(" ")); write(result,to_hstring(q));
      write(result,string'(" ")); write(result,to_hstring(r)); writeline(trace,result);
    end loop;
    wait;
  end process;
end;
"""

class MemoryModelsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        required = ['iverilog', 'vvp', 'verilator', 'yosys']
        missing = [tool for tool in required if not shutil.which(tool)]
        if missing:
            message = 'memory model validation requires ' + ', '.join(missing)
            raise RuntimeError(message)
        cls.ghdl = os.environ.get('GHDL') or shutil.which('ghdl') or shutil.which('ghdl-gcc')
        if not cls.ghdl and not shutil.which('nvc'):
            raise RuntimeError('memory model validation requires GHDL or NVC')

    def tearDown(self):
        if naja.NLUniverse.get():
            naja.NLUniverse.get().destroy()

    def simulate(self, work, files, simulator, start):
        if simulator == 'iverilog':
            run(['iverilog', '-g2012' if files == ['source.v'] else '-g2001',
                 '-s', 'tb', '-o', 'sim', *files, 'tb.v'], work)
            result = run(['vvp', 'sim'], work)
        else:
            run(['verilator', '--binary', '--timing', '-Wno-fatal', '--top-module', 'tb',
                 '--Mdir', 'obj', '-o', 'sim', '-j', '4', *files, 'tb.v'], work)
            result = run([str(work / 'obj' / 'sim')], work)
        return [row for row in result.splitlines() if row.startswith('TRACE ') and int(row.split()[1]) >= start]

    def check_inference(self, work, memories):
        # Clearing the entire storage array on reset is simulated, but FPGA
        # block RAMs cannot implement that operation as an inferred RAM port.
        if any(m['resetMode'] != 'none' for m in memories):
            return
        expected_registered = sum(p['clocked'] for m in memories for p in m['readPorts'])
        for flatten in (False, True):
            script = ('read_verilog dump.v naja_primitives.v; hierarchy -top top; '
                      + ('flatten; ' if flatten else '')
                      + 'proc; opt; memory_dff; memory_collect; write_json inferred.json')
            run(['yosys', '-Q', '-T', '-p', script], work)
            modules = json.loads((work / 'inferred.json').read_text())['modules']
            def counts(name):
                memories = registered = 0
                for cell in modules[name]['cells'].values():
                    # Yosys 0.9 (Ubuntu 22.04) emits the legacy $mem type.
                    if cell['type'] in ('$mem', '$mem_v2'):
                        memories += 1
                        enabled = cell['parameters']['RD_CLK_ENABLE']
                        if isinstance(enabled, int):
                            ports = cell['parameters']['RD_PORTS']
                            ports = int(ports, 2) if isinstance(ports, str) else ports
                            enabled = format(enabled & ((1 << ports) - 1), 'b')
                        registered += enabled.count('1')
                    elif cell['type'] in modules:
                        m, r = counts(cell['type'])
                        memories += m
                        registered += r
                return memories, registered
            actual_memories, actual_registered = counts('top')
            self.assertEqual(actual_memories, len(memories), ('flatten', flatten))
            if not flatten:
                self.assertEqual(actual_registered, expected_registered, 'registered reads inside memory modules')

    def test_source_and_dump(self):
        for kind in ('read_first', 'write_first', 'no_change', 'simple_dual', 'enabled', 'reset', 'reset_combined', 'dual_clock', 'shared_read_clocks',
                     'async', 'masked', 'true_dual', 'true_dual_same', 'generate', 'rom', 'async_rom',
                     'storage_sync_reset', 'storage_async_high', 'storage_async_low'):
            with self.subTest(kind=kind), tempfile.TemporaryDirectory(prefix='naja-memory-') as directory:
                work = Path(directory)
                (work / 'source.v').write_text(sv_source(kind))
                (work / 'tb.v').write_text(BENCH)
                (work / 'stim.txt').write_text(testbench())
                if naja.NLUniverse.get():
                    naja.NLUniverse.get().destroy()
                u = naja.NLUniverse.create()
                db = naja.NLDB.create(u)
                top = db.loadSystemVerilog([str(work / 'source.v')], diagnostics_report_path=None)
                top.dumpGateLevelVerilog(str(work), 'dump.v')
                memories = [i.getMemoryInterface() for i in top.getInstances() if i.getModel().hasMemoryInterface()]
                self.assertEqual(len(memories), 2 if kind == 'generate' else 1)
                if kind not in ('async', 'async_rom'):
                    self.assertTrue(any(p['clocked'] for p in memories[0]['readPorts']))
                registered = [p for m in memories for p in m['readPorts'] if p['clocked']]
                if kind in ('shared_read_clocks', 'true_dual', 'true_dual_same'):
                    self.assertEqual(len(registered), 2)
                if kind in ('write_first', 'no_change'):
                    self.assertEqual([p['mode'] for p in registered], [kind])
                self.check_inference(work, memories)
                # Verify snapshot semantics after reloading into a fresh universe.
                db.dumpNajaIF(str(work / 'snapshot'))
                u.destroy()
                db = naja.NLDB.loadNajaIF(str(work / 'snapshot'))
                restored = naja.NLUniverse.get().getTopDesign()
                (work / 'reload').mkdir()
                restored.dumpGateLevelVerilog(str(work / 'reload'), 'dump.v')
                start = 0 if 'rom' in kind else 32
                references = []
                for simulator in ('iverilog', 'verilator'):
                    expected = self.simulate(work, ['source.v'], simulator, start)
                    actual = self.simulate(work, ['dump.v', 'naja_primitives.v'], simulator, start)
                    self.assertEqual(expected, actual, (kind, simulator))
                    reloaded = self.simulate(work, ['reload/dump.v', 'reload/naja_primitives.v'], simulator, start)
                    self.assertEqual(expected, reloaded, (kind, simulator, 'snapshot'))
                    references.append(expected)
                self.assertEqual(*references)
                naja.NLUniverse.get().destroy()

    def test_vhdl_source_and_dump(self):
        for kind in ('read_first', 'write_first', 'no_change', 'simple_dual', 'enabled',
                     'reset', 'dual_clock', 'shared_read_clocks', 'async', 'masked', 'generate', 'generate_record', 'record', 'rom', 'async_rom'):
            with self.subTest(kind=kind), tempfile.TemporaryDirectory(prefix='naja-memory-') as directory:
                work = Path(directory)
                if naja.NLUniverse.get():
                    naja.NLUniverse.get().destroy()
                (work / 'source.vhd').write_text(vhdl_source(kind))
                (work / 'tb.vhd').write_text(VHDL_BENCH)
                (work / 'tb.v').write_text(BENCH)
                stimuli = testbench()
                (work / 'stim.txt').write_text(stimuli)
                values = [int(row, 16) for row in stimuli.splitlines()]
                (work / 'stim_dec.txt').write_text(''.join(
                    f"{v>>23} {(v>>19)&15} {(v>>11)&255} {(v>>3)&255} {(v>>2)&1} {(v>>1)&1} {v&1}\n"
                    for v in values))
                db = naja.NLDB.create(naja.NLUniverse.create())
                top = db.loadVHDL(str(work / 'source.vhd'), top='top', diagnostics_report_path=None)
                top.dumpGateLevelVerilog(str(work), 'dump.v')
                memories = [i.getMemoryInterface() for i in top.getInstances() if i.getModel().hasMemoryInterface()]
                self.assertTrue(memories)
                if kind not in ('async', 'async_rom'):
                    self.assertTrue(any(p['clocked'] for m in memories for p in m['readPorts']))
                registered = [p for m in memories for p in m['readPorts'] if p['clocked']]
                if kind in ('shared_read_clocks', 'true_dual', 'true_dual_same'):
                    self.assertEqual(len(registered), 2)
                if kind in ('write_first', 'no_change'):
                    self.assertEqual([p['mode'] for p in registered], [kind])
                self.check_inference(work, memories)
                if self.ghdl:
                    run([self.ghdl, '-a', '--std=08', 'source.vhd', 'tb.vhd'], work)
                    run([self.ghdl, '-e', '--std=08', 'tb'], work)
                    run([self.ghdl, '-r', '--std=08', 'tb', '--stop-time=40320ns'], work)
                else:
                    run(['nvc', '--std=2008', '-a', 'source.vhd', 'tb.vhd', '-e', 'tb',
                         '-r', 'tb', '--stop-time=40320ns'], work)
                start = 0 if 'rom' in kind else 32
                expected = [row.lower() for row in (work / 'reference.txt').read_text().splitlines()
                            if int(row.split()[1]) >= start]
                for simulator in ('iverilog', 'verilator'):
                    actual = self.simulate(work, ['dump.v', 'naja_primitives.v'], simulator, start)
                    self.assertEqual(expected, [row.lower() for row in actual], (kind, simulator))
                naja.NLUniverse.get().destroy()


class MemoryValidationToolsTest(unittest.TestCase):
    def test_missing_tools_fail(self):
        for missing in ('iverilog', 'vvp', 'verilator', 'yosys'):
            with self.subTest(missing=missing), patch.dict(os.environ, {}, clear=True), \
                 patch(__name__ + '.shutil.which', side_effect=lambda tool: None if tool == missing else tool):
                with self.assertRaisesRegex(RuntimeError, missing):
                    MemoryModelsTest.setUpClass()

    def test_missing_vhdl_simulator_fails(self):
        with patch.dict(os.environ, {}, clear=True), \
             patch(__name__ + '.shutil.which', side_effect=lambda tool: tool if tool in
                   ('iverilog', 'vvp', 'verilator', 'yosys') else None):
            with self.assertRaisesRegex(RuntimeError, 'GHDL or NVC'):
                MemoryModelsTest.setUpClass()

    def test_either_vhdl_simulator_is_supported(self):
        for simulator in ('ghdl', 'ghdl-gcc', 'nvc'):
            with self.subTest(simulator=simulator), patch.dict(os.environ, {}, clear=True), \
                 patch(__name__ + '.shutil.which', side_effect=lambda tool: tool if tool in
                       ('iverilog', 'vvp', 'verilator', 'yosys', simulator) else None):
                MemoryModelsTest.setUpClass()


class MemoryInferenceCheckerTest(unittest.TestCase):
    def test_yosys_json_encodings(self):
        # Older Yosys JSON uses integer masks (possibly signed); newer versions
        # use binary strings. Count each instance of a shared memory module.
        for cell_type in ('$mem', '$mem_v2'):
            for enabled in ('11', 3, -1):
                with self.subTest(cell_type=cell_type, enabled=enabled), tempfile.TemporaryDirectory() as directory:
                    work = Path(directory)
                    data = {'modules': {
                        'top': {'cells': {'a': {'type': 'bank'}, 'b': {'type': 'bank'}}},
                        'bank': {'cells': {'storage': {'type': cell_type, 'parameters': {
                            'RD_PORTS': 2, 'RD_CLK_ENABLE': enabled}}}},
                    }}
                    def collect(args, cwd):
                        (cwd / 'inferred.json').write_text(json.dumps(data))
                    memories = [{'resetMode': 'none', 'readPorts': [{'clocked': True}] * 2}] * 2
                    with patch(__name__ + '.run', side_effect=collect):
                        MemoryModelsTest().check_inference(work, memories)
                        data['modules']['bank']['cells']['storage']['parameters']['RD_CLK_ENABLE'] = 0
                        with self.assertRaises(AssertionError):
                            MemoryModelsTest().check_inference(work, memories)

    def test_simulation_does_not_use_host_compiler_cache(self):
        with patch.dict(os.environ, {'OBJCACHE': 'ccache'}), \
             patch(__name__ + '.subprocess.run') as execute:
            execute.return_value.returncode = 0
            execute.return_value.stdout = ''
            run(['verilator', '--version'], Path('.'))
            self.assertEqual(execute.call_args.kwargs['env']['OBJCACHE'], '')
            self.assertEqual(os.environ['OBJCACHE'], 'ccache')


if __name__ == '__main__':
    unittest.main()
