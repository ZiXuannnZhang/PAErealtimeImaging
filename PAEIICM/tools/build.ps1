param([switch]$Test)
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot)
$kit = 'D:\Qt\Qt6.8.0'
$qt = "$kit\6.8.0\mingw_64"
$env:Path = "$kit\Tools\mingw1310_64\bin;$kit\Tools\CMake_64\bin;$kit\Tools\Ninja;$qt\bin;$env:Path"
function Assert-CommandExit {
    if ($LASTEXITCODE -ne 0) { throw "Command failed with exit code $LASTEXITCODE" }
}
$cmakeText = Get-Content -LiteralPath (Join-Path $PWD 'CMakeLists.txt') -Raw
$verMatch = [regex]::Match($cmakeText, 'project\(\s*PAEIICM\s+VERSION\s+(\d+)\.(\d+)\.(\d+)\b')
if (!$verMatch.Success) { throw 'Cannot parse project(PAEIICM VERSION X.Y.Z) from CMakeLists.txt' }
$verTag = "$($verMatch.Groups[1].Value).$($verMatch.Groups[2].Value).$($verMatch.Groups[3].Value)"
$exeName = "PAEIICM_v_$($verMatch.Groups[1].Value)_$($verMatch.Groups[2].Value)_$($verMatch.Groups[3].Value).exe"
$bin = Join-Path $PWD 'bin'
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release "-DQt6_DIR=$qt\lib\cmake\Qt6"
Assert-CommandExit
cmake --build build/release --parallel 5
Assert-CommandExit
$exe = Join-Path $bin $exeName
if (!(Test-Path -LiteralPath $exe)) { throw "Expected executable not found: $exe" }
# This fixed MinGW Widgets kit uses Fusion, PNG resources and an ICO.
# Deploy its imports explicitly, including the offline platform for tests.
# A running previous version may still hold identical runtime libraries open.
function Get-RuntimeHash([string]$Path) {
    $sha = [Security.Cryptography.SHA256]::Create()
    $stream = [IO.File]::OpenRead($Path)
    try { return [BitConverter]::ToString($sha.ComputeHash($stream)) }
    finally { $stream.Dispose(); $sha.Dispose() }
}
function Copy-RuntimeFile([string]$Source, [string]$Target) {
    if ((Test-Path -LiteralPath $Target) -and
        (Get-RuntimeHash $Source) -eq (Get-RuntimeHash $Target)) { return }
    Copy-Item -LiteralPath $Source -Destination $Target -Force
}
foreach ($dll in 'Qt6Core.dll','Qt6Gui.dll','Qt6Widgets.dll') {
    Copy-RuntimeFile "$qt\bin\$dll" "$bin\$dll"
}
foreach ($dll in 'libgcc_s_seh-1.dll','libstdc++-6.dll','libwinpthread-1.dll') {
    Copy-RuntimeFile "$kit\Tools\mingw1310_64\bin\$dll" "$bin\$dll"
}
foreach ($plugin in 'platforms\qwindows.dll','platforms\qoffscreen.dll','imageformats\qico.dll') {
    $target = Join-Path $bin $plugin
    New-Item -ItemType Directory -Force -Path (Split-Path $target) | Out-Null
    Copy-RuntimeFile "$qt\plugins\$plugin" $target
}
$otherExes = Get-ChildItem -LiteralPath $bin -Filter 'PAEIICM_v_*.exe' -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -ne $exeName }
foreach ($old in $otherExes) {
    Write-Warning "Older version binary present in bin/: $($old.Name) (current: $exeName)"
}
Write-Output "Deployed $exe"
if ($Test) {
    & (Join-Path $PSScriptRoot 'check_firmware.ps1')
    & build\release\paf8_core_tests.exe
    Assert-CommandExit
    Write-Output 'paf8_core_tests exit=0'
    $sandbox = Join-Path $env:TEMP ("paeiicm-" + [guid]::NewGuid())
    New-Item -ItemType Directory -Path $sandbox | Out-Null
    $verOut = Join-Path $sandbox 'version.txt'
    $vp = Start-Process -FilePath $exe -WindowStyle Hidden -ArgumentList '--version' -RedirectStandardOutput $verOut -Wait -PassThru
    if ($vp.ExitCode -ne 0) { throw "--version failed with exit=$($vp.ExitCode)" }
    $verLine = (Get-Content -LiteralPath $verOut -Raw -Encoding UTF8).Trim()
    Write-Output "Version check: $verLine"
    if (!$verLine.StartsWith("PAEIICM v$verTag ")) { throw "Unexpected --version output: $verLine" }
    $log = Join-Path $sandbox 'ui.log'
    $config = Join-Path $sandbox 'config.json'
    # Only deny file creation within this newly-created test directory.
    if ($PSVersionTable.PSEdition -eq 'Desktop') {
        Import-Module (Join-Path $PSHOME 'Modules\Microsoft.PowerShell.Security') -ErrorAction SilentlyContinue
    }
    $readonlyDir = New-Item -ItemType Directory -Path (Join-Path $sandbox "readonly")
    $sid = [System.Security.Principal.WindowsIdentity]::GetCurrent().User
    $acl = Get-Acl -LiteralPath $readonlyDir.FullName
    $deny = New-Object System.Security.AccessControl.FileSystemAccessRule($sid, "CreateFiles", "Deny")
    $acl.AddAccessRule($deny)
    Set-Acl -LiteralPath $readonlyDir.FullName -AclObject $acl
    $env:PAF8_TEST_READONLY = $readonlyDir.FullName
    try {
        $ui = Start-Process -FilePath $exe -WindowStyle Hidden -ArgumentList "--test-ui --config ""$config"" --log ""$log""" -Wait -PassThru
    } finally {
        Remove-Item Env:PAF8_TEST_READONLY -ErrorAction SilentlyContinue
        $acl.RemoveAccessRule($deny) | Out-Null
        Set-Acl -LiteralPath $readonlyDir.FullName -AclObject $acl
        Remove-Item -LiteralPath $readonlyDir.FullName -Force -ErrorAction SilentlyContinue
    }
    if (Test-Path $log) { Get-Content $log -Encoding UTF8 }
    Write-Output "--test-ui exit=$($ui.ExitCode)"
    if ($ui.ExitCode -ne 0) { throw "UI test failed ($sandbox)" }
    Remove-Item -LiteralPath $verOut,$log,$config -Force -ErrorAction SilentlyContinue
    if (!(Get-ChildItem -LiteralPath $sandbox -Force)) { Remove-Item -LiteralPath $sandbox }
}
