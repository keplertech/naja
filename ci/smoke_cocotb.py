#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0
"""Check that Icarus embeds the selected cocotb Python and runs a real test."""

import os
from pathlib import Path
import sys
import tempfile
import xml.etree.ElementTree as ET

from cocotb_tools.runner import get_runner


def main():
    # Match the Borg adapter: configure cocotb from this Python installation.
    for key in ('PYTHONHOME', 'PYTHONEXECUTABLE', '__PYVENV_LAUNCHER__'):
        os.environ.pop(key, None)
    with tempfile.TemporaryDirectory(prefix='naja-cocotb-smoke-') as directory:
        work = Path(directory)
        source = work / 'smoke.sv'
        source.write_text('''\
// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0
`timescale 1ns/1ps
module smoke(output wire y);
  assign y = 1'b1;
endmodule
''')
        (work / 'test_runtime.py').write_text('''\
# SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
# SPDX-License-Identifier: Apache-2.0
import encodings
import os
import sys
import cocotb
from cocotb.triggers import Timer

@cocotb.test()
async def embedded_python(dut):
    assert sys.base_prefix == os.environ['NAJA_COCOTB_EXPECTED_PREFIX']
    assert sys.executable == os.environ['NAJA_COCOTB_EXPECTED_EXECUTABLE']
    await Timer(1, unit='ns')
    assert int(dut.y.value) == 1
''')
        runner = get_runner('icarus')
        runner.build(sources=[source], hdl_toplevel='smoke', build_dir=work / 'build')
        results = runner.test(hdl_toplevel='smoke', test_module='test_runtime',
                              test_dir=work, results_xml=work / 'results.xml', extra_env={
                                  'NAJA_COCOTB_EXPECTED_PREFIX': sys.base_prefix,
                                  'NAJA_COCOTB_EXPECTED_EXECUTABLE': sys.executable,
                                  'COCOTB_RANDOM_SEED': '1',
                              })
        root = ET.parse(results).getroot()
        cases = list(root.iter('testcase'))
        if len(cases) != 1 or any(list(root.iter(tag)) for tag in ('failure', 'error', 'skipped')):
            raise RuntimeError('Cocotb smoke test did not run exactly one passing test')
    print('cocotb: embedded Python simulation smoke test passed', flush=True)


if __name__ == '__main__':
    main()
