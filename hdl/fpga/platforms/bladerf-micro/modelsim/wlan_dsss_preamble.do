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
set wlan_path [file normalize ../../../../../../bladeRF-wiphy/fpga/modelsim]
vlib wlan
foreach source {wlan_p wlan_rx_p wlan_dsss_plcp_crc wlan_crc wlan_dsss_rx_framer} {
    vcom -work wlan -2008 [file join $wlan_path ../vhdl/$source.vhd]
}
set input [open [file join $wlan_path wlan.do] r]
set script [read $input]
close $input
set start [string first "proc wlan_dsss_preamble_check" $script]
if {$start < 0} {
    error "Wiphy does not provide the required DSSS preamble regression"
}
eval [string range $script $start end]
wlan_dsss_preamble_check
