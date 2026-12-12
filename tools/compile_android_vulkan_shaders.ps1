<#
.SYNOPSIS
    Compiles dev/data/shader/dx11/*.shader to Vulkan 1.1 SPIR-V and stages sample FBX models for Android APK packaging.
#>
param(
    [string]$OutputAssetsDir = ""
)

$ErrorActionPreference = "Stop"
$repoRoot = (Get-Item -LiteralPath (Join-Path $PSScriptRoot "..")).FullName
if (-not $OutputAssetsDir) {
    $OutputAssetsDir = Join-Path $repoRoot "android\app\build\generated\ga_assets"
}

$vulkanSdk = $env:VULKAN_SDK
if (-not $vulkanSdk -or -not (Test-Path $vulkanSdk)) {
    throw "VULKAN_SDK environment variable is not set or invalid. Install LunarG Vulkan SDK and set VULKAN_SDK."
}

$dxc = Join-Path $vulkanSdk "Bin\dxc.exe"
$validator = Join-Path $vulkanSdk "Bin\spirv-val.exe"
if (-not (Test-Path $dxc) -or -not (Test-Path $validator)) {
    throw "Missing dxc.exe or spirv-val.exe under $vulkanSdk\Bin"
}

$shaderRoot = Join-Path $repoRoot "dev\data\shader\dx11"
$shaderOutDir = Join-Path $OutputAssetsDir "fbxviewer.vulkan"
New-Item -ItemType Directory -Force -Path $shaderOutDir | Out-Null

$manifests = Get-ChildItem -Path $shaderRoot -Filter "*.shader" -File
if (-not $manifests) {
    throw "No .shader manifests found under $shaderRoot"
}

$includes = Get-ChildItem -Path $shaderRoot -Filter "*.hlsli" -File
$newestIncludeTime = [datetime]::MinValue
foreach ($inc in $includes) {
    if ($inc.LastWriteTimeUtc -gt $newestIncludeTime) {
        $newestIncludeTime = $inc.LastWriteTimeUtc
    }
}

function Invoke-CompileStage {
    param(
        [string]$Id,
        [string]$SourcePath,
        [string]$Profile,
        [string]$Entry,
        [string[]]$ShiftArgs,
        [string]$OutSpvPath,
        [datetime]$ManifestTime
    )

    $srcTime = (Get-Item -LiteralPath $SourcePath).LastWriteTimeUtc
    $depTime = $ManifestTime
    if ($srcTime -gt $depTime) { $depTime = $srcTime }
    if ($newestIncludeTime -gt $depTime) { $depTime = $newestIncludeTime }

    if ((Test-Path $OutSpvPath) -and ((Get-Item -LiteralPath $OutSpvPath).LastWriteTimeUtc -ge $depTime)) {
        return
    }

    $tmpSpv = "$OutSpvPath.tmp"
    if (Test-Path $tmpSpv) { Remove-Item -Force $tmpSpv }

    Write-Host "Compiling $Id ($Profile, $Entry) -> $([IO.Path]::GetFileName($OutSpvPath))"
    $dxcArgs = @("-spirv", "-fspv-target-env=vulkan1.1", "-T", "${Profile}_6_0", "-E", $Entry) + $ShiftArgs + @("-Fo", $tmpSpv, $SourcePath)
    & $dxc @dxcArgs
    if ($LASTEXITCODE -ne 0) {
        throw "dxc.exe failed for $Id ($Profile) from $SourcePath"
    }

    & $validator --target-env vulkan1.1 $tmpSpv
    if ($LASTEXITCODE -ne 0) {
        throw "spirv-val.exe failed for $Id ($Profile)"
    }

    Move-Item -Force $tmpSpv $OutSpvPath
}

foreach ($manifestFile in $manifests) {
    $json = Get-Content -LiteralPath $manifestFile.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
    $shaderId = [string]$json.id
    $shaderPass = [string]$json.pass
    $manifestTime = $manifestFile.LastWriteTimeUtc

    $destManifest = Join-Path $shaderOutDir $manifestFile.Name
    if (-not (Test-Path $destManifest) -or ((Get-Item -LiteralPath $destManifest).LastWriteTimeUtc -lt $manifestTime)) {
        Copy-Item -LiteralPath $manifestFile.FullName -Destination $destManifest -Force
    }

    if ($shaderPass -eq "Compute") {
        $src = Join-Path $shaderRoot ([string]$json.compute.file)
        $entry = if ($json.compute.entry) { [string]$json.compute.entry } else { "Main" }
        $outSpv = Join-Path $shaderOutDir "$shaderId.cs.spv"
        Invoke-CompileStage -Id $shaderId -SourcePath $src -Profile "cs" -Entry $entry `
            -ShiftArgs @("-fvk-b-shift", "0", "0", "-fvk-t-shift", "32", "0", "-fvk-u-shift", "160", "0") `
            -OutSpvPath $outSpv -ManifestTime $manifestTime
    } else {
        foreach ($stage in @("vertex", "pixel")) {
            $stageProp = $json.PSObject.Properties[$stage]
            if (-not $stageProp -or -not $stageProp.Value) {
                if ($stage -eq "vertex") {
                    throw "$($manifestFile.Name): missing vertex stage"
                }
                continue
            }
            $profile = if ($stage -eq "vertex") { "vs" } else { "ps" }
            $base = if ($stage -eq "vertex") { 0 } else { 256 }
            $textures = $base + 32
            $samplers = $base + 160
            $src = Join-Path $shaderRoot ([string]$stageProp.Value.file)
            $entry = if ($stageProp.Value.entry) { [string]$stageProp.Value.entry } else { "Main" }
            $outSpv = Join-Path $shaderOutDir "$shaderId.$profile.spv"
            Invoke-CompileStage -Id $shaderId -SourcePath $src -Profile $profile -Entry $entry `
                -ShiftArgs @("-fvk-b-shift", "$base", "0", "-fvk-t-shift", "$textures", "0", "-fvk-s-shift", "$samplers", "0") `
                -OutSpvPath $outSpv -ManifestTime $manifestTime
        }
    }
}

# Stage lightweight built-in FBX sample models for APK assets/sample/
$fbxAssetsRoot = Join-Path $repoRoot "tests\assets\fbx"
$sampleOutDir = Join-Path $OutputAssetsDir "sample"
$sampleFiles = @(
    "material-uv.fbx",
    "cube.fbx",
    "vertex-attributes.fbx",
    "animation\model.fbx",
    "animation\motions.fbx"
)

foreach ($rel in $sampleFiles) {
    $srcPath = Join-Path $fbxAssetsRoot $rel
    if (-not (Test-Path $srcPath)) {
        throw "Missing sample FBX asset: $srcPath"
    }
    $dstPath = Join-Path $sampleOutDir $rel
    $dstParent = Split-Path $dstPath -Parent
    New-Item -ItemType Directory -Force -Path $dstParent | Out-Null
    if (-not (Test-Path $dstPath) -or ((Get-Item -LiteralPath $dstPath).LastWriteTimeUtc -lt (Get-Item -LiteralPath $srcPath).LastWriteTimeUtc)) {
        Copy-Item -LiteralPath $srcPath -Destination $dstPath -Force
    }
}

Write-Host "Prepared Android Vulkan shaders and sample FBX assets in: $OutputAssetsDir"
