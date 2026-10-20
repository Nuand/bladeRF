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
if {[info exists iq_control_cdc]} {
    set dut sim:/bladerf_tb/U_bladerf
    force -freeze sim:/bladerf_tb/U_fx3/fx3_pclk 0 0
    set cases 0
    set failures 0
    proc check_control {high low expected context} {
        global dut cases failures
        set phase [examine -radix unsigned $dut/$high]
        set gain [examine -radix unsigned $dut/$low]
        set actual [expr {($phase << 16) | $gain}]
        incr cases
        if {$actual != $expected} {
            puts stderr [format "FAIL: %s/%s %s got %08x, expected %08x" $high $low $context $actual $expected]
            incr failures
        }
    }
    foreach period {125 1920} {
        set rx_period $period
        set tx_period [expr {$period + 31}]
        set settle [expr {$tx_period * 20}]
        force -freeze $dut/lms_rx_clock_out 0 0, 1 [expr {$rx_period / 2.0}]ns -repeat ${rx_period}ns
        force -freeze $dut/c4_tx_clock 0 0, 1 [expr {$tx_period / 2.0}]ns -repeat ${tx_period}ns
        foreach reset {sys_rst_80M rx_reset tx_reset} {
            force -freeze $dut/$reset 1 0
        }
        foreach side {rx tx} {
            force -freeze $dut/correction_${side}_phase_gain 16#00001000 0
        }
        run $settle ns
        foreach reset {sys_rst_80M rx_reset tx_reset} {
            force -freeze $dut/$reset 0 0
        }
        run $settle ns
        foreach side {rx tx} {
            check_control correction_${side}_phase correction_${side}_gain 0x00001000 "${period}ns initial unity"
            set clock c4_tx_clock
            set side_period $tx_period
            if {$side == "rx"} {
                set clock lms_rx_clock_out
                set side_period $rx_period
            }
            set previous 0x00001000
            foreach word {01010f00 02021200 ffff1000 00001000} {
                force -freeze $dut/$clock 0 0
                force -freeze $dut/correction_${side}_phase_gain 16#$word 0
                run 1 ns
                check_control correction_${side}_phase correction_${side}_gain $previous "${period}ns update before sample clock"
                run 100 ns
                check_control correction_${side}_phase correction_${side}_gain $previous "${period}ns stopped sample clock"
                force -freeze $dut/$clock 0 0, 1 [expr {$side_period / 2.0}]ns -repeat ${side_period}ns
                run $settle ns
                set previous [expr 0x$word]
                check_control correction_${side}_phase correction_${side}_gain $previous "${period}ns settled coherent update"
            }
            force -freeze $dut/correction_${side}_phase_gain 16#01230fed 0
            run $settle ns
            foreach reset [list sys_rst_80M ${side}_reset] {
                force -freeze $dut/$reset 1 0
                run $settle ns
                check_control correction_${side}_phase correction_${side}_gain 0x00001000 "${period}ns $reset safe reset"
                force -freeze $dut/$reset 0 0
                run $settle ns
                check_control correction_${side}_phase correction_${side}_gain 0x01230fed "${period}ns $reset recovery"
            }
            force -freeze $dut/correction_${side}_phase_gain 16#00001000 0
            run $settle ns
        }
        foreach gain {high mid low} {
            force -freeze $dut/agc_gain_${gain}_rxclk 0 0
        }
        force -freeze $dut/agc_gain_high_rxclk 1 0
        foreach gain {max mid min} {
            force -freeze $dut/corr_dc_i_$gain 16#0000 0
            force -freeze $dut/corr_dc_q_$gain 16#0000 0
        }
        run $settle ns
        check_control fpga_dc_i_correction fpga_dc_q_correction 0 "${period}ns initial DC"
        foreach {gain flag} {max high mid mid min low} {
            foreach level {high mid low} {
                force -freeze $dut/agc_gain_${level}_rxclk 0 0
            }
            force -freeze $dut/agc_gain_${flag}_rxclk 1 0
            run $settle ns
            force -freeze $dut/lms_rx_clock_out 0 0
            force -freeze $dut/corr_dc_i_$gain 16#00ff 0
            force -freeze $dut/corr_dc_q_$gain 16#ff80 0
            run 1 ns
            check_control fpga_dc_i_correction fpga_dc_q_correction 0 "${period}ns $gain DC before sample clock"
            run 100 ns
            check_control fpga_dc_i_correction fpga_dc_q_correction 0 "${period}ns $gain DC stopped sample clock"
            force -freeze $dut/lms_rx_clock_out 0 0, 1 [expr {$rx_period / 2.0}]ns -repeat ${rx_period}ns
            run $settle ns
            check_control fpga_dc_i_correction fpga_dc_q_correction 0x00ffff80 "${period}ns $gain coherent DC"
        }
        foreach reset {sys_rst_80M rx_reset} {
            force -freeze $dut/$reset 1 0
            run $settle ns
            check_control fpga_dc_i_correction fpga_dc_q_correction 0 "${period}ns $reset safe DC reset"
            force -freeze $dut/$reset 0 0
            run $settle ns
            check_control fpga_dc_i_correction fpga_dc_q_correction 0x00ffff80 "${period}ns $reset DC recovery"
        }
    }
    puts "IQ control crossing: [expr {$cases - $failures}]/$cases cases passed"
    if {$failures != 0} {quit -code 1}
    quit -code 0
}
if {[info exists agc_response_cdc]} {
    set dut sim:/bladerf_tb/U_bladerf
    force -freeze sim:/bladerf_tb/U_fx3/fx3_pclk 0 0
    set ack_events 0
    set nack_events 0
    set cases 0
    set failures 0
    when -label ack_event "$dut/gain_ack_rxclk == 1" {incr ::ack_events; resume}
    when -label nack_event "$dut/gain_nack_rxclk == 1" {incr ::nack_events; resume}
    proc check_responses {ack nack context} {
        global ack_events nack_events cases failures
        incr cases
        if {$ack_events != $ack || $nack_events != $nack} {
            puts stderr "FAIL: $context got ($ack_events,$nack_events), expected ($ack,$nack)"
            incr failures
        }
    }
    foreach period {125 1920} {
        force -freeze $dut/lms_rx_clock_out 0 0, 1 [expr {$period / 2.0}]ns -repeat ${period}ns
        set settle [expr {$period * 10}]
        foreach response {ack nack} {
            foreach count {1 2} {
                foreach reset {sys_rst_80M rx_reset} {
                    force -freeze $dut/rx_reset 1 0
                    force -freeze $dut/sys_rst_80M 1 0
                    force -freeze $dut/gain_ack 0 0
                    force -freeze $dut/gain_nack 0 0
                    run $settle ns
                    force -freeze $dut/rx_reset 0 0
                    force -freeze $dut/sys_rst_80M 0 0
                    run $settle ns
                    set ack_events 0
                    set nack_events 0
                    for {set pulse 0} {$pulse < $count} {incr pulse} {
                        force -freeze $dut/gain_$response 1 0
                        run 12.5 ns
                        force -freeze $dut/gain_$response 0 0
                        run $settle ns
                    }
                    set expected_ack 0
                    set expected_nack 0
                    if {$response == "ack"} {set expected_ack $count}
                    if {$response == "nack"} {set expected_nack $count}
                    check_responses $expected_ack $expected_nack "${period}ns $response pulses=$count"
                    set ack_events 0
                    set nack_events 0
                    force -freeze $dut/$reset 1 0
                    run $settle ns
                    force -freeze $dut/$reset 0 0
                    run $settle ns
                    check_responses 0 0 "${period}ns $response pulses=$count reset=$reset"
                }
            }
            force -freeze $dut/rx_reset 1 0
            force -freeze $dut/sys_rst_80M 1 0
            run $settle ns
            force -freeze $dut/rx_reset 0 0
            force -freeze $dut/sys_rst_80M 0 0
            run $settle ns
            set ack_events 0
            set nack_events 0
            force -freeze $dut/gain_$response 1 0
            run [expr {$period * 4}] ns
            force -freeze $dut/gain_$response 0 0
            run $settle ns
            set expected_ack 0
            set expected_nack 0
            if {$response == "ack"} {set expected_ack 1}
            if {$response == "nack"} {set expected_nack 1}
            check_responses $expected_ack $expected_nack "${period}ns stretched $response"
        }
    }
    puts "AGC response crossing: [expr {$cases - $failures}]/$cases cases passed"
    if {$failures != 0} {quit -code 1}
    quit -code 0
}
set dut sim:/bladerf_tb/U_bladerf
force -freeze $dut/rx_reset 1 0
force -freeze $dut/lms_rx_enable_qualified_rxclk 1 0
force -freeze $dut/rx_sample_i 10#1000 0
force -freeze $dut/rx_sample_q 10#0 0
force -freeze $dut/rx_sample_valid 1 0
force -freeze $dut/rx_loopback_i 10#1000 0
force -freeze $dut/rx_loopback_q 16#ff38 0
force -freeze $dut/rx_loopback_valid 1 0
force -freeze $dut/rx_gen_i 10#4660 0
force -freeze $dut/rx_gen_q 16#edcc 0
force -freeze $dut/rx_gen_valid 1 0
force -freeze $dut/correction_rx_gain 10#4096 0
force -freeze $dut/correction_rx_phase 10#0 0
force -freeze $dut/fpga_dc_i_correction 10#100 0
force -freeze $dut/fpga_dc_q_correction 10#50 0
force -freeze $dut/rx_mux_mode RX_MUX_NORMAL 0
run 100 ns
force -freeze $dut/rx_reset 0 0
set failures 0
foreach {mode expected_i expected_q expected_valid} {
    RX_MUX_NORMAL 900 -50 1
    RX_MUX_DIGITAL_LOOPBACK 1000 -200 1
    RX_MUX_12BIT_COUNTER 4660 -4660 1
    RX_MUX_32BIT_COUNTER 4660 -4660 1
    RX_MUX_ENTROPY 0 0 0
} {
    force -freeze $dut/rx_mux_mode $mode 0
    run 500 ns
    set actual_i [examine -radix decimal $dut/rx_samples(0).data_i]
    set actual_q [examine -radix decimal $dut/rx_samples(0).data_q]
    set actual_valid [examine $dut/rx_samples(0).data_v]
    if {$actual_valid != $expected_valid ||
        ($expected_valid && ($actual_i != $expected_i || $actual_q != $expected_q))} {
        puts stderr "FAIL: $mode got ($actual_i,$actual_q,$actual_valid), expected ($expected_i,$expected_q,$expected_valid)"
        incr failures
    }
}
force -freeze $dut/lms_rx_enable_qualified_rxclk 0 0
force -freeze $dut/rx_mux_mode RX_MUX_NORMAL 0
run 500 ns
if {[examine $dut/rx_samples(0).data_v] != 0} {
    puts stderr "FAIL: disabled LMS samples reached the RX FIFO"
    incr failures
}
if {$failures != 0} {quit -code 1}
puts "PASS: LMS correction and generated RX payload/valid isolation"
quit -code 0
