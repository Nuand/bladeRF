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
set ip [file normalize ../../../ip/nuand]
set board [file normalize ..]
file mkdir work/micro_adsb_sim
cd work/micro_adsb_sim
source $ip/nuand.do
compile_nuand $ip bladerf-micro
foreach unit {adsb_decoder_p adsb_edge_detector preamble_detector smallest_bsds
              bsd_calculator adsb_crc bit_flipper message_decoder
              message_aggregator adsb_fe adsb_decoder} {
    vcom -2008 -work nuand $ip/adsb/vhdl/$unit.vhd
}
foreach unit {vhdl/tb/nios_system ../common/bladerf/vhdl/fx3_gpif vhdl/bladerf_p vhdl/bladerf
              vhdl/wrappers/adsbfifo vhdl/rx-adsb vhdl/tx vhdl/bladerf-adsb
              vhdl/tb/fx3_pll vhdl/tb/system_pll} {
    vcom -2008 -work nuand $board/$unit.vhd
}
vcom -2008 -work nuand $board/vhdl/tb/micro_adsb_tb.vhd
set aggregator /micro_adsb_tb/U_bladerf/U_message_aggregator
vsim -t 1ps -voptargs=+acc -G$aggregator/PACKET_TIMEOUT=6000 nuand.micro_adsb_tb
if {[examine -decimal sim:$aggregator/PACKET_TIMEOUT] != 6000} {
    error "Failed to shorten the aggregator idle timeout for simulation"
}
run 2 ms
if {![examine sim:/micro_adsb_tb/passed]} {error "Micro ADS-B stream did not complete"}
quit -code 0
