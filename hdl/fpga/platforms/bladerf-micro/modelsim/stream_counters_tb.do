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

do compile.do
vsim -t ps -voptargs=+acc nuand.bladerf_tb

set dut sim:/bladerf_tb/U_bladerf
force -freeze $dut/sys_clock 0 0ns, 1 6.25ns -repeat 12.5ns
force -freeze $dut/sys_reset 1
force -freeze $dut/sys_reset_pclk 1
force -freeze $dut/U_nios_system/ad9361_data_clock_clk 0 0ns, 1 8ns -repeat 16ns
force -freeze $dut/U_nios_system/ad9361_data_reset_reset 1
run 100ns
force -freeze $dut/sys_reset 0
force -freeze $dut/sys_reset_pclk 0
force -freeze $dut/U_nios_system/ad9361_data_reset_reset 0
force -freeze $dut/U_rx/U_fifo_writer/overflow_count 16#00000000ffffffff
force -freeze $dut/U_tx/U_fifo_reader/underflow_count 16#00000000fffffffe
run 2us
foreach reset {sys_reset rx_reset} {
    if {[examine -radix unsigned $dut/$reset] != 0} {
        error "Stream counter fixture did not release $reset"
    }
}

proc read_stream_counter {address expected {max_cycles 100}} {
    global dut
    force -freeze $dut/wbm_wb_adr_o 16#[format %x $address]
    force -freeze $dut/wbm_wb_we_o 0
    force -freeze $dut/wbm_wb_cyc_o 1
    force -freeze $dut/wbm_wb_stb_o 1
    run 12.5ns
    force -freeze $dut/wbm_wb_cyc_o 0
    force -freeze $dut/wbm_wb_adr_o 16#deadbeef
    set acknowledged 0
    for {set cycle 0} {$cycle < $max_cycles} {incr cycle} {
        if {[examine -radix unsigned $dut/wbm_wb_ack_i] == 1} {
            set acknowledged 1
            break
        }
        run 12.5ns
    }
    if {!$acknowledged} {
        error "Stream counter word $address did not acknowledge"
    }
    set actual [examine -radix unsigned $dut/wbm_wb_dat_i]
    if {$actual != $expected} {
        error "Stream counter word $address returned $actual, expected $expected"
    }
    force -freeze $dut/wbm_wb_cyc_o 0
    force -freeze $dut/wbm_wb_stb_o 0
    run 25ns
    return [expr {$cycle + 1}]
}

read_stream_counter 0 0xffffffff
force -freeze $dut/U_rx/U_fifo_writer/overflow_count 16#0000000100000000
force -freeze $dut/U_tx/U_fifo_reader/underflow_count 16#0000000100000007
run 2us
read_stream_counter 1 0
read_stream_counter 0 0
read_stream_counter 1 1
read_stream_counter 6 7
force -freeze $dut/U_tx/U_fifo_reader/underflow_count 16#0000000200000001
run 2us
read_stream_counter 7 1
read_stream_counter 6 1
read_stream_counter 7 2
foreach address {2 3 4 5} {
    read_stream_counter $address 0
}
force -freeze $dut/U_rx/U_fifo_writer/overflow_count 16#0000000100000013
run 1ns
read_stream_counter 0 0x13
read_stream_counter 1 1
if {[info exists check_counter_clock] || [info exists counter_read_latency]} {
    force -freeze $dut/sys_reset_pclk 1
    noforce $dut/U_nios_system/ad9361_data_clock_clk
    force -freeze $dut/U_nios_system/ad9361_data_clock_clk 0
    run 200ns
    foreach address {0 1 6 7} {
        read_stream_counter $address 0 10000
    }
    force -freeze $dut/sys_reset_pclk 0
    noforce $dut/U_nios_system/ad9361_data_clock_clk
    force -freeze $dut/U_nios_system/ad9361_data_clock_clk 0 0ns, 1 8ns -repeat 16ns
    run 2us
    read_stream_counter 0 0x13
    read_stream_counter 1 1

    noforce $dut/U_nios_system/ad9361_data_clock_clk
    force -freeze $dut/U_nios_system/ad9361_data_clock_clk 0
    run 200ns
    read_stream_counter 6 0 10000
    read_stream_counter 7 0 10000
    noforce $dut/U_nios_system/ad9361_data_clock_clk
    force -freeze $dut/U_nios_system/ad9361_data_clock_clk 0 0ns, 1 960ns -repeat 1920ns
    run 10us
    force -freeze $dut/U_tx/U_fifo_reader/underflow_count 16#0000000300000009
    run 1ns
    read_stream_counter 6 9 10000
    read_stream_counter 7 3 10000
}
echo "PASS: fresh stream counter snapshots retain high words across rollover"
if {[info exists counter_read_latency]} {
    noforce $dut/U_nios_system/ad9361_data_clock_clk
    force -freeze $dut/U_nios_system/ad9361_data_clock_clk 0 0ns, 1 8ns -repeat 16ns
    run 2us
    set running_low [read_stream_counter 6 9]
    set running_high [read_stream_counter 7 3]
    set running_reserved [read_stream_counter 4 0]
    read_stream_counter 0 0x13
    noforce $dut/U_nios_system/ad9361_data_clock_clk
    force -freeze $dut/U_nios_system/ad9361_data_clock_clk 0
    set stopped_high [read_stream_counter 1 1 5000]
    set stopped_reserved [read_stream_counter 3 0 5000]
    set stopped_low [read_stream_counter 6 0 5000]
    set pending_high [read_stream_counter 1 1 5000]
    force -freeze $dut/U_tx/U_fifo_reader/underflow_count 16#000000040000000b
    noforce $dut/U_nios_system/ad9361_data_clock_clk
    force -freeze $dut/U_nios_system/ad9361_data_clock_clk 0 0ns, 1 8ns -repeat 16ns
    for {set cycle 0} {$cycle < 100} {incr cycle} {
        if {[examine -radix unsigned $dut/stream_counters_ack] == 1} {break}
        run 12.5ns
    }
    if {$cycle == 100} {error "Timed-out snapshot did not acknowledge after RF clock restart"}
    force -freeze $dut/U_tx/U_fifo_reader/underflow_count 16#000000050000000c
    read_stream_counter 6 12
    read_stream_counter 7 5
    echo "Wishbone cycles (running low/high/reserved): $running_low/$running_high/$running_reserved"
    echo "Wishbone cycles (stopped high/reserved/low, pending high): $stopped_high/$stopped_reserved/$stopped_low, $pending_high"
    foreach cycles [list $running_high $running_reserved $stopped_high $stopped_reserved $pending_high] {
        if {$cycles != 2} {
            error "Cached or reserved counter read took $cycles clocks (expected 2)"
        }
    }
    if {$stopped_low != 4099} {error "Stopped counter low read took $stopped_low clocks (expected 4099)"}
}
quit -code 0
