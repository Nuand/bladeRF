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

import ieee802_11
import pmt
from gnuradio import blocks, fft, gr


def decode_capture(path, frequency):
    graph = gr.top_block()
    shorts = blocks.file_source(gr.sizeof_short, str(path), False)
    iq = blocks.interleaved_short_to_complex(False, False, 2048.)
    graph.connect(shorts, iq)

    delayed = blocks.delay(gr.sizeof_gr_complex, 16)
    correlation = blocks.multiply_cc()
    window = blocks.moving_average_cc(48, 1, 4000)
    score = blocks.divide_ff()
    graph.connect(iq, delayed, blocks.conjugate_cc(), (correlation, 1))
    graph.connect(iq, (correlation, 0))
    graph.connect(correlation, window, blocks.complex_to_mag(), (score, 0))
    graph.connect(iq, blocks.complex_to_mag_squared(),
                  blocks.moving_average_ff(64, 1, 4000), (score, 1))

    short = ieee802_11.sync_short(.56, 2, False, False)
    long = ieee802_11.sync_long(320, False, False)
    graph.connect(delayed, (short, 0))
    graph.connect(window, (short, 1))
    graph.connect(score, (short, 2))
    graph.connect(short, (long, 0))
    graph.connect(short, blocks.delay(gr.sizeof_gr_complex, 320), (long, 1))

    transform = fft.fft_vcc(64, True, (), True)
    graph.connect(long, blocks.stream_to_vector(gr.sizeof_gr_complex, 64), transform)
    sinks = []
    for estimator in (ieee802_11.LMS, ieee802_11.COMB):
        decoder = ieee802_11.decode_mac(False, False)
        sink = blocks.message_debug()
        equalizer = ieee802_11.frame_equalizer(estimator, frequency, 20e6, False, False)
        graph.connect(transform, equalizer, decoder)
        graph.msg_connect((decoder, 'out'), (sink, 'store'))
        sinks.append(sink)
    graph.run()
    return [[bytes(pmt.u8vector_elements(pmt.cdr(sink.get_message(index))))
             for index in range(sink.num_messages())] for sink in sinks]
