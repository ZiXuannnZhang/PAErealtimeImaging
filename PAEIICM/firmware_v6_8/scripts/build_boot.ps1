param([string]$VivadoBin='C:\Xilinx\Vivado\2020.2\bin')
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'common.ps1')
$out=Join-Path $root 'persistent'
$sourceFsbl=Join-Path $out 'zynq_fsbl.elf'
if((Get-Paf8Hash $sourceFsbl) -ne 'e69bc124d76f6eeecaebd1ff6a5fb354576f41937571d61b0c6458762a8eb569'){throw 'Unexpected FSBL'}
$inputs=Get-Content -LiteralPath (Join-Path $root 'release\build_inputs.json') -Raw | ConvertFrom-Json
if (!$inputs.'release/paf8_v6_8.bit') { throw 'Missing bitstream digest. Run run_checks.ps1 -Build first.' }
foreach($entry in $inputs.PSObject.Properties){
    if((Get-Paf8Hash (Join-Path $root $entry.Name)) -ne $entry.Value){throw 'Source changed since implementation'}
}
$stage=New-Paf8Stage 'PAF8_boot_'
New-Item -ItemType Directory -Path $out -Force | Out-Null
Copy-Item -LiteralPath $sourceFsbl,(Join-Path $root 'release\paf8_v6_8.bit'),(Join-Path $PSScriptRoot 'bootbin.bif') -Destination $stage
Push-Location $stage
try {
    & (Join-Path $VivadoBin 'bootgen.bat') -image bootbin.bif -arch zynq -o BOOT.bin -w on
    if($LASTEXITCODE -ne 0){throw 'Boot image generation failed'}
    Copy-Item -LiteralPath BOOT.bin -Destination $out
    Set-Content -LiteralPath (Join-Path $out 'bootbin.bif') -Encoding ascii -Value "the_ROM_image:`n{`n    [bootloader] zynq_fsbl.elf`n    ../release/paf8_v6_8.bit`n}"
    Write-Output 'PAF8_BOOT_GENERATED_NOT_PROGRAMMED'
} finally { Pop-Location }
