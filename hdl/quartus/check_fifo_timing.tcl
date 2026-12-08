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

load_package project
load_package sta

if {[llength $quartus(args)] != 2} {
    error "Usage: check_fifo_timing.tcl project revision"
}
set fifo_report {}
set fifo_status [catch {
    lassign $quartus(args) project revision
    project_open -revision $revision $project
    set fifo_report [open "output_files/$revision.fifo_timing.rpt" w]
    create_timing_netlist
    set corners [get_available_operating_conditions]
    delete_timing_netlist
    if {![llength $corners]} {
        error "No operating conditions available for FIFO timing coverage"
    }
    foreach corner $corners {
        create_timing_netlist $corner
        read_sdc
        update_timing_netlist
        set mixed [get_registers -nowarn {*common_dcfifo:*|dcfifo_mixed_widths:*|*}]
        set registers [get_registers -nowarn {*fifo_gen:U_dcfifo_mixed_widths|dcfifo_*:auto_generated|dffpipe_*:wraclr|*}]
        set pins [get_pins -nowarn -compatibility_mode {*U_common_dcfifo|*mixed_fifo_gen:U_dcfifo_mixed_widths|auto_generated|wraclr|dffe*a[0]|clrn}]
        set count [get_collection_size $registers]
        if {!$count} {
            if {[get_collection_size $mixed] || [get_collection_size $pins] ||
                ([get_global_assignment -name FAMILY] eq "Cyclone V" &&
                 [lsearch -exact {hosted wlan} $revision] >= 0)} {
                error "Missing fitted FIFO reset-release registers at $corner"
            }
            puts $fifo_report "$corner: absent mixed-width FIFO reset block"
            delete_timing_netlist
            continue
        }
        set register_cells {}
        set pin_cells {}
        set pin_names [dict create]
        set register_names [dict create]
        set chains [dict create]
        foreach_in_collection reg $registers {
            lappend register_cells [get_node_info -cell $reg]
            set name [get_register_info -name $reg]
            dict set register_names [get_node_info -cell $reg] $name
            set chain [join [lrange [split $name |] 0 end-1] |]
            dict lappend chains $chain $name
        }
        foreach_in_collection pin $pins {
            if {![get_pin_info -is_in_pin $pin] ||
                [get_pin_info -suffix $pin] ne "clrn"} {
                error "FIFO reset exception targets a non-clear input pin"
            }
            set cell [get_pin_info -parent_cell $pin]
            lappend pin_cells $cell
            dict set pin_names $cell [get_pin_info -name $pin]
        }
        if {[lsort $register_cells] ne [lsort $pin_cells] ||
            [llength [lsort -unique $register_cells]] != $count} {
            error "FIFO asynchronous-clear pin coverage is incomplete"
        }
        dict for {cell name} $register_names {
            puts $fifo_report "$corner: clear_pin [dict get $pin_names $cell] parent $name"
        }
        dict for {chain names} $chains {
            if {[llength $names] != 2} {
                error "Expected two fitted reset-release stages: $chain"
            }
            set stages [get_registers -nowarn $names]
            if {[get_collection_size $stages] != 2} {
                error "Missing fitted reset-release stage: $chain"
            }
            foreach kind {setup hold} {
                set timed [report_timing -$kind -from $stages -to $stages -npaths 2 -detail summary]
                set masked [report_timing -$kind -false_path -from $stages -to $stages -npaths 2 -detail summary]
                if {[lindex $timed 0] != 1 || [lindex $timed 1] < 0 ||
                    [lindex $masked 0] != 0} {
                    error "Missing, masked or failing $kind path at $corner: $chain (timed=$timed, masked=$masked)"
                }
                puts $fifo_report "$corner: $chain $kind [lindex $timed 1] ns"
            }
        }
        puts $fifo_report "$corner: checked [dict size $chains] chains, $count clear pins"
        delete_timing_netlist
    }
    puts $fifo_report "FIFO timing coverage complete"
} fifo_error]
if {$fifo_report ne {}} {
    if {$fifo_status} {
        puts $fifo_report "FAILED: $fifo_error"
    }
    close $fifo_report
}
catch {delete_timing_netlist}
catch {project_close}
if {$fifo_status} {
    error $fifo_error
}
