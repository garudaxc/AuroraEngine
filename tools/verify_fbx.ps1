param(
    [string]$Viewer = (Join-Path $PSScriptRoot '../build/fbxviewer/Release/FBXViewer.exe'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot 'out/fbx'),
    [string]$SwitchTest
)

$ErrorActionPreference = 'Stop'
$sourceExe = (Resolve-Path -LiteralPath $Viewer).Path
$runDirectory = New-Item -ItemType Directory -Force -Path (Join-Path $OutputDirectory ([guid]::NewGuid().ToString('N')))
$exeDirectory = New-Item -ItemType Directory -Path (Join-Path $runDirectory.FullName 'portable')
$exe = Join-Path $exeDirectory.FullName 'FBXViewer.exe'
Copy-Item -LiteralPath $sourceExe -Destination $exe
$assets = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../tests/assets/fbx')).Path
$cube = Join-Path $assets 'cube.fbx'
$transforms = Join-Path $assets 'transforms.fbx'
$unicodeName = ([string][char]0x6A21) + [char]0x578B
$unicodeCube = Join-Path $runDirectory.FullName "$unicodeName cube.fbx"
Copy-Item -LiteralPath $cube -Destination $unicodeCube

function Invoke-Viewer([string]$Name, [int]$ExpectedCode, [string[]]$Arguments, [string]$Executable = $exe) {
    $settings = @{
        FilePath = $Executable
        ArgumentList = ($Arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
        WindowStyle = 'Hidden'
        PassThru = $true
        WorkingDirectory = $runDirectory.FullName
        RedirectStandardOutput = Join-Path $runDirectory.FullName "$Name.stdout.txt"
        RedirectStandardError = Join-Path $runDirectory.FullName "$Name.stderr.txt"
    }
    $process = Start-Process @settings
    if (!$process.WaitForExit(20000)) {
        Stop-Process -InputObject $process -ErrorAction SilentlyContinue
        throw "$Name timed out."
    }
    if ($process.ExitCode -ne $ExpectedCode) {
        throw "$Name exited with $($process.ExitCode), expected $ExpectedCode. $(Get-Content -LiteralPath $settings.RedirectStandardError -Raw)"
    }
    if ($ExpectedCode -ne 0 -and !(Select-String -LiteralPath $settings.RedirectStandardError -SimpleMatch 'error:')) {
        throw "$Name failed without a diagnostic."
    }
}

function Assert-Inspection($Document, [int]$Instances, [int]$Triangles, [double[]]$Min, [double[]]$Max) {
    if ($Document.schema_version -ne 1 -or $Document.status -ne 'ready' -or $Document.mesh_count -ne 1 -or
        $Document.mesh_instance_count -ne $Instances -or $Document.triangle_count -ne $Triangles -or
        $Document.coordinate_system -ne 'right_handed_z_up' -or $Document.unit -ne 'meter') {
        throw "Unexpected inspection statistics: $($Document | ConvertTo-Json -Compress)"
    }
    for ($i = 0; $i -lt 3; ++$i) {
        if ([Math]::Abs($Document.bounds.min[$i] - $Min[$i]) -gt 0.00001 -or
            [Math]::Abs($Document.bounds.max[$i] - $Max[$i]) -gt 0.00001) {
            throw "Unexpected bounds: $($Document.bounds | ConvertTo-Json -Compress)"
        }
    }
}

function Get-ForegroundCount([string]$Path) {
    $bitmap = [Drawing.Bitmap]::new($Path)
    try {
        if ($bitmap.Width -ne 1280 -or $bitmap.Height -ne 720) {
            throw "Unexpected PNG dimensions: $($bitmap.Width)x$($bitmap.Height)"
        }
        $background = $bitmap.GetPixel(0, 0).ToArgb()
        $count = 0
        for ($y = 0; $y -lt $bitmap.Height; $y += 3) {
            for ($x = 0; $x -lt $bitmap.Width; $x += 3) {
                if ($bitmap.GetPixel($x, $y).ToArgb() -ne $background) { ++$count }
            }
        }
        return $count
    }
    finally {
        $bitmap.Dispose()
    }
}

$cubeJson = Join-Path $runDirectory.FullName "$unicodeName cube.json"
$transformsJson = Join-Path $runDirectory.FullName 'transforms.json'
$solidPng = Join-Path $runDirectory.FullName 'solid.png'
$wirePng = Join-Path $runDirectory.FullName (([string][char]0x7EBF) + ' wireframe.png')
$transformsPng = Join-Path $runDirectory.FullName 'transforms.png'
$invalidFbx = Join-Path $runDirectory.FullName 'invalid.fbx'
Set-Content -LiteralPath $invalidFbx -Value 'This is not an FBX scene.' -Encoding Ascii

Invoke-Viewer 'help' 0 @('--help')
Invoke-Viewer 'invalid-arguments' 2 @('--render', $cube, '--mode', 'wireframe')
Invoke-Viewer 'inspect-cube' 0 @('--inspect', $unicodeCube, '--output', $cubeJson)
Invoke-Viewer 'inspect-transforms' 0 @('--inspect', $transforms, '--output', $transformsJson)
Assert-Inspection (Get-Content -LiteralPath $cubeJson -Raw | ConvertFrom-Json) 1 12 @(-1, -1, -1) @(1, 1, 1)
$hierarchy = Get-Content -LiteralPath $transformsJson -Raw | ConvertFrom-Json
Assert-Inspection $hierarchy 2 8 @(-1, -3.5, 0) @(6, 0, 4)
$parent = $hierarchy.nodes | Where-Object name -eq 'Parent'
$child = $hierarchy.nodes | Where-Object name -eq 'ScaledChild'
$mirrored = $hierarchy.nodes | Where-Object name -eq 'MirroredInstance'
if (!$parent -or !$child -or !$mirrored -or $null -ne $parent.mesh_id -or $null -ne $parent.parent_id -or
    $child.parent_id -ne $parent.id -or $null -eq $child.mesh_id -or $child.mesh_id -ne $mirrored.mesh_id -or
    $null -ne $mirrored.parent_id -or $child.triangle_count -ne 4 -or $mirrored.triangle_count -ne 4) {
    throw 'Unexpected node hierarchy or mesh instances in transforms.fbx.'
}

Invoke-Viewer 'missing-input' 3 @('--inspect', (Join-Path $runDirectory.FullName 'missing.fbx'), '--output', $cubeJson)
Invoke-Viewer 'invalid-input' 3 @('--inspect', $invalidFbx, '--output', $cubeJson)
Invoke-Viewer 'input-overwrite' 5 @('--inspect', $unicodeCube, '--output', $unicodeCube)
Invoke-Viewer 'json-output-error' 5 @('--inspect', $cube, '--output', (Join-Path $runDirectory.FullName 'missing/report.json'))
if (Test-Path -LiteralPath (Join-Path $runDirectory.FullName 'GaEngine.log')) {
    throw 'Inspect unexpectedly initialized the engine.'
}
Invoke-Viewer 'render-solid' 0 @('--render', $unicodeCube, '--output', $solidPng)
Invoke-Viewer 'render-wireframe' 0 @('--render', $unicodeCube, '--output', $wirePng, '--mode', 'wireframe')
Invoke-Viewer 'render-transforms' 0 @('--render', $transforms, '--output', $transformsPng)
Invoke-Viewer 'png-output-error' 5 @('--render', $cube, '--output', (Join-Path $runDirectory.FullName 'missing/frame.png'))

if ($SwitchTest) {
    $switchExe = (Resolve-Path -LiteralPath $SwitchTest).Path
    Invoke-Viewer 'switch-model' 0 @($unicodeCube, $transforms, $invalidFbx) $switchExe
    Get-Content -LiteralPath (Join-Path $runDirectory.FullName 'switch-model.stdout.txt')
}

Add-Type -AssemblyName System.Drawing
$solid = Get-ForegroundCount $solidPng
$wire = Get-ForegroundCount $wirePng
$transformed = Get-ForegroundCount $transformsPng
if ($solid -lt 100 -or $wire -lt 10 -or $wire -ge $solid -or $transformed -lt 100) {
    throw "Unexpected PNG foreground counts: solid=$solid wireframe=$wire transforms=$transformed."
}
Write-Output "FBX smoke passed. PNG samples: solid=$solid wireframe=$wire transforms=$transformed."
Write-Output "Artifacts: $($runDirectory.FullName)"
