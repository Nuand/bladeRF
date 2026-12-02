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

import os
from pathlib import Path
import sys
import threading
from types import SimpleNamespace
import unittest
from unittest import mock

from wiphy_frames import capture_iq, frames, check_frames, load_image


class FrameTest(unittest.TestCase):
    def test_restore_incompatible_image(self):
        binding = mock.MagicMock()
        binding._bladerf.UpdateFPGAError = ValueError
        radio = mock.MagicMock()
        attempts = []

        def open_radio(_selector):
            attempts.append(os.environ.get('BLADERF_FORCE_NO_FPGA_PRESENT'))
            if len(attempts) == 1:
                raise ValueError('FPGA update required')
            return radio

        binding.BladeRF.side_effect = open_radio
        with mock.patch.dict(sys.modules, bladerf=binding), mock.patch.dict(os.environ):
            os.environ.pop('BLADERF_FORCE_NO_FPGA_PRESENT', None)
            load_image('fixture', Path('hosted.rbf'))
            self.assertNotIn('BLADERF_FORCE_NO_FPGA_PRESENT', os.environ)
        self.assertEqual(attempts, [None, '1', None])
        radio.__enter__.return_value.load_fpga.assert_called_once_with('hosted.rbf')

    def test_iq_capture_rejects_discontinuities(self):
        binding = mock.MagicMock()
        binding.MetadataStatus.OVERRUN = 1
        for gap, short, flags in ((1, 0, 0), (0, 1, 0), (0, 0, 1)):
            ready = threading.Event()
            timestamp = 0

            def read(_buf, count, timeout, meta=None):
                nonlocal timestamp
                timestamp += count
                if ready.is_set():
                    return SimpleNamespace(timestamp=timestamp + gap,
                                           actual_count=count - short, status=flags)
                return SimpleNamespace(timestamp=timestamp, actual_count=count, status=0)

            with mock.patch.dict(sys.modules, bladerf=binding):
                with self.assertRaisesRegex(ValueError, 'discontinuity'):
                    capture_iq(SimpleNamespace(sync_rx=read), mock.MagicMock(), ready)

    def test_sequence(self):
        expected = frames(bytes(range(6)))
        self.assertGreater(len(set(map(len, expected))), 1)
        check_frames(expected, [expected[::2], expected])
        for bad in ([expected[:1]], [expected[::2], expected[1::2]],
                    [expected, expected + expected[:1]], [expected, expected[::-1]],
                    [[expected[0][:-1]] + expected[1:]],
                    [[expected[0][:-1] + b'\xff'] + expected[1:]]):
            with self.assertRaises(ValueError):
                check_frames(expected, bad)


if __name__ == '__main__':
    unittest.main()
