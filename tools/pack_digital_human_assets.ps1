<#
.SYNOPSIS
    Stages a static glTF/GLB and a DigitalHuman studio profile template
    and optionally converts textures to KTX2 (ASTC 4x4/6x6 for HarmonyOS/mobile or BC7 for desktop).
.EXAMPLE
    .\tools\pack_digital_human_assets.ps1 -InputModel C:\Models\head.glb -OutputDir .\dev\data\sample\digitalhuman\myhead
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$InputModel,

    [Parameter(Mandatory = $true)]
    [string]$OutputDir,

    [string]$HdrPath = "",
    [ValidateSet("None", "ASTC_4x4", "ASTC_6x6", "BC7")]
    [string]$CompressFormat = "None"
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path -LiteralPath $InputModel)) {
    throw "Input model not found: $InputModel"
}

New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
$modelFileName = [IO.Path]::GetFileName($InputModel)
Copy-Item -LiteralPath $InputModel -Destination (Join-Path $OutputDir $modelFileName) -Force

$envHdrName = ""
if ($HdrPath -and (Test-Path -LiteralPath $HdrPath)) {
    $envHdrName = [IO.Path]::GetFileName($HdrPath)
    Copy-Item -LiteralPath $HdrPath -Destination (Join-Path $OutputDir $envHdrName) -Force
}

if ($CompressFormat -ne "None") {
    $toktx = Get-Command "toktx.exe" -ErrorAction SilentlyContinue
    if (-not $toktx) {
        Write-Warning "toktx.exe (KTX-Software) not found in PATH; skipping $CompressFormat compression."
    } else {
        $pngs = Get-ChildItem -Path $OutputDir -Filter "*.png" -File
        foreach ($png in $pngs) {
            $outKtx = [IO.Path]::ChangeExtension($png.FullName, ".ktx2")
            $isAlbedo = $png.BaseName -match "albedo|base|diffuse"
            $opt = @("--genmipmap", "--t2")
            if ($CompressFormat -eq "ASTC_4x4") { $opt += @("--encode", "uastc") }
            elseif ($CompressFormat -eq "ASTC_6x6") { $opt += @("--encode", "etc1s") }
            else { $opt += @("--encode", "uastc") }
            if ($isAlbedo) { $opt += @("--assign_oetf", "srgb") } else { $opt += @("--assign_oetf", "linear") }
            & $toktx.Source @opt $outKtx $png.FullName
            if ($LASTEXITCODE -ne 0) {
                Write-Warning "toktx failed for $($png.Name)"
            }
        }
    }
}

$profile = [ordered]@{
    version = 1
    name = [IO.Path]::GetFileNameWithoutExtension($InputModel)
    model = $modelFileName
    environmentHdr = $envHdrName
    studio = "studio.json"
    materials = @{}
}
$profileFile = [IO.Path]::ChangeExtension($modelFileName, ".json")
if ($profileFile -eq $profile.studio) { $profileFile = "portrait.json" }
$profilePath = Join-Path $OutputDir $profileFile
if (-not (Test-Path -LiteralPath $profilePath)) {
    $profile | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $profilePath -Encoding UTF8
    Write-Host "Wrote template profile: $profilePath"
    Write-Host "Complete the material bindings and add studio.json with camera and light settings."
    Write-Host "See docs/architecture/digital-human-studio.md before running the studio."
} else {
    Write-Host "Preserved existing profile: $profilePath"
}
