param([string]$VivadoBin='C:\Xilinx\Vivado\2020.2\bin')
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'common.ps1')
$out=Join-Path $root 'verification\gate'
& (Join-Path $PSScriptRoot 'build_host_interop.ps1') -IfNeeded
$stage=New-Paf8Stage 'PAF8_gate_'
New-Item -ItemType Directory -Path $out -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $root 'release\paf8_v6_8_routed.dcp'),(Join-Path $root 'sim\tb_paf8_uart.sv'),(Join-Path $root 'scripts\export_netlist.tcl'),(Join-Path $root 'scripts\run_sim.tcl') -Destination $stage
Push-Location $stage
try {
    $interop=Join-Path $root 'build\host_interop\Release\host_interop.exe'
    & $interop export $stage
    if($LASTEXITCODE -ne 0){throw 'Host vector export failed'}
    & (Join-Path $VivadoBin 'vivado.bat') -mode batch -nojournal -source export_netlist.tcl
    if($LASTEXITCODE -ne 0){throw 'Netlist export failed'}
    $glbl=Join-Path (Split-Path $VivadoBin -Parent) 'data\verilog\src\glbl.v'
    & (Join-Path $VivadoBin 'xvlog.bat') --sv paf8_netlist.v tb_paf8_uart.sv $glbl
    if($LASTEXITCODE -ne 0){throw 'Netlist compile failed'}
    # Full testbench assertions remain active. Avoid the 2020.2 generated-C
    # failure in optional netlist waveform-debug instrumentation.
    & (Join-Path $VivadoBin 'xelab.bat') tb_paf8_uart glbl -L unisims_ver -s gate_sim -debug off -mt off -log elaborate_gate.log
    if($LASTEXITCODE -ne 0){throw 'Netlist elaboration failed'}
    & (Join-Path $VivadoBin 'xsim.bat') gate_sim -tclbatch run_sim.tcl -log simulate_gate.log
    if($LASTEXITCODE -ne 0 -or !(Select-String -LiteralPath simulate_gate.log -Pattern PAF8_UART_PASS -Quiet)){throw 'Netlist simulation failed'}
    & $interop verify $stage | Tee-Object -FilePath host_interop.log
    if($LASTEXITCODE -ne 0){throw 'Netlist/PAimage interop failed'}
    Write-Output 'PAF8_GATE_PASS'
} finally {
    Get-ChildItem -LiteralPath $stage -File | Where-Object { $_.Extension -in '.log','.hex','.v' } | Copy-Item -Destination $out -Force
    Set-Content -LiteralPath (Join-Path $out 'staging_directory.txt') -Value $stage
    Pop-Location
}
