<#
.SYNOPSIS
    Build and verify GaEngine Android native libraries and/or Debug APK from CLI.
#>
param(
    [ValidateSet("NativeOnly", "Apk", "All")]
    [string]$Mode = "NativeOnly",

    [ValidateSet("arm64-v8a", "armeabi-v7a", "x86_64")]
    [string]$Abi = "arm64-v8a",

    [ValidateSet("Debug", "Release")]
    [string]$Config = "Debug"
)

$ErrorActionPreference = "Stop"
$repoRoot = (Get-Item -LiteralPath (Join-Path $PSScriptRoot "..")).FullName
$androidDir = Join-Path $repoRoot "android"
$localProps = Join-Path $androidDir "local.properties"

function Resolve-AndroidSdk {
    if (Test-Path $localProps) {
        $line = Get-Content $localProps | Where-Object { $_ -match '^\s*sdk\.dir\s*=' } | Select-Object -First 1
        if ($line) {
            $raw = ($line -replace '^\s*sdk\.dir\s*=\s*', '').Trim()
            $parsed = $raw.Replace('\:', ':').Replace('\\', '\')
            if (Test-Path $parsed) { return $parsed }
        }
    }
    foreach ($candidate in @($env:ANDROID_SDK_ROOT, $env:ANDROID_HOME, "D:\develop\AndroidSdk")) {
        if ($candidate -and (Test-Path $candidate)) { return $candidate }
    }
    throw "Cannot locate Android SDK. Set sdk.dir in android/local.properties or ANDROID_SDK_ROOT."
}

function Resolve-Java17Home {
    $candidates = @()
    if ($env:JAVA_HOME) { $candidates += $env:JAVA_HOME }
    $candidates += @(
        "D:\Program Files\Android Studio\jbr",
        "C:\Program Files\Android\Android Studio\jbr",
        "D:\Program Files\Android\Android Studio\jbr"
    )
    foreach ($homeDir in ($candidates | Select-Object -Unique)) {
        $javaExe = Join-Path $homeDir "bin\java.exe"
        if (-not (Test-Path $javaExe)) { continue }
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        $verLine = (& $javaExe -version 2>&1 | Select-Object -First 1) -as [string]
        $ErrorActionPreference = $prevEap
        if ($verLine -match '"(\d+)') {
            $major = [int]$Matches[1]
            if ($major -ge 17) { return $homeDir }
        }
    }
    throw "Cannot locate JDK 17+. Set JAVA_HOME or install Android Studio JBR."
}

function Invoke-NativeBuild {
    $sdk = Resolve-AndroidSdk
    $ndkDir = Join-Path $sdk "ndk\25.2.9519653"
    if (-not (Test-Path $ndkDir)) {
        $ndkRoot = Join-Path $sdk "ndk"
        $fallback = Get-ChildItem $ndkRoot -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -First 1
        if (-not $fallback) { throw "No NDK found under $ndkRoot" }
        $ndkDir = $fallback.FullName
    }

    $cmakeDir = Join-Path $sdk "cmake\3.22.1\bin"
    $cmakeExe = Join-Path $cmakeDir "cmake.exe"
    $ninjaExe = Join-Path $cmakeDir "ninja.exe"
    if (-not (Test-Path $cmakeExe)) { $cmakeExe = (Get-Command cmake -ErrorAction Stop).Source }
    if (-not (Test-Path $ninjaExe)) { $ninjaExe = (Get-Command ninja -ErrorAction Stop).Source }

    $toolchain = Join-Path $ndkDir "build\cmake\android.toolchain.cmake"
    $srcDir = Join-Path $androidDir "app\src\main\cpp"
    $buildDir = Join-Path $repoRoot "intermediate\android\$Abi\$Config"

    Write-Host "=== Android Native Build ($Abi / $Config) ==="
    Write-Host "SDK:       $sdk"
    Write-Host "NDK:       $ndkDir"
    Write-Host "CMake:     $cmakeExe"
    Write-Host "Ninja:     $ninjaExe"
    Write-Host "BuildDir:  $buildDir"

    & $cmakeExe `
        -S $srcDir `
        -B $buildDir `
        -G Ninja `
        "-DCMAKE_MAKE_PROGRAM=$ninjaExe" `
        "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
        "-DANDROID_ABI=$Abi" `
        "-DANDROID_PLATFORM=android-24" `
        "-DANDROID_STL=c++_shared" `
        "-DCMAKE_BUILD_TYPE=$Config" `
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed ($LASTEXITCODE)" }

    & $cmakeExe --build $buildDir
    if ($LASTEXITCODE -ne 0) { throw "CMake build failed ($LASTEXITCODE)" }

    Write-Host "Native build succeeded: $buildDir"
}

function Invoke-ApkBuild {
    $sdk = Resolve-AndroidSdk
    $javaHome = Resolve-Java17Home
    $task = if ($Config -eq "Release") { "assembleRelease" } else { "assembleDebug" }

    Write-Host "=== Android Gradle APK Build ($task) ==="
    Write-Host "SDK:       $sdk"
    Write-Host "JAVA_HOME: $javaHome"

    $wrapperJar = Join-Path $androidDir "gradle\wrapper\gradle-wrapper.jar"
    $gradleCmd = $null
    if (Test-Path $wrapperJar) {
        $gradleCmd = Join-Path $androidDir "gradlew.bat"
    } else {
        $cachedGradle = Get-ChildItem "$env:USERPROFILE\.gradle\wrapper\dists\gradle-8.13-bin\*\gradle-8.13\bin\gradle.bat" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($cachedGradle) {
            $gradleCmd = $cachedGradle.FullName
            Write-Host "gradle-wrapper.jar absent; using cached Gradle 8.13: $gradleCmd"
        } else {
            throw "Neither android/gradle/wrapper/gradle-wrapper.jar nor cached Gradle 8.13 found. Run tools/setup_android_gradle_wrapper.ps1 first."
        }
    }

    $prevJavaHome = $env:JAVA_HOME
    $prevSdkRoot = $env:ANDROID_SDK_ROOT
    $env:JAVA_HOME = $javaHome
    $env:ANDROID_SDK_ROOT = $sdk
    Push-Location $androidDir
    try {
        & $gradleCmd $task --no-daemon
        if ($LASTEXITCODE -ne 0) { throw "Gradle $task failed ($LASTEXITCODE)" }
    }
    finally {
        Pop-Location
        $env:JAVA_HOME = $prevJavaHome
        $env:ANDROID_SDK_ROOT = $prevSdkRoot
    }
}

if ($Mode -eq "NativeOnly" -or $Mode -eq "All") {
    Invoke-NativeBuild
}
if ($Mode -eq "Apk" -or $Mode -eq "All") {
    Invoke-ApkBuild
}
