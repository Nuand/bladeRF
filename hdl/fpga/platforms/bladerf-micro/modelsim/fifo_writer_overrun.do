################################################################################
# This file is part of the bladeRF project:
#   http://www.github.com/nuand/bladeRF

# Copyright (C) 2026 Nuand LLC

# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:

# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.

# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.
################################################################################

onerror {quit -code 1}
onbreak {quit -code 1}
set ip ../../../ip/nuand
vlib work
vcom -2008 ../../common/bladerf/vhdl/fx3_gpif_p.vhd
foreach source {fifo_readwrite_p synchronizer fifo_writer} {
    vcom -2008 $ip/synthesis/$source.vhd
}
vcom -2008 $ip/simulation/fifo_writer_overrun_tb.vhd

foreach config {{1 1 16} {2 1 16} {2 2 16} {2 3 16}
                {2 1 8} {2 2 8} {2 3 8} {2 1 12} {2 2 12} {2 3 12}} {
    lassign $config streams channels bits
    vsim -voptargs=+acc work.fifo_writer_overrun_tb \
        -gSTREAMS=$streams -gCHANNELS=$channels -gBITS=$bits
    run 260 us
    if {[examine /fifo_writer_overrun_tb/done] ne "TRUE"} {
        error "RX overrun test timed out for streams/channels/bits $config"
    }
    echo "PASS RX overrun events $config"
    quit -sim
}
quit -code 0
