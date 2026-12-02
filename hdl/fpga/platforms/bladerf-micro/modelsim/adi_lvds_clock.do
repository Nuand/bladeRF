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
set source [file normalize ../../../ip/analogdevicesinc/hdl/library/axi_ad9361]
if {[catch {
    foreach {profile definitions period rate} {
        hosted {}                    4000  500
        wlan   {+define+BLADERF_WLAN} 12500 160
        adsb   {+define+BLADERF_ADSB} 15625 128
    } {
        set library adi_lvds_$profile
        vlib $library
        vlog -work $library {*}$definitions $source/axi_ad9361_alt_lvds_rx.v $source/axi_ad9361_alt_lvds_tx.v
        vsim -t ps -voptargs=+acc -L altera_mf_ver -L cyclonev_ver -L altera_lnsim_ver $library.axi_ad9361_alt_lvds_rx $library.axi_ad9361_alt_lvds_tx
        foreach {direction rate_parameter} {rx input_data_rate tx output_data_rate} {
            set instance sim:/axi_ad9361_alt_lvds_$direction/i_altlvds_$direction
            if {[examine -radix decimal $instance/inclock_period] != $period ||
                [examine -radix decimal $instance/$rate_parameter] != $rate} {
                error "$profile $direction LVDS clock and DDR rate disagree"
            }
            puts "$profile $direction LVDS clock checks passed: $period ps, $rate Mbps"
        }
        quit -sim
    }
} message]} {
    puts stderr "ERROR: $message"
    quit -code 1
}
