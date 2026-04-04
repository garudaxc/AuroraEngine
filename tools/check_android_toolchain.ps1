# Prints JDK / Android SDK hints for the GaEngine android/ Gradle project.
Write-Host "=== Environment ===" 
Write-Host "JAVA_HOME=$env:JAVA_HOME"
Write-Host "ANDROID_SDK_ROOT=$env:ANDROID_SDK_ROOT"
Write-Host "ANDROID_HOME=$env:ANDROID_HOME"

Write-Host "`n=== Java (AGP 7.4.x needs 11+, AGP 8.x needs 17+) ==="
$javaExe = $null
if ($env:JAVA_HOME -and (Test-Path "$env:JAVA_HOME\bin\java.exe")) {
    $javaExe = "$env:JAVA_HOME\bin\java.exe"
}
if (-not $javaExe) {
    $c = Get-Command java -ErrorAction SilentlyContinue
    if ($c) { $javaExe = $c.Source }
}
if ($javaExe) {
    & $javaExe -version 2>&1
} else {
    Write-Host "java.exe not found on PATH and JAVA_HOME\bin\java.exe missing."
}

Write-Host "`n=== Android SDK (expected under sdk.dir or ANDROID_SDK_ROOT) ==="
$sdk = $env:ANDROID_SDK_ROOT
if (-not $sdk) { $sdk = $env:ANDROID_HOME }
if ($sdk -and (Test-Path $sdk)) {
    Write-Host "SDK root: $sdk"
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
    Write-Host "`napp/build.gradle.kts expects: AGP 7.4.2 + Gradle 7.6.4, compileSdk 34, ndkVersion 25.2.9519653, CMake 3.22.1, Java 11"
    Write-Host "If your NDK folder name differs, change android { ndkVersion = ... }."
} else {
    Write-Host "No SDK path found. Set ANDROID_SDK_ROOT and run tools/write_android_local_properties.ps1"
}

Write-Host "`n=== Gradle JDK hint ==="
Write-Host "If JAVA_HOME is 1.8, set JAVA_HOME to JDK 17+ or set org.gradle.java.home in android/gradle.properties"
