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

if {[llength [info commands vsim]]} {
    onerror {quit -code 1}
    onbreak {quit -code 1}
    set board [file normalize ..]
} else {
    set board [file normalize [file join [file dirname [info script]] ..]]
}
set ip [file normalize $board/../../ip]
set work [file normalize $board/../../../quartus/work/classic_examples_sim_[pid]]
file mkdir $work
cd $work
if {[llength [info commands vsim]]} {
    proc check {top duration args} {
        vsim -t 1ps -voptargs=+acc {*}$args nuand.$top
        run $duration us
        if {![examine sim:/$top/passed]} {error "$top did not complete"}
        quit -sim
    }
} else {
    set nvc [list $::env(NVC) -L. --std=2008]
    set vendor $::env(QUARTUS_ROOTDIR)/eda/sim_lib
    exec {*}$nvc --work=altera_mf -a --relaxed $vendor/altera_mf_components.vhd $vendor/altera_mf.vhd 2>@1
    proc vlib {lib} {exec {*}$::nvc --work=$lib --init}
    proc vcom {args} {
        exec {*}$::nvc --work=nuand -a --relaxed {*}[lsearch -all -inline $args *.vhd] 2>@1
    }
    proc check {top duration args} {
        set channel [file tempfile script]
        puts $channel "run $duration us"
        puts $channel {if {![examine /passed]} {error "test did not complete"}}
        close $channel
        try {
            exec {*}$::nvc --work=nuand -e {*}$args $top --do $top $script 2>@1
        } finally {
            file delete $script
        }
        puts "PASS $top $args"
    }
}
source $ip/nuand/nuand.do
compile_nuand $ip/nuand bladerf

vcom -2008 -work nuand $ip/altera/pll/pll.vhd $ip/altera/fx3_pll/fx3_pll.vhd \
    $board/vhdl/bladerf_p.vhd $board/vhdl/bladerf.vhd $board/vhdl/tb/nios_system.vhd \
    $board/../common/bladerf/vhdl/fx3_gpif.vhd $board/vhdl/bladerf-atsc_tx.vhd \
    $board/vhdl/tb/atsc_controls_tb.vhd $board/vhdl/bladerf-headless.vhd $board/vhdl/tb/headless_tb.vhd
check atsc_controls_tb 12
check headless_tb 51
check headless_tb 51 -gINJECT_FAULT=true

vcom -2008 -work nuand $ip/nuand/lms6_spi_controller/vhdl/lms6_spi_controller.vhd \
    $ip/nuand/synthesis/lms6002d/vhdl/bladerf_agc_lms_drv.vhd \
    $ip/nuand/synthesis/lms6002d/vhdl/bladerf_agc.vhd $board/vhdl/bladerf-hosted.vhd
set spi_tb $ip/nuand/lms6_spi_controller/vhdl/tb
vcom -2008 -work nuand $spi_tb/lms6002d_model.vhd $spi_tb/nios_model.vhd $spi_tb/spi_master_tb.vhd
check spi_master_tb 50
foreach {revision fsk} {qpsk_tx false fsk_bridge true} {
    vcom -2008 -work nuand $board/vhdl/classic_modem.vhd $board/vhdl/bladerf-$revision.vhd \
        $board/vhdl/tb/classic_modem_tb.vhd $board/vhdl/tb/classic_stream_tb.vhd
    check classic_modem_tb 12 -gFSK=$fsk
    check classic_stream_tb 65 -gFSK=$fsk
}
if {[llength [info commands vsim]]} {quit -code 0}
