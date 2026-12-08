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
from concurrent.futures import ThreadPoolExecutor
from threading import Event, RLock
from types import SimpleNamespace
from unittest.mock import Mock, call, patch

from bladerf import _bladerf as api


class ObservedLock:
    def __init__(self, blocked):
        self.lock = RLock()
        self.acquire = self.lock.acquire
        self.release = self.lock.release
        self.blocked = blocked

    def __enter__(self):
        if not self.lock.acquire(False):
            self.blocked.set()
            self.lock.acquire()

    def __exit__(self, *args):
        self.lock.release()


class DeviceTest(unittest.TestCase):
    def setUp(self):
        with patch.object(api.BladeRF, "open"):
            self.device = api.BladeRF()
        self.handle = api.ffi.cast("struct bladerf *", 1)
        self.device.dev[0] = self.handle

    def test_channel_count_directions(self):
        @api.ffi.callback("size_t(struct bladerf *, bladerf_direction)")
        def count(handle, direction):
            self.assertEqual(handle, self.handle)
            return direction + 1

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_get_channel_count = count
            for direction in (api.Direction.RX, api.Direction.TX):
                expected = direction.value + 1
                self.assertEqual(self.device.get_channel_count(direction), expected)
                self.assertEqual(self.device.get_channel_count(direction.value), expected)

    def check_gain_calibration_snapshot(self):
        ffi = api.ffi
        entered, resume, writer = Event(), Event(), Event()

        old = ffi.new("struct bladerf_gain_cal_tbl *")
        new = ffi.new("struct bladerf_gain_cal_tbl *")
        slot = ffi.new("struct bladerf_gain_cal_tbl *")
        entries = [ffi.new("struct bladerf_gain_cal_entry[]", 1) for _ in range(2)]
        for number, table, entry in zip((1, 2), (old, new), entries):
            entry[0].freq = number
            table.entries = entry
            table.n_entries = 1
            table.gain_target = number

        def lookup(handle, channel, result):
            result[0] = slot
            return 0

        version_from_struct = api.Version.from_struct

        def pause_copy(version):
            entered.set()
            self.assertTrue(resume.wait(3))
            return version_from_struct(version)

        def replace(handle, *args):
            if handle == self.handle:
                slot[0] = new[0]
                writer.set()
            return 0

        def open_device(pointer, identifier):
            pointer[0] = ffi.cast("struct bladerf *", int(identifier))
            return 0

        with patch.object(api, "RLock", lambda: ObservedLock(writer)), \
                patch.object(api, "libbladeRF", wraps=api.libbladeRF) as lib, \
                patch.object(api.Version, "from_struct", side_effect=pause_copy), \
                ThreadPoolExecutor(3) as pool:
            lib.bladerf_open = open_device
            lib.bladerf_get_gain_calibration = lookup
            lib.bladerf_load_gain_calibration = replace
            lib.bladerf_enable_gain_calibration = replace
            lib.bladerf_set_gain = replace
            lib.bladerf_close = replace
            other = api.BladeRF("2")
            for method, args in (("load_gain_calibration", (0, "new.tbl")),
                                 ("enable_gain_calibration", (0, True)),
                                 ("set_gain", (0, 2)), ("close", ()),
                                 ("open", ("1",))):
                with self.subTest(method=method):
                    device = api.BladeRF("1")
                    slot[0] = old[0]
                    entered.clear()
                    resume.clear()
                    writer.clear()
                    reader = pool.submit(device.get_gain_calibration, 0)
                    try:
                        self.assertTrue(entered.wait(3))
                        pool.submit(other.set_gain, 0, 2).result(3)
                        change = pool.submit(getattr(device, method), *args)
                        self.assertTrue(writer.wait(3))
                    finally:
                        resume.set()
                    snapshot = reader.result(3)
                    change.result(3)
                    self.assertEqual((snapshot.entries[0].frequency,
                                      snapshot.gain_target), (1, 1))
                    self.assertEqual(slot.gain_target, 2)

    def test_concurrent_sync_config_uses_last_native_format(self):
        entered, resume = Event(), Event()
        formats = []

        def configure(handle, layout, fmt, *args):
            formats.append(fmt)
            if len(formats) == 1:
                entered.set()
                self.assertTrue(resume.wait(3))
            return 0

        with patch.object(api, "RLock", lambda: ObservedLock(resume)), \
                patch.object(api.BladeRF, "open"), \
                patch.object(api, "libbladeRF") as lib, ThreadPoolExecutor(2) as pool:
            device = api.BladeRF()
            device.dev[0] = self.handle
            lib.bladerf_sync_config = configure
            lib.bladerf_sync_rx.return_value = 0
            layout = api.ChannelLayout.RX_X1
            first = pool.submit(device.sync_config, layout, api.Format.SC16_Q11,
                                16, 8192, 8, 3500)
            self.assertTrue(entered.wait(3))
            last = pool.submit(device.sync_config, layout, api.Format.SC8_Q7,
                               16, 8192, 8, 3500)
            last.add_done_callback(lambda _: resume.set())
            first.result(3)
            last.result(3)
            self.assertEqual(formats, [api._native_format(fmt.value) for fmt in
                                       (api.Format.SC16_Q11, api.Format.SC8_Q7)])
            device.sync_rx(bytearray(2048), 1024)
            self.assertEqual(lib.bladerf_sync_rx.call_count, 1)

    def test_transfer_waits_for_pending_format(self):
        entered, resume = Event(), Event()

        def configure(*args):
            entered.set()
            self.assertTrue(resume.wait(3))
            return 0

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as lib, \
                ThreadPoolExecutor(1) as pool:
            for layout, transfer in ((api.ChannelLayout.RX_X1, self.device.sync_rx),
                                     (api.ChannelLayout.TX_X1, self.device.sync_tx)):
                with self.subTest(layout=layout):
                    entered.clear()
                    resume.clear()
                    dispatch = Mock(return_value=0)
                    lib.bladerf_sync_rx = lib.bladerf_sync_tx = dispatch
                    lib.bladerf_sync_config = Mock(return_value=0)
                    self.device.sync_config(layout, api.Format.SC16_Q11,
                                            16, 8192, 8, 3500)
                    lib.bladerf_sync_config = configure
                    pending = pool.submit(self.device.sync_config, layout,
                                          api.Format.SC8_Q7, 16, 8192, 8, 3500)
                    try:
                        self.assertTrue(entered.wait(3))
                        with self.assertRaises(api.TimeoutError):
                            transfer(bytearray(2048), 1024, 10)
                        self.assertEqual(dispatch.call_count, 0)
                    finally:
                        resume.set()
                        pending.result(3)
                    transfer(bytearray(2048), 1024, 10)
                    self.assertEqual(dispatch.call_count, 1)

    def test_transfer_timeout_during_same_format_setup(self):
        entered, setup, resume = Event(), Event(), Event()
        current = (api.ChannelLayout.RX_X1, api.Format.SC16_Q11, 16, 8192, 8, 3500)

        def receive(*args):
            entered.set()
            self.assertTrue(setup.wait(3))
            return -6

        def configure(*args):
            setup.set()
            self.assertTrue(resume.wait(3))
            return 0

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as lib, \
                ThreadPoolExecutor(2) as pool:
            lib.bladerf_sync_config = Mock(return_value=0)
            self.device.sync_config(*current)
            lib.bladerf_sync_config = configure
            lib.bladerf_sync_rx = receive
            pending = pool.submit(self.device.sync_rx, bytearray(4096), 1024, 10)
            self.assertTrue(entered.wait(3))
            change = pool.submit(self.device.sync_config, *current)
            try:
                self.assertTrue(setup.wait(3))
                self.assertIsInstance(pending.exception(1), api.TimeoutError)
            finally:
                resume.set()
                change.result(3)

    def test_setup_cannot_change_a_pending_transfer_format(self):
        entered, resume = Event(), Event()

        def dispatch(*args):
            entered.set()
            self.assertTrue(resume.wait(3))
            self.assertEqual(setup.call_args[0][2], api.Format.SC16_Q11.value)
            return 0

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as lib, \
                ThreadPoolExecutor(1) as pool:
            lib.bladerf_sync_rx = lib.bladerf_sync_tx = dispatch
            setup = lib.bladerf_sync_config = Mock(return_value=0)
            for layout, transfer in ((api.ChannelLayout.RX_X1, self.device.sync_rx),
                                     (api.ChannelLayout.TX_X1, self.device.sync_tx)):
                with self.subTest(layout=layout):
                    entered.clear()
                    resume.clear()
                    current = (layout, api.Format.SC16_Q11, 16, 8192, 8, 3500)
                    self.device.sync_config(*current)
                    pending = pool.submit(transfer, bytearray(4096), 1024)
                    retry = (layout, api.Format.SC8_Q7, 16, 8192, 8, 3500)
                    try:
                        self.assertTrue(entered.wait(3))
                        self.device.sync_config(*current)
                        with self.assertRaises(api.WouldBlockError):
                            self.device.sync_config(*retry)
                    finally:
                        resume.set()
                        pending.result(3)
                    self.device.sync_config(*retry)
                    self.assertEqual(setup.call_args[0][2],
                                     api._native_format(api.Format.SC8_Q7.value))

    def test_close_is_idempotent(self):
        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_close.return_value = None
            self.device.close()
            self.device.close()
            library.bladerf_close.assert_called_once_with(self.handle)
        self.assertEqual(self.device.dev[0], api.ffi.NULL)

    def test_close_after_failed_open(self):
        self.device.dev[0] = api.ffi.NULL
        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_close.return_value = None
            library.bladerf_open.return_value = -7
            with self.assertRaises(api.NoDevError):
                self.device.open()
            self.device.close()
            library.bladerf_close.assert_not_called()
        self.assertFalse(self.device.is_open)

    def test_failed_reopen_closes_old_handle_once(self):
        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_close.return_value = None
            library.bladerf_open.return_value = -7
            with self.assertRaises(api.NoDevError):
                self.device.open()
            self.device.close()
            library.bladerf_close.assert_called_once_with(self.handle)
        self.assertFalse(self.device.is_open)

    def test_reopen_after_close(self):
        replacement = api.ffi.cast("struct bladerf *", 2)

        def opened(device, identifier):
            self.assertEqual(identifier, b"*:serial=example")
            device[0] = replacement
            return 0

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_close.return_value = None
            library.bladerf_open.side_effect = opened
            self.device.close()
            self.device.open("*:serial=example")
            self.assertTrue(self.device.is_open)
            self.device.close()
            self.assertEqual(library.bladerf_close.call_args_list,
                             [call(self.handle), call(replacement)])
        self.assertFalse(self.device.is_open)

    def test_closed_handle_rejects_before_native_call(self):
        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_close.return_value = None
            library.bladerf_device_speed.return_value = 0
            self.device.close()
            with self.assertRaises(api.NoDevError):
                self.device.get_device_speed()
            library.bladerf_device_speed.assert_not_called()

    def test_trim_write_status(self):
        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            for status, error in [(-8, api.UnsupportedError), (-5, api.IOError)]:
                with self.subTest(status=status):
                    library.bladerf_trim_dac_write.return_value = status
                    with self.assertRaises(error):
                        self.device.trim_dac_write(123)
            library.bladerf_trim_dac_write.return_value = 0
            self.assertIsNone(self.device.trim_dac_write(456))
            self.assertEqual(library.bladerf_trim_dac_write.call_args_list,
                             [call(self.handle, 123), call(self.handle, 123),
                              call(self.handle, 456)])

    def test_rx_rejects_readonly_buffers(self):
        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_sync_rx.return_value = 0
            buffers = [bytes(4), memoryview(bytes(4))]
            if hasattr(memoryview, "toreadonly"):
                buffers.append(memoryview(bytearray(4)).toreadonly())
            for buffer in buffers:
                with self.subTest(buffer_type=type(buffer).__name__):
                    with self.assertRaises((TypeError, BufferError)):
                        self.device.sync_rx(buffer, 1, 10)
            library.bladerf_sync_rx.assert_not_called()

    def test_rx_accepts_writable_buffers(self):
        calls = []

        @api.ffi.callback("int(struct bladerf *, void *, unsigned int, "
                          "struct bladerf_metadata *, unsigned int)")
        def receive(dev, buffer, count, meta, timeout):
            api.ffi.cast("unsigned char *", buffer)[0] = 99
            calls.append((dev, count, timeout))
            return 0

        with patch.object(api, "libbladeRF", wraps=api.libbladeRF) as library:
            library.bladerf_sync_rx = receive
            for buffer in [bytearray(4), memoryview(bytearray(4))]:
                self.device.sync_rx(buffer, 1, 10)
                self.assertEqual(buffer[0], 99)
        self.assertEqual(calls, [(self.handle, 1, 10)] * 2)


class HardwareCleanupTest(unittest.TestCase):
    def setUp(self):
        import test_hardware as hardware

        self.case = hardware.HardwareTest("test_gain_calibration_round_trip")
        self.device = Mock(spec=api.BladeRF)
        self.device.serial = hardware.SLAVE_SERIAL
        self.device.get_frequency.return_value = 915000000
        self.device.get_gain_mode.return_value = api.GainMode.SlowAttack_AGC
        self.device.get_gain.return_value = 20
        self.calibration = SimpleNamespace(
            channel=api.CHANNEL_RX(0), entries=(1,), enabled=True,
            state=api.GainCalibrationState.Loaded, file_path="original.tbl",
            gain_target=23,
        )
        self.device.get_gain_calibration.return_value = self.calibration
        self.device.get_gain_target.return_value = 20
        self.device.get_gain_range.return_value = SimpleNamespace(min=0, max=60)
        self.mode = api.GainMode.SlowAttack_AGC

        def set_mode(channel, mode):
            self.mode = mode

        def set_gain(channel, gain):
            if self.mode != api.GainMode.Manual:
                raise api.UnsupportedError()

        self.device.set_gain_mode.side_effect = set_mode
        self.device.set_gain.side_effect = set_gain
        opened = patch.object(self.case, "open_slave", return_value=self.device)
        opened.start()
        self.addCleanup(opened.stop)

    def test_calibration_restores_gain_mode_and_original_table(self):
        for enabled in [False, True]:
            with self.subTest(enabled=enabled):
                self.calibration.enabled = enabled
                self.device.reset_mock()
                self.case.test_gain_calibration_round_trip()
                self.device.close.assert_called_once_with()
                self.device.load_gain_calibration.assert_any_call(
                    api.CHANNEL_RX(0), "original.tbl")
                self.device.enable_gain_calibration.assert_called_with(
                    api.CHANNEL_RX(0), enabled)
                expected_gain = 20
                if enabled:
                    expected_gain = self.calibration.gain_target
                self.device.set_gain.assert_called_once_with(
                    api.CHANNEL_RX(0), expected_gain)
                self.assertEqual(self.mode, api.GainMode.SlowAttack_AGC)

    def test_calibration_cleanup_error_still_closes_and_restores_mode(self):
        self.device.enable_gain_calibration.side_effect = RuntimeError("cleanup")
        with self.assertRaisesRegex(RuntimeError, "cleanup"):
            self.case.test_gain_calibration_round_trip()
        self.device.close.assert_called_once_with()
        self.assertEqual(self.mode, api.GainMode.SlowAttack_AGC)

    def test_calibration_without_prior_table_is_closed(self):
        self.device.get_gain_calibration.side_effect = [
            api.UnexpectedError(), self.calibration,
        ]
        self.case.test_gain_calibration_round_trip()
        self.device.load_gain_calibration.assert_called_once()
        self.device.enable_gain_calibration.assert_called_once_with(
            api.CHANNEL_RX(0), False)
        self.device.set_gain.assert_called_once_with(api.CHANNEL_RX(0), 20)
        self.device.close.assert_called_once_with()
        self.assertEqual(self.mode, api.GainMode.SlowAttack_AGC)

    def test_calibration_without_original_path_is_not_replaced(self):
        self.calibration.file_path = None
        with self.assertRaises(AssertionError):
            self.case.test_gain_calibration_round_trip()
        self.device.load_gain_calibration.assert_not_called()
        self.device.close.assert_called_once_with()
