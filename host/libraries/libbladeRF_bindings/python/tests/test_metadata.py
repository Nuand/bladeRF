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


import unittest

from bladerf import _bladerf as api


class MetadataTest(unittest.TestCase):
    def check_composite_flags_round_trip(self):
        flags = api.MetadataFlags.TX_BURST_START | api.MetadataFlags.TX_NOW
        status = api.MetadataStatus.OVERRUN | api.MetadataStatus.RX_HW_MINIEXP2
        native = api.ffi.new("struct bladerf_metadata *")
        native.flags = int(flags) | (1 << 29)
        native.status = int(status) | (1 << 30)
        result = api.Metadata.from_struct(native[0])
        self.assertIsInstance(result.flags, api.MetadataFlags)
        self.assertIsInstance(result.status, api.MetadataStatus)
        self.assertEqual(result.flags & flags, flags)
        self.assertEqual(result.status & status, status)
        self.assertEqual(result.flags.value, native.flags)
        self.assertEqual(result.status.value, native.status)
        self.assertEqual(result.to_struct().flags, native.flags)
        self.assertEqual(result.to_struct().status, native.status)

    def test_status_matches_native_error_bits(self):
        self.assertEqual(api.MetadataStatus.OVERRUN.value, 1)
        self.assertEqual(api.MetadataStatus.UNDERRUN.value, 2)
        self.assertEqual(api.MetadataStatus.RX_HW_UNDERFLOW.value, 4)
        self.assertEqual(api.MetadataStatus.RX_HW_MINIEXP1.value, 1 << 16)
        self.assertEqual(api.MetadataStatus.RX_HW_MINIEXP2.value, 1 << 17)

    def test_underflow_round_trip_is_distinct_from_overrun(self):
        native = api.ffi.new("struct bladerf_metadata *")
        native.timestamp = (1 << 40) + 5
        native.actual_count = 1024
        native.status = 4 | (1 << 16)
        metadata = api.Metadata.from_struct(native[0])
        self.assertTrue(metadata.status & api.MetadataStatus.RX_HW_UNDERFLOW)
        self.assertFalse(metadata.status & api.MetadataStatus.OVERRUN)
        self.assertEqual(metadata.to_struct().status, native.status)
        self.assertEqual(metadata.to_struct().timestamp, native.timestamp)
        self.assertEqual(metadata.to_struct().actual_count, 1024)
