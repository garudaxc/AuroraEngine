[CmdletBinding()]
param(
    [string]$OutputDir = '',
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path (Split-Path -Parent $PSScriptRoot) 'dev\data\sample\character'
}

function Test-GlbFile {
    param([string]$Path)
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { return $false }
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 12) { return $false }
    return ($bytes[0] -eq 0x67 -and $bytes[1] -eq 0x6C -and $bytes[2] -eq 0x54 -and $bytes[3] -eq 0x46)
}

function Test-FbxFile {
    param([string]$Path)
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { return $false }
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 128) { return $false }
    $header = [System.Text.Encoding]::ASCII.GetString($bytes, 0, [Math]::Min(64, $bytes.Length))
    if ($header.StartsWith('version https://git-lfs.github.com/spec/v1')) { return $false }
    if ($header.StartsWith('<!DOCTYPE') -or $header.StartsWith('<html')) { return $false }
    return ($header.StartsWith('Kaydara FBX Binary') -or $header.Contains('; FBX'))
}

function Download-File {
    param([string]$Url, [string]$OutFile)
    $parent = Split-Path -Parent $OutFile
    New-Item -ItemType Directory -Path $parent -Force | Out-Null
    Write-Host "Downloading $Url -> $OutFile"
    $headers = @{ 'User-Agent' = 'AuroraEngine-AssetFetcher/1.0' }
    Invoke-WebRequest -Uri $Url -OutFile $OutFile -Headers $headers -UseBasicParsing
}

function Download-RpmFbx {
    param([string]$RepoPath, [string]$OutFile)
    $branch = 'master'
    $encodedPath = ($RepoPath -split '/' | ForEach-Object { [Uri]::EscapeDataString($_) }) -join '/'
    $rawUrl = "https://raw.githubusercontent.com/readyplayerme/animation-library/$branch/$encodedPath"
    $mediaUrl = "https://media.githubusercontent.com/media/readyplayerme/animation-library/$branch/$encodedPath"
    Download-File -Url $rawUrl -OutFile $OutFile
    if (Test-FbxFile $OutFile) {
        return $rawUrl
    }
    Write-Host "Raw URL returned LFS pointer or non-FBX, trying Git LFS media URL..."
    Download-File -Url $mediaUrl -OutFile $OutFile
    if (!(Test-FbxFile $OutFile)) {
        throw "Downloaded FBX is not a valid binary/ASCII FBX file: $OutFile"
    }
    return $mediaUrl
}

New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
$animDir = Join-Path $OutputDir 'animations'
New-Item -ItemType Directory -Path $animDir -Force | Out-Null

# 1. Xbot.glb from mrdoob/three.js
$xbotPath = Join-Path $OutputDir 'Xbot.glb'
$xbotUrl = 'https://raw.githubusercontent.com/mrdoob/three.js/dev/examples/models/gltf/Xbot.glb'
if ($Force -or !(Test-GlbFile $xbotPath)) {
    Download-File -Url $xbotUrl -OutFile $xbotPath
    if (!(Test-GlbFile $xbotPath)) {
        throw "Downloaded Xbot.glb is not a valid GLB binary: $xbotPath"
    }
}
$xbotHash = (Get-FileHash -LiteralPath $xbotPath -Algorithm SHA256).Hash
Write-Host "Xbot.glb OK ($((Get-Item $xbotPath).Length) bytes, SHA256=$xbotHash)"

# 2. Mixamo-compatible Jump & Falling_Idle FBX clips from readyplayerme/animation-library
$jumpPath = Join-Path $animDir 'Jump.fbx'
$jumpSourceUrl = ''
if ($Force -or !(Test-FbxFile $jumpPath)) {
    $jumpSourceUrl = Download-RpmFbx -RepoPath 'masculine/fbx/locomotion/M_Jog_Jump_001.fbx' -OutFile $jumpPath
}
$jumpHash = (Get-FileHash -LiteralPath $jumpPath -Algorithm SHA256).Hash
Write-Host "Jump.fbx OK ($((Get-Item $jumpPath).Length) bytes, SHA256=$jumpHash)"

$fallPath = Join-Path $animDir 'Jump_Idle.fbx'
$fallSourceUrl = ''
if ($Force -or !(Test-FbxFile $fallPath)) {
    $fallSourceUrl = Download-RpmFbx -RepoPath 'masculine/fbx/locomotion/M_Falling_Idle_002.fbx' -OutFile $fallPath
}
$fallHash = (Get-FileHash -LiteralPath $fallPath -Algorithm SHA256).Hash
Write-Host "Jump_Idle.fbx OK ($((Get-Item $fallPath).Length) bytes, SHA256=$fallHash)"

$licensePath = Join-Path $OutputDir 'LICENSE.txt'
$jumpInfo = if ($jumpSourceUrl) { $jumpSourceUrl } else { 'https://github.com/readyplayerme/animation-library/blob/master/masculine/fbx/locomotion/M_Jog_Jump_001.fbx' }
$fallInfo = if ($fallSourceUrl) { $fallSourceUrl } else { 'https://github.com/readyplayerme/animation-library/blob/master/masculine/fbx/locomotion/M_Falling_Idle_002.fbx' }
@"
CharacterSample Assets Provenance & License Notes
=================================================

1. Xbot.glb
   - Source: https://github.com/mrdoob/three.js/blob/dev/examples/models/gltf/Xbot.glb
   - Raw URL: $xbotUrl
   - SHA256: $xbotHash
   - Rig & Clips: Standard Mixamo humanoid rig (mixamorig*) with embedded idle, walk, run clips.
   - Terms: Distributed in Three.js examples (MIT repository; Mixamo stock character/animations are free to use per Adobe Mixamo terms).

2. animations/Jump.fbx
   - Source: https://github.com/readyplayerme/animation-library (masculine/fbx/locomotion/M_Jog_Jump_001.fbx)
   - Download URL: $jumpInfo
   - SHA256: $jumpHash
   - Rig & Clip: Mixamo-compatible humanoid skeleton (Hips, Spine, LeftUpLeg, ...) jump clip.
   - License: Ready Player Me Animation Library (free to use in commercial and non-commercial projects per repository license).

3. animations/Jump_Idle.fbx
   - Source: https://github.com/readyplayerme/animation-library (masculine/fbx/locomotion/M_Falling_Idle_002.fbx)
   - Download URL: $fallInfo
   - SHA256: $fallHash
   - Rig & Clip: Mixamo-compatible humanoid skeleton airborne/falling loop clip.
   - License: Ready Player Me Animation Library (free to use in commercial and non-commercial projects per repository license).
"@ | Set-Content -LiteralPath $licensePath -Encoding UTF8
