[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SourceRoot,
    [Parameter(Mandatory)][string]$InstallRoot,
    [Parameter(Mandatory)][psobject]$Tools,
    [ValidateSet('win-vulkan-release', 'win-vulkan-debug')][string]$Preset = 'win-vulkan-release',
    [string]$BuildDirectory,
    [ValidateRange(1, 65535)][int]$Parallel = 2
)

$ErrorActionPreference = 'Stop'
$source = (Resolve-Path -LiteralPath $SourceRoot).Path
if (!(Test-Path -LiteralPath "$source/CMakePresets.json" -PathType Leaf)) {
    throw "ARP-SDK-SOURCE: $source"
}
$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($InstallRoot)
if ((Test-Path -LiteralPath $destination) -and
    (!(Test-Path -LiteralPath $destination -PathType Container) -or
        (Get-ChildItem -LiteralPath $destination -Force | Select-Object -First 1))) {
    throw "ARP-SDK-DESTINATION: choose an empty install directory ($destination)"
}
if (!$BuildDirectory) { $BuildDirectory = Join-Path $source "build/$Preset" }
$build = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDirectory)
foreach ($tool in @('CMake', 'Python', 'Ninja', 'Gcc', 'Gxx', 'Slang')) {
    if (!$Tools.$tool -or !(Test-Path -LiteralPath $Tools.$tool -PathType Leaf)) {
        throw "ARP-SDK-TOOL: $tool"
    }
}
if (!$Tools.VulkanSdk -or !(Test-Path -LiteralPath $Tools.VulkanSdk -PathType Container)) {
    throw 'ARP-SDK-TOOL: VulkanSdk'
}

function Invoke-ArpCMake($Stage, $Arguments) {
    & $Tools.CMake @Arguments | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "ARP-SDK-${Stage}: CMake exited $LASTEXITCODE" }
}

Invoke-ArpCMake 'CONFIGURE' @('--preset', $Preset, '-S', $source, '-B', $build,
    '-DARP_BUILD_EDITOR=ON', "-DCMAKE_C_COMPILER=$($Tools.Gcc)", "-DCMAKE_CXX_COMPILER=$($Tools.Gxx)",
    "-DCMAKE_MAKE_PROGRAM=$($Tools.Ninja)", "-DPython3_EXECUTABLE=$($Tools.Python)",
    "-DARP_VULKAN_SDK=$($Tools.VulkanSdk)", "-DSLANGC_EXECUTABLE=$($Tools.Slang)")
Invoke-ArpCMake 'BUILD' @('--build', $build, '--target', 'arp_game_development', '--parallel', $Parallel)
Invoke-ArpCMake 'INSTALL' @('--install', $build, '--prefix', $destination, '--component', 'GameDevelopment')

$report = & $Tools.Python "$destination/skills/arp-start/scripts/check_install.py" $destination
if ($LASTEXITCODE -ne 0) { throw "ARP-SDK-INSTALL-CHECK: $report" }
$kit = $report | ConvertFrom-Json
if ($kit.status -ne 'ok' -or $kit.sdkTarget.system -ne 'Windows') { throw "ARP-SDK-TARGET: $report" }
$report = & $Tools.Python "$destination/$($kit.projectTool)" $destination --check --compiler $Tools.Gxx --cmake $Tools.CMake --ninja $Tools.Ninja
if ($LASTEXITCODE -ne 0) { throw "ARP-SDK-LINK-CHECK: $report" }
$check = $report | ConvertFrom-Json
if ($check.status -ne 'ok' -or $check.linkedProfile -ne 'minimal') { throw "ARP-SDK-LINK-CHECK: $report" }

[pscustomobject]@{
    InstallRoot = $destination
    SdkTarget = $kit.sdkTarget
    LinkedProfile = $check.linkedProfile
}
