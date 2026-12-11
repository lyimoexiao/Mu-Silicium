param(
    [string]$Wim = (Join-Path $PSScriptRoot '..\pe-work\boot.wim')
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $Wim)) {
    throw "patched WIM not found: $Wim (run tools/pe_patch.py first)"
}

$target = $null
foreach ($letter in 'CDEFGHIJKLMNOPQRSTUVWXYZ'.ToCharArray()) {
    $candidate = "${letter}:\sources\boot.wim"
    if (Test-Path -LiteralPath $candidate) {
        $target = $candidate
        break
    }
}

if (-not $target) {
    throw 'PE partition not found. Put the tablet into Mass Storage mode first.'
}

$backup = "$target.bak"
if (-not (Test-Path -LiteralPath $backup)) {
    Copy-Item -LiteralPath $target -Destination $backup
    Write-Host "backup: $backup"
}

Copy-Item -LiteralPath $Wim -Destination $target -Force
Write-Host "deployed $Wim -> $target"
