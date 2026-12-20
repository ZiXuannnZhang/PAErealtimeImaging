# Build a portable Windows directory, including only the two required host build outputs.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
& (Join-Path $PSScriptRoot 'test_host_interop.ps1')
Add-Type -AssemblyName System.IO.Compression.FileSystem
$base = Join-Path $root 'build'
$tmp = Join-Path $base ('pack-' + [guid]::NewGuid().ToString('N'))
$dest = Join-Path $tmp 'firmware_v6_8'
$bin = 'build\host_interop\Release'
$zip = Join-Path $base 'PAF8_v6_8_Windows.zip'
try {
    New-Item -ItemType Directory -Path (Join-Path $dest $bin),(Join-Path $dest 'persistent') | Out-Null
    foreach ($entry in 'scripts','host_interop','rtl','sim','constraints','README.md','FPGA_INTERFACE.md','BUILD_AND_FLASH.md') {
        Copy-Item -LiteralPath (Join-Path $root $entry) -Destination $dest -Recurse
    }
    foreach ($file in 'persistent\zynq_fsbl.elf',"$bin\host_interop.exe","$bin\host_interop.sha256") {
        Copy-Item -LiteralPath (Join-Path $root $file) -Destination (Join-Path $dest $file)
    }
    $archive = Join-Path $tmp 'PAF8_v6_8_Windows.zip'
    [IO.Compression.ZipFile]::CreateFromDirectory($dest,$archive,[IO.Compression.CompressionLevel]::Optimal,$true)
    Copy-Item -LiteralPath $archive -Destination $zip -Force
    Write-Output "Package: $zip"
} finally {
    if ((Split-Path $tmp -Parent) -eq $base -and (Split-Path $tmp -Leaf) -match '^pack-[0-9a-f]{32}$' -and (Test-Path -LiteralPath $tmp)) {
        Remove-Item -LiteralPath $tmp -Recurse -Force
    }
}
