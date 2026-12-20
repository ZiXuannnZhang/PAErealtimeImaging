# Synthetic responses are never placed in a simulation directory.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
& (Join-Path $PSScriptRoot 'build_host_interop.ps1') -IfNeeded
$exe = Join-Path $root 'build\host_interop\Release\host_interop.exe'
$base = (Resolve-Path -LiteralPath (Join-Path $root 'build')).ProviderPath
$stage = Join-Path $base ('fixtures-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $stage | Out-Null

function Write-Reply([string]$Name, [int]$Op, [int[]]$Bytes, [int]$Delta=0) {
    $wire = @(85,$Op,$Bytes.Length) + $Bytes
    $wire += (($wire | Measure-Object -Sum).Sum + $Delta) -band 255
    [IO.File]::WriteAllLines((Join-Path $stage "rtl_$Name.hex"), [string[]]($wire | ForEach-Object { ([int]$_).ToString('x2') }))
}
function Assert-Rejected([string]$Case) {
    $ErrorActionPreference='Continue'
    & $exe verify $stage 2>$null | Out-Null
    if ($LASTEXITCODE -ne 1) { throw "Expected rejection: $Case" }
}
function Assert-Accepted {
    & $exe verify $stage | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Valid synthetic fixture rejected' }
}
try {
    & $exe export $stage
    if ($LASTEXITCODE -ne 0) { throw 'export failed' }
    $all = @(Get-ChildItem -LiteralPath $stage -Filter '*.hex')
    if ($all.Count -ne 1064) { throw 'Incomplete vector set' }
    foreach ($type in 'sync','nested','audit') {
        $count = @{sync=164; nested=55; audit=3}[$type]
        for ($n=0; $n -lt $count; ++$n) {
            foreach ($kind in 'config','motion') {
                $bytes = [IO.File]::ReadAllLines((Join-Path $stage "$($type)_$($kind)_$n.hex"))
                $length = if ($kind -eq 'config') {251} elseif ($type -eq 'nested') {46}
                          elseif ($type -eq 'audit' -or $n -ge 110) {78} elseif ($n -ge 56) {62} else {54}
                $command = if ($kind -eq 'config') {'21'} else {'25'}
                if ($bytes.Count -ne $length+4 -or $bytes[0] -ne '55' -or $bytes[1] -ne $command -or
                    [Convert]::ToInt32($bytes[2],16) -ne $length) { throw "Bad vector: $type $kind $n" }
                $sum = 0
                for ($i=0; $i -lt $bytes.Count-1; ++$i) { $sum += [Convert]::ToInt32($bytes[$i],16) }
                if (($sum -band 255) -ne [Convert]::ToInt32($bytes[-1],16)) { throw 'Vector checksum error' }
            }
        }
    }
    $caps = @(80,65,70,56,6,8,128,240,250,2,1,8,3,255)
    Write-Reply cap 184 $caps
    Write-Reply cap_recovery 184 $caps
    Write-Reply framing_error 175 @(36,7)
    $acks = @{config=33;aux=38;motion=37;start=34;stop=35}
    foreach ($key in $acks.Keys) { Write-Reply "$($key)_ack" 160 @($acks[$key]) }

    # Count active edges independently from the generated 32768-tick pin trace.
    $trace = [IO.File]::ReadAllLines((Join-Path $stage 'host_expected.hex'))
    if ($trace.Count -ne 32768) { throw 'Incomplete UART oracle' }
    $counts = @(0,0,0,0,0,0,0,0)
    $prior = 0
    foreach ($line in $trace) {
        $active = [Convert]::ToInt32($line,16) -bxor 170
        $rising = $active -band (-bnot $prior)
        if ($rising) {
            for ($i=0; $i -lt 8; ++$i) { if ($rising -band (1 -shl $i)) { $counts[$i]++ } }
        }
        $prior = $active
    }
    $status = @(3,0,1,120,86,52,18)
    foreach ($value in $counts) { $status += [BitConverter]::GetBytes([uint32]$value) }
    Write-Reply done 185 $status
    $status[0]=0
    Write-Reply stopped 185 $status
    Assert-Accepted
    for ($i=0; $i -lt $caps.Length; ++$i) {
        $bad = $caps.Clone()
        $bad[$i] = $bad[$i] -bxor 1
        Write-Reply cap 184 $bad
        Assert-Rejected "CAPS byte $i"
    }
    Write-Reply cap 184 $caps 1
    Assert-Rejected checksum
    Write-Reply cap 184 $caps
    $bad = $caps.Clone()
    $bad[5]=7
    Write-Reply cap_recovery 184 $bad
    Assert-Rejected '6.7 recovery'
    Write-Reply cap_recovery 184 $caps
    Write-Reply stopped 185 @(0,0,1)
    Assert-Rejected 'short STOP status'
    Write-Reply stopped 185 $status
    $status[0]=3
    $status[7]++
    Write-Reply done 185 $status
    Assert-Rejected 'wrong count'
    Write-Output "HOST_INTEROP_OFFLINE_PASS files=$($all.Count) nested=55 sync=164 audit=3 counts=$counts synthetic_rejections=18"
} finally {
    if ((Split-Path $stage -Parent) -eq $base -and (Split-Path $stage -Leaf) -match '^fixtures-[0-9a-f]{32}$') {
        Remove-Item -LiteralPath $stage -Recurse -Force
    }
}
