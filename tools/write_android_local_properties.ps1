# Writes android/local.properties with sdk.dir from ANDROID_SDK_ROOT or ANDROID_HOME.
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$androidDir = Join-Path $root "android"
$propFile = Join-Path $androidDir "local.properties"

$sdk = $env:ANDROID_SDK_ROOT
if (-not $sdk) { $sdk = $env:ANDROID_HOME }
if (-not $sdk -or -not (Test-Path $sdk)) {
    Write-Error "Set ANDROID_SDK_ROOT or ANDROID_HOME to your Android SDK path (directory containing platforms/, ndk/)."
}

# Gradle Windows format: sdk.dir=D\:\\develop\\AndroidSdk
$sdk = $sdk.TrimEnd('\')
if ($sdk -match '^([A-Za-z]):\\(.+)$') {
    $drive = $Matches[1]
    # Properties file: each path separator -> doubled backslash (use .Replace, not regex replace)
    $tail = $Matches[2].Replace('\', '\\')
    $gradlePath = "${drive}\:\\$tail"
} else {
    $gradlePath = $sdk.Replace('\', '\\')
}
$content = "sdk.dir=$gradlePath`r`n"
Set-Content -Path $propFile -Value $content -Encoding UTF8
Write-Host "Wrote $propFile"
Write-Host "sdk.dir=$gradlePath"
