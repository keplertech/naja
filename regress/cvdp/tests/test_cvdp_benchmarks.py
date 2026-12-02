# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

import hashlib
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import cvdp_benchmarks as cvdp


def datapoint(identifier, category, context, env="", agentic=False):
    harness = dict(files={"src/.env": env, "docker-compose.yml": "services: {}"})
    if agentic:
        return dict(id=identifier, categories=[category, "easy"], context=context, harness=harness)
    return dict(id=identifier, categories=[category, "easy"], input=dict(prompt="", context=context), harness=harness)


class CvdpBenchmarksTest(unittest.TestCase):
    def make_cache(self, directory, rows):
        cache = Path(directory)
        name = "test.jsonl"
        (cache / name).write_text("".join(json.dumps(row) + "\n" for row in rows))
        return cache, {name: hashlib.sha256((cache / name).read_bytes()).hexdigest()}

    def test_datapoints_select_complete_rtl_and_resolve_top(self):
        rows = [
            datapoint("keep", "cid007", {"rtl/a.sv": "module a; endmodule\n", "rtl/inc.svh": "`define X 1\n",
                                         "verif/tb.sv": "module tb; endmodule\n"}, "TOPLEVEL = a\nTOPLEVEL_LANG = verilog\n"),
            datapoint("agentic", "cid004", {"rtl/b.sv": "module b; endmodule\n"}, "TOPLEVEL=b\n", agentic=True),
            datapoint("missing_top", "cid005", {"rtl/c.sv": "module c; endmodule\n"}, "TOPLEVEL = to_be_written\n"),
            datapoint("completion", "cid002", {"rtl/d.sv": "module d;\n"}, "TOPLEVEL = d\n"),
            datapoint("empty", "cid003", {"rtl/e.sv": ""}, "TOPLEVEL = e\n"),
            datapoint("docs_only", "cid009", {"docs/spec.md": "text"}),
        ]
        with tempfile.TemporaryDirectory() as directory:
            cache, files = self.make_cache(directory, rows)
            with mock.patch.object(cvdp, "FILES", files):
                selected = {identifier: (category, sorted(rtl), top)
                            for identifier, category, rtl, top in cvdp.datapoints(cache)}
        self.assertEqual({
            "keep": ("cid007", ["rtl/a.sv", "rtl/inc.svh"], "a"),
            "agentic": ("cid004", ["rtl/b.sv"], "b"),
            "missing_top": ("cid005", ["rtl/c.sv"], None),
        }, selected)

    def test_write_case_lists_sources_and_include_directories(self):
        with tempfile.TemporaryDirectory() as directory:
            case = Path(directory) / "case"
            cvdp.write_case(case, {"rtl/a.sv": "module a; endmodule\n", "rtl/inc.vh": "\n"})
            lines = (case / "filelist.f").read_text().splitlines()
        self.assertEqual([f"-I {case / 'rtl'}", str(case / "rtl/a.sv")], lines)

    def test_reasons_are_normalized_across_designs(self):
        first = cvdp.normalize_reason(
            "Unsupported SystemVerilog elements encountered (1):\n"
            " - /tmp/x/rtl/foo.sv:31:9: Unsupported sequential block in module 'foo': width 12 mismatch")
        second = cvdp.normalize_reason(
            "Unsupported SystemVerilog elements encountered (1):\n"
            " - /other/rtl/bar.v:7:2: Unsupported sequential block in module 'bar': width 3 mismatch")
        self.assertEqual(first, second)
        self.assertEqual("Unsupported sequential block in module '<name>': width <n> mismatch", first)

    def test_classify_uses_diagnostics_counts(self):
        self.assertEqual("slang_error", cvdp.classify("count.slang.error=1\ncount.naja_unsupported_error.occurrences=0\n"))
        self.assertEqual("unsupported", cvdp.classify("count.slang.error=0\ncount.naja_unsupported_error.occurrences=2\n"))
        self.assertEqual("elaboration_error", cvdp.classify(""))
        self.assertEqual("no_top", cvdp.classify("", "No top design was found after parsing systemverilog."))

    def test_compare_reports_regressions_and_improvements(self):
        results = [dict(id="a", status="pass"), dict(id="b", status="unsupported"), dict(id="c", status="pass")]
        regressions, improvements = cvdp.compare(results, dict(passing=["a", "b", "gone"]))
        self.assertEqual(["b"], regressions)
        self.assertEqual(["c"], improvements)

    def test_prepare_rejects_digest_mismatch(self):
        with tempfile.TemporaryDirectory() as directory:
            def fake_download(url, destination):
                self.assertIn(cvdp.REVISION, url)
                Path(destination).write_text("tampered")
            with mock.patch.object(cvdp, "FILES", {"x.jsonl": "0" * 64}), \
                    mock.patch.object(cvdp.urllib.request, "urlretrieve", fake_download):
                with self.assertRaises(ValueError):
                    cvdp.prepare(Path(directory))

    def test_markdown_excludes_no_top_from_rate(self):
        results = [dict(id="a", category="cid004", status="pass"),
                   dict(id="b", category="cid005", status="no_top", reason="No top"),
                   dict(id="c", category="cid007", status="unsupported", reason="Unsupported x")]
        report = cvdp.markdown(results, ["c"], [])
        self.assertIn("**1 / 2** datapoints load", report)
        self.assertIn("### Regressions", report)


if __name__ == "__main__":
    unittest.main()
