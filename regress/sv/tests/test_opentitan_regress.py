# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

import argparse
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import opentitan_regress as ot

SUCCESS = "summary.status=success\n"


def diagnostic(stage, code, severity="warning"):
    return f'diagnostic stage="{stage}" severity="{severity}" code="{code}" file="a.sv" line=1 column=1 message="m"\n'


class OpenTitanRegressTest(unittest.TestCase):
    def make_package(self, root):
        package = root / ot.PACKAGE
        (package / "src/ip/rtl").mkdir(parents=True)
        (package / "src/ip/rtl/ip.sv").write_text("module ip(input a, output y); assign y = a; endmodule\n")
        (package / ot.FILELIST).write_text("+define+SYNTHESIS=1\n+incdir+src/ip/rtl\nsrc/ip/rtl/ip.sv\n")
        ot.write_manifest(package)
        return package

    def test_command_file_paths_must_stay_inside_src(self):
        text = "+define+SYNTHESIS=1\n+incdir+src/a/rtl\nsrc/a/rtl/a.sv\n"
        self.assertEqual(text, ot.checked_filelist(text))
        for line in ("/abs/src/a.sv", "+incdir+/abs/src", "src/../a.sv", "rtl/a.sv", "-f other.f", "+libext+.v"):
            with self.subTest(line=line), self.assertRaises(ValueError):
                ot.checked_filelist(line + "\n")

    def test_absolute_filelist_resolves_against_the_package_and_adds_defines_first(self):
        with tempfile.TemporaryDirectory() as tmp:
            package = self.make_package(Path(tmp))
            lines = ot.absolute_filelist(package, defines=("VERILATOR",)).splitlines()
            self.assertEqual(["+define+VERILATOR", "+define+SYNTHESIS=1"], lines[:2])
            self.assertEqual(f"+incdir+{(package / 'src/ip/rtl').resolve()}", lines[2])
            self.assertEqual(str((package / "src/ip/rtl/ip.sv").resolve()), lines[3])

    def test_prepared_archive_requires_pinned_revision_and_file_hashes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            package = self.make_package(root)
            archive = root / "prepared.tar.gz"
            with tarfile.open(archive, "w:gz") as output:
                output.add(package, arcname=ot.PACKAGE)
            self.assertEqual((root / "unpacked" / ot.PACKAGE).resolve(),
                             ot.unpack(archive, root / "unpacked").resolve())
            (package / "src/ip/rtl/ip.sv").write_text("module ip; endmodule\n")
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                ot.validate_package(package)
            ot.write_manifest(package)
            manifest = json.loads((package / ot.MANIFEST).read_text())
            manifest["revision"] = "0" * 40
            (package / ot.MANIFEST).write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, "pinned"):
                ot.validate_package(package)

    def test_package_must_be_self_contained(self):
        with tempfile.TemporaryDirectory() as tmp:
            package = self.make_package(Path(tmp))
            (package / "src/link.sv").symlink_to(package / "src/ip/rtl/ip.sv")
            with self.assertRaisesRegex(ValueError, "self-contained"):
                ot.write_manifest(package)
            (package / "src/link.sv").unlink()
            (package / ot.FILELIST).write_text("src/missing.sv\n")
            ot.write_manifest(package)
            with self.assertRaisesRegex(ValueError, "Missing file list entry"):
                ot.validate_package(package)

    def test_chip_warnings_must_match_the_baseline_exactly(self):
        prefix = SUCCESS + diagnostic("slang", "slang_diagnostic")
        warnings = [diagnostic("naja_elaboration", code)
                    for code, count in ot.CHIP_WARNINGS.items() for _ in range(count)]
        report = prefix + "".join(warnings)
        self.assertEqual([], ot.diagnostics_problems(ot.parse_diagnostics(report), ot.CHIP_WARNINGS))
        missing = [prefix + "".join(warnings[:i] + warnings[i + 1:]) for i in range(len(warnings))]
        additional = [report + warning for warning in warnings]
        for changed in (*missing, *additional, report + diagnostic("naja_elaboration", "new_warning")):
            with self.subTest(report=changed):
                problems = ot.diagnostics_problems(ot.parse_diagnostics(changed), ot.CHIP_WARNINGS)
                self.assertTrue(any("baseline" in problem for problem in problems), problems)

    def test_incomplete_failed_or_unsupported_loads_fail(self):
        for report in ("summary.status=in_progress\n",
                       SUCCESS + diagnostic("slang", "x", "error"),
                       SUCCESS + diagnostic("naja_elaboration", "x", "fatal"),
                       SUCCESS + diagnostic("naja_unsupported_warning", "some_construct")):
            with self.subTest(report=report):
                self.assertTrue(ot.diagnostics_problems(ot.parse_diagnostics(report)))
        self.assertEqual([], ot.diagnostics_problems(ot.parse_diagnostics(
            SUCCESS + diagnostic("naja_elaboration", "any_warning"))))

    def test_constant_x_never_reaches_a_cell_and_z_only_models_pads(self):
        def entry(design, kind):
            return dict(design=design, kind=kind, model="naja_mux2__w1", term="A", count=1)
        allowed = [entry("prim_pad_wrapper", "Z"), entry("prim_pad_wrapper__PadType_InputStd", "Z"),
                   entry("ast_part_secondary", "Z")]
        self.assertEqual([], ot.xz_problems(allowed))
        for bad in (entry("prim_pad_wrapper", "X"), entry("uart_core", "Z"), entry("uart_core", "X"),
                    entry("prim_pad_wrapper_extra", "Z")):
            with self.subTest(bad=bad):
                self.assertEqual(1, len(ot.xz_problems(allowed + [bad])))

    def test_ports_are_classified_by_role(self):
        ports = [dict(name="clk_i", direction="input", width=1), dict(name="clk_aon_i", direction="input", width=1),
                 dict(name="rst_ni", direction="input", width=1), dict(name="tl_i", direction="input", width=ot.TL_WIDTH),
                 dict(name="tl_o", direction="output", width=66), dict(name="cio_rx_i", direction="input", width=1),
                 dict(name="tl_extra_i", direction="input", width=8)]
        classes = ot.classify_ports(ports)
        self.assertEqual(["clk_i", "clk_aon_i"], classes["clocks"])
        self.assertEqual(["rst_ni"], classes["resets"])
        self.assertEqual(["tl_i"], classes["tl"])
        self.assertEqual([("cio_rx_i", 1), ("tl_extra_i", 8)], classes["inputs"])
        self.assertEqual([("tl_o", 66)], classes["outputs"])
        with_pad = ot.classify_ports(ports + [dict(name="pad_io", direction="inout", width=2)])
        self.assertEqual([("tl_o", 66), ("pad_io", 2)], with_pad["outputs"])
        self.assertEqual(classes["inputs"], with_pad["inputs"])
        bench = ot.testbench("dut_top", ports + [dict(name="pad_io", direction="inout", width=2)], 1, 1)
        self.assertIn("  wire [1:0] pad_io;", bench)
        self.assertNotIn("pad_io = ", bench)

    def test_testbench_is_deterministic_and_drives_every_port(self):
        ports = [dict(name="clk_i", direction="input", width=1), dict(name="rst_ni", direction="input", width=1),
                 dict(name="tl_i", direction="input", width=ot.TL_WIDTH), dict(name="wide_i", direction="input", width=70),
                 dict(name="y_o", direction="output", width=3)]
        bench = ot.testbench("dut_top", ports, cycles=10, seed=7)
        self.assertEqual(bench, ot.testbench("dut_top", ports, cycles=10, seed=7))
        self.assertNotIn("$urandom", bench)
        self.assertIn("64'd7", bench)
        self.assertIn("dut_top dut(.clk_i(clk_i), .rst_ni(rst_ni), .tl_i(tl_i), .wide_i(wide_i), .y_o(y_o));", bench)
        self.assertIn("assign clk_i = clk;", bench)
        self.assertIn("assign rst_ni = rst_n;", bench)
        self.assertIn("tl_i = tl_req();", bench)
        self.assertIn("wide_i = 70'({rnd(), rnd(), rnd()});", bench)
        self.assertIn('$display("%0d y_o=%h", cyc, y_o);', bench)

    def test_comparison_masks_only_documented_reference_deviations(self):
        reference = ["0 a=10", "0 b=ff", "1 a=10", "1 b=ff"]
        self.assertTrue(ot.compare(reference, list(reference), 4)["passed"])
        candidate = ["0 a=00", "0 b=ff", "1 a=11", "1 b=fe"]
        result = ot.compare(reference, candidate, 4, {"a": 0x10})
        self.assertFalse(result["passed"])
        self.assertEqual(1, result["masked_reference_deviations"])
        self.assertEqual(2, result["mismatches"])
        self.assertEqual(["a", "b"], result["mismatching_outputs"])
        self.assertTrue(ot.compare(reference, ["0 a=00", "0 b=ff", "1 a=00", "1 b=ff"], 4, {"a": 0x10})["passed"])
        self.assertFalse(ot.compare(reference, ["0 a=00", "0 b=ff", "1 a=x0", "1 b=ff"], 4, {"a": 0x10})["passed"])
        truncated = ot.compare(reference, reference[:3], 4)
        self.assertFalse(truncated["passed"])
        self.assertFalse(truncated["complete"])

    def test_reference_deviations_name_known_blocks_and_give_reasons(self):
        for block, outputs in ot.REFERENCE_DEVIATIONS.items():
            self.assertIn(block, ot.BLOCKS)
            for output, (mask, reason) in outputs.items():
                self.assertGreater(mask, 0, (block, output))
                self.assertTrue(reason, (block, output))

    def test_block_selection(self):
        self.assertEqual(list(ot.SMOKE), ot.select_blocks(None, False, None))
        self.assertEqual(list(ot.BLOCKS), ot.select_blocks(None, True, None))
        self.assertEqual(["uart"], ot.select_blocks(["uart", "uart"], False, None))
        shards = [ot.select_blocks(None, True, (index, 4)) for index in range(4)]
        self.assertEqual(sorted(ot.BLOCKS), sorted(sum(shards, [])))
        self.assertTrue(set(ot.SMOKE) <= set(ot.BLOCKS))
        self.assertFalse(set(ot.EXCLUDED) & set(ot.BLOCKS))
        with self.assertRaises(ValueError):
            ot.select_blocks(["unknown"], False, None)
        self.assertTrue(set(ot.UNPACKED_PORTS) <= set(ot.BLOCKS))

    def test_testbench_packs_unpacked_rtl_ports(self):
        ports = [dict(name="clk_i", direction="input", width=1), dict(name="a_i", direction="input", width=4),
                 dict(name="id_o", direction="output", width=12)]
        flat = ot.testbench("dut_top", ports, cycles=10, seed=7)
        rtl = ot.testbench("dut_top", ports, cycles=10, seed=7, unpacked={"id_o": (4, 3)})
        self.assertNotIn("__unpacked", flat)
        self.assertIn("logic [3:0] id_o__unpacked [3];", rtl)
        self.assertIn("assign id_o = {>>{id_o__unpacked}};", rtl)
        self.assertIn(".id_o(id_o__unpacked)", rtl)
        self.assertIn('$display("%0d id_o=%h", cyc, id_o);', rtl)
        for shape in ({"id_o": (4, 2)}, {"a_i": (2, 2)}, {"missing_o": (1, 1)}):
            with self.subTest(shape=shape), self.assertRaises(ValueError):
                ot.testbench("dut_top", ports, cycles=10, seed=7, unpacked=shape)

    def test_testbench_register_windows(self):
        ports = [dict(name="clk_i", direction="input", width=1),
                 dict(name="tl_i", direction="input", width=ot.TL_WIDTH), dict(name="y_o", direction="output", width=1)]
        plain = ot.testbench("dut_top", ports, cycles=10, seed=7)
        self.assertEqual(plain, ot.testbench("dut_top", ports, cycles=10, seed=7, windows=()))
        bench = ot.testbench("dut_top", ports, cycles=10, seed=7, windows=(0x2000, 0x200000))
        self.assertIn("case (rnd() % 2)", bench)
        self.assertIn("1: t.a_address = 32'h200000 + 32'((rnd() % 64) << 2);", bench)
        self.assertTrue(set(ot.TL_WINDOWS) <= set(ot.BLOCKS))

    def test_toggle_activity(self):
        samples = ["0 a_o=0", "0 b_o=f", "1 a_o=5", "1 b_o=f", "2 a_o=1", "2 b_o=f", "3 a_o=x"]
        activity = ot.toggle_activity(samples, [("a_o", 4), ("b_o", 4), ("c_o", 1)])
        self.assertEqual({"a_o": 2, "b_o": 0, "c_o": 0}, activity)
        self.assertEqual((["b_o", "c_o"], []), ot.activity_problems(activity, {}))
        self.assertEqual((["c_o"], ["a_o", "gone_o"]), ot.activity_problems(activity, ("b_o", "a_o", "gone_o")))
        for block, ports in ot.QUIET_OUTPUTS.items():
            self.assertIn(block, ot.BLOCKS)
            self.assertEqual(sorted(set(ports)), list(ports))

    def test_verilate_timeout_is_a_failure(self):
        for step, log_name in enumerate(("build.log", "sim.log")):
            results = [subprocess.CompletedProcess([], 0)] * step + [subprocess.TimeoutExpired([], 7)]
            with self.subTest(log=log_name), tempfile.TemporaryDirectory() as directory, \
                    mock.patch.object(ot, "run_command", side_effect=results) as run:
                self.assertIsNone(ot.verilate(Path(directory), [], "module tb; endmodule\n", 7, 1))
                self.assertEqual([7] * (step + 1), [call.args[1] for call in run.call_args_list])
                self.assertIn("killed after the 7 s timeout", (Path(directory) / log_name).read_text())

    def test_shard_argument(self):
        self.assertEqual((1, 4), ot.parse_shard("1/4"))
        for text in ("4/4", "1", "a/b", "-1/2"):
            with self.subTest(text=text), self.assertRaises(argparse.ArgumentTypeError):
                ot.parse_shard(text)


if __name__ == "__main__":
    unittest.main()
