param(
    [string]$Wim = (Join-Path $PSScriptRoot '..\pe-work\boot.wim'),
    [string]$TargetVolume
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $Wim -PathType Leaf)) {
    throw "patched WIM not found: $Wim (run tools/pe_patch.py first)"
}
$source = (Get-Item -LiteralPath $Wim).FullName
if ((Get-Item -LiteralPath $source).Length -ge 4GB) {
    throw "WIM is too large for FAT32: $source"
}

function Get-MuyuPeTargets {
    $targets = @()
    foreach ($letter in 'CDEFGHIJKLMNOPQRSTUVWXYZ'.ToCharArray()) {
        if ($letter -eq 'X') {
            continue
        }
        $root = "${letter}:\"
        $marker = Join-Path $root 'muyu-diag.tag'
        $wim = Join-Path $root 'sources\boot.wim'
        if ((Test-Path -LiteralPath $marker -PathType Leaf) -and
            (Test-Path -LiteralPath $wim -PathType Leaf)) {
            $targets += $root
        }
    }
    return $targets
}

if ($TargetVolume) {
    if ($TargetVolume -notmatch '^[A-Za-z]:\\?$') {
        throw "TargetVolume must be a drive root such as D:\"
    }
    $roots = @($TargetVolume.Substring(0, 2) + '\')
} else {
    $roots = @(Get-MuyuPeTargets)
}

if ($roots.Count -eq 0) {
    throw 'Diagnostic PE volume not found. Require muyu-diag.tag and sources\boot.wim; put the tablet into Mass Storage mode first.'
}
if ($roots.Count -ne 1) {
    throw "Multiple candidate PE volumes found: $($roots -join ', '). Pass -TargetVolume D:\ explicitly."
}

$root = $roots[0]
$marker = Join-Path $root 'muyu-diag.tag'
$target = Join-Path $root 'sources\boot.wim'
if (-not (Test-Path -LiteralPath $marker -PathType Leaf) -or
    -not (Test-Path -LiteralPath $target -PathType Leaf)) {
    throw "Target $root is not a diagnostic PE volume (requires muyu-diag.tag and sources\boot.wim)."
}
$drive = [IO.DriveInfo]::new($root)
if (-not $drive.IsReady -or $drive.DriveFormat -ne 'FAT32') {
    throw "Target $root is not a ready FAT32 volume."
}
if ([IO.Path]::GetFullPath($source) -eq [IO.Path]::GetFullPath($target)) {
    throw 'Source and target WIM are the same file.'
}

$backup = "$target.bak"
if (-not (Test-Path -LiteralPath $backup)) {
    Copy-Item -LiteralPath $target -Destination $backup
    Write-Host "backup: $backup"
}

$sourceHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $source).Hash
Copy-Item -LiteralPath $source -Destination $target -Force
$targetHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $target).Hash
if ($targetHash -ne $sourceHash) {
    throw "WIM verification failed after copy: $target"
}
Write-Host "deployed $source -> $target (SHA256 $targetHash)"
