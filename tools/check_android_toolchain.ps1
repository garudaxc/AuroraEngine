# Prints JDK / Android SDK hints for the GaEngine android/ Gradle project.
$repoRoot = Split-Path $PSScriptRoot -Parent
$localProps = Join-Path $repoRoot "android\local.properties"

Write-Host "=== Environment ==="
Write-Host "JAVA_HOME=$env:JAVA_HOME"
Write-Host "ANDROID_SDK_ROOT=$env:ANDROID_SDK_ROOT"
Write-Host "ANDROID_HOME=$env:ANDROID_HOME"

Write-Host "`n=== Java (AGP 8.13.0 + Gradle 8.13 requires JDK 17+) ==="
$javaCandidates = @()
if ($env:JAVA_HOME) { $javaCandidates += (Join-Path $env:JAVA_HOME "bin\java.exe") }
$javaCmd = Get-Command java -ErrorAction SilentlyContinue
if ($javaCmd) { $javaCandidates += $javaCmd.Source }
$javaCandidates += @(
    "D:\Program Files\Android Studio\jbr\bin\java.exe",
    "C:\Program Files\Android\Android Studio\jbr\bin\java.exe",
    "D:\Program Files\Android\Android Studio\jbr\bin\java.exe"
)
$foundJava = $false
foreach ($candidate in ($javaCandidates | Select-Object -Unique)) {
    if ($candidate -and (Test-Path $candidate)) {
        Write-Host "Found java: $candidate"
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        & $candidate -version 2>&1 | ForEach-Object { "$_" }
        $ErrorActionPreference = $prevEap
        $foundJava = $true
        break
    }
}
if (-not $foundJava) {
    Write-Host "No valid java.exe found on PATH, JAVA_HOME, or default Android Studio JBR locations."
}

Write-Host "`n=== Android SDK ==="
$sdk = $null
if (Test-Path $localProps) {
    $line = Get-Content $localProps | Where-Object { $_ -match '^\s*sdk\.dir\s*=' } | Select-Object -First 1
    if ($line) {
        $raw = ($line -replace '^\s*sdk\.dir\s*=\s*', '').Trim()
        $parsed = $raw.Replace('\:', ':').Replace('\\', '\')
        if (Test-Path $parsed) {
            $sdk = $parsed
            Write-Host "SDK root (from android/local.properties): $sdk"
        }
    }
}
if (-not $sdk) {
    $envSdk = if ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT } else { $env:ANDROID_HOME }
    if ($envSdk -and (Test-Path $envSdk)) {
        $sdk = $envSdk
        Write-Host "SDK root (from env): $sdk"
    }
}

if ($sdk -and (Test-Path $sdk)) {
    $plat = Join-Path $sdk "platforms"
    if (Test-Path $plat) {
        Write-Host "Installed platforms:" (Get-ChildItem $plat -Directory | ForEach-Object { $_.Name } | Sort-Object)
    }
    $ndk = Join-Path $sdk "ndk"
    if (Test-Path $ndk) {
        Write-Host "Installed NDK:" (Get-ChildItem $ndk -Directory | ForEach-Object { $_.Name } | Sort-Object)
    }
    $cmake = Join-Path $sdk "cmake"
    if (Test-Path $cmake) {
        Write-Host "Installed CMake:" (Get-ChildItem $cmake -Directory | ForEach-Object { $_.Name } | Sort-Object)
    }
    Write-Host "`napp/build.gradle.kts expects: AGP 8.13.0 + Gradle 8.13, compileSdk 34, ndkVersion 25.2.9519653, CMake 3.22.1, Java 17"
} else {
    Write-Host "No valid SDK path found. Configure android/local.properties or set ANDROID_SDK_ROOT."
}
