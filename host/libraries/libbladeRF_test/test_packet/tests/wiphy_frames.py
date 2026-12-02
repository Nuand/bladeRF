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

import contextlib
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import re
import signal
import struct
import tempfile
import threading
import time
from unittest.mock import patch


def frames(source):
    header = b'\x08\x00\x00\x00' + b'\xff' * 6 + source + source
    return [header + struct.pack('<H', index << 4) +
            bytes((index + offset) % 251 for offset in range(length))
            for index, length in enumerate((40, 77, 48, 93, 36, 81, 56, 99))]


def check_frames(expected, receptions):
    for reception in receptions:
        remaining = iter(expected)
        if any(frame not in remaining for frame in reception):
            raise ValueError('Unexpected, duplicate or out-of-order WiPHY frame')
    if expected not in receptions:
        counts = [len(reception) for reception in receptions]
        raise ValueError('Expected {} consecutive WiPHY frames; receivers got {}'.format(
            len(expected), counts))


def load_image(serial, image):
    import bladerf
    device = '*:serial=' + serial
    try:
        radio = bladerf.BladeRF(device)
    except bladerf._bladerf.UpdateFPGAError:
        with patch.dict(os.environ, BLADERF_FORCE_NO_FPGA_PRESENT='1'):
            radio = bladerf.BladeRF(device)
    with radio as opened:
        opened.load_fpga(str(image))
    with bladerf.BladeRF(device) as opened:
        print('Loaded {} (FPGA {})'.format(image.name, opened.fpga_version), flush=True)


def configure(radio, tx, frequency, gain, iq=False):
    import bladerf as brf
    layout = brf.ChannelLayout.TX_X1 if tx else brf.ChannelLayout.RX_X1
    channel = brf.CHANNEL_TX(0) if tx else brf.CHANNEL_RX(0)
    if iq:
        radio.sync_config(layout, brf.Format.SC16_Q11_META, 64, 32768, 16, 1000)
    else:
        radio.sync_config(layout, brf.Format.PACKET_META, 32, 4096, 8, 1000)
    radio.set_sample_rate(channel, 20000000)
    radio.set_bandwidth(channel, 20000000)
    radio.set_frequency(channel, frequency)
    if not tx:
        radio.set_gain_mode(channel, brf.GainMode.Manual)
    radio.set_gain(channel, gain)
    radio.enable_module(channel, True)


def capture_iq(radio, path, ready):
    import bladerf as brf
    count = 32768
    buf = bytearray(count * 4)
    meta = brf.Metadata(0, brf.MetadataFlags.RX_NOW, 0, 0)
    next_timestamp = None
    with path.open('wb') as output:
        for index in range(256):
            result = radio.sync_rx(buf, count, 1000, meta)
            # Drain a full RX buffer queue before scoring the frame train.
            if index < 64:
                continue
            if (result.actual_count != count or result.status & brf.MetadataStatus.OVERRUN
                    or (next_timestamp is not None and result.timestamp != next_timestamp)):
                raise ValueError('IQ discontinuity: got {} wanted {}, flags {}, count {}'.format(
                    result.timestamp, next_timestamp, result.status, result.actual_count))
            next_timestamp = result.timestamp + count
            output.write(buf)
            ready.set()


def send(radio, frame, number):
    import bladerf as brf
    header = struct.pack('<HHHHHHI', 0, 0, 0, 2, len(frame), 0, number)
    packet = header + frame + bytes(-len(frame) % 4)
    radio.sync_tx(packet, len(packet) // 4, 1000, brf.Metadata(0, 0, 0, 0))


def main():
    import bladerf as brf

    def terminate(signum, _frame):
        raise SystemExit(128 + signum)

    signal.signal(signal.SIGTERM, terminate)
    serials = os.environ.get('BLADERF_HIL_DEVICES', '').lower().split()
    if (len(serials) != 2 or len(set(serials)) != 2 or
            any(not re.fullmatch('[0-9a-f]{32}', serial) for serial in serials)):
        raise ValueError('Set BLADERF_HIL_DEVICES to two distinct xA9 serials, transmitter first')
    if not all(os.environ.get(name) for name in
               ('BLADERF_WIPHY_FPGA_IMAGE', 'BLADERF_HIL_RESTORE_FPGA_IMAGE')):
        raise ValueError('Set BLADERF_WIPHY_FPGA_IMAGE and BLADERF_HIL_RESTORE_FPGA_IMAGE')
    image = Path(os.environ['BLADERF_WIPHY_FPGA_IMAGE']).resolve(strict=True)
    restore = Path(os.environ['BLADERF_HIL_RESTORE_FPGA_IMAGE']).resolve(strict=True)
    if image.samefile(restore):
        raise ValueError('Select distinct WLAN and hosted restore images')
    from wiphy_iq import decode_capture
    frequency = int(os.environ.get('BLADERF_WIPHY_FREQUENCY', 2412000000))
    rx_gain = int(os.environ.get('BLADERF_HIL_RX_GAIN', 28))
    source = b'\x02' + os.urandom(5)
    expected = frames(source)
    captures = Path(os.environ.get('BLADERF_HIL_CAPTURE_DIR', 'hil-captures'))
    captures.mkdir(exist_ok=True, parents=True)
    captures = Path(tempfile.mkdtemp(prefix='wiphy-', dir=str(captures)))
    print('WiPHY capture directory', captures, flush=True)
    iq_path = captures / 'wiphy-sc16.iq'
    with contextlib.ExitStack() as stack:
        for serial in serials:
            with brf.BladeRF('*:serial=' + serial) as radio:
                if radio.fpga_size != brf._bladerf.libbladeRF.BLADERF_FPGA_A9:
                    raise ValueError('WLAN requires a bladeRF 2.0 micro xA9')
        print('WLAN RBF SHA-256', hashlib.sha256(image.read_bytes()).hexdigest(), flush=True)
        for serial, bitstream in zip(serials, (image, restore)):
            stack.callback(load_image, serial, restore)
            load_image(serial, bitstream)
        tx, rx = [stack.enter_context(brf.BladeRF('*:serial=' + serial)) for serial in serials]
        # The transmitter uses its RX channel for clear-channel assessment.
        configure(tx, False, frequency, rx_gain)
        configure(tx, True, frequency, int(os.environ.get('BLADERF_HIL_TX_GAIN', 30)))
        configure(rx, False, frequency, rx_gain, iq=True)
        warmup_source = source[:5] + bytes([source[5] ^ 1])
        send(tx, frames(warmup_source)[0], 0)
        time.sleep(.2)
        ready = threading.Event()
        pool = stack.enter_context(ThreadPoolExecutor(1))
        capture = pool.submit(capture_iq, rx, iq_path, ready)
        if not ready.wait(2):
            capture.result()
            raise TimeoutError('Independent RX capture did not start')
        for number, frame in enumerate(expected):
            send(tx, frame, number)
            time.sleep(.01)
        capture.result()
    received = decode_capture(iq_path, frequency)
    receptions = [[frame for frame in stream if frame[10:16] == source] for stream in received]
    matching = max(receptions, key=len)
    with (captures / 'wiphy-frames.pcap').open('wb') as pcap:
        pcap.write(struct.pack('<IHHIIII', 0xa1b2c3d4, 2, 4, 0, 0, 65535, 105))
        for frame in matching:
            # The decoder provides frame order without individual arrival times.
            pcap.write(struct.pack('<IIII', 0, 0, len(frame), len(frame)) + frame)
    print('CRC-valid test frames from LMS and comb equalizers:',
          [len(stream) for stream in receptions], flush=True)
    check_frames(expected, receptions)
    print('Verified {} frames in order, lengths {}'.format(
        len(matching), [len(frame) for frame in matching]), flush=True)


if __name__ == '__main__':
    main()
