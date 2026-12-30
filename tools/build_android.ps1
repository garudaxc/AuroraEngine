<#
.SYNOPSIS
    Build and verify GaEngine Android native libraries and/or Debug APK from CLI.
#>
param(
    [ValidateSet("NativeOnly", "Apk", "All")]
    [string]$Mode = "NativeOnly",

    [ValidateSet("arm64-v8a", "armeabi-v7a", "x86_64")]
    [string]$Abi = "arm64-v8a",

    [ValidateSet("Debug", "Profile", "Release")]
    [string]$Config = "Debug",

    [ValidateSet("FBXViewer", "CharacterSample")]
    [string]$Sample = "FBXViewer",

    [switch]$MobileShaderDebug
)

$ErrorActionPreference = "Stop"
if ($MobileShaderDebug -and ($Sample -ne "CharacterSample" -or $Mode -eq "NativeOnly")) {
    throw "-MobileShaderDebug requires a CharacterSample APK build."
}
if ($Config -eq "Profile" -and $Mode -ne "Apk") {
    throw "Profile is an APK-only configuration. Use -Mode Apk -Config Profile."
}
$repoRoot = (Get-Item -LiteralPath (Join-Path $PSScriptRoot "..")).FullName
$androidDir = Join-Path $repoRoot "android"
$localProps = Join-Path $androidDir "local.properties"

function Get-LocalProperty([string]$Key) {
    if (-not (Test-Path $localProps)) { return $null }
    $escapedKey = [regex]::Escape($Key)
    $line = Get-Content $localProps | Where-Object { $_ -match "^\s*$escapedKey\s*=" } | Select-Object -First 1
    if (-not $line) { return $null }
    $raw = ($line -replace "^\s*$escapedKey\s*=\s*", "").Trim()
    return $raw.Replace('\:', ':').Replace('\\', '\')
}

function Resolve-AndroidSdk {
    $fromProps = Get-LocalProperty "sdk.dir"
    if ($fromProps -and (Test-Path $fromProps)) { return $fromProps }

    $candidates = @($env:ANDROID_SDK_ROOT, $env:ANDROID_HOME, "D:\develop\AndroidSdk", "D:\AndroidSDK")
    $unitySdks = Get-ChildItem "D:\Program Files\Unity *\Editor\Data\PlaybackEngines\AndroidPlayer\SDK" -Directory -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -ExpandProperty FullName
    if ($unitySdks) { $candidates += $unitySdks }

    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path $candidate)) { return $candidate }
    }
    throw "Cannot locate Android SDK. Set sdk.dir in android/local.properties or ANDROID_SDK_ROOT."
}

function Resolve-Java17Home {
    $candidates = @()
    $fromProps = Get-LocalProperty "java.home"
    if ($fromProps) { $candidates += $fromProps }
    if ($env:JAVA_HOME) { $candidates += $env:JAVA_HOME }

    $riderJbrs = Get-ChildItem "C:\Program Files\JetBrains\JetBrains Rider*\jbr" -Directory -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -ExpandProperty FullName
    if ($riderJbrs) { $candidates += $riderJbrs }

    $candidates += @(
        "D:\Program Files\Android Studio\jbr",
        "C:\Program Files\Android\Android Studio\jbr",
        "D:\Program Files\Android\Android Studio\jbr",
        "D:\Program Files\Android\Android Studio\jre"
    )

    $preferred = $null
    $fallback = $null
    foreach ($homeDir in ($candidates | Select-Object -Unique)) {
        if (-not $homeDir) { continue }
        $javaExe = Join-Path $homeDir "bin\java.exe"
        $jlinkExe = Join-Path $homeDir "bin\jlink.exe"
        if (-not (Test-Path $javaExe) -or -not (Test-Path $jlinkExe)) { continue }
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        $verLine = (& $javaExe -version 2>&1 | Select-Object -First 1) -as [string]
        $ErrorActionPreference = $prevEap
        if ($verLine -match '"(\d+)') {
            $major = [int]$Matches[1]
            if ($major -ge 17 -and $major -le 21) {
                $preferred = $homeDir
                break
            }
            if ($major -ge 17 -and -not $fallback) {
                $fallback = $homeDir
            }
        }
    }
    if ($preferred) { return $preferred }
    if ($fallback) { return $fallback }
    throw "Cannot locate JDK 17+. Set JAVA_HOME or install Android Studio JBR."
}

function Invoke-NativeBuild {
    $sdk = Resolve-AndroidSdk
    $ndkDir = Get-LocalProperty "ndk.dir"
    if (-not $ndkDir -or -not (Test-Path $ndkDir)) {
        $ndkDir = Join-Path $sdk "ndk\25.2.9519653"
    }
    if (-not (Test-Path $ndkDir)) {
        $ndkRoot = Join-Path $sdk "ndk"
        $fallback = Get-ChildItem $ndkRoot -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -First 1
        if (-not $fallback) { throw "No NDK found under $ndkRoot or ndk.dir" }
        $ndkDir = $fallback.FullName
    }

    $localCmakeDir = Get-LocalProperty "cmake.dir"
    $cmakeExe = $null
    $ninjaExe = $null
    if ($localCmakeDir -and (Test-Path $localCmakeDir)) {
        $c1 = Join-Path $localCmakeDir "bin\cmake.exe"
        $n1 = Join-Path $localCmakeDir "bin\ninja.exe"
        if (Test-Path $c1) { $cmakeExe = $c1 }
        if (Test-Path $n1) { $ninjaExe = $n1 }
    }
    if (-not $cmakeExe) {
        $sdkCmake = Join-Path $sdk "cmake\3.22.1\bin\cmake.exe"
        if (Test-Path $sdkCmake) { $cmakeExe = $sdkCmake }
        else { $cmakeExe = (Get-Command cmake -ErrorAction Stop).Source }
    }
    if (-not $ninjaExe) {
        $sdkNinja = Join-Path $sdk "cmake\3.22.1\bin\ninja.exe"
        if (Test-Path $sdkNinja) { $ninjaExe = $sdkNinja }
        else { $ninjaExe = (Get-Command ninja -ErrorAction Stop).Source }
    }

    $toolchain = Join-Path $ndkDir "build\cmake\android.toolchain.cmake"
    $srcDir = Join-Path $androidDir "app\src\main\cpp"
    $buildDir = Join-Path $repoRoot "intermediate\android\$Abi\$Config"

    if ($Sample -eq "CharacterSample") {
        $buildDir = Join-Path $repoRoot "intermediate\android\CharacterSample\$Abi\$Config"
    }
    Write-Host "=== Android Native Build ($Sample / $Abi / $Config) ==="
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
        "-DGA_ANDROID_SAMPLE=$Sample" `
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
    $task = switch ($Config) {
        "Release" { "assembleRelease" }
        "Profile" { "assembleProfile" }
        "Debug"   { "assembleDebug" }
    }

    Write-Host "=== Android Gradle APK Build ($Sample / $task / $Abi) ==="
    Write-Host "SDK:       $sdk"
    Write-Host "JAVA_HOME: $javaHome"

    $wrapperJar = Join-Path $androidDir "gradle\wrapper\gradle-wrapper.jar"
    $gradleCmd = $null
    if (Test-Path $wrapperJar) {
        $gradleCmd = Join-Path $androidDir "gradlew.bat"
    } else {
        $gradleHomes = @()
        if ($env:GRADLE_USER_HOME) { $gradleHomes += $env:GRADLE_USER_HOME }
        $gradleHomes += (Join-Path $env:USERPROFILE ".gradle")

        $cachedGradles = @()
        foreach ($gh in ($gradleHomes | Select-Object -Unique)) {
            $distsDir = Join-Path $gh "wrapper\dists"
            if (-not (Test-Path $distsDir)) { continue }
            $found = Get-ChildItem (Join-Path $distsDir "gradle-8.*-bin\*\gradle-8.*\bin\gradle.bat") -ErrorAction SilentlyContinue
            if ($found) { $cachedGradles += $found }
        }
        # Prefer the pinned distribution. Lexical path sorting ranks 8.2.1 above 8.13.
        $wrapperProps = Join-Path $androidDir "gradle\wrapper\gradle-wrapper.properties"
        $pinned = ""
        if (Test-Path -LiteralPath $wrapperProps) {
            $url = Get-Content -LiteralPath $wrapperProps | Where-Object { $_ -match '^distributionUrl=' } | Select-Object -First 1
            if ($url -match 'gradle-([\d.]+)-(bin|all)\.zip') { $pinned = "gradle-$($Matches[1])" }
        }
        $selectedGradle = $cachedGradles | Sort-Object -Property @(
            @{ Expression = { $_.Directory.Parent.Name -eq $pinned }; Descending = $true }
            @{ Expression = { [version]($_.Directory.Parent.Name -replace '^gradle-', '') }; Descending = $true }
        ) | Select-Object -First 1
        if ($selectedGradle) {
            $gradleCmd = $selectedGradle.FullName
            Write-Host "gradle-wrapper.jar absent; using cached Gradle: $gradleCmd"
        } else {
            throw "Neither android/gradle/wrapper/gradle-wrapper.jar nor cached Gradle 8.x found. Run tools/setup_android_gradle_wrapper.ps1 first."
        }
    }

    $prevJavaHome = $env:JAVA_HOME
    $prevSdkRoot = $env:ANDROID_SDK_ROOT
    $prevAndroidHome = $env:ANDROID_HOME
    $env:JAVA_HOME = $javaHome
    $env:ANDROID_SDK_ROOT = $sdk
    $env:ANDROID_HOME = $sdk
    Push-Location $androidDir
    try {
        $shaderDebug = $MobileShaderDebug.IsPresent.ToString().ToLowerInvariant()
        & $gradleCmd $task "-PgaAbi=$Abi" "-PgaSample=$Sample" "-PgaMobileShaderDebug=$shaderDebug" --no-daemon
        if ($LASTEXITCODE -ne 0) { throw "Gradle $task failed ($LASTEXITCODE)" }
    }
    finally {
        Pop-Location
        $env:JAVA_HOME = $prevJavaHome
        $env:ANDROID_SDK_ROOT = $prevSdkRoot
        $env:ANDROID_HOME = $prevAndroidHome
    }
}

if ($Mode -eq "NativeOnly" -or $Mode -eq "All") {
    Invoke-NativeBuild
}
if ($Mode -eq "Apk" -or $Mode -eq "All") {
    Invoke-ApkBuild
}
