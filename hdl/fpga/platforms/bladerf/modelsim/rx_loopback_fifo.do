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

onerror {quit -code 2}
set evidence $::env(CLASSIC_LOOPBACK_EVIDENCE)
file mkdir $evidence
do compile.do
quit -sim
vcom -work nuand -2008 ../vhdl/tb/loopback_fifo_monitor.vhd
vsim -t 1ps -voptargs=+acc -gOUTPUT_FILE=$evidence/observed.csv nuand.bladerf_tb nuand.loopback_fifo_monitor
radix -symbolic
set dut sim:/bladerf_tb/U_bladerf
set monitor sim:/loopback_fifo_monitor
force -freeze sim:/bladerf_tb/U_fx3/fx3_pclk 0 0
set case_id 0
proc pattern_word {index} {
    set value [expr {($index + 2047) % 4095}]
    if {$value > 2047} {incr value -4095}
    return [expr {(($value & 0xffff) << 16) | ((-$value) & 0xffff)}]
}
proc run_case {name lengths gap rx_period phase} {
    global dut evidence monitor case_id
    force -freeze $monitor/capture_enable 0 0
    force -freeze $monitor/capture_reset 1 0
    force -freeze $monitor/case_id $case_id 0
    foreach reset {rx_reset tx_reset} {force -freeze $dut/$reset 1 0}
    force -freeze $dut/rx_enable 1 0
    force -freeze $dut/rx_mux_mode RX_MUX_DIGITAL_LOOPBACK 0
    force -freeze $dut/rx_loopback_fifo.wreq 0 0
    force -freeze $dut/rx_loopback_fifo.wdata 16#00000000 0
    foreach clock {lms_rx_clock_out c4_tx_clock} {noforce $dut/$clock}
    force -freeze $dut/lms_rx_clock_out 0 0, 1 [expr {$rx_period / 2.0}]ns -repeat ${rx_period}ns
    run $phase ns
    force -freeze $dut/c4_tx_clock 0 0, 1 12.5ns -repeat 25ns
    run 1000 ns
    foreach reset {rx_reset tx_reset} {force -freeze $dut/$reset 0 0}
    run 3000 ns
    if {[examine $dut/rx_loopback_fifo.rempty] != 1} {
        puts stderr "PREREQUISITE: $name FIFO is not empty after reset"
        quit -code 2
    }
    set expected {}
    force -freeze $monitor/capture_reset 0 0
    force -freeze $monitor/capture_enable 1 0
    set index 0
    foreach length $lengths {
        for {set n 0} {$n < $length} {incr n} {
            set word [pattern_word $index]
            lappend expected $word
            force -freeze $dut/rx_loopback_fifo.wdata [format "16#%08x" $word] 0
            force -freeze $dut/rx_loopback_fifo.wreq 1 0
            run 25 ns
            force -freeze $dut/rx_loopback_fifo.wreq 0 0
            run 25 ns
            incr index
            if {[examine $dut/rx_loopback_fifo.wfull] == 1} {
                puts stderr "PREREQUISITE: $name FIFO overflow stimulus"
                quit -code 2
            }
        }
        force -freeze $dut/rx_loopback_fifo.wreq 0 0
        run $gap ns
    }
    run 50000 ns
    force -freeze $monitor/capture_enable 0 0
    set written {}
    set readback {}
    set observed {}
    set capture [open [file join $evidence observed.csv] r]
    while {[gets $capture row] >= 0} {
        lassign [split $row ,] kind number index hexadecimal
        if {$number != $case_id} {continue}
        if {[scan $hexadecimal %llx word] != 1} {set word X}
        switch $kind {
            write {lappend written $word}
            read {lappend readback $word}
            mux {lappend observed $word}
        }
    }
    close $capture
    if {$written ne $expected || $readback ne $expected} {
        puts stderr "PREREQUISITE: $name actual vendor FIFO write/read payload is not healthy"
        puts stderr "writes=[llength $written] reads=[llength $readback] expected=[llength $expected]"
        quit -code 2
    }
    puts "CLASSIC_FIFO_VENDOR_CONTROL name=$name writes=[llength $written] reads=[llength $readback] exact_payload=1"
    set errors 0
    set aligned_errors 0
    set out [open [file join $evidence "$name.csv"] w]
    puts $out "index,expected_word,observed_word,expected_after_initial_one_word_loss"
    set total [expr {max([llength $expected], [llength $observed])}]
    for {set n 0} {$n < $total} {incr n} {
        set wanted [lindex $expected $n]
        set actual [lindex $observed $n]
        set aligned [pattern_word [expr {$n + 1}]]
        puts $out "$n,$wanted,$actual,$aligned"
        if {$wanted ne $actual} {
            if {$errors < 8} {
                puts "CLASSIC_FIFO_MISMATCH name=$name index=$n expected=$wanted actual=$actual"
            }
            incr errors
        }
        if {$aligned ne $actual} {
            if {$aligned_errors < 8} {
                puts "CLASSIC_FIFO_ALIGNED_CONTEXT name=$name index=$n expected=$aligned actual=$actual"
            }
            incr aligned_errors
        }
    }
    close $out
    puts "CLASSIC_FIFO_CASE name=$name writes=[llength $expected] observed=[llength $observed] mismatches=$errors aligned_context_mismatches=$aligned_errors"
    incr case_id
    return [expr {$errors != 0}]
}
set failed 0
foreach spec {
    {two {2} 500 25 0}
    {three {3} 500 25 7}
    {single_sparse {1 1 1 1} 500 23 3}
    {pair_sparse {2 2 2 2} 500 27 7}
    {ram_wrap {512 512} 500 25 7}
    {packet_boundary {2048 2048} 500 25 3}
    {fast_reader {2048 2048} 100 23 7}
    {slow_reader {2048 2048} 100 27 3}
} {
    incr failed [run_case {*}$spec]
}
puts "CLASSIC_FIFO_SUMMARY cases=8 failed=$failed"
if {$failed != 0} {quit -code 1}
quit -code 0
