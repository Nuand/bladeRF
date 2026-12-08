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


import itertools
import unittest
from unittest.mock import patch

from bladerf import _bladerf as api


class TriggerTest(unittest.TestCase):
    def test_values_match_c_abi(self):
        self.assertEqual([role.value for role in api.TriggerRole], [-1, 0, 1, 2])
        self.assertEqual([signal.value for signal in api.TriggerSignal],
                         [-1, 0, 1, 2, *range(128, 136)])

    def test_trigger_controls(self):
        device = api.BladeRF.__new__(api.BladeRF)
        device.dev = api.ffi.new("struct bladerf *[1]")
        device.dev[0] = api.ffi.cast("struct bladerf *", 1)

        def initialize(dev, channel, signal, trigger):
            self.assertEqual(dev, device.dev[0])
            self.assertEqual(api.ffi.typeof(trigger).cname,
                             "struct bladerf_trigger *")
            trigger.channel = channel
            trigger.signal = signal
            trigger.role = api.TriggerRole.Disabled.value
            return 0

        def state(dev, trigger, armed, fired, requested, resv1, resv2):
            self.assertEqual(api.ffi.typeof(resv1),
                             api.ffi.typeof("uint64_t *"))
            self.assertEqual(api.ffi.typeof(resv2),
                             api.ffi.typeof("uint64_t *"))
            armed[0], fired[0], requested[0] = True, False, True
            return 0

        def read(dev, channel, signal, value):
            value[0] = 4
            return 0

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_trigger_init.side_effect = initialize
            trigger = device.trigger_init(api.CHANNEL_RX(0),
                                          api.TriggerSignal.J51_1)
            self.assertEqual(trigger.role, api.TriggerRole.Disabled)
            self.assertEqual(trigger.signal, api.TriggerSignal.J51_1)
            self.assertEqual(trigger.options, 0)
            trigger.role = api.TriggerRole.Master
            library.bladerf_trigger_arm.return_value = 0
            library.bladerf_trigger_fire.return_value = 0
            library.bladerf_trigger_state.side_effect = state
            library.bladerf_read_trigger.side_effect = read
            library.bladerf_write_trigger.return_value = 0
            device.trigger_arm(trigger, True)
            library.bladerf_trigger_arm.assert_called_once_with(
                device.dev[0], trigger.struct, True, 0, 0)
            device.trigger_fire(trigger)
            library.bladerf_trigger_fire.assert_called_once_with(
                device.dev[0], trigger.struct)
            self.assertEqual(device.trigger_state(trigger), (True, False, True))
            self.assertTrue(device.trigger_state(trigger).is_armed)
            self.assertFalse(device.trigger_state(trigger).has_fired)
            value = device.read_trigger(api.CHANNEL_RX(0), 1)
            self.assertEqual(value, 4)
            device.write_trigger(api.CHANNEL_RX(0), api.TriggerSignal.J51_1, value)
            library.bladerf_write_trigger.assert_called_once_with(
                device.dev[0], api.CHANNEL_RX(0), 1, 4)
            library.bladerf_trigger_fire.return_value = -3
            with self.assertRaises(api.InvalError):
                device.trigger_fire(trigger)
            library.bladerf_write_trigger.return_value = -3
            with self.assertRaises(api.InvalError):
                device.write_trigger(api.CHANNEL_RX(0), 1, 0)

    def test_error_propagation(self):
        device = api.BladeRF.__new__(api.BladeRF)
        device.dev = api.ffi.new("struct bladerf *[1]")
        device.dev[0] = api.ffi.cast("struct bladerf *", 1)
        trigger = api.Trigger()
        calls = [("trigger_init", (0, 1)),
                 ("trigger_arm", (trigger, True)),
                 ("trigger_fire", (trigger,)),
                 ("trigger_state", (trigger,)),
                 ("read_trigger", (0, 1)),
                 ("write_trigger", (0, 1, 4))]
        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            for name, args in calls:
                for status, error in [(-3, api.InvalError),
                                      (-8, api.UnsupportedError)]:
                    with self.subTest(operation=name, status=status):
                        getattr(library, "bladerf_" + name).return_value = status
                        with self.assertRaises(error):
                            getattr(device, name)(*args)

    def test_state_combinations(self):
        device = api.BladeRF.__new__(api.BladeRF)
        device.dev = api.ffi.new("struct bladerf *[1]")
        device.dev[0] = api.ffi.cast("struct bladerf *", 1)
        trigger = api.Trigger()
        calls = []

        @api.ffi.callback("int(struct bladerf *, const struct bladerf_trigger *, "
                          "bool *, bool *, bool *, uint64_t *, uint64_t *)")
        def state(dev, descriptor, armed, fired, requested, resv1, resv2):
            calls.append((dev, descriptor, api.ffi.typeof(resv1),
                          api.ffi.typeof(resv2)))
            armed[0], fired[0], requested[0] = values
            return 0

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_trigger_state = state
            for values in itertools.product([False, True], repeat=3):
                with self.subTest(state=values):
                    actual = device.trigger_state(trigger)
                    self.assertEqual(actual, values)
                    self.assertEqual((actual.is_armed, actual.has_fired,
                                      actual.fire_requested), values)
        self.assertEqual(calls, [(device.dev[0], trigger.struct,
                                  api.ffi.typeof("uint64_t *"),
                                  api.ffi.typeof("uint64_t *"))] * 8)

    def test_raw_byte_bounds(self):
        device = api.BladeRF.__new__(api.BladeRF)
        device.dev = api.ffi.new("struct bladerf *[1]")
        device.dev[0] = api.ffi.cast("struct bladerf *", 1)
        calls = []

        @api.ffi.callback("int(struct bladerf *, bladerf_channel, "
                          "bladerf_trigger_signal, uint8_t)")
        def write(dev, channel, signal, value):
            calls.append((dev, channel, signal, value))
            return 0

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_write_trigger = write
            device.write_trigger(2, api.TriggerSignal.J51_1, 0)
            device.write_trigger(2, 1, 255)
            for value in [-1, 256]:
                with self.subTest(value=value):
                    with self.assertRaises(OverflowError):
                        device.write_trigger(2, 1, value)
        self.assertEqual(calls, [(device.dev[0], 2, 1, 0),
                                 (device.dev[0], 2, 1, 255)])

    def test_native_descriptor_arguments(self):
        device = api.BladeRF.__new__(api.BladeRF)
        device.dev = api.ffi.new("struct bladerf *[1]")
        device.dev[0] = api.ffi.cast("struct bladerf *", 1)
        calls = []

        @api.ffi.callback("int(struct bladerf *, bladerf_channel, "
                          "bladerf_trigger_signal, struct bladerf_trigger *)")
        def initialize(dev, channel, signal, descriptor):
            descriptor.channel, descriptor.signal = channel, signal
            descriptor.role = 0
            calls.append((dev, channel, signal))
            return 0

        @api.ffi.callback("int(struct bladerf *, const struct bladerf_trigger *, "
                          "bool, uint64_t, uint64_t)")
        def arm(dev, descriptor, enabled, resv1, resv2):
            calls.append((dev, descriptor.channel, descriptor.signal,
                          descriptor.role, descriptor.options, enabled,
                          resv1, resv2))
            return 0

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_trigger_init = initialize
            library.bladerf_trigger_arm = arm
            trigger = device.trigger_init(2, api.TriggerSignal.J51_1)
            trigger.role = api.TriggerRole.Master
            trigger.options = (1 << 40) + 7
            device.trigger_arm(trigger, True)
            device.trigger_arm(trigger, False)
        self.assertEqual(calls, [(device.dev[0], 2, 1),
                                 (device.dev[0], 2, 1, 1, (1 << 40) + 7,
                                  True, 0, 0),
                                 (device.dev[0], 2, 1, 1, (1 << 40) + 7,
                                  False, 0, 0)])
