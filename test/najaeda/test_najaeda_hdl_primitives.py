# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

"""External primitive binding preserves models and language-specific interfaces."""

from pathlib import Path
import os
import subprocess
import tempfile
import unittest

from najaeda import naja, netlist


LIBERTY = '''library(CELL_LIB) {
  type(word) { base_type : array; data_type : bit; bit_width : 3;
               bit_from : 4; bit_to : 2; downto : true; }
  cell(CELL_A) {
    pin(A) { direction : input; }
    pin(Y) { direction : output; function : "!A";
      timing() { related_pin : "A"; timing_type : combinational; }
    }
  }
  cell(CELL_B) {
    bus(A) { bus_type : word; direction : input; }
    bus(Y) { bus_type : word; direction : output; }
  }
  cell(CELL_F) {
    ff(IQ, IQN) { clocked_on : "C"; next_state : "D"; }
    pin(C) { direction : input; clock : true; }
    pin(D) { direction : input; }
    pin(Q) { direction : output; function : "IQ"; }
  }
}'''
SV = 'module top(input a, output y); CELL_A u(.A(a), .Y(y)); endmodule'
VHDL_HEADER = '''library ieee; use ieee.std_logic_1164.all;
entity top is port(a: in std_logic; y: out std_logic); end;
'''
VHDL_COMPONENT = VHDL_HEADER + '''architecture rtl of top is
  component cell_a port(a: in std_logic; y: out std_logic); end component;
begin u: CeLl_A port map(a, y); end;'''
VHDL_DIRECT = VHDL_HEADER.replace('entity top', 'library cell_lib;\nentity top') + '''
architecture rtl of top is begin
  u: entity CELL_LIB.cell_a port map(a => a, y => y);
end;'''
SV_PRIMITIVE_PARAMETERS = r'''
module top(input a, output y, z, w);
  localparam [3:0] code = 4'b0010 ^ 4'b0001;
  CELL_A #(.PATTERN(code), .FLAG(1'bx), .DEPTH(6 - 1),
           .LABEL_TEXT("a\"b"), .ACTIVE("TRUE")) u (.A(a), .Y(y));
  CELL_A defaults (.A(a), .Y(z));
  CELL_A #(.PATTERN(0)) explicit_default (.A(a), .Y(w));
endmodule
'''
VHDL_PRIMITIVE_GENERICS = '''library ieee; use ieee.std_logic_1164.all;
entity wrapper is
  generic (code : bit_vector(4 to 7));
  port (a : in std_logic; y, z : out std_logic);
end;
architecture rtl of wrapper is
  component cell_a
    generic (pattern : bit_vector(3 downto 0) := "0010";
             flag : bit := '1'; depth : integer := -2;
             label_text : string := "plain"; active : boolean := true);
    port (a : in std_logic; y : out std_logic);
  end component;
begin
  edited: cell_a generic map (code, '0', 6 - 1, "a" & """b", AcTiVe => false) port map (a, y);
  defaults: cell_a port map (a, z);
end;
library ieee; use ieee.std_logic_1164.all;
entity top is port (a : in std_logic; y, z : out std_logic); end;
architecture rtl of top is begin
  u: entity work.wrapper generic map (code => x"9") port map (a, y, z);
end;'''


def add_cell_parameters(model):
    naja.SNLParameter.createBinary(model, 'PATTERN', 4, 0)
    naja.SNLParameter.createBinary(model, 'FLAG', 1, 0)
    naja.SNLParameter.createDecimal(model, 'DEPTH', 0)
    naja.SNLParameter.createString(model, 'LABEL_TEXT', '')
    naja.SNLParameter.createBoolean(model, 'ACTIVE', False)


class HDLPrimitiveTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.reset()

    def tearDown(self):
        if naja.NLUniverse.get():
            naja.NLUniverse.get().destroy()
        self.tmp.cleanup()

    def reset(self):
        if naja.NLUniverse.get():
            naja.NLUniverse.get().destroy()
        path = self.root / 'cells.lib'
        path.write_text(LIBERTY)
        netlist.load_liberty(str(path))
        self.db = naja.NLUniverse.get().getTopDB()
        self.cells = self.db.getLibrary('CELL_LIB')

    def load(self, source, language='sv', **kwargs):
        path = self.root / ('top.' + language)
        path.write_text(source)
        if language == 'sv':
            config = netlist.SystemVerilogConfig(diagnostics_report_path=None)
            netlist.load_system_verilog(str(path), config, **kwargs)
        else:
            netlist.load_vhdl(str(path), diagnostics_report_path=None, **kwargs)
        return naja.NLUniverse.get().getTopDesign()

    def assert_cell(self, top):
        model = self.cells.getSNLDesign('CELL_A')
        instance = top.getInstance('u')
        self.assertEqual(instance.getModel(), model)
        self.assertTrue(model.isPrimitive())
        self.assertFalse(model.isBlackBox())
        self.assertEqual(model.getTruthTable(), [1, 1])
        self.assertEqual(list(naja.SNLDesign.getCombinatorialInputs(model.getTerm('Y'))),
                         [model.getTerm('A')])
        for pin, signal in [('A', 'a'), ('Y', 'y')]:
            self.assertEqual(instance.getInstTerm(model.getTerm(pin)).getNet(), top.getNet(signal))
        self.assertEqual(list(top.getLibrary().getSNLDesigns()), [top])

    def test_systemverilog_and_vhdl_identity(self):
        for language, source in [('sv', SV), ('vhd', VHDL_COMPONENT), ('vhd', VHDL_DIRECT)]:
            with self.subTest(language=language, source=source):
                self.reset()
                self.assert_cell(self.load(source, language))

    def test_explicit_sv_stub_and_positional_order(self):
        self.assert_cell(self.load(
            'module CELL_A(output Y, input A); endmodule\n' +
            SV.replace('.A(a), .Y(y)', 'y, a')))

    def test_sv_primitive_parameters(self):
        model = self.cells.getSNLDesign('CELL_A')
        add_cell_parameters(model)
        top = self.load(SV_PRIMITIVE_PARAMETERS)
        for name, expected in [
                ('u', {'PATTERN': "4'b0011", 'FLAG': "1'bx", 'DEPTH': '5',
                       'LABEL_TEXT': 'a"b', 'ACTIVE': '1'}),
                ('defaults', {}),
                ('explicit_default', {'PATTERN': "32'b" + '0' * 32})]:
            with self.subTest(instance=name):
                instance = top.getInstance(name)
                self.assertEqual(instance.getModel(), model)
                self.assertEqual({p.getName(): p.getValue() for p in instance.getInstParameters()},
                                 expected)
        self.assert_cell(top)

    def test_sv_primitive_parameter_errors(self):
        for override, diagnostic in [
                ('.MISSING(1)', r'unknown primitive parameter: CELL_A\.MISSING'),
                ('1', 'positional primitive parameter overrides'),
                ('.PATTERN("text")', r'value does not match primitive parameter: CELL_A\.PATTERN')]:
            with self.subTest(override=override):
                self.reset()
                add_cell_parameters(self.cells.getSNLDesign('CELL_A'))
                with self.assertRaisesRegex(RuntimeError, diagnostic):
                    self.load(SV.replace('CELL_A u', f'CELL_A #({override}) u'))

    def test_sv_required_primitive_parameter(self):
        model = self.cells.getSNLDesign('CELL_A')
        naja.SNLParameter.createBinary(model, 'REQUIRED', 4)
        top = self.load(SV.replace('CELL_A u', "CELL_A #(.REQUIRED(4'b0101)) u"))
        self.assertEqual(top.getInstance('u').getInstParameter('REQUIRED').getValue(), "4'b0101")
        self.reset()
        model = self.cells.getSNLDesign('CELL_A')
        naja.SNLParameter.createBinary(model, 'REQUIRED', 4)
        with self.assertRaisesRegex(RuntimeError, 'REQUIRED'):
            self.load(SV)

    def test_vhdl_explicit_entity_interface(self):
        self.assert_cell(self.load(VHDL_COMPONENT.replace('architecture rtl',
            'library ieee; use ieee.std_logic_1164.all;\n'
            'entity cell_a is port(a: in std_logic; y: out std_logic); end;\narchitecture rtl'),
            'vhd'))

    def test_vhdl_primitive_generics_through_wrapper(self):
        model = self.cells.getSNLDesign('CELL_A')
        add_cell_parameters(model)
        top = self.load(VHDL_PRIMITIVE_GENERICS, 'vhd')
        wrapper = top.getInstance('u').getModel()
        for name, expected in [
                ('edited', {'PATTERN': "4'b1001", 'FLAG': "1'b0", 'DEPTH': '5',
                            'LABEL_TEXT': 'a"b', 'ACTIVE': 'FALSE'}),
                ('defaults', {'PATTERN': "4'b0010", 'FLAG': "1'b1", 'DEPTH': '-2',
                              'LABEL_TEXT': 'plain', 'ACTIVE': 'TRUE'})]:
            cell = wrapper.getInstance(name)
            self.assertEqual(cell.getModel(), model)
            self.assertEqual({p.getName(): p.getValue() for p in cell.getInstParameters()}, expected)

        edited = wrapper.getInstance('edited')
        numeric_parameters = ('PATTERN', 'FLAG', 'DEPTH')
        vhdl_values = [edited.getInstParameter(name).getValue() for name in numeric_parameters]
        self.reset()
        add_cell_parameters(self.cells.getSNLDesign('CELL_A'))
        path = self.root / 'equivalent.v'
        path.write_text("""module top(input a, output y);
          CELL_A #(.PATTERN(4'h9), .FLAG(1'b0), .DEPTH(5)) u(.A(a), .Y(y));
        endmodule""")
        netlist.load_gate_level_verilog(str(path))
        cell = self.db.getTopDesign().getInstance('u')
        self.assertEqual([cell.getInstParameter(name).getValue() for name in numeric_parameters],
                         vhdl_values)

    def test_vhdl_primitive_named_actuals_without_generic_declarations(self):
        for source in (VHDL_COMPONENT, VHDL_DIRECT):
            with self.subTest(source=source):
                self.reset()
                model = self.cells.getSNLDesign('CELL_A')
                add_cell_parameters(model)
                top = self.load(source.replace('port map', 'generic map (pattern => "0110") port map'), 'vhd')
                instance = top.getInstance('u')
                self.assertEqual(instance.getModel(), model)
                self.assertEqual(instance.getInstParameter('PATTERN').getValue(), "4'b0110")
                self.assertIsNone(instance.getInstParameter('FLAG'))

    def test_vhdl_primitive_generic_errors(self):
        cases = [
            ('generic (missing : bit := \'1\');', '', 'unknown primitive parameter: missing'),
            ('', 'generic map (missing => \'1\')', 'unknown primitive parameter: missing'),
            ('', 'generic map ("0110")', 'positional primitive generic'),
            ('', 'generic map (pattern => a)', 'logic generic actual must be static'),
            ('generic (pattern : bit_vector(3 downto 0));',
             'generic map (pattern => "10")', 'length mismatch'),
            ('generic (pattern : integer := 2);', '', 'type does not match primitive parameter'),
        ]
        for generic, mapping, error in cases:
            with self.subTest(generic=generic, mapping=mapping):
                self.reset()
                add_cell_parameters(self.cells.getSNLDesign('CELL_A'))
                source = VHDL_COMPONENT.replace('component cell_a port', f'component cell_a {generic} port')
                with self.assertRaisesRegex(RuntimeError, error):
                    self.load(source.replace('port map', f'{mapping} port map'), 'vhd')

        self.reset()
        model = self.cells.getSNLDesign('CELL_A')
        add_cell_parameters(model)
        naja.SNLParameter.createBinary(model, 'pattern', 4, 0)
        with self.assertRaisesRegex(RuntimeError, 'ambiguous primitive parameter'):
            self.load(VHDL_DIRECT.replace('port map', 'generic map (pattern => "0110") port map'), 'vhd')

    def test_bus_declaration_order(self):
        sv = '''module top(input [0:2] a, output [0:2] y);
          CELL_B u(.A(a), .Y(y)); endmodule'''
        vhdl = '''entity top is port(a: in bit_vector(0 to 2); y: out bit_vector(0 to 2)); end;
          architecture rtl of top is
          component cell_b port(a: in bit_vector(8 to 10); y: out bit_vector(8 to 10)); end component;
          begin u: cell_b port map(y => y, a => a); end;'''
        for language, source in [('sv', sv), ('vhd', vhdl)]:
            self.reset()
            top = self.load(source, language)
            instance = top.getInstance('u')
            model = self.cells.getSNLDesign('CELL_B')
            self.assertEqual(instance.getModel(), model)
            for pin, signal in [('A', 'a'), ('Y', 'y')]:
                for term, net in zip(model.getTerm(pin).getBits(), top.getNet(signal).getBits()):
                    self.assertEqual(instance.getInstTerm(term).getNet(), net)

    def test_sequential_model_and_snapshot(self):
        for language, source in [
                ('sv', 'module top(input c,d, output q); CELL_F u(.C(c),.D(d),.Q(q)); endmodule'),
                ('vhd', '''entity top is port(c,d: in bit; q: out bit); end;
                  architecture rtl of top is component cell_f port(c,d: in bit; q: out bit); end component;
                  begin u: cell_f port map(c,d,q); end;''')]:
            self.reset()
            top = self.load(source, language)
            model = top.getInstance('u').getModel()
            self.assertEqual(model, self.cells.getSNLDesign('CELL_F'))
            self.assertIsNotNone(model.getSequentialModel())
            snapshot = self.root / ('snapshot-' + language)
            self.db.dumpNajaIF(str(snapshot))
            naja.NLUniverse.get().destroy()
            netlist.load_liberty(str(self.root / 'cells.lib'))
            self.cells = naja.NLUniverse.get().getTopDB().getLibrary('CELL_LIB')
            db = naja.NLDB.loadNajaIF(str(snapshot))
            self.assertEqual(db.getTopDesign().getInstance('u').getModel(),
                             db.getLibrary('CELL_LIB').getSNLDesign('CELL_F'))
            self.assertIsNotNone(db.getTopDesign().getInstance('u').getModel().getSequentialModel())

    def test_generated_and_array_instances(self):
        top = self.load("""module top(input [1:0] a, output [1:0] y, z);
          for (genvar k=0; k<2; k++) begin: g
            CELL_A u(.A(a[k]), .Y(y[k]));
          end
          CELL_A v[1:0](.A(a), .Y(z));
        endmodule""")
        instances = list(top.getInstances())
        self.assertEqual(len(instances), 4)
        model = self.cells.getSNLDesign('CELL_A')
        self.assertTrue(all(i.getModel() == model for i in instances))
        for instance in instances:
            self.assertTrue(all(t.getNet() is not None for t in instance.getInstTerms()))

    def test_escaped_external_identifiers(self):
        for language in ('sv', 'vhd'):
            self.reset()
            library = naja.NLLibrary.createPrimitives(self.db, 'EXTRA')
            model = naja.SNLDesign.createPrimitive(library, 'gate.x')
            a = naja.SNLScalarTerm.create(model, naja.SNLTerm.Direction.Input, 'I+')
            y = naja.SNLScalarTerm.create(model, naja.SNLTerm.Direction.Output, 'O!')
            source = (r'module top(input a, output y); \gate.x u(.\I+ (a), .\O! (y)); endmodule'
                      if language == 'sv' else
                      VHDL_HEADER.replace('entity top', 'library extra; entity top') +
                      r'architecture rtl of top is begin u: entity extra.\gate.x\ port map(\I+\ => a, \O!\ => y); end;')
            top = self.load(source, language)
            instance = top.getInstance('u')
            self.assertEqual(instance.getModel(), model)
            self.assertEqual(instance.getInstTerm(a).getNet(), top.getNet('a'))
            self.assertEqual(instance.getInstTerm(y).getNet(), top.getNet('y'))

    def test_vhdl_case_collisions(self):
        naja.SNLDesign.createPrimitive(self.cells, 'cell_a')
        with self.assertRaisesRegex(RuntimeError, 'ambiguous primitive'):
            self.load(VHDL_COMPONENT, 'vhd')
        self.reset()
        model = self.cells.getSNLDesign('CELL_A')
        naja.SNLScalarTerm.create(model, naja.SNLTerm.Direction.Input, 'a')
        with self.assertRaisesRegex(RuntimeError, 'ambiguous case-insensitive getTerm'):
            self.load(VHDL_COMPONENT, 'vhd')

    def test_snapshot_rejects_mismatched_source_interfaces(self):
        self.load(SV)
        snapshot = self.root / 'mismatched-snapshot'
        self.db.dumpNajaIF(str(snapshot))
        self.reset()
        self.cells.getSNLDesign('CELL_A').getTerm('A').setName('DIFFERENT')
        with self.assertRaisesRegex(RuntimeError, 'snapshot library interface differs'):
            netlist.load_naja_if(str(snapshot))

    def test_case_insensitive_lookups_and_lifecycle(self):
        self.assertIsNone(self.db.getLibrary('cell_lib'))
        self.assertEqual(self.db.getLibraryCaseInsensitive('cell_lib'), self.cells)
        model = self.cells.getSNLDesignCaseInsensitive('cell_a')
        self.assertIsNone(self.cells.getSNLDesign('cell_a'))
        self.assertEqual(model.getTermCaseInsensitive('a'), model.getTerm('A'))
        self.assertIsNone(model.getTermCaseInsensitive('absent'))
        duplicate = naja.SNLScalarTerm.create(model, naja.SNLTerm.Direction.Input, 'a')
        with self.assertRaisesRegex(RuntimeError, 'ambiguous'):
            model.getTermCaseInsensitive('A')
        duplicate.destroy()
        self.assertEqual(model.getTermCaseInsensitive('a'), model.getTerm('A'))
        other = naja.SNLDesign.createPrimitive(self.cells, 'cell_a')
        with self.assertRaisesRegex(RuntimeError, 'ambiguous'):
            self.cells.getSNLDesignCaseInsensitive('CELL_A')
        other.setName('cell_other')
        self.assertEqual(self.cells.getSNLDesignCaseInsensitive('cell_a'), model)
        otherlib = naja.NLLibrary.create(self.db, 'cell_lib')
        with self.assertRaisesRegex(RuntimeError, 'ambiguous'):
            self.db.getLibraryCaseInsensitive('CELL_LIB')
        otherlib.setName('RENAMED')
        for owner, method in [(self.db, 'getLibraryCaseInsensitive'),
                              (self.cells, 'getSNLDesignCaseInsensitive'),
                              (model, 'getTermCaseInsensitive')]:
            with self.assertRaises(TypeError):
                getattr(owner, method)(17)

    def test_errors(self):
        cases = [
            ('sv', SV.replace('CELL_A u', 'cell_a u'), 'unknown module'),
            ('sv', SV.replace('.A(a), .Y(y)', 'a, y'), 'positional primitive'),
            ('sv', 'module CELL_A(input A, output Y); assign Y=A; endmodule\n' + SV, 'conflicts'),
            ('sv', 'module CELL_A(input [1:0] A, output Y); endmodule\n' + SV, 'mismatch'),
            ('vhd', VHDL_COMPONENT.replace('y: out std_logic); end component',
                                           'y: in std_logic); end component'), 'mismatch'),
            ('vhd', VHDL_DIRECT.replace('a => a, y => y', 'a, y'), 'positional primitive'),
            ('vhd', VHDL_DIRECT.replace('CELL_LIB.cell_a', 'work.cell_a'), 'missing entity'),
        ]
        for language, source, message in cases:
            with self.subTest(language=language, message=message):
                self.reset()
                with self.assertRaisesRegex(RuntimeError, message):
                    self.load(source, language)

    def test_ambiguity_and_database_isolation(self):
        for language, source in [('sv', SV), ('vhd', VHDL_COMPONENT)]:
            self.reset()
            duplicate = naja.NLLibrary.createPrimitives(self.db, 'OTHER')
            naja.SNLDesign.createPrimitive(duplicate, 'CELL_A')
            with self.assertRaisesRegex(RuntimeError, 'ambiguous primitive'):
                self.load(source, language)
        # Explicit VHDL library qualification does not search the other library.
        self.assert_cell(self.load(VHDL_DIRECT, 'vhd'))
        db = naja.NLDB.create(naja.NLUniverse.get())
        path = self.root / 'isolated.sv'
        path.write_text(SV)
        with self.assertRaisesRegex(RuntimeError, 'unknown module'):
            db.loadSystemVerilog([str(path)], diagnostics_report_path=None)

    @unittest.skipUnless(os.environ.get('NAJA_EDIT_BINARY'), 'naja_edit binary not supplied')
    def test_cli_both_frontends(self):
        for language, source in [('systemverilog', SV), ('vhdl', VHDL_COMPONENT)]:
            with self.subTest(language=language):
                path = self.root / ('cli.sv' if language == 'systemverilog' else 'cli.vhd')
                path.write_text(source)
                output = self.root / (language + '.v')
                top_option = '--sv_top' if language == 'systemverilog' else '--vhdl_top'
                result = subprocess.run([
                    os.environ['NAJA_EDIT_BINARY'], '-f', language,
                    '-p', str(self.root / 'cells.lib'), '-i', str(path), top_option, 'top',
                    '-t', 'gate-level-verilog', '-o', str(output)],
                    cwd=self.root, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.reset()
                netlist.load_gate_level_verilog(str(output))
                self.assert_cell(naja.NLUniverse.get().getTopDesign())
                snapshot = self.root / (language + '-snapshot')
                self.db.dumpNajaIF(str(snapshot))
                result = subprocess.run([
                    os.environ['NAJA_EDIT_BINARY'], '-f', 'snl', '-p', str(self.root / 'cells.lib'),
                    '-i', str(snapshot), '-t', 'gate-level-verilog', '-o', str(output)],
                    cwd=self.root, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_extended_vhdl_pin_and_cell_names(self):
        self.assert_cell(self.load(VHDL_COMPONENT.replace('cell_a', '\\CELL_A\\')
                                  .replace('CeLl_A', '\\CELL_A\\')
                                  .replace('port map(a, y)', 'port map(\\A\\ => a, \\Y\\ => y)')
                                  .replace('port(a: in std_logic; y: out std_logic); end component',
                                           'port(\\A\\: in std_logic; \\Y\\: out std_logic); end component'), 'vhd'))
        self.reset()
        with self.assertRaisesRegex(RuntimeError, 'missing entity'):
            self.load(VHDL_COMPONENT.replace('CeLl_A', '\\cell_a\\')
                      .replace('component cell_a', 'component \\cell_a\\'), 'vhd')


if __name__ == '__main__':
    unittest.main()
