# Realtek USB / PCIe 10GbE capture adapters. Audit needs no elevation.
param(
    [string]$AdapterName = '',
    [string]$TargetIPv4 = '',
    [string]$DefaultCaptureIPv4 = '192.168.0.1',
    [switch]$AuditOnly,
    [switch]$DisableFlowControl,
    [string]$LogPath = (Join-Path $env:TEMP 'realtek_10gbe_tune.log')
)

$ErrorActionPreference = 'Stop'
$lines = New-Object System.Collections.Generic.List[string]
$failureCount = 0
function Log([string]$message) {
    $lines.Add($message)
    Write-Host $message
}
function RecordFailure([string]$message) {
    $script:failureCount++
    Log "FAIL $message"
}
function Finish([int]$code) {
    Log "Exit=$code failures=$failureCount"
    $lines | Set-Content -LiteralPath $LogPath -Encoding UTF8
    exit $code
}
function IsAdministrator {
    $principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
    $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}
function Supported($adapter) {
    $adapter.InterfaceDescription -like '*Realtek PCIe 10GbE*' -or
        $adapter.InterfaceDescription -like '*Realtek USB 10GbE*'
}
function ShowAdapters($items) {
    foreach ($item in $items) {
        Log "Index=$($item.InterfaceIndex) Name=$($item.Name) Desc=$($item.InterfaceDescription) PnP=$($item.PnPDeviceID) LinkSpeed=$($item.LinkSpeed)"
    }
}
function ReadProperties {
    $map = @{}
    foreach ($p in (Get-NetAdapterAdvancedProperty -Name $literalName -AllProperties)) {
        if ($p.Name -ne $nic.Name) { throw "Unexpected adapter: $($p.Name)" }
        Log ("RegistryKeyword={0} DisplayName={1} RegistryValue={2} DisplayValue={3} ValidRegistryValues={4} NumericMin={5} NumericMax={6} NumericStep={7}" -f
            $p.RegistryKeyword, $p.DisplayName, ($p.RegistryValue -join ','), $p.DisplayValue, ($p.ValidRegistryValues -join ','),
            $p.NumericParameterMinValue, $p.NumericParameterMaxValue, $p.NumericParameterStepValue)
        if ($p.RegistryKeyword) { $map[$p.RegistryKeyword] = $p }
    }
    return $map
}
function NumericRange($property) {
    $min = $max = $step = 0L
    if (![long]::TryParse([string]$property.NumericParameterMinValue, [ref]$min) -or
        ![long]::TryParse([string]$property.NumericParameterMaxValue, [ref]$max) -or
        $min -gt $max) { return $null }
    if (![long]::TryParse([string]$property.NumericParameterStepValue, [ref]$step) -or $step -le 0) {
        $step = 1L
    }
    return [pscustomobject]@{Min=$min; Max=$max; Step=$step}
}
function IsDeclaredValue($property, [string]$target) {
    if ($property.ValidRegistryValues) {
        return [string[]]$property.ValidRegistryValues -ccontains $target
    }
    $range = NumericRange $property
    $value = 0L
    return $null -ne $range -and [long]::TryParse($target, [ref]$value) -and
        $range.Min -le $value -and $value -le $range.Max -and
        ($value - $range.Min) % $range.Step -eq 0
}
function ApplyPower([string[]]$arguments) {
    try {
        & powercfg @arguments | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "exit=$LASTEXITCODE" }
        Log "SET powercfg $arguments"
    } catch { RecordFailure "powercfg $arguments $_" }
}

try {
    if (-not $AuditOnly -and -not (IsAdministrator)) {
        Log 'Administrator privileges required for tuning.'
        Finish 5
    }
    $adapters = @(Get-NetAdapter)
    $addresses = @(Get-NetIPAddress -AddressFamily IPv4)
    $captureIndices = @($addresses | Where-Object { $_.IPAddress -eq $DefaultCaptureIPv4 } |
        Select-Object -ExpandProperty InterfaceIndex -Unique)
    if ($AdapterName) {
        $matchesByNic = $adapters | Where-Object { $_.Name -eq $AdapterName }
    } elseif ($TargetIPv4) {
        $indices = @($addresses | Where-Object { $_.IPAddress -eq $TargetIPv4 } |
            Select-Object -ExpandProperty InterfaceIndex -Unique)
        $matchesByNic = $adapters | Where-Object { $_.InterfaceIndex -in $indices }
    } else {
        $matchesByNic = $adapters | Where-Object { Supported $_ }
    }
    $candidates = @($matchesByNic | Sort-Object InterfaceIndex -Unique)
    if (!$candidates.Count) {
        Log 'No match. Physical adapters:'
        ShowAdapters (Get-NetAdapter -Physical)
        Finish 2
    }
    if ($candidates.Count -gt 1) {
        $preferred = @($candidates | Where-Object { $_.InterfaceIndex -in $captureIndices })
        if ($preferred.Count -ne 1) {
            Log 'Ambiguous selection. Specify -AdapterName or -TargetIPv4.'
            ShowAdapters $candidates
            Finish 3
        }
        $candidates = $preferred
    }
    $nic = $candidates[0]
    ShowAdapters $nic
    $usb = $nic.PnPDeviceID -like 'USB\*'
    if (!(Supported $nic) -or (!$usb -and $nic.PnPDeviceID -notlike 'PCI\*')) {
        Log 'Unsupported adapter or bus.'
        Finish 4
    }
    if (!$AuditOnly -and !$AdapterName -and !$TargetIPv4 -and $nic.InterfaceIndex -notin $captureIndices) {
        Log "No $DefaultCaptureIPv4 binding. Specify -AdapterName or -TargetIPv4 explicitly."
        Finish 6
    }
    $ips = $addresses | Where-Object { $_.InterfaceIndex -eq $nic.InterfaceIndex }
    Log "IPv4=$($ips.IPAddress -join ',')"
    # NetAdapter -Name accepts wildcards even after literal selection.
    $literalName = [Management.Automation.WildcardPattern]::Escape($nic.Name)
    $before = ReadProperties
    if ($AuditOnly) { Finish 0 }

    $desired = [ordered]@{
        '*EEE'='0'; 'AdvancedEEE'='0'; 'EnableGreenEthernet'='0'; 'GigaLite'='0'
        'PowerSavingMode'='0'; '*PMARPOffload'='0'; '*PMNSOffload'='0'
        '*WakeOnMagicPacket'='0'; '*WakeOnPattern'='0'; 'WakeOnLinkChange'='0'
        'WolShutdownLinkSpeed'='2'; '*RscIPv4'='0'; '*RscIPv6'='0'; '*RSS'='1'
    }
    if ($DisableFlowControl) { $desired['*FlowControl'] = '0' }
    if ($usb) {
        $desired += [ordered]@{
            'EnableExtraPowerSaving'='0'; '*IdleRestriction'='1'; 'BatteryModeLinkSpeed'='0'
            'EnableAdaptiveLinkCap'='0'; 'ReceiveBufferLen'='256'; 'TransmitBufferLen'='256'
            'PendingReceives'='64'; 'PendingTransmits'='64'; '*NumRssQueues'='4'
        }
        $subgroup = '2a737441-1930-4402-8d77-b2bebba308a3'
        $setting = '48e6b7a6-50f5-4782-a5d4-53bb8f07e226'
    } else {
        $caps = @{'*ReceiveBuffers'=2048; '*TransmitBuffers'=2048; '*NumRssQueues'=4}
        foreach ($key in $caps.Keys) {
            $best = 0
            $property = $before[$key]
            if ($property.ValidRegistryValues) {
                foreach ($value in $property.ValidRegistryValues) {
                    $number = 0
                    if ([int]::TryParse($value, [ref]$number) -and $number -gt $best -and $number -le $caps[$key]) {
                        $best = $number
                    }
                }
            } else {
                $range = NumericRange $property
                if ($range) {
                    $upper = [Math]::Min($range.Max, [long]$caps[$key])
                    if ($upper -ge $range.Min) {
                        $best = $range.Min + [long][Math]::Floor(($upper - $range.Min) / $range.Step) * $range.Step
                    }
                }
            }
            if ($best -gt 0) { $desired[$key] = [string]$best }
            else { Log "SKIP $key no declared value within cap" }
        }
        $subgroup = '501a4d13-42af-4429-9fd1-a8218c268e20'
        $setting = 'ee12f906-d277-404b-b6da-e5fa1a576df5'
    }

    $verify = @{}
    foreach ($key in $desired.Keys) {
        $target = $desired[$key]
        $property = $before[$key]
        if (!(IsDeclaredValue $property $target)) {
            Log "SKIP $key absent or value $target not declared"
            continue
        }
        $verify[$key] = $target
        if (($property.RegistryValue -join ',') -eq $target) { continue }
        try {
            Set-NetAdapterAdvancedProperty -Name $literalName -RegistryKeyword $key -RegistryValue $target -NoRestart
            Log "SET $key=$target"
        } catch { RecordFailure "set $key=$target $_" }
    }
    try {
        Restart-NetAdapter -Name $literalName -Confirm:$false
        Start-Sleep -Seconds 3
    } catch { RecordFailure "restart $_" }

    Log 'powercfg changes the entire current Windows power plan.'
    ApplyPower @('/setacvalueindex','SCHEME_CURRENT',$subgroup,$setting,'0')
    ApplyPower @('/setdcvalueindex','SCHEME_CURRENT',$subgroup,$setting,'0')
    ApplyPower @('/setactive','SCHEME_CURRENT')

    $chain = @()
    $curId = $nic.PnPDeviceID
    if ($usb) {
        while ($curId -and $curId -notin $chain) {
            if ($curId -notlike 'USB\*') { break }
            $chain += $curId
            $parent = Get-PnpDeviceProperty -InstanceId $curId -KeyName 'DEVPKEY_Device_Parent' -ErrorAction SilentlyContinue
            $curId = if ($parent -and $parent.Data) { $parent.Data } else { $null }
        }
    } else {
        $chain += $curId
    }
    Log "Device power targets: $($chain -join ' -> ')"
    $objects = Get-CimInstance -Namespace root\wmi -ClassName MSPower_DeviceEnable
    foreach ($id in $chain) {
        $pattern = '^' + [regex]::Escape($id) + '(?:_\d+)?$'
        foreach ($obj in ($objects | Where-Object { $_.InstanceName -match $pattern })) {
            if (!$obj.Enable) { continue }
            try {
                Set-CimInstance -InputObject $obj -Property @{Enable=$false}
                Log "SET MSPower_DeviceEnable=False $($obj.InstanceName)"
            } catch { RecordFailure "device power $($obj.InstanceName) $_" }
        }
    }
    $current = @(Get-NetAdapter -Name $literalName | Where-Object {
        $_.InterfaceIndex -eq $nic.InterfaceIndex -and $_.PnPDeviceID -eq $nic.PnPDeviceID
    })
    if ($current.Count -ne 1) { throw 'Target missing or changed after restart' }
    ShowAdapters $current
    $after = ReadProperties
    foreach ($key in $verify.Keys) {
        $actual = $after[$key].RegistryValue -join ','
        if ($actual -ne $verify[$key]) { RecordFailure "readback $key=$actual expected=$($verify[$key])" }
    }
    Log "FlowControl readback=$($after['*FlowControl'].RegistryValue -join ',')"
} catch {
    RecordFailure "$_"
}
if ($failureCount -gt 0) { Finish 1 }
Finish 0
