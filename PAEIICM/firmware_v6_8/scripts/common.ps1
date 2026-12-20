# Also works under Windows PowerShell when module auto-loading is unavailable.
function Get-Paf8Hash([string]$Path) {
    $resolved = (Resolve-Path -LiteralPath $Path -ErrorAction Stop).ProviderPath
    $sha = [System.Security.Cryptography.SHA256]::Create()
    $stream = [IO.File]::OpenRead($resolved)
    try {
        return [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-','').ToLowerInvariant()
    } finally { $stream.Dispose(); $sha.Dispose() }
}

function New-Paf8Stage([string]$Prefix) {
    $path = Join-Path $env:TEMP ($Prefix + [guid]::NewGuid().ToString('N').Substring(0,12))
    if ($path -match '[^\x20-\x7e]') { throw 'Set TEMP to a writable ASCII path for Vivado 2020.2.' }
    return (New-Item -ItemType Directory -Path $path -ErrorAction Stop).FullName
}
