[CmdletBinding()]
param(
    [string]$Modules,
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Release',
    [ValidateSet('DX11', 'Vulkan')]
    [string]$Backend = 'DX11',
    [switch]$MobilePreview,
    [switch]$MobileShaderDebug,
    [switch]$Help
)

$ErrorActionPreference = 'Stop'

$moduleTargets = [ordered]@{
    Engine = @('engine')
    FBXViewer = @('FBXViewerPublish')
    CharacterSample = @('CharacterSamplePublish')
    DigitalHuman = @('DigitalHumanPublish')
    TextureGen = @('TextureGenPublish')
    ShaderTools = @('ShaderPackDX11')
    AudioProbe = @('AudioProbe')
    AssetIngest = @('AssetIngest')
    Tests = @('GaUnitTests', 'CsmTests', 'ClusteredLightingTests', 'AtmosphereTests', 'OceanTests', 'P4Tests', 'FBXViewerCoreTests', 'AssetIngestTests', 'AssetIngest', 'FBXViewerSwitchTest', 'TextureGenTest', 'ParticleGpuTests', 'SceneRendererGpuTests', 'CharacterSample')
    HairSample = @('HairSamplePublish')
}
$moduleNames = @($moduleTargets.Keys)
$moduleTags = @{
    Engine = 'Engine'
    FBXViewer = 'FBX'
    CharacterSample = 'Character'
    DigitalHuman = 'DigitalHuman'
    HairSample = 'Hair'
    TextureGen = 'TexGen'
    ShaderTools = 'Shader'
    AudioProbe = 'Audio'
    AssetIngest = 'AssetIngest'
    Tests = 'Tests'
}
$moduleKeys = [ordered]@{
    E = 'Engine'
    F = 'FBXViewer'
    C = 'CharacterSample'
    D = 'DigitalHuman'
    H = 'HairSample'
    T = 'TextureGen'
    S = 'ShaderTools'
    O = 'AudioProbe'
    I = 'AssetIngest'
    U = 'Tests'
}

if ($Help) {
    Write-Host 'Usage: build.bat [-Modules "Engine,FBXViewer" | -Modules All] [-Config Debug|Release] [-Backend DX11|Vulkan]'
    Write-Host '       build.bat -Modules CharacterSample -Backend Vulkan -MobilePreview [-MobileShaderDebug]'
    Write-Host "Modules: $($moduleNames -join ', ')"
    exit 0
}

function Read-BuildKey {
    if (![Console]::IsInputRedirected) {
        return [Console]::ReadKey($true).KeyChar
    }

    $character = [Console]::In.Read()
    if ($character -eq -1) { return $null }
    return [char]$character
}

function Select-BuildKey {
    param([string]$Prompt, [string]$Keys)

    Write-Host "$Prompt [$Keys] " -NoNewline
    while ($true) {
        $character = Read-BuildKey
        if ($null -eq $character) {
            Write-Host ''
            return 'Q'
        }
        $key = ([string]$character).ToUpperInvariant()
        if ($Keys.Contains($key)) {
            Write-Host $key
            return $key
        }
    }
}

function Select-BuildModules {
    $selected = @()
    while ($true) {
        Write-Host ''
        Write-Host 'GaEngine Windows build'
        foreach ($key in $moduleKeys.Keys) {
            $module = $moduleKeys[$key]
            $mark = if ($module -in $selected) { 'x' } else { ' ' }
            Write-Host "  [$mark] $key  $module"
        }
        Write-Host '  A  Toggle all'
        Write-Host '  B  Build selected'
        Write-Host '  Q  Quit'

        $key = Select-BuildKey 'Select' (($moduleKeys.Keys -join '') + 'ABQ')
        if ($key -eq 'Q') { return }
        if ($key -eq 'B') {
            if ($selected.Count) { return $selected }
            Write-Host 'Select at least one module first.'
        } elseif ($key -eq 'A') {
            $selected = @(if ($selected.Count -ne $moduleNames.Count) { $moduleNames })
        } else {
            $module = $moduleKeys[$key]
            if ($module -in $selected) {
                $selected = @($selected | Where-Object { $_ -ne $module })
            } else {
                $selected += $module
            }
        }
    }
}

function Resolve-BuildModules {
    param([string]$Selection)

    if ($Selection.Trim() -in @('A', 'All')) { return $moduleNames }
    foreach ($token in ($Selection.Trim() -split '[,\s]+')) {
        $index = 0
        if ([int]::TryParse($token, [ref]$index) -and $index -ge 1 -and $index -le $moduleNames.Count) {
            $moduleNames[$index - 1]
        } elseif ($moduleTargets.Contains($token)) {
            $moduleNames -eq $token
        } else {
            throw "Unknown module '$token'. Choose from $($moduleNames -join ', '), or All."
        }
    }
}

function Publish-BuildModules {
    param([string]$BuildDirectory, [string]$Binaries, [string[]]$SelectedModules,
        [string]$Configuration, [string]$RenderBackend)

    $backendTag = if ($RenderBackend -eq 'Vulkan') { 'vk' } else { 'dx11' }
    $configTag = if ($Configuration -eq 'Debug') { 'debug' } else { 'release' }
    if ($RenderBackend -eq 'Vulkan') {
        $packs = @('fbxviewer.vulkan.shaderpack')
        $texturePacks = @('texturegen.vulkan.shaderpack')
    } else {
        $packs = @('fbxviewer.shaderpack')
        $texturePacks = @('texturegen.shaderpack')
    }

    foreach ($module in $SelectedModules) {
        $artifactDirectory = $BuildDirectory
        $artifacts = switch ($module) {
            'Engine' {
                'engine.lib', 'ga_core_common.lib', 'ga_thirdparty.lib', 'ga_opengl.lib'
                if (Select-String -LiteralPath (Join-Path $BuildDirectory 'CMakeCache.txt') -Pattern '^GA_ENABLE_AUDIO:BOOL=ON$' -Quiet) {
                    'ga_audio.lib'
                }
                if ($RenderBackend -eq 'Vulkan') { 'ga_vulkan.lib' } else { 'ga_dx11.lib' }
            }
            'FBXViewer' { 'FBXViewer.exe'; $packs; $texturePacks }
            'CharacterSample' {
                $artifactDirectory = Join-Path $BuildDirectory 'charactersample-publish'
                'CharacterSample.exe', 'assets'
                $packs
                $texturePacks
            }
            'DigitalHuman' {
                $artifactDirectory = Join-Path $BuildDirectory 'digitalhumansample-publish'
                'DigitalHumanSample.exe'
                $packs
            }
            'HairSample' {
                $artifactDirectory = Join-Path $BuildDirectory 'hairsample-publish'
                'HairSample.exe'
                $packs
            }
            'TextureGen' {
                $artifactDirectory = Join-Path $BuildDirectory "texturegen-assets\$Configuration"
                $texturePacks
            }
            'ShaderTools' {
                if ($RenderBackend -eq 'Vulkan') { 'ShaderPackVulkan.exe' } else { 'ShaderPackDX11.exe' }
            }
            'AudioProbe' { 'AudioProbe.exe' }
            'AssetIngest' {
                'AssetIngest.exe'
            }
            'Tests' {
                'GaUnitTests.exe', 'CsmTests.exe', 'ClusteredLightingTests.exe', 'AtmosphereTests.exe', 'OceanTests.exe', 'P4Tests.exe', 'FBXViewerCoreTests.exe', 'AssetIngestTests.exe', 'AssetIngest.exe', 'FBXViewerSwitchTest.exe', 'TextureGenTest.exe', 'ParticleGpuTests.exe', 'SceneRendererGpuTests.exe'
                $packs
                $texturePacks
                if ($RenderBackend -eq 'Vulkan') { 'fbxviewer.vulkan', 'vulkan-rhi-test' }
            }
        }

        $directoryName = '{0}-{1}-{2}' -f $moduleTags[$module], $backendTag, $configTag
        $destination = Join-Path $Binaries $directoryName
        New-Item -ItemType Directory -Path $destination -Force | Out-Null
        foreach ($artifact in $artifacts) {
            Copy-Item -LiteralPath (Join-Path $artifactDirectory $artifact) -Destination $destination -Recurse -Force
            if ([IO.Path]::GetExtension($artifact) -eq '.exe') {
                $symbols = Join-Path $BuildDirectory ([IO.Path]::ChangeExtension($artifact, 'pdb'))
                if (Test-Path -LiteralPath $symbols -PathType Leaf) {
                    Copy-Item -LiteralPath $symbols -Destination $destination -Force
                }
            }
        }
        Write-Host "$module -> $destination"
    }
}

$interactiveBuild = !$PSBoundParameters.ContainsKey('Modules')
if ($interactiveBuild) {
    $selectedModules = @(Select-BuildModules)
    if (!$selectedModules.Count) { exit 0 }
    if (!$PSBoundParameters.ContainsKey('Config')) {
        $key = Select-BuildKey 'Configuration (D = Debug, R = Release, Q = Quit)' 'DRQ'
        if ($key -eq 'Q') { exit 0 }
        $Config = if ($key -eq 'D') { 'Debug' } else { 'Release' }
    }
    if (!$PSBoundParameters.ContainsKey('Backend')) {
        $key = Select-BuildKey 'Backend (D = DX11, V = Vulkan, Q = Quit)' 'DVQ'
        if ($key -eq 'Q') { exit 0 }
        $Backend = if ($key -eq 'D') { 'DX11' } else { 'Vulkan' }
    }
} else {
    try {
        $selectedModules = @(Resolve-BuildModules $Modules | Select-Object -Unique)
    } catch {
        [Console]::Error.WriteLine($_.Exception.Message)
        exit 2
    }
}

# Normalize casing so menu and CLI requests use the same Ninja cache.
$Config = @('Debug', 'Release') -eq $Config
$Backend = @('DX11', 'Vulkan') -eq $Backend
if ($MobilePreview -and ($Backend -ne 'Vulkan' -or 'CharacterSample' -notin $selectedModules)) {
    [Console]::Error.WriteLine('-MobilePreview requires -Modules CharacterSample and -Backend Vulkan.')
    exit 2
}
if ($MobileShaderDebug -and !$MobilePreview) {
    [Console]::Error.WriteLine('-MobileShaderDebug requires -MobilePreview.')
    exit 2
}
if ($Backend -eq 'DX11') {
    $vulkanOnly = @($selectedModules | Where-Object { $_ -in @('DigitalHuman', 'HairSample') })
    if ($vulkanOnly.Count -eq $selectedModules.Count) {
        [Console]::Error.WriteLine("$($vulkanOnly -join ', ') requires -Backend Vulkan.")
        exit 2
    }
    if ($vulkanOnly.Count) {
        Write-Host "Skipping Vulkan-only $($vulkanOnly -join ', ') for DX11."
        $selectedModules = @($selectedModules | Where-Object { $_ -notin $vulkanOnly })
    }
}
$targets = foreach ($name in $selectedModules) {
    if ($name -eq 'ShaderTools') {
        if ($Backend -eq 'Vulkan') { 'ShaderPackVulkan' } else { 'ShaderPackDX11' }
    } else {
        $moduleTargets[$name]
        if ($name -eq 'Tests' -and $Backend -eq 'Vulkan') {
            # HairSample --check-groom is part of the CPU suite.
            'HairSample'
        }
    }
}
$targetList = ($targets | Select-Object -Unique) -join ' '
$repo = Split-Path -Parent $PSScriptRoot
$buildRoot = Join-Path $repo 'intermediate\windows'
if ($Backend -eq 'Vulkan') {
    $buildRoot = Join-Path $buildRoot 'Vulkan'
    if ([string]::IsNullOrWhiteSpace($env:VULKAN_SDK)) {
        foreach ($scope in @('User', 'Machine')) {
            $sdkPath = [Environment]::GetEnvironmentVariable('VULKAN_SDK', $scope)
            if (![string]::IsNullOrWhiteSpace($sdkPath)) {
                $env:VULKAN_SDK = $sdkPath
                break
            }
        }
    }
}

$result = 1
try {
    Write-Host "Building $($selectedModules -join ', ') ($Config, $Backend)"
    & (Join-Path $PSScriptRoot 'build_windows.bat') $Config modules $Backend $targetList
    $result = $LASTEXITCODE
    if ($result -eq 0) {
        Publish-BuildModules -BuildDirectory (Join-Path $buildRoot $Config) -Binaries (Join-Path $repo 'Binaries') `
            -SelectedModules $selectedModules -Configuration $Config -RenderBackend $Backend
        if ($MobilePreview) {
            $previewArgs = @('publish', '--config', $Config)
            if ($MobileShaderDebug) { $previewArgs += '--shader-debug' }
            & python -B (Join-Path $PSScriptRoot 'mobile_preview.py') @previewArgs
            if ($LASTEXITCODE -ne 0) { throw "Mobile Preview publication failed ($LASTEXITCODE)." }
        }
    } else {
        [Console]::Error.WriteLine("Build failed (exit $result).")
    }
} catch {
    $result = 1
    [Console]::Error.WriteLine($_.Exception.Message)
} finally {
    if ($interactiveBuild) {
        Write-Host ''
        Write-Host 'Press any key to exit...'
        $null = Read-BuildKey
    }
}
exit $result
