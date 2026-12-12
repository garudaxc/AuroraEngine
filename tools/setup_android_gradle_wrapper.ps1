# Run once if `android/gradle/wrapper/gradle-wrapper.jar` is missing (requires network).
$ErrorActionPreference = "Stop"
$jar = Join-Path $PSScriptRoot "..\android\gradle\wrapper\gradle-wrapper.jar"
$dir = Split-Path $jar
New-Item -ItemType Directory -Force -Path $dir | Out-Null
$url = "https://github.com/gradle/gradle/raw/v8.13.0/gradle/wrapper/gradle-wrapper.jar"
Invoke-WebRequest -Uri $url -OutFile $jar -UseBasicParsing
Write-Host "Saved $jar ($((Get-Item $jar).Length) bytes)"
