<#
.SYNOPSIS
    Compiles dev/data/shader/dx11/*.shader to Vulkan 1.1 SPIR-V and stages sample FBX models for Android APK packaging.
#>
param(
    [string]$OutputAssetsDir = "",
    [switch]$SkipFbx,
    [switch]$MobileRender,
    [switch]$MobileShaderDebug,
    [switch]$ForceRecompile
)

$ErrorActionPreference = "Stop"
if ($MobileShaderDebug -and !$MobileRender) { throw "-MobileShaderDebug requires -MobileRender." }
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

# The same standalone output folder can be reused for different sample profiles.
$profileStamp = (Get-Item -LiteralPath $shaderOutDir).Parent.FullName + ".shader-profile"
$profileKey = if ($MobileRender) { "mobile" } else { "default" }
if ($MobileShaderDebug) { $profileKey += "-debug" }
if (-not (Test-Path -LiteralPath $profileStamp) -or ([string](Get-Content -LiteralPath $profileStamp -Raw)).Trim() -ne $profileKey) {
    $ForceRecompile = $true
    # If compilation is interrupted neither profile can reuse a partially converted set.
    Set-Content -LiteralPath $profileStamp -Value "incomplete" -Encoding Ascii
}

# Android and HarmonyOS share this pack. Keep desktop SSR out of both
# profiles, including previously generated stages in incremental rawfiles.
foreach ($file in Get-ChildItem -LiteralPath $shaderOutDir -Filter "ssr-*" -File) {
    if ($file.Name -match '^ssr-[\w-]+\.(shader|(vs|ps|cs)\.spv(\.tmp)?)$') {
        Remove-Item -LiteralPath $file.FullName -Force
    }
}
$manifests = Get-ChildItem -Path $shaderRoot -Filter "*.shader" -File |
    Where-Object { $_.BaseName -notlike "ssr-*" }
if (-not $manifests) {
    throw "No .shader manifests found under $shaderRoot"
}

$includes = Get-ChildItem -Path $shaderRoot -Filter "*.hlsli" -File
# Flag, compiler and validator changes also invalidate standalone invocations.
$newestIncludeTime = (Get-Item -LiteralPath $PSCommandPath, $dxc, $validator |
    Sort-Object LastWriteTimeUtc -Descending | Select-Object -First 1).LastWriteTimeUtc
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

    if (-not $ForceRecompile -and (Test-Path $OutSpvPath) -and ((Get-Item -LiteralPath $OutSpvPath).LastWriteTimeUtc -ge $depTime)) {
        return
    }

    $tmpSpv = "$OutSpvPath.tmp"
    if (Test-Path $tmpSpv) { Remove-Item -Force $tmpSpv }

    Write-Host "Compiling $Id ($Profile, $Entry) -> $([IO.Path]::GetFileName($OutSpvPath))"
    $dxcArgs = @("-spirv", "-fspv-target-env=vulkan1.1", "-T", "${Profile}_6_0", "-E", $Entry,
                 "-D", "GA_MOBILE_REFLECTIONS=1")
    if ($MobileRender) { $dxcArgs += @("-D", "GA_MOBILE_RENDER=1") }
    # Embed source and line mappings without changing optimization or embedding
    # the compiler invocation (which contains target-specific output paths).
    if ($MobileShaderDebug) {
        $dxcArgs += "-fspv-debug=line"
        # Keep absolute checkout paths out of embedded OpString records.
        $SourcePath = $SourcePath.Substring($shaderRoot.Length + 1)
        $tmpSpv = [System.IO.Path]::GetFullPath($tmpSpv)
    }
    $dxcArgs += $ShiftArgs + @("-Fo", $tmpSpv, $SourcePath)
    if ($MobileShaderDebug) { Push-Location -LiteralPath $shaderRoot }
    try { & $dxc @dxcArgs }
    finally { if ($MobileShaderDebug) { Pop-Location } }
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
    if ($ForceRecompile -or -not (Test-Path $destManifest) -or ((Get-Item -LiteralPath $destManifest).LastWriteTimeUtc -lt $manifestTime)) {
        Copy-Item -LiteralPath $manifestFile.FullName -Destination $destManifest -Force
    }

    if ($shaderPass -eq "Compute") {
        $src = Join-Path $shaderRoot ([string]$json.compute.file)
        $entry = if ($json.compute.entry) { [string]$json.compute.entry } else { "Main" }
        $outSpv = Join-Path $shaderOutDir "$shaderId.cs.spv"
        Invoke-CompileStage -Id $shaderId -SourcePath $src -Profile "cs" -Entry $entry `
            -ShiftArgs @("-fvk-b-shift", "0", "0", "-fvk-t-shift", "32", "0", "-fvk-u-shift", "160", "0", "-fvk-s-shift", "192", "0") `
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

    # Keep the original binding numbers and vertex layouts. No new manifest
    # or bytecode dependencies for desktop/FBXViewer.
    $variants = @()
    if ($shaderId -in @("forward-pbr", "forward-pbr-instanced", "forward-pbr-reflections")) {
        $variants = @("solid", "compact", "compact-solid")
    } elseif ($shaderId -in @("terrain-cdlod", "forward-pbr-masked", "forward-pbr-masked-instanced")) {
        $variants = @("compact")
    } elseif ($shaderId -eq "cluster-build") {
        $variants = @("pretransform")
    }
    if ($shaderId -in @("forward-pbr", "forward-pbr-instanced")) {
        # Old generated assets survive incremental Gradle builds. Retire only
        # the four superseded no-clip shaders, in either sample profile.
        foreach ($old in "opaque", "compact-opaque") {
            $oldId = "$shaderId-$old"
            $oldManifest = Join-Path $shaderOutDir "$oldId.shader"
            if (-not (Test-Path -LiteralPath $oldManifest -PathType Leaf)) { continue }
            try {
                $previous = Get-Content -LiteralPath $oldManifest -Raw -Encoding UTF8 | ConvertFrom-Json
            } catch { continue }
            if ($previous.id -cne $oldId -or $previous.pass -cne $shaderPass -or
                $previous.vertex.file -cne $json.vertex.file -or $previous.pixel.file -cne $json.pixel.file -or
                $previous.PSObject.Properties["defaults"]) { continue }
            foreach ($suffix in "vs.spv", "ps.spv", "shader") {
                $stale = Join-Path $shaderOutDir "$oldId.$suffix"
                if (Test-Path -LiteralPath $stale -PathType Leaf) { Remove-Item -LiteralPath $stale -Force }
            }
        }
    }
    foreach ($variant in $variants) {
        $id = "$shaderId-$variant"
        if (-not $MobileRender) {
            foreach ($suffix in "shader", "vs.spv", "ps.spv", "cs.spv") {
                $stale = Join-Path $shaderOutDir "$id.$suffix"
                if (Test-Path -LiteralPath $stale) { Remove-Item -LiteralPath $stale -Force }
            }
            continue
        }
        $json.id = $id
        $json.PSObject.Properties.Remove("defaults")
        $json | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $shaderOutDir "$id.shader") -Encoding Ascii
        if ($shaderPass -eq "Compute") {
            Invoke-CompileStage -Id $id -Profile "cs" -Entry $entry -SourcePath $src `
                -ShiftArgs @("-D", "GA_MOBILE_PRETRANSFORM=1", "-fvk-b-shift", "0", "0", "-fvk-t-shift", "32", "0", "-fvk-u-shift", "160", "0", "-fvk-s-shift", "192", "0") `
                -OutSpvPath (Join-Path $shaderOutDir "$id.cs.spv") -ManifestTime $manifestTime
            continue
        }
        Copy-Item -LiteralPath (Join-Path $shaderOutDir "$shaderId.vs.spv") -Destination (Join-Path $shaderOutDir "$id.vs.spv") -Force
        $flags = @("-fvk-b-shift", "256", "0", "-fvk-t-shift", "288", "0", "-fvk-s-shift", "416", "0")
        foreach ($flag in $variant.Split("-")) { $flags += @("-D", "GA_MOBILE_$($flag.ToUpperInvariant())=1") }
        Invoke-CompileStage -Id $id -Profile "ps" -Entry "Main" -ShiftArgs $flags `
            -SourcePath (Join-Path $shaderRoot $json.pixel.file) `
            -OutSpvPath (Join-Path $shaderOutDir "$id.ps.spv") -ManifestTime $manifestTime
    }
}

Set-Content -LiteralPath $profileStamp -Value $profileKey -Encoding Ascii
if ($SkipFbx) {
    Write-Host "Prepared Android Vulkan shaders in: $OutputAssetsDir"
    return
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
