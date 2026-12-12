param(
    [string]$Zig = 'zig',
    [string]$OutDir,
    [switch]$CheckHost
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
if (!$OutDir) { $OutDir = Join-Path $repo 'pe-work' }
$OutDir = (New-Item -ItemType Directory -Path $OutDir -Force).FullName
$source = Join-Path $repo 'Resources\PE\muyu-devices.c'
$flags = @('-std=c11', '-O2', '-s', '-municode', '-Wl,--subsystem,windows',
    '-Wall', '-Werror', $source, '-lcfgmgr32', '-luser32', '-lgdi32', '-ladvapi32')
& $Zig cc -target aarch64-windows-gnu @flags -o "$OutDir\muyu-devices.exe"
if ($LASTEXITCODE) { throw 'ARM64 device monitor build failed' }
if ($CheckHost) {
    & $Zig cc -target x86_64-windows-gnu @flags -o "$OutDir\muyu-devices-x64.exe"
    if ($LASTEXITCODE) { throw 'x64 device monitor build failed' }
    $report = & "$OutDir\muyu-devices-x64.exe" --report | Out-String
    if ($LASTEXITCODE -or $report -notmatch 'Up/Seen' -or $report -notmatch 'Touch') {
        throw "Device enumeration failed. $report"
    }
    Write-Output $report
}
