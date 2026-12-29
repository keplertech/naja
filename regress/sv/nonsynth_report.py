#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

"""Measure how the SV loader handles simulation and verification constructs."""

from collections import Counter
from pathlib import Path
import re
import tempfile

from najaeda import naja, netlist


BENCHMARKS = Path(__file__).resolve().parents[2] / "test/nl/formats/systemverilog/benchmarks"
FIXTURES = (
    "seq_concurrent_assertion_ignored",
    "seq_timing_list_timed_assertion_supported",
    "seq_timing_delay_unsupported",
    "always_no_timing_no_clk_skipped",
    "dynamic_unpacked_variables_ignored",
)
DFF = "always_ff @(posedge clk) q <= d;"
CONCURRENT = "assert property (@(posedge clk) d |=> q);"
IMMEDIATE = "always_comb assert (d);"
MEMORY = """module top(input bit addr, output logic [3:0] q);
  logic [3:0] data [0:1];
  initial $readmem{}("image.txt", data);
  assign q = data[addr];
endmodule
"""


def rtl(extra="", process=DFF):
    return f"""module top(input bit clk, d, output logic q);
  {extra}
  {process}
endmodule
"""


# Each control retains the hardware while removing the behavior under study.
# A matching design hash includes connectivity and explicit instance parameters.
COMPARISONS = (
    ("Concurrent assertion", CONCURRENT),
    ("Immediate assertion in always_comb", IMMEDIATE),
    ("Passing startup assertion", "initial assert (1'b1);"),
    ("Failing startup assertion", "initial assert (1'b0);"),
    ("Startup display", 'initial $display("start");'),
    ("Startup warning", 'initial $warning("check");'),
    ("Final display", 'final $display("done");'),
    ("Final assignment to q", "final q = 0;"),
    ("Clocked display", 'always @(posedge clk) $display("tick");'),
    ("Fatal if plusarg present", 'initial if ($test$plusargs("stop")) $fatal;'),
    ("Fatal if plusarg absent", 'initial if (!$test$plusargs("stop")) $fatal;'),
    ("Translate-off region", "// synthesis translate_off\ninitial $finish;\n// synthesis translate_on"),
    ("Forked displays", 'initial fork #1 $display("a"); #2 $display("b"); join'),
    ("Reachable finish", "initial $finish;"),
    ("Reachable fatal", "initial $fatal(1);"),
    ("Waveform dump", 'initial begin $dumpfile("trace.vcd"); $dumpvars; end'),
    ("Monitor", 'initial $monitor("d=%b", d);'),
    ("User task at startup", 'task automatic run; $display("a"); endtask initial run();'),
    ("Event control", 'initial @(posedge clk) $display("edge");'),
    ("Cycle delay", 'default clocking cb @(posedge clk); endclocking initial ##1 $display("tick");'),
    ("Wait", 'initial wait (d) $display("ready");'),
    ("Clock generator", "bit tick; always #5 tick = ~tick;"),
    ("Timed stimulus", "logic a; wire y = a; initial begin a=0; #5 a=1; end"),
    ("Force and release", "initial begin force q = 1; release q; end"),
    ("Class declaration", "class item; int data; endclass"),
    ("Class instance", "class item; int data; endclass item obj; initial obj = new();"),
    ("Constrained random", """class item;
        rand bit [3:0] data;
        constraint limit {data < 9;}
      endclass
      item obj;
      initial begin obj = new(); void'(obj.randomize()); end"""),
    ("Random call", "wire [31:0] y = $urandom();"),
    ("Covergroup", "covergroup cg; coverpoint d; endgroup cg cov = new();"),
    ("DPI call", 'import "DPI-C" function int calc(input int a); wire signed [31:0] y = calc(3);'),
)


def diagnostics(path):
    report = path.read_text()
    status = re.search(r"^summary.status=(\w+)$", report, re.MULTILINE).group(1)
    records = re.findall(r'^diagnostic stage="(\w+)" severity="(\w+)" code="([^"]+)" .*?message="(.*)"$',
                         report, re.MULTILINE)
    # Unsupported errors use warning severity in the diagnostic file.
    errors = [message for stage, severity, _, message in records
              if stage == "naja_unsupported_error" or severity in ("error", "fatal")]
    warnings = list(dict.fromkeys(code for stage, severity, code, _ in records
                                   if stage != "naja_unsupported_error" and severity == "warning"))
    return status, warnings, errors


def load(directory, source, preserve=False):
    path = directory / "top.sv"
    path.write_text(source)
    report = directory / "diagnostics.log"
    report.unlink(missing_ok=True)
    config = netlist.SystemVerilogConfig(
        diagnostics_report_path=str(report), preserve_assertions=preserve)
    try:
        top = netlist.load_system_verilog(str(path), config=config)
        status, warnings, errors = diagnostics(report)
        if status != "success" or errors:
            raise RuntimeError("Successful load has inconsistent diagnostics")
        design = naja.NLUniverse.get().getTopDesign()
        instances = []
        for instance in design.getInstances():
            params = {p.getName(): p.getValue() for p in instance.getInstParameters()}
            pins = [term.getNet().getName() for term in instance.getInstTerms() if term.getNet()]
            instances.append((instance.getModel().getName(), params, sorted(pins)))
        return top.get_content_hash(), instances, warnings, None
    except (naja.SystemVerilogSyntaxError, naja.SystemVerilogUnsupportedError) as error:
        status, warnings, errors = diagnostics(report)
        if status != "failed" or not errors:
            raise RuntimeError("Rejected load has no error diagnostic") from error
        stage = "Slang" if isinstance(error, naja.SystemVerilogSyntaxError) else "Naja"
        reason = errors[0].removeprefix("Unsupported error: ")
        reason = reason.replace("Unsupported initial block in module 'top': ", "")
        return None, [], warnings, (stage, reason)
    finally:
        netlist.reset()


def classify(result, control=None, parameter=None):
    digest, instances, warnings, rejection = result
    if rejection:
        stage, reason = rejection
        return f"Rejected by {stage}", reason
    if parameter:
        model, key, expected, signals = parameter
        matches = [(params.get(key), pins) for name, params, pins in instances if name.startswith(model)]
        if len(matches) != 1 or matches[0][0] != expected:
            return "Review", f"Unexpected {key} values or instance count"
        evidence = f"`{key} = {expected}`"
        if signals:
            if matches[0][1] != signals:
                return "Review", f"Unexpected connections {matches[0][1]}"
            evidence += f" on `{', '.join(signals)}`"
        return "Preserved", f"`{model.rstrip('_')}` {evidence}"
    if control:
        if digest != control:
            return "Review", "Design hash differs from control"
        if warnings:
            return "Ignored with warning", ", ".join(f"`{code}`" for code in warnings)
        return "Silent", "Same design as control, no diagnostics"
    models = ", ".join(f"`{name}`" for name, _, _ in instances)
    return "Loaded", ", ".join([models, *warnings])


def measure(directory):
    control, _, _, _ = load(directory, rtl())
    if not control:
        raise RuntimeError("Plain RTL control failed")
    for label, extra in COMPARISONS:
        yield label, *classify(load(directory, rtl(extra)), control)
    for label, process in (
        ("Statement delay after clock edge", "always @(posedge clk) #2 q <= d;"),
        ("Intra-assignment delay", "always_ff @(posedge clk) q <= #2 d;"),
        ("Blocking delay in always_ff", "always_ff @(posedge clk) #2 q <= d;"),
    ):
        yield label, *classify(load(directory, rtl(process=process)), control)
    assign = "module top(input bit d, output wire y); assign {}y = d; endmodule\n"
    plain, _, _, _ = load(directory, assign.format(""))
    if not plain:
        raise RuntimeError("Continuous assignment control failed")
    yield "Continuous assignment delay", *classify(load(directory, assign.format("#3 ")), plain)

    yield "Register initialization", *classify(load(directory, rtl("initial q = 1;")),
                                                parameter=("naja_dff", "INIT", "1'b1", ["clk", "d", "q"]))
    for label, check, text, signals in (
        ("Concurrent assertion, capture enabled", CONCURRENT, "@(posedge clk) d |=> q", ["clk", "d", "q"]),
        ("Immediate assertion, capture enabled", IMMEDIATE, "d", ["d"]),
    ):
        yield label, *classify(load(directory, rtl(check), preserve=True),
                               parameter=("naja_formal_property__", "PROPERTY_TEXT", text, signals))
    for radix, image in (("h", "3\na\n"), ("b", "0011\n1010\n")):
        (directory / "image.txt").write_text(image)
        yield f"`$readmem{radix}`", *classify(load(directory, MEMORY.format(radix)),
                                               parameter=("naja_mem__", "INIT", "8'b10100011", None))


def render(title, rows):
    counts = Counter(outcome for _, outcome, _ in rows)
    print(f"## {title}\n")
    print(f"**{len(rows)} cases** · " + " · ".join(f"{n} {k}" for k, n in counts.items()))
    print("\n| Case | Outcome | Evidence |\n|---|---|---|")
    for case, outcome, evidence in rows:
        print(f"| {case} | {outcome} | {evidence.replace('|', '&#124;')} |")
    print()


def main():
    with tempfile.TemporaryDirectory() as work:
        directory = Path(work)
        rows = list(measure(directory))
        fixtures = []
        for name in FIXTURES:
            source = (BENCHMARKS / name / f"{name}.sv").read_text()
            link = f"../../test/nl/formats/systemverilog/benchmarks/{name}/{name}.sv"
            fixtures.append((f"[`{name}`]({link})", *classify(load(directory, source))))
    print(f"## Results\n\nNaja {naja.getVersion()} · build `{naja.getGitHash()}`\n")
    render("Synthetic probes", rows)
    render("Existing benchmarks", fixtures)


if __name__ == "__main__":
    # Keep native console logs out of the Markdown stream.
    naja.set_console_logging(False)
    main()
