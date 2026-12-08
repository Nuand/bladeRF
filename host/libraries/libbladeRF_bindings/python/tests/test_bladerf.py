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
import subprocess
import sys
import tempfile
import unittest
from array import array
from email.parser import Parser
from pathlib import Path
from unittest import mock


PYTHON_BINDINGS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(PYTHON_BINDINGS))

import bladerf  # noqa: E402
from bladerf import _bladerf  # noqa: E402
from bladerf import _tool  # noqa: E402


def _device():
    with mock.patch.object(_bladerf.BladeRF, "open"):
        device = _bladerf.BladeRF()
    device.dev[0] = _bladerf.ffi.cast("struct bladerf *", 1)
    return device


class PackagingTest(unittest.TestCase):
    def test_build_metadata_has_one_version_source(self):
        with tempfile.TemporaryDirectory() as directory:
            subprocess.run(
                [sys.executable, "setup.py", "egg_info", "--egg-base", directory],
                cwd=PYTHON_BINDINGS, check=True, stdout=subprocess.DEVNULL,
            )
            metadata = Parser().parsestr(
                (Path(directory) / "bladerf.egg-info" / "PKG-INFO").read_text()
            )

        self.assertEqual(bladerf.__version__, "1.5.0")
        self.assertEqual(_tool.__version__, bladerf.__version__)
        self.assertEqual(metadata["Version"], bladerf.__version__)
        self.assertEqual(metadata["Requires-Python"], ">=3")

    def test_setup_check_has_no_warnings(self):
        result = subprocess.run(
            [sys.executable, "setup.py", "check", "--strict"],
            cwd=PYTHON_BINDINGS,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            universal_newlines=True,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("Warning", result.stderr)


class ToolTest(unittest.TestCase):
    def test_stream_help_describes_sample_format(self):
        for command in ("rx", "tx"):
            with self.subTest(command=command):
                result = subprocess.run(
                    [sys.executable, "-m", "bladerf._tool", command, "--help"],
                    cwd=PYTHON_BINDINGS,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    universal_newlines=True,
                )
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("SC16 Q11", result.stdout)
                self.assertNotIn("FIXME", result.stdout)


class LibraryLoadingTest(unittest.TestCase):
    def test_library_override_failure_explains_recovery(self):
        missing_library = "/missing/libbladeRF-for-test.so"
        environment = os.environ.copy()
        environment["BLADERF_LIBRARY"] = missing_library
        result = subprocess.run(
            [sys.executable, "-c", "import bladerf"],
            cwd=PYTHON_BINDINGS,
            env=environment,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            universal_newlines=True,
        )

        self.assertNotEqual(result.returncode, 0)
        self.assertIn(missing_library, result.stderr)
        self.assertIn("BLADERF_LIBRARY", result.stderr)
        self.assertIn("Install libbladeRF", result.stderr)


class PublicAPITest(unittest.TestCase):
    def test_primary_types_are_public(self):
        primary_types = (
            "BladeRFError",
            "ChannelLayout",
            "ClockSelect",
            "Direction",
            "Feature",
            "Format",
            "GainMode",
            "Loopback",
            "Metadata",
            "MetadataFlags",
            "MetadataStatus",
            "RationalRate",
            "Trigger",
            "TriggerRole",
            "TriggerSignal",
            "TuningMode",
            "VCTCXOTamerMode",
            "allocate_buffer",
            "sample_buffer_size",
        )
        for name in primary_types:
            self.assertIs(getattr(bladerf, name), getattr(_bladerf, name))
            self.assertIn(name, bladerf.__all__)


class DeviceLifecycleTest(unittest.TestCase):
    def test_context_manager_closes_once_and_rejects_closed_handle(self):
        calls = []

        class Lib:
            @staticmethod
            def bladerf_close(dev):
                calls.append(dev)

        device = _device()
        device.dev[0] = _bladerf.ffi.cast("struct bladerf *", 1)

        with mock.patch.object(_bladerf, "libbladeRF", Lib):
            with device as opened:
                self.assertIs(opened, device)
                self.assertTrue(device.is_open)

            device.close()

        self.assertEqual(len(calls), 1)
        self.assertFalse(device.is_open)
        with self.assertRaises(_bladerf.NoDevError):
            device._handle


class FormatTest(unittest.TestCase):
    def test_format_values_match_libbladerf_abi(self):
        self.assertEqual(
            [fmt.value for fmt in _bladerf.Format],
            [0, 1, 2, 3, 4, 5],
        )
        self.assertEqual(_bladerf.Format.SC16_Q11_PACKED.value, 1)

    def test_format_ids_before_packed_sc16(self):
        layout = _bladerf.ChannelLayout.RX_X2
        device = _device()
        with mock.patch.object(_bladerf, "_LIBRARY_VERSION", (2, 5), create=True), \
                mock.patch.object(_bladerf, "libbladeRF", wraps=_bladerf.libbladeRF) as lib:
            lib.bladerf_sync_config.return_value = 0
            lib.bladerf_interleave_stream_buffer.return_value = 0
            lib.bladerf_deinterleave_stream_buffer.return_value = 0
            for value, fmt in enumerate((
                _bladerf.Format.SC16_Q11, _bladerf.Format.SC16_Q11_META,
                _bladerf.Format.PACKET_META, _bladerf.Format.SC8_Q7,
                _bladerf.Format.SC8_Q7_META,
            )):
                device.sync_config(layout, fmt, 16, 8192, 8, 3500)
                self.assertEqual(lib.bladerf_sync_config.call_args[0][2], value)
                device.interleave_stream_buffer(layout, fmt, 16, bytearray(64))
                self.assertEqual(lib.bladerf_interleave_stream_buffer.call_args[0][1], value)
                device.deinterleave_stream_buffer(layout, fmt, 16, bytearray(64))
                self.assertEqual(lib.bladerf_deinterleave_stream_buffer.call_args[0][1], value)
            with self.assertRaises(_bladerf.UnsupportedError):
                device.sync_config(layout, _bladerf.Format.SC16_Q11_PACKED,
                                   16, 8192, 8, 3500)


class SampleBufferTest(unittest.TestCase):
    def test_allocate_buffer_uses_caller_sample_representation(self):
        self.assertEqual(
            _bladerf.sample_buffer_size(
                2048,
                _bladerf.Format.SC16_Q11,
            ),
            8192,
        )
        self.assertEqual(
            _bladerf.sample_buffer_size(
                2048,
                _bladerf.Format.SC16_Q11_PACKED,
            ),
            8192,
        )
        self.assertEqual(
            len(_bladerf.allocate_buffer(
                2048,
                _bladerf.Format.SC8_Q7,
            )),
            4096,
        )
        with self.assertRaises(ValueError):
            _bladerf.allocate_buffer(-1, _bladerf.Format.SC16_Q11)


class FeatureTest(unittest.TestCase):
    def test_feature_round_trip(self):
        calls = []

        class Lib:
            @staticmethod
            def bladerf_get_feature(dev, feature):
                feature[0] = _bladerf.Feature.OVERSAMPLE.value
                return 0

            @staticmethod
            def bladerf_enable_feature(dev, feature, enable):
                calls.append((feature, enable))
                return 0

        with mock.patch.object(_bladerf, "libbladeRF", Lib):
            device = _device()
            self.assertEqual(device.feature, _bladerf.Feature.OVERSAMPLE)
            device.enable_feature(_bladerf.Feature.OVERSAMPLE)

        self.assertEqual(calls, [(_bladerf.Feature.OVERSAMPLE.value, True)])


class GainCalibrationTest(unittest.TestCase):
    def test_gain_calibration_round_trip(self):
        calls = []
        entries = _bladerf.ffi.new("struct bladerf_gain_cal_entry[]", 2)
        entries[0].freq = 100000000
        entries[0].gain_corr = 1.25
        entries[1].freq = 200000000
        entries[1].gain_corr = -0.5
        file_path = _bladerf.ffi.new("char[]", b"rx1.tbl")
        table = _bladerf.ffi.new("struct bladerf_gain_cal_tbl *")
        table.version.major = 1
        table.version.describe = _bladerf.ffi.NULL
        table.ch = _bladerf.CHANNEL_RX(0)
        table.enabled = True
        table.n_entries = 2
        table.start_freq = entries[0].freq
        table.stop_freq = entries[1].freq
        table.entries = entries
        table.gain_target = 17
        table.file_path_len = len(b"rx1.tbl")
        table.file_path = file_path
        table.state = 1

        class Lib:
            BLADERF_GAIN_CAL_UNINITIALIZED = 0
            BLADERF_GAIN_CAL_LOADED = 1
            BLADERF_GAIN_CAL_UNLOADED = 2

            @staticmethod
            def bladerf_load_gain_calibration(dev, ch, path):
                calls.append(("load", ch, path))
                return 0

            @staticmethod
            def bladerf_print_gain_calibration(dev, ch, with_entries):
                calls.append(("print", ch, bool(with_entries)))
                return 0

            @staticmethod
            def bladerf_enable_gain_calibration(dev, ch, enable):
                calls.append(("enable", ch, bool(enable)))
                return 0

            @staticmethod
            def bladerf_get_gain_calibration(dev, ch, result):
                result[0] = table
                return 0

            @staticmethod
            def bladerf_get_gain_target(dev, ch, target):
                target[0] = 17
                return 0

        with mock.patch.object(_bladerf, "libbladeRF", Lib):
            device = _device()
            channel = _bladerf.CHANNEL_RX(0)
            device.load_gain_calibration(channel, "rx1.tbl")
            device.print_gain_calibration(channel, True)
            device.enable_gain_calibration(channel, True)
            calibration = device.get_gain_calibration(channel)
            target = device.get_gain_target(channel)

        self.assertEqual(
            calibration.entries,
            (
                _bladerf.GainCalibrationEntry(100000000, 1.25),
                _bladerf.GainCalibrationEntry(200000000, -0.5),
            ),
        )
        self.assertEqual(calibration.version.major, 1)
        self.assertEqual(calibration.version.describe, "")
        self.assertEqual(calibration.channel, channel)
        self.assertTrue(calibration.enabled)
        self.assertEqual(calibration.file_path, "rx1.tbl")
        self.assertEqual(
            calibration.state,
            _bladerf.GainCalibrationState.Loaded,
        )
        self.assertEqual(calibration.gain_target, target)
        self.assertEqual(
            calls,
            [
                ("load", channel, b"rx1.tbl"),
                ("print", channel, True),
                ("enable", channel, True),
            ],
        )


class StreamHelperTest(unittest.TestCase):
    def test_interleave_geometry(self):
        layout = _bladerf.ChannelLayout.RX_X2
        fmt = _bladerf.Format.SC16_Q11
        buffer = bytearray(32)
        cases = (
            (layout, fmt, 10, buffer),
            (layout, fmt, 3, buffer),
            (_bladerf.ChannelLayout.TX_X1, _bladerf.Format.SC8_Q7_META, 7, buffer),
            (layout, _bladerf.Format.SC16_Q11_META, 2, buffer),
            (layout, fmt, -1, buffer),
            (layout, fmt, 1 << (8 * _bladerf.ffi.sizeof("unsigned int")), buffer),
            (layout, fmt, 2.5, buffer),
            (99, fmt, 2, buffer),
            (layout, 99, 2, buffer),
            (layout, fmt, 2, bytes(buffer)),
            (layout, fmt, 2, memoryview(buffer)[::2]),
        )
        device = _device()
        with mock.patch.object(_bladerf, "libbladeRF") as lib:
            for name in ("interleave_stream_buffer", "deinterleave_stream_buffer"):
                dispatch = getattr(lib, "bladerf_" + name)
                dispatch.return_value = 0
                for case in cases:
                    with self.subTest(operation=name, geometry=case[:3]):
                        with self.assertRaises((TypeError, ValueError, OverflowError,
                                                BufferError)):
                            getattr(device, name)(*case)
                with self.subTest(operation=name, dispatch="rejected"):
                    dispatch.assert_not_called()

    def test_interleave_roundtrip(self):
        device = _device()
        metadata = (_bladerf.Format.SC16_Q11_META, _bladerf.Format.SC8_Q7_META,
                    _bladerf.Format.PACKET_META)
        for fmt in _bladerf.Format:
            width = _bladerf.sample_buffer_size(1, fmt)
            header = bytes(range(16)) if fmt in metadata else b""
            a, b, c, d = (bytes([n]) * width for n in range(1, 5))
            tail = b"unused"
            planar = header + a + b + c + d + tail
            data = array("H")
            data.frombytes(planar)
            samples = memoryview(data)
            count = (len(header) // width) + 4
            with self.subTest(fmt=fmt):
                device.interleave_stream_buffer(
                    _bladerf.ChannelLayout.TX_X2, fmt.value, count, samples)
                self.assertEqual(samples.tobytes(), header + a + c + b + d + tail)
                rows = samples.cast("B", shape=(2, len(planar) // 2))
                device.deinterleave_stream_buffer(
                    _bladerf.ChannelLayout.RX_X2.value, fmt, count, rows)
                self.assertEqual(samples.tobytes(), planar)
                device.interleave_stream_buffer(
                    _bladerf.ChannelLayout.TX_X1, fmt, count - 1, samples)
                device.deinterleave_stream_buffer(
                    _bladerf.ChannelLayout.RX_X2, fmt, len(header) // width if header else 2, samples)
                self.assertEqual(samples.tobytes(), planar)

    def test_rational_rates_and_stream_helpers(self):
        calls = []

        class Lib:
            @staticmethod
            def bladerf_set_rational_sample_rate(dev, ch, rate, actual):
                actual[0] = rate[0]
                calls.append(("set_rate", ch))
                return 0

            @staticmethod
            def bladerf_get_rational_sample_rate(dev, ch, rate):
                rate.integer = 2000000
                rate.num = 1
                rate.den = 2
                return 0

            @staticmethod
            def bladerf_interleave_stream_buffer(layout, fmt, size, samples):
                _bladerf.ffi.cast("uint8_t *", samples)[0] = 0x5a
                calls.append(("interleave", layout, fmt, size))
                return 0

            @staticmethod
            def bladerf_deinterleave_stream_buffer(layout, fmt, size, samples):
                calls.append(("deinterleave", layout, fmt, size))
                return 0

            @staticmethod
            def bladerf_set_stream_timeout(dev, direction, timeout):
                calls.append(("set_timeout", direction, timeout))
                return 0

            @staticmethod
            def bladerf_get_stream_timeout(dev, direction, timeout):
                timeout[0] = 2500
                return 0

        with mock.patch.object(_bladerf, "libbladeRF", Lib):
            device = _device()
            requested = _bladerf.RationalRate(1000000, 1, 3)
            actual = device.set_rational_sample_rate(
                _bladerf.CHANNEL_RX(0),
                requested,
            )
            current = device.get_rational_sample_rate(
                _bladerf.CHANNEL_RX(0),
            )
            samples = bytearray(16)
            device.interleave_stream_buffer(
                _bladerf.ChannelLayout.RX_X2,
                _bladerf.Format.SC16_Q11,
                2,
                samples,
            )
            device.deinterleave_stream_buffer(
                _bladerf.ChannelLayout.RX_X2,
                _bladerf.Format.SC16_Q11,
                2,
                samples,
            )
            device.set_stream_timeout(_bladerf.Direction.RX, 2500)
            timeout = device.get_stream_timeout(_bladerf.Direction.RX)

        self.assertEqual(actual, requested)
        self.assertEqual(current, _bladerf.RationalRate(2000000, 1, 2))
        self.assertEqual(samples[0], 0x5a)
        self.assertEqual(timeout, 2500)
        self.assertEqual(
            calls,
            [
                ("set_rate", _bladerf.CHANNEL_RX(0)),
                (
                    "interleave",
                    _bladerf.ChannelLayout.RX_X2.value,
                    _bladerf.Format.SC16_Q11.value,
                    2,
                ),
                (
                    "deinterleave",
                    _bladerf.ChannelLayout.RX_X2.value,
                    _bladerf.Format.SC16_Q11.value,
                    2,
                ),
                ("set_timeout", _bladerf.Direction.RX.value, 2500),
            ],
        )


class MetadataTest(unittest.TestCase):
    def test_late_tx_in_legacy_rx_metadata(self):
        def receive(dev, buf, count, meta, timeout):
            meta.status = 0x30001
            meta.actual_count = actual
            return 0

        device = _device()
        buf = bytearray(4096)
        request = _bladerf.Metadata(0, _bladerf.MetadataFlags.RX_NOW, 0, 0)
        with mock.patch.object(_bladerf, "libbladeRF") as lib:
            lib.bladerf_sync_config.return_value = 0
            lib.bladerf_sync_rx.side_effect = receive
            for fmt in (_bladerf.Format.SC16_Q11_META, _bladerf.Format.SC8_Q7_META):
                device.sync_config(_bladerf.ChannelLayout.RX_X1, fmt,
                                   16, 8192, 8, 3500)
                for version, actual, expected in (
                    ((2, 6), 1024, 0x30004),
                    ((2, 6), 1000, 0x30001),
                    ((2, 7), 1024, 0x30001),
                ):
                    with mock.patch.object(_bladerf, "_LIBRARY_VERSION", version):
                        result = device.sync_rx(buf, 1024, meta=request)
                        self.assertEqual(result.status, expected)
                        raw = request.struct
                        device.sync_rx(buf, 1024, meta=raw)
                        self.assertEqual(raw.status, 0x30001)

    def test_metadata_and_timestamp_round_trip(self):
        calls = []

        class Lib:
            @staticmethod
            def bladerf_get_timestamp(dev, direction, timestamp):
                calls.append(("timestamp", direction))
                timestamp[0] = 123456
                return 0

            @staticmethod
            def bladerf_sync_tx(dev, samples, count, metadata, timeout):
                calls.append(("tx", count, metadata.timestamp, metadata.flags))
                return 0

            @staticmethod
            def bladerf_sync_rx(dev, samples, count, metadata, timeout):
                metadata.timestamp = 654321
                metadata.status = 1 << 16
                metadata.actual_count = count
                return 0

        with mock.patch.object(_bladerf, "libbladeRF", Lib):
            device = _device()
            timestamp = device.get_timestamp(_bladerf.Direction.RX)
            tx_metadata = _bladerf.Metadata(
                123456,
                _bladerf.MetadataFlags.TX_BURST_START
                | _bladerf.MetadataFlags.TX_NOW,
                _bladerf.MetadataStatus.NONE,
                0,
            )
            device.sync_tx(bytearray(16), 4, 1000, tx_metadata)
            rx_metadata = device.sync_rx(
                bytearray(16),
                4,
                1000,
                _bladerf.Metadata(
                    0,
                    _bladerf.MetadataFlags.RX_NOW,
                    _bladerf.MetadataStatus.NONE,
                    0,
                ),
            )

        self.assertEqual(timestamp, 123456)
        self.assertEqual(rx_metadata.timestamp, 654321)
        self.assertEqual(rx_metadata.actual_count, 4)
        self.assertEqual(
            rx_metadata.status,
            _bladerf.MetadataStatus.RX_HW_MINIEXP1,
        )
        self.assertEqual(
            calls,
            [
                ("timestamp", _bladerf.Direction.RX.value),
                (
                    "tx",
                    4,
                    123456,
                    int(
                        _bladerf.MetadataFlags.TX_BURST_START
                        | _bladerf.MetadataFlags.TX_NOW
                    ),
                ),
            ],
        )


class SyncBufferTest(unittest.TestCase):
    def test_packed_sample_pairs_on_libbladerf_2_6(self):
        device = _device()
        with mock.patch.object(_bladerf, "libbladeRF") as lib:
            lib.bladerf_sync_config.return_value = 0
            for layout, sync, native in (
                (_bladerf.ChannelLayout.RX_X1, device.sync_rx, lib.bladerf_sync_rx),
                (_bladerf.ChannelLayout.TX_X1, device.sync_tx, lib.bladerf_sync_tx),
            ):
                with self.subTest(layout=layout):
                    native.return_value = 0
                    with mock.patch.object(_bladerf, "_LIBRARY_VERSION", (2, 6)):
                        device.sync_config(layout, _bladerf.Format.SC16_Q11_PACKED,
                                           16, 8192, 8, 3500)
                        with self.assertRaisesRegex(ValueError, "even"):
                            sync(bytearray(4092), 1023)
                        native.assert_not_called()
                        sync(bytearray(4096), 1024)
                        self.assertEqual(native.call_args[0][2], 1024)
                    with mock.patch.object(_bladerf, "_LIBRARY_VERSION", (2, 7)):
                        sync(bytearray(4092), 1023)
                        self.assertEqual(native.call_args[0][2], 1023)

    def test_fixed_width_sample_count(self):
        try:
            import numpy
        except ImportError:
            self.skipTest("NumPy is not installed")

        count = numpy.uint16(16384)
        self.assertEqual(len(_bladerf.allocate_buffer(count)), 65536)
        with mock.patch.object(_bladerf, "libbladeRF") as lib:
            lib.bladerf_sync_config.return_value = 0
            device = _device()
            for layout, sync, native in (
                (_bladerf.ChannelLayout.RX_X1, device.sync_rx, lib.bladerf_sync_rx),
                (_bladerf.ChannelLayout.TX_X1, device.sync_tx, lib.bladerf_sync_tx),
            ):
                native.return_value = 0
                device.sync_config(layout, _bladerf.Format.SC16_Q11,
                                   16, 8192, 8, 3500)
                with self.assertRaisesRegex(ValueError, "65536 bytes required"):
                    sync(bytearray(65535), count)
                native.assert_not_called()
                sync(bytearray(65536), count)
                self.assertIs(type(native.call_args[0][2]), int)

    def test_rx_buffer_size_uses_total_sample_count(self):
        calls = []

        class Lib:
            @staticmethod
            def bladerf_sync_config(*args):
                return 0

            @staticmethod
            def bladerf_sync_rx(dev, samples, count, metadata, timeout):
                calls.append(count)
                return 0

        with mock.patch.object(_bladerf, "libbladeRF", Lib):
            device = _device()
            device.sync_config(
                _bladerf.ChannelLayout.RX_X2,
                _bladerf.Format.SC16_Q11,
                16,
                8192,
                8,
                3500,
            )
            device.sync_rx(bytearray(8192), 2048)
            with self.assertRaisesRegex(ValueError, "8192 bytes required"):
                device.sync_rx(bytearray(8191), 2048)
            with self.assertRaises((TypeError, BufferError)):
                device.sync_rx(bytes(8192), 2048)

            device.sync_config(
                _bladerf.ChannelLayout.RX_X1,
                _bladerf.Format.SC16_Q11_PACKED,
                16,
                8192,
                8,
                3500,
            )
            device.sync_rx(bytearray(8192), 2048)
            with self.assertRaisesRegex(ValueError, "8192 bytes required"):
                device.sync_rx(bytearray(6144), 2048)
            with self.assertRaisesRegex(ValueError, "8192 bytes required"):
                device.sync_rx(bytearray(8191), 2048)

        self.assertEqual(calls, [2048, 2048])

    def test_tx_buffer_size_uses_total_sample_count(self):
        calls = []

        class Lib:
            @staticmethod
            def bladerf_sync_config(*args):
                return 0

            @staticmethod
            def bladerf_sync_tx(dev, samples, count, metadata, timeout):
                calls.append(count)
                return 0

        with mock.patch.object(_bladerf, "libbladeRF", Lib):
            device = _device()
            device.sync_config(
                _bladerf.ChannelLayout.TX_X2,
                _bladerf.Format.SC16_Q11,
                16,
                8192,
                8,
                3500,
            )
            device.sync_tx(bytes(8192), 2048)
            with self.assertRaisesRegex(ValueError, "8192 bytes required"):
                device.sync_tx(bytes(8191), 2048)

        self.assertEqual(calls, [2048])


class DeviceModeTest(unittest.TestCase):
    def test_vctcxo_tamer_and_tuning_modes(self):
        calls = []

        class Lib:
            @staticmethod
            def bladerf_set_vctcxo_tamer_mode(dev, mode):
                calls.append(("tamer", mode))
                return 0

            @staticmethod
            def bladerf_get_vctcxo_tamer_mode(dev, mode):
                mode[0] = _bladerf.VCTCXOTamerMode.PPS_1.value
                return 0

            @staticmethod
            def bladerf_get_vctcxo_trim(dev, trim):
                trim[0] = 0x7ff0
                return 0

            @staticmethod
            def bladerf_set_tuning_mode(dev, mode):
                calls.append(("tuning", mode))
                return 0

            @staticmethod
            def bladerf_get_tuning_mode(dev, mode):
                mode[0] = _bladerf.TuningMode.FPGA.value
                return 0

        with mock.patch.object(_bladerf, "libbladeRF", Lib):
            device = _device()
            device.vctcxo_tamer_mode = _bladerf.VCTCXOTamerMode.PPS_1
            tamer_mode = device.vctcxo_tamer_mode
            trim = device.vctcxo
            device.tuning_mode = _bladerf.TuningMode.FPGA
            tuning_mode = device.tuning_mode

        self.assertEqual(tamer_mode, _bladerf.VCTCXOTamerMode.PPS_1)
        self.assertEqual(trim, 0x7ff0)
        self.assertEqual(tuning_mode, _bladerf.TuningMode.FPGA)
        self.assertEqual(
            calls,
            [
                ("tamer", _bladerf.VCTCXOTamerMode.PPS_1.value),
                ("tuning", _bladerf.TuningMode.FPGA.value),
            ],
        )


class TriggerTest(unittest.TestCase):
    def test_trigger_control_round_trip(self):
        calls = []

        class Lib:
            @staticmethod
            def bladerf_trigger_init(dev, ch, signal, trigger):
                trigger.channel = ch
                trigger.role = _bladerf.TriggerRole.Disabled.value
                trigger.signal = signal
                return 0

            @staticmethod
            def bladerf_trigger_arm(dev, trigger, arm, resv1, resv2):
                calls.append(("arm", bool(arm), resv1, resv2))
                return 0

            @staticmethod
            def bladerf_trigger_fire(dev, trigger):
                calls.append(("fire", trigger.channel))
                return 0

            @staticmethod
            def bladerf_trigger_state(dev, trigger, armed, fired, requested,
                                      resv1, resv2):
                armed[0] = True
                fired[0] = False
                requested[0] = True
                return 0

            @staticmethod
            def bladerf_read_trigger(dev, ch, signal, value):
                value[0] = 0xa5
                return 0

            @staticmethod
            def bladerf_write_trigger(dev, ch, signal, value):
                calls.append(("write", ch, signal, value))
                return 0

        with mock.patch.object(_bladerf, "libbladeRF", Lib):
            device = _device()
            trigger = device.trigger_init(
                _bladerf.CHANNEL_RX(0),
                _bladerf.TriggerSignal.MiniExp1,
            )
            trigger.role = _bladerf.TriggerRole.Master
            trigger.options = 7
            device.trigger_arm(trigger, True, 1, 2)
            device.trigger_fire(trigger)
            state = device.trigger_state(trigger)
            value = device.read_trigger(
                trigger.channel,
                _bladerf.TriggerSignal.MiniExp1,
            )
            device.write_trigger(
                trigger.channel,
                _bladerf.TriggerSignal.MiniExp1,
                0x5a,
            )

        self.assertEqual(trigger.role, _bladerf.TriggerRole.Master)
        self.assertEqual(trigger.signal, _bladerf.TriggerSignal.MiniExp1)
        self.assertEqual(trigger.options, 7)
        self.assertEqual(state, _bladerf.TriggerState(True, False, True))
        self.assertEqual(value, 0xa5)
        self.assertEqual(
            calls,
            [
                ("arm", True, 1, 2),
                ("fire", _bladerf.CHANNEL_RX(0)),
                (
                    "write",
                    _bladerf.CHANNEL_RX(0),
                    _bladerf.TriggerSignal.MiniExp1.value,
                    0x5a,
                ),
            ],
        )


if __name__ == "__main__":
    unittest.main()
