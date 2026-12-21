[CmdletBinding()]
param(
    [string]$SourceRoot,
    [ValidateSet('win-vulkan-release', 'win-vulkan-debug')][string]$Preset = 'win-vulkan-release',
    [switch]$CheckOnly,
    [switch]$SkipVisual
)

$ErrorActionPreference = 'Stop'

function Find-ArpTool($Name, $PreferredPath) {
    if ($PreferredPath -and (Test-Path -LiteralPath $PreferredPath -PathType Leaf)) {
        return (Get-Item -LiteralPath $PreferredPath).FullName
    }
    (Get-Command $Name -All -CommandType Application -ErrorAction SilentlyContinue |
        Where-Object { $Name -ne 'python.exe' -or $_.Source -notlike '*\Microsoft\WindowsApps\python.exe' } |
        Select-Object -First 1).Source
}

function Add-ArpPackage($Package, $Version) {
    if ($CheckOnly) { throw "ARP-ENV-MISSING: $Package $Version" }
    $winget = Find-ArpTool 'winget.exe'
    if (!$winget) { throw "ARP-ENV-WINGET: Windows App Installer is needed to install $Package" }
    $options = @('install', '--id', $Package, '--exact', '--source', 'winget',
        '--architecture', 'x64', '--silent', '--disable-interactivity',
        '--accept-source-agreements', '--accept-package-agreements')
    if ($Version) { $options += @('--version', $Version) }
    & $winget @options | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "ARP-ENV-INSTALL: $Package exited $LASTEXITCODE" }
    $env:Path += ';' + [Environment]::GetEnvironmentVariable('Path', 'Machine') +
        ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
}

function Get-ArpTool($Name, $PreferredPath, $Package, [scriptblock]$Probe) {
    $tool = Find-ArpTool $Name $PreferredPath
    if (!$tool -or ($Probe -and !(& $Probe $tool))) {
        Add-ArpPackage $Package
        $tool = Find-ArpTool $Name $PreferredPath
    }
    if (!$tool -or ($Probe -and !(& $Probe $tool))) {
        throw "ARP-ENV-TOOL: $Name ($Package) is missing or incompatible: $tool"
    }
    return $tool
}

if ([Environment]::OSVersion.Platform -ne 'Win32NT' -or
    $env:PROCESSOR_ARCHITECTURE -ne 'AMD64') {
    throw 'ARP-ENV-PLATFORM: Windows x64 PowerShell required'
}

$preferred = $null
if ($SourceRoot) {
    $presetFile = Join-Path $SourceRoot 'CMakePresets.json'
    $selectedPreset = (Get-Content -LiteralPath $presetFile -Raw | ConvertFrom-Json).configurePresets |
        Where-Object name -eq $Preset
    $preferred = $selectedPreset.cacheVariables
    if (!$preferred.ARP_VULKAN_SDK -or !$preferred.SLANGC_EXECUTABLE) {
        throw "ARP-ENV-PRESET: $Preset in $presetFile"
    }
}

$python = Get-ArpTool 'python.exe' "$env:LOCALAPPDATA/Programs/Python/Python312/python.exe" 'Python.Python.3.12' {
    param($Executable)
    & $Executable -c 'import sys; sys.exit(sys.version_info < (3, 10))'
    $LASTEXITCODE -eq 0
}
$cmake = Get-ArpTool 'cmake.exe' "$env:ProgramFiles/CMake/bin/cmake.exe" 'Kitware.CMake' {
    param($Executable)
    $output = @(& $Executable --version)
    $LASTEXITCODE -eq 0 -and $output[0] -match '^cmake version (\d+\.\d+\.\d+)' -and
        [version]$Matches[1] -ge [version]'3.25.0'
}
$ninja = Get-ArpTool 'ninja.exe' $preferred.CMAKE_MAKE_PROGRAM 'Ninja-build.Ninja'
$gxx = Get-ArpTool 'g++.exe' $preferred.CMAKE_CXX_COMPILER 'BrechtSanders.WinLibs.POSIX.UCRT'
$compilerBin = Split-Path -Parent $gxx
$gcc = Join-Path $compilerBin 'gcc.exe'
foreach ($file in @($gcc, (Join-Path $compilerBin 'objdump.exe'), (Join-Path $compilerBin 'libwinpthread-1.dll'))) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "ARP-ENV-MINGW: missing $file" }
}
if ((& $gxx -dumpmachine) -ne 'x86_64-w64-mingw32' -or $LASTEXITCODE -ne 0) {
    throw "ARP-ENV-MINGW: $gxx must target x86_64-w64-mingw32"
}

$vulkanSdk = $preferred.ARP_VULKAN_SDK
$slang = $preferred.SLANGC_EXECUTABLE
if ($vulkanSdk) {
    $version = Split-Path -Leaf $vulkanSdk
    $required = @($slang, "$vulkanSdk/Include/vulkan/vulkan.h", "$vulkanSdk/Bin/spirv-reflect.exe")
    if (!$SkipVisual) { $required += "$vulkanSdk/Bin/vulkaninfoSDK.exe" }
    $missing = @($required | Where-Object { !(Test-Path -LiteralPath $_ -PathType Leaf) })
    if ($missing.Count) {
        Add-ArpPackage 'KhronosGroup.VulkanSDK' $version
        $missing = @($missing | Where-Object { !(Test-Path -LiteralPath $_ -PathType Leaf) })
        if ($missing.Count) { throw "ARP-ENV-VULKAN-SDK: missing $($missing -join ', ')" }
    }
    & $slang -version | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "ARP-ENV-SLANG: $slang" }
}

$renderDoc = $null
if (!$SkipVisual) {
    $renderDoc = Get-ArpTool 'renderdoccmd.exe' "$env:ProgramFiles/RenderDoc/renderdoccmd.exe" 'BaldurKarlsson.RenderDoc'
    if ($vulkanSdk) {
        $summary = & "$vulkanSdk/Bin/vulkaninfoSDK.exe" --summary
        $devices = $summary | Select-String 'deviceName\s*='
        if ($LASTEXITCODE -ne 0 -or !$devices) { throw 'ARP-ENV-VULKAN-DEVICE: no Vulkan device reported' }
        $devices | Out-Host
    }
}

$imports = @'
try:
    import yaml, PIL, fontTools
except ImportError:
    raise SystemExit(1)
'@
& $python -c $imports
if ($LASTEXITCODE -ne 0) {
    $venv = Join-Path $env:LOCALAPPDATA 'arp/game-tools/venv'
    if ($CheckOnly -and !(Test-Path -LiteralPath "$venv/Scripts/python.exe" -PathType Leaf)) {
        throw 'ARP-ENV-PYTHON-PACKAGES: PyYAML, Pillow, fontTools'
    }
    if (!(Test-Path -LiteralPath "$venv/Scripts/python.exe" -PathType Leaf)) {
        & $python -m venv $venv | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "ARP-ENV-VENV: $venv" }
    }
    $python = "$venv/Scripts/python.exe"
    & $python -c $imports
    if ($LASTEXITCODE -ne 0) {
        if ($CheckOnly) { throw 'ARP-ENV-PYTHON-PACKAGES: PyYAML, Pillow, fontTools' }
        & $python -m pip --disable-pip-version-check install --no-input PyYAML Pillow fontTools | Out-Host
        if ($LASTEXITCODE -ne 0) { throw 'ARP-ENV-PIP: dependency installation failed' }
        & $python -c $imports
        if ($LASTEXITCODE -ne 0) { throw 'ARP-ENV-PYTHON-PACKAGES: imports failed after installation' }
    }
}

[pscustomobject]@{
    Python = $python
    CMake = $cmake
    Ninja = $ninja
    Gcc = $gcc
    Gxx = $gxx
    VulkanSdk = $vulkanSdk
    Slang = $slang
    RenderDoc = $renderDoc
}
