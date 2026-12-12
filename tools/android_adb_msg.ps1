[CmdletBinding(DefaultParameterSetName = 'Command')]
param(
    [Parameter(Mandatory, ParameterSetName = 'Command', Position = 0)]
    [string]$Command,

    [Parameter(ParameterSetName = 'Command')]
    [string]$Payload,

    [Parameter(ParameterSetName = 'Command')]
    [hashtable]$Parameters,

    [Parameter(Mandatory, ParameterSetName = 'Console')]
    [string]$Console,

    [string]$Serial,
    [string]$Package = 'com.gaengine.app',
    [string]$Action = 'com.gaengine.app.ADB_MESSAGE',

    [ValidateRange(100, 8000)]
    [int]$TimeoutMs = 5000,

    [switch]$Raw
)

$ErrorActionPreference = 'Stop'

function Resolve-AdbExecutable {
    $cmd = Get-Command adb -ErrorAction SilentlyContinue
    if ($cmd) {
        return $cmd.Source
    }

    $repoRoot = Split-Path -Parent $PSScriptRoot
    $localProps = Join-Path $repoRoot 'android\local.properties'
    if (Test-Path -LiteralPath $localProps) {
        $line = Get-Content -LiteralPath $localProps | Where-Object { $_ -match '^\s*sdk\.dir\s*=' } | Select-Object -First 1
        if ($line) {
            $raw = ($line -replace '^\s*sdk\.dir\s*=\s*', '').Trim()
            $sdkPath = $raw.Replace('\:', ':').Replace('\\', '\')
            $candidate = Join-Path $sdkPath 'platform-tools\adb.exe'
            if (Test-Path -LiteralPath $candidate) {
                return $candidate
            }
        }
    }

    foreach ($root in @($env:ANDROID_SDK_ROOT, $env:ANDROID_HOME, 'D:\develop\AndroidSdk')) {
        if ($root) {
            $candidate = Join-Path $root 'platform-tools\adb.exe'
            if (Test-Path -LiteralPath $candidate) {
                return $candidate
            }
        }
    }

    throw 'Cannot locate adb.exe. Add Android SDK platform-tools to PATH or configure android/local.properties.'
}

$adb = Resolve-AdbExecutable

$adbArgs = @()
if ($Serial) {
    $adbArgs += @('-s', $Serial)
}
$adbArgs += @('shell', 'am', 'broadcast', '-p', $Package, '-a', $Action, '--ei', 'timeout_ms', "$TimeoutMs")

$utf8 = [System.Text.UTF8Encoding]::new($false)
if ($PSCmdlet.ParameterSetName -eq 'Console') {
    $b64 = [Convert]::ToBase64String($utf8.GetBytes($Console))
    $adbArgs += @('--es', 'cmd', 'console', '--es', 'payload_b64', $b64)
} else {
    $adbArgs += @('--es', 'cmd', $Command)
    if ($Parameters -and $Parameters.Count -gt 0) {
        $jsonPayload = $Parameters | ConvertTo-Json -Depth 8 -Compress
        $b64 = [Convert]::ToBase64String($utf8.GetBytes($jsonPayload))
        $adbArgs += @('--es', 'payload_b64', $b64)
    } elseif ($Payload) {
        $b64 = [Convert]::ToBase64String($utf8.GetBytes($Payload))
        $adbArgs += @('--es', 'payload_b64', $b64)
    }
}

$prevEap = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
$rawOutput = & $adb @adbArgs 2>&1
$exitCode = $LASTEXITCODE
$ErrorActionPreference = $prevEap

$lines = @($rawOutput | ForEach-Object { "$_" })
if ($exitCode -ne 0) {
    throw "adb exited with code $exitCode.`n$($lines -join "`n")"
}

if ($Raw) {
    $lines | ForEach-Object { Write-Output $_ }
    return
}

$broadcastResult = $null
$responseJson = $null
foreach ($line in $lines) {
    if ($line -match 'Broadcast completed: result=(-?\d+)(?:, data="(.*)")?$') {
        $broadcastResult = [int]$Matches[1]
        if ($Matches.Count -ge 3 -and $null -ne $Matches[2]) {
            $responseJson = $Matches[2]
        }
        break
    }
}

if ([string]::IsNullOrWhiteSpace($responseJson)) {
    throw "No response data from '$Package'. Ensure MainActivity is running (e.g. adb shell am start -n $Package/.MainActivity). Raw output:`n$($lines -join "`n")"
}

$parsed = $responseJson | ConvertFrom-Json
$parsed | ConvertTo-Json -Depth 10 -Compress
if ($parsed.ok -ne $true -or ($null -ne $broadcastResult -and $broadcastResult -ne 0)) {
    exit 1
}
