# Tune Realtek USB 10GbE Family Controller for low-latency / burst UDP DAQ capture.
# Must be run elevated (Administrator). Writes a summary log to $LogPath.
param(
    [string]$LogPath = (Join-Path $env:TEMP 'realtek_10gbe_tune.log')
)

$ErrorActionPreference = 'Stop'
$lines = New-Object System.Collections.Generic.List[string]
function Log([string]$msg) {
    $lines.Add($msg)
    Write-Host $msg
}

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    Log 'ERROR: This script requires Administrator privileges.'
    $lines | Set-Content -Path $LogPath -Encoding UTF8
    exit 5
}

$nic = Get-NetAdapter | Where-Object { $_.InterfaceDescription -like '*Realtek USB 10GbE*' } | Select-Object -First 1
if (-not $nic) {
    Log 'ERROR: Realtek USB 10GbE Family Controller not found.'
    $lines | Set-Content -Path $LogPath -Encoding UTF8
    exit 2
}

Log "Target adapter: Name=$($nic.Name) | Desc=$($nic.InterfaceDescription) | PnP=$($nic.PnPDeviceID) | Status=$($nic.Status) | Speed=$($nic.LinkSpeed)"

# 1. Advanced adapter properties (apply with -NoRestart, then restart adapter once)
$desired = [ordered]@{
    '*EEE'                   = '0'
    'EnableExtraPowerSaving' = '0'
    '*IdleRestriction'       = '1'
    'GigaLite'               = '0'
    'EnableGreenEthernet'    = '0'
    'AdvancedEEE'            = '0'
    'EnableAdaptiveLinkCap'  = '0'
    'BatteryModeLinkSpeed'   = '0'
    'WolShutdownLinkSpeed'   = '2'
    '*PMARPOffload'          = '0'
    '*PMNSOffload'           = '0'
    '*WakeOnMagicPacket'     = '0'
    '*WakeOnPattern'         = '0'
    'WakeOnLinkChange'       = '0'
    '*RscIPv4'               = '0'
    '*RscIPv6'               = '0'
    '*RSS'                   = '1'
    '*NumRssQueues'          = '4'
    'ReceiveBufferLen'       = '256'
    'TransmitBufferLen'      = '256'
    'PendingReceives'        = '64'
    'PendingTransmits'       = '64'
}

$existing = @{}
foreach ($p in (Get-NetAdapterAdvancedProperty -Name $nic.Name)) {
    $existing[$p.RegistryKeyword] = $p
}

foreach ($kv in $desired.GetEnumerator()) {
    $k = $kv.Key
    $v = $kv.Value
    if (-not $existing.ContainsKey($k)) {
        Log "SKIP missing property: $k"
        continue
    }
    $cur = ($existing[$k].RegistryValue -join ',')
    if ($cur -eq $v) {
        Log "OK already set: $k = $v"
        continue
    }
    try {
        Set-NetAdapterAdvancedProperty -Name $nic.Name -RegistryKeyword $k -RegistryValue $v -NoRestart
        Log "SET $k : $cur -> $v"
    } catch {
        Log "FAIL $k ($cur -> $v): $($_.Exception.Message)"
    }
}

Log 'Restarting adapter to apply all advanced properties...'
Restart-NetAdapter -Name $nic.Name
Start-Sleep -Seconds 3

# 2. Disable Windows Power Plan USB Selective Suspend (AC & DC)
try {
    & powercfg /setacvalueindex SCHEME_CURRENT 2a737441-1930-4402-8d77-b2bebba308a3 48e6b7a6-50f5-4782-a5d4-53bb8f07e226 0 | Out-Null
    & powercfg /setdcvalueindex SCHEME_CURRENT 2a737441-1930-4402-8d77-b2bebba308a3 48e6b7a6-50f5-4782-a5d4-53bb8f07e226 0 | Out-Null
    & powercfg /setactive SCHEME_CURRENT | Out-Null
    Log 'SET PowerPlan USB Selective Suspend (AC & DC) -> 0 (Disabled)'
} catch {
    Log "FAIL PowerPlan USB Selective Suspend: $($_.Exception.Message)"
}

# 3. Disable Device Manager "Allow the computer to turn off this device to save power"
#    along the exact parent USB chain of this NIC.
try {
    $chain = New-Object System.Collections.Generic.List[string]
    $curId = $nic.PnPDeviceID
    for ($depth = 0; $depth -lt 8 -and $curId; $depth++) {
        $chain.Add($curId)
        $parentProp = Get-PnpDeviceProperty -InstanceId $curId -KeyName 'DEVPKEY_Device_Parent' -ErrorAction SilentlyContinue
        if ($parentProp -and $parentProp.Data) {
            $curId = [string]$parentProp.Data
        } else {
            break
        }
    }
    Log ("USB device chain: " + ($chain -join ' -> '))

    $pwrObjs = Get-CimInstance -Namespace root\wmi -ClassName MSPower_DeviceEnable -ErrorAction SilentlyContinue
    foreach ($devId in $chain) {
        $escaped = [Regex]::Escape($devId)
        $matched = $pwrObjs | Where-Object { $_.InstanceName -imatch $escaped }
        foreach ($obj in $matched) {
            if ($obj.Enable -eq $true) {
                $obj.Enable = $false
                Set-CimInstance -InputObject $obj
                Log "SET MSPower_DeviceEnable=False on $($obj.InstanceName)"
            } else {
                Log "OK MSPower_DeviceEnable already False on $($obj.InstanceName)"
            }
        }
    }
} catch {
    Log "WARN MSPower_DeviceEnable step: $($_.Exception.Message)"
}

# 4. Read back verification
$nicAfter = Get-NetAdapter -Name $nic.Name
Log "After restart: Status=$($nicAfter.Status) | LinkSpeed=$($nicAfter.LinkSpeed)"
Log '=== Verified Advanced Properties ==='
$afterMap = @{}
foreach ($p in (Get-NetAdapterAdvancedProperty -Name $nic.Name)) {
    $afterMap[$p.RegistryKeyword] = $p
}
foreach ($k in $desired.Keys) {
    if ($afterMap.ContainsKey($k)) {
        $p = $afterMap[$k]
        Log ("  {0,-24} = {1} ({2})" -f $k, ($p.RegistryValue -join ','), $p.DisplayValue)
    }
}

$lines | Set-Content -Path $LogPath -Encoding UTF8
Log "DONE. Log written to $LogPath"
exit 0
