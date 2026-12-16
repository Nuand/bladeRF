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
set ip [file normalize ../../../ip/nuand]
set vhdl [file normalize ../vhdl]
file mkdir adsb_rx_sim
cd adsb_rx_sim
source [file join $ip nuand.do]
compile_nuand $ip bladerf-micro
vcom -2008 -work nuand $vhdl/bladerf_p.vhd $vhdl/wrappers/adsbfifo.vhd $vhdl/rx-adsb.vhd $vhdl/tb/adsb_rx_fifo_tb.vhd
vsim -t ps -voptargs=+acc nuand.adsb_rx_fifo_tb
run 40 us
if {[examine -radix unsigned sim:/adsb_rx_fifo_tb/passed] != 1} {
    error "ADS-B receive FIFO did not deliver the complete message"
}
quit -code 0
