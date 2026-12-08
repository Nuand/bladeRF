#
# This file is part of the bladeRF project:
#   http://www.github.com/nuand/bladeRF
#
# Copyright (C) 2026 Nuand LLC
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.

#

set check_script [file normalize [lindex $argv 0]]
cd [lindex $argv 1]
file mkdir output_files
proc load_package {args} {}
proc project_open {args} {}
proc project_close {} {}
proc create_timing_netlist {args} {
    set ::current_corner [lindex $args 0]
}
proc delete_timing_netlist {} {}
proc read_sdc {} {}
proc update_timing_netlist {} {}
proc get_available_operating_conditions {} {return {slow85 slow0 fast85 fast0}}
proc get_global_assignment {args} {
    if {$::test_case in {empty absent}} {return "Cyclone IV E"}
    return "Cyclone V"
}
proc get_collection_size {items} {return [llength $items]}
proc foreach_in_collection {variable items body} {
    upvar 1 $variable value
    foreach value $items {uplevel 1 $body}
}
proc get_register_info {option reg} {
    return "common_dcfifo:U_common_dcfifo|dcfifo_mixed_widths:mixed_fifo_gen:U_dcfifo_mixed_widths|dcfifo_a:auto_generated|dffpipe_a:wraclr[expr {$reg / 2}]|stage$reg"
}
proc get_node_info {option reg} {return "cell$reg"}
proc get_pin_info {option pin} {
    switch -- $option {
        -name {return "mock|wraclr|stage$pin|clrn"}
        -is_in_pin {return [expr {$::test_case ne "not_input"}]}
        -suffix {
            if {$::test_case eq "data_pin"} {return d}
            return clrn
        }
        -parent_cell {
            if {$::test_case eq "wrong_cell" && $pin == 7} {return unrelated}
            if {$::test_case eq "duplicate_cell" && $pin == 7} {return cell0}
            return "cell$pin"
        }
    }
}
proc get_registers {args} {
    set pattern [lindex $args end]
    if {[llength $pattern] == 2} {
        set result {}
        foreach name $pattern {
            lappend result [string range $name [expr {[string last stage $name] + 5}] end]
        }
        return $result
    }
    if {$::test_case in {empty absent foxhunt required_absent}} {return {}}
    if {[string first :wraclr $pattern] >= 0} {
        if {$::test_case eq "missing_registers"} {return {}}
        if {$::test_case eq "missing_stage"} {return {0 1 2 3 4 5 6}}
    }
    return {0 1 2 3 4 5 6 7}
}
proc get_pins {args} {
    if {$::test_case in {empty absent foxhunt required_absent}} {return {}}
    if {$::test_case eq "missing_pins"} {return {0 1 2 3 4 5 6}}
    if {$::test_case eq "missing_stage"} {return {0 1 2 3 4 5 6}}
    return {0 1 2 3 4 5 6 7}
}
proc report_timing {args} {
    set kind [string range [lindex $args 0] 1 end]
    set masked [expr {[lsearch -exact $args -false_path] >= 0}]
    if {$masked} {
        if {$::test_case in [list masked_$kind partial_$kind]} {return {1 0.100}}
        return {0 0.000}
    }
    if {$::test_case in [list masked_$kind missing_$kind] ||
        ($::test_case eq "last_corner" && $::current_corner eq "fast0")} {
        return {0 0.000}
    }
    if {$::test_case eq "negative_$kind"} {return {1 -0.001}}
    return {1 0.100}
}
set failures 0
foreach test_case {healthy empty absent foxhunt required_absent missing_registers missing_pins
                   missing_stage not_input data_pin wrong_cell duplicate_cell
                   masked_setup masked_hold partial_setup partial_hold
                   missing_setup missing_hold negative_setup negative_hold last_corner} {
    set quartus(args) {mock hosted}
    if {$test_case eq "foxhunt"} {set quartus(args) {mock foxhunt}}
    set result [catch {source $check_script} message]
    set expected [expr {$test_case ni {healthy empty absent foxhunt}}]
    if {$result != $expected} {
        puts stderr "FAIL: FIFO timing case=$test_case result=$result expected=$expected: $message"
        incr failures
    }
    if {!$result} {
        set report [open output_files/[lindex $quartus(args) 1].fifo_timing.rpt]
        set text [read $report]
        close $report
        if {[lindex [split [string trim $text] \n] end] ne "FIFO timing coverage complete"} {
            error "Incomplete FIFO coverage receipt"
        }
        if {$test_case in {empty absent foxhunt} && [regexp -all {absent mixed-width} $text] != 4} {
            error "Absence was not reported at every corner"
        }
        if {$test_case eq "healthy" && [regexp -all {checked 4 chains, 8 clear pins} $text] != 4} {
            error "Fitted chains were not checked at every corner"
        }
    }
    puts "FIFO timing case=$test_case rejected=$result"
}
if {$failures} {error "$failures FIFO timing control failures"}
set build [open [file join [file dirname $check_script] build_bladerf.sh]]
set build_text [read $build]
close $build
if {![regexp {(?m)^if \[\[ \$\{flow\} == "full" \]\]; then\n    quartus_sta[^\n]*\\\n        "\$PROJECT_NAME" "\$rev"\nfi$} $build_text flow_block]} {
    error "Post-fit FIFO timing check is not in the full build flow"
}
set tools [file join [pwd] {flow tools}]
file mkdir $tools
set tool [open [file join $tools quartus_sta] w]
puts $tool {#!/bin/sh
printf '%s\n' "$@" > "$FIFO_FLOW_LOG"
exit "$FIFO_FLOW_STATUS"}
close $tool
file attributes [file join $tools quartus_sta] -permissions 0755
foreach {flow tool_status expected} {full 0 0 full 17 17 gen 0 0 synth 0 0} {
    set logfile [file join [pwd] "flow-$flow-$tool_status.log"]
    set result [catch {exec env "PATH=$tools:$::env(PATH)" \
        "SCRIPT_DIR=source root" "PROJECT_NAME=project words" rev=hosted \
        "flow=$flow" "FIFO_FLOW_STATUS=$tool_status" "FIFO_FLOW_LOG=$logfile" \
        bash -ec $flow_block 2>@1} message options]
    set code 0
    if {$result} {
        if {[lindex [dict get $options -errorcode] 0] ne "CHILDSTATUS"} {
            error $message
        }
        set code [lindex [dict get $options -errorcode] 2]
    }
    if {$code != $expected || [file exists $logfile] != ($flow eq "full")} {
        error "Wrong FIFO flow invocation: flow=$flow exit=$code expected=$expected"
    }
    if {$flow eq "full"} {
        set log [open $logfile]
        set arguments [split [string trim [read $log]] \n]
        close $log
        if {$arguments ne [list --64bit -t {source root/check_fifo_timing.tcl} {project words} hosted]} {
            error "Wrong post-fit FIFO check arguments: $arguments"
        }
    }
    puts "FIFO build flow=$flow tool_status=$tool_status exit=$code"
}
set source_file [lindex $argv 2]
set source [open $source_file]
set vhdl [read $source]
close $source
if {![regexp {SDC_STATEMENT ""([^\n]*)"""} $vhdl unused source_constraint]} {
    error "Missing common FIFO source constraint"
}
rename get_pins control_get_pins
rename get_registers control_get_registers
proc get_pins {args} {
    if {![string match {*|clrn} [lindex $args end]]} {
        error "Common FIFO exception selects non-clear pins"
    }
    return $::attribute_pins
}
proc get_registers {args} {return {r0 r1}}
proc set_false_path {args} {
    if {[llength $args] != 2 || [lindex $args 0] ne "-to" ||
        [lindex $args 1] ne $::attribute_pins || ![llength $::attribute_pins]} {
        error "Common FIFO source exception has wrong or empty target collection"
    }
    incr ::attribute_calls
}
foreach attribute_pins {{p0 p1} {}} {
    set attribute_calls 0
    eval $source_constraint
    if {$attribute_calls != ([llength $attribute_pins] > 0)} {
        error "Common FIFO source did not handle present/absent reset pins"
    }
    puts "FIFO source clear-pins=[llength $attribute_pins] exceptions=$attribute_calls"
}
puts "PASS: 27 FIFO timing coverage controls"

set source [open [file join [file dirname $check_script] ../fpga/platforms/bladerf/constraints/bladerf.sdc]]
set classic_sdc [read $source]
close $source
if {![regexp {(?s)# Exceptions\n(.*?)# Expansion ports} $classic_sdc unused reset_constraints]} {
    error "Missing classic reset constraints"
}
rename get_pins {}
rename get_registers {}
rename get_pin_info {}
rename set_false_path {}
proc get_registers {args} {
    set pattern [lindex $args end]
    if {$::test_case eq "classic_absent"} {return {}}
    switch -- $pattern {
        {reset_synchronizer:U_tx_reset|sync} {
            if {$::test_case eq "classic_missing_source"} {return {}}
            return tx_reset
        }
        {fx3_gpif*rx_enable} {return rx_enable}
        {tx_*fifo:U_tx_*_fifo|common_dcfifo:U_common_dcfifo|dcfifo*:auto_generated|dffpipe_3dc:wraclr|dffe*a[0]} {
            return {tx0 tx1 tx2 tx3}
        }
        {rx_meta_fifo*:wraclr|*} {return {meta0 meta1}}
        {rx_fifo*:wraclr|*} {
            if {$::test_case eq "classic_absent_rx"} {return {}}
            return {rx0 rx1}
        }
        default {error "Unexpected classic register filter: $pattern"}
    }
}
proc get_cell_info {option cell} {return $cell}
proc get_pins {args} {
    if {![regexp {^cell(.+)\|clrn$} [lindex $args end] unused reg]} {
        error "Classic exception selects non-clear pins"
    }
    if {$::test_case eq "classic_missing_pin" && $reg eq "tx0"} {return {}}
    return "pin:$reg"
}
proc get_pin_info {option pin} {
    if {$option eq "-suffix"} {
        if {$::test_case eq "classic_data_pin"} {return d}
        return clrn
    }
    if {$option eq "-parent_cell"} {
        if {$::test_case eq "classic_wrong_pin"} {return unrelated}
        return "cell[string range $pin 4 end]"
    }
    error "Unexpected classic pin query: $option"
}
proc set_false_path {args} {
    set from [lindex $args 1]
    set to [lindex $args 3]
    if {[string match {*compare_time*} $to]} {return}
    if {$from ni {tx_reset rx_enable} || ![string match {pin:*} $to]} {
        error "Classic reset exception uses unresolved or register targets"
    }
    lappend ::classic_calls $to
}
foreach test_case {classic_healthy classic_absent classic_absent_rx
                   classic_missing_source classic_missing_pin
                   classic_wrong_pin classic_data_pin} {
    set classic_calls {}
    set result [catch {eval $reset_constraints} message]
    set expected [expr {$test_case ni {classic_healthy classic_absent classic_absent_rx}}]
    set expected_calls 8
    if {$test_case eq "classic_absent"} {set expected_calls 0}
    if {$test_case eq "classic_absent_rx"} {set expected_calls 6}
    if {$result != $expected || (!$result &&
        [llength [lsort -unique $classic_calls]] != $expected_calls)} {
        puts stderr "FAIL: Classic reset case=$test_case result=$result expected=$expected calls=$classic_calls: $message"
        incr failures
    }
    puts "Classic reset case=$test_case rejected=$result calls=[llength $classic_calls]"
}
if {$failures} {error "$failures classic reset constraint control failures"}
puts "PASS: 7 classic reset constraint controls"
