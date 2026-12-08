# Copyright (c) 2026 Nuand LLC
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.

import subprocess
import sys
import unittest
from pathlib import Path


PYTHON_BINDINGS = Path(__file__).resolve().parents[1]
LIBBLADERF_HEADER = (
    PYTHON_BINDINGS.parent.parent / "libbladeRF/include/libbladeRF.h"
)


class CdefTest(unittest.TestCase):
    def test_cdef_matches_generated_libbladerf_header(self):
        generated = subprocess.run(
            [
                sys.executable,
                str(PYTHON_BINDINGS / "scripts/import_header.py"),
                str(LIBBLADERF_HEADER),
            ],
            check=True,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            universal_newlines=True,
        )
        checked_in = (PYTHON_BINDINGS / "bladerf/_cdef.py").read_text()
        self.assertEqual(generated.stdout, checked_in)


if __name__ == "__main__":
    unittest.main()
