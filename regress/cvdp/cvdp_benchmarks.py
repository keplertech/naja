#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

"""Load the RTL shipped in the NVIDIA CVDP benchmark through the najaeda SystemVerilog frontend.

The dataset (https://huggingface.co/datasets/nvidia/cvdp-benchmark-dataset) is downloaded at a
pinned revision and checked against known SHA-256 digests. Nothing from it is stored in this
repository, and only summaries (no RTL) are written to the reports meant for CI artifacts.

Each datapoint whose prompt context carries complete RTL (``rtl/*.sv|v``) is elaborated in its
own process with a timeout. The outcome is classified from the Naja diagnostics report and
compared against ``cvdp_baseline.json``: a datapoint that used to load and no longer does is a
regression; one that now loads but did not is reported so the baseline can be refreshed.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import re
import shlex
import signal
import subprocess
import sys
import tempfile
import time
import urllib.request
from collections import Counter
from concurrent.futures import ThreadPoolExecutor

ROOT = Path(__file__).resolve().parents[2]
DATASET = "nvidia/cvdp-benchmark-dataset"
REVISION = "5b807d945f6a99aa645f7e43a64a2115e281b4bf"
FILES = {
    "cvdp_v1.1.0_nonagentic_code_generation_no_commercial.jsonl":
        "cbcd81295561ebb16e4d857e096f4d9908d042c33aff3b58abf236e868411857",
    "cvdp_v1.1.0_nonagentic_code_generation_commercial.jsonl":
        "4364c118036f65f0499d231033a28e0524ebb38db4d35fb51800210391ce9dda",
    "cvdp_v1.1.0_nonagentic_code_comprehension.jsonl":
        "1f150413ba2cbbdcd4e48b4c23e6ee6cd0dd91f9f5ead1c1447c39f8095ee054",
    "cvdp_v1.1.0_agentic_code_generation_no_commercial.jsonl":
        "2007f4311ed731a985a4ed9187479ad2cfc2462bc4013eba0d72a9f35642fdcf",
    "cvdp_v1.1.0_agentic_code_generation_commercial.jsonl":
        "a8af33913138329848f846af39ec04576e347cbc7289b0f2ee921aa4f73a252f",
}
DEFAULT_CACHE = ROOT / "build/cvdp-dataset"
DEFAULT_OUTPUT = ROOT / "build/cvdp-benchmarks"
BASELINE = Path(__file__).resolve().parent / "cvdp_baseline.json"
# Code completion prompts ship deliberately unfinished modules.
SKIPPED_CATEGORIES = {"cid002"}
SOURCE_SUFFIXES = (".sv", ".v")
HEADER_SUFFIXES = (".svh", ".vh")
PASS = "pass"
# no_top: the context lacks the harness top and has several root modules (typically agentic
# spec-to-RTL prompts whose top is the module the model must write); not a frontend defect.
STATUSES = (PASS, "slang_error", "unsupported", "elaboration_error", "no_top", "crash", "timeout")


def sha256(path):
    with open(path, "rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def prepare(cache=DEFAULT_CACHE):
    """Download the pinned dataset files into ``cache`` and verify their digests."""
    cache = Path(cache)
    cache.mkdir(parents=True, exist_ok=True)
    for name, digest in FILES.items():
        path = cache / name
        if not path.is_file() or sha256(path) != digest:
            url = f"https://huggingface.co/datasets/{DATASET}/resolve/{REVISION}/{name}"
            partial = path.with_suffix(".part")
            for attempt in range(3):
                try:
                    urllib.request.urlretrieve(url, partial)
                    break
                except OSError:
                    if attempt == 2:
                        raise
                    time.sleep(5 * (attempt + 1))
            partial.replace(path)
        if sha256(path) != digest:
            raise ValueError(f"Digest mismatch for {name}; refusing to use it")
    return cache


def _context(datapoint):
    if isinstance(datapoint.get("input"), dict):
        return datapoint["input"].get("context") or {}
    return datapoint.get("context") or {}


def _harness_texts(datapoint):
    files = (datapoint.get("harness") or {}).get("files") or {}
    return [files.get("src/.env", "")] + [text for name, text in files.items() if name != "src/.env"]


def _harness_top(datapoint):
    for text in _harness_texts(datapoint):
        match = re.search(r"^\s*-?\s*TOPLEVEL\s*[=:]\s*\"?(\w+)", text or "", re.MULTILINE)
        if match:
            return match.group(1)
    return None


def _harness_sources(datapoint, files):
    """Keep explicitly listed RTL inputs, including headers, in harness order."""
    sources = []
    seen = set()
    for text in _harness_texts(datapoint):
        text = re.sub(r"\\\r?\n\s*", " ", text or "")
        for match in re.finditer(r"^\s*(?:-\s*)?(?:export\s+)?VERILOG_SOURCES\s*[=:]\s*(.*)$",
                                 text, re.MULTILINE):
            try:
                tokens = shlex.split(match.group(1), comments=True)
                if len(tokens) == 1:
                    tokens = shlex.split(tokens[0])
            except ValueError:
                continue
            for token in tokens:
                parts = PurePosixPath(token).parts
                if "rtl" not in parts:
                    continue
                path = PurePosixPath(*parts[parts.index("rtl"):]).as_posix()
                if path in files and path not in seen:
                    sources.append(path)
                    seen.add(path)
    return sources + sorted(path for path in files if path.endswith(SOURCE_SUFFIXES) and path not in seen)


def datapoints(cache):
    """Yield (id, category, files, top, sources) for each datapoint carrying RTL."""
    for name in FILES:
        with open(Path(cache) / name, encoding="utf-8") as source:
            for line in source:
                datapoint = json.loads(line)
                category = datapoint["categories"][0]
                if category in SKIPPED_CATEGORIES:
                    continue
                files = {path: text for path, text in _context(datapoint).items()
                         if path.startswith("rtl/") and path.endswith(SOURCE_SUFFIXES + HEADER_SUFFIXES)
                         and (text or "").strip()}
                if not any(path.endswith(SOURCE_SUFFIXES) for path in files):
                    continue
                top = _harness_top(datapoint)
                defined = set()
                for text in files.values():
                    defined.update(re.findall(r"^\s*module\s+(?:automatic\s+|static\s+)?(\w+)", text, re.MULTILINE))
                yield (datapoint["id"], category, files, (top if top in defined else None),
                       _harness_sources(datapoint, files))


def write_case(directory, files, source_paths=None):
    directory.mkdir(parents=True, exist_ok=True)
    include_dirs = set()
    for path, text in sorted(files.items()):
        destination = directory / path
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_text(text, encoding="utf-8")
        include_dirs.add(destination.parent)
    if source_paths is None:
        source_paths = sorted(path for path in files if path.endswith(SOURCE_SUFFIXES))
    sources = [directory / path for path in source_paths]
    lines = [f"-I {include}" for include in sorted(include_dirs)] + [str(source) for source in sources]
    (directory / "filelist.f").write_text("\n".join(lines) + "\n", encoding="utf-8")


_LOCATION = re.compile(r"(?:[^\s:]+/)?[^\s/:]+\.s?vh?:\d+:\d+:\s*")


def normalize_reason(text):
    """Turn a failure message into a key stable across designs (no paths, names or numbers)."""
    first = next((line.strip() for line in text.splitlines()
                  if line.strip() and not line.startswith(("Error while parsing", "Unsupported SystemVerilog elements",
                                                           "SystemVerilog compilation failed"))), text.strip())
    first = _LOCATION.sub("", first.lstrip("- "))
    first = re.sub(r"'[^']*'", "'<name>'", first)
    first = re.sub(r"\b\d+\b", "<n>", first)
    return first[:200]


def classify(diagnostics, message=""):
    if "No top design was found" in message:
        return "no_top"
    counts = dict(re.findall(r"^(count\.[\w.]+)=(\d+)$", diagnostics, re.MULTILINE))
    if int(counts.get("count.slang.error", 0)) or int(counts.get("count.slang.fatal", 0)):
        return "slang_error"
    if int(counts.get("count.naja_unsupported_error.occurrences", 0)):
        return "unsupported"
    return "elaboration_error"


def worker(case_directory, top_name):
    """Runs in a child process: elaborate one datapoint and write result.json."""
    from najaeda import netlist

    case_directory = Path(case_directory)
    diagnostics_path = case_directory / "diagnostics.log"
    result = dict(top=top_name)
    start = time.monotonic()
    try:
        top = netlist.load_system_verilog([], config=netlist.SystemVerilogConfig(
            top=top_name, flist=str(case_directory / "filelist.f"),
            diagnostics_report_path=str(diagnostics_path),
            frontend_options={"slang": ["--single-unit"]}))
        if not top.count_terms():
            raise RuntimeError("Elaborated top has no terminals")
        result.update(status=PASS, top=top.get_name(), top_terms=top.count_terms(),
                      top_instances=top.count_child_instances())
    except Exception as error:  # noqa: BLE001 - every frontend failure is a classified outcome
        diagnostics = diagnostics_path.read_text(encoding="utf-8") if diagnostics_path.is_file() else ""
        result.update(status=classify(diagnostics, str(error)), exception=type(error).__name__,
                      reason=normalize_reason(str(error)))
    result["seconds"] = round(time.monotonic() - start, 3)
    (case_directory / "result.json").write_text(json.dumps(result) + "\n", encoding="utf-8")


def run_case(work, identifier, category, files, top, sources, timeout):
    directory = work / identifier
    write_case(directory, files, sources)
    command = [sys.executable, __file__, "--worker", str(directory)] + (["--top", top] if top else [])
    start = time.monotonic()
    with subprocess.Popen(command, start_new_session=True, cwd=directory,
                          stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True) as process:
        try:
            _, stderr = process.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            process.communicate()
            return dict(id=identifier, category=category, top=top, status="timeout",
                        seconds=round(time.monotonic() - start, 3))
    result_path = directory / "result.json"
    if process.returncode != 0 or not result_path.is_file():
        tail = [line for line in (stderr or "").splitlines() if line.strip()][-1:]
        return dict(id=identifier, category=category, top=top, status="crash",
                    returncode=process.returncode, reason=normalize_reason(tail[0]) if tail else "",
                    seconds=round(time.monotonic() - start, 3))
    return dict(id=identifier, category=category, **json.loads(result_path.read_text(encoding="utf-8")))


def compare(results, baseline):
    passing = {result["id"] for result in results if result["status"] == PASS}
    expected = set(baseline.get("passing", []))
    known = {result["id"] for result in results}
    return sorted((expected & known) - passing), sorted(passing - expected)


def markdown(results, regressions, improvements):
    statuses = Counter(result["status"] for result in results)
    categories = sorted({result["category"] for result in results})
    relevant = len(results) - statuses["no_top"]
    lines = [f"## CVDP SystemVerilog frontend ({DATASET}@{REVISION[:12]})", "",
             f"**{statuses[PASS]} / {relevant}** datapoints load "
             f"({100 * statuses[PASS] / max(relevant, 1):.1f}%; {statuses['no_top']} without a usable top excluded). "
             f"Regressions: **{len(regressions)}**, newly passing: **{len(improvements)}**.", "",
             "| category | " + " | ".join(STATUSES) + " |", "|---" * (len(STATUSES) + 1) + "|"]
    for category in categories:
        counts = Counter(result["status"] for result in results if result["category"] == category)
        lines.append(f"| {category} | " + " | ".join(str(counts[status]) for status in STATUSES) + " |")
    reasons = Counter((result["status"], result.get("reason", "")) for result in results if result["status"] != PASS)
    lines += ["", "### Most frequent failure reasons", "", "| # | status | reason |", "|---|---|---|"]
    lines += [f"| {count} | {status} | {reason.replace('|', '/')} |" for (status, reason), count in reasons.most_common(20)]
    for title, ids in (("Regressions", regressions), ("Newly passing", improvements)):
        if ids:
            lines += ["", f"### {title}", ""] + [f"- `{identifier}`" for identifier in ids]
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--cache", type=Path, default=DEFAULT_CACHE, help="dataset download directory")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT, help="summary output directory")
    parser.add_argument("--work", type=Path, help="keep per-datapoint RTL and logs here (default: temporary)")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    parser.add_argument("--timeout", type=float, default=120)
    parser.add_argument("--case", action="append", default=[], help="only run these datapoint ids")
    parser.add_argument("--baseline", type=Path, default=BASELINE)
    parser.add_argument("--update-baseline", action="store_true", help="rewrite the baseline from this run")
    parser.add_argument("--worker", type=Path, help=argparse.SUPPRESS)
    parser.add_argument("--top", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.worker:
        worker(args.worker, args.top)
        return 0

    cache = prepare(args.cache)
    cases = [case for case in datapoints(cache) if not args.case or case[0] in args.case]
    if args.case and len(cases) != len(set(args.case)):
        parser.error("unknown or RTL-less --case id")
    with tempfile.TemporaryDirectory(prefix="cvdp-") as temporary:
        work = args.work or Path(temporary)
        with ThreadPoolExecutor(max(args.jobs, 1)) as pool:
            results = list(pool.map(lambda case: run_case(work, *case, args.timeout), cases))
    results.sort(key=lambda result: result["id"])

    baseline = json.loads(args.baseline.read_text()) if args.baseline.is_file() else {}
    regressions, improvements = compare(results, baseline)
    args.output.mkdir(parents=True, exist_ok=True)
    summary = dict(dataset=DATASET, revision=REVISION, total=len(results),
                   counts=dict(Counter(result["status"] for result in results)),
                   regressions=regressions, newly_passing=improvements, results=results)
    (args.output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    report = markdown(results, regressions, improvements)
    (args.output / "summary.md").write_text(report, encoding="utf-8")
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as step_summary:
            step_summary.write(report)
    print(report)

    if args.update_baseline:
        # Only gate on comfortably fast loads so that slower CI runners do not flake.
        passing = sorted(result["id"] for result in results
                         if result["status"] == PASS and result["seconds"] < args.timeout / 3)
        args.baseline.write_text(json.dumps(dict(dataset=DATASET, revision=REVISION, passing=passing),
                                            indent=2) + "\n", encoding="utf-8")
        return 0
    return 1 if regressions else 0


if __name__ == "__main__":
    sys.exit(main())
