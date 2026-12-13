param(
    [string]$Reference = "$PSScriptRoot\..\pe-work\uke-latest",
    [string]$Wdk = "$PSScriptRoot\..\.wdk\c",
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$Vc,
    [string]$LlvmBin,
    [string]$Python = "$PSScriptRoot\..\.venv\Scripts\python.exe",
    [string]$PeSystem32 = "$PSScriptRoot\..\pe-work\adk-diag\verified\Windows\System32"
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot\..").Path
if (!$Vc) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $compiler = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
        -find 'VC\Tools\MSVC\*\bin\Hostx64\x64\cl.exe' | Select-Object -Last 1
    if (!$compiler) { throw 'Set -Vc to the MSVC toolset directory' }
    $Vc = (Resolve-Path "$([IO.Path]::GetDirectoryName($compiler))\..\..\..").Path
}
if (!$LlvmBin) {
    $LlvmBin = (Get-Item "$repo\.tools\llvm-*\clang*\bin\clang-cl.exe" | Select-Object -Last 1).DirectoryName
}
& $Python -B "$repo\Resources\Drivers\muyu-ssc\build.py" `
    (Resolve-Path $Reference).Path (Resolve-Path $Wdk).Path (Resolve-Path $Sdk).Path `
    (Resolve-Path $Vc).Path (Resolve-Path $LlvmBin).Path (Resolve-Path $PeSystem32).Path
if ($LASTEXITCODE) { throw "muyu SSC build failed ($LASTEXITCODE)" }
