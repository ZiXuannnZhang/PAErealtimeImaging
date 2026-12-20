param([string]$Compiler, [switch]$IfNeeded)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')
$root = Split-Path $PSScriptRoot -Parent
$source = Join-Path $root 'host_interop'
$out = Join-Path $root 'build\host_interop\Release'
$exe = Join-Path $out 'host_interop.exe'
$manifest = Join-Path $out 'host_interop.sha256'
# Windows PowerShell and pwsh sort punctuation differently by default.
[string[]]$names = (Get-ChildItem -LiteralPath $source -File).Name
[Array]::Sort($names, [StringComparer]::Ordinal)
$hashes = @($names | ForEach-Object { "$(Get-Paf8Hash (Join-Path $source $_))  $_" })
$hashes += "$(Get-Paf8Hash $PSCommandPath)  build_host_interop.ps1"
if ($IfNeeded -and (Test-Path -LiteralPath $exe) -and (Test-Path -LiteralPath $manifest)) {
    $expected = $hashes + "$(Get-Paf8Hash $exe)  host_interop.exe"
    if (($expected -join '|') -ceq ((Get-Content -LiteralPath $manifest) -join '|')) {
        Write-Output "Using verified local build: $exe"
        return
    }
}
if (!$Compiler) {
    foreach ($tool in 'cl.exe','g++.exe') {
        $found = Get-Command $tool -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($found) { $Compiler = $found.Source; break }
    }
}
if (!$Compiler) { throw 'Use an x64 MSVC developer shell or pass -Compiler <path to MinGW-w64 g++.exe>.' }
$compilerPath = (Get-Command $Compiler -CommandType Application -ErrorAction Stop).Source
New-Item -ItemType Directory -Force -Path $out | Out-Null
Push-Location -LiteralPath $out
try {
    $files = @((Join-Path $source 'host_interop.cpp'), (Join-Path $source 'fpga_control.cpp'))
    if ([IO.Path]::GetFileName($compilerPath) -ieq 'cl.exe') {
        & $compilerPath /nologo /std:c++17 /EHsc /utf-8 /O2 /MT /W3 @files /Fe:host_interop.exe
    } else {
        & $compilerPath -std=c++17 -O2 -Wall -Wextra -Werror -municode -static -s '-Wl,--no-insert-timestamp' @files -o host_interop.exe
    }
    if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $exe)) { throw 'host_interop compilation failed' }
    $digest = Get-Paf8Hash $exe
    Set-Content -LiteralPath $manifest -Encoding ascii -Value ($hashes + "$digest  host_interop.exe")
    Write-Output "HOST_INTEROP_BUILD_PASS $exe SHA256=$digest"
} finally { Pop-Location }
