param(
    [Parameter(Mandatory)][string]$Arm64,
    [Parameter(Mandatory)][string]$Packages,
    [Parameter(Mandatory)][string]$Certificate,
    [ValidateSet('muyupower','muyulight','muyuadsp','muyuspb','muyui2c','muyukbd','muyuuart5','muyuuart10','muyuawid')]
    [string[]]$Manual = @(),
    [Parameter(Mandatory)][string]$Output
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\muyu_catalog.ps1"

function Assert-MuyuPackageParents([IO.DirectoryInfo]$Directory) {
    for ($parent = $Directory; $parent; $parent = $parent.Parent) {
        if ($parent.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Linked package path: $parent" }
    }
}

function Assert-MuyuPackageItem([IO.FileSystemInfo]$Item) {
    if ($Item.Attributes -band ([IO.FileAttributes]::ReparsePoint -bor [IO.FileAttributes]::Hidden) -or $Item.LinkType) {
        throw "Hidden or linked package entry: $($Item.FullName)"
    }
    if ($Item -is [IO.FileInfo]) {
        $streams = Get-Item -LiteralPath $Item.FullName -Force -Stream *
        if ($streams.Stream -ne ':$DATA') { throw "Unexpected data stream: $($Item.FullName)" }
    }
}

function Get-MuyuPackageFolder([string]$Path, [string[]]$Required, [string[]]$Optional, [string[]]$Directories) {
    $folder = Get-Item -LiteralPath $Path -Force
    Assert-MuyuPackageItem $folder
    if (!$folder.PSIsContainer) { throw "Expected package directory: $Path" }
    $entries = @{}
    $allowed = @($Required) + @($Optional)
    foreach ($item in Get-ChildItem -LiteralPath $Path -Force) {
        Assert-MuyuPackageItem $item
        if ($item.Name -cnotmatch '\A[a-zA-Z0-9_.~-]+\z' -or
            ($item.PSIsContainer -and $item.Name -cnotin $Directories) -or
            (!$item.PSIsContainer -and $item.Name -cnotin $allowed)) {
            throw "Unexpected package entry: $($item.FullName)"
        }
        $entries.Add($item.Name, $item)
    }
    foreach ($name in $Required) {
        if (!$entries.ContainsKey($name)) { throw "Missing package file: $Path\$name" }
    }
    return $entries
}

function Get-MuyuWinpeFiles([string]$Packages, [string[]]$Manual, [string]$Thumbprint) {
    $root = Get-Item -LiteralPath $Packages -Force
    Assert-MuyuPackageParents $root.Parent
    $kit = Get-MuyuPackageFolder $root.FullName -Required 'muyu-devices.exe' -Optional 'muyu-devices-x64.exe' `
        -Directories 'drivers','muyuspi','Muyu'
    $files = @{ 'Windows\System32\muyu-devices.exe' = $kit['muyu-devices.exe'] }
    $catalogs = @{}
    $sensors = 'uke_gpio','uke_hall','uke_tsens'
    $helpers = 'muyuspb','muyui2c','muyukbd','muyuuart5','muyuuart10'
    $autoLoad = 'muyulight','muyuawid','muyukbd','muyuuart5','muyuuart10'
    $drivers = $sensors + $helpers + @('nt36xxx','muyupower','muyulight','muyuadsp','muyuawid')
    $folders = Get-MuyuPackageFolder "$Packages\drivers" -Directories $drivers
    $folders['muyuspi'] = $kit['muyuspi']
    $required = @('muyuspi','nt36xxx') + $Manual + $autoLoad
    $selected = $required + $sensors
    foreach ($name in $required) {
        if (!$folders[$name]) { throw "Missing driver package: $name" }
    }
    foreach ($name in $folders.Keys) {
        $members = @("$name.inf", "$name.sys")
        $licenses = @()
        if ($name -eq 'nt36xxx') {
            $members += 'novatek_nt36532_o81_fw_tm.bin'
            $licenses += 'nt36xxx-LICENSE.txt'
        }
        if ($name -in ($sensors + $helpers + 'muyuspi')) { $licenses += 'uke-LICENSE.txt' }
        if ($name -notin $selected) {
            $null = Get-MuyuPackageFolder $folders[$name].FullName -Optional ($members + "$name.cat" + $licenses)
            continue
        }
        $package = Get-MuyuPackageFolder $folders[$name].FullName -Required ($members + "$name.cat") -Optional $licenses
        $catalogs[$package["$name.cat"].FullName] = $package[$members]
        foreach ($file in $package.Values) { $files["Drivers\$name\$($file.Name)"] = $file }
    }

    if ($kit['Muyu']) {
        $tools = Get-MuyuPackageFolder "$Packages\Muyu" -Optional 'adsp-query.exe','aw-query.exe','muyu-power.exe' `
            -Directories 'Graphics','ssc','Panel','Wlan'
        foreach ($tool in $tools.Values) {
            if (!$tool.PSIsContainer) { $files["Muyu\$($tool.Name)"] = $tool }
        }
        if ($tools['Graphics']) {
            $graphics = Get-MuyuPackageFolder "$Packages\Muyu\Graphics" -Required 'muyu-gpu.exe' -Directories 'Adreno735'
            $files['Muyu\Graphics\muyu-gpu.exe'] = $graphics['muyu-gpu.exe']
            $members = @(
                'Adreno735.inf','Adreno735.sys','gen71100_gmu.bin','gen71100_sqe.fw','gen71100_zap.mbn',
                'adreno740_d3d11umd.dll','adreno740_d3d11umd_x86.dll','adreno740_d3d12umd.dll','adreno740_d3d12umd_x86.dll',
                'adreno740_ogl.dll','adreno740_ogl_x86.dll','freedreno_icd.aarch64.json','freedreno_icd.x86.json',
                'vulkan_freedreno.dll','vulkan_freedreno_x86.dll'
            )
            $gpu = Get-MuyuPackageFolder "$Packages\Muyu\Graphics\Adreno735" -Required ($members + 'adreno735.cat')
            $catalogs[$gpu['adreno735.cat'].FullName] = $gpu[$members]
            foreach ($file in $gpu.Values) { $files["Muyu\Graphics\Adreno735\$($file.Name)"] = $file }
        }
        if ($tools['Panel']) {
            $panel = Get-MuyuPackageFolder "$Packages\Muyu\Panel" -Required 'panel-test.exe' -Directories 'Driver'
            $members = @('MuyuPanel.inf','MuyuPanel.sys')
            $driver = Get-MuyuPackageFolder "$Packages\Muyu\Panel\Driver" -Required ($members + 'MuyuPanel.cat')
            if ($driver['MuyuPanel.cat'].Name -cne 'MuyuPanel.cat') { throw 'Unexpected panel catalog case' }
            $catalogs[$driver['MuyuPanel.cat'].FullName] = $driver[$members]
            $files['Muyu\Panel\panel-test.exe'] = $panel['panel-test.exe']
            foreach ($file in $driver.Values) { $files["Muyu\Panel\Driver\$($file.Name)"] = $file }
        }
        if ($tools['Wlan']) {
            $wlan = Get-MuyuPackageFolder "$Packages\Muyu\Wlan" -Required 'wlan.exe' -Directories 'ms'
            $files['Muyu\Wlan\wlan.exe'] = $wlan['wlan.exe']
            $members = @(
                'Microsoft-OneCore-Networking-MobileNetworking-Package~31bf3856ad364e35~arm64~~10.0.26100.1.cat',
                'WinPE-OneCoreUAP-WiFi-Package~31bf3856ad364e35~arm64~~10.0.26100.1.cat',
                'WinPE-OneCoreUAP-WiFi-Package~31bf3856ad364e35~arm64~en-US~10.0.26100.1.cat',
                'mobilenetworking.dll','netnwifi.inf','nwifi.sys','nwifi.sys.mui','onex.dll','wificx.sys',
                'wlanapi.dll','wlanapi.dll.mui','wlancfg.dll','wlancfg.dll.mui','wlanext.exe','wlanext.exe.mui',
                'wlanhlp.dll','wlanmsm.dll','wlansec.dll','wlansvc.dll','wlansvc.dll.mui','wlansvcpal.dll'
            )
            $stack = Get-MuyuPackageFolder "$Packages\Muyu\Wlan\ms" -Required $members
            foreach ($file in $stack.Values) { $files["Muyu\Wlan\ms\$($file.Name)"] = $file }
        }
        if ($tools['ssc']) {
            $ssc = 'Muyu\ssc'
            $data = "$ssc\data\readonly"
            $config = "$data\etc\sensors\config"
            $layout = [ordered]@{
                $ssc = @{ Required = 'muyu-ssc.exe','LICENSE-uke.txt'; Directories = 'data' }
                "$ssc\data" = @{ Directories = 'readonly' }
                $data = @{ Directories = 'etc','firmware' }
                "$data\firmware" = @{ Required = 'chre_qsh_shim.so','sns_tppe.so' }
                "$data\etc" = @{ Directories = 'sensors' }
                "$data\etc\sensors" = @{ Required = 'sns_reg_config'; Directories = 'config' }
            }
            foreach ($directory in $layout.Keys) {
                $rules = $layout[$directory]
                $entries = Get-MuyuPackageFolder "$Packages\$directory" @rules
                foreach ($file in $entries.Values) {
                    if (!$file.PSIsContainer) { $files["$directory\$($file.Name)"] = $file }
                }
            }
            $list = Get-Item -LiteralPath "$Packages\$config\json.lst" -Force
            Assert-MuyuPackageItem $list
            $listHash = '6544F0818F24FB06CCA42DBC8887CBEB13FC167F37A27D2097C8FDA7EE88BEA6'
            $stream = [IO.File]::OpenRead($list.FullName)
            try {
                if ((Get-FileHash -InputStream $stream).Hash -ne $listHash) { throw 'Unexpected SSC json.lst for muyu' }
                $names = [IO.File]::ReadAllLines($list.FullName)
            } finally { $stream.Dispose() }
            $entries = Get-MuyuPackageFolder "$Packages\$config" -Required ($names + 'json.lst')
            foreach ($file in $entries.Values) { $files["$config\$($file.Name)"] = $file }
        }
    }
    $manifest = foreach ($target in $files.Keys) {
        $file = $files[$target]
        $hash = (Get-FileHash -LiteralPath $file.FullName).Hash
        if ($file.Name -eq 'json.lst' -and $hash -ne $listHash) { throw 'SSC json.lst changed during validation' }
        if ($file.Extension -eq '.exe') { $null = Get-MuyuCatalogDigest $file }
        [pscustomobject]@{ Source = $file.FullName; Target = $target; Hash = $hash }
    }
    foreach ($catalog in $catalogs.Keys) {
        Test-MuyuCatalog $catalog $Thumbprint $catalogs[$catalog] | Out-Host
    }
    return $manifest
}

function Copy-MuyuWinpeFiles([object[]]$Files, [string]$Destination) {
    foreach ($file in $Files) {
        $source = Get-Item -LiteralPath $file.Source -Force
        Assert-MuyuPackageParents $source.Directory
        Assert-MuyuPackageItem $source
        $path = Join-Path $Destination $file.Target
        $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
        [IO.File]::Copy($source.FullName, $path, $false)
        if ((Get-FileHash -LiteralPath $path).Hash -ne $file.Hash) { throw "Package changed during build: $($file.Source)" }
    }
}

$Arm64 = (Resolve-Path -LiteralPath $Arm64).Path
$Packages = (Resolve-Path -LiteralPath $Packages).Path
$certificateFile = (Resolve-Path -LiteralPath $Certificate).Path
$cert = [Security.Cryptography.X509Certificates.X509Certificate2]::new($certificateFile)
$packageFiles = @(Get-MuyuWinpeFiles $Packages $Manual $cert.Thumbprint)
$blob = $cert.Export([Security.Cryptography.X509Certificates.X509ContentType]::SerializedCert)
$source = "$Arm64\en-us\winpe.wim"
$boot = "$Arm64\Media\EFI\Boot\bootaa64.efi"
$signature = Get-AuthenticodeSignature -LiteralPath $boot
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'O=Microsoft Corporation') {
    throw 'Expected Microsoft-signed ARM64 boot manager'
}
$info = Get-WindowsImage -ImagePath $source -Index 1
if ($info.Architecture -ne 12 -or $info.EditionId -ne 'WindowsPE') { throw 'Expected ARM64 ADK WinPE' }
$root = (New-Item -ItemType Directory -Path $Output).FullName
$mount = (New-Item -ItemType Directory -Path "$root\mount").FullName
$media = "$root\Media"
Copy-Item -LiteralPath "$Arm64\Media" -Destination $media -Recurse
New-Item -ItemType Directory -Path "$media\sources" | Out-Null
$wim = "$media\sources\boot.wim"
Copy-Item -LiteralPath $source -Destination $wim
(Get-Item -LiteralPath $wim).IsReadOnly = $false

function Invoke-WinpeTool([string]$Tool, [string[]]$Parameters) {
    $result = & "$env:SystemRoot\System32\$Tool.exe" @Parameters
    if ($LASTEXITCODE) { throw "$Tool failed ($LASTEXITCODE) $result" }
    $result
}

function Set-WinpeHive([string]$Hive, [scriptblock]$Change) {
    $name = 'MUYU_' + [guid]::NewGuid().ToString('N')
    Invoke-WinpeTool reg @('load', "HKLM\$name", "$mount\Windows\System32\config\$Hive")
    try {
        $key = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey($name, $true)
        try { & $Change $key } finally { $key.Dispose() }
    } finally {
        Invoke-WinpeTool reg @('unload', "HKLM\$name")
    }
}

$store = "$media\EFI\Microsoft\Boot\BCD"
(Get-Item -LiteralPath $store -Force).IsReadOnly = $false
Invoke-WinpeTool bcdedit @('/store', $store, '/set', '{default}', 'testsigning', 'on')
Invoke-WinpeTool bcdedit @('/store', $store, '/set', '{default}', 'bootmenupolicy', 'Legacy')
Invoke-WinpeTool bcdedit @('/store', $store, '/set', '{default}', 'displaymessage', 'Recovery')
$listing = Invoke-WinpeTool bcdedit @('/store', $store, '/enum', 'all', '/v')
$listing | Out-File "$root\BCD.txt"
if (@($listing -match '\[boot\]\\sources\\boot\.wim,').Count -ne 2 -or
    !($listing -match '\\boot\\boot\.sdi') -or !($listing -match '\\winload\.efi')) {
    throw 'Unexpected WinPE RAM disk paths'
}
[IO.File]::WriteAllBytes("$media\muyu-boot.log", [byte[]](255,254))
[IO.File]::WriteAllText("$media\muyu-diag.tag", 'muyu ARM64 diagnostics')
Invoke-WinpeTool dism @('/English', '/Mount-Image', "/ImageFile:$wim", '/Index:1', "/MountDir:$mount")
try {
    $options = @('/English', "/Image:$mount", '/Add-Package')
    foreach ($component in 'WMI','NetFx','Scripting','PowerShell','StorageWMI','FontSupport-ZH-CN','RNDIS') {
        $options += "/PackagePath:$Arm64\WinPE_OCs\WinPE-$component.cab"
        $language = "$Arm64\WinPE_OCs\en-us\WinPE-${component}_en-us.cab"
        if (Test-Path -LiteralPath $language) { $options += "/PackagePath:$language" }
    }
    Invoke-WinpeTool dism $options
    Set-WinpeHive SOFTWARE {
        param($offline)
        foreach ($storeName in 'ROOT','TrustedPublisher') {
            $entry = $offline.CreateSubKey("Microsoft\SystemCertificates\$storeName\Certificates\$($cert.Thumbprint)")
            try { $entry.SetValue('Blob', $blob, 'Binary') } finally { $entry.Dispose() }
        }
    }
    Set-WinpeHive SYSTEM {
        param($offline)
        $entry = $offline.CreateSubKey('ControlSet001\Control\CrashControl')
        try {
            $entry.SetValue('AutoReboot', 0, 'DWord')
            $entry.SetValue('DisplayParameters', 1, 'DWord')
        } finally { $entry.Dispose() }
    }
    Copy-MuyuWinpeFiles $packageFiles $mount
    $offlineDrivers = 'muyuspi','nt36xxx','muyukbd','muyuuart5','muyuuart10','muyulight','muyuawid'
    foreach ($driver in $offlineDrivers) {
        Invoke-WinpeTool dism @('/English', "/Image:$mount", '/Add-Driver', "/Driver:$mount\Drivers\$driver\$driver.inf")
    }
    Invoke-WinpeTool dism @('/English', "/Image:$mount", '/Get-Drivers', '/Format:Table')
    Invoke-WinpeTool dism @('/English', "/Image:$mount", '/Get-Packages', '/Format:Table') | Out-File "$root\packages.txt"
    foreach ($marker in 'muyu-touch-test','muyu-spi-fifo') {
        [IO.File]::WriteAllText("$mount\Windows\System32\$marker", 'NT36532E THP')
    }
    if ('muyuspb' -in $Manual -and 'muyui2c' -in $Manual) {
        foreach ($name in 'muyuspb','muyui2c') {
            $inf = Get-Content -LiteralPath "$mount\Drivers\$name\$name.inf" -Raw
            if ($inf -notmatch '(?im)^DriverVer\s*=\s*[^,\r\n]+,1\.0\.0\.3\s*$') {
                throw "Expected I2C clock-only startup support in $name"
            }
        }
        [IO.File]::WriteAllText("$mount\Windows\System32\muyu-i2c-clocks", '1.0.0.3')
    }
    foreach ($script in 'startnet.cmd','muyu-pe-init.cmd','muyu-sensors.cmd','muyu-gpu-test.cmd','muyu-panel.cmd') {
        $text = [IO.File]::ReadAllText("$PSScriptRoot\..\Resources\PE\$script")
        [IO.File]::WriteAllText("$mount\Windows\System32\$script", ($text -replace '\r?\n', "`r`n"), [Text.Encoding]::ASCII)
    }
} catch {
    Invoke-WinpeTool dism @('/English','/Unmount-Image',"/MountDir:$mount",'/Discard')
    throw
}
Invoke-WinpeTool dism @('/English','/Unmount-Image',"/MountDir:$mount",'/Commit','/CheckIntegrity')
if ((Get-Item -LiteralPath $wim).Length -ge 4GB) { throw 'WIM exceeds FAT32 limit' }
Get-FileHash $source,$wim,$store,$boot | Format-List
