# SPDX-FileCopyrightText: 2026 The Naja authors
# <https://github.com/najaeda/naja/blob/main/AUTHORS>
#
# SPDX-License-Identifier: Apache-2.0

import io
import logging
import os
import re
import subprocess
import sys
import tempfile
import textwrap
import unittest
from unittest import mock

from najaeda import naja
from najaeda import _logging


class NajaedaLoggingTest(unittest.TestCase):
    def setUp(self):
        test_dir = os.environ["NAJAEDA_TEST_PATH"]
        self.log_path = os.path.join(test_dir, "najaeda_native_logging.log")
        if os.path.exists(self.log_path):
            os.remove(self.log_path)
        naja.clearLogSinks()
        naja.addLogFile(self.log_path)
        naja.setLogLevel("debug")

    def tearDown(self):
        naja.clearLogSinks()
        naja.setLogLevel("info")

    def test_package_records_use_native_logger_without_root_duplication(self):
        root_output = io.StringIO()
        root_handler = logging.StreamHandler(root_output)
        root_logger = logging.getLogger()
        root_logger.addHandler(root_handler)
        try:
            logger = logging.getLogger("najaeda.test.forwarding")
            logger.info("python info through native logger")
            logger.warning("python warning through native logger")
            logger.error("python error through native logger")
        finally:
            root_logger.removeHandler(root_handler)

        # Closing the file sink flushes it before inspection.
        naja.clearLogSinks()
        with open(self.log_path, "r", encoding="utf-8") as log_file:
            contents = log_file.read()

        self.assertEqual("", root_output.getvalue())
        self.assertRegex(
            contents,
            re.compile(
                r"\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2},\d{3} "
                r"\[naja\] \[info\] python info through native logger"
            ),
        )
        self.assertIn("[warning] python warning through native logger", contents)
        self.assertIn("[error] python error through native logger", contents)

    def test_console_follows_stdout_redirection(self):
        # Isolate OS stdout changes from the test runner's own capture handles.
        script = textwrap.dedent(r"""
            import os
            from pathlib import Path
            import sys

            if sys.platform == "win32":
                import ctypes
                from ctypes import wintypes
                import msvcrt

                kernel = ctypes.WinDLL("kernel32", use_last_error=True)
                kernel.GetStdHandle.argtypes = [wintypes.DWORD]
                kernel.GetStdHandle.restype = wintypes.HANDLE
                kernel.SetStdHandle.argtypes = [wintypes.DWORD, wintypes.HANDLE]
                kernel.SetStdHandle.restype = wintypes.BOOL
                stdout_id = wintypes.DWORD(-11)
                original = kernel.GetStdHandle(stdout_id)

                def redirect(file):
                    if not kernel.SetStdHandle(stdout_id, msvcrt.get_osfhandle(file.fileno())):
                        raise ctypes.WinError(ctypes.get_last_error())

                def restore():
                    if not kernel.SetStdHandle(stdout_id, original):
                        raise ctypes.WinError(ctypes.get_last_error())
            else:
                original = os.dup(1)

                def redirect(file):
                    os.dup2(file.fileno(), 1)

                def restore():
                    os.dup2(original, 1)
                    os.close(original)

            directory = Path(sys.argv[1])
            source = directory / "input.vhd"
            report = directory / "diagnostics.log"
            source.write_text("entity e is port(y : out bit); end; "
                              "architecture rtl of e is begin assert false; "
                              "assert false; y <= '1'; end;", encoding="utf-8")
            try:
                with (directory / "first.log").open("wb") as first, \
                     (directory / "second.log").open("wb") as second:
                    redirect(first)
                    from najaeda import naja, netlist
                    if sys.argv[2] == "clear":
                        naja.clearLogSinks()
                    elif sys.argv[2] == "enable":
                        naja.set_console_logging(False)
                        naja.set_console_logging(True)
                    naja.setLogLevel("warning")
                    naja.log("warning", "first destination")
                    redirect(second)
                    naja.log("warning", "second destination")
                    # Match capture teardown: retire the original handle before
                    # opening the diagnostics report, which may reuse its value.
                    first.close()
                    netlist.load_vhdl(source, diagnostics_report_path=report)
            finally:
                restore()

            first = (directory / "first.log").read_bytes()
            second = (directory / "second.log").read_bytes()
            diagnostics = report.read_bytes()
            assert b"first destination" in first, first
            assert b"second destination" not in first, first
            assert b"second destination" in second, second
            assert second.count(b"[ignored-assertion]") == 1, second
            assert diagnostics.startswith(b"=== Naja VHDL Diagnostics ==="), diagnostics
            assert diagnostics.count(b"[ignored-assertion]") == 2, diagnostics
        """)
        for configuration in ("initial", "clear", "enable"):
            with self.subTest(configuration=configuration), tempfile.TemporaryDirectory() as directory:
                result = subprocess.run(
                    [sys.executable, "-c", script, directory, configuration],
                    capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_forward_native_logging_without_echo(self):
        from najaeda import forward_native_logging
        logger = logging.getLogger("najaeda.native")
        record = logging.LogRecord("najaeda.native", logging.WARNING, "", 0, "native", (), None)
        with (
            mock.patch.object(logger, "handle", wraps=logger.handle) as receive,
            mock.patch.object(naja, "log", wraps=naja.log) as send,
        ):
            handle = forward_native_logging("warning")
            try:
                # Exercise the helper using a real native loader message.
                import pathlib
                import tempfile
                db = naja.NLDB.create(naja.NLUniverse.create())
                try:
                    with tempfile.TemporaryDirectory() as directory:
                        source = pathlib.Path(directory) / "sample.sv"
                        source.write_text("module sample(output [2:0] q); assign q = 5'b10101; endmodule")
                        db.loadSystemVerilog([str(source)], diagnostics_report_path=None)
                finally:
                    naja.NLUniverse.get().destroy()
                send.assert_not_called()
                self.assertTrue(receive.call_count)
                records = [call.args[0] for call in receive.call_args_list]
                self.assertTrue(all(r.levelno == logging.WARNING for r in records))
                self.assertTrue(all(r._naja_native_record for r in records))
            finally:
                naja.remove_log_callback(handle)
        record._naja_native_record = True
        with mock.patch.object(naja, "log") as send:
            _logging.NativeLogHandler().emit(record)
            send.assert_not_called()

    def test_native_level_extremes(self):
        self.assertEqual("critical", _logging._native_level(logging.CRITICAL))
        self.assertEqual("debug", _logging._native_level(logging.DEBUG))

    def test_native_handler_reports_emit_failure(self):
        handler = _logging.NativeLogHandler()
        record = logging.LogRecord(
            "najaeda.test", logging.INFO, __file__, 1, "message", (), None
        )
        with (
            mock.patch.object(_logging.naja, "log", side_effect=RuntimeError("failure")),
            mock.patch.object(handler, "handleError") as handle_error,
        ):
            handler.emit(record)

        handle_error.assert_called_once_with(record)


if __name__ == "__main__":
    unittest.main()
