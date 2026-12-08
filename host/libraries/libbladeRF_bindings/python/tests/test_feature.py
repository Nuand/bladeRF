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
from unittest.mock import call, patch

from bladerf import _bladerf as api


class FeatureTest(unittest.TestCase):
    def test_values_match_c_abi(self):
        self.assertEqual([(item.name, item.value) for item in api.Feature],
                         [("DEFAULT", 0), ("OVERSAMPLE", 1)])

    def test_feature_controls(self):
        device = api.BladeRF.__new__(api.BladeRF)
        device.dev = api.ffi.new("struct bladerf *[1]")
        device.dev[0] = api.ffi.cast("struct bladerf *", 1)

        def get_feature(dev, feature):
            self.assertEqual(dev, device.dev[0])
            self.assertEqual(api.ffi.typeof(feature).cname, "bladerf_feature *")
            feature[0] = 1
            return 0

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_get_feature.side_effect = get_feature
            self.assertEqual(device.feature, api.Feature.OVERSAMPLE)
            library.bladerf_enable_feature.return_value = 0
            device.enable_feature(api.Feature.OVERSAMPLE)
            device.enable_feature(1, False)
            self.assertEqual(library.bladerf_enable_feature.call_args_list,
                             [call(device.dev[0], 1, True),
                              call(device.dev[0], 1, False)])
            library.bladerf_enable_feature.return_value = -8
            with self.assertRaises(api.UnsupportedError):
                device.enable_feature(2)
            library.bladerf_get_feature.side_effect = None
            library.bladerf_get_feature.return_value = -8
            with self.assertRaises(api.UnsupportedError):
                device.get_feature()

    def test_default_feature(self):
        device = api.BladeRF.__new__(api.BladeRF)
        device.dev = api.ffi.new("struct bladerf *[1]")
        device.dev[0] = api.ffi.cast("struct bladerf *", 1)

        def get_feature(dev, feature):
            feature[0] = 0
            return 0

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_get_feature.side_effect = get_feature
            self.assertEqual(device.get_feature(), api.Feature.DEFAULT)
            library.bladerf_enable_feature.return_value = -3
            with self.assertRaises(api.InvalError):
                device.enable_feature(99, False)
            library.bladerf_enable_feature.assert_called_once_with(
                device.dev[0], 99, False)

    def test_native_argument_types(self):
        device = api.BladeRF.__new__(api.BladeRF)
        device.dev = api.ffi.new("struct bladerf *[1]")
        device.dev[0] = api.ffi.cast("struct bladerf *", 1)
        calls = []

        @api.ffi.callback("int(struct bladerf *, bladerf_feature, bool)")
        def enable_feature(dev, feature, enable):
            calls.append((dev, feature, enable))
            return 0

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_enable_feature = enable_feature
            device.enable_feature(api.Feature.OVERSAMPLE)
            device.enable_feature(api.Feature.OVERSAMPLE, False)
            device.enable_feature(0)
        self.assertEqual(calls, [(device.dev[0], 1, True),
                                 (device.dev[0], 1, False),
                                 (device.dev[0], 0, True)])
