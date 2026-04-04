# 强制 Android Studio 使用 Gradle Wrapper（避免 IDE 选用 Gradle 8+ 导致 AGP 7.4 报 getDescription 等错误）
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$idea = Join-Path $root "android\.idea"
New-Item -ItemType Directory -Force -Path $idea | Out-Null
$xml = @'
<?xml version="1.0" encoding="UTF-8"?>
<project version="4">
  <component name="GradleSettings">
    <option name="linkedExternalProjectsSettings">
      <GradleProjectSettings>
        <option name="distributionType" value="WRAPPER" />
        <option name="externalProjectPath" value="$PROJECT_DIR$" />
      </GradleProjectSettings>
    </option>
  </component>
</project>
'@
$path = Join-Path $idea "gradle.xml"
Set-Content -Path $path -Value $xml -Encoding UTF8
Write-Host "Wrote $path (distributionType=WRAPPER). Re-open android project in Android Studio and Sync."
