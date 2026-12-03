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
set board [file normalize ..]
set ip [file normalize ../../../ip]
file mkdir classic_adsb_sim
cd classic_adsb_sim
source $ip/nuand/nuand.do
compile_nuand $ip/nuand bladerf
foreach unit {adsb_decoder_p adsb_edge_detector preamble_detector smallest_bsds
              bsd_calculator adsb_crc bit_flipper message_decoder
              message_aggregator adsb_fe adsb_decoder} {
    vcom -2008 -work nuand $ip/nuand/adsb/vhdl/$unit.vhd
}
vcom -2008 -work nuand $ip/altera/pll/pll.vhd $ip/altera/fx3_pll/fx3_pll.vhd
vcom -2008 -work nuand $board/vhdl/bladerf_p.vhd $board/vhdl/bladerf.vhd \
    $board/vhdl/tb/nios_system.vhd $board/vhdl/wrappers/adsbfifo.vhd \
    $board/../common/bladerf/vhdl/fx3_gpif.vhd $board/vhdl/bladerf-adsb.vhd \
    $board/vhdl/tb/adsb_stream_tb.vhd
vsim -t 1ps -voptargs=+acc nuand.adsb_stream_tb
run 245 us
if {![examine sim:/adsb_stream_tb/passed]} {
    error "Classic ADS-B stream did not complete"
}
quit -code 0
