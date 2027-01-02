# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

"""Cross-process determinism contract shared by CMake, Bazel and stress CI."""

from concurrent.futures import ThreadPoolExecutor
import difflib
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


SYSTEMVERILOG = """
module leaf(input logic [4:0] a, b, input logic [1:0] op,
            output logic [4:0] y, z, output logic flag);
  function automatic logic [4:0] adjust(input logic [4:0] v);
    logic [4:0] first, second;
    first = v; second = ~v;
    if (v[0]) begin first = v ^ 5'd9; second = v + 5'd3; end
    else begin first = v + 5'd7; second = v ^ 5'd6; end
    adjust = first ^ second;
  endfunction
  typedef logic [4:0] word_t;
  function automatic word_t permute(input word_t v);
    word_t result;
    for (int k = 0; k < 5; k++) result[k] = v[(k+4)%5];
    return word_t'(result);
  endfunction
  function automatic logic [4:0] rotate(input logic [4:0] v);
    return permute(v);
  endfunction
  logic [4:0] first, second, third;
  always_comb begin
    first = a; second = b; third = a ^ b; flag = 0;
    case (op)
      0: begin
        first = adjust(a); second = rotate(b); third = adjust(b);
        if (a[1]) begin first = b; second = a; third = 5'd11; flag = 1; end
      end
      1: begin
        first = rotate(a); second = adjust(b); third = rotate(b);
        if (b[2]) begin first = 5'd13; second = a; third = b; flag = 1; end
        else begin first = b; second = 5'd17; third = a; end
      end
      default: begin
        first = adjust(b); second = adjust(a); third = rotate(a);
      end
    endcase
    y = (first * second) ^ (third >> op); z = third;
    if (b !=? {2'b?1, 3'bz0x}) y = second;
    for (int k = 0; k < 5; k++) z[k] = third[k] ^ first[k];
    z *= second;
    z -= first;
    z ^= 5'($clog2(b));
    y >>= op;
    if ($signed(first) >= $signed(second) && first != second) y = first;
    if (first < second) z[{3'b0, op}] = ^(first + second);
    if (a ==? 5'b1?0xz) z = first;
  end
endmodule
module stateful(input logic clk, rst, enable, input logic [4:0] a, b,
                output logic [4:0] q, r, s);
  always_ff @(posedge clk) begin
    if (rst) q <= 0;
    else begin
      q <= a;
      r <= b;
      if (enable) s <= a ^ b;
    end
  end
endmodule
module mixed_reset_storage(input logic clk, write_clk, rst, enable,
                           input logic [2:0] address, input logic [4:0] data,
                           output logic [4:0] q, output logic valid);
  logic [4:0] words [8];
  logic [2:0] position;
  always_ff @(posedge write_clk) if (enable) words[address] <= data;
  always_ff @(posedge clk)
    if (rst) begin position <= 0; valid <= 0; end
    else begin
      valid <= enable;
      if (enable) begin q <= words[position]; position <= position + 1; end
    end
endmodule
module storage(input logic clk_a, clk_b, we_a, we_b,
               input logic [1:0] addr_a, addr_b, input logic [2:0] a, b,
               output logic [2:0] q, r);
  logic [2:0] first [4], second [4];
  always @(posedge clk_a) begin
    if (we_a) begin first[addr_a] <= a; second[addr_a] <= b; end
    q <= first[addr_a];
  end
  always @(posedge clk_b) begin
    if (we_b) begin first[addr_b] <= b; second[addr_b] <= a; end
    r <= second[addr_b];
  end
endmodule
module sampled_load(input logic clk, load, enable, input logic [4:0] a,b,
                    output logic [4:0] q);
  initial q = 5'b10101;
  always_ff @(negedge clk or negedge load)
    if (!load) q <= {1'b0, a[3], 1'b1, a[1], q[0]};
    else if (enable) q <= b;
endmodule
module array_register(input logic clk, enable, input logic [4:0] data,
                      output wire [4:0] q);
  logic [4:0] stages [1:0][0:1], next_stages [1:0][0:1];
  logic [4:0] samples [1:0];
  assign next_stages[0][0] = data;
  assign next_stages[0][1] = stages[0][0];
  assign next_stages[1] = stages[0];
  always_ff @(posedge clk) if (enable) begin
    stages <= next_stages;
    samples <= '{data, ~data};
  end
  assign q = stages[1][1] ^ samples[0];
endmodule
module top(input logic [9:0] a, b, input logic [1:0] op,
           input logic clk_a, clk_b, rst, enable,
           output wire [9:0] y, z, output wire [1:0] flag,
           output wire [4:0] q, r, s, mixed_q, load_q, array_q, output wire mixed_valid,
           output wire [2:0] mem_q, mem_r);
  array_register array_regs(clk_a, enable, b[4:0], array_q);
  sampled_load sampled(clk_a, rst, enable, a[4:0], b[4:0], load_q);
  stateful regs(clk_a, rst, enable, a[4:0], b[4:0], q, r, s);
  mixed_reset_storage mixed(clk_a, clk_b, rst, enable, a[2:0], b[4:0], mixed_q, mixed_valid);
  storage mems(clk_a, clk_b, enable, rst, op, op,
               a[2:0], b[2:0], mem_q, mem_r);
  for (genvar g = 0; g < 2; g++) begin: lanes
    leaf u(a[g*5+:5], b[g*5+:5], op, y[g*5+:5], z[g*5+:5], flag[g]);
  end
endmodule
"""

VERILOG = """
(* model_tag = "leaf" *)
module leaf(input [2:0] a, output [2:0] y);
  assign y = {a[1:0], a[2]};
endmodule
(* design_tag = "top", revision = 7, marker *)
module top((* port_tag = "input" *) input [5:0] a, output [5:0] y);
  (* net_tag = "lanes" *) wire [2:0] first, second;
  (* instance_tag = "first" *) leaf u0(.a(a[2:0]), .y(first));
  leaf u1(.a(a[5:3]), .y(second));
  assign y = {second, first};
endmodule
"""

VHDL = """
entity leaf is port(a : in bit_vector(2 downto 0);
                    y : out bit_vector(2 downto 0)); end;
architecture rtl of leaf is begin y <= not a; end;
library ieee; use ieee.numeric_std.all;
entity scale is port(a : in bit; y : out bit); end;
architecture rtl of scale is begin
  process(all) variable lane : integer range 0 to 1;
  begin
    lane := 0;
    if a='1' then lane := 1; end if;
    if lane*10=10 then y <= '1'; else y <= '0'; end if;
  end process;
end;
entity top is port(a : in bit_vector(5 downto 0);
                   y : out bit_vector(5 downto 0); flag : out bit); end;
architecture rtl of top is begin
  scalar: entity work.scale port map(a(0),flag);
  lanes: for g in 0 to 1 generate
    u: entity work.leaf port map(a(g*3+2 downto g*3), y(g*3+2 downto g*3));
  end generate;
end;
"""


def dump_state(output, timing=False, resets=False, graphs=False, cones=False, partial=False):
    from najaeda import naja

    # Capture the live database before invoking any dumper. A dumper-only sort
    # cannot repair unstable creation order, IDs, names or connectivity.
    state = []

    def attributes(obj):
        return {
            "attributes": [[a.getName(), a.getValue(), a.hasValue()] for a in obj.getAttributes()],
            "source_location": obj.getSourceLoc(),
            "source_declaration": obj.getSourceDeclaration(),
            "source_origins": obj.getSourceOrigins(),
        }

    def visit(library):
        for design in library.getSNLDesigns():
            gate = design.getInvertedInputGate()
            gate_state = None if gate is None else [gate[0], [term.getNLID().toTuple() for term in gate[1]]]
            state.append([
                design.getNLID().toTuple(), design.getName(), attributes(design),
                design.getContentHash(),
                gate_state,
                [[term.getNLID().toTuple(), term.isInvertedInput()] for term in design.getBitTerms()],
                [[p.getName(), p.getValue()] for p in design.getParameters()],
                [[i.getNLID().toTuple(), i.getName(), attributes(i),
                  i.getModel().getNLID().toTuple(),
                  [[p.getName(), p.getValue()] for p in i.getInstParameters()],
                  [[t.getNLID().toTuple(), attributes(t),
                    t.getNet().getNLID().toTuple() if t.getNet() else None]
                   for t in i.getInstTerms()]] for i in design.getInstances()],
                [[n.getNLID().toTuple(), n.getName(), attributes(n)] for n in design.getNets()],
                [[t.getNLID().toTuple(), t.getName(), attributes(t)] for t in design.getTerms()],
                [[t.getNLID().toTuple(), attributes(t)] for t in design.getBitTerms()],
                [[n.getNLID().toTuple(), attributes(n)] for n in design.getBitNets()],
            ])
        for child in library.getLibraries():
            visit(child)

    for db in naja.NLUniverse.get().getUserDBs():
        for library in db.getLibraries():
            visit(library)
    state.append(["content_hash_v1", naja.NLUniverse.get().getContentHash()])
    if timing:
        top = naja.NLUniverse.get().getTopDesign()
        if resets:
            for name in ("a", "b"):
                naja.NLClock.createPrimary(top, name, 10.0, "ns", [top.getScalarTerm(name)])
            naja.NLReset.create(top, "domain", [top.getScalarTerm("rst_n")], naja.SNLActiveLevel.Low)
        top.analyzeTiming()

        def occurrence_id(occurrence):
            obj = occurrence.getNetComponent() or occurrence.getInstance()
            if obj is None:
                path = occurrence.getPath()
                model = top if path.empty() else path.getModel()
                obj = next(net for net in model.getBitNets()
                           if naja.SNLOccurrence(path, net) == occurrence)
            return [occurrence.getPath().getInstanceIDs(), obj.getNLID().toTuple()]

        state.append(["timing_fanin", [
            [term.getNLID().toTuple(), [
                [occurrence_id(row["launchPin"]), row["kind"], row["direct"],
                 [occurrence_id(cell) for cell in row["cells"]]]
                for row in naja.SNLOccurrence(term).getFaninStartpoints()]]
            for term in top.getBitTerms()
            if term.getDirection() == naja.SNLTerm.Direction.Output]])
        if partial:
            result = naja.SNLOccurrence(top.getTerm("result")).getFaninStartpoints()
            assert len(result) == 1 and result[0]["launchPin"].getObject() == top.getTerm("source")
            stored = naja.SNLOccurrence(top.getTerm("stored")).getFaninStartpoints()
            assert len(stored) == 1 and stored[0]["kind"] == "blackbox"
            report = top.getTimingCoverageReport()
            assert len(report) == 1 and report[0]["treatment"] == "partial"
            state.append(["timing_coverage", [
                [occurrence_id(row["occurrence"]), row["model"], row["reason"],
                 row["treatment"], row["detail"]] for row in report]])
        if partial:
            result = naja.SNLOccurrence(top.getTerm("result")).getFaninStartpoints()
            assert len(result) == 1 and result[0]["launchPin"].getObject() == top.getTerm("source")
            stored = naja.SNLOccurrence(top.getTerm("stored")).getFaninStartpoints()
            assert len(stored) == 1 and stored[0]["kind"] == "blackbox"
            report = top.getTimingCoverageReport()
            assert len(report) == 1 and report[0]["treatment"] == "partial"
            state.append(["timing_coverage", [
                [occurrence_id(row["occurrence"]), row["model"], row["reason"],
                 row["treatment"], row["detail"]] for row in report]])
        if resets:
            def domains(values):
                return sorted([d.getNLReset().getName(), [occurrence_id(o) for o in d.getSources()]] for d in values)
            state.append(["reset_cones", [
                [occurrence_id(e), domains(e.getResets()), [
                    [occurrence_id(r["launchPin"]), r["kind"], r["direct"],
                     domains(r.get("asyncResets", ())), domains(r.get("syncResets", ())),
                     sorted([occurrence_id(c) for c in r["cells"]])]
                    for r in e.getFaninStartpoints()]]
                for e in top.getEndpoints()]])
            state.append(["reset_synchronizers", [
                [occurrence_id(r["output"]), domains(r["resets"]), r["stage"]]
                for r in top.getTimingDiagnostics()["resetSynchronizers"]]])
            state.append(["reset_controls", [
                [occurrence_id(r["occurrence"]), domains(r["resets"]),
                 [occurrence_id(p) for p in r["nonResetInputs"]]]
                for r in top.getTimingDiagnostics()["resetControls"]]])
    graph_dumps = []
    if graphs:
        top = naja.NLUniverse.get().getTopDesign()

        def graph_occurrence_id(occurrence):
            path = occurrence.getPath()
            obj = occurrence.getNetComponent()
            if obj is None:
                model = top if path.empty() else path.getModel()
                obj = next(net for net in model.getBitNets()
                           if naja.SNLOccurrence(path, net) == occurrence)
            return [path.getInstanceIDs(), obj.getNLID().toTuple()]

        for term_index, term in enumerate(top.getBitTerms()):
            for mode in (naja.SNLEquipotential.Mode.Standard,
                         naja.SNLEquipotential.Mode.TraverseAssigns):
                equi = naja.SNLEquipotential(term, mode=mode, keep_graph=True)
                plain = naja.SNLEquipotential(term, mode=mode)
                assert equi == plain and plain.getGraph() is None
                nodes, edges = equi.getGraph()
                assert sorted(o for _, leaves, _ in nodes for o in leaves) == sorted(equi.getInstTermOccurrences())
                assert sorted(t.getNLID().toTuple() for _, _, terms in nodes for t in terms) == sorted(
                    t.getNLID().toTuple() for t in equi.getTerms())
                state.append(["equipotential_graph", term_index, mode,
                    [[graph_occurrence_id(net), [graph_occurrence_id(o) for o in leaves],
                      [t.getNLID().toTuple() for t in terms]] for net, leaves, terms in nodes],
                    [[kind, graph_occurrence_id(crossing), source, target]
                     for kind, crossing, source, target in edges]])
                graph_dumps.append((f"equipotential-{term_index}-{mode}.dot", equi))
    if cones:
        top = naja.NLUniverse.get().getTopDesign()
        for term in top.getTerms():
            for direction in (naja.LogicCone.FanIn, naja.LogicCone.FanOut):
                cone = naja.LogicCone(naja.SNLOccurrence(term), direction)
                state.append(["logic_cone", term.getName(), direction,
                    [[node_id, occurrence.getPath().getInstanceIDs(),
                      occurrence.getObject().getNLID().toTuple(), kind, next_ids, prev_ids]
                     for node_id, occurrence, kind, next_ids, prev_ids in cone.getNodes()],
                    [node[0] for node in cone.getLeaves()]])
        cone = naja.LogicCone(naja.SNLOccurrence(top.getTerm("result")), naja.LogicCone.FanIn)
        instance = top.getInstance("cell")
        result_term = instance.getInstTerm(instance.getModel().getTerm("result"))
        assert any(node[1].getInstTerm() == result_term and node[2] == "internal"
                   for node in cone.getNodes())
        assert any(node[1].getObject() == top.getTerm("source") and node[2] == "ports"
                   for node in cone.getNodes())
        assert not any(node[1].getObject() == top.getTerm("control") for node in cone.getNodes())
        by_pin = {node[1].getInstTerm(): node for node in cone.getNodes()
                  if node[1].getInstTerm() is not None}
        source_pin = instance.getInstTerm(instance.getModel().getTerm("source"))
        assert by_pin[source_pin][0] in by_pin[result_term][3]
        hierarchy = naja.LogicCone(naja.SNLOccurrence(top.getTerm("hierarchy")), naja.LogicCone.FanIn)
        inner = top.getInstance("branch0").getModel().getInstance("inner")
        pins = [node for node in hierarchy.getNodes()
                if node[1].getInstTerm() == inner.getInstTerm(inner.getModel().getTerm("result"))]
        assert len(pins) == 2 and pins[0][1].getPath() != pins[1][1].getPath()
        shared = naja.LogicCone(naja.SNLOccurrence(top.getTerm("combined")), naja.LogicCone.FanIn)
        terms = {node[1].getInstTerm().getBitTerm().getName(): node
                 for node in shared.getNodes() if node[1].getInstTerm() is not None}
        assert terms["result"][2] == terms["other"][2] == "internal"
        assert terms["stored"][2] == "flop" and not terms["stored"][3]
        assert len(terms["result"][4]) == 2
        for name, source in (("result", "source"), ("other", "aux")):
            crossed_pin = instance.getInstTerm(instance.getModel().getTerm(source))
            assert [shared.getNodes()[child][1].getObject()
                    for child in terms[name][3]] == [crossed_pin]
            assert [shared.getNodes()[child][1].getObject()
                    for child in terms[source][3]] == [top.getTerm(source)]
    output.mkdir()
    for filename, equi in graph_dumps:
        equi.dumpDotFile(str(output / filename))
    (output / "state.json").write_text(json.dumps(state, indent=2), encoding="utf-8")
    top = naja.NLUniverse.get().getTopDesign()
    top.dumpGateLevelVerilog(str(output), "design.v")
    top.dumpFullDotFile(str(output / "design.dot"))
    top.getDB().dumpNajaIF(str(output / "snapshot"))


EXTERNAL_CELL_CASES = ("sv_liberty", "sv_primitive_parameters", "vhd_liberty", "vhd_primitive_generics")


def load_external_cells(db, kind, path):
    db.loadLibertyPrimitives([str(path)])
    if kind in ("sv_primitive_parameters", "vhd_primitive_generics"):
        from test_najaeda_hdl_primitives import add_cell_parameters
        add_cell_parameters(db.getLibrary("CELL_LIB").getSNLDesign("CELL_A"))


def worker(kind, source, output, run):
    # Keep differently sized allocations alive across native elaboration, in
    # addition to fresh-process ASLR and different Python hash seeds.
    allocations = [bytearray(512 + (i * 137) % 8192) for i in range(256 + int(run) * 17)]
    from najaeda import naja

    universe = naja.NLUniverse.create()
    db = naja.NLDB.create(universe)
    universe.setTopDB(db)
    if kind == "bitwise":
        top = naja.SNLDesign.create(naja.NLLibrary.create(db, "designs"), "top")
        universe.setTopDesign(top)
        for gate in ("and", "nand", "or", "nor", "xor", "xnor", "buf", "not"):
            for operands in ((1,) if gate in ("buf", "not") else (2, 3)):
                for width in (1, 4, 33):
                    model = naja.getOrCreateWordBitwiseGate(gate, operands, width)
                    cell = naja.SNLInstance.create(top, model)
                    assert cell.getModel().getWordBitwiseGateSignature() == (gate, operands, width)
                    for term in model.getBusTerms():
                        net = naja.SNLBusNet.create(top, width - 1, 0)
                        port = naja.SNLBusTerm.create(top, term.getDirection(), width - 1, 0)
                        port.setNet(net)
                        for bit in range(width):
                            cell.getInstTerm(term.getBusTermBit(bit)).setNet(net.getBit(bit))
    elif kind in EXTERNAL_CELL_CASES:
        load_external_cells(db, kind, Path(source).with_name("cells.lib"))
        if kind in ("sv_liberty", "sv_primitive_parameters"):
            db.loadSystemVerilog([source], diagnostics_report_path=None)
        else:
            db.loadVHDL(source, top="top", diagnostics_report_path=None)
        top = universe.getTopDesign()
        model = top.getInstance("u").getModel()
        if kind == "sv_primitive_parameters":
            assert top.getInstance("u").getInstParameter("PATTERN").getValue() == "4'b0011"
        if kind == "vhd_primitive_generics":
            cell = model.getInstance("edited")
            assert cell.getInstParameter("PATTERN").getValue() == "4'b1001"
            model = cell.getModel()
        assert model == db.getLibrary("CELL_LIB").getSNLDesign("CELL_A")
    elif kind == "liberty_cp":
        db.loadLibertyPrimitives([source])
        top = naja.SNLDesign.create(naja.NLLibrary.create(db, "designs"), "top")
        universe.setTopDesign(top)
        model = db.getLibrary("binary").getSNLDesign("pair")
        zero = naja.SNLScalarNet.create(top, "zero")
        zero.setType(naja.SNLNet.Type.Assign0)
        runtime = naja.SNLScalarNet.create(top, "runtime")
        naja.SNLScalarTerm.create(top, naja.SNLTerm.Direction.Input, "a").setNet(runtime)
        for index in range(4):
            instance = naja.SNLInstance.create(top, model, "cell" + str(index))
            instance.getInstTerm(model.getTerm("A")).setNet(zero)
            instance.getInstTerm(model.getTerm("B")).setNet(runtime if index % 2 else zero)
            for name in ("S", "C"):
                net = naja.SNLScalarNet.create(top, name + str(index))
                instance.getInstTerm(model.getTerm(name)).setNet(net)
                naja.SNLScalarTerm.create(top, naja.SNLTerm.Direction.Output,
                                         name + str(index)).setNet(net)
        universe.applyConstantPropagation()
        assert top.getTerm("C1").getNet().isConstant0()
        assert not top.getTerm("S1").getNet().isConstant()
        universe.applyDLE()
    elif kind == "liberty_cones":
        # Alternate serial and parallel bus extraction across fresh processes;
        # node IDs, adjacency order and artifacts must agree without sorting.
        if int(run) % 2:
            os.environ["NON_MT"] = "1"
        else:
            os.environ.pop("NON_MT", None)
        db.loadLibertyPrimitives([source])
        library = naja.NLLibrary.create(db, "designs")
        top = naja.SNLDesign.create(library, "top")
        universe.setTopDesign(top)
        model = db.getLibrary("mixed_timing").getSNLDesign("mixed")
        instance = naja.SNLInstance.create(top, model, "cell")
        for name in ("source", "control", "aux", "result", "stored", "other"):
            model_term = model.getTerm(name)
            port = naja.SNLScalarTerm.create(top, model_term.getDirection(), name)
            net = naja.SNLScalarNet.create(top, name)
            port.setNet(net)
            instance.getInstTerm(model_term).setNet(net)
        combined = naja.SNLBusTerm.create(top, naja.SNLTerm.Direction.Output, 3, 0, "combined")
        for bit, name in enumerate(("result", "stored", "other", "result")):
            combined.getBusTermBit(bit).setNet(top.getTerm(name).getNet())
        # Repeated wrapper models exercise every hierarchy pin and full path
        # identity without relying on pointer order or flattened equipotentials.
        wrapper = naja.SNLDesign.create(library, "wrapper")
        wrapper_in = naja.SNLScalarTerm.create(wrapper, naja.SNLTerm.Direction.Input, "a")
        wrapper_out = naja.SNLScalarTerm.create(wrapper, naja.SNLTerm.Direction.Output, "y")
        inner = naja.SNLInstance.create(wrapper, model, "inner")
        net = naja.SNLScalarNet.create(wrapper)
        wrapper_in.setNet(net)
        inner.getInstTerm(model.getTerm("source")).setNet(net)
        net = naja.SNLScalarNet.create(wrapper)
        inner.getInstTerm(model.getTerm("result")).setNet(net)
        wrapper_out.setNet(net)
        outputs = naja.SNLBusTerm.create(top, naja.SNLTerm.Direction.Output, 1, 0, "hierarchy")
        for bit in (0, 1):
            child = naja.SNLInstance.create(top, wrapper, "branch" + str(bit))
            child.getInstTerm(wrapper_in).setNet(top.getTerm("source").getNet())
            net = naja.SNLScalarNet.create(top)
            child.getInstTerm(wrapper_out).setNet(net)
            outputs.getBusTermBit(bit).setNet(net)
    elif kind == "liberty_timing":
        db.loadLibertyPrimitives([source])
        library = naja.NLLibrary.create(db, "designs")
        top = naja.SNLDesign.create(library, "top")
        universe.setTopDesign(top)
        model = db.getLibrary("timing_cells").getSNLDesign("mixed")
        instance = naja.SNLInstance.create(top, model, "cell")
        for name in ("source", "control", "result", "stored"):
            model_term = model.getTerm(name)
            port = naja.SNLScalarTerm.create(top, model_term.getDirection(), name)
            net = naja.SNLScalarNet.create(top, name)
            port.setNet(net)
            instance.getInstTerm(model_term).setNet(net)
    elif kind == "liberty_gates":
        db.loadLibertyPrimitives([source])
        library = naja.NLLibrary.create(db, "designs")
        top = naja.SNLDesign.create(library, "top")
        universe.setTopDesign(top)
        for cell in db.getLibrary("gate_polarity").getSNLDesigns():
            naja.SNLInstance.create(top, cell, cell.getName())
        gate = db.getLibrary("gate_polarity").getSNLDesign("cell6").getInvertedInputGate()
        assert gate[0] == "nand" and [t.getName() for t in gate[1]] == ["P", "Q"]
    elif kind in ("sv", "sv_timing", "sv_resets", "sv_top", "sv_recursive_top", "sv_formal",
                  "sv_tristate", "sv_auto_blackbox"):
        options = None
        if kind == "sv_top":
            options = {"slang": ["-GWIDTH=5"]}
        elif kind == "sv_recursive_top":
            options = {"slang": ["--top=top", "-GN=2"]}
        db.loadSystemVerilog([source], diagnostics_report_path=None, frontend_options=options,
                             preserve_assertions=kind == "sv_formal",
                             blackbox_unknown_modules=kind == "sv_auto_blackbox")
        if kind == "sv_auto_blackbox":
            top = universe.getTopDesign()
            first = top.getInstance("first")
            second = top.getInstance("second")
            third = top.getInstance("third")
            model = first.getModel()
            assert model.isAutoBlackBox()
            assert model == second.getModel() == third.getModel()
            assert {p.getName(): p.getValue() for p in model.getParameters()} == {
                "FILL": None, "LABEL": None, "MASK": None, "SCALE": None, "WIDTH": None}
            first_overrides = {p.getName(): p.getValue() for p in first.getInstParameters()}
            assert first_overrides == {"MASK": "4'b01xz", "WIDTH": "9"}, first_overrides
            second_overrides = {p.getName(): p.getValue() for p in second.getInstParameters()}
            assert second_overrides == {
                "FILL": "'1", "LABEL": r'"a\"b"', "MASK": "2'b01", "SCALE": "2.0"
            }, second_overrides
            assert not list(third.getInstParameters())
        if kind == "sv_tristate":
            top = universe.getTopDesign()
            pad = top.getNet("shared_bus")
            drivers = [instance for instance in top.getInstances()
                       if instance.getModel().getName() == "naja_tristate_low"]
            assert len(drivers) == pad.getWidth()
            for index, driver in enumerate(drivers):
                model = driver.getModel()
                assert driver.getInstTerm(model.getTerm("Y")).getNet() == pad.getBit(index)
    elif kind == "v_graph":
        db.loadGateLevelVerilog([source])
    elif kind == "v_black_boxes":
        top = db.loadGateLevelVerilog([source], blackbox_unknown_modules=True)
        first = top.getInstance("first")
        auto_model = first.getModel()
        assert auto_model.isAutoBlackBox()
        assert not auto_model.getParameter("MASK").hasDefaultValue()
        assert not auto_model.getParameter("LABEL").hasDefaultValue()
        for name, indices in (("first", (2, 3, 4)), ("second", (4, 3, 2)),
                              ("third", (3, 4, 2)), ("unconfigured", (2, 3, 4))):
            instance = top.getInstance(name)
            assert instance.getModel() == auto_model
            port = auto_model.getTerm("pins")
            assert port.getWidth() == 3
            assert port.getDirection() == naja.SNLTerm.Direction.Undefined
            for position, index in enumerate(indices):
                actual = instance.getInstTerm(port.getBusTermBit(2 - position)).getNet()
                assert actual == top.getNet("data").getBit(index)
        for name, value in (("first", "5'b11010"), ("second", "5'b11010"),
                            ("third", "5'b00011")):
            assert top.getInstance(name).getInstParameter("MASK").getValue() == value
        assert first.getInstParameter("LABEL").getValue() == "sample"
        assert top.getInstance("second").getInstParameter("LABEL").getValue() == "sample"
        assert top.getInstance("unconfigured").getInstParameter("MASK") is None

        instance = top.getInstance("declared")
        model = instance.getModel()
        assert model.isUserBlackBox()
        assert model.getParameter("MASK").getValue() == "5'b10001"
        assert model.getParameter("OFFSET").getValue() == "-3"
        assert model.getParameter("LABEL").getValue() == "default"
        assert instance.getInstParameter("MASK").getValue() == "5'b00110"
        assert instance.getInstParameter("LABEL").getValue() == "custom"
    elif kind == "v":
        db.loadGateLevelVerilog([source])
        from najaeda import naja
        top = naja.NLUniverse.get().getTopDesign()
        instance = top.getInstance("u0")
        # Exercise sparse bit/terminal records without source metadata, as well
        # as ordered duplicates and typed values constructed directly in Python.
        for obj in (top.getTerm("a").getBusTermBit(1), top.getNet("first").getBit(1),
                    instance.getInstTerm(instance.getModel().getTerm("a").getBusTermBit(1))):
            obj.addAttribute(naja.SNLAttribute("tag", "23"))
            obj.addAttribute(naja.SNLAttribute("tag", 23))
            obj.addAttribute(naja.SNLAttribute("marker"))
    elif kind == "vhd_top_generics":
        db.loadVHDL(source, generics={"WIDTH": "4", "enabled": "true", "mask": 'x"5"'},
                    diagnostics_report_path=None)
    elif kind in ("vhd", "vhd_intent", "vhd_lowered", "vhd_blackbox"):
        db.loadVHDL(source, top="top", diagnostics_report_path=None, keep_ast_link=kind == "vhd_intent",
                    blackbox_unknown_components=kind == "vhd_blackbox")
        if kind == "vhd_blackbox":
            top = universe.getTopDesign()
            first = top.getInstance("first_i")
            second = top.getInstance("second_i")
            model = first.getModel()
            assert model.isAutoBlackBox() and second.getModel() == model
            assert not model.getParameter("Count").hasDefaultValue()
            assert model.getParameter("Offset").getValue() == "3"
            assert first.getInstParameter("Count").getValue() == "2"
            assert second.getInstParameter("Count").getValue() == "5"
            assert second.getInstParameter("Offset").getValue() == "6"
        if kind == "vhd_lowered":
            top = universe.getTopDesign()
            assert top.lowerArithmetic() == 3
            assert top.lowerArithmetic() == 0
        if kind == "vhd_intent":
            catalogue = []
            for library in db.getLibraries():
                for design in library.getSNLDesigns():
                    catalogue.append(naja.intentDescribe(design))
                    for net in design.getNets():
                        catalogue.append(naja.intentDescribe(net))
                    for term in design.getTerms():
                        catalogue.append(naja.intentDescribe(term))
            (Path(output) / "intent.json").write_text(json.dumps(catalogue, sort_keys=True))
    else:
        raise ValueError(kind)
    output = Path(output)
    if kind in ("sv", "vhd"):
        for library in db.getLibraries():
            for design in library.getSNLDesigns():
                for instance in design.getInstances():
                    assert not instance.getModel().isScalarGate()
    dump_state(output / "original", timing=kind in ("sv_timing", "sv_resets", "liberty_timing"), resets=kind == "sv_resets", graphs=kind == "v_graph", cones=kind == "liberty_cones", partial=kind == "liberty_timing")
    if kind == "sv_auto_blackbox":
        verilog = (output / "original" / "design.v").read_text(encoding="utf-8")
        for override in (".MASK(4'b01xz)", ".MASK(2'b01)", ".WIDTH(9)", r'.LABEL("a\"b")'):
            assert override in verilog
    if kind == "v_black_boxes":
        verilog = (output / "original" / "design.v").read_text(encoding="utf-8")
        assert verilog.count(".MASK(5'b11010)") == 2
        assert verilog.count('.LABEL("sample")') == 2
        assert ".MASK(5'b00011)" in verilog
        assert ".MASK(5'b00110)" in verilog
        assert '.LABEL("custom")' in verilog
    universe.destroy()
    if kind in EXTERNAL_CELL_CASES:
        universe = naja.NLUniverse.create()
        db = naja.NLDB.create(universe)
        load_external_cells(db, kind, Path(source).with_name("cells.lib"))
    elif kind in ("liberty_cones", "liberty_timing", "liberty_cp"):
        db = naja.NLDB.create(naja.NLUniverse.create())
        db.loadLibertyPrimitives([source])
    naja.NLDB.loadNajaIF(str(output / "original" / "snapshot"))
    dump_state(output / "reloaded", timing=kind in ("sv_timing", "sv_resets", "liberty_timing"), resets=kind == "sv_resets", graphs=kind == "v_graph", cones=kind == "liberty_cones", partial=kind == "liberty_timing")
    assert allocations  # Retain heap perturbation until both dumps are complete.


def artifacts(directory):
    result = {}
    for path in sorted(directory.rglob("*")):
        if not path.is_file():
            continue
        data = path.read_bytes()
        if path.suffix == ".v":
            lines = data.splitlines(keepends=True)
            # Only the date line in the standard banner is volatile. Keep all
            # other comments, metadata, whitespace and line endings in the check.
            if len(lines) > 1 and lines[0].rstrip(b"\r\n") == b"/" * 80:
                if lines[1].startswith(b"// "):
                    lines[1] = b"// <timestamp>\n"
            data = b"".join(lines)
        result[path.relative_to(directory).as_posix()] = data
    return result


class NajaEDADeterminismTest(unittest.TestCase):
    def assert_artifacts_equal(self, expected, actual):
        self.assertEqual(expected.keys(), actual.keys(), "artifact set changed")
        for name in expected:
            if expected[name] == actual[name]:
                continue
            message = (
                f"{name} differs: SHA-256 "
                f"{hashlib.sha256(expected[name]).hexdigest()} != "
                f"{hashlib.sha256(actual[name]).hexdigest()}")
            if name.endswith((".json", ".txt", ".v", ".dot", ".mf")):
                message += "\n" + "".join(difflib.unified_diff(
                    expected[name].decode().splitlines(keepends=True),
                    actual[name].decode().splitlines(keepends=True),
                    fromfile="expected/" + name, tofile="actual/" + name))[:4000]
            self.fail(message)

    def check_determinism(self, kind, source, files=None):
        runs = int(os.environ.get("NAJA_DETERMINISM_RUNS", "5"))
        self.assertGreaterEqual(runs, 5, "determinism requires at least five fresh processes")
        with tempfile.TemporaryDirectory(dir=os.environ.get("NAJAEDA_TEST_PATH")) as directory:
            directory = Path(directory)
            source_kind = ("sv" if kind in ("sv_timing", "sv_resets", "sv_top", "sv_recursive_top",
                                            "sv_formal", "sv_tristate", "sv_auto_blackbox")
                           else "v" if kind in ("v_graph", "v_black_boxes") else kind)
            source_path = directory / ("source." + source_kind)
            for name, contents in (files or {}).items():
                (directory / name).write_text(contents, encoding="utf-8")
            source_path.write_text(source.replace("__DATA_DIRECTORY__", str(directory)), encoding="utf-8")
            baseline = None
            baseline_intent = None
            for run in range(runs):
                output = directory / str(run)
                output.mkdir()
                environment = os.environ.copy()
                environment["PYTHONHASHSEED"] = str(run)
                result = subprocess.run(
                    [sys.executable, str(Path(__file__).resolve()), "--worker",
                     kind, str(source_path), str(output), str(run)],
                    env=environment, capture_output=True, text=True, timeout=120)
                self.assertEqual(0, result.returncode, result.stdout + result.stderr)
                if kind == "vhd_intent":
                    intent = (output / "intent.json").read_bytes()
                    if baseline_intent is None:
                        baseline_intent = intent
                    else:
                        self.assertEqual(baseline_intent, intent, "retained intent differs across processes")
                original = artifacts(output / "original")
                for name in ("state.json", "design.v", "design.dot", "snapshot/snl.mf",
                             "snapshot/db_implementation.snl", "snapshot/db_interface.snl",
                             "snapshot/db0_interface.snl"):
                    self.assertIn(name, original)
                with self.subTest(language=kind, run=run, phase="snapshot round trip"):
                    self.assert_artifacts_equal(original, artifacts(output / "reloaded"))
                # Reload in a process which has never elaborated this design.
                fresh = subprocess.run(
                    [sys.executable, str(Path(__file__).resolve()), "--load-worker",
                     str(output / "original" / "snapshot"), str(output / "fresh"), kind],
                    env=environment, capture_output=True, text=True, timeout=120)
                self.assertEqual(0, fresh.returncode, fresh.stdout + fresh.stderr)
                with self.subTest(language=kind, run=run, phase="fresh-process reload"):
                    self.assert_artifacts_equal(original, artifacts(output / "fresh"))
                if baseline is None:
                    baseline = original
                else:
                    with self.subTest(language=kind, run=run, phase="fresh process"):
                        self.assert_artifacts_equal(baseline, original)

    def test_word_arithmetic_and_explicit_lowering(self):
        source = """
library ieee; use ieee.std_logic_1164.all; use ieee.numeric_std.all;
entity top is port (p: in signed(2 downto 0); q: in signed(4 downto 0);
                    y: out signed(7 downto 0)); end;
architecture rtl of top is begin
  y <= (p * q) - resize(q + 2, 8);
end;
"""
        for kind in ("vhd", "vhd_lowered"):
            with self.subTest(kind=kind):
                self.check_determinism(kind, source)

    def test_systemverilog_narrow_word_operators(self):
        self.check_determinism("sv", """
module top(input logic [2:0] p, q, output logic [15:0] total,
           output logic [9:0] low_ones, output logic above, below);
  assign total = int'(p) + int'(q);
  assign low_ones = (1 << (1 << q)) - 1;
  assign above = (int'(p) + (1 << q)) > 7;
  assign below = int'(q) <= 3;
endmodule
""")

    def test_systemverilog_runtime_loop_assignment_step(self):
        self.check_determinism("sv", """
module top(input logic [1:0] count, input logic [4:0] data, output logic [4:0] result);
  always_comb begin
    result = data;
    for (int i = 0; i <= count; i = i + 1)
      result[i] = ~data[i];
  end
endmodule
""")

    def test_systemverilog_auto_blackbox_parameters(self):
        self.check_determinism("sv_auto_blackbox", r"""
module top(input a);
  localparam int N = 8;
  missing #(.MASK(4'b01xz), .LABEL(), .WIDTH(N + 1)) first (.A(a));
  missing #(.LABEL("a\"b"), .MASK(2'b01), .FILL('1), .SCALE(2.0)) second (.A(a));
  missing third (.A(a));
endmodule
""")

    def test_systemverilog_auto_blackbox_rejects_ordered_parameter_override(self):
        from najaeda import naja

        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "ordered.sv"
            source.write_text("module top(input a); missing #(2) u (.A(a)); endmodule\n",
                              encoding="utf-8")
            universe = naja.NLUniverse.create()
            try:
                db = naja.NLDB.create(universe)
                with self.assertRaisesRegex(naja.SystemVerilogUnsupportedError,
                                            "Ordered parameter override"):
                    db.loadSystemVerilog([str(source)], blackbox_unknown_modules=True,
                                         diagnostics_report_path=None)
            finally:
                universe.destroy()

    def test_multi_output_constant_propagation(self):
        self.check_determinism("liberty_cp", """
library (binary) {
  cell (low) { pin(Z) { direction : output; function : "0"; } }
  cell (high) { pin(Z) { direction : output; function : "1"; } }
  cell (pair) {
    pin(A) { direction : input; }
    pin(B) { direction : input; }
    pin(S) { direction : output; function : "A ^ B"; }
    pin(C) { direction : output; function : "A * B"; }
  }
}
""")

    def test_word_bitwise_primitives(self):
        self.check_determinism("bitwise", "")

    def test_frontend_word_bitwise_gates(self):
        for width in (1, 4, 33):
            with self.subTest(width=width, language="sv"):
                self.check_determinism("sv", f"""
module top(input [{width-1}:0] a,b,c, input select,
           output [{width-1}:0] y, output flag);
  assign y = select ? ~(a & b & c) : (a ~^ b ~^ c) | c;
  assign flag = (|a) && (&b) || (^c);
endmodule
""")
            with self.subTest(width=width, language="vhd"):
                self.check_determinism("vhd", f"""
entity top is port(a,b,c : in bit_vector(7 to {width+6}); select_value : in bit;
 y : out bit_vector({width+3} downto 4); flag : out bit); end;
architecture rtl of top is begin
 y <= not (a and b and c) when select_value = '1' else (a xnor b xnor c) or c;
 flag <= ((or a) and (and b)) or (xor c);
end;
""")

    def test_logic_cone_mixed_timing(self):
        self.check_determinism("liberty_cones", """
library (mixed_timing) {
  cell (mixed) {
    pin (source) { direction : input; }
    pin (control) {
      direction : input;
      timing () { related_pin : "source"; timing_type : setup_rising; }
    }
    pin (aux) { direction : input; }
    pin (other) {
      direction : output;
      timing () { related_pin : "aux"; timing_type : combinational; }
    }
    pin (stored) {
      direction : output;
      timing () { related_pin : "source"; timing_type : rising_edge; }
    }
    pin (result) {
      direction : output;
      state_function : "held & source";
      timing () { related_pin : "source"; timing_type : combinational_fall; }
      timing () { related_pin : "source"; timing_type : combinational; }
    }
  }
}
""")

    def test_partial_timing_cell(self):
        self.check_determinism("liberty_timing", """
library (timing_cells) {
  cell (mixed) {
    pin (source) { direction : input; }
    pin (control) {
      direction : input;
      timing () { related_pin : "source"; timing_type : setup_rising; }
    }
    pin (result) {
      direction : output;
      state_function : "held & source";
      timing () { related_pin : "source"; timing_type : combinational; }
    }
    pin (stored) {
      direction : output;
      timing () { related_pin : "source"; timing_type : rising_edge; }
    }
  }
}
""")

    def test_liberty_gate_intent(self):
        benchmarks = Path(os.environ.get(
            "LIBERTY_BENCHMARKS_PATH", Path(__file__).resolve().parents[1] / "nl/formats/liberty/benchmarks"))
        source = (benchmarks / "tests/gate_polarity.lib").read_text()
        self.check_determinism("liberty_gates", source)

    def test_liberty_systemverilog(self):
        from test_najaeda_hdl_primitives import LIBERTY, SV
        self.check_determinism("sv_liberty", SV, {"cells.lib": LIBERTY})

    def test_systemverilog_primitive_parameters(self):
        from test_najaeda_hdl_primitives import LIBERTY, SV_PRIMITIVE_PARAMETERS
        self.check_determinism("sv_primitive_parameters", SV_PRIMITIVE_PARAMETERS, {"cells.lib": LIBERTY})

    def test_liberty_vhdl(self):
        from test_najaeda_hdl_primitives import LIBERTY, VHDL_COMPONENT
        self.check_determinism("vhd_liberty", VHDL_COMPONENT, {"cells.lib": LIBERTY})

    def test_vhdl_top_generics(self):
        self.check_determinism("vhd_top_generics", """
entity top is
  generic(width : positive; enabled : boolean := false; mask : bit_vector(width-1 downto 0));
  port(a : in bit_vector(width-1 downto 0); y : out bit_vector(width-1 downto 0));
end;
architecture rtl of top is begin
  active: if enabled generate y <= a xor mask;
  else generate y <= a; end generate;
end;
""")

    def test_vhdl_blackbox_components(self):
        self.check_determinism("vhd_blackbox", """
entity top is port(a : in bit; y : out bit_vector(0 to 1)); end;
architecture rtl of top is
  component Cell is
    generic (Count : positive; Offset : natural := Count + 1; Flag : boolean := false);
    port (I : in bit; J : in bit := '1'; O : out bit);
  end component;
begin
  first_i: cell generic map(2) port map(a, open, y(0));
  second_i: cell generic map(Count => 5, Flag => true) port map(I => a, O => y(1));
end;
""")

    def test_vhdl_primitive_generics(self):
        from test_najaeda_hdl_primitives import LIBERTY, VHDL_PRIMITIVE_GENERICS
        self.check_determinism("vhd_primitive_generics", VHDL_PRIMITIVE_GENERICS, {"cells.lib": LIBERTY})

    def test_canonical_db0_families(self):
        binary = os.environ.get("NAJA_DB0_AUDIT_BINARY")
        self.assertTrue(binary, "Set NAJA_DB0_AUDIT_BINARY to the snlCapnPTests executable")
        runs = int(os.environ.get("NAJA_DETERMINISM_RUNS", "5"))
        self.assertGreaterEqual(runs, 5)
        with tempfile.TemporaryDirectory(dir=os.environ.get("NAJAEDA_TEST_PATH")) as scratch:
            baseline = None
            for run in range(runs):
                output = Path(scratch) / str(run)
                environment = os.environ.copy()
                environment.pop("NAJA_DB0_AUDIT_INPUT", None)
                environment.pop("XML_OUTPUT_FILE", None)
                environment.pop("GTEST_OUTPUT", None)
                environment.update(NAJA_DB0_AUDIT_OUTPUT=str(output), NAJA_DB0_AUDIT_RUN=str(run))
                command = [binary, "--gtest_filter=SNLCapnPPrimitiveIdentityTest.AllFamiliesArtifacts"]
                result = subprocess.run(command, env=environment, capture_output=True, text=True, timeout=120)
                self.assertEqual(0, result.returncode, result.stdout + result.stderr)
                original = artifacts(output / "original")
                self.assertIn("state.txt", original)
                # The input-only verification family participates in live-ID,
                # connectivity, dump and fresh-process snapshot comparisons.
                self.assertIn(b"naja_formal_property__w5", original["state.txt"])
                self.assertIn(b"formal_property 2 2", original["state.txt"])
                self.assertIn(b"FPB1", original["state.txt"])
                self.assertIn("design.dot", original)
                self.assertIn("design.v", original)
                self.assertIn("snapshot/db0_interface.snl", original)
                self.assert_artifacts_equal(original, artifacts(output / "reloaded"))
                environment.update(NAJA_DB0_AUDIT_INPUT=str(output / "original" / "snapshot"),
                                   NAJA_DB0_AUDIT_OUTPUT=str(output / "fresh"))
                result = subprocess.run(command, env=environment, capture_output=True, text=True, timeout=120)
                self.assertEqual(0, result.returncode, result.stdout + result.stderr)
                self.assert_artifacts_equal(original, artifacts(output / "fresh"))
                if baseline is None:
                    baseline = original
                else:
                    self.assert_artifacts_equal(baseline, original)

    def test_systemverilog_inferred_combinational_latches(self):
        self.check_determinism("sv", """
module top(input logic a, valid, input logic [1:0] select,
           output logic y, output logic [5:3] bits);
  typedef enum logic {LOW, HIGH} kind_t;
  kind_t decoded;
  logic temporary;
  always_comb begin
    if (valid) begin
      case (select)
        0: decoded = a ? HIGH : LOW;
        1: decoded = a ? LOW : HIGH;
        default: ;
      endcase
    end
    bits[3] = a;
    if (valid) bits[5:4] = {a, ~a};
    y = decoded;
    if (!valid) begin
      temporary = ~a;
      y = temporary ^ decoded;
    end
  end
endmodule
""")

    def test_systemverilog_disjoint_combinational_writes(self):
        self.check_determinism("sv", """
module top(
  input logic a, b,
  input logic [1:0] index,
  input logic [1:0][0:2] seed,
  output logic y,
  output logic [1:0][0:2] result
);
  logic [0:3] v;
  assign v[3] = a;
  for (genvar i = 0; i < 3; ++i) begin : stage
    always_comb v[i] = v[i+1] ^ b;
  end
  assign y = v[0];
  for (genvar j = 0; j < 2; ++j) begin : element
    always_comb begin
      result[j] = seed[j];
      result[j][index] = y;
    end
  end
endmodule
""")

    def test_systemverilog_formal_function_bindings(self):
        self.check_determinism("sv_formal", """
module top(input bit clk, sample_clk, data, mask, enable);
  global clocking system_event @(posedge clk); endclocking
  clocking sample_event @(negedge sample_clk); endclocking
  function automatic bit gate(bit x);
    return x & enable;
  endfunction
  function automatic bit predicate(bit x);
    bit masked = x ^ mask;
    return gate(masked);
  endfunction
  check: assert property (@(sample_event) predicate(data) && $past_gclk(data));
endmodule
""")

    def test_systemverilog_static_loop_with_two_controls(self):
        self.check_determinism("sv", """
module top(input logic [3:0] data, output logic [1:0] result);
  always_comb
    for (int i = 0, j = 3; i < 2; ++i, j -= 2)
      result[i] = data[j] ^ data[j - 1];
endmodule
""")

    def test_systemverilog_guarded_clock_events(self):
        self.check_determinism("sv", """
module top(input logic clk, enable, input logic [1:0] data,
           output logic [1:0] rising, falling);
  always_ff @(posedge clk iff enable) rising <= data;
  always_ff @(negedge clk iff !enable) falling <= data;
endmodule
""")

    def test_systemverilog_exhaustive_case_empty_default(self):
        self.check_determinism("sv", """
module top(input bit [1:0] select, input logic [2:0] data, output logic [2:0] y);
  always_comb
    case (select)
      2'b00, 2'b10: y = data;
      2'b01: y = ~data;
      2'b11: y = {data[1:0], data[2]};
      default: ;
    endcase
endmodule
""")

    def test_systemverilog_inferred_latches_with_pure_calls(self):
        self.check_determinism("sv", """
module top(input logic en, input logic [2:0] a, output logic [2:0] y);
  logic [2:0] held;
  function automatic logic [2:0] invert(input logic [2:0] x);
    logic [2:0] value;
    for (int k = 0; k < 3; k++) value[k] = ~x[k];
    return value;
  endfunction
  function automatic logic [2:0] adjust(input logic [2:0] x);
    return invert(x) ^ 3'b101;
  endfunction
  function automatic logic [2:0] read_held();
    logic [2:0] value;
    value = held;
    return adjust(value);
  endfunction
  always_comb begin
    if (en) held = adjust(a);
    y = read_held();
    if (en && a[0]) held = a;
  end
endmodule
""")

    def test_systemverilog_dynamic_latch_writes(self):
        self.check_determinism("sv", """
module top(input logic clk, en, input logic [1:0] index, data,
           output wire [3:0] words_out, output logic [3:0] y, output wire clock_out,
           output wire [23:0] matrix_out);
  logic [1:0] words [1:0];
  typedef struct packed { logic flag; logic [4:0] value; } entry_t;
  entry_t [1:0][1:0] matrix;
  localparam logic [79:0] MODE = 80'h10000000000000000005;
  logic [1:0] branch_value, complete_value;
  logic held, gate_enable;
  function automatic int unsigned span(input int unsigned n);
    automatic int unsigned size = n;
    return size > 1 ? unsigned'($clog2(size)) : 1;
  endfunction
  function automatic logic classify(input logic [1:0] mode);
    case (mode) inside
      [1:2]: classify = 1;
      default: classify = 0;
    endcase
  endfunction
  always @(clk or en) if (!clk) gate_enable <= en;
  assign clock_out = clk & gate_enable;
  always_comb begin
    automatic logic [1:0] temporary = $unsigned(data);
    logic unused;
    temporary++;
    unused = en;
    case (MODE)
      0: ;
      MODE: complete_value = data;
      default: ;
    endcase
    if (en) begin words[index[span(4)-1:0]] = temporary; held = data[0]; end
    if (en) begin
      matrix = '0;
      matrix[index[0]][index[1]].value[index +: 2] = temporary;
    end
    if (data[0]) begin branch_value[0] = held; branch_value[1] = branch_value[0]; end
    else begin branch_value[1] = ~held; branch_value[0] = branch_value[1]; end
    y = 4'b1010;
    if (data[1]) y[index] = held;
    y ^= {classify(index), branch_value, 1'b1} ^ {complete_value, complete_value};
  end
  assign words_out = {words[1], words[0]};
  assign matrix_out = matrix;
endmodule
""")

    def test_systemverilog_vector_bit_clocks(self):
        self.check_determinism("sv", """
module top(input logic [3:1] clocks, input logic d, reset,
           output logic rising, falling);
  always @(posedge clocks[2]) rising <= d;
  always_ff @(negedge clocks[3] or posedge reset)
    if (reset) falling <= 1'b0;
    else falling <= d;
endmodule
""")

    def test_systemverilog_packed_member_clock(self):
        self.check_determinism("sv", """
module top(input logic tick, data_in, reset_n, output logic data_out);
  struct packed { logic data; logic sample; } signals;
  assign signals = {data_in, tick};
  always_ff @(posedge signals.sample or negedge reset_n) begin
    if (!reset_n) data_out <= 1'b0;
    else data_out <= signals.data;
  end
endmodule
""")

    def test_systemverilog_initializers_async_blocking(self):
        self.check_determinism("sv", """
module top(input logic clk, rst, a, b, output logic y, held,
           output wire [2:0] constants, output wire select_value);
  logic [2:0] fixed_value = 3'b10x;
  logic selected = 1;
  logic temporary;
  assign constants = fixed_value;
  assign select_value = selected;
  always_comb if (a) selected = b; else selected = ~b;
  always @(posedge clk or posedge rst) begin
    if (rst) y <= 0;
    else begin
      temporary = a ^ b;
      y <= temporary;
      if (a) held = temporary;
    end
  end
endmodule
""")

    def test_systemverilog_formal_properties(self):
        self.check_determinism("sv_formal", """
`define CHECK(n,p) n: assert property (@(posedge clk) p) else $error("report");
module leaf(input logic clk, reset, a, b);
  localparam integer LIMIT = 3;
  property response; @(posedge clk) disable iff (reset !== 1'b0) a |=> ##[1:LIMIT] b; endproperty
  check_response: assert property (response);
  environment: assume property (@(negedge clk) !a || b);
  reached: cover property (@(posedge clk) a && b);
  `CHECK(check_macro, a |-> b)
endmodule
module top(input logic clk, reset, input logic [3:0] data);
  for (genvar g = 0; g < 2; g++) begin: lanes
    leaf u(clk, reset, data[g], data[g+2]);
    check_bit: assert property (@(posedge clk) data[g] |-> data[g+2]);
  end
endmodule
""")

    def test_systemverilog_appended_term_order(self):
        shapes = ["", "[4:2]", "[-2:1]", "[3:-1]"]
        ports = [f"{direction} wire {shapes[i % len(shapes)]} {prefix}{i}"
                 for direction, prefix in [("input", "a"), ("output", "y")]
                 for i in range(24)]
        port_list = ", ".join(ports)
        assignments = "\n".join(f"assign y{i} = ~a{i};" for i in range(24))
        connections = ", ".join(f".{prefix}{i}({prefix}{i})"
                                for prefix in ("a", "y") for i in range(24))
        self.check_determinism("sv", f"""
module leaf({port_list});
  {assignments}
endmodule
module top({port_list});
  leaf u({connections});
endmodule
""")

    def test_systemverilog_clock_gate_context(self):
        self.check_determinism("sv", """
module phase_cell(input source, request, test, output result);
  reg held;
  always_latch if (!source) held <= request | test;
  assign result = source & held;
endmodule
module top(input clk, data, en, test, value, output reg q, output data_result);
  wire gated;
  phase_cell clock_use(clk, en, test, gated);
  phase_cell data_use(data, en, test, data_result);
  always @(posedge gated) q <= value;
endmodule
""")

    def test_systemverilog_clock_gate_preserves_wrapper(self):
        self.check_determinism("sv", """
module phase_cell(input source, request, output result);
  reg held;
  always_latch if (!source) held <= request;
  assign result = source & held;
endmodule
module top(input clk, en, value, output reg q);
  wire gated;
  phase_cell control(clk, en, gated);
  always @(posedge gated) q <= value;
endmodule
""")

    def test_vhdl_clock_gate_context(self):
        self.check_determinism("vhd_intent", """
library ieee; use ieee.std_logic_1164.all;
entity phase_cell is port(source, request, test : in std_logic; result : out std_logic); end;
architecture rtl of phase_cell is signal held : std_logic; begin
  process(source, request, test) begin
    if source = '0' then held <= request or test; end if;
  end process;
  result <= source and held;
end;
library ieee; use ieee.std_logic_1164.all;
entity storage_cell is port(clk, d : in std_logic; q : out std_logic); end;
architecture rtl of storage_cell is begin
  process(clk) begin if rising_edge(clk) then q <= d; end if; end process;
end;
library ieee; use ieee.std_logic_1164.all;
entity top is port(clk, data, en, test, value : in std_logic; q, data_result : out std_logic); end;
architecture rtl of top is signal gated : std_logic; begin
  clock_use: entity work.phase_cell port map(clk, en, test, gated);
  data_use: entity work.phase_cell port map(data, en, test, data_result);
  storage_use: entity work.storage_cell port map(gated, value, q);
end;
""")

    def test_vhdl_subprogram_declarations(self):
        self.check_determinism("vhd", """
package helpers is
  function transform(value : bit_vector(2 downto 0)) return bit_vector;
end;
package body helpers is
  type table_t is array (4 to 5) of bit_vector(2 downto 0);
  function transform(value : bit_vector(2 downto 0)) return bit_vector is
    constant masks : table_t := ("101", "010");
    type result_t is record
      bits : bit_vector(2 downto 0);
    end record;
    variable result : result_t;
    alias bits is result.bits;
  begin
    bits := value xor masks(4);
    return bits and masks(5);
  end;
end;
use work.helpers.all;
entity top is port(a : in bit_vector(2 downto 0); y : out bit_vector(2 downto 0)); end;
architecture rtl of top is begin y <= transform(a); end;
""")

    def test_systemverilog(self):
        self.check_determinism("sv", SYSTEMVERILOG)

    def test_systemverilog_function_loop_transfers(self):
        self.check_determinism("sv", """
module top(input logic [4:0] x, output logic [2:0] y);
  function automatic logic [2:0] choose(input logic [4:0] v);
    logic [2:0] n;
    n = 0;
    for (int i = 0; i < 4 && n < 2; ++i) begin
      if (!v[i]) continue;
      if (v[i+1]) return n;
      if (v[4]) break;
      n = n + 1;
    end
    return n + 2;
  endfunction
  assign y = choose(x);
endmodule
""")

    def test_systemverilog_function_runtime_loop_bound(self):
        self.check_determinism("sv", """
module top(input logic [3:0] a, input logic [1:0] count, output logic [3:0] y);
  function automatic logic [3:0] adjust(input logic [3:0] data, input logic [1:0] limit);
    logic [3:0] value;
    value = data;
    for (int unsigned i = 0; i < limit; ++i)
      value = value ^ (4'b0001 << i);
    return value;
  endfunction
  always_comb y = adjust(a, count);
endmodule
""")

    def test_systemverilog_always_comb_runtime_loop_bound(self):
        self.check_determinism("sv", """
module top(input logic [6:0] data, input logic [1:0] count, offset,
           output logic [3:0] y);
  always_comb begin
    y = 4'b0101;
    for (int i = 0; i <= count; ++i)
      y[i] = data[offset + i];
  end
endmodule
""")

    def test_systemverilog_empty_task_calls(self):
        self.check_determinism("sv", """
module top(input logic clock, select, input logic [2:0] data, output logic [2:0] saved);
  task automatic idle();
    begin end
  endtask
  always_ff @(posedge clock) begin
    if (select) idle();
    saved <= data;
  end
endmodule
""")

    def test_systemverilog_zero_iteration_sequential_loops(self):
        self.check_determinism("sv", """
module top(input logic clk, reset, data, output logic sampled, output wire flag);
  logic bits [-2:2];
  integer index;
  always @(posedge clk or posedge reset)
    if (reset) for (index = 1; index < 0; index++) bits[index] <= 0;
    else for (index = 1; index < 0; index++) bits[index] <= data;
  assign flag = bits[-1];
  always_ff @(posedge clk) sampled <= data;
endmodule
""")

    def test_systemverilog_multi_initial_registers(self):
        self.check_determinism("sv", """
module top(input logic clk, input logic [4:0] d,
           output logic [4:0] q, r, output logic flag);
  initial begin
    q = 5'(19);
    begin r[4:2] = 3'b101; r[1:0] = '0; end
    flag = 1'b1;
  end
  always_ff @(posedge clk) begin q <= d; r <= q; flag <= ^r; end
endmodule
""")

    def test_systemverilog_random_initialization(self):
        self.check_determinism("sv", """
module top(input logic clk, input logic [1:0] addr, input logic [5:0] data,
           output logic [5:0] q, r);
  logic [5:0] words [0:3];
  initial begin
    q = $urandom;
    q[2:0] = 3'b101;
    for (int i = 0; i < 4; i++) words[i] = $random();
  end
  always @(posedge clk) begin
    q <= data;
    words[addr] <= q;
  end
  assign r = words[addr];
endmodule
""")

    def test_systemverilog_initial_arrays_and_dynamic_slices(self):
        self.check_determinism("sv", """
module top(input logic clk, reset, we, input logic [1:0] addr,
           input logic [3:0] offset, input logic [7:0] data,
           output logic [7:0] q, r, s);
  logic [7:0] rom [0:3], a [0:3], b [0:3], c [0:3];
  logic [7:0] count;
  initial begin
    rom[0]=8'h35; rom[2]=8'h97;
    count=8'h36;
    c[0]=8'h03; c[1]=8'h91; c[2]=8'h57; c[3]=8'hc2;
    for(int i=0;i<4;i++) begin a[i]=0; b[i]=8'h12; end
  end
  for(genvar k=0;k<4;k++) begin
    always_ff @(posedge clk) if(we) a[k]<=data+k;
  end
  always_ff @(posedge clk or posedge reset) begin
    if(reset) for(int i=0;i<4;i++) b[i]<=0;
    else if(we) begin
      b[addr][offset+:3]<=data[2:0];
      b[addr][offset+1-:3]<=data[5:3];
    end
  end
  always_ff @(posedge clk) if(we) begin count<=count+1; c[addr]<=data; end
  assign q=rom[addr]^c[addr]; assign r=a[addr]^count; assign s=b[addr];
endmodule
""")

    def test_systemverilog_readmem_and_procedural_policies(self):
        self.check_determinism("sv", """
module top(input clk, reset, choose, we, input [1:0] address,
           input [4:0] data, output logic [4:0] result, stored, selected);
  logic [4:0] table_data [0:3];
  localparam string IMAGE="__DATA_DIRECTORY__/image.mem";
  initial begin
    if (IMAGE != "") begin
      $display("loading image");
      $readmemh(IMAGE, table_data);
    end else $fatal(1,"unreachable");
    if (0) $readmemh("missing-image.mem", table_data);
  end
  always @(posedge clk) if (we) table_data[address] <= data;
  function automatic [4:0] adjust(input [4:0] value);
    reg [4:0] local_value;
    local_value = value ^ 5'd13;
    casex (local_value)
      5'b1????: adjust = 5'd7;
      5'b0????: adjust = local_value;
    endcase
  endfunction
  always @(posedge clk) begin
    #1 result <= choose ? table_data[address] : adjust(data);
    stored <= #1 result;
  end
  always @(*) begin
    selected = data;
    if (choose) selected <= ~data;
  end
  always @(*) begin
    logic [4:0] temporary;
    temporary[1:0] = data[1:0]; temporary[4:2] = data[4:2];
  end
  always @(*) begin
    logic [4:0] temporary;
    temporary = ~data;
  end
endmodule
""", {"image.mem": "// sparse four-state table\n@1 05 @3 xz\n"})

    def test_systemverilog_output_function_selector_widths(self):
        self.check_determinism("sv", """
module top(input [2:0] a, output logic [3:0] y, z,
           output logic [-1:2] signed_y, wide_y, unsigned_y);
  wire signed [1:0] small_index = a[1:0];
  wire signed [32:0] wide_index = $signed(a[1:0]);
  wire [32:0] unsigned_index = {33{a[0]}};
  function automatic void copy(input logic value, output logic result);
    result = value;
  endfunction
  always_comb begin
    y = '0; z = '0; signed_y = '0; wide_y = '0; unsigned_y = '0;
    copy(a[1], y[a[0]]);
    copy(~a[1], z[a[0]]);
    copy(a[2], signed_y[small_index]);
    copy(a[2], wide_y[wide_index]);
    copy(a[2], unsigned_y[unsigned_index]);
  end
endmodule
""")

    def test_systemverilog_read_only_memories(self):
        self.check_determinism("sv", """
module top(input logic clk, enable, input logic signed [4:0] address,
           output logic [5:0] loaded, uninitialized);
  logic [5:0] image [4:0];
  logic [5:0] empty [5];
  localparam string IMAGE = "__DATA_DIRECTORY__/image.mem";
  initial if (IMAGE != "") $readmemh(IMAGE, image);
  always_ff @(posedge clk) if (enable) loaded <= image[address];
  assign uninitialized = empty[address];
endmodule
""", {"image.mem": "@0 26 @2 x4 @4 1z\n"})

    def test_systemverilog_initialized_reset_arrays(self):
        self.check_determinism("sv", """
module top(input clk, reset, we, input [1:0] address, input [4:0] data,
           output [4:0] asynchronous, synchronous, regular);
  reg [4:0] first [0:3], second [3:0], ordinary [0:3];
  initial $readmemh("__DATA_DIRECTORY__/image.mem", first);
  initial begin second[0]=5'b1zx01; second[2]=5'd9; end
  always @(posedge clk or negedge reset)
    if (!reset) for(integer k=0;k<4;k++) first[k]<=5'h12;
    else if(we) first[address]<=data;
  always @(posedge clk)
    if (reset) for(integer k=0;k<4;k++) second[k]<=5'h07;
    else if(we) second[address]<=data;
  always @(posedge clk) if(we) ordinary[address]<=data;
  assign regular=ordinary[address];
  assign asynchronous=first[address];
  assign synchronous=second[address];
endmodule
""", {"image.mem": "@1 05 @3 1x\n"})

    def test_systemverilog_signed_memory_read_sizing(self):
        self.check_determinism("sv", """
module leaf(input signed [4:0] a, output [7:0] q); assign q=a; endmodule
module top(input logic clk,we,input logic [1:0] addr,input logic [4:0] d,
           output [39:0] q);
  logic signed [4:0] words [0:3];
  initial for(int i=0;i<4;i++) words[i]=5'b11111;
  always_ff @(posedge clk) if(we) words[addr]<=d;
  wire [7:0] direct=words[addr], unsigned_word=$unsigned(words[addr]);
  wire [7:0] selected=words[addr][4:0], narrowed=$signed(3'(words[addr]));
  wire [7:0] port_word;
  leaf u(words[addr],port_word);
  assign q={direct,unsigned_word,selected,narrowed,port_word};
endmodule
""")

    def test_systemverilog_generate_memories(self):
        self.check_determinism("sv", """
module top(input logic clk, we, input logic [1:0] addr,
           input logic [4:0] din [4], output logic [4:0] dout [4]);
  for (genvar i = 0; i < 2; i++) begin : outer_bank
    for (genvar j = 0; j < 2; j++) begin : inner_bank
      logic [4:0] mem [4];
      always_ff @(posedge clk) if (we) mem[addr] <= din[2*i+j];
      assign dout[2*i+j] = mem[addr];
    end
  end
endmodule
""")

    def test_systemverilog_constant_write_bounds_and_port_resize(self):
        self.check_determinism("sv", """
module leaf(input signed [1:0] a, output signed [1:0] y);
  assign y = a;
endmodule
module top(input clk, reset, input [4:0] a, output [3:0] y,
           output reg [3:0] q, output reg [3:0] c);
  logic [3:0] temporary;
  leaf u(a[1:0], y);
  always_ff @(posedge clk) begin
    if (reset) q <= 0;
    else begin q <= 0; q[5:1] <= a; q[8] <= 1; end
  end
  always_comb begin
    temporary = 0; temporary[5:1] = a; temporary[-2] = 1;
    c = temporary;
  end
endmodule
""")

    def test_systemverilog_output_indexed_port_slices(self):
        self.check_determinism("sv", """
module source(input [5:0] a, output [5:0] y);
  assign y = a;
endmodule
module top(input [11:0] a, output wire [3:0][2:0] y,
           output wire [0:3][2:0] z);
  source low(a[5:0], y[0 +: 2]);
  source high(a[11:6], y[3 -: 2]);
  source first(a[5:0], z[2 +: 2]);
  source second(a[11:6], z[1 -: 2]);
endmodule
""")

    def test_systemverilog_inlined_loop_counters(self):
        self.check_determinism("sv", """
module leaf(input logic [11:0] a, input logic [1:0] mode,
            output logic [11:0] y);
  function automatic logic [11:0] f(input logic [11:0] data, input logic [1:0] sel);
    logic [11:0] result;
    case(sel)
      0: for(int index=0;index<3;index++) result[index*4+:4]=data[3:0];
      1: for(int index=0;index<2;index++) result[index*6+:6]=data[5:0];
      default: result=data;
    endcase
    return result;
  endfunction
  assign y=f(a,mode);
endmodule
module top(input logic [11:0] a, input logic [1:0] mode,
           output logic [11:0] y,z);
  leaf u(a,mode,y); leaf v(a,mode,z);
endmodule
""")

    def test_systemverilog_repeated_mux_selections(self):
        self.check_determinism("sv", """
module leaf(input logic [2:0] a,b, input logic s,t,u,
            output logic [2:0] y,z,shared,dual);
  always_comb begin
    y=a; if(s)y=b; if(t)y=b; if(u)y=b;
  end
  assign shared=s ? a : b;
  assign z=t ? a : shared;
  assign dual=u ? (t ? a : b) : b;
endmodule
module top(input logic [2:0] a,b, input logic s,t,u,
           output logic [2:0] y0,y1,z0,z1,q0,q1,r0,r1);
  leaf x(a,b,s,t,u,y0,z0,q0,r0);
  leaf y(a,b,s,t,u,y1,z1,q1,r1);
endmodule
""")

    def test_systemverilog_pending_mux_selections(self):
        self.check_determinism("sv", """
module top(input logic clk, s,t,u, input logic [4:0] a,b,
           output logic [4:0] y,z,q,readback);
  always_comb begin
    if(s) y=b; else if(t) y=b; else if(u) y=b; else y=a;
    if(s) begin if(t) z=b; else z=a; end else z=a;
    readback=y ^ z;
  end
  always_ff @(posedge clk) begin
    if(s) q=b; else if(t) q=b; else if(u) q=b; else q=a;
  end
endmodule
""")

    def test_systemverilog_case_replay_packed_accumulator(self):
        self.check_determinism("sv", """
module leaf(input logic [11:0] a, output logic [6:0] y,z,p,n);
  always_comb begin
    logic signed [9:3] first;
    logic [3:9] second;
    logic [6:0] partial, nested;
    first=$signed(a[2:0]); second=a[6:0]; partial=a[6:0]; nested=a[6:0];
    case(1'b1)
      a[11]: begin first=$signed(a[5:3]); second={a[0],a[4:3],a[3],a[2],a[1],a[0]}; end
      a[10]: begin first=$signed(a[5:3]); second={a[0],a[4:3],a[3],a[2],a[1],a[0]}; end
      a[9]: begin first=$signed(a[5:3]); second=first; end
      default: begin first=$signed(a[2:0]); second=a[6:0]; end
    endcase
    y=first; z=second ^ first;
    case(1'b1)
      a[11]: partial[2:0]=first[5:3];
      a[10]: partial[2:0]=first[5:3];
      default: partial[6:3]=a[3:0];
    endcase
    case(1'b1)
      a[11]: nested=a[6:0];
      a[10]: nested=a[6:0];
      default: case(1'b1)
        a[9]: nested=a[5:0];
        a[8]: nested=a[5:0];
        default: nested=a[6:0];
      endcase
    endcase
    p=partial; n=nested;
  end
endmodule
module top(input logic [11:0] a, output logic [27:0] y,z);
  leaf x(a,y[6:0],y[13:7],y[20:14],y[27:21]);
  leaf w(a,z[6:0],z[13:7],z[20:14],z[27:21]);
endmodule
""")

    def test_systemverilog_case_replay_packed_fallbacks(self):
        self.check_determinism("sv", """
module top(input logic clk, input logic [7:0] a,
           output logic [3:0] y, q);
  always_comb begin
    logic [3:0] value;
    value=a[3:0];
    for(int k=0;k<2;k++) begin
      case(1'b1)
        a[7]: value=a[4:1];
        a[6]: value=a[4:1];
        default: value=value ^ 4'(k);
      endcase
    end
    y=value;
  end
  always_ff @(posedge clk) begin
    logic [3:0] value;
    value=a[3:0];
    case(1'b1)
      a[7]: value=a[4:1];
      a[6]: value=a[4:1];
      default: value=a[3:0];
    endcase
    q<=value;
  end
endmodule
""")

    def test_systemverilog_case_replay_scalar_accumulator(self):
        self.check_determinism("sv", """
module leaf(input logic clk, input logic [7:0] a,
            output logic [7:0] y, output logic q);
  always_comb begin
    logic first, second, selector, item, equal_guards;
    logic [1:0] partial;
    first=a[0]; second=a[1]; selector=a[2]; item=a[3];
    equal_guards=a[0]; partial=a[1:0];
    case (selector)
      item: begin first=a[4]; second=first; selector=~selector; item=~item; end
      a[5]: begin first=a[4]; second=first ^ second; end
      a[6]: begin first=a[4]; second=first; end
      default: begin first=a[0]; second=a[1]; end
    endcase
    y[0]=first; y[1]=second; y[2]=selector; y[3]=item;
    case (1'b1)
      a[7]: equal_guards=a[1];
      a[7]: equal_guards=a[1];
      default: equal_guards=a[0];
    endcase
    y[4]=equal_guards;
    case (1'b1)
      a[7]: second=a[0];
      a[6]: second=a[0];
      default: case (1'b1)
        a[5]: second=a[1];
        a[4]: second=a[1];
        default: second=a[0];
      endcase
    endcase
    y[5]=second;
    case (1'b1)
      a[7]: partial[0]=first;
      a[6]: partial[0]=first;
      a[5]: partial[0]=second;
      default: partial[1]=a[2];
    endcase
    y[7:6]=partial;
  end
  always_ff @(posedge clk) begin
    logic scratch;
    scratch=a[0];
    case (1'b1)
      a[7]: scratch=a[1];
      a[6]: scratch=a[1];
      default: scratch=a[0];
    endcase
    q<=scratch;
  end
endmodule
module top(input logic clk, input logic [7:0] a,
           output logic [7:0] y,z, output logic q,r);
  leaf first(clk,a,y,q); leaf second(clk,a,z,r);
endmodule
""")

    def test_systemverilog_pending_mux_identical_bits(self):
        self.check_determinism("sv", """
module top(input logic clk,s,t,u, input logic [0:4] a,b,
           output logic [0:4] y,z,q,copied,changed);
  always_comb begin
    if(s) y={a[0],b[1:2],a[3],b[4]};
    else if(t) y={a[0],b[1:2],a[3],b[4]};
    else if(u) y={a[0],b[1:2],a[3],b[4]}; else y=a;
    if(s) begin
      if(t) z={a[0],b[1:2],a[3],b[4]}; else z=a;
    end else z=a;
    copied=y;
    changed=y;
    if(t) changed[1:2]={b[2],b[1]};
  end
  always_ff @(posedge clk) begin
    if(s) q={a[0],b[1:2],a[3],b[4]};
    else if(t) q={a[0],b[1:2],a[3],b[4]}; else q=a;
  end
endmodule
""")

    def test_systemverilog_overwritten_mux_results(self):
        self.check_determinism("sv", """
module leaf(input logic [3:0] a,b, input logic s,
            output logic [3:0] y,z);
  always_comb begin
    y=s?a:b;
    y=a;
    z=s?b:a;
  end
endmodule
module top(input logic [3:0] a,b, input logic s,
           output logic [3:0] y0,y1,z0,z1);
  leaf x(a,b,s,y0,z0);
  leaf y(a,b,s,y1,z1);
endmodule
""")

    def test_systemverilog_compact_case_and_concat_replay(self):
        self.check_determinism("sv", """
module top(input logic [7:0] a, output logic [1:0] hi,
           output logic [3:0] lo, output logic [5:0] choice,
           output wire [7:0] first, second);
  always_comb begin
    {hi,lo} = a[5:0];
    if(a[7]) {hi,lo} = a[5:0] >> 1;
    else if(a[6]) {hi,lo} = a[5:0] << 1;
    case(a[7:6])
      0: choice=a[5:0]; 1: choice=a[5:0]; 2: choice=a[5:0];
      default: choice=0;
    endcase
  end
  assign first=a[7] ? 8'd2 : 8'd1;
  assign second=a[7] ? 8'd2 : 8'd1;
endmodule
""")

    def test_systemverilog_shared_power_and_table_expressions(self):
        self.check_determinism("sv", """
module leaf(input logic [31:0] exponent, input logic [1:0] index,
            output logic [31:0] first, duplicate, adjusted,
            output logic [7:0] left, right);
  function automatic logic [7:0] lookup(input logic [1:0] i);
    localparam logic [0:3][7:0] words = {8'd3, 8'd5, 8'd9, 8'd13};
    return words[i];
  endfunction
  assign first = 32'd2 ** exponent;
  assign duplicate = 32'd2 ** exponent;
  assign adjusted = 32'd2 ** (exponent + 32'd1);
  assign left = lookup(index);
  assign right = lookup(index);
endmodule
module top(input logic [31:0] exponent, input logic [1:0] index,
           output logic [31:0] first, duplicate, adjusted,
           output logic [7:0] left, right,
           output logic [31:0] second, third, fourth,
           output logic [7:0] a, b);
  leaf x(exponent, index, first, duplicate, adjusted, left, right);
  leaf y(exponent, index, second, third, fourth, a, b);
endmodule
""")

    def test_systemverilog_function_input_copy_returns(self):
        from test_najaeda_function_replay import SYSTEMVERILOG as function_source
        self.check_determinism("sv", function_source)

    def test_systemverilog_function_case_returns(self):
        from test_najaeda_function_replay import wide_case_fixture
        source, _ = wide_case_fixture()
        self.check_determinism("sv", source)

    def test_systemverilog_scoped_tables_and_copyouts(self):
        self.check_determinism("sv", """
module top(input logic [4:0] a, output logic [3:0] y,
           output logic [2:0] partial, output logic signed [4:0] quotient);
  function automatic logic [3:0] lookup(input logic [4:0] value);
    case (value[4])
      0: begin
        logic [2:0] words [0:2];
        words = '{3'd2, 3'd5, 3'd7};
        return words[value[2:0] % 3];
      end
      default: begin
        logic [3:0] words [4:0];
        words = '{4'd1, 4'd6, 4'd9, 4'd11, 4'd14};
        return words[value[2:0] % 5];
      end
    endcase
  endfunction
  function automatic void copy(input logic [2:0] v,
                               output logic [3:0] first, second);
    first = v;
    second = first + 1;
  endfunction
  function automatic logic [2:0] update(input logic [4:0] v);
    update[v[1:0]] = v[2];
  endfunction
  always_comb begin
    automatic logic [3:0] left, right;
    copy(a, left, right);
    y = lookup(a) ^ left ^ right;
  end
  assign partial = update(a);
  assign quotient = $signed(a) / 2;
endmodule
""")

    def test_systemverilog_fixed_array_function_returns(self):
        self.check_determinism("sv", """
module top(input logic [3:0] a, output wire [23:0] y, z,
           output wire [7:0] constant_y, output wire unknown_x, unknown_z,
           output wire partial_x, partial_zero, output wire [3:0] partial_written);
  typedef logic [3:0] table_t [2:3][5:3];
  typedef logic [3:0] cube_t [1:0][2:3][4:3];
  function automatic int row_limit();
    int n=2;
    while (n<4) n++;
    return n;
  endfunction
  function automatic table_t make_table(input logic [3:0] v);
    table_t result;
    for (int r=2; r<row_limit(); r++)
      for (int c=5; c>=3; c--) result[r][c] = v + 1 + 3*(r-2) + 5-c;
    return result;
  endfunction
  function automatic table_t named_table(input logic [3:0] v);
    for (int r=2; r<row_limit(); r++)
      for (int c=5; c>=3; c--) named_table[r][c] = v + 1 + 3*(r-2) + 5-c;
  endfunction
  function automatic cube_t make_cube();
    cube_t result;
    int i=0;
    while (i<2) begin
      for (int j=2; j<=3; j++)
        for (int k=4; k>=3; k--) result[i][j][k] = 3*i + 2*j + k;
      i++;
    end
    return result;
  endfunction
  function automatic table_t unknown_table(input logic unused);
    table_t result;
    for (int r=2; r<=3; r++)
      for (int c=5; c>=3; c--) result[r][c] = 4'b10xz;
    return result;
  endfunction
  function automatic table_t partial_table(input logic [3:0] v);
    table_t result;
    result[2][5] = v;
    return result;
  endfunction
  typedef bit [3:0] bit_table_t [2:3][5:3];
  function automatic bit_table_t partial_bits(input bit [3:0] v);
    partial_bits[2][5] = v;
  endfunction
  table_t first, second, constants;
  table_t partial;
  bit_table_t bit_values;
  cube_t cube;
  assign first=make_table(a);
  always_comb second=named_table(a);
  assign cube=make_cube();
  assign constants=unknown_table(1'b0);
  assign partial=partial_table(a);
  assign bit_values=partial_bits(a);
  assign y={first[2][5],first[2][4],first[2][3],first[3][5],first[3][4],first[3][3]};
  assign z={second[2][5],second[2][4],second[2][3],second[3][5],second[3][4],second[3][3]};
  assign constant_y={cube[1][2][4],cube[0][3][3]};
  assign unknown_x=constants[2][3][1];
  assign unknown_z=constants[3][5][0];
  assign partial_written=partial[2][5];
  assign partial_x=partial[3][4][0];
  assign partial_zero=bit_values[3][4][0];
endmodule
""")

    def test_systemverilog_continuous_unpacked_assignments(self):
        self.check_determinism("sv", """
module top(input logic [2:0] a, b, output logic [11:0] y);
  typedef struct packed { logic flag; logic [2:0] value; } item_t;
  item_t src [3:0], dst [0:2], lanes [2][2];
  assign src = '{2{'{flag: a[0], value: a}, '{flag: b[0], value: b}}};
  assign dst[0:2] = src[3:1];
  assign lanes[0] = '{2{dst[1]}};
  assign lanes[1] = '{dst[0], dst[2]};
  assign y = {lanes[0][0], lanes[1][0], lanes[1][1]};
endmodule
""")

    def test_systemverilog_continuous_indexed_packed_writes(self):
        self.check_determinism("sv", """
module top(input logic [15:0] a, output wire [2:5][3:0] y);
  assign {y[3 -: 2], y[4 +: 2]} = a;
endmodule
""")

    def test_systemverilog_combinational_unpacked_rows(self):
        self.check_determinism("sv", """
module top(input logic [2:0] data, input logic row, input logic [1:0] col,
           output logic [2:0] y);
  typedef struct packed { logic flag; logic [1:0] value; } item_t;
  localparam item_t Default = '{flag: 1'b0, value: 2'b01};
  item_t items [0:1][3:1];
  always_comb begin
    items[0] = '{default: Default};
    items[1] = '{item_t'(data), item_t'(3'b010), item_t'(3'b100)};
    for (int c = 1; c < 3; c++) items[0][c].flag = data[c];
    items[1][2].value = data[1:0];
  end
  assign y = items[row][col];
endmodule
""")

    def test_systemverilog_indexed_vector_updates(self):
        self.check_determinism("sv", """
module top(input logic [3:0] index, input logic [3:0] data,
           input logic [15:0] base, output logic [15:0] y);
  always_comb begin
    y = base;
    y[index] = data[0];
    y[index +: 4] = data;
    y[index +: 2] = y[index +: 2] ^ data[1:0];
  end
endmodule
""")

    def test_systemverilog_inlined_constant_index_writes(self):
        self.check_determinism("sv", """
module top(input logic [3:0] data, output logic [3:0] result);
  localparam logic [3:0][1:0] POSITIONS = {2'd2, 2'd0, 2'd3, 2'd1};
  function automatic logic [3:0] scatter(
      logic [3:0] value, logic [3:0][1:0] positions);
    logic [3:0] updated;
    for (int j = 0; j < 4; j++) updated[positions[j]] = value[j];
    return updated;
  endfunction
  assign result = scatter(data, POSITIONS);
endmodule
""")

    def test_systemverilog_unpacked_indexed_writes(self):
        self.check_determinism("sv", """
module top(input logic clk, rst_n, enable,
           input logic signed [5:0] index, input logic [2:0] data,
           output wire [8:0] q);
  logic [2:0] bank [-2:0];
  for(genvar g=-2;g<=0;g++) assign q[(g+2)*3+:3]=bank[g];
  always_ff @(posedge clk or negedge rst_n) begin
    if(!rst_n) begin for(int j=-2;j<0;j++) bank[j]<='0; end
    else if(enable) begin bank[index]<=data; bank[index]<=~data; end
  end
endmodule
""")

    def test_systemverilog_nested_packed_writes(self):
        self.check_determinism("sv", """
module top(input logic clk, rst_n, enable,
           input logic signed [5:0] row, col, lane,
           input logic [1:0][2:0] indices,
           input logic [3:0] data,
           output logic [1:0][7:0][3:0] q,
           output logic [2:3][-2:0][4:3][3:0] r);
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin q <= '0; r <= '0; end
    else if (enable) begin
      q[row][indices[row]] <= data;
      q[row][col] <= ~data;
      r[row][col][lane] <= data;
    end
  end
endmodule
""")

    def test_systemverilog_shared_inversions(self):
        self.check_determinism("sv", """
module top(input logic [3:0] a, output logic [3:0] y, z);
  for (genvar k = 0; k < 4; k++) begin
    always_comb begin
      casez (a)
        4'b00??: y[k] = a[k];
        4'b?010: y[k] = ~a[k];
        default: y[k] = 1'b0;
      endcase
    end
  end
  assign z = (~a & 4'ha) | (~a & 4'h5);
endmodule
""")

    def test_systemverilog_wide_index_reads(self):
        self.check_determinism("sv", """
module top(input logic [31:0] index,
           input logic [63:0] data,
           input logic signed [5:0] signed_index,
           output logic [7:0] selected,
           output logic signed_bit);
  for (genvar k = 0; k < 8; k++) begin
    assign selected[k] = data[index * 8 + k];
  end
  assign signed_bit = data[signed_index];
endmodule
""")

    def test_systemverilog_indexed_vector_selects(self):
        self.check_determinism("sv", """
module top(input logic signed [79:0] index,
           input logic [15:0] data, input logic [0:15] ascending_data,
           output logic [3:0] up, down, ascending_slice);
  assign up = data[index +: 4];
  assign down = data[index -: 4];
  assign ascending_slice = ascending_data[index +: 4];
endmodule
""")

    def test_systemverilog_grouped_timing_dependencies(self):
        self.check_determinism("sv_timing", """
module top(input logic [47:0] data, input logic [5:0] offset,
           input logic [11:0] factor, output logic [11:0] result);
  logic [11:0] selected;
  assign selected = data[offset +: 12];
  assign result = selected * factor;
endmodule
""")

    def test_systemverilog_mixed_async_reset(self):
        self.check_determinism("sv", """
module top(input logic clk, rst, rst_n, enable, input logic [4:0] data,
           output logic [4:0] a, b, output logic [0:4] c,
           output logic [6:2] partial, output logic [4:0] held);
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) a <= 5'b10110; else if (enable) a <= data;
  always_ff @(negedge clk or posedge rst)
    if (rst) b <= 5'b01001; else b <= data;
  always_ff @(negedge clk or negedge rst_n)
    if (!rst_n) c <= '1; else if (enable) c <= data;
  always_ff @(posedge clk or posedge rst)
    if (rst) partial[5:3] <= 3'b101;
    else if (enable) partial[5:3] <= data[2:0];
  always_ff @(negedge clk or negedge rst_n)
    if (!rst_n) held[3:1] <= 3'b101; else if (enable) held <= data;
endmodule
""")

    def test_systemverilog_packed_member_async_reset(self):
        self.check_determinism("sv", """
typedef struct packed {
  logic clear_n;
  logic set;
} controls_t;
module top(input logic clk, clear_n, set, d, output logic [1:0] q,
           output controls_t controls);
  assign controls = {clear_n, set};
  always_ff @(negedge controls.clear_n or negedge clk)
    if (!controls.clear_n) q[0] <= 1'b0; else q[0] <= d;
  always_ff @(posedge clk or posedge controls.set)
    if (controls.set == 1'b1) q[1] <= 1'b1; else q[1] <= d;
endmodule
""")

    def test_systemverilog_async_set_reset(self):
        self.check_determinism("sv", """
module top(input logic c, r_n, s, input logic [2:0] d,
           output logic q, output logic [0:2] p);
  always_ff @(posedge s or negedge r_n or posedge c)
    if (!r_n) q <= '0; else if (s) q <= '1; else q <= d[0];
  always_ff @(negedge c or posedge s or negedge r_n)
    if (r_n == 1'b0) p <= '1; else if (s) p <= '0; else p <= d ^ 3'b101;
endmodule
""")

    def test_systemverilog_constant_driven_async_reset(self):
        self.check_determinism("sv", """
module top(input logic clk, rst, rst_n, enable, input logic [4:0] data,
           output logic [4:0] a, b, c);
  typedef struct packed { logic [4:0] value; logic tag; } item_t;
  item_t [1:0] items;
  wire [4:0] alias_value;
  assign alias_value = items[1].value;
  assign items = {5'b01011, 1'b0, 5'b10100, 1'b1};
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) a <= alias_value; else if (enable) a <= data;
  always_ff @(negedge clk or posedge rst)
    if (rst) b <= items[0].value; else b <= data;
  always_ff @(posedge clk or posedge rst)
    if (rst) c <= alias_value; else c <= data;
endmodule
""")

    def test_systemverilog_selected_sequential_arithmetic(self):
        self.check_determinism("sv", """
module top(input logic clk, rst, enable,
           output logic [4:0] a, b, c);
  always_ff @(posedge clk) begin
    if (rst) begin a <= '0; b <= '0; c <= '0; end
    else if (enable) begin
      a[4:0] <= a + 1'b1;
      b[3:1] <= 1'b1 + b;
      c[2:2] <= c - 1'b1;
    end
  end
endmodule
""")

    def test_systemverilog_dynamic_packed_fields(self):
        self.check_determinism("sv", """
package types;
  typedef struct packed {
    logic [1:0] tag;
    logic [4:0] data;
    logic valid;
  } state_t;
endpackage
module top import types::*;
  (input logic clk, rst, input logic [2:0] index,
   input logic [1:0] value, output state_t q);
  always_ff @(posedge clk) q.tag <= value;
  always_ff @(posedge clk) q.valid <= value[0];
  always_ff @(posedge clk or posedge rst) begin
    if (rst) q.data <= '0;
    else q.data[index] <= value[0];
  end
endmodule
""")

    def test_equipotential_graph(self):
        self.check_determinism("v_graph", """
module lane(input [2:0] a, b, output [2:0] y, z);
  assign y = a;
  assign z = b;
endmodule
module bridge(input a, output b);
  wire internal;
  assign internal = a;
  assign b = internal;
endmodule
module top(input [2:0] i, output [2:0] o, output p);
  wire [2:0] mid;
  lane u0(.a(i), .b(i), .y(mid), .z());
  lane u1(.a(mid), .b(i), .y(o), .z());
  bridge u2(.a(i[1]), .b(p));
  bridge u3(.a(i[2]), .b(i[2]));
endmodule
""")

    def test_verilog(self):
        self.check_determinism("v", VERILOG)

    def test_verilog_black_box_ports_and_parameters(self):
        self.check_determinism("v_black_boxes", """
module top(input [2:4] data);
  inferred #(.MASK(5'h1a), .LABEL("sample")) first (.pins(data)),
                                         second (.pins({data[4], data[3], data[2]}));
  inferred #(.MASK(5'o3)) third (.pins({data[3:4], data[2]}));
  inferred unconfigured (.pins(data));
  stub #(.MASK(5'h6), .LABEL("custom")) declared (.pins(data));
endmodule
module stub(pins);
  parameter MASK = 5'h11, OFFSET = -3;
  parameter LABEL = "default";
  input [2:0] pins;
endmodule
""")

    def test_reset_views_across_processes(self):
        self.check_determinism("sv_resets", """
module top(input a, b, rst_n, d, other, output reg src, meta, sync, first, second, target);
  wire next_meta = rst_n ? src : 1'b0;
  wire next_sync = rst_n ? meta : 1'b0;
  wire gated_reset = second & other;
  always @(posedge a) src <= d;
  always @(posedge b) begin meta <= next_meta; sync <= next_sync; end
  always @(posedge b or negedge rst_n)
    if (!rst_n) begin first <= 0; second <= 0; end
    else begin first <= 1; second <= first; end
  always @(posedge b or negedge gated_reset)
    if (!gated_reset) target <= 0; else target <= sync;
endmodule
""")

    def test_timing_shared_models_across_hierarchy_levels(self):
        self.check_determinism("sv_timing", """
module leaf(input a, b, output y);
  assign y = a ^ b;
endmodule
module branch(input [2:0] a, b, output [2:0] y);
  leaf u0(a[0], b[0], y[0]);
  leaf u1(a[1], b[1], y[1]);
  leaf u2(a[2], b[2], y[2]);
endmodule
module top(input [8:0] a, b, output [8:0] y);
  branch u0(a[2:0], b[2:0], y[2:0]);
  branch u1(a[5:3], b[5:3], y[5:3]);
  branch u2(a[8:6], b[8:6], y[8:6]);
endmodule
""")

    def test_selected_top_name_with_parameter_override(self):
        self.check_determinism("sv_top", """
module tile #(parameter int WIDTH=3)(input [WIDTH-1:0] a,output [WIDTH-1:0] y);
  assign y=a;
endmodule
module top #(parameter int WIDTH=3)(input [WIDTH-1:0] a,output [WIDTH-1:0] y);
  tile #(.WIDTH(WIDTH)) only_child(a,y);
endmodule
""")

    def test_selected_top_name_in_finite_recursive_hierarchy(self):
        self.check_determinism("sv_recursive_top", """
module top #(parameter int N=0)(input a,output y);
  if(N>0) begin:branch
    top #(.N(N-1)) inner(a,y);
  end else assign y=a;
endmodule
""")

    def test_overridden_unevaluable_vhdl_defaults(self):
        self.check_determinism("vhd", """
entity tile is generic(divisor:integer:=0;width:positive:=12/divisor;epsilon:real:=1.0e-320);
  port(a:in bit_vector(width-1 downto 0);y:out bit_vector(width-1 downto 0));end;
architecture rtl of tile is begin y<=a;end;
entity top is port(a:in bit_vector(3 downto 0);y,z:out bit_vector(3 downto 0));end;
architecture rtl of top is begin
  first:entity work.tile generic map(divisor=>3) port map(a,y);
  second:entity work.tile generic map(divisor=>3,width=>4) port map(a,z);
end;
""")

    def test_elaborated_specialization_identity(self):
        self.check_determinism("sv", """
module tile #(parameter int SIZE=3, parameter logic[255:0] MASK=0,
             parameter real RATE=1.0, parameter string LABEL="base", parameter bit EN=0)(input a,output y);
  assign y=a;
endmodule
module top(input a,output [3:0] y);
  tile #(.SIZE(5), .RATE(2.5), .LABEL("other-core"), .EN(1)) first(a,y[0]);
  tile implicit_default(a,y[1]);
  tile #(.SIZE(3)) explicit_default(a,y[2]);
  tile #(.MASK(256'h123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0)) wide(a,y[3]);
endmodule
""")
        self.check_determinism("vhd", """
entity tile is generic(size:integer:=3;mask:bit_vector(255 downto 0):=(others=>'0');
  rate:real:=1.0;label_value:string:="base";en:boolean:=false);
  port(a:in bit;y:out bit);end;
architecture rtl of tile is begin y<=a;end;
entity top is port(a:in bit;y:out bit_vector(3 downto 0));end;
architecture rtl of top is begin
  first:entity work.tile generic map(size=>5,rate=>2.5,label_value=>"other-core",en=>true) port map(a,y(0));
  implicit_default:entity work.tile port map(a,y(1));
  explicit_default:entity work.tile generic map(size=>3) port map(a,y(2));
  wide:entity work.tile generic map(mask=>x"123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0") port map(a,y(3));
end;
""")

    def test_single_specialization_names(self):
        self.check_determinism("sv", """
module tile #(parameter int WIDTH=2,parameter string LABEL="base")
  (input [WIDTH-1:0] a,output [WIDTH-1:0] y);assign y=a;endmodule
module top(input [4:0] a,output [4:0] y,z);
  tile #(.WIDTH(5),.LABEL("punctuation !")) first(a,y);
  tile #(.LABEL("punctuation !"),.WIDTH(5)) repeated(a,z);
endmodule
""")
        self.check_determinism("vhd", """
entity tile is generic(width:positive:=2;label_value:string:="base");
  port(a:in bit_vector(width-1 downto 0);y:out bit_vector(width-1 downto 0));end;
architecture rtl of tile is begin y<=a;end;
entity top is port(a:in bit_vector(4 downto 0);y,z:out bit_vector(4 downto 0));end;
architecture rtl of top is begin
  first:entity work.tile generic map(5,"punctuation !") port map(a,y);
  repeated:entity work.tile generic map(label_value=>"punctuation !",width=>5) port map(a,z);
end;
""")

    def test_systemverilog_interfaces(self):
        self.check_determinism("sv", """
interface lane_if #(parameter W = 3);
  logic [W-1:0] value, result;
  modport endpoint(input value, output result);
endinterface
module endpoint(lane_if.endpoint bus);
  assign bus.result = ~bus.value;
endmodule
module relay(lane_if.endpoint lanes[2:1]);
  for (genvar g = 1; g <= 2; g++) begin: generated
    endpoint worker(lanes[g]);
  end
endmodule
module top(input logic [10:0] a, output wire [10:0] y);
  lane_if lanes[4:3]();
  lane_if #(.W(5)) wide();
  assign lanes[4].value = a[2:0];
  assign lanes[3].value = a[5:3];
  assign wide.value = a[10:6];
  assign y = {wide.result, lanes[3].result, lanes[4].result};
  relay grouped(lanes);
  endpoint wider(wide);
endmodule
""")

    def test_scheduled_overwrites(self):
        self.check_determinism("sv", """
module top(input clk,en,s,t, input [3:0] a,b, output reg [3:0] q,p,held);
  always @(posedge clk) begin
    if(s)q<=a;
    if(t)q<=a;
    q<=b;
    p<=q;
  end
  always @(posedge clk) if(en)held<=b;
endmodule
""")
        self.check_determinism("vhd", """
entity top is port(clk,en,s,t : in bit; a,b : in bit_vector(3 downto 0);
                   q,p,held : out bit_vector(3 downto 0)); end;
architecture rtl of top is begin
  process(clk) begin if rising_edge(clk) then
    if s='1' then q<=a; end if;
    if t='1' then q<=a; end if;
    q<=b; p<=q;
  end if; end process;
  process(clk) begin if rising_edge(clk) then
    if en='1' then held<=b; end if;
  end if; end process;
end;
""")

    def test_vhdl_sampled_set_reset(self):
        self.check_determinism("vhd", """
entity top is
  port(c, r_n, s : in bit; d : in bit_vector(2 downto 0);
       q : out bit; p : out bit_vector(0 to 2));
end;
architecture rtl of top is begin
  process(s, c, r_n) begin
    if (s'event and s = '1') or (r_n'event and r_n = '0') or (c'event and c = '1') then
      if r_n = '0' then q <= '0'; elsif s = '1' then q <= '1'; else q <= d(0); end if;
    end if;
  end process;
  process(c, r_n, s) begin
    if (c'event and c = '0') or (s'event and s = '1') or (r_n'event and r_n = '0') then
      if '0' = r_n then p <= (others => '1');
      elsif s = '1' then p <= (others => '0');
      else p <= d xor "101"; end if;
    end if;
  end process;
end;
""")

    def test_vhdl_repeated_mux_selections(self):
        self.check_determinism("vhd", """
entity leaf is port(a,b : in bit_vector(2 downto 0); s,t,u : in bit;
                    y,dual : out bit_vector(2 downto 0)); end;
architecture rtl of leaf is begin
  process(a,b,s,t,u) is variable temp : bit_vector(2 downto 0);
  begin
    temp:=a;
    if s='1' then temp:=b; end if;
    if t='1' then temp:=b; end if;
    if u='1' then temp:=b; end if;
    y<=temp;
    if u='1' then
      if t='1' then dual<=a; else dual<=b; end if;
    else dual<=b; end if;
  end process;
end;
entity top is port(a,b : in bit_vector(2 downto 0); s,t,u : in bit;
                   y0,y1,q0,q1 : out bit_vector(2 downto 0)); end;
architecture rtl of top is begin
  x: entity work.leaf port map(a,b,s,t,u,y0,q0);
  y: entity work.leaf port map(a,b,s,t,u,y1,q1);
end;
""")

    def test_vhdl_pending_mux_selections(self):
        self.check_determinism("vhd", """
entity top is port(clk,s,t,u : in bit; a,b : in bit_vector(4 downto 0);
                   mode : in bit_vector(1 downto 0); y,z,q,c : out bit_vector(4 downto 0)); end;
architecture rtl of top is begin
  process(a,b,s,t,u,mode) begin
    if s='1' then y<=b; elsif t='1' then y<=b; elsif u='1' then y<=b; else y<=a; end if;
    if s='1' then
      if t='1' then z<=b; else z<=a; end if;
    else z<=a; end if;
    case mode is
      when "00" => c<=b; when "01" => c<=b; when "10" => c<=b; when others => c<=a;
    end case;
  end process;
  process(clk) begin if rising_edge(clk) then
    if s='1' then q<=b; elsif t='1' then q<=b; elsif u='1' then q<=b; else q<=a; end if;
  end if; end process;
end;
""")

    def test_vhdl_pending_mux_identical_bits(self):
        self.check_determinism("vhd", """
entity top is port(clk,s,t,u : in bit; a,b : in bit_vector(0 to 4);
                   mode : in bit_vector(1 downto 0); y,z,q,c,copied : out bit_vector(0 to 4)); end;
architecture rtl of top is signal selected : bit_vector(0 to 4); begin
  process(a,b,s,t,u,mode) begin
    if s='1' then y<=a(0) & b(1 to 2) & a(3) & b(4);
    elsif t='1' then y<=a(0) & b(1 to 2) & a(3) & b(4);
    elsif u='1' then y<=a(0) & b(1 to 2) & a(3) & b(4); else y<=a; end if;
    if s='1' then
      if t='1' then z<=a(0) & b(1 to 2) & a(3) & b(4); else z<=a; end if;
    else z<=a; end if;
    case mode is
      when "00" => c<=a(0) & b(1 to 2) & a(3) & b(4);
      when "01" => c<=a(0) & b(1 to 2) & a(3) & b(4);
      when "10" => c<=a(0) & b(1 to 2) & a(3) & b(4); when others => c<=a;
    end case;
    if s='1' then selected<=a(0) & b(1 to 2) & a(3) & b(4);
    elsif t='1' then selected<=a(0) & b(1 to 2) & a(3) & b(4); else selected<=a; end if;
  end process;
  copied<=selected;
  process(clk) begin if rising_edge(clk) then
    if s='1' then q<=a(0) & b(1 to 2) & a(3) & b(4);
    elsif t='1' then q<=a(0) & b(1 to 2) & a(3) & b(4); else q<=a; end if;
  end if; end process;
end;
""")

    def test_vhdl_overwritten_mux_results(self):
        self.check_determinism("vhd", """
entity leaf is port(a,b : in bit_vector(3 downto 0); s : in bit;
                    y,z : out bit_vector(3 downto 0)); end;
architecture rtl of leaf is begin
  process(a,b,s) is variable temp : bit_vector(3 downto 0);
  begin
    if s='1' then temp:=a; else temp:=b; end if;
    temp:=a; y<=temp;
    if s='1' then z<=b; else z<=a; end if;
  end process;
end;
entity top is port(a,b : in bit_vector(3 downto 0); s : in bit;
                   y0,y1,z0,z1 : out bit_vector(3 downto 0)); end;
architecture rtl of top is begin
  x: entity work.leaf port map(a,b,s,y0,z0);
  y: entity work.leaf port map(a,b,s,y1,z1);
end;
""")

    def test_vhdl_bidirectional_bus(self):
        self.check_determinism("vhd", """
library ieee; use ieee.std_logic_1164.all;
entity lane is port(bits_in : in std_logic_vector(1 to 3); enable : in std_logic;
                    shared_bus : inout std_logic_vector(1 to 3);
                    bits_out : out std_logic_vector(1 to 3)); end;
architecture rtl of lane is begin
  shared_bus <= bits_in when enable = '1' else (others => 'Z');
  bits_out <= shared_bus;
end;
library ieee; use ieee.std_logic_1164.all;
entity top is port(bits_in : in std_logic_vector(7 downto 5); enable : in std_logic;
                   shared_bus : inout std_logic_vector(7 downto 5);
                   bits_out : out std_logic_vector(7 downto 5)); end;
architecture rtl of top is begin
  u: entity work.lane port map(bits_in, enable, shared_bus, bits_out);
end;
""")

    def test_systemverilog_bidirectional_bus(self):
        self.check_determinism("sv_tristate", """
module top(input [1:0] data, input enable, inout wire [1:0] shared_bus,
           output wire [1:0] readback);
  assign shared_bus = enable ? 2'bzz : data;
  assign readback = shared_bus;
endmodule
""")

    def test_vhdl_constant_ports(self):
        self.check_determinism("vhd", """
library ieee; use ieee.std_logic_1164.all;
entity source is port(a : in std_logic; y : out std_logic_vector(5 downto 0)); end;
architecture rtl of source is begin y <= "01XZ" & a & '1'; end;
library ieee; use ieee.std_logic_1164.all;
entity top is port(a : in std_logic; y : out std_logic_vector(5 downto 0)); end;
architecture rtl of top is begin u : entity work.source port map(a, y); end;
""")

    def test_vhdl_weak_literals_and_output_defaults(self):
        self.check_determinism("vhd", """
library ieee; use ieee.std_logic_1164.all;
package shapes is
  type pair_t is record flag : std_ulogic; data : std_ulogic_vector(1 to 3); end record;
  constant initial : pair_t := (flag => 'H', data => "LHL");
  component leaf is port(a : in std_ulogic := 'H'; y : out std_ulogic); end component;
end;
library ieee; use ieee.std_logic_1164.all;
entity leaf is port(a : in std_ulogic; y : out std_ulogic := 'L'); end;
architecture rtl of leaf is begin y <= a; end;
library ieee; use ieee.std_logic_1164.all; use work.shapes.all;
entity top is port(clk, d : in std_ulogic; r : out pair_t := initial;
  q : buffer std_ulogic_vector(1 to 5) := "LHUWZ";
  idle : out std_ulogic_vector(1 to 9) := "UX01ZWLH-"); end;
architecture rtl of top is begin
  u: leaf port map(a => open, y => r.flag);
  r.data(2) <= d;
  process(clk) begin if rising_edge(clk) then q <= (others => d); end if; end process;
end;
""")

    def test_vhdl_internal_constant_slices(self):
        self.check_determinism("vhd", """
entity top is port(s : in bit; a : in bit_vector(2 downto 0);
                   y : out bit_vector(8 downto 0)); end;
architecture rtl of top is
  signal lane : bit_vector(8 downto 0);
begin
  process(s,a) begin
    lane <= (others => '1');
    if s='1' then lane(2 downto 0) <= a; lane(8 downto 6) <= not a; end if;
    lane(4) <= '0';
  end process;
  y <= lane;
end;
""")

    def test_whole_array_memory_initialization(self):
        self.check_determinism("sv", """
module top(input clk, we, input [1:0] a, input [2:0] d, output [2:0] q);
  logic [2:0] left [3:0] = '{default:3'd2, 1:3'd6};
  logic [2:0] right [0:3];
  initial right = '{3'd1, 3'd3, 3'd5, 3'd7};
  always @(posedge clk) if (we) begin
    left[a] <= d;
    right[a] <= left[a];
  end
  assign q = right[a];
endmodule
""")

    def test_registered_memory(self):
        self.check_determinism("sv", """
module top(input clk, we, en, rst, input [2:0] a,
           input [4:0] d, output reg [4:0] q, output [4:0] r);
  reg [4:0] cells [0:7];
  always @(posedge clk) begin
    if (we) cells[a] <= d;
    if (rst) q <= 5'b10101;
    else if (en) q <= cells[a];
  end
  assign r = cells[a];
endmodule
""")

    def test_systemverilog_expression_clock(self):
        self.check_determinism("sv", """
module top(input [2:0] a, input d, output logic q);
  always_ff @(posedge (a[0] & a[1])) q <= d;
endmodule
""")

    def test_systemverilog_procedural_memory_write(self):
        self.check_determinism("sv", """
module top(input clk, input [1:0] a, input [3:0] d, output [3:0] q);
  logic [3:0] cells [0:3];
  logic [1:0] index;
  always_ff @(posedge clk) begin
    index = a + 1;
    cells[index] <= d;
  end
  assign q = cells[a];
endmodule
""")

    def test_systemverilog_replayed_memory_addresses(self):
        self.check_determinism("sv", """
module top(input clk, input [1:0] a, b, input [3:0] d, output [7:0] q);
  logic [3:0] cells [0:3];
  always_ff @(posedge clk) cells[a] <= d;
  function automatic logic [3:0] fetch(input logic [1:0] addr);
    return cells[addr];
  endfunction
  assign q = {fetch(a), fetch(b)};
endmodule
""")

    def test_shared_registered_memory_reads(self):
        self.check_determinism("vhd", """
library ieee; use ieee.std_logic_1164.all; use ieee.numeric_std.all;
entity top is port(a,b,we : in std_logic; addr : in unsigned(2 downto 0);
  d : in std_logic_vector(2 downto 0); q,r : out std_logic_vector(2 downto 0)); end;
architecture rtl of top is
  type words is array(0 to 7) of std_logic_vector(2 downto 0);
  signal cells : words;
begin
  process(a) begin if rising_edge(a) then
    if we='1' then cells(to_integer(addr))<=d; end if;
    q<=cells(to_integer(addr));
  end if; end process;
  process(b) begin if rising_edge(b) then r<=cells(to_integer(addr)); end if; end process;
end;
""")

    def test_vhdl_memory(self):
        self.check_determinism("vhd", """
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
entity top is port(clk, we : in std_logic;
  addr : in std_logic_vector(1 downto 0);
  d : in std_logic_vector(4 downto 0);
  q : out std_logic_vector(4 downto 0)); end;
architecture rtl of top is
  type words is array (0 to 3) of std_logic_vector(4 downto 0);
  signal storage : words;
begin
  process(clk) begin
    if rising_edge(clk) then
      if we = '1' then storage(to_integer(unsigned(addr))) <= d; end if;
    end if;
  end process;
  q <= storage(to_integer(unsigned(addr)));
end;
""")

    def test_vhdl_shared_variable_ram(self):
        self.check_vhdl_shared_variable_ram(
            "if e(0) = '1' then storage(to_integer(a)) := d; end if;\n"
            "      q <= storage(to_integer(a));",
            "r <= storage(to_integer(b));\n"
            "      if store = '1' then storage(to_integer(b)) := f; end if;",
        )

    def test_vhdl_shared_variable_ram_no_change(self):
        self.check_vhdl_shared_variable_ram(
            "if e(0) = '1' then storage(to_integer(a)) := d;\n"
            "      else q <= storage(to_integer(b)); end if;",
            "if store = '1' then storage(to_integer(b)) := f;\n"
            "      else r <= storage(to_integer(b)); end if;",
            address_width=17, initial=" := (others => (others => '0'))",
        )

    def test_vhdl_large_single_port_shared_variable_ram(self):
        self.check_vhdl_shared_variable_ram(
            "if e(0) = '1' then storage(to_integer(a)) := d; end if;\n"
            "      q <= storage(to_integer(a));",
            None, address_width=17, initial="",
        )

    def check_vhdl_shared_variable_ram(self, first_port, second_port, *, address_width=2,
                                       initial=' := (0 => "101", others => "010")'):
        second_process = f"""
  process(c1) begin
    if rising_edge(c1) then
      {second_port}
    end if;
  end process;
""" if second_port else "  r <= f;"
        self.check_determinism("vhd", f"""
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
entity top is port (
  c0, c1, store : in std_logic;
  e : in std_logic_vector(1 downto 0);
  a, b : in unsigned({address_width - 1} downto 0);
  d, f : in std_logic_vector(2 downto 0);
  q, r : out std_logic_vector(2 downto 0));
end;
architecture rtl of top is
  type words is array ({(1 << address_width) - 1} downto 0) of std_logic_vector(2 downto 0);
  shared variable storage : words{initial};
begin
  process(c0) begin
    if rising_edge(c0) then
      {first_port}
    end if;
  end process;
{second_process}
end;
""")

    def test_vhdl_indexed_vector_update(self):
        self.check_determinism("vhd", """
library ieee; use ieee.std_logic_1164.all; use ieee.numeric_std.all;
entity top is port(index : in unsigned(2 downto 0); data : in bit;
                   base : in bit_vector(7 downto 0); y : out bit_vector(7 downto 0)); end;
architecture rtl of top is begin
  process(all) begin y <= base; y(to_integer(index)) <= data; end process;
end;
""")

    def test_vhdl_vector_array_concatenation(self):
        self.check_determinism("vhd", """
entity top is port(clk : in bit; data : in bit_vector(2 downto 0);
                   y : out bit_vector(2 downto 0)); end;
architecture rtl of top is
  type stages_t is array(4 to 6) of bit_vector(2 downto 0);
  signal stages : stages_t;
begin
  process(clk) begin
    if rising_edge(clk) then stages <= data & stages(4 to 5); end if;
  end process;
  y <= stages(6);
end;
""")

    def test_vhdl_record_field_assignment_indices(self):
        self.check_determinism("vhd", """
library ieee; use ieee.numeric_std.all;
entity top is port(address : in unsigned(1 downto 0); data, enable : in bit;
                   y, z : out bit_vector(3 downto 0)); end;
architecture rtl of top is
  type cursor_t is record position : integer range 0 to 3; end record;
  type word_t is record bits : bit_vector(3 downto 0); end record;
  type lane_t is record flag : bit; end record;
  type lanes_t is array(0 to 3) of lane_t;
  signal cursor : cursor_t;
  signal lanes : lanes_t;
begin
  cursor.position <= to_integer(address);
  process(all)
    variable local_cursor : cursor_t;
    variable word_value : word_t;
  begin
    local_cursor := cursor;
    word_value.bits := "1001";
    if enable = '1' then
      local_cursor.position := 3 - to_integer(address);
      word_value.bits(local_cursor.position) := data;
    end if;
    y <= word_value.bits;
    lanes <= (others => (flag => '0'));
    lanes(cursor.position).flag <= data;
  end process;
  z <= lanes(0).flag & lanes(1).flag & lanes(2).flag & lanes(3).flag;
end;
""")

    def test_vhdl_null_arrays_shadowing_and_logic_conversions(self):
        self.check_determinism("vhd", """
package defaults is constant mask : bit_vector(4 downto 0) := "00110"; end;
library ieee; use ieee.std_logic_1164.all; use work.defaults.all;
entity top is port(a : in std_ulogic_vector(5 to 9); fallback : in bit;
  y : out std_ulogic_vector(4 downto 0); z : out bit_vector(4 downto 0); valid : out bit); end;
architecture rtl of top is
  constant mask : bit_vector(4 downto 0) := "10011";
  type empty_t is array(0 downto 1) of bit_vector(2 downto 0);
  signal empty_words : empty_t;
  function normalized(v : bit_vector) return bit is
  begin
    if v'left = 4 and v'right = 0 and not v'ascending then return '1'; end if;
    return '0';
  end;
begin
  absent: for i in empty_words'range generate empty_words(i) <= (others => '1'); end generate;
  y <= to_stdulogicvector(b => to_bitvector(a) xor mask);
  z <= to_bitvector(s => "0XZ10", xmap => fallback);
  valid <= normalized(to_bitvector(a)) when empty_words'length = 0 else '0';
end;
""")

    def test_vhdl_unconstrained_constants(self):
        self.check_determinism("vhd", """
entity top is port(a : in bit_vector(4 downto 2); select_input : in bit;
  y : out bit_vector(4 downto 2)); end;
architecture rtl of top is
  constant pattern : bit_vector := "10110";
  function choose_word(flag : bit; data : bit_vector) return bit_vector is
  begin
    if flag = '1' then return data; else return pattern(1 to 3); end if;
  end;
begin
  process(all)
    constant mask : bit_vector := pattern(1 to 3);
  begin
    y <= choose_word(select_input, a) xor mask;
  end process;
end;
""")

    def test_vhdl_runtime_loop_transfers(self):
        self.check_determinism("vhd", """
entity top is port(a : in bit_vector(6 downto 0); y, z : out natural); end;
architecture rtl of top is
  function prefix(v : bit_vector) return natural is
    variable n : natural := 0;
  begin
    for i in v'range loop
      exit when v(i) = '1';
      n := n + 1;
    end loop;
    return n;
  end;
  function search(v : bit_vector) return natural is
  begin
    for i in v'range loop
      case v(i) is
        when '0' => next;
        when '1' => return i;
      end case;
    end loop;
    return 7;
  end;
begin
  y <= prefix(a) + search(a);
  process(all) variable n : natural;
  begin
    n := 0;
    for i in 0 to 2 loop
      for j in 0 to 1 loop
        next when a(2*i+j) = '0';
        n := n + 1;
        exit when a(6) = '1';
      end loop;
    end loop;
    z <= n;
  end process;
end;
""")

    def test_vhdl_file_initialized_memory(self):
        self.check_determinism("vhd", """
library ieee; use ieee.std_logic_1164.all; use ieee.numeric_std.all; use std.textio.all;
entity top is port(clk, en : in std_logic; address : in natural range 4 to 12;
  data : in std_logic_vector(4 downto 0); q : out std_logic_vector(4 downto 0)); end;
architecture rtl of top is
  type words is array(4 to 12) of std_logic_vector(4 downto 0);
  impure function initialize return words is
    file source : text is in "__DATA_DIRECTORY__/words.hex";
    variable line_buffer : line;
    variable word : std_logic_vector(4 downto 0);
    variable result : words := (others => (others => '0'));
  begin
    for i in result'range loop
      exit when endfile(source);
      readline(source, line_buffer); hread(line_buffer, word);
      case i is
        when 4 => result(i) := word;
        when others => result(i) := word;
      end case;
    end loop;
    return result;
  end;
  signal storage : words := initialize;
begin
  process(clk) begin if rising_edge(clk) then
    if en='1' then storage(address) <= data; end if;
    q <= storage(address);
  end if; end process;
end;
""", files={"words.hex": "0d\n12\n01\n"})

    def test_vhdl_signal_procedure_calls(self):
        self.check_determinism("vhd", """
entity top is port(a, b : in bit_vector(2 downto 0); y : out bit_vector(5 downto 0)); end;
architecture rtl of top is
  procedure combine(signal left, right : in bit_vector; signal result : out bit_vector) is
    constant mask : bit_vector := left xor right;
  begin
    result <= mask and left;
  end procedure;
begin
  combine(a, b, y(5 downto 3));
  process(all) begin
    combine(b, a, y(2 downto 0));
  end process;
end;
""")

    def test_vhdl_integer_signal_parameter_subtypes(self):
        self.check_determinism("vhd", """
entity top is port(a : in integer range -4 to 7; y : out natural range 0 to 4); end;
architecture rtl of top is
  procedure copy_value(signal source : in integer; signal destination : out natural) is
  begin
    destination <= source;
  end procedure;
begin
  copy_value(a, y);
end;
""")

    def test_vhdl_integer_variable_parameter_subtypes(self):
        self.check_determinism("vhd", """
entity top is port(a : in integer range -4 to 7; y : out natural range 0 to 4); end;
architecture rtl of top is
  procedure copy_value(variable destination : out natural; source : in integer) is
  begin
    destination := source;
  end procedure;
begin
  process(all)
    variable result : natural range 0 to 4;
  begin
    copy_value(result, a);
    y <= result;
  end process;
end;
""")

    def test_vhdl_block_scopes(self):
        self.check_determinism("vhd", """
entity top is port(a : in bit_vector(2 downto 0); y : out bit_vector(2 downto 0)); end;
architecture rtl of top is signal value : bit;
begin
  value <= a(2);
  y(2) <= value;
  lanes: for i in 0 to 1 generate
    region: block is
      signal value : bit;
    begin
      value <= not a(i);
      process(all) begin y(i) <= value; end process;
    end block region;
  end generate;
end;
""")

    def test_vhdl_soc_language_features(self):
        self.check_determinism("vhd", """
entity leaf is generic(filename : string); port(clk, en : in bit;
  a : in natural range 0 to 255; y : out bit_vector(7 downto 0)); end;
architecture rtl of leaf is
  signal stored : bit_vector(3 downto 0) := "1010";
  alias low : bit_vector(0 to 3) is stored;
begin
  process(clk)
    type phase_t is (idle, active);
    subtype flag_t is bit;
    function invert(v : bit) return bit is begin return not v; end;
    variable phase : phase_t;
    variable v : flag_t;
  begin
    if falling_edge(clk) then
      phase := idle; v := invert(en);
      if a = 255 then phase := active; end if;
      low(0) <= v when phase = active;
    end if;
  end process;
  y <= (3 downto 0 => stored, others => '0');
end;
entity top is port(clk, en : in bit; a : in natural range 0 to 255;
  y : out bit_vector(15 downto 0); flag : out bit); end;
architecture rtl of top is signal held : bit := '1';
begin
  disabled: if false generate held <= en; end generate;
  flag <= held;
  u: entity work.leaf generic map("a/b") port map(clk,en,a,y(7 downto 0));
  v: entity work.leaf generic map("a_2fb") port map(clk,en,a,y(15 downto 8));
end;
""")

    def test_vhdl_composite_generic_specializations(self):
        self.check_determinism("vhd_intent", """
package settings is
  type item_t is record
    invert : boolean;
    mask : bit_vector(2 downto 0);
  end record;
  type items_t is array (positive range <>) of item_t;
  constant base : items_t(1 to 2) := ((true, "001"), (false, "110"));
  constant shifted : items_t(9 downto 8) := ((true, "001"), (false, "110"));
end;
use work.settings.all;
entity leaf is generic(items : items_t := base);
  port(a : in bit_vector(2 downto 0); y : out bit_vector(items'range)); end;
architecture rtl of leaf is begin
  g: for i in items'range generate
    y(i) <= '1' when (a = items(i).mask) xor items(i).invert else '0';
  end generate;
end;
use work.settings.all;
entity top is
  port(a : in bit_vector(2 downto 0); y, z : out bit_vector(1 downto 0); w : out bit_vector(4 to 4));
end;
architecture rtl of top is begin
  u: entity work.leaf port map(a, y);
  v: entity work.leaf generic map(shifted) port map(a, z);
  w_i: entity work.leaf generic map(items => (4 => base(2))) port map(a, w);
end;
""")

    def test_vhdl_component_generic_defaults(self):
        self.check_determinism("vhd", """
package settings is constant base : natural := 5; end;
entity leaf is generic(enabled : boolean := false; count : natural := 2;
                       extra : natural := 9);
  port(a : in bit; y : out bit); end;
architecture rtl of leaf is begin
  yes_g: if enabled generate y <= not a; end generate;
  no_g: if not enabled generate y <= a; end generate;
end;
use work.settings.all;
entity top is port(a : in bit; y0, y1, y2 : out bit); end;
architecture rtl of top is
  component leaf is generic(count : natural := base + 2; enabled : boolean := true);
    port(a : in bit; y : out bit); end component;
begin
  first_i: leaf port map(a, y0);
  second_i: leaf generic map(enabled => false) port map(a, y1);
  direct_i: entity work.leaf port map(a, y2);
end;
""")

    def test_vhdl_static_string_generate(self):
        self.check_determinism("vhd", """
package settings is constant prefix : string := "r"; end;
use work.settings.all;
entity top is port(a, b : in bit; y : out bit); end;
architecture rtl of top is
  constant label_text : string := prefix & "s";
begin
  branch_g: if label_text = "rs" generate
    y <= a xor b;
  else generate
    y <= a and b;
  end generate;
end;
""")

    def test_vhdl_retained_intent(self):
        from test_najaeda_vhdl_intent import PACKAGE, SOURCE
        self.check_determinism("vhd_intent", PACKAGE + SOURCE)

    def test_vhdl_retained_integer_default(self):
        self.check_determinism("vhd", """
library ieee;
use ieee.std_logic_1164.all;
entity top is port(clk : in bit; y : out bit); end;
architecture rtl of top is
begin
  process(clk)
    variable count : integer range 11 to 14;
  begin
    if rising_edge(clk) then
      if count = 14 then count := 11;
      else count := count + 1; end if;
      if count = 12 then y <= '1'; else y <= '0'; end if;
    end if;
  end process;
end;
""")

    def test_vhdl_selected_package_declarations(self):
        source = """
package defaults is
  constant base : positive := 2;
  constant width : positive := base + 2;
  constant pattern, spare : bit_vector(width - 1 downto 0) := "1001";
end;
library ieee;
use ieee.std_logic_1164.std_logic_vector;
use ieee.std_logic_arith.conv_std_logic_vector;
use ieee.std_logic_arith.conv_integer;
use ieee.std_logic_arith.unsigned;
use work.defaults.width, work.defaults.pattern;
entity top is
  port (value : in integer range -4 to 7;
        index_in : in natural range 0 to width - 1;
        vector_index : in unsigned(0 to 1);
        mask : out bit_vector(width - 1 downto 0);
        selected_bit, vector_bit : out bit;
        result : out std_logic_vector(width - 1 downto 0));
end;
architecture rtl of top is
begin
  mask <= pattern;
  selected_bit <= pattern(conv_integer(index_in));
  vector_bit <= pattern(conv_integer(vector_index));
  result <= conv_std_logic_vector(conv_integer(value), width);
end;
"""
        self.check_determinism("vhd", source)

    def test_vhdl(self):
        self.check_determinism("vhd", VHDL)

    def test_vhdl_std_logic_arith(self):
        source = """
library ieee; use ieee.std_logic_1164.all; use ieee.std_logic_arith.all;
entity top is
  port (word_in : in std_logic_vector(3 to 5); delta : in signed(1 downto 0);
        offset_value : in integer range -2 to 2;
        mixed : out std_logic_vector(3 downto 0); sum : out unsigned(2 downto 0));
end;
architecture rtl of top is begin
  mixed <= delta - unsigned(word_in);
  sum <= (unsigned(word_in) + offset_value) - 1;
end;
"""
        self.check_determinism("vhd", source)

    def test_vhdl_runtime_numeric_conversions(self):
        source = """
library ieee; use ieee.std_logic_1164.all; use ieee.numeric_std.all;
entity top is
  port(code : in unsigned(2 downto 0); offset_value : in integer range -6 to 5;
       index_bits : out unsigned(3 downto 0); offset_bits : out signed(33 downto 0));
end;
architecture rtl of top is begin
  index_bits <= to_unsigned(to_integer(code) - 2, index_bits'length);
  offset_bits <= to_signed(offset_value, offset_bits'length);
end;
"""
        self.check_determinism("vhd", source)


def load_tests(loader, tests, pattern):
    # CI runs this file directly when it also runs broad unittest discovery.
    if __name__ != "__main__" and os.environ.get("NAJA_DETERMINISM_RUN_SEPARATELY") == "1":
        return unittest.TestSuite()
    return tests


def run_test_method(name):
    environment = os.environ.copy()
    environment.pop("NAJA_DETERMINISM_WORKERS", None)
    return subprocess.run(
        [sys.executable, str(Path(__file__).resolve()), "-v", name],
        cwd=Path.cwd(), env=environment,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def run_suite():
    # Keep unittest's CLI for targeted runs and its other command-line options.
    if sys.argv[1:] not in ([], ["-v"]):
        unittest.main()
        return

    try:
        workers = int(os.environ.get("NAJA_DETERMINISM_WORKERS", "1"))
    except ValueError:
        workers = 0
    if workers < 1:
        raise SystemExit("NAJA_DETERMINISM_WORKERS must be a positive integer")
    if workers == 1:
        unittest.main()
        return

    suite = unittest.defaultTestLoader.loadTestsFromModule(sys.modules[__name__])
    names = [test.id().removeprefix("__main__.") for group in suite for test in group]
    failed = False
    # Run whole methods in separate processes and keep each method's output together.
    with ThreadPoolExecutor(max_workers=workers) as pool:
        for result in pool.map(run_test_method, names):
            print(result.stdout, end="", flush=True)
            failed |= result.returncode != 0
    raise SystemExit(int(failed))


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--worker":
        worker(*sys.argv[2:])
    elif len(sys.argv) > 1 and sys.argv[1] == "--load-worker":
        from najaeda import naja
        if len(sys.argv) > 4 and sys.argv[4] in EXTERNAL_CELL_CASES:
            db = naja.NLDB.create(naja.NLUniverse.create())
            load_external_cells(db, sys.argv[4], Path(sys.argv[2]).parents[2] / "cells.lib")
        elif len(sys.argv) > 4 and sys.argv[4] in ("liberty_cones", "liberty_timing", "liberty_cp"):
            db = naja.NLDB.create(naja.NLUniverse.create())
            db.loadLibertyPrimitives([str(Path(sys.argv[2]).parents[2] / ("source." + sys.argv[4]))])
        naja.NLDB.loadNajaIF(sys.argv[2])
        assert not naja.intentAvailable(), "cold snapshots must not expose retained intent"
        dump_state(Path(sys.argv[3]), timing=len(sys.argv) > 4 and sys.argv[4] in ("sv_timing", "sv_resets", "liberty_timing"),
                   resets=len(sys.argv) > 4 and sys.argv[4] == "sv_resets",
                   graphs=len(sys.argv) > 4 and sys.argv[4] == "v_graph",
                   cones=len(sys.argv) > 4 and sys.argv[4] == "liberty_cones",
                   partial=len(sys.argv) > 4 and sys.argv[4] == "liberty_timing")
    else:
        run_suite()
