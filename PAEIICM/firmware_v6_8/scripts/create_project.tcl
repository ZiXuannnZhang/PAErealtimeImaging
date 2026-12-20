# ASCII-only script; no hardware manager / programming operations.
set root [file normalize [file join [file dirname [info script]] ..]]
set_param general.maxThreads 1
create_project -force PAF8_v6_8 [file join $root build vivado] -part xc7z010clg400-1
set_property target_language Verilog [current_project]
add_files -norecurse [glob [file join $root rtl *.sv]]
add_files -fileset constrs_1 -norecurse [file join $root constraints paf8_top.xdc]
set_property top paf8_top [current_fileset]
set_property STEPS.SYNTH_DESIGN.ARGS.FLATTEN_HIERARCHY none [get_runs synth_1]
set_property STEPS.PLACE_DESIGN.TCL.PRE [file join $root scripts single_thread.tcl] [get_runs impl_1]
update_compile_order -fileset sources_1
if {[lindex $argv 0] eq "build"} {
    launch_runs synth_1 -jobs 4
    wait_on_run synth_1
    if {[get_property PROGRESS [get_runs synth_1]] ne "100%"} {error "Synthesis failed"}
    launch_runs impl_1 -to_step write_bitstream -jobs 4
    wait_on_run impl_1
    if {[get_property PROGRESS [get_runs impl_1]] ne "100%"} {error "Implementation failed"}
    open_run impl_1
    set out [file join $root release]
    file mkdir $out
    report_timing_summary -delay_type min_max -report_unconstrained -file [file join $out timing_summary.rpt]
    report_utilization -file [file join $out utilization.rpt]
    report_drc -file [file join $out drc.rpt]
    report_cdc -file [file join $out cdc.rpt]
    report_io -file [file join $out pins.rpt]
    check_timing -verbose -file [file join $out check_timing.rpt]
    if {[get_property SLACK [get_timing_paths -delay_type max -max_paths 1]] < 0} {error "Setup timing failed"}
    if {[get_property SLACK [get_timing_paths -delay_type min -max_paths 1]] < 0} {error "Hold timing failed"}
    file copy -force [file join $root build vivado PAF8_v6_8.runs impl_1 paf8_top.bit] [file join $out paf8_v6_8.bit]
    write_checkpoint -force [file join $out paf8_v6_8_routed.dcp]
    puts "PAF8_BUILD_PASS"
}
