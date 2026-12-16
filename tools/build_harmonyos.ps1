<#
.SYNOPSIS
    Prepares FBXViewer assets, cross-compiles its native library, or assembles the HarmonyOS HAP.
#>
param(
    [ValidateSet('PrepareAssets', 'NativeOnly', 'Hap')]
    [string]$Mode = 'Hap',

    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Debug',

    [string]$DevEcoRoot = $env:DEVECO_HOME,
    [string]$VulkanSdk = $env:VULKAN_SDK
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$project = Join-Path $repo 'harmonyos'
$entry = Join-Path $project 'entry'
$profile = Join-Path $project 'build-profile.json5'

if (-not $VulkanSdk) {
    $VulkanSdk = [Environment]::GetEnvironmentVariable('VULKAN_SDK', 'User')
}
if (-not $VulkanSdk) {
    $VulkanSdk = [Environment]::GetEnvironmentVariable('VULKAN_SDK', 'Machine')
}
if (-not $VulkanSdk) {
    throw 'Set VULKAN_SDK or pass -VulkanSdk with the installed LunarG Vulkan SDK path.'
}
$VulkanSdk = (Resolve-Path -LiteralPath $VulkanSdk).Path

if ($Mode -ne 'PrepareAssets') {
    if (-not $DevEcoRoot) {
        throw 'Set DEVECO_HOME or pass -DevEcoRoot with the DevEco Studio installation path.'
    }
    $DevEcoRoot = (Resolve-Path -LiteralPath $DevEcoRoot).Path
    $sdk = Join-Path $DevEcoRoot 'sdk'
    $native = Join-Path $sdk 'default\openharmony\native'
    $toolchain = Join-Path $native 'build\cmake\ohos.toolchain.cmake'
    if (-not (Test-Path -LiteralPath $toolchain -PathType Leaf)) {
        throw "HarmonyOS native toolchain is missing at $toolchain"
    }
}

$savedVulkanSdk = $env:VULKAN_SDK
$savedDevEcoSdk = $env:DEVECO_SDK_HOME
$savedJavaHome = $env:JAVA_HOME
$savedNodeHome = $env:NODE_HOME
$savedPath = $env:PATH
try {
    $env:VULKAN_SDK = $VulkanSdk

    if ($Mode -ne 'NativeOnly') {
        if (-not (Test-Path -LiteralPath $profile)) {
            Copy-Item -LiteralPath "$profile.example" -Destination $profile
        }
        $rawfiles = Join-Path $entry 'src\main\resources\rawfile'
        & (Join-Path $PSScriptRoot 'compile_android_vulkan_shaders.ps1') -OutputAssetsDir $rawfiles
    }

    if ($Mode -eq 'NativeOnly') {
        $cmake = (Get-Command cmake.exe -ErrorAction Stop).Source
        $ninja = (Get-Command ninja.exe -ErrorAction Stop).Source
        $source = Join-Path $entry 'src\main\cpp'
        $output = Join-Path $repo "intermediate\harmonyos\arm64-v8a\$Config"
        $configure = @(
            '-S', $source, '-B', $output, '-G', 'Ninja', "-DCMAKE_MAKE_PROGRAM=$ninja",
            "-DCMAKE_TOOLCHAIN_FILE=$toolchain", '-DOHOS_ARCH=arm64-v8a', '-DOHOS_STL=c++_shared',
            "-DCMAKE_BUILD_TYPE=$Config"
        )
        & $cmake @configure
        if ($LASTEXITCODE -ne 0) { throw "HarmonyOS CMake configure failed ($LASTEXITCODE)." }
        & $cmake --build $output
        if ($LASTEXITCODE -ne 0) { throw "HarmonyOS native build failed ($LASTEXITCODE)." }
        Write-Host (Join-Path $output 'libga_fbxviewer.so')
    }

    if ($Mode -eq 'Hap') {
        $env:DEVECO_SDK_HOME = $sdk
        $env:JAVA_HOME = Join-Path $DevEcoRoot 'jbr'
        $env:NODE_HOME = Join-Path $DevEcoRoot 'tools\node'
        $previewer = Join-Path $sdk 'default\openharmony\previewer\common\bin'
        $hmsTools = Join-Path $sdk 'default\hms\toolchains\lib'
        $env:PATH = "$env:NODE_HOME;$env:JAVA_HOME\bin;$hmsTools;$previewer;$savedPath"
        $ohpm = Join-Path $DevEcoRoot 'tools\ohpm\bin\ohpm.bat'
        $hvigor = Join-Path $DevEcoRoot 'tools\hvigor\bin\hvigorw.js'
        $node = Join-Path $env:NODE_HOME 'node.exe'
        Push-Location $project
        try {
            & $ohpm install --all
            if ($LASTEXITCODE -ne 0) { throw "HarmonyOS dependency setup failed ($LASTEXITCODE)." }
            $assemble = @(
                'assembleHap', '--mode', 'module', '-p', 'product=default', '-p', 'module=entry@default',
                '-p', "buildMode=$($Config.ToLowerInvariant())", '--no-daemon'
            )
            & $node $hvigor @assemble
            if ($LASTEXITCODE -ne 0) { throw "HarmonyOS HAP build failed ($LASTEXITCODE)." }
        } finally {
            Pop-Location
        }
        $packages = @(Get-ChildItem -LiteralPath (Join-Path $entry 'build\default\outputs\default') -Filter '*.hap')
        if ($packages.Count -eq 0) { throw 'Hvigor completed without an entry HAP.' }
        $packages | ForEach-Object { Write-Host $_.FullName }
    }
} finally {
    $env:VULKAN_SDK = $savedVulkanSdk
    $env:DEVECO_SDK_HOME = $savedDevEcoSdk
    $env:JAVA_HOME = $savedJavaHome
    $env:NODE_HOME = $savedNodeHome
    $env:PATH = $savedPath
}
