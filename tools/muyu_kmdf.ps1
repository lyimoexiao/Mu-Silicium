function Get-MuyuKmdfToolchain {
    param([string]$Linker)

    if (!$Linker) {
        $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
        if (Test-Path -LiteralPath $vswhere) {
            $Linker = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
                -find 'VC\Tools\MSVC\*\bin\Hostx64\x64\link.exe' | Select-Object -Last 1
        }
    }
    if (!$Linker) { throw 'Install the Visual Studio C++ tools or pass -Linker with the path to Microsoft link.exe' }
    $context = '/DWDF_TYPE_DEFAULT_SECTION_NAME=".rdata$wdf"'
    if (!$PSNativeCommandArgumentPassing -or $PSNativeCommandArgumentPassing -eq 'Legacy') {
        $context = $context.Replace('"', '\"')
    }
    @{
        Linker = (Resolve-Path -LiteralPath $Linker).Path
        Compile = @('/guard:cf', $context, '/DNTDDI_VERSION=0x0A00000C',
            '/DKMDF_VERSION_MAJOR=1', '/DKMDF_VERSION_MINOR=33', '/DKMDF_MINIMUM_VERSION_REQUIRED=33')
        Link = @('/nologo', '/wx', '/machine:arm64', '/driver', '/subsystem:native,10.00',
            '/osversion:10.0', '/entry:FxDriverEntry', '/nodefaultlib', '/incremental:no',
            '/opt:ref', '/integritycheck', '/guard:cf', '/dynamicbase', '/nxcompat')
    }
}
