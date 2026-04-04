# 缓解 Gradle 依赖缓存 / 守护进程损坏导致的诡异 API 错误（如 ComponentSelectionReason.getDescription）
$ErrorActionPreference = "Continue"
Write-Host "Stopping Gradle daemons..."
$android = Join-Path (Split-Path $PSScriptRoot -Parent) "android"
if (Test-Path (Join-Path $android "gradlew.bat")) {
    Push-Location $android
    & .\gradlew.bat --stop 2>$null
    Pop-Location
} else {
    Write-Host "gradlew.bat not found, skip --stop"
}
$projGradle = Join-Path $android ".gradle"
if (Test-Path $projGradle) {
    Write-Host "Removing $projGradle"
    Remove-Item -Recurse -Force $projGradle
}
Write-Host "Done. In Android Studio: File -> Invalidate Caches -> Invalidate and Restart (optional but recommended)."
