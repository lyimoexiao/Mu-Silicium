function Get-MuyuCatalogDigest([IO.FileInfo]$File, [string]$EmbeddedSigner) {
    if ($File.Extension -notin '.dll','.sys','.exe') {
        return (Get-FileHash -LiteralPath $File.FullName -Algorithm SHA256).Hash
    }
    $bytes = [IO.File]::ReadAllBytes($File.FullName)
    $offset = [BitConverter]::ToInt32($bytes, 60)
    $machine = [BitConverter]::ToUInt16($bytes, $offset + 4)
    $magic = [BitConverter]::ToUInt16($bytes, $offset + 24)
    $checksum = $offset + 88
    $directory = $offset + 168
    if ($File.BaseName.EndsWith('_x86') -and $machine -eq 0x14C -and $magic -eq 0x10B) {
        $directory -= 16
    } elseif ($File.BaseName.EndsWith('_x86') -or $machine -ne 0xAA64 -or $magic -ne 0x20B) {
        throw "Unexpected machine or optional header in $File"
    }
    $end = [BitConverter]::ToUInt32($bytes, $directory)
    $size = [BitConverter]::ToUInt32($bytes, $directory + 4)
    if (!$end -and !$size -and !$EmbeddedSigner) { $end = $bytes.Length }
    if ($end -le $directory + 8 -or $end + $size -ne $bytes.Length -or ($end % 8)) {
        throw "Unexpected PE certificate table in $File"
    }
    $hash = [Security.Cryptography.SHA256]::Create()
    try {
        [void]$hash.TransformBlock($bytes, 0, $checksum, $null, 0)
        [void]$hash.TransformBlock($bytes, $checksum + 4, $directory - $checksum - 4, $null, 0)
        [void]$hash.TransformFinalBlock($bytes, $directory + 8, $end - $directory - 8)
        $digest = [BitConverter]::ToString($hash.Hash).Replace('-', '')
    } finally { $hash.Dispose() }
    if ($EmbeddedSigner) {
        $length = [BitConverter]::ToUInt32($bytes, $end)
        if ($length -lt 9 -or $length -gt $size) { throw "Invalid certificate in $File" }
        $content = Get-MuyuSignedContent ([byte[]]$bytes[($end + 8)..($end + $length - 1)]) $EmbeddedSigner
        if (!$content.EndsWith("0420$digest")) { throw "Invalid embedded digest in $File" }
    }
    return $digest
}

function Get-MuyuSignedContent([byte[]]$Bytes, [string]$Thumbprint) {
    Add-Type -AssemblyName System.Security
    $message = [Security.Cryptography.Pkcs.SignedCms]::new()
    $message.Decode($Bytes)
    $message.CheckSignature($true)
    if ($message.SignerInfos.Count -ne 1 -or $message.SignerInfos[0].Certificate.Thumbprint -ne $Thumbprint) {
        throw 'Unexpected signing certificate'
    }
    return [BitConverter]::ToString($message.ContentInfo.Content).Replace('-', '')
}

function Test-MuyuCatalog([string]$Catalog, [string]$Thumbprint, [IO.FileInfo[]]$Members) {
    $content = Get-MuyuSignedContent ([IO.File]::ReadAllBytes($Catalog)) $Thumbprint
    if (!$Members.Count) { throw "Empty catalog member list for $Catalog" }
    foreach ($file in $Members) {
        $signer = if ($file.Extension -eq '.sys') { $Thumbprint }
        $digest = Get-MuyuCatalogDigest $file $signer
        if (!$content.Contains("0420$digest")) { throw "Catalog digest mismatch for $file" }
    }
    Write-Output "PASS $Catalog ($($Members.Count) SHA256 digests, signer $Thumbprint)"
}

function New-MuyuDriverCatalog {
    param(
        [Parameter(Mandatory)][string]$Path,
        [Parameter(Mandatory)][string]$Thumbprint,
        [string]$Wdk = "$PSScriptRoot\..\.wdk\c",
        [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10"
    )
    $directory = (Resolve-Path -LiteralPath $Path).Path
    $kit = '10.0.26100.0'
    $sign = "$Sdk\bin\$kit\x64\signtool.exe"
    $inf = @(Get-ChildItem -LiteralPath $directory -Filter '*.inf' -File)
    if ($inf.Count -ne 1) { throw "Expected a single INF in $directory" }
    $base = Join-Path $directory $inf[0].BaseName
    & $sign sign /q /fd SHA256 /sha1 $Thumbprint "$base.sys"
    if ($LASTEXITCODE) { throw "SYS signing failed in $directory" }
    & "$Wdk\bin\$kit\x86\Inf2Cat.exe" "/driver:$directory" /os:10_GE_ARM64
    if ($LASTEXITCODE) { throw "Inf2Cat failed in $directory" }
    & $sign sign /q /fd SHA256 /sha1 $Thumbprint "$base.cat"
    if ($LASTEXITCODE) { throw "CAT signing failed in $directory" }
    $members = Get-ChildItem -LiteralPath $directory -File | Where-Object Extension -notin '.cat','.txt','.md'
    Test-MuyuCatalog "$base.cat" $Thumbprint $members
}
