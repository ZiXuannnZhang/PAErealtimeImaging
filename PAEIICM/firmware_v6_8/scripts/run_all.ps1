param([string]$VivadoBin='C:\Xilinx\Vivado\2020.2\bin')
$ErrorActionPreference='Stop'
foreach ($tool in 'xvlog','xelab','xsim','vivado','bootgen') {
    if (!(Test-Path -LiteralPath (Join-Path $VivadoBin "$tool.bat"))) { throw "Missing $tool.bat in $VivadoBin" }
}
& (Join-Path $PSScriptRoot 'run_checks.ps1') -VivadoBin $VivadoBin
& (Join-Path $PSScriptRoot 'run_checks.ps1') -VivadoBin $VivadoBin -Build
& (Join-Path $PSScriptRoot 'run_gate_check.ps1') -VivadoBin $VivadoBin
& (Join-Path $PSScriptRoot 'build_boot.ps1') -VivadoBin $VivadoBin
if (Get-Command node.exe -ErrorAction SilentlyContinue) {
    & node.exe (Join-Path $PSScriptRoot 'verify_boot_image.cjs')
    if ($LASTEXITCODE -ne 0) { throw 'BOOT.bin partition verification failed' }
} else {
    Write-Output 'BOOT.bin generated. Independent partition verification pending: node scripts/verify_boot_image.cjs'
}
