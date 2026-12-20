# Source checks only. Hardware simulation and implementation require Vivado.
$ErrorActionPreference = 'Stop'
$fw = Join-Path (Split-Path $PSScriptRoot) 'firmware_v6_8'
function Assert-SourceContains([string]$relative, [string[]]$patterns) {
    $text = Get-Content -LiteralPath (Join-Path $fw $relative) -Raw
    foreach ($pattern in $patterns) {
        if (!$text.Contains($pattern)) { throw "$relative missing $pattern" }
    }
}
if (@(Get-ChildItem "$fw\rtl\*.sv").Count -ne 7 -or @(Get-ChildItem "$fw\sim\tb_*.sv").Count -ne 8) {
    throw 'Incomplete firmware source tree'
}
$sha = [System.Security.Cryptography.SHA256]::Create()
try {
    $hash = [BitConverter]::ToString($sha.ComputeHash([IO.File]::ReadAllBytes("$fw\persistent\zynq_fsbl.elf"))).Replace('-','')
} finally { $sha.Dispose() }
if ($hash -ne 'e69bc124d76f6eeecaebd1ff6a5fb354576f41937571d61b0c6458762a8eb569') { throw 'Unexpected FSBL' }
Assert-SourceContains 'rtl/paf8_core.sv' @(
    "scan_none = (payload[37] == 8'd255)", 'scan_none && (length == 54)',
    "(payload[4] == 8'd255) && (enable_mask[2:0] == 3'b000)", 'no_motor_motion_valid || motor_motion_valid',
    'scan_axis<3 && enable_mask[scan_axis[1:0]]', 'candidate_run_end!=0 && !candidate_run_end[63]',
    'completion_valid && grouping_valid && state==ARMED && motion_valid', 'response[7]=6; response[8]=8'
)
Assert-SourceContains 'sim/tb_paf8_core.sv' @(
    'reply[7]==6 && reply[8]==8', "reject68(8'h19,54,255)", "reject68(8'h1a,54,255)",
    "reject68(8'h1c,54,255)", "reject68(8'h18,46,255)", "reject68(8'h18,62,255)",
    "reject68(8'h18,78,255)", "reject68(8'h18,54,1)", 'borrow without edge',
    'continuous past deadline', 'DONE after completion counter', 'Unexpected STEP or DIR'
)
Assert-SourceContains 'constraints/paf8_top.xdc' @(
    'set_property DRIVE 16 [get_ports {pulse_out[*] motor_dir[*]}]',
    'set_property SLEW SLOW [get_ports {pulse_out[*] motor_dir[*]}]',
    'set_property DRIVE 8 [get_ports {uart_txd led[*] switch_addr[*] laser_alarm}]'
)
foreach ($script in 'create_project.tcl','bootbin.bif','run_checks.ps1','build_boot.ps1','verify_boot_image.cjs') {
    Assert-SourceContains "scripts/$script" @('paf8_v6_8.bit')
}
if (Select-String -Path "$fw\scripts\*" -SimpleMatch 'v6_7' -Quiet) { throw 'Stale firmware artifact reference' }
Assert-SourceContains 'rtl/paf8_core.sv' @(
    "buzzer_fire=accept && command==8'h27 && length==1 && payload[0]<=1",
    'else if(buzzer_fire) buzzer_alert_only<=payload[0][0]', "8'h27: if(length!=1) reason=2", 'else if(payload[0]>1) reason=5'
)
Assert-SourceContains 'rtl/paf8_top.sv' @('.buzzer_alert_only(buzzer_alert_only)', '.alert_only(buzzer_alert_only)')
Assert-SourceContains 'rtl/paf8_buzzer.sv' @(
    'SHORT_TICKS=30*TICKS_PER_MS', 'LONG_TICKS=30*TICKS_PER_MS','REMINDER_TICKS=2000*TICKS_PER_MS',
    "requests=alert_only ? (pending & 5'b11000) : pending", '(!alert_only || is_alert_code)',
    'alert_only && is_normal_active', '!laser_active || alert_only', 'laser_due && !alert_only',
    'active_event<=0;remaining<=0;ticks<=0'
)
$rtl = Get-Content "$fw/rtl/paf8_buzzer.sv" -Raw
if ($rtl.IndexOf('requests=alert_only') -gt $rtl.IndexOf('chosen=0') -or
    $rtl.IndexOf('active_event!=STOPPED') -gt $rtl.IndexOf('alert_only && is_normal_active')) {
    throw 'Check request filtering and alarm priority'
}
Assert-SourceContains 'sim/tb_paf8_buzzer.sv' @(
    'pattern(1,2,30);pattern(2,1,30);pattern(3,3,30);pattern(4,2,30);pattern(5,3,30)',
    'widths[i]==90','alarm(4,2,0);alarm(5,3,0);alarm(4,2,1);alarm(5,3,1)',
    'cancel_normal(1);cancel_normal(2);cancel_normal(3)', 'filter before chosen',
    'alert only silence','no reminder replay','cancel due reminder','cancel active reminder'
)
Assert-SourceContains 'sim/tb_paf8_core.sv' @(
    "send_packet(8'h27,1)",'mode zero','mode one','empty mode','long mode','invalid mode',
    'CONFIG preserves mode','STOP preserves mode'
)
Assert-SourceContains 'scripts/run_checks.ps1' @('tb_paf8_buzzer.sv','tb_paf8_core.sv','PAF8_SIMULATION_PASS')
Write-Output 'F08 static PASS (BUZZER_MODE, 30 ms, alert priority, benches)'
Write-Output "E10 static PASS (7 RTL, 8 benches, FSBL SHA256=$hash)"
