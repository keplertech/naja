#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0

"""Pinned OpenTitan Earl Grey regression.

Two stages share one prepared source package (the fusesoc synthesis file list of
chip_earlgrey_asic at a pinned OpenTitan revision):

chip    Load the complete chip with the synthesis view and compare the Naja
        diagnostics and the constant X/Z fan-out with a recorded baseline.
blocks  For each IP block, build the original RTL and the Naja gate-level dump as
        two Verilator models, drive both with the same deterministic stimulus
        (legal and malformed TL-UL traffic, random inputs, reset pulses) and
        compare every output bit on every cycle.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tarfile
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
REPOSITORY = "https://github.com/lowRISC/opentitan.git"
# Update this single pin (and the baselines below) when advancing OpenTitan.
REVISION = "0a02951099c6e070ca0acc62e83b5d8d23089761"
CORE = "lowrisc:systems:chip_earlgrey_asic"
FUSESOC_VERSION = "2.4.5"
EDALIZE_VERSION = "0.6.3"
PACKAGE = f"opentitan-earlgrey-{REVISION}"
MANIFEST = "naja-opentitan-source.json"
FILELIST = "chip_earlgrey_asic.f"
CHIP_TOP = "chip_earlgrey_asic"
SLANG_ARGS = ["--single-unit"]
DEFAULT_CACHE = ROOT / "build/opentitan-sources"
DEFAULT_OUTPUT = ROOT / "build/opentitan-regress"

# Naja elaboration warnings expected when loading the complete chip, by code.
# OTBN's bignum register file is written from one always_ff per word, so it is
# not a memory naja_mem can represent.
CHIP_WARNINGS = {"uninferred_memory_generic_sequential_lowering": 1}
# Constant Z bits legitimately model tristate pads; X bits must never reach a cell.
ALLOWED_Z_DESIGNS = re.compile(r"^(prim_pad_wrapper(__\w+)?|ast_part_secondary)$")

BLOCKS = (
    "adc_ctrl", "aes", "alert_handler", "aon_timer", "ast_part_primary", "ast_part_secondary",
    "cheriot_mem_sys", "clkmgr_part_primary", "clkmgr_part_secondary", "csrng", "edn",
    "entropy_src", "gpio", "hmac", "i2c", "i3c_part_primary", "i3c_part_secondary", "keymgr_dpe",
    "kmac", "lc_ctrl", "otbn", "otp_ctrl", "pinmux_jtag_breakout", "pinmux_part_primary",
    "pinmux_part_secondary", "pwrmgr", "rom_ctrl", "rram_ctrl", "rram_macro",
    "rstmgr_part_primary", "rstmgr_part_secondary", "rv_core_ibex", "rv_dm", "rv_timer",
    "rv_plic", "sensor_ctrl", "spi_device", "spi_host", "sram_ctrl", "sysrst_ctrl", "uart",
    "usbdev", "xbar_main", "xbar_peri",
)
# Blocks the generated testbench cannot drive yet.
EXCLUDED = {}
# RTL ports declared as unpacked arrays: name -> (element width, element count).
# Naja exposes them as one vector, element 0 of an ascending range most
# significant, which is the SV streaming order; the RTL bench packs them so.
UNPACKED_PORTS = {
    "rv_plic": {"irq_id_o": (8, 1)},
}
# Outputs that never toggle in the RTL trace at the default seed and cycle
# count, recorded as a baseline. Some are constant by design (RAM configuration,
# output enables, scan and analog pins); most need directed stimulus the
# random bench does not give (initialization handshakes, life-cycle and key
# sequencing, bus protocols). At the defaults any other quiet output fails the
# block, since it would match vacuously, and so does a listed output that
# toggles: shorten the list when the stimulus improves.
QUIET_OUTPUTS = {
    "adc_ctrl": (
        "wkup_req_o",
    ),
    "aes": (
        "idle_o", "input_ready_o", "output_valid_o",
    ),
    "alert_handler": (
        "crashdump_o", "esc_tx_o",
    ),
    "ast_part_primary": (
        "clk_src_io_o", "clk_src_sys_o", "clk_src_usb_o",
    ),
    "ast_part_secondary": (
        "ast2pad_t1_a_o", "ast2padmux_o", "clk_src_aon_o", "dft_scan_md_o", "flash_bist_en_o",
        "mem_cfg_o", "obs_ctrl_o", "otp_power_seq_h_o", "rstmgr_por_n_o", "scan_reset_n_o",
        "scan_shift_en_o", "usb_io_pu_cal_o",
    ),
    "cheriot_mem_sys": (
        "cored_tag_d2h_o", "intr_tbre_done_o", "tbre_tl_h_o",
    ),
    "edn": (
        "csrng_cmd_o", "edn_o",
    ),
    "entropy_src": (
        "entropy_src_hw_if_o",
    ),
    "hmac": (
        "idle_o",
    ),
    "i2c": (
        "cio_scl_o", "cio_sda_o", "lsio_trigger_o", "ram_cfg_o",
    ),
    "i3c_part_primary": (
        "cio_ctrl_sda_pu_en_o", "cio_ctrl_sda_pu_o", "cio_scl_en_o", "cio_scl_o", "cio_sda_en_o",
        "cio_sda_o", "ctrl_scl_pu_en_o", "dat_cfg_o", "dct_cfg_o", "ram_cfg_o",
    ),
    "i3c_part_secondary": (
        "rstdet_target_rst_o", "rstdet_wkup_req_o",
    ),
    "keymgr_dpe": (
        "aes_key_o", "edn_o", "hmac_key_o", "kmac_key_o", "kmac_sensitive_key_o", "otbn_app_o",
        "otbn_key_o", "otbn_sensitive_key_o",
    ),
    "kmac": (
        "en_masking_o", "entropy_o",
    ),
    "lc_ctrl": (
        "dmi_tl_o", "hw_rev_o", "kmac_data_o", "lc_check_byp_en_o", "lc_clk_byp_req_o",
        "lc_cpu_en_o", "lc_creator_seed_sw_rw_en_o", "lc_dft_en_o", "lc_hw_debug_en_o",
        "lc_iso_part_sw_rd_en_o", "lc_iso_part_sw_wr_en_o", "lc_keymgr_div_o", "lc_keymgr_en_o",
        "lc_nvm_debug_en_o", "lc_nvm_rma_req_o", "lc_nvm_rma_seed_o", "lc_otp_vendor_test_o",
        "lc_owner_seed_sw_rw_en_o", "lc_raw_test_rma_o", "lc_rma_state_o", "lc_seed_hw_rd_en_o",
        "strap_en_override_o",
    ),
    "otbn": (
        "edn_rnd_o", "otbn_otp_key_o", "ram_cfg_dmem_o", "ram_cfg_imem_o",
    ),
    "otp_ctrl": (
        "edn_o", "intr_otp_error_o", "intr_otp_operation_done_o", "keymgr_creator_root_key_o",
        "keymgr_creator_seed_o", "keymgr_field_entropy_o", "keymgr_owner_seed_o",
        "keymgr_secondary_root_key_o", "lc_otp_program_o", "nvm_otp_key_o", "otbn_otp_key_o",
        "otp_broadcast_o", "sram_otp_key_o",
    ),
    "pinmux_part_primary": (
        "dft_jtag_o", "pin_wkup_req_o", "rram_jtag_o", "rv_jtag_o",
    ),
    "pwrmgr": (
        "fetch_en_o",
    ),
    "rom_ctrl": (
        "pwrmgr_data_o", "rom_cfg_o",
    ),
    "rram_ctrl": (
        "intr_corr1_err_o", "intr_corr2_err_o", "intr_op_done_o", "intr_rd_full_o", "intr_rd_lvl_o",
        "intr_wr_empty_o", "intr_wr_lvl_o", "keymgr_creator_seed_o", "keymgr_owner_seed_o",
        "otp_key_o", "pwrmgr_o", "rma_ack_o", "rram_macro_o",
    ),
    "rram_macro": (
        "rram_analog_io",
    ),
    "rv_core_ibex": (
        "cheriot_ena_cmp_o", "cheriot_ena_memsys_o", "cheriot_ena_memsys_shadow_o", "cheriot_ena_o",
        "cored_tag_h2d_o", "icache_otp_key_o", "ram_cfg_icache_data_o", "ram_cfg_icache_tag_o",
        "rst_cpu_n_o",
    ),
    "rv_dm": (
        "dbg_tl_d_o", "debug_req_o", "dmactive_o", "ndmreset_req_o",
    ),
    "rv_timer": (
        "intr_timer_expired_hart0_timer0_o",
    ),
    "sensor_ctrl": (
        "cio_ast_debug_out_en_o",
    ),
    "spi_device": (
        "cio_sd_en_o", "racl_error_o", "ram_cfg_spi2sys_o", "ram_cfg_sys2spi_o",
    ),
    "spi_host": (
        "racl_error_o",
    ),
    "sram_ctrl": (
        "racl_error_o", "ram_cfg_o", "sram_otp_key_o", "sram_rerror_o",
    ),
    "sysrst_ctrl": (
        "cio_bat_disable_en_o", "cio_ec_rst_l_en_o", "cio_flash_wp_l_en_o", "cio_key0_out_en_o",
        "cio_key1_out_en_o", "cio_key2_out_en_o", "cio_pwrb_out_en_o", "cio_z3_wakeup_en_o",
        "rst_req_o", "wkup_req_o",
    ),
    "uart": (
        "cio_tx_en_o",
    ),
    "usbdev": (
        "intr_rx_bitstuff_err_o", "ram_cfg_o", "usb_ref_pulse_o", "usb_ref_val_o",
    ),
}
DEFAULT_CYCLES = 20000
DEFAULT_SEED = 1
# Register windows above the default 4 KiB TL-UL address range, so random
# requests also reach them: block -> base byte addresses.
TL_WINDOWS = {
    # IP, IE, threshold/claim-complete, MSIP and alert-test registers.
    "rv_plic": (0x1000, 0x2000, 0x200000, 0x4000000, 0x4004000),
}
# Pull-request selection: blocks that exposed frontend bugs, plus a small one.
SMOKE = ("kmac", "otp_ctrl", "rram_ctrl", "i3c_part_primary", "pinmux_part_primary", "uart")
# Output bits where Verilator 5.052, the reference simulator, deviates from the
# language semantics, so the RTL model is not a valid reference there.
REFERENCE_DEVIATIONS = {
    "otp_ctrl": {"otp_macro_o": (1 << 76, "Verilator misreads fields of a constant unpacked "
                                 "struct array indexed at runtime (PartInfo[part_idx].size)")},
    "rram_ctrl": {"otp_macro_o": (((1 << 48) - 1) << 22, "out-of-range indexed part-select "
                                  "reads past the 128-bit word: Verilator wraps the index, "
                                  "the LRM gives X")},
}
# Per-block lower bounds on the per-command timeout, in seconds. rom_ctrl's
# netlist model reads its ROM array bit by bit in one large function: building
# it takes about 10 minutes locally and over 30 on a hosted runner.
BLOCK_TIMEOUTS = {"rom_ctrl": 5400}
TL_WIDTH = 109  # $bits(tlul_pkg::tl_h2d_t), checked by the testbench
VERILATOR_FLAGS = ["--binary", "--timing", "-Wno-fatal", "-Wno-lint", "-Wno-style",
                   "-Wno-MULTIDRIVEN", "-Wno-UNOPTFLAT", "--x-assign", "0", "--x-initial", "0"]
# Verilator's preprocessor limits the tokens on one line.
MAX_LINE = 20000


# --- prepared source package -------------------------------------------------

def package_hashes(package):
    hashes = {}
    for path in sorted(package.rglob("*")):
        if path.is_symlink():
            raise ValueError(f"Prepared package must be self-contained: {path}")
        if path.is_file() and path != package / MANIFEST:
            with path.open("rb") as source:
                hashes[path.relative_to(package).as_posix()] = hashlib.file_digest(source, "sha256").hexdigest()
    return hashes


def write_manifest(package):
    manifest = dict(repository=REPOSITORY, revision=REVISION, core=CORE, target="syn",
                    fusesoc=FUSESOC_VERSION, edalize=EDALIZE_VERSION, files=package_hashes(package))
    manifest["SPDX-FileCopyrightText"] = "2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>"
    manifest["SPDX-License-Identifier"] = "Apache-2.0"
    (package / MANIFEST).write_text(json.dumps(manifest, indent=2) + "\n")


def filelist_entries(text):
    """Yield (kind, value) for each line: kind is define, incdir or source."""
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        if line.startswith("+define+"):
            yield "define", line[len("+define+"):]
        elif line.startswith("+incdir+"):
            yield "incdir", line[len("+incdir+"):]
        elif line.startswith(("+", "-")):
            raise ValueError(f"Unsupported file list option: {line}")
        else:
            yield "source", line


def checked_filelist(text):
    """The fusesoc command file, which must only name paths inside src/."""
    lines = []
    for kind, value in filelist_entries(text):
        if kind != "define":
            parts = Path(value).parts
            if Path(value).is_absolute() or not parts or parts[0] != "src" or ".." in parts:
                raise ValueError(f"File list path outside the generated tree: {value}")
        lines.append(f"+{kind}+{value}" if kind != "source" else value)
    return "\n".join(lines) + "\n"


def absolute_filelist(package, defines=()):
    """The package file list with absolute paths, plus extra defines first."""
    lines = [f"+define+{define}" for define in defines]
    for kind, value in filelist_entries((package / FILELIST).read_text()):
        if kind == "define":
            lines.append(f"+define+{value}")
        else:
            path = (package / value).resolve()
            lines.append(f"+incdir+{path}" if kind == "incdir" else str(path))
    return "\n".join(lines) + "\n"


def validate_package(package):
    if not (package / MANIFEST).is_file():
        raise ValueError(f"Missing pinned-source manifest for {REVISION}: {package}")
    manifest = json.loads((package / MANIFEST).read_text())
    if (manifest.get("repository") != REPOSITORY or manifest.get("revision") != REVISION
            or manifest.get("core") != CORE or manifest.get("fusesoc") != FUSESOC_VERSION
            or manifest.get("edalize") != EDALIZE_VERSION):
        raise ValueError(f"Prepared package does not match pinned OpenTitan revision {REVISION}")
    if manifest.get("files") != package_hashes(package):
        raise ValueError(f"Prepared package SHA-256 manifest mismatch: {package}")
    for kind, value in filelist_entries((package / FILELIST).read_text()):
        if kind != "define" and not (package / value).exists():
            raise ValueError(f"Missing file list entry: {value}")
    return package


def fusesoc_version(fusesoc):
    return subprocess.check_output([fusesoc, "--version"], text=True).strip()


def prepare(cache=DEFAULT_CACHE, fusesoc="fusesoc"):
    cache = cache.resolve()
    package = cache / PACKAGE
    if package.exists():
        return validate_package(package)
    found = shutil.which(fusesoc)
    if not found:
        raise RuntimeError(f"Preparing OpenTitan sources requires fusesoc {FUSESOC_VERSION} "
                           f"and edalize {EDALIZE_VERSION}; use --archive or --package otherwise")
    if fusesoc_version(found) != FUSESOC_VERSION:
        raise RuntimeError(f"fusesoc {FUSESOC_VERSION} is required, found {fusesoc_version(found)}")
    cache.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="opentitan-source-", dir=cache) as temporary:
        checkout = Path(temporary) / "checkout"
        build = Path(temporary) / "build"
        subprocess.run(["git", "init", "-q", str(checkout)], check=True)
        subprocess.run(["git", "-C", str(checkout), "fetch", "-q", "--depth", "1", REPOSITORY, REVISION], check=True)
        subprocess.run(["git", "-C", str(checkout), "checkout", "-q", "--detach", "FETCH_HEAD"], check=True)
        actual = subprocess.check_output(["git", "-C", str(checkout), "rev-parse", "HEAD"], text=True).strip()
        if actual != REVISION:
            raise ValueError(f"OpenTitan checkout mismatch: expected {REVISION}, got {actual}")
        subprocess.run([found, "--cores-root", ".", "run", "--target=syn", "--tool=vcs", "--setup",
                        "--build-root", str(build), CORE], cwd=checkout, check=True)
        work = build / f"{CORE.replace(':', '_')}_0.1" / "syn-vcs"
        prepared = Path(temporary) / PACKAGE
        prepared.mkdir()
        shutil.copytree(work / "src", prepared / "src", symlinks=False)
        shutil.copy2(checkout / "LICENSE", prepared / "LICENSE")
        # The fusesoc command file lists paths relative to the work directory.
        command_file = work / f"{CORE.replace(':', '_')}_0.1.scr"
        (prepared / FILELIST).write_text(checked_filelist(command_file.read_text()))
        write_manifest(prepared)
        validate_package(prepared)
        try:
            prepared.rename(package)
        except OSError:
            if not package.exists():
                raise
            validate_package(package)
    return package


def unpack(archive, destination):
    with tarfile.open(archive) as source:
        source.extractall(destination, filter="data")
    return validate_package(destination / PACKAGE)


# --- diagnostics and baselines -----------------------------------------------

def parse_diagnostics(text):
    status = re.search(r"^summary\.status=(\w+)", text, re.MULTILINE)
    naja = {}
    for stage, severity, code in re.findall(
            r'^diagnostic stage="(naja[\w]*)" severity="(\w+)" code="(\w+)"', text, re.MULTILINE):
        naja.setdefault(code, dict(stage=stage, severity=severity, count=0))["count"] += 1
    return dict(status=status.group(1) if status else None, naja=naja,
                errors=len(re.findall(r'severity="(error|fatal)"', text)))


def diagnostics_problems(parsed, expected_warnings=None):
    """Problems in a parsed report; expected_warnings, when given, must match exactly."""
    problems = []
    if parsed["status"] != "success":
        problems.append(f"diagnostics status is {parsed['status']}")
    if parsed["errors"]:
        problems.append(f"{parsed['errors']} error diagnostics")
    unsupported = sorted(code for code, entry in parsed["naja"].items()
                         if entry["stage"].startswith("naja_unsupported"))
    if unsupported:
        problems.append(f"unsupported constructs: {unsupported}")
    if expected_warnings is not None:
        actual = {code: entry["count"] for code, entry in parsed["naja"].items()
                  if not entry["stage"].startswith("naja_unsupported")}
        if actual != expected_warnings:
            problems.append(f"naja warnings {actual} differ from the baseline {expected_warnings}")
    return problems


def xz_problems(fanout):
    problems = []
    for entry in fanout:
        if entry["kind"] == "X":
            problems.append(f"constant X reaches {entry['model']}.{entry['term']} in {entry['design']}")
        elif not ALLOWED_Z_DESIGNS.match(entry["design"]):
            problems.append(f"constant Z reaches {entry['model']}.{entry['term']} in {entry['design']}")
    return problems


# --- workers (run in isolated processes) ---------------------------------------

def load(top_name, flist, artifacts):
    from najaeda import netlist

    return netlist.load_system_verilog([], config=netlist.SystemVerilogConfig(
        top=top_name, flist=str(flist), diagnostics_report_path=str(artifacts / "diagnostics.log"),
        frontend_options={"slang": SLANG_ARGS}))


def constant_xz_fanout():
    from najaeda import naja

    counts = {}
    for library in naja.NLUniverse.get().getTopDB().getLibraries():
        for design in library.getSNLDesigns():
            if design.isPrimitive():
                continue
            for net in design.getNets():
                for bit in (net.getBits() if hasattr(net, "getBits") else [net]):
                    kind = "X" if bit.isConstantX() else "Z" if bit.isConstantZ() else None
                    if kind is None:
                        continue
                    for component in bit.getComponents():
                        if isinstance(component, naja.SNLInstTerm):
                            key = (design.getName(), kind, component.getInstance().getModel().getName(),
                                   component.getBitTerm().getName())
                        else:
                            key = (design.getName(), kind, "<port>", component.getName())
                        counts[key] = counts.get(key, 0) + 1
    return [dict(design=d, kind=k, model=m, term=t, count=c) for (d, k, m, t), c in sorted(counts.items())]


def chip_worker(flist, artifacts):
    start = time.monotonic()
    top = load(CHIP_TOP, flist, artifacts)
    stats = dict(top=top.get_name(), top_terms=top.count_terms(),
                 top_instances=top.count_child_instances(), load_seconds=time.monotonic() - start)
    if stats["top"] != CHIP_TOP or not stats["top_terms"]:
        raise RuntimeError("Missing or unexpected top-level interface")
    (artifacts / "xz-fanout.json").write_text(json.dumps(constant_xz_fanout(), indent=2) + "\n")
    (artifacts / "design-stats.json").write_text(json.dumps(stats, indent=2) + "\n")


def block_worker(top_name, flist, artifacts):
    start = time.monotonic()
    top = load(top_name, flist, artifacts)
    loaded = time.monotonic()
    dump = artifacts / "netlist.v"
    top.dump_gate_level_verilog(str(dump))
    text = dump.read_text()
    if any(len(line) > MAX_LINE for line in text.splitlines()):
        dump.write_text("\n".join(line if len(line) <= MAX_LINE else line.replace(", ", ",\n")
                                  for line in text.splitlines()) + "\n")
    ports = [dict(name=term.get_name(), direction=str(term.get_direction()).split(".")[-1].lower(),
                  width=term.get_width()) for term in top.get_terms()]
    (artifacts / "ports.json").write_text(json.dumps(ports, indent=2) + "\n")
    (artifacts / "design-stats.json").write_text(json.dumps(dict(
        top=top.get_name(), load_seconds=loaded - start,
        dump_seconds=time.monotonic() - loaded), indent=2) + "\n")


# --- block testbench and comparison --------------------------------------------

def classify_ports(ports):
    def is_input(port):
        return port["direction"] == "input"
    clocks = [p["name"] for p in ports if is_input(p) and re.match(r"^clk\w*_i$", p["name"])]
    resets = [p["name"] for p in ports if is_input(p) and re.match(r"^rst\w*_ni$", p["name"])]
    tl = [p["name"] for p in ports if is_input(p) and p["width"] == TL_WIDTH
          and re.match(r"^tl\w*_i$", p["name"])]
    special = set(clocks) | set(resets) | set(tl)
    inputs = [(p["name"], p["width"]) for p in ports if is_input(p) and p["name"] not in special]
    # Inout ports are left undriven and sampled like outputs.
    outputs = [(p["name"], p["width"]) for p in ports if not is_input(p)]
    return dict(clocks=clocks, resets=resets, tl=tl, inputs=inputs, outputs=outputs)


def testbench(top, ports, cycles, seed, unpacked=None, windows=()):
    """Return the bench; unpacked gives the RTL's unpacked-array port shapes,
    windows extra register base addresses for the random TL-UL requests."""
    classes = classify_ports(ports)
    unpacked = unpacked or {}
    window = ""
    if windows:
        window = f"\n    if (rnd() % 2 == 0) case (rnd() % {len(windows)})"
        window += "".join(f"\n      {index}: t.a_address = 32'h{base:x} + 32'((rnd() % 64) << 2);"
                          for index, base in enumerate(windows))
        window += "\n      default: ;\n    endcase"
    widths = {p["name"]: p["width"] for p in ports}
    for name, (element, count) in unpacked.items():
        if widths.get(name) != element * count:
            raise ValueError(f"unpacked port {name}: {count} x {element} bits does not match "
                             f"the netlist width {widths.get(name)}")
        if name not in dict(classes["outputs"]):
            raise ValueError(f"unpacked port {name} must be an output")

    def random_value(name, width):
        words = ", ".join(["rnd()"] * ((width + 31) // 32))
        return f"{name} = {width}'({{{words}}});"
    decl = "\n".join(f"  {'wire' if p['direction'] == 'inout' else 'logic'} [{p['width'] - 1}:0] {p['name']};"
                     for p in ports)
    for name, (element, count) in unpacked.items():
        decl += (f"\n  logic [{element - 1}:0] {name}__unpacked [{count}];"
                 f"\n  assign {name} = {{>>{{{name}__unpacked}}}};")
    init = [f"    {random_value(n, w)}" for n, w in classes["inputs"]]
    init += [f"    {n} = '0;" for n in classes["tl"]]
    drive = [f"      if (rnd() % 32 == 0) {random_value(n, w)}" for n, w in classes["inputs"]]
    drive += [f"      {n} = tl_req();" for n in classes["tl"]]
    show = [f'      $display("%0d {n}=%h", cyc, {n});' for n, _ in classes["outputs"]]
    connections = ", ".join(f".{p['name']}({p['name']}{'__unpacked' if p['name'] in unpacked else ''})"
                            for p in ports)
    return f"""module tb;
{decl}
  logic clk = 0, rst_n = 0;
  longint unsigned rng_state = 64'h9e3779b97f4a7c15 ^ 64'd{seed};
  // Self-contained generator: the stream must not depend on simulator options.
  function automatic int unsigned rnd();
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 7; rng_state ^= rng_state << 17;
    return rng_state[31:0];
  endfunction
  // TL-UL request: mostly legal, some malformed, rare integrity errors.
  function automatic tlul_pkg::tl_h2d_t tl_req();
    tlul_pkg::tl_h2d_t t;
    int unsigned k = rnd() % 4;
    t = '0;
    t.a_valid = (rnd() % 3) != 0;
    t.a_opcode = k == 0 ? tlul_pkg::PutFullData : k == 1 ? tlul_pkg::PutPartialData : tlul_pkg::Get;
    t.a_size = 2'd2;
    t.a_mask = (k == 1) ? 4'(rnd()) : 4'hf;
    t.a_source = 8'(rnd());
    t.a_address = 32'(((rnd() % 4) == 0 ? (rnd() % 1024) : (rnd() % 64)) << 2);{window}
    t.a_data = rnd();
    if (rnd() % 8 == 0) begin
      t.a_size = 2'(rnd()); t.a_mask = 4'(rnd()); t.a_param = 3'(rnd());
      t.a_address[1:0] = 2'(rnd()); if (rnd() % 2) t.a_opcode = tlul_pkg::tl_a_op_e'(3'(rnd()));
    end
    t.a_user.instr_type = (rnd() % 16 == 0) ? prim_mubi_pkg::mubi4_t'(4'(rnd())) : prim_mubi_pkg::MuBi4False;
    t.a_user.cmd_intg = tlul_pkg::get_cmd_intg(t);
    t.a_user.data_intg = tlul_pkg::get_data_intg(t.a_data);
    if (rnd() % 64 == 0) t.a_user.cmd_intg ^= 7'(1 << (rnd() % 7));
    if (rnd() % 64 == 0) t.a_user.data_intg ^= 7'(1 << (rnd() % 7));
    t.d_ready = 1'b1;
    return t;
  endfunction
  always #5 clk = ~clk;
{chr(10).join(f"  assign {c} = clk;" for c in classes["clocks"])}
{chr(10).join(f"  assign {r} = rst_n;" for r in classes["resets"])}
  {top} dut({connections});
  int cyc;
  initial if ($bits(tlul_pkg::tl_h2d_t) != {TL_WIDTH}) $fatal(1, "unexpected tl_h2d_t width");
  initial begin
{chr(10).join(init)}
    #22 rst_n = 1;
    for (cyc = 0; cyc < {cycles}; cyc++) begin
      @(negedge clk);
{chr(10).join(show)}
      if (cyc % 997 == 500) begin #1 rst_n = 0; #2 rst_n = 1; end
{chr(10).join(drive)}
    end
    $finish;
  end
endmodule
"""


def sample_lines(text):
    return [line for line in text.splitlines() if re.match(r"^\d+ \w+=", line)]


def toggle_activity(samples, outputs):
    """Per output, the number of bits that take both values in the trace."""
    first, changed = {}, {name: 0 for name, _ in outputs}
    for line in samples:
        name, value = line.split(" ", 1)[1].split("=", 1)
        if name not in changed or not all(c in "0123456789abcdef" for c in value):
            continue
        value = int(value, 16)
        changed[name] |= value ^ first.setdefault(name, value)
    return {name: bin(changed[name]).count("1") for name, _ in outputs}


def activity_problems(activity, quiet):
    """Outputs that never toggle outside the baseline, then baseline outputs that do."""
    silent = sorted(name for name, bits in activity.items() if bits == 0 and name not in quiet)
    stale = sorted(name for name in quiet if activity.get(name, 0) or name not in activity)
    return silent, stale


def compare(reference, candidate, expected_lines, deviations=None):
    """Compare two simulation traces; deviations maps output -> ignored-bit mask."""
    deviations = deviations or {}
    mismatches, masked, outputs, examples = 0, 0, set(), []
    for ref, cand in zip(reference, candidate):
        if ref == cand:
            continue
        cycle, assignment = ref.split(" ", 1)
        name, ref_value = assignment.split("=", 1)
        cand_name, cand_value = cand.split(" ", 1)[1].split("=", 1)
        mask = deviations.get(name, 0)
        if cand_name == name and mask and all(c in "0123456789abcdef" for c in ref_value + cand_value):
            if (int(ref_value, 16) ^ int(cand_value, 16)) & ~mask == 0:
                masked += 1
                continue
        mismatches += 1
        outputs.add(name)
        if len(examples) < 3:
            examples.append(f"cycle {cycle} {name}: rtl={ref_value[:64]} naja={cand_value[:64]}")
    complete = len(reference) == len(candidate) == expected_lines
    return dict(passed=complete and not mismatches, complete=complete,
                lines=[len(reference), len(candidate)], expected_lines=expected_lines,
                mismatches=mismatches, masked_reference_deviations=masked,
                mismatching_outputs=sorted(outputs), first_mismatches=examples)


def run_command(command, timeout, **kwargs):
    # Verilator's launcher spawns children; bound the entire invocation.
    with subprocess.Popen(command, start_new_session=True, **kwargs) as process:
        try:
            return subprocess.CompletedProcess(command, process.wait(timeout=timeout))
        except subprocess.TimeoutExpired:
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            process.wait()
            raise


def verilate(directory, sources, bench, timeout, jobs):
    directory.mkdir(parents=True, exist_ok=True)
    (directory / "tb.sv").write_text(bench)
    command = ["verilator", *VERILATOR_FLAGS, "-j", str(jobs), "--top-module", "tb",
               "-Mdir", str(directory / "obj"), "-o", "sim", *sources, str(directory / "tb.sv")]
    for name, step in (("build.log", command), ("sim.log", [str(directory / "obj" / "sim")])):
        with (directory / name).open("w") as log:
            try:
                if run_command(step, timeout, stdout=log, stderr=subprocess.STDOUT).returncode:
                    return None
            except subprocess.TimeoutExpired:
                log.write(f"\nopentitan_regress: killed after the {timeout} s timeout\n")
                return None
    return sample_lines((directory / "sim.log").read_text())


def spawn_worker(kind, top, flist, artifacts, najaeda_path, timeout):
    command = [sys.executable, str(Path(__file__).resolve()), "--worker", kind, "--top", top,
               "--flist", str(flist), "--output", str(artifacts)]
    env = dict(os.environ, PYTHONPATH=str(najaeda_path))
    with (artifacts / "load.log").open("w") as log:
        try:
            return run_command(command, timeout, env=env, stdout=log,
                               stderr=subprocess.STDOUT).returncode == 0
        except subprocess.TimeoutExpired:
            return False


def reset_artifacts(artifacts, names):
    artifacts.mkdir(parents=True, exist_ok=True)
    # Never let stale products from an earlier run satisfy this run.
    for name in names:
        path = artifacts / name
        if path.is_dir():
            shutil.rmtree(path)
        else:
            path.unlink(missing_ok=True)


def run_chip(package, artifacts, najaeda_path, timeout):
    reset_artifacts(artifacts, ("diagnostics.log", "xz-fanout.json", "design-stats.json",
                                "load.log", "summary.json", "chip.f"))
    flist = artifacts / "chip.f"
    flist.write_text(absolute_filelist(package))
    record = dict(stage="chip", top=CHIP_TOP)
    start = time.monotonic()
    loaded = spawn_worker("chip", CHIP_TOP, flist, artifacts, najaeda_path, timeout)
    record["seconds"] = round(time.monotonic() - start, 3)
    problems = []
    if not loaded or not (artifacts / "design-stats.json").is_file():
        problems.append("load failed or timed out; see load.log")
    else:
        record["design_stats"] = json.loads((artifacts / "design-stats.json").read_text())
        parsed = parse_diagnostics((artifacts / "diagnostics.log").read_text())
        record["naja_diagnostics"] = {code: entry["count"] for code, entry in parsed["naja"].items()}
        problems += diagnostics_problems(parsed, CHIP_WARNINGS)
        fanout = json.loads((artifacts / "xz-fanout.json").read_text())
        record["constant_xz_fanout"] = sum(entry["count"] for entry in fanout)
        problems += xz_problems(fanout)
    record.update(status="passed" if not problems else "failed", problems=problems)
    (artifacts / "summary.json").write_text(json.dumps(record, indent=2) + "\n")
    return record


def run_block(package, block, artifacts, najaeda_path, timeout, cycles, seed, jobs):
    reset_artifacts(artifacts, ("diagnostics.log", "netlist.v", "naja_primitives.v", "ports.json",
                                "design-stats.json", "load.log", "summary.json", "rtl", "naja",
                                "rtl.f", "naja.f"))
    timeout = max(timeout, BLOCK_TIMEOUTS.get(block, 0))
    record = dict(stage="blocks", top=block, cycles=cycles, seed=seed, timeout=timeout)
    (artifacts / "rtl.f").write_text(absolute_filelist(package))
    # Verilator defines VERILATOR; give Naja the same preprocessed source.
    (artifacts / "naja.f").write_text(absolute_filelist(package, defines=("VERILATOR",)))
    start = time.monotonic()
    problems = []
    if not spawn_worker("block", block, artifacts / "naja.f", artifacts, najaeda_path, timeout) \
            or not (artifacts / "ports.json").is_file():
        problems.append("load or dump failed; see load.log")
    else:
        record["design_stats"] = json.loads((artifacts / "design-stats.json").read_text())
        parsed = parse_diagnostics((artifacts / "diagnostics.log").read_text())
        record["naja_diagnostics"] = {code: entry["count"] for code, entry in parsed["naja"].items()}
        problems += diagnostics_problems(parsed)
    if not problems:
        ports = json.loads((artifacts / "ports.json").read_text())
        windows = TL_WINDOWS.get(block, ())
        bench = testbench(block, ports, cycles, seed, windows=windows)
        rtl_bench = testbench(block, ports, cycles, seed, UNPACKED_PORTS.get(block), windows)
        outputs = classify_ports(ports)["outputs"]
        rtl = verilate(artifacts / "rtl", ["-f", str(artifacts / "rtl.f")], rtl_bench, timeout,
                       jobs)
        package_files = [value for kind, value in filelist_entries((artifacts / "rtl.f").read_text())
                         if kind == "source" and value.endswith("_pkg.sv")]
        includes = [f"+incdir+{value}" for kind, value in
                    filelist_entries((artifacts / "rtl.f").read_text()) if kind == "incdir"]
        primitives = [str(artifacts / "naja_primitives.v")] if (artifacts / "naja_primitives.v").is_file() else []
        naja = verilate(artifacts / "naja", [*includes, *package_files, str(artifacts / "netlist.v"),
                                              *primitives], bench, timeout, jobs) if rtl is not None else None
        if rtl is None:
            problems.append("RTL model build or simulation failed; see rtl/build.log and rtl/sim.log")
        elif naja is None:
            problems.append("netlist model build or simulation failed; see naja/build.log and naja/sim.log")
        else:
            deviations = {name: mask for name, (mask, _) in REFERENCE_DEVIATIONS.get(block, {}).items()}
            result = compare(rtl, naja, cycles * len(outputs), deviations)
            record["comparison"] = result
            record["output_bits"] = sum(width for _, width in outputs)
            activity = toggle_activity(rtl, outputs)
            silent, stale = activity_problems(activity, QUIET_OUTPUTS.get(block, ()))
            record["toggled_output_bits"] = sum(activity.values())
            record["toggled_bits_per_output"] = activity
            record.update(quiet_outputs=silent, stale_quiet_outputs=stale)
            # The baseline holds for the default stimulus only.
            if cycles == DEFAULT_CYCLES and seed == DEFAULT_SEED:
                if silent:
                    problems.append(f"outputs never toggle in the RTL trace: {silent}")
                if stale:
                    problems.append(f"QUIET_OUTPUTS entries now toggle or no longer exist, "
                                    f"remove them: {stale}")
            if not result["passed"]:
                problems.append(f"{result['mismatches']} mismatching samples on "
                                f"{result['mismatching_outputs']}" if result["complete"] else
                                f"incomplete traces {result['lines']} for {result['expected_lines']}")
    record["seconds"] = round(time.monotonic() - start, 3)
    record.update(status="passed" if not problems else "failed", problems=problems)
    (artifacts / "summary.json").write_text(json.dumps(record, indent=2) + "\n")
    return record


def select_blocks(names, all_blocks, shard):
    selected = list(BLOCKS) if all_blocks else list(dict.fromkeys(names or SMOKE))
    unknown = [name for name in selected if name not in BLOCKS]
    if unknown:
        raise ValueError(f"Unknown or excluded blocks {unknown}; excluded: {EXCLUDED}")
    if shard:
        index, count = shard
        selected = selected[index::count]
    return selected


def parse_shard(text):
    match = re.fullmatch(r"(\d+)/(\d+)", text)
    if not match or not 0 <= int(match.group(1)) < int(match.group(2)):
        raise argparse.ArgumentTypeError("--shard expects INDEX/COUNT with 0 <= INDEX < COUNT")
    return int(match.group(1)), int(match.group(2))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    inputs = parser.add_mutually_exclusive_group()
    inputs.add_argument("--archive", type=Path, help="Use a prepared archive (pinned source manifest verified)")
    inputs.add_argument("--package", type=Path, help="Use a prepared directory (pinned source manifest verified)")
    parser.add_argument("--cache", type=Path, default=DEFAULT_CACHE, help="Cache prepared packages by pinned revision")
    parser.add_argument("--fusesoc", default="fusesoc", help=f"fusesoc {FUSESOC_VERSION} executable for preparation")
    parser.add_argument("--prepare-only", action="store_true", help="Prepare/validate inputs without loading Naja")
    parser.add_argument("--stage", choices=("chip", "blocks", "all"), default="all")
    parser.add_argument("--block", action="append", help="Block to co-simulate, repeatable; defaults to the smoke selection")
    parser.add_argument("--all-blocks", action="store_true", help="Co-simulate every supported block")
    parser.add_argument("--shard", type=parse_shard, help="Run only selected blocks INDEX::COUNT")
    parser.add_argument("--cycles", type=int, default=DEFAULT_CYCLES)
    parser.add_argument("--seed", type=int, default=DEFAULT_SEED)
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 1, help="Verilator build jobs")
    parser.add_argument("--timeout", type=int, default=1800, help="Wall-clock limit per load, build or simulation in seconds")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--najaeda-path", type=Path, default=ROOT / "build/test/najaeda")
    parser.add_argument("--worker", choices=("chip", "block"), help=argparse.SUPPRESS)
    parser.add_argument("--top", help=argparse.SUPPRESS)
    parser.add_argument("--flist", type=Path, help=argparse.SUPPRESS)
    args = parser.parse_args()
    args.output = args.output.resolve()
    if args.worker:
        (chip_worker(args.flist, args.output) if args.worker == "chip"
         else block_worker(args.top, args.flist, args.output))
        return 0
    if args.timeout <= 0 or args.cycles <= 0 or (args.all_blocks and args.block):
        parser.error("--timeout and --cycles must be positive; --all-blocks and --block are exclusive")
    try:
        blocks = select_blocks(args.block, args.all_blocks, args.shard) if args.stage != "chip" else []
    except ValueError as error:
        parser.error(str(error))
    if args.stage != "chip" and not args.prepare_only and not shutil.which("verilator"):
        parser.error("verilator must be on PATH for the blocks stage")
    args.output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="opentitan-rtl-", dir=args.output) as tmp:
        package = (unpack(args.archive, Path(tmp)) if args.archive else
                   validate_package(args.package.resolve()) if args.package else
                   prepare(args.cache, args.fusesoc))
        if args.prepare_only:
            print(package)
            return 0
        summary = dict(repository=REPOSITORY, revision=REVISION, core=CORE,
                       manifest_sha256=hashlib.sha256((package / MANIFEST).read_bytes()).hexdigest(),
                       stage=args.stage, blocks=blocks, excluded=EXCLUDED, results=[])
        if shutil.which("verilator"):
            summary["verilator"] = subprocess.run(["verilator", "--version"], capture_output=True,
                                                  text=True).stdout.strip()

        def record(result):
            summary["results"].append(result)
            (args.output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
            detail = "; ".join(result["problems"])
            print(f"{result['top']}: {result['status']} ({result['seconds']:.1f}s){' - ' + detail if detail else ''}",
                  flush=True)
        if args.stage in ("chip", "all"):
            record(run_chip(package, args.output / "chip", args.najaeda_path.resolve(), args.timeout))
        for block in blocks:
            try:
                result = run_block(package, block, args.output / "blocks" / block,
                                   args.najaeda_path.resolve(), args.timeout, args.cycles, args.seed,
                                   args.jobs)
            except Exception as error:  # one broken block must not stop the others
                result = dict(stage="blocks", top=block, status="failed", seconds=0.0,
                              problems=[f"runner error: {type(error).__name__}: {error}"])
            record(result)
    return int(any(result["status"] != "passed" for result in summary["results"]))


if __name__ == "__main__":
    sys.exit(main())
