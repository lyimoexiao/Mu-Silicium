param(
    [Parameter(Mandatory)][string]$Store,
    [Parameter(Mandatory)][guid]$Entry,
    [Parameter(Mandatory)][ValidatePattern('^[a-zA-Z0-9_-][a-zA-Z0-9_.-]*\.wim$')][string]$WimName,
    [Parameter(Mandatory)][string]$Output,
    [guid]$RamdiskOptions = '7619dcc8-fafe-11d9-b411-000476eba25f'
)

$ErrorActionPreference = 'Stop'
$source = (Get-Item -LiteralPath $Store -ErrorAction Stop).FullName
$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
if (Test-Path -LiteralPath $destination) {
    throw "Choose a new file for the offline BCD copy. $destination already exists."
}

$loader = $Entry.ToString('B')
$options = $RamdiskOptions.ToString('B')
$ramdisk = "ramdisk=[boot]\sources\$WimName,$options"
$editor = Join-Path $env:SystemRoot 'System32\bcdedit.exe'
$scratch = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N'))
$copy = Join-Path $scratch 'BCD'
New-Item -ItemType Directory -Path $scratch | Out-Null
try {
    [IO.File]::Copy($source, $copy)
    $sdi = & $editor /store $copy /enum $options /v
    if ($LASTEXITCODE -or !($sdi -match '\.sdi\s*$')) {
        throw "Could not verify the RAM disk options $options in the offline store."
    }
    foreach ($field in 'device', 'osdevice') {
        $result = & $editor /store $copy /set $loader $field $ramdisk
        if ($LASTEXITCODE) { throw "BCDEdit failed to set $field for $loader. $result" }
    }
    $listing = & $editor /store $copy /enum $loader /v
    $pattern = '\s' + [regex]::Escape($ramdisk) + '\s*$'
    if ($LASTEXITCODE -or !($listing -match '\\winload\.efi\s*$') -or @($listing -match $pattern).Count -ne 2) {
        throw "BCDEdit could not read both RAM disk paths for $loader."
    }
    [IO.File]::Copy($copy, $destination)
    Get-FileHash -Algorithm SHA256 -LiteralPath $destination
} finally {
    foreach ($suffix in '', '.LOG', '.LOG1', '.LOG2') {
        [IO.File]::Delete($copy + $suffix)
    }
    [IO.Directory]::Delete($scratch)
}
