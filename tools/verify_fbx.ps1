param(
    [string]$Viewer = (Join-Path $PSScriptRoot '../Binaries/FBXViewer/Release/FBXViewer.exe'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot 'out/fbx'),
    [string]$SwitchTest,
    [string]$ShaderPack,
    [string]$ShaderPackTool,
    [string]$VulkanShaderPack,
    [string]$VulkanShaderPackTool,
    [switch]$Vulkan
)

$ErrorActionPreference = 'Stop'
$sourceExe = (Resolve-Path -LiteralPath $Viewer).Path
$runDirectory = New-Item -ItemType Directory -Force -Path (Join-Path $OutputDirectory ([guid]::NewGuid().ToString('N')))
$exeDirectory = New-Item -ItemType Directory -Path (Join-Path $runDirectory.FullName 'portable')
$exe = Join-Path $exeDirectory.FullName 'FBXViewer.exe'
Copy-Item -LiteralPath $sourceExe -Destination $exe
$shaderRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../dev/data/shader/dx11')).Path
if ($Vulkan) {
    $spirv = Join-Path (Split-Path -Parent $sourceExe) 'fbxviewer.vulkan'
    Copy-Item -LiteralPath $spirv -Destination $exeDirectory.FullName -Recurse
    if (!$VulkanShaderPack) {
        $adjacentVkPack = Join-Path (Split-Path -Parent $sourceExe) 'fbxviewer.vulkan.shaderpack'
        if (Test-Path -LiteralPath $adjacentVkPack) { $VulkanShaderPack = $adjacentVkPack }
    }
    if ($VulkanShaderPack) {
        Copy-Item -LiteralPath (Resolve-Path -LiteralPath $VulkanShaderPack).Path `
            -Destination (Join-Path $exeDirectory.FullName 'fbxviewer.vulkan.shaderpack')
    }
    if (!$VulkanShaderPackTool -and $SwitchTest) {
        $adjacentVkTool = Join-Path (Split-Path -Parent (Resolve-Path -LiteralPath $SwitchTest).Path) 'ShaderPackVulkan.exe'
        if (Test-Path -LiteralPath $adjacentVkTool) { $VulkanShaderPackTool = $adjacentVkTool }
    }
}
$activeShaderRoot = if ($Vulkan) { Join-Path $exeDirectory.FullName 'fbxviewer.vulkan' } else { $shaderRoot }
$activePack = if ($Vulkan) { $VulkanShaderPack } else { $ShaderPack }
$portablePack = Join-Path $exeDirectory.FullName 'fbxviewer.shaderpack'
if ($ShaderPack) {
    Copy-Item -LiteralPath (Resolve-Path -LiteralPath $ShaderPack).Path -Destination $portablePack
}
$assets = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../tests/assets/fbx')).Path
$cube = Join-Path $assets 'cube.fbx'
$transforms = Join-Path $assets 'transforms.fbx'
$vertexAttributes = Join-Path $assets 'vertex-attributes.fbx'
$unicodeName = ([string][char]0x6A21) + [char]0x578B
$unicodeCube = Join-Path $runDirectory.FullName "$unicodeName cube.fbx"
Copy-Item -LiteralPath $cube -Destination $unicodeCube

function Invoke-Viewer([string]$Name, [int]$ExpectedCode, [string[]]$Arguments, [string]$Executable = $exe,
    [switch]$UseDefaultSky, [switch]$UseDefaultRenderer) {
    # Foreground and material comparisons use the flat background as a pixel mask.
    if (!$UseDefaultSky -and $Arguments[0] -eq '--render' -and $Arguments -notcontains '--sky') {
        $Arguments += @('--sky', 'off')
    }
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
    [void]$process.Handle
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
            [Math]::Abs($Document.bounds.max[$i] - $Max[$i]) -gt 0.00001 -or
            [Math]::Abs($Document.bounds_size[$i] - ($Max[$i] - $Min[$i])) -gt 0.00001) {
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

function New-TestTexture([string]$Path, [Drawing.Imaging.ImageFormat]$Format, [switch]$Pattern) {
    $bitmap = [Drawing.Bitmap]::new(16, 16)
    try {
        for ($y = 0; $y -lt 16; ++$y) {
            for ($x = 0; $x -lt 16; ++$x) {
                $color = [Drawing.Color]::Magenta
                if ($Pattern) {
                    $color = if ($x -lt 12) { [Drawing.Color]::Red } else { [Drawing.Color]::Lime }
                }
                $bitmap.SetPixel($x, $y, $color)
            }
        }
        $bitmap.Save($Path, $Format)
    }
    finally {
        $bitmap.Dispose()
    }
}

function Convert-TestTga([string]$Source, [string]$Path, [switch]$Rle, [switch]$Grayscale) {
    $bitmap = [Drawing.Bitmap]::new($Source)
    $writer = [IO.BinaryWriter]::new([IO.File]::Create($Path))
    try {
        $header = [byte[]]::new(18)
        $header[2] = if ($Grayscale) { 3 } else { 2 }
        if ($Rle) { $header[2] += 8 }
        $header[12] = $bitmap.Width
        $header[14] = $bitmap.Height
        $header[16] = if ($Grayscale) { 8 } elseif ($Rle) { 32 } else { 24 }
        $header[17] = if ($Grayscale -and $Rle) { 32 } elseif ($Rle) { 40 } else { 16 }
        $writer.Write($header)
        for ($row = 0; $row -lt $bitmap.Height; ++$row) {
            if ($Rle) {
                $writer.Write([byte](128 + $bitmap.Width - 1))
                $p = $bitmap.GetPixel(0, $row)
                if ($Grayscale) { $writer.Write([byte]$p.R) }
                else { $writer.Write([byte[]]@($p.B, $p.G, $p.R, $p.A)) }
            }
            else {
                # Right-to-left rows and bottom origin exercise both axes.
                for ($x = $bitmap.Width - 1; $x -ge 0; --$x) {
                    $p = $bitmap.GetPixel($x, $bitmap.Height - 1 - $row)
                    if ($Grayscale) { $writer.Write([byte]$p.R) }
                    else { $writer.Write([byte[]]@($p.B, $p.G, $p.R)) }
                }
            }
        }
    }
    finally {
        $writer.Dispose()
        $bitmap.Dispose()
    }
}

function Get-Sha256([string]$Path) {
    return (Get-FileHash -LiteralPath $Path).Hash
}

function Get-PreviewColors([string]$Path) {
    $bitmap = [Drawing.Bitmap]::new($Path)
    try {
        $counts = @{ Red = 0; Green = 0; Blue = 0; Magenta = 0; Warm = 0; Overlay = 0 }
        $background = $bitmap.GetPixel(0, 0).ToArgb()
        for ($y = 0; $y -lt $bitmap.Height; $y += 4) {
            for ($x = 0; $x -lt $bitmap.Width; $x += 4) {
                $p = $bitmap.GetPixel($x, $y)
                if ($p.ToArgb() -eq $background) { continue }
                if ($p.R -ge 80 -and $p.R -le 96 -and $p.G -ge 222 -and $p.B -ge 248) { ++$counts.Overlay }
                if ($p.R -gt ($p.G + 25) -and $p.B -gt ($p.G + 25)) { ++$counts.Magenta }
                elseif ($p.R -gt ($p.G + 25) -and $p.R -gt ($p.B + 25)) { ++$counts.Red }
                elseif ($p.G -gt ($p.R + 25) -and $p.G -gt ($p.B + 25)) { ++$counts.Green }
                elseif ($p.B -gt ($p.R + 25) -and $p.B -gt ($p.G + 25)) { ++$counts.Blue }
                elseif ($p.R -gt $p.G -and $p.G -gt $p.B -and $p.B -gt 100) { ++$counts.Warm }
            }
        }
        return $counts
    }
    finally {
        $bitmap.Dispose()
    }
}

function Assert-UnlitBackendMatch([string]$Dx11Path, [string]$VulkanPath) {
    $dx11 = [Drawing.Bitmap]::new($Dx11Path)
    $vk = [Drawing.Bitmap]::new($VulkanPath)
    try {
        if ($dx11.Width -ne 1280 -or $dx11.Height -ne 720 -or
            $vk.Width -ne $dx11.Width -or $vk.Height -ne $dx11.Height) {
            throw 'Unlit backend captures have unexpected dimensions.'
        }
        $background = $dx11.GetPixel(0, 0).ToArgb()
        if ($vk.GetPixel(0, 0).ToArgb() -ne $background) {
            throw 'Unlit backend captures disagree on the background color.'
        }
        $foreground = 0
        $differing = 0
        for ($y = 0; $y -lt $dx11.Height; $y += 4) {
            for ($x = 0; $x -lt $dx11.Width; $x += 4) {
                $a = $dx11.GetPixel($x, $y)
                $b = $vk.GetPixel($x, $y)
                if ($a.ToArgb() -eq $background -and $b.ToArgb() -eq $background) { continue }
                ++$foreground
                $difference = [Math]::Abs($a.R - $b.R) + [Math]::Abs($a.G - $b.G) + [Math]::Abs($a.B - $b.B)
                if ($difference -gt 12) { ++$differing }
            }
        }
        $colors = Get-PreviewColors $VulkanPath
        # Allow differences at the model silhouette and filtered color boundaries.
        if ($foreground -lt 100 -or $colors.Red -lt 30 -or $colors.Green -lt 30 -or
            $differing -gt $foreground * 0.06) {
            throw "Unlit backend captures disagree: $differing of $foreground foreground samples differ."
        }
    }
    finally {
        $dx11.Dispose()
        $vk.Dispose()
    }
}

function Assert-BackendVisualMatch([string]$Dx11Path, [string]$VulkanPath, [string]$Label, [int]$ChannelTolerance = 18) {
    $dx11 = [Drawing.Bitmap]::new($Dx11Path)
    $vk = [Drawing.Bitmap]::new($VulkanPath)
    try {
        if ($dx11.Width -ne 1280 -or $dx11.Height -ne 720 -or
            $vk.Width -ne $dx11.Width -or $vk.Height -ne $dx11.Height) {
            throw "$Label backend captures have unexpected dimensions."
        }
        $bgA = $dx11.GetPixel(0, 0)
        $bgB = $vk.GetPixel(0, 0)
        if ([Math]::Abs($bgA.R - $bgB.R) + [Math]::Abs($bgA.G - $bgB.G) + [Math]::Abs($bgA.B - $bgB.B) -gt 6) {
            throw "$Label backend captures disagree on the background color."
        }
        $foreground = 0
        $differing = 0
        for ($y = 0; $y -lt $dx11.Height; $y += 4) {
            for ($x = 0; $x -lt $dx11.Width; $x += 4) {
                $a = $dx11.GetPixel($x, $y)
                $b = $vk.GetPixel($x, $y)
                $isBgA = ($a.ToArgb() -eq $bgA.ToArgb())
                $isBgB = ($b.ToArgb() -eq $bgB.ToArgb())
                if ($isBgA -and $isBgB) { continue }
                ++$foreground
                $difference = [Math]::Abs($a.R - $b.R) + [Math]::Abs($a.G - $b.G) + [Math]::Abs($a.B - $b.B)
                if ($difference -gt $ChannelTolerance) { ++$differing }
            }
        }
        if ($foreground -lt 50 -or $differing -gt $foreground * 0.08) {
            throw "$Label backend captures disagree: $differing of $foreground foreground samples differ."
        }
        Write-Output "Vulkan vs DX11 $Label match passed ($differing/$foreground differing samples)."
    }
    finally {
        $dx11.Dispose()
        $vk.Dispose()
    }
}

function Write-TestFbx([string]$Name, [string]$Content) {
    $path = Join-Path $materialDirectory "$Name.fbx"
    [IO.File]::WriteAllText($path, $Content)
    return $path
}

function Read-TestInspection([string]$Name, [string]$InputPath) {
    $path = Join-Path $runDirectory.FullName "$Name.json"
    Invoke-Viewer $Name 0 @('--inspect', $InputPath, '--output', $path)
    return Get-Content -LiteralPath $path -Raw -Encoding UTF8 | ConvertFrom-Json
}

function New-PbrMap([string]$Path, [Drawing.Color]$First, [Drawing.Color]$Second, [int]$Split) {
    $bitmap = [Drawing.Bitmap]::new(16, 16)
    try {
        for ($y = 0; $y -lt 16; ++$y) {
            for ($x = 0; $x -lt 16; ++$x) {
                $bitmap.SetPixel($x, $y, $(if ($x -lt $Split) { $First } else { $Second }))
            }
        }
        $bitmap.Save($Path, [Drawing.Imaging.ImageFormat]::Png)
    }
    finally { $bitmap.Dispose() }
}

function Get-PbrImageDifference([string]$First, [string]$Second) {
    $a = [Drawing.Bitmap]::new($First)
    $b = [Drawing.Bitmap]::new($Second)
    try {
        $max = 0
        $sum = 0L
        for ($y = 0; $y -lt $a.Height; $y += 3) {
            for ($x = 0; $x -lt $a.Width; $x += 3) {
                $p = $a.GetPixel($x, $y)
                $q = $b.GetPixel($x, $y)
                $max = [Math]::Max($max, [Math]::Max([Math]::Abs($p.R - $q.R),
                    [Math]::Max([Math]::Abs($p.G - $q.G), [Math]::Abs($p.B - $q.B))))
                $sum += ($p.R - $q.R) + ($p.G - $q.G) + ($p.B - $q.B)
            }
        }
        return @{ Max = $max; Sum = $sum }
    }
    finally { $a.Dispose(); $b.Dispose() }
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
Invoke-Viewer 'cvar-unknown' 2 @('--cvar', 'fbxviewer.Unknown=18')
Invoke-Viewer 'cvar-nonfinite' 2 @('--cvar', 'fbxviewer.FontRasterizerMultiply=nan')
Invoke-Viewer 'cvar-out-of-range' 2 @('--cvar', 'fbxviewer.FontSize=40')
Invoke-Viewer 'cvar-render-mode' 2 @('--render', $cube, '--cvar', 'fbxviewer.FontSize=16')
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

Add-Type -AssemblyName System.Drawing
$materialDirectory = (New-Item -ItemType Directory -Path (Join-Path $runDirectory.FullName "$unicodeName materials")).FullName
$maps = (New-Item -ItemType Directory -Path (Join-Path $materialDirectory 'maps')).FullName
$materialTemplate = Get-Content -LiteralPath (Join-Path $assets 'material-uv.fbx') -Raw
$textureName = "$unicodeName paint.png"
$materialFbx = Write-TestFbx 'material' ($materialTemplate.Replace('paint.png', $textureName))
$preferred = Join-Path $maps $textureName
$sibling = Join-Path $materialDirectory $textureName
New-TestTexture $preferred ([Drawing.Imaging.ImageFormat]::Png) -Pattern
New-TestTexture $sibling ([Drawing.Imaging.ImageFormat]::Png)
$materials = Read-TestInspection 'inspect-material' $materialFbx
Assert-Inspection $materials 1 4 @(-2, -1, 0) @(2, 1, 0)
$node = $materials.nodes[0]
$texture = $materials.materials[0].base_color_texture
$ranges = $materials.draw_ranges
if ($materials.vertex_count -ne 6 -or ($node.material_slots -join ',') -ne '0,1' -or
    ($node.uv_sets.name -join ',') -ne 'Lightmap,Diffuse' -or ($node.uv_sets.valid_corner_count -join ',') -ne '12,12' -or
    $node.uv_sets[0].bounds.min[0] -ge 0 -or $node.uv_sets[0].bounds.max[1] -le 1 -or
    ($ranges.material_slot -join ',') -ne '0,1' -or ($ranges.triangle_count -join ',') -ne '2,2' -or
    $ranges[0].material_uv_set -ne 0 -or !$ranges[0].uses_base_color_texture -or $ranges[1].uses_base_color_texture -or
    $texture.status -ne 'ready' -or $texture.uv_set -ne 'Diffuse' -or $texture.original -ne "maps/$textureName" -or
    $texture.resolved_path -ne $preferred -or $texture.attempted_paths.Count -ne 1) {
    throw 'Unexpected face materials, UV sets or preferred Unicode texture path.'
}
$siblingFbx = Write-TestFbx 'sibling' ($materialTemplate.Replace('maps/paint.png', "absent/$textureName"))
$fallback = (Read-TestInspection 'inspect-sibling' $siblingFbx).materials[0].base_color_texture
if ($fallback.status -ne 'ready' -or $fallback.resolved_path -ne $sibling -or $fallback.attempted_paths.Count -ne 2) {
    throw 'Missing relative texture did not fall back to the model directory.'
}

$texturesDirectory = (New-Item -ItemType Directory -Path (Join-Path $materialDirectory 'textures')).FullName
$materialsDirectory = (New-Item -ItemType Directory -Path (Join-Path $materialDirectory 'materials')).FullName
$subdirName = "subdir $textureName"
$preferredSubdir = Join-Path $texturesDirectory $subdirName
$lastSubdir = Join-Path $materialsDirectory $subdirName
New-TestTexture $preferredSubdir ([Drawing.Imaging.ImageFormat]::Png) -Pattern
New-TestTexture $lastSubdir ([Drawing.Imaging.ImageFormat]::Png)
$subdirFbx = Write-TestFbx 'subdir' ($materialTemplate.Replace('maps/paint.png', "absent/$subdirName"))
$subdirTexture = (Read-TestInspection 'inspect-textures-subdir' $subdirFbx).materials[0].base_color_texture
if ($subdirTexture.status -ne 'ready' -or $subdirTexture.resolved_path -ne $preferredSubdir -or
    $subdirTexture.attempted_paths.Count -ne 3) {
    throw 'The textures directory did not take priority over the materials directory.'
}
Remove-Item -LiteralPath $preferredSubdir
$subdirTexture = (Read-TestInspection 'inspect-materials-subdir' $subdirFbx).materials[0].base_color_texture
if ($subdirTexture.status -ne 'ready' -or $subdirTexture.resolved_path -ne $lastSubdir -or
    $subdirTexture.attempted_paths.Count -ne 4 -or $subdirTexture.attempted_paths[2] -ne $preferredSubdir) {
    throw 'A texture in the materials directory was not found after the other candidates.'
}
$badName = 'broken.png'
$bad = Join-Path $maps $badName
[IO.File]::WriteAllBytes($bad, [byte[]]@(137, 80, 78, 71, 13, 10, 26, 10))
New-TestTexture (Join-Path $materialDirectory $badName) ([Drawing.Imaging.ImageFormat]::Png)
$corruptFbx = Write-TestFbx 'corrupt' ($materialTemplate.Replace('paint.png', $badName))
$corrupt = Read-TestInspection 'inspect-corrupt' $corruptFbx
$badTexture = $corrupt.materials[0].base_color_texture
if ($badTexture.status -ne 'decode_failed' -or $badTexture.resolved_path -ne $bad -or
    $badTexture.attempted_paths.Count -ne 1 -or $corrupt.draw_ranges[0].uses_base_color_texture) {
    throw 'Corrupt preferred texture should report its failure and use the material color.'
}

$jpegName = 'paint.jpg'
New-TestTexture (Join-Path $maps $jpegName) ([Drawing.Imaging.ImageFormat]::Jpeg)
$jpegFbx = Write-TestFbx 'jpeg' ($materialTemplate.Replace('paint.png', $jpegName))
$jpegInspection = Read-TestInspection 'inspect-jpeg' $jpegFbx
if ($jpegInspection.materials[0].base_color_texture.status -ne 'ready' -or !$jpegInspection.draw_ranges[0].uses_base_color_texture) {
    throw 'JPEG texture was not usable.'
}
$absoluteName = 'outside.png'
$absolute = Join-Path $runDirectory.FullName $absoluteName
New-TestTexture $absolute ([Drawing.Imaging.ImageFormat]::Png)
$absoluteFbx = Write-TestFbx 'absolute' ($materialTemplate.Replace('maps/paint.png', $absolute.Replace('\', '/')))
$absoluteInspection = Read-TestInspection 'inspect-absolute' $absoluteFbx
$absoluteTexture = $absoluteInspection.materials[0].base_color_texture
$absoluteCandidates = @($materialDirectory, $texturesDirectory, $materialsDirectory) |
    ForEach-Object { Join-Path $_ $absoluteName }
if ($absoluteTexture.status -ne 'missing' -or
    ($absoluteTexture.attempted_paths -join '|') -ne ($absoluteCandidates -join '|')) {
    throw 'Only the basename of an original absolute path should participate in lookup.'
}
$documentUrlFbx = Write-TestFbx 'document-url' ($materialTemplate.Replace('        RelativeFilename: "maps/paint.png"', '').
    Replace('C:/fbx-authoring/paint.png', $absolute.Replace('\', '/')).
    Replace('Objects: {', @"
SceneInfo: "SceneInfo::GlobalInfo", "UserData" {
    Type: "UserData"
    Version: 100
    Properties70: {
        P: "DocumentUrl", "KString", "Url", "", "$(($materialDirectory.Replace('\', '/')) + '/document-url.fbx')"
    }
}
Objects: {
"@))
$documentUrl = (Read-TestInspection 'inspect-document-url' $documentUrlFbx).materials[0].base_color_texture
if ($documentUrl.status -ne 'missing' -or
    ($documentUrl.attempted_paths -join '|') -ne ($absoluteCandidates -join '|')) {
    throw 'DocumentUrl must not reintroduce the original absolute texture location.'
}
$textureTemplate = $materialTemplate.Replace('paint.png', $textureName)
$noUvFbx = Write-TestFbx 'no-uv' ($textureTemplate.Replace('LayerElementUV:', 'IgnoredLayer:'))
$noUv = Read-TestInspection 'inspect-no-uv' $noUvFbx
if ($noUv.nodes[0].uv_sets.Count -ne 0 -or $noUv.draw_ranges[0].uv_issue -ne 'no_uv_sets' -or
    $noUv.draw_ranges[0].uses_base_color_texture) {
    throw 'An unwrapped mesh must stay inspectable and fall back to the material color.'
}
$missingUvFbx = Write-TestFbx 'missing-uv' ($textureTemplate.Replace('Name: "Diffuse"', 'Name: "Other"'))
$ambiguousUvFbx = Write-TestFbx 'ambiguous-uv' ($textureTemplate.Replace('Name: "Lightmap"', 'Name: "Diffuse"'))
foreach ($modelWithAuthoredUv in @($missingUvFbx, $ambiguousUvFbx)) {
    $report = Read-TestInspection "inspect-$([IO.Path]::GetFileNameWithoutExtension($modelWithAuthoredUv))" $modelWithAuthoredUv
    if ($report.draw_ranges[0].material_uv_set -ne 0 -or $report.draw_ranges[0].uv_issue -or
        !$report.draw_ranges[0].uses_base_color_texture) {
        throw 'The authored texture UV name affected model UV0 sampling.'
    }
}
$uvIndices = [regex] [regex]::Escape('UVIndex: *8 { a: 0,1,2,3,4,5,6,7 }')
$invalidUvFbx = Write-TestFbx 'invalid-uv0' ($uvIndices.Replace($textureTemplate, 'UVIndex: *8 { a: 100,1,2,3,4,5,6,7 }', 1))
$invalidUv = Read-TestInspection 'inspect-invalid-uv0' $invalidUvFbx
if ($invalidUv.draw_ranges[0].uv_issue -ne 'invalid_uv_corners' -or $invalidUv.draw_ranges[0].uses_base_color_texture -or
    $invalidUv.nodes[0].uv_sets[1].valid_corner_count -ne 12) {
    throw 'An invalid UV0 must use the material fallback even when UV1 is valid.'
}
$unnamedUvFbx = Write-TestFbx 'default-uv' ($textureTemplate.Replace('"", "Diffuse"', '"", ""'))
$defaultUv = Read-TestInspection 'inspect-default-uv' $unnamedUvFbx
if ($defaultUv.draw_ranges[0].material_uv_set -ne 0 -or !$defaultUv.draw_ranges[0].uses_base_color_texture) {
    throw 'A texture with no UV set name should use the first set.'
}
$instanceFbx = Write-TestFbx 'material-instances' ($textureTemplate.Replace('    Material: 110,', @"
    Model: 102,"Model::MirroredUV","Mesh" {
        Version: 232
        Properties70: {
            P: "Lcl Translation", "Lcl Translation", "", "A",0,3,0
            P: "Lcl Scaling", "Lcl Scaling", "", "A",-1,1,1
        }
    }
    Material: 110,
"@).Replace('    C: "OO",101,0', @"
    C: "OO",101,0
    C: "OO",100,102
    C: "OO",102,0
    C: "OO",111,102
    C: "OO",110,102
"@))
$instances = Read-TestInspection 'inspect-material-instances' $instanceFbx
Assert-Inspection $instances 2 8 @(-2, -1, 0) @(2, 4, 0)
$mirroredUv = $instances.nodes | Where-Object name -eq 'MirroredUV'
$mirroredRanges = $instances.draw_ranges | Where-Object node_id -eq $mirroredUv.id
if (($mirroredUv.material_slots -join ',') -ne '1,0' -or $mirroredRanges[0].uses_base_color_texture -or
    !$mirroredRanges[1].uses_base_color_texture -or $mirroredRanges[1].material_uv_set -ne 0) {
    throw 'The mirrored instance must use its own material ordering and model UV0.'
}

$attributes = Read-TestInspection 'inspect-vertex-attributes' $vertexAttributes
Assert-Inspection $attributes 2 8 @(-2, -1, 0) @(2, 4, 0)
if ($attributes.source_vertex_count -ne 6 -or $attributes.uv_set_count -ne 2 -or
    $attributes.vertex_count -le $attributes.source_vertex_count) {
    throw 'Source vertices and UV sets must count each shared mesh once.'
}
foreach ($node in $attributes.nodes) {
    if ($node.source_vertex_count -ne 6 -or $node.uv_set_count -ne 2 -or
        $node.bounds_size.Count -ne 3 -or $node.bounds_size[0] -ne 4 -or
        $node.bounds_size[1] -ne 2 -or $node.bounds_size[2] -ne 0 -or $node.valid_color_corner_count -ne 12 -or
        ($node.uv_sets.valid_tangent_corner_count -join ',') -ne '12,12' -or
        ($node.uv_sets.valid_bitangent_corner_count -join ',') -ne '12,0') {
        throw "Unexpected vertex attributes for node $($node.name)."
    }
}

if (Test-Path -LiteralPath (Join-Path $runDirectory.FullName 'GaEngine.log')) {
    throw 'Inspect unexpectedly initialized the engine.'
}
$defaultConfig = Join-Path $exeDirectory.FullName 'FBXViewer.cfg'
if (Test-Path -LiteralPath $defaultConfig) {
    throw 'Help, invalid arguments or inspection unexpectedly created a CVar configuration.'
}
Invoke-Viewer 'render-solid' 0 @('--render', $unicodeCube, '--output', $solidPng)
$rendererLog = Join-Path $runDirectory.FullName 'GaEngine.log'
$expectedRenderer = if ($Vulkan) { 'Active RHI: Vulkan' } else { 'Active RHI: DirectX 11' }
if (!(Select-String -LiteralPath $rendererLog -SimpleMatch $expectedRenderer)) {
    throw "The engine did not report the expected renderer ($expectedRenderer)."
}
$generatedConfig = Get-Content -LiteralPath $defaultConfig
if ($generatedConfig[0] -cne '[ConsoleVariables]' -or
    $generatedConfig -cnotcontains 'fbxviewer.Bloom=true' -or
    $generatedConfig -cnotcontains 'fbxviewer.FXAA=true' -or
    $generatedConfig -cnotcontains 'fbxviewer.FontRasterizerMultiply=1.1' -or
    $generatedConfig -cnotcontains 'fbxviewer.FontSize=18' -or
    ($generatedConfig -cmatch '^r\.')) {
    throw 'The first-run CVar configuration did not preserve application defaults or included engine settings.'
}
$fxaaOffConfig = Join-Path $runDirectory.FullName 'fxaa-off.cfg'
@('[ConsoleVariables]', 'fbxviewer.FXAA=false') | Set-Content -LiteralPath $fxaaOffConfig -Encoding ASCII
$solidFxaaOff = Join-Path $runDirectory.FullName 'solid-fxaa-off.png'
$vertexFxaaOn = Join-Path $runDirectory.FullName 'vertex-fxaa-on.png'
$vertexFxaaOff = Join-Path $runDirectory.FullName 'vertex-fxaa-off.png'
Invoke-Viewer 'hdr-fxaa-off' 0 @('--render', $unicodeCube, '--config', $fxaaOffConfig, '--output', $solidFxaaOff)
Invoke-Viewer 'ldr-fxaa-on' 0 @('--render', $vertexAttributes, '--mode', 'vertex-color', '--output', $vertexFxaaOn)
Invoke-Viewer 'ldr-fxaa-off' 0 @('--render', $vertexAttributes, '--mode', 'vertex-color', '--config', $fxaaOffConfig,
    '--output', $vertexFxaaOff)
if ((Get-PbrImageDifference $solidPng $solidFxaaOff).Max -lt 3 -or
    (Get-PbrImageDifference $vertexFxaaOn $vertexFxaaOff).Max -lt 3) {
    throw 'FXAA did not affect both the HDR and LDR render paths.'
}
if ($activePack) {
    $solidFxaaSource = Join-Path $runDirectory.FullName 'solid-fxaa-source.png'
    Invoke-Viewer 'hdr-fxaa-source' 0 @('--render', $unicodeCube, '--shader-root', $activeShaderRoot,
        '--output', $solidFxaaSource)
    if ((Get-Sha256 $solidPng) -ne (Get-Sha256 $solidFxaaSource)) {
        throw 'FXAA output differs between source and published shaders.'
    }
}
$renderConfig = Join-Path $runDirectory.FullName 'render-cvars.cfg'
@(
    '[ConsoleVariables]'
    'r.D3D11.DebugLayer=false'
    'r.D3D11.ShaderDebugInfo="on"'
    'r.Shadow.Directional.MapSize=2048'
    'r.Shadow.Directional.DepthBias=2'
    'r.Shadow.Directional.SlopeScaledDepthBias=3'
) | Set-Content -LiteralPath $renderConfig -Encoding ASCII
$configHash = (Get-FileHash -LiteralPath $renderConfig).Hash
Invoke-Viewer 'render-explicit-config' 0 @('--render', $unicodeCube, '--config', $renderConfig, '--output',
    (Join-Path $runDirectory.FullName 'configured.png'))
if ((Get-FileHash -LiteralPath $renderConfig).Hash -ne $configHash) {
    throw 'FBXViewer rewrote an existing CVar configuration.'
}
Invoke-Viewer 'render-wireframe' 0 @('--render', $unicodeCube, '--output', $wirePng, '--mode', 'wireframe')
Invoke-Viewer 'render-transforms' 0 @('--render', $transforms, '--output', $transformsPng)
Invoke-Viewer 'png-output-error' 5 @('--render', $cube, '--output', (Join-Path $runDirectory.FullName 'missing/frame.png'))

$materialPng = Join-Path $runDirectory.FullName 'material.png'
$materialWireframePng = Join-Path $runDirectory.FullName 'material-wireframe.png'
$checkerPng = Join-Path $runDirectory.FullName 'checker.png'
$checkerSolidPng = Join-Path $runDirectory.FullName 'checker-solid.png'
$jpegPng = Join-Path $runDirectory.FullName 'jpeg.png'
$fallbackPng = Join-Path $runDirectory.FullName 'fallback.png'
Invoke-Viewer 'render-material' 0 @('--render', $materialFbx, '--output', $materialPng, '--mode', 'material')
if ($Vulkan) {
    $unlitConfig = Join-Path $runDirectory.FullName 'unlit.cfg'
    @('[ConsoleVariables]', 'fbxviewer.FXAA=false') | Set-Content -LiteralPath $unlitConfig -Encoding ASCII
    $materialArgs = @('--render', $materialFbx, '--mode', 'material', '--shader', 'preview-unlit',
        '--config', $unlitConfig)
    $dx11Unlit = Join-Path $runDirectory.FullName 'unlit-dx11.png'
    $vulkanUnlit = Join-Path $runDirectory.FullName 'unlit-vulkan.png'
    Invoke-Viewer 'unlit-vulkan-build-default' 0 ($materialArgs + @('--output', $vulkanUnlit)) -UseDefaultRenderer
    if (!(Select-String -LiteralPath $rendererLog -SimpleMatch 'Active RHI: Vulkan')) {
        throw 'The Vulkan build did not default to Vulkan or reported the wrong renderer.'
    }
    Invoke-Viewer 'unlit-dx11' 0 ($materialArgs + @('--renderer', 'dx11', '--output', $dx11Unlit))
    if (!(Select-String -LiteralPath $rendererLog -SimpleMatch 'Active RHI: DirectX 11')) {
        throw 'The explicit DX11 override reported the wrong renderer.'
    }
    Assert-UnlitBackendMatch $dx11Unlit $vulkanUnlit

    $dx11Solid = Join-Path $runDirectory.FullName 'solid-dx11.png'
    Invoke-Viewer 'solid-dx11' 0 @('--render', $unicodeCube, '--sky', 'on', '--renderer', 'dx11', '--output', $dx11Solid)
    $vkSolidSky = Join-Path $runDirectory.FullName 'solid-vk-sky.png'
    Invoke-Viewer 'solid-vk-sky' 0 @('--render', $unicodeCube, '--sky', 'on', '--output', $vkSolidSky)
    Assert-BackendVisualMatch $dx11Solid $vkSolidSky 'solid+sky'

    $dx11Lit = Join-Path $runDirectory.FullName 'lit-dx11.png'
    $vkLit = Join-Path $runDirectory.FullName 'lit-vk.png'
    $litArgs = @('--render', $materialFbx, '--mode', 'material', '--shader', 'preview-lit', '--light-direction', '-0.53,0.67,0.52')
    Invoke-Viewer 'lit-dx11' 0 ($litArgs + @('--renderer', 'dx11', '--output', $dx11Lit))
    Invoke-Viewer 'lit-vk' 0 ($litArgs + @('--output', $vkLit))
    Assert-BackendVisualMatch $dx11Lit $vkLit 'preview-lit'

    $dx11Wire = Join-Path $runDirectory.FullName 'matwire-dx11.png'
    $vkWire = Join-Path $runDirectory.FullName 'matwire-vk.png'
    Invoke-Viewer 'matwire-dx11' 0 @('--render', $materialFbx, '--mode', 'material-wireframe', '--shader', 'preview-lit',
        '--renderer', 'dx11', '--output', $dx11Wire)
    Invoke-Viewer 'matwire-vk' 0 @('--render', $materialFbx, '--mode', 'material-wireframe', '--shader', 'preview-lit',
        '--output', $vkWire)
    Assert-BackendVisualMatch $dx11Wire $vkWire 'material-wireframe'

    Write-Output 'Vulkan Unlit/Solid/Lit/Wireframe parity passed.'
}
$changedUv0Fbx = Write-TestFbx 'changed-uv0' ($textureTemplate.Replace('.70,.65,.80,.65,.80,.74,.70,.74',
    '.10,.22,.32,.22,.32,.80,.10,.80'))
foreach ($shader in @('preview-unlit', 'preview-lit', 'forward-pbr')) {
    $images = @{}
    foreach ($variant in @{ authoredUv1 = $materialFbx; unnamed = $unnamedUvFbx; changedUv0 = $changedUv0Fbx }.GetEnumerator()) {
        $name = "$shader-$($variant.Key)"
        $images[$variant.Key] = Join-Path $runDirectory.FullName "$name.png"
        Invoke-Viewer $name 0 @('--render', $variant.Value, '--shader', $shader, '--output', $images[$variant.Key])
    }
    $reference = Get-Sha256 $images.authoredUv1
    if ((Get-Sha256 $images.unnamed) -ne $reference -or (Get-Sha256 $images.changedUv0) -eq $reference) {
        throw "$shader did not sample UV0 independently of the authored texture UV set."
    }
}
$tgaName = "$unicodeName paint.TGA"
$tgaPath = Join-Path $maps $tgaName
Convert-TestTga $preferred $tgaPath
$tgaFbx = Write-TestFbx 'material-tga' ($materialTemplate.Replace('paint.png', $tgaName))
$tgaPng = Join-Path $runDirectory.FullName 'material-tga.png'
Invoke-Viewer 'render-tga' 0 @('--render', $tgaFbx, '--output', $tgaPng, '--mode', 'material')
if ((Get-Sha256 $materialPng) -ne (Get-Sha256 $tgaPng)) {
    throw '24-bit TGA did not render identically to the PNG source.'
}
$truncatedTga = Join-Path $maps 'truncated.tga'
$tgaBytes = [IO.File]::ReadAllBytes($tgaPath)
[IO.File]::WriteAllBytes($truncatedTga, $tgaBytes[0..20])
Invoke-Viewer 'render-material-wireframe' 0 @('--render', $materialFbx, '--output', $materialWireframePng, '--mode', 'material-wireframe')
Invoke-Viewer 'render-checker' 0 @('--render', $materialFbx, '--output', $checkerPng, '--mode', 'checker')
Invoke-Viewer 'render-checker-solid' 0 @('--render', $materialFbx, '--output', $checkerSolidPng, '--mode', 'solid')
Invoke-Viewer 'render-jpeg' 0 @('--render', $jpegFbx, '--output', $jpegPng, '--mode', 'material')
Invoke-Viewer 'render-fallback' 0 @('--render', $noUvFbx, '--output', $fallbackPng, '--mode', 'material')
$invalidUvPng = Join-Path $runDirectory.FullName 'invalid-uv0.png'
Invoke-Viewer 'render-invalid-uv0' 0 @('--render', $invalidUvFbx, '--output', $invalidUvPng, '--mode', 'material')
if ((Get-Sha256 $invalidUvPng) -ne (Get-Sha256 $fallbackPng)) {
    throw 'Invalid UV0 rendered differently from absent UVs despite using the same material defaults.'
}
# Check the importer seam before FXAA blends its two colors.
$vertexColors = Get-PreviewColors $vertexFxaaOff
if ($vertexColors.Red -lt 100 -or $vertexColors.Blue -lt 100 -or $vertexColors.Magenta -ne 0) {
    throw "Vertex colors did not preserve the red/blue seam: $($vertexColors | ConvertTo-Json -Compress)."
}
$paint = Get-PreviewColors $materialPng
$overlay = Get-PreviewColors $materialWireframePng
if ($paint.Overlay -ne 0 -or $overlay.Overlay -lt 10 -or
    $overlay.Red -lt 100 -or $overlay.Green -lt 100 -or $overlay.Blue -lt 100) {
    throw "Wireframe overlay did not retain the textured surface: $($overlay | ConvertTo-Json -Compress)."
}
$jpeg = Get-PreviewColors $jpegPng
$unwrapped = Get-PreviewColors $fallbackPng
if ($paint.Red -lt 100 -or $paint.Green -lt 100 -or $paint.Blue -lt 100 -or $paint.Magenta -gt 120 -or
    $jpeg.Magenta -lt 100 -or $jpeg.Blue -lt 100 -or $unwrapped.Warm -lt 100 -or $unwrapped.Blue -lt 100) {
    throw "Unexpected material or fallback colors: $($paint | ConvertTo-Json -Compress) / $($jpeg | ConvertTo-Json -Compress) / $($unwrapped | ConvertTo-Json -Compress)."
}
if ((Get-ForegroundCount $checkerPng) -lt 100 -or
    (Get-FileHash -LiteralPath $checkerPng).Hash -eq (Get-FileHash -LiteralPath $checkerSolidPng).Hash) {
    throw 'Checker render did not produce a distinct visible result.'
}

# 3ds Max glTF class ID and properties recognized by the bundled importer.
$pbrProperties = @'
            P: "DiffuseFactor", "Number", "", "A",1
            P: "3dsMax|ClassIDa", "int", "Integer", "",943849874
            P: "3dsMax|ClassIDb", "int", "Integer", "",1174294043
            P: "3dsMax|main|metalness", "Number", "", "A",0.65
            P: "3dsMax|main|roughness", "Number", "", "A",0.75
'@
$pbrTemplate = $materialTemplate.Replace('paint.png', $textureName).Replace('ShadingModel: "lambert"', 'ShadingModel: "unknown"')
$pbrTemplate = $pbrTemplate.Replace('            P: "DiffuseFactor", "Number", "", "A",1', $pbrProperties)
$pbrTextures = @'
    Texture: 121,"Texture::Normal","" {
        Type: "TextureVideoClip"
        RelativeFilename: "maps/pbr-normal.png"
        Properties70: { P: "UVSet", "KString", "", "", "Lightmap" }
    }
    Texture: 122,"Texture::Metallic","" {
        Type: "TextureVideoClip"
        RelativeFilename: "maps/pbr-metallic.png"
        Properties70: { P: "UVSet", "KString", "", "", "Lightmap" }
    }
    Texture: 123,"Texture::Roughness","" {
        Type: "TextureVideoClip"
        RelativeFilename: "maps/pbr-roughness.png"
        Properties70: { P: "UVSet", "KString", "", "", "Diffuse" }
    }
}
Connections: {
    C: "OP",121,110,"3dsMax|main|normal"
    C: "OP",122,110,"3dsMax|main|metalness"
    C: "OP",123,110,"3dsMax|main|roughness"
'@
$pbrTemplate = $pbrTemplate -replace '\}\s*Connections: \{', $pbrTextures
$pbrFbx = Write-TestFbx 'pbr' $pbrTemplate
$tilt = [Drawing.Color]::FromArgb(128, 207, 227)
$flat = [Drawing.Color]::FromArgb(128, 128, 255)
New-PbrMap (Join-Path $maps 'pbr-normal.png') $tilt $tilt 16
New-PbrMap (Join-Path $maps 'pbr-flat.png') $flat $flat 16
New-PbrMap (Join-Path $maps 'pbr-metallic.png') ([Drawing.Color]::FromArgb(40,40,40)) ([Drawing.Color]::White) 12
New-PbrMap (Join-Path $maps 'pbr-roughness.png') ([Drawing.Color]::FromArgb(86,86,86)) ([Drawing.Color]::White) 12
$pbrInspection = Read-TestInspection 'inspect-pbr' $pbrFbx
$pbrMaterial = $pbrInspection.materials[0]
$pbrRange = $pbrInspection.draw_ranges[0]
if ([Math]::Abs($pbrMaterial.metallic - 0.65) -gt 0.00001 -or [Math]::Abs($pbrMaterial.roughness - 0.75) -gt 0.00001 -or
    $pbrRange.material_uv_set -ne 0 -or !$pbrRange.normal_map.uses_texture -or $pbrRange.normal_map.uv_set -ne 0 -or
    !$pbrRange.metallic_map.uses_texture -or $pbrRange.metallic_map.uv_set -ne 0 -or
    !$pbrRange.roughness_map.uses_texture -or $pbrRange.roughness_map.uv_set -ne 0 -or
    $pbrInspection.draw_ranges[1].normal_map.uses_texture) {
    throw 'PBR material values or shared UV0 selection were incorrect.'
}

function Render-PbrCase([string]$Name, [string]$Model, [string[]]$Extra = @(), [string]$Light = '-0.53,0.67,0.52') {
    $image = Join-Path $runDirectory.FullName "$Name.png"
    Invoke-Viewer $Name 0 (@('--render', $Model, '--shader', 'forward-pbr', '--output', $image,
        '--light-direction', $Light) + $Extra)
    return $image
}

$pbrAll = Render-PbrCase 'pbr-all' $pbrFbx
if ((Get-ForegroundCount $pbrAll) -lt 100) { throw 'PBR produced no visible geometry.' }
$defaultPbr = Join-Path $runDirectory.FullName 'pbr-default-material.png'
Invoke-Viewer 'pbr-default-material' 0 @('--render', $pbrFbx, '--mode', 'material', '--output', $defaultPbr,
    '--light-direction', '-0.53,0.67,0.52')
if ((Get-Sha256 $defaultPbr) -ne (Get-Sha256 $pbrAll)) {
    throw 'The default material render did not use forward-pbr.'
}
$routeTextures = New-Item -ItemType Directory -Force (Join-Path $materialDirectory 'textures')
New-PbrMap (Join-Path $routeTextures.FullName 'Route-Mask.png') ([Drawing.Color]::FromArgb(0,128,64,32)) ([Drawing.Color]::White) 16
function Write-RouteTestPreset([string]$Name, [double]$Emission, [bool]$Masked) {
    $path = Join-Path $materialDirectory "$Name.json"
    $aliases = @{}
    foreach ($material in $pbrInspection.materials) {
        $aliases[$material.name] = 'Route-Mask'
    }
    $preset = @{
        version = 1
        name = $Name
        materialAliases = $aliases
        inputs = @{ Mask = @{ fileRegex = '^{material}[.]png$'; sample = 'linear' } }
        script = @('metallic = Mask.r', 'roughness = (1 - Mask.g) * .8', 'opacity = Mask.a',
            'emissive = rgb(1, .25, .125) * $emission')
        parameters = @{ emission = @{ default = $Emission; min = 0; max = 8 } }
        surface = @{ mode = $(if ($Masked) { 'mask' } else { 'opaque' }); cutoff = 0.5 }
    }
    [IO.File]::WriteAllText($path, ($preset | ConvertTo-Json -Depth 6))
    return $path
}
$opaqueRoute = Write-RouteTestPreset 'route-opaque' 4 $false
$maskedRoute = Write-RouteTestPreset 'route-masked' 4 $true
$dimRoute = Write-RouteTestPreset 'route-dim' 1 $false
$brightRouted = Render-PbrCase 'pbr-route-opaque' $pbrFbx @('--mode', 'material', '--texture-preset', $opaqueRoute, '--exposure', '-2')
$maskedRouted = Render-PbrCase 'pbr-route-mask' $pbrFbx @('--mode', 'material', '--texture-preset', $maskedRoute, '--shadows', 'on')
$dimRouted = Render-PbrCase 'pbr-route-dim' $pbrFbx @('--mode', 'material', '--texture-preset', $dimRoute, '--exposure', '-2')
if ((Get-ForegroundCount $brightRouted) -lt 100 -or (Get-ForegroundCount $maskedRouted) -ne 0) {
    throw 'Routed opacity did not distinguish mask mode from opaque mode.'
}
if ((Get-PbrImageDifference $brightRouted $dimRouted).Max -lt 15) {
    throw 'Routed emissive did not preserve HDR intensity above one.'
}
if (Select-String -LiteralPath (Join-Path $runDirectory.FullName 'pbr-route-mask.stderr.txt') -Pattern 'Shadows unavailable') {
    throw 'Routed shadow caster failed to bind the opacity texture.'
}
New-PbrMap (Join-Path $routeTextures.FullName 'AO-Zero.png') ([Drawing.Color]::Cyan) ([Drawing.Color]::Cyan) 16
function Write-AoTestPreset([string]$Name, [string]$Expression, [string]$FileName = 'AO-Zero') {
    $path = Join-Path $materialDirectory "$Name.json"
    $preset = @{
        version = 1
        name = $Name
        inputs = @{ AO = @{ fileRegex = ('^' + $FileName + '[.]png$'); sample = 'linear' } }
        script = @("ao = $Expression")
    }
    [IO.File]::WriteAllText($path, ($preset | ConvertTo-Json -Depth 6))
    return $path
}
$aoNeutral = Write-AoTestPreset 'ao-neutral' '1'
$aoMissing = Write-AoTestPreset 'ao-missing' 'AO.r' 'AO-Missing'
$aoBlocked = Write-AoTestPreset 'ao-blocked' 'AO.r'
$aoIndirect = Render-PbrCase 'pbr-ao-neutral' $pbrFbx @('--texture-preset', $aoNeutral, '--light-intensity', '0')
$aoFallback = Render-PbrCase 'pbr-ao-missing' $pbrFbx @('--texture-preset', $aoMissing, '--light-intensity', '0')
$aoNoIndirect = Render-PbrCase 'pbr-ao-blocked' $pbrFbx @('--texture-preset', $aoBlocked, '--light-intensity', '0')
$aoDirect = Render-PbrCase 'pbr-ao-direct' $pbrFbx @('--texture-preset', $aoBlocked, '--light-intensity', '2.5')
if ((Get-Sha256 $aoIndirect) -ne (Get-Sha256 $aoFallback)) {
    throw 'A missing AO source did not produce neutral AO.'
}
if ((Get-PbrImageDifference $aoIndirect $aoNoIndirect).Max -lt 20 -or
    (Get-PbrImageDifference $aoDirect $aoNoIndirect).Max -lt 20) {
    throw 'AO did not attenuate indirect light while preserving the directional light response.'
}
Convert-TestTga (Join-Path $maps 'pbr-normal.png') (Join-Path $maps 'pbr-normal.tga') -Rle
$pbrTgaFbx = Write-TestFbx 'pbr-tga' ($pbrTemplate.Replace('pbr-normal.png', 'pbr-normal.tga'))
$pbrTga = Render-PbrCase 'pbr-tga' $pbrTgaFbx
if ((Get-Sha256 $pbrAll) -ne (Get-Sha256 $pbrTga)) {
    throw '32-bit RLE TGA normal map did not render identically to the PNG source.'
}
$authoredTangents = @'
        LayerElementTangent: 0 {
            MappingInformationType: "ByPolygonVertex"
            ReferenceInformationType: "Direct"
            Tangents: *24 { a: 1,0,0,1,0,0,1,0,0,1,0,0,1,0,0,1,0,0,1,0,0,1,0,0 }
        }
        LayerElementBinormal: 0 {
            MappingInformationType: "ByPolygonVertex"
            ReferenceInformationType: "Direct"
            Binormals: *24 { a: 0,1,0,0,1,0,0,1,0,0,1,0,0,1,0,0,1,0,0,1,0,0,1,0 }
        }
'@
$authoredTemplate = $pbrTemplate.Replace('        Layer: 0 {', ($authoredTangents + [Environment]::NewLine + '        Layer: 0 {'))
$authoredElements = @'
            LayerElement: { Type: "LayerElementUV" TypedIndex: 0 }
            LayerElement: { Type: "LayerElementTangent" TypedIndex: 0 }
            LayerElement: { Type: "LayerElementBinormal" TypedIndex: 0 }
'@
$authoredModel = Write-TestFbx 'pbr-authored-tangents' ($authoredTemplate.Replace('            LayerElement: { Type: "LayerElementUV" TypedIndex: 0 }', $authoredElements))
$authoredInspection = Read-TestInspection 'pbr-authored-inspect' $authoredModel
$authoredImage = Render-PbrCase 'pbr-authored-tangents' $authoredModel
if ($authoredInspection.nodes[0].uv_sets[0].valid_tangent_corner_count -ne 12 -or
    $authoredInspection.nodes[0].uv_sets[0].valid_bitangent_corner_count -ne 12 -or
    (Get-PbrImageDifference $authoredImage $pbrAll).Max -gt 1) {
    throw 'Imported and generated tangent frames did not match the reference plane.'
}

foreach ($map in @('normal', 'metallic', 'roughness')) {
    $withoutMap = Write-TestFbx "pbr-no-$map" ($pbrTemplate.Replace("pbr-$map.png", "absent-$map.png"))
    $comparison = Render-PbrCase "pbr-no-$map" $withoutMap
    if ((Get-PbrImageDifference $pbrAll $comparison).Max -lt 4) {
        throw "Removing the $map map did not change PBR shading."
    }
    if ($map -eq 'normal') { $geometricNormal = $comparison }
}
$scalarTemplate = $pbrTemplate.Replace('pbr-metallic.png', 'absent-metallic.png').Replace('pbr-roughness.png', 'absent-roughness.png')
$scalarModel = Write-TestFbx 'pbr-scalars' $scalarTemplate
$scalarImage = Render-PbrCase 'pbr-scalars' $scalarModel
foreach ($property in @('metalness', 'roughness')) {
    $scalarPattern = '("3dsMax\|main\|' + $property + '", "Number", "", "A",)0\.\d+'
    $changed = Write-TestFbx "pbr-scalar-$property" ($scalarTemplate -replace $scalarPattern, '${1}0.12')
    $changedImage = Render-PbrCase "pbr-scalar-$property" $changed
    if ((Get-PbrImageDifference $changedImage $scalarImage).Max -lt 4) {
        throw "The scalar $property did not change PBR shading."
    }
}

$packed = [Drawing.Color]::FromArgb(255, 86, 40)
New-PbrMap (Join-Path $maps 'pbr-packed.png') $packed $packed 16
New-PbrMap (Join-Path $maps 'pbr-linear-g.png') ([Drawing.Color]::FromArgb(86,86,86)) ([Drawing.Color]::FromArgb(86,86,86)) 16
New-PbrMap (Join-Path $maps 'pbr-linear-b.png') ([Drawing.Color]::FromArgb(40,40,40)) ([Drawing.Color]::FromArgb(40,40,40)) 16
$packedModel = Write-TestFbx 'pbr-packed-channels' ($pbrTemplate.Replace('pbr-metallic.png', 'pbr-packed.png').Replace('pbr-roughness.png', 'pbr-packed.png'))
$separateModel = Write-TestFbx 'pbr-separate-channels' ($pbrTemplate.Replace('pbr-metallic.png', 'pbr-linear-b.png').Replace('pbr-roughness.png', 'pbr-linear-g.png'))
$packedImage = Render-PbrCase 'pbr-packed-channels' $packedModel
$separateImage = Render-PbrCase 'pbr-separate-channels' $separateModel
if ((Get-Sha256 $packedImage) -ne (Get-Sha256 $separateImage)) {
    throw 'Packed metallic B and roughness G did not match separate grayscale maps.'
}
Convert-TestTga (Join-Path $maps 'pbr-linear-g.png') (Join-Path $maps 'pbr-gray.tga') -Rle -Grayscale
$grayTgaModel = Write-TestFbx 'pbr-gray-tga' ($pbrTemplate.Replace('pbr-metallic.png', 'pbr-linear-b.png').Replace('pbr-roughness.png', 'pbr-gray.tga'))
$grayTgaImage = Render-PbrCase 'pbr-gray-tga' $grayTgaModel
if ((Get-Sha256 $grayTgaImage) -ne (Get-Sha256 $separateImage)) {
    throw '8-bit RLE TGA roughness map did not render identically to the PNG source.'
}

$flatModel = Write-TestFbx 'pbr-flat' ($pbrTemplate.Replace('pbr-normal.png', 'pbr-flat.png'))
$flatImage = Render-PbrCase 'pbr-flat' $flatModel
if ((Get-PbrImageDifference $flatImage $geometricNormal).Max -gt 1) {
    throw 'Flat linear normal map diverged beyond the 8-bit quantization tolerance.'
}
$mirroredModel = Write-TestFbx 'pbr-mirrored-uv' ($pbrTemplate.Replace('.70,.65,.80,.65,.80,.74,.70,.74',
    '.70,.74,.80,.74,.80,.65,.70,.65'))
$mirroredImage = Render-PbrCase 'pbr-mirrored-uv' $mirroredModel -Light '0,1,0.2'
$positiveVImage = Render-PbrCase 'pbr-positive-v' $pbrFbx -Light '0,1,0.2'
if ((Get-PbrImageDifference $positiveVImage $mirroredImage).Sum -lt 100) {
    throw 'The normal map did not face the expected direction across mirrored UVs.'
}
$normalUvProperty = [regex] '("UVSet", "KString", "", "", )"Lightmap"'
$badUvModel = Write-TestFbx 'pbr-bad-normal-uv' ($normalUvProperty.Replace($pbrTemplate, '$1"MissingSet"', 1))
$badUvImage = Render-PbrCase 'pbr-bad-normal-uv' $badUvModel
if ((Get-Sha256 $badUvImage) -ne (Get-Sha256 $pbrAll)) {
    throw 'The texture-authored normal UV name overrode the model UV0.'
}
$degenerateTemplate = $pbrTemplate.Replace('.70,.65,.80,.65,.80,.74,.70,.74', '.75,.70,.75,.70,.75,.70,.75,.70')
$degenerateModel = Write-TestFbx 'pbr-degenerate-uv' $degenerateTemplate
$degenerateBaseline = Write-TestFbx 'pbr-degenerate-no-map' ($degenerateTemplate.Replace('pbr-normal.png', 'absent-normal.png'))
$degenerateImage = Render-PbrCase 'pbr-degenerate-uv' $degenerateModel
$degenerateReference = Render-PbrCase 'pbr-degenerate-no-map' $degenerateBaseline
if ((Get-Sha256 $degenerateImage) -ne (Get-Sha256 $degenerateReference)) {
    throw 'A degenerate normal UV triangle did not fall back to the geometric normal.'
}
if ($activePack) {
    $sourcePbr = Render-PbrCase 'pbr-source' $pbrFbx @('--shader-root', $activeShaderRoot)
    if ((Get-Sha256 $sourcePbr) -ne (Get-Sha256 $pbrAll)) {
        throw 'PBR output differs between source and published shaders.'
    }
}

foreach ($shader in @('preview-lit', 'preview-unlit')) {
    $lightA = Join-Path $runDirectory.FullName "$shader-a.png"
    $lightB = Join-Path $runDirectory.FullName "$shader-b.png"
    $shaderArgs = @('--render', $unicodeCube, '--shader', $shader)
    Invoke-Viewer "$shader-a" 0 ($shaderArgs + @('--output', $lightA, '--light-direction', '0.5,-0.7,1'))
    Invoke-Viewer "$shader-b" 0 ($shaderArgs + @('--output', $lightB, '--light-direction', '-0.5,0.7,-1'))
    if ((Get-ForegroundCount $lightA) -lt 100 -or (Get-ForegroundCount $lightB) -lt 100) {
        throw "$shader rendered without visible geometry."
    }
    $sameImage = (Get-Sha256 $lightA) -eq (Get-Sha256 $lightB)
    if ($sameImage -ne ($shader -eq 'preview-unlit')) {
        throw "$shader did not respond to the light change as expected."
    }
    if ($activePack) {
        $sourceImage = Join-Path $runDirectory.FullName "$shader-source.png"
        Invoke-Viewer "$shader-source" 0 ($shaderArgs + @('--output', $sourceImage, '--shader-root', $activeShaderRoot,
            '--light-direction', '0.5,-0.7,1'))
        if ((Get-Sha256 $lightA) -ne (Get-Sha256 $sourceImage)) {
            throw "$shader differs between source and pack rendering."
        }
    }
}

$shadowFbx = Write-TestFbx 'directional-shadow' @'
; FBX 7.4.0 project file
FBXHeaderExtension: {
    FBXHeaderVersion: 1003
    FBXVersion: 7400
}
GlobalSettings: {
    Version: 1000
    Properties70: {
        P: "UpAxis", "int", "Integer", "",2
        P: "UpAxisSign", "int", "Integer", "",1
        P: "FrontAxis", "int", "Integer", "",1
        P: "FrontAxisSign", "int", "Integer", "",-1
        P: "CoordAxis", "int", "Integer", "",0
        P: "CoordAxisSign", "int", "Integer", "",1
        P: "UnitScaleFactor", "double", "Number", "",100
    }
}
Objects: {
    Geometry: 100,"Geometry::ReceiverAndCaster","Mesh" {
        Vertices: *24 { a: -2,-2,0,2,-2,0,2,2,0,-2,2,0,-0.4,-0.4,1,0.4,-0.4,1,0.4,0.4,1,-0.4,0.4,1 }
        PolygonVertexIndex: *12 { a: 0,1,-3,0,2,-4,4,5,-7,4,6,-8 }
    }
    Model: 101,"Model::ReceiverAndCaster","Mesh" { Version: 232 }
}
Connections: {
    C: "OO",100,101
    C: "OO",101,0
}
'@

function Assert-ShadowImages([string]$Off, [string]$On, [string]$Ambient, [string]$Shader) {
    $lit = [Drawing.Bitmap]::new($Off)
    $shadowed = [Drawing.Bitmap]::new($On)
    $ambientOnly = [Drawing.Bitmap]::new($Ambient)
    try {
        $fullLight = $fullShadow = $filtered = 0
        for ($y = 0; $y -lt $lit.Height; $y += 2) {
            for ($x = 0; $x -lt $lit.Width; $x += 2) {
                $maximum = [int]$lit.GetPixel($x, $y).R
                $minimum = [int]$ambientOnly.GetPixel($x, $y).R
                if ($maximum - $minimum -lt 12) { continue }
                $actual = [int]$shadowed.GetPixel($x, $y).R
                if ($actual -lt ($minimum - 1) -or $actual -gt ($maximum + 1)) {
                    throw "$Shader shadow changed ambient light or increased direct light at $x,$y."
                }
                if ($actual -le ($minimum + 1)) { ++$fullShadow }
                elseif ($actual -ge ($maximum - 1)) { ++$fullLight }
                else { ++$filtered }
            }
        }
        if ($fullLight -lt 1000 -or $fullShadow -lt 100 -or $filtered -lt 4 -or $filtered -gt ($fullShadow / 2)) {
            throw "$Shader unexpected shadow coverage. Lit=$fullLight shadowed=$fullShadow filtered=$filtered."
        }
        Write-Output "$Shader shadow samples. Lit=$fullLight shadowed=$fullShadow filtered=$filtered."
    }
    finally {
        $ambientOnly.Dispose()
        $shadowed.Dispose()
        $lit.Dispose()
    }
}

foreach ($shader in @('preview-lit', 'forward-pbr', 'preview-unlit')) {
    $shadowArgs = @('--render', $shadowFbx, '--mode', 'material', '--shader', $shader, '--light-direction', '-0.65,0.55,1', '--bloom', 'off')
    $shadowOff = Join-Path $runDirectory.FullName "$shader-shadow-off.png"
    $shadowOn = Join-Path $runDirectory.FullName "$shader-shadow-on.png"
    Invoke-Viewer "$shader-shadow-off" 0 ($shadowArgs + @('--output', $shadowOff, '--shadows', 'off'))
    Invoke-Viewer "$shader-shadow-on" 0 ($shadowArgs + @('--output', $shadowOn, '--shadows', 'on'))
    if ($shader -eq 'preview-unlit') {
        if ((Get-Sha256 $shadowOff) -ne (Get-Sha256 $shadowOn)) { throw 'Unlit changed with shadows on.' }
        continue
    }
    $shadowDefault = Join-Path $runDirectory.FullName "$shader-shadow-default.png"
    Invoke-Viewer "$shader-shadow-default" 0 ($shadowArgs + @('--output', $shadowDefault))
    if ((Get-Sha256 $shadowDefault) -ne (Get-Sha256 $shadowOff)) { throw "$shader applied shadows to default CLI screenshots." }

    $shadowAmbient = Join-Path $runDirectory.FullName "$shader-shadow-ambient.png"
    Invoke-Viewer "$shader-shadow-ambient" 0 ($shadowArgs + @('--output', $shadowAmbient, '--light-intensity', '0'))
    Assert-ShadowImages $shadowOff $shadowOn $shadowAmbient $shader
    if ($activePack) {
        $shadowSource = Join-Path $runDirectory.FullName "$shader-shadow-source.png"
        Invoke-Viewer "$shader-shadow-source" 0 ($shadowArgs + @('--output', $shadowSource, '--shadows', 'on',
            '--shader-root', $activeShaderRoot))
        if ((Get-Sha256 $shadowSource) -ne (Get-Sha256 $shadowOn)) { throw "$shader shadow differs between source and pack." }
    }
}
if ($Vulkan) {
    foreach ($shadowState in @('off', 'on')) {
        $vkPbrShadow = Join-Path $runDirectory.FullName "forward-pbr-shadow-$shadowState.png"
        $dxPbrShadow = Join-Path $runDirectory.FullName "forward-pbr-shadow-$shadowState-dx11.png"
        Invoke-Viewer "forward-pbr-shadow-$shadowState-dx11" 0 @('--render', $shadowFbx, '--mode', 'material',
            '--shader', 'forward-pbr', '--light-direction', '-0.65,0.55,1', '--shadows', $shadowState,
            '--renderer', 'dx11', '--output', $dxPbrShadow)
        Assert-BackendVisualMatch $dxPbrShadow $vkPbrShadow "forward-pbr-shadows-$shadowState" 24
    }
}
$shadowOverlay = Join-Path $runDirectory.FullName 'shadow-wire-overlay.png'
Invoke-Viewer 'shadow-wire-overlay' 0 @('--render', $shadowFbx, '--output', $shadowOverlay, '--mode', 'material-wireframe',
    '--shader', 'preview-lit', '--light-direction', '-0.65,0.55,1', '--shadows', 'on')
if ((Get-PreviewColors $shadowOverlay).Overlay -lt 10) { throw 'The wire overlay disappeared with shadows on.' }

$ambientArgs = @('--render', $cube, '--mode', 'material', '--light-intensity', '0', '--bloom', 'off')
$studioSky = Join-Path $runDirectory.FullName 'studio-sky.png'
$studioFlat = Join-Path $runDirectory.FullName 'studio-ambient.png'
$studioExposed = Join-Path $runDirectory.FullName 'studio-exposure.png'
Invoke-Viewer 'studio-sky' 0 ($ambientArgs + @('--output', $studioSky)) -UseDefaultSky
Invoke-Viewer 'studio-ambient' 0 ($ambientArgs + @('--output', $studioFlat))
Invoke-Viewer 'studio-exposure' 0 ($ambientArgs + @('--output', $studioExposed, '--sky', 'on', '--exposure', '1'))
$skyImage = [Drawing.Bitmap]::new($studioSky)
$flatImage = [Drawing.Bitmap]::new($studioFlat)
$exposedImage = [Drawing.Bitmap]::new($studioExposed)
try {
    $skyColor = $skyImage.GetPixel(0, 0)
    $ambientColor = $flatImage.GetPixel(640, 360)
    if ($skyColor.ToArgb() -eq $skyImage.GetPixel(1279, 719).ToArgb() -or
        $flatImage.GetPixel(0, 0).ToArgb() -ne $flatImage.GetPixel(1279, 719).ToArgb() -or
        $ambientColor.R -le 35 -or $ambientColor.ToArgb() -ne $skyImage.GetPixel(640, 360).ToArgb()) {
        throw 'The procedural sky or environment-only lighting did not render as expected.'
    }
    if ($exposedImage.GetPixel(0, 0).R -le $skyColor.R -or
        $exposedImage.GetPixel(640, 360).R -le $ambientColor.R) {
        throw 'Exposure did not affect both the HDR sky and geometry.'
    }
}
finally { $exposedImage.Dispose(); $flatImage.Dispose(); $skyImage.Dispose() }

$metalTemplate = $pbrTemplate.Replace('pbr-metallic.png', 'absent-metallic.png').Replace('pbr-roughness.png', 'absent-roughness.png')
$metalTemplate = $metalTemplate.Replace('"3dsMax|main|metalness", "Number", "", "A",0.65',
    '"3dsMax|main|metalness", "Number", "", "A",1')
$polishedMetal = Write-TestFbx 'studio-polished-metal' ($metalTemplate.Replace(
    '"3dsMax|main|roughness", "Number", "", "A",0.75', '"3dsMax|main|roughness", "Number", "", "A",0.05'))
$roughMetal = Write-TestFbx 'studio-rough-metal' $metalTemplate
$polishedReflection = Render-PbrCase 'studio-polished-metal' $polishedMetal @('--light-intensity', '0')
$roughReflection = Render-PbrCase 'studio-rough-metal' $roughMetal @('--light-intensity', '0')
if ((Get-PbrImageDifference $polishedReflection $roughReflection).Max -lt 4) {
    throw 'Metal roughness did not change the studio sky reflection with the directional light disabled.'
}

$hdrArgs = @('--render', $cube, '--shader', 'preview-lit', '--light-direction', '0,0,1', '--exposure', '-3')
$hdrLow = Join-Path $runDirectory.FullName 'hdr-light-12.png'
$hdrHigh = Join-Path $runDirectory.FullName 'hdr-light-24.png'
Invoke-Viewer 'hdr-light-12' 0 ($hdrArgs + @('--output', $hdrLow, '--light-intensity', '12'))
Invoke-Viewer 'hdr-light-24' 0 ($hdrArgs + @('--output', $hdrHigh, '--light-intensity', '24'))
if ((Get-PbrImageDifference $hdrHigh $hdrLow).Max -lt 10) {
    throw 'HDR light intensities collapsed to the same display value before exposure.'
}
if ($activePack) {
    $studioSource = Join-Path $runDirectory.FullName 'studio-sky-source.png'
    Invoke-Viewer 'studio-sky-source' 0 ($ambientArgs + @('--output', $studioSource, '--sky', 'on', '--shader-root', $activeShaderRoot))
    if ((Get-Sha256 $studioSource) -ne (Get-Sha256 $studioSky)) { throw 'HDR sky differs between source and pack.' }
}

$bloomPreset = Write-RouteTestPreset 'route-bloom' 8 $false
$bloomOnPng = Render-PbrCase 'pbr-bloom-on' $pbrFbx @('--mode', 'material', '--texture-preset', $bloomPreset, '--sky', 'on', '--bloom', 'on')
$bloomOffPng = Render-PbrCase 'pbr-bloom-off' $pbrFbx @('--mode', 'material', '--texture-preset', $bloomPreset, '--sky', 'on', '--bloom', 'off')
if ((Get-PbrImageDifference $bloomOnPng $bloomOffPng).Max -lt 10) {
    throw 'HDR Bloom did not visibly scatter glow from emissive PBR surfaces.'
}
$bloomOffConfig = Join-Path $runDirectory.FullName 'bloom-off.cfg'
@('[ConsoleVariables]', 'fbxviewer.Bloom=false') | Set-Content -LiteralPath $bloomOffConfig -Encoding ASCII
$bloomCfgOffPng = Render-PbrCase 'pbr-bloom-cfg-off' $pbrFbx @('--mode', 'material', '--texture-preset', $bloomPreset, '--sky', 'on', '--config', $bloomOffConfig)
if ((Get-Sha256 $bloomCfgOffPng) -ne (Get-Sha256 $bloomOffPng)) {
    throw 'fbxviewer.Bloom=false config did not match --bloom off output.'
}
if ($activePack) {
    $bloomSourcePng = Render-PbrCase 'pbr-bloom-source' $pbrFbx @('--mode', 'material', '--texture-preset', $bloomPreset, '--sky', 'on', '--bloom', 'on', '--shader-root', $activeShaderRoot)
    if ((Get-Sha256 $bloomSourcePng) -ne (Get-Sha256 $bloomOnPng)) {
        throw 'HDR Bloom output differs between source and published shaders.'
    }
}
if ($Vulkan) {
    $dx11BloomPng = Render-PbrCase 'pbr-bloom-dx11' $pbrFbx @('--mode', 'material', '--texture-preset', $bloomPreset, '--sky', 'on', '--bloom', 'on', '--renderer', 'dx11')
    Assert-BackendVisualMatch $dx11BloomPng $bloomOnPng 'pbr-bloom-aces' 24
}

$missingPack = Join-Path $runDirectory.FullName 'missing.shaderpack'
$failedRender = Join-Path $runDirectory.FullName 'failed-shader-render.png'
Invoke-Viewer 'missing-shader-pack' 4 @('--render', $cube, '--output', $failedRender, '--shader-pack', $missingPack)
$badPack = Join-Path $runDirectory.FullName 'damaged.shaderpack'
[IO.File]::WriteAllText($badPack, 'invalid archive')
Invoke-Viewer 'damaged-shader-pack' 4 @('--render', $cube, '--output', $failedRender, '--shader-pack', $badPack)

if ($Vulkan -and $VulkanShaderPackTool) {
    $vkPublisher = (Resolve-Path -LiteralPath $VulkanShaderPackTool).Path
    $vkPreFxaaRoot = Join-Path $runDirectory.FullName 'vk-pre-fxaa-shaders'
    Copy-Item -LiteralPath $activeShaderRoot -Destination $vkPreFxaaRoot -Recurse
    Remove-Item -LiteralPath (Join-Path $vkPreFxaaRoot 'fxaa.shader')
    $vkPreFxaaPack = Join-Path $runDirectory.FullName 'vk-pre-fxaa.vulkan.shaderpack'
    $vkPreFxaaImage = Join-Path $runDirectory.FullName 'vk-pre-fxaa.png'
    Invoke-Viewer 'publish-vk-pre-fxaa-pack' 0 @($vkPreFxaaRoot, $vkPreFxaaPack) $vkPublisher
    Invoke-Viewer 'render-vk-pre-fxaa-pack' 0 @('--render', $unicodeCube, '--shader-pack', $vkPreFxaaPack,
        '--output', $vkPreFxaaImage)
    $vkFxaaWarnings = @(Select-String -LiteralPath (Join-Path $runDirectory.FullName 'render-vk-pre-fxaa-pack.stderr.txt') `
        -SimpleMatch 'warning: FXAA unavailable:')
    if ((Get-Sha256 $solidFxaaOff) -ne (Get-Sha256 $vkPreFxaaImage) -or $vkFxaaWarnings.Count -ne 1) {
        throw 'A Vulkan pack without FXAA did not reproduce the unfiltered render and report one diagnostic.'
    }
    $vkCorruptPack = Join-Path $runDirectory.FullName 'vk-invalid-crc.vulkan.shaderpack'
    $vkArchive = [IO.File]::ReadAllBytes($vkPreFxaaPack)
    $vkArchiveText = [Text.Encoding]::GetEncoding(28591).GetString($vkArchive)
    $vkIndexStart = $vkArchiveText.IndexOf('{"backend":"vulkan",', [StringComparison]::Ordinal)
    if ($vkIndexStart -lt 0) {
        throw 'The stored Vulkan Shader index was not found for the CRC check.'
    }
    $vkArchive[$vkIndexStart] = $vkArchive[$vkIndexStart] -bxor 1
    [IO.File]::WriteAllBytes($vkCorruptPack, $vkArchive)
    Invoke-Viewer 'damaged-vk-shader-entry' 4 @('--render', $cube, '--output', $failedRender, '--shader-pack', $vkCorruptPack)
    if (!(Select-String -LiteralPath (Join-Path $runDirectory.FullName 'damaged-vk-shader-entry.stderr.txt') -SimpleMatch "damaged pack entry 'index.json'")) {
        throw 'The Vulkan archive reader did not report the damaged entry.'
    }
}

if ($ShaderPackTool) {
    $publisher = (Resolve-Path -LiteralPath $ShaderPackTool).Path
    $dx11ExtraArgs = if ($Vulkan) { @('--renderer', 'dx11') } else { @() }
    $dx11FxaaOffRef = $solidFxaaOff
    if ($Vulkan) {
        $dx11FxaaOffRef = Join-Path $runDirectory.FullName 'dx11-solid-fxaa-off.png'
        Invoke-Viewer 'dx11-fxaa-off-ref' 0 (@('--render', $unicodeCube, '--config', $fxaaOffConfig,
            '--output', $dx11FxaaOffRef) + $dx11ExtraArgs)
    }
    $preFxaaRoot = Join-Path $runDirectory.FullName 'pre-fxaa-shaders'
    Copy-Item -LiteralPath $shaderRoot -Destination $preFxaaRoot -Recurse
    Remove-Item -LiteralPath (Join-Path $preFxaaRoot 'fxaa.shader')
    $preFxaaPack = Join-Path $runDirectory.FullName 'pre-fxaa.shaderpack'
    $preFxaaImage = Join-Path $runDirectory.FullName 'pre-fxaa.png'
    Invoke-Viewer 'publish-pre-fxaa-pack' 0 @($preFxaaRoot, $preFxaaPack) $publisher
    Invoke-Viewer 'render-pre-fxaa-pack' 0 (@('--render', $unicodeCube, '--shader-pack', $preFxaaPack,
        '--output', $preFxaaImage) + $dx11ExtraArgs)
    $fxaaWarnings = @(Select-String -LiteralPath (Join-Path $runDirectory.FullName 'render-pre-fxaa-pack.stderr.txt') `
        -SimpleMatch 'warning: FXAA unavailable:')
    if ((Get-Sha256 $dx11FxaaOffRef) -ne (Get-Sha256 $preFxaaImage) -or $fxaaWarnings.Count -ne 1) {
        throw 'A pack without FXAA did not reproduce the unfiltered render and report one diagnostic.'
    }
    $customRoot = Join-Path $runDirectory.FullName "$unicodeName shader-source"
    Copy-Item -LiteralPath $shaderRoot -Destination $customRoot -Recurse
    $customPixel = Join-Path $customRoot 'smoke.ps.hlsl'
    [IO.File]::WriteAllText($customPixel, 'float4 Main() : SV_TARGET { return float4(1, 0, 0, 1); }')
    [IO.File]::WriteAllText((Join-Path $customRoot 'smoke.shader'),
        '{"id":"smoke-red","pass":"Forward","vertex":{"file":"mesh.vs.hlsl"},"pixel":{"file":"smoke.ps.hlsl"}}')
    $customImage = Join-Path $runDirectory.FullName 'custom-source.png'
    Invoke-Viewer 'custom-source' 0 (@('--render', $cube, '--shader', 'smoke-red', '--output', $customImage,
        '--shader-root', $customRoot) + $dx11ExtraArgs)
    if ((Get-PreviewColors $customImage).Red -lt 100) {
        throw 'The asset-only Shader did not render its expected color.'
    }
    $customPack = Join-Path $runDirectory.FullName "$unicodeName custom.shaderpack"
    Invoke-Viewer 'publish-custom' 0 @($customRoot, $customPack) $publisher
    $customPackHash = Get-Sha256 $customPack
    $packedImage = Join-Path $runDirectory.FullName 'custom-packed.png'
    Invoke-Viewer 'custom-packed' 0 (@('--render', $cube, '--shader', 'smoke-red', '--output', $packedImage,
        '--shader-pack', $customPack) + $dx11ExtraArgs)
    if ((Get-Sha256 $customImage) -ne (Get-Sha256 $packedImage)) {
        throw 'The asset-only Shader differed between the source and the pack.'
    }

    $corruptPack = Join-Path $runDirectory.FullName 'invalid-crc.shaderpack'
    $archive = [IO.File]::ReadAllBytes($customPack)
    $archiveText = [Text.Encoding]::GetEncoding(28591).GetString($archive)
    $indexStart = $archiveText.IndexOf('{"backend":"dx11","shaders":', [StringComparison]::Ordinal)
    if ($indexStart -lt 0) {
        throw 'The stored Shader index was not found for the CRC check.'
    }
    $archive[$indexStart] = $archive[$indexStart] -bxor 1
    [IO.File]::WriteAllBytes($corruptPack, $archive)
    Invoke-Viewer 'damaged-shader-entry' 4 (@('--render', $cube, '--output', $failedRender, '--shader-pack', $corruptPack) + $dx11ExtraArgs)
    if (!(Select-String -LiteralPath (Join-Path $runDirectory.FullName 'damaged-shader-entry.stderr.txt') -SimpleMatch "damaged pack entry 'index.json'")) {
        throw 'The archive reader did not report the damaged entry.'
    }

    [IO.File]::WriteAllText($customPixel, 'float4 Main(float3 normal : NORMAL) : SV_TARGET { return float4(normal, 1); }')
    Invoke-Viewer 'publish-mismatched-shader' 1 @($customRoot, $customPack) $publisher
    $diagnostic = Join-Path $runDirectory.FullName 'publish-mismatched-shader.stderr.txt'
    if (!(Select-String -LiteralPath $diagnostic -SimpleMatch 'VS/PS signature mismatch') -or
        (Get-Sha256 $customPack) -ne $customPackHash) {
        throw 'The publisher did not diagnose the signature or preserve the previous pack.'
    }
}

if ($SwitchTest) {
    $switchExe = (Resolve-Path -LiteralPath $SwitchTest).Path
    Invoke-Viewer 'viewport-controls' 0 @('--viewport') $switchExe
    Get-Content -LiteralPath (Join-Path $runDirectory.FullName 'viewport-controls.stdout.txt')
    $switchArgs = @($unicodeCube, $transforms, $invalidFbx, $instanceFbx)
    if ($ShaderPack) {
        $sharedModel = Write-TestFbx 'pbr-shared-color-space' ($pbrTemplate.Replace('pbr-metallic.png', $textureName))
        $switchArgs += @($portablePack, $sharedModel)
    }
    Invoke-Viewer 'switch-model' 0 $switchArgs $switchExe
    Get-Content -LiteralPath (Join-Path $runDirectory.FullName 'switch-model.stdout.txt')
    Invoke-Viewer 'environment-sh' 0 @('--environment') $switchExe
    Get-Content -LiteralPath (Join-Path $runDirectory.FullName 'environment-sh.stdout.txt')
    Invoke-Viewer 'fxaa-viewport' 0 @('--fxaa-viewport', $shaderRoot) $switchExe
    Get-Content -LiteralPath (Join-Path $runDirectory.FullName 'fxaa-viewport.stdout.txt')
    Invoke-Viewer 'bloom-viewport' 0 @('--bloom', $shaderRoot) $switchExe
    Get-Content -LiteralPath (Join-Path $runDirectory.FullName 'bloom-viewport.stdout.txt')
    Invoke-Viewer 'shadow-resources' 0 @('--shadows', $unicodeCube, $shaderRoot, $materialFbx) $switchExe
    Invoke-Viewer 'render-cvars' 0 @('--render-cvars', $unicodeCube, $shaderRoot, $renderConfig) $switchExe
    Invoke-Viewer 'texture-routing-resources' 0 @('--texture-routing', $pbrFbx, $unicodeCube, $opaqueRoute, $dimRoute) $switchExe
    Get-Content -LiteralPath (Join-Path $runDirectory.FullName 'shadow-resources.stdout.txt')
    Invoke-Viewer 'texture-drop' 0 @('--texture-drop', $instanceFbx, $unicodeCube, $tgaPath, $truncatedTga) $switchExe
    Get-Content -LiteralPath (Join-Path $runDirectory.FullName 'texture-drop.stdout.txt')
    $animationModel = Join-Path $assets 'animation/model.fbx'
    Invoke-Viewer 'skeletal-animation' 0 @('--animation', $animationModel, $unicodeCube, $shaderRoot) $switchExe
    Get-Content -LiteralPath (Join-Path $runDirectory.FullName 'skeletal-animation.stdout.txt')
    if ($ShaderPack) {
        Invoke-Viewer 'skeletal-animation-pack' 0 @('--animation', $animationModel, $unicodeCube, $portablePack) $switchExe
        Get-Content -LiteralPath (Join-Path $runDirectory.FullName 'skeletal-animation-pack.stdout.txt')
    }
    $subdirRig = New-Item -ItemType Directory -Path (Join-Path $runDirectory.FullName 'animation subdir')
    $animations = New-Item -ItemType Directory -Path (Join-Path $subdirRig.FullName 'animations')
    $nested = New-Item -ItemType Directory -Path (Join-Path $animations.FullName 'nested')
    $subdirModel = Join-Path $subdirRig.FullName 'model.fbx'
    Copy-Item -LiteralPath $animationModel -Destination $subdirModel
    Copy-Item -LiteralPath (Join-Path $assets 'animation/wrong-parent.fbx') -Destination $subdirRig.FullName
    Copy-Item -LiteralPath (Join-Path $assets 'animation/motions.fbx') -Destination $animations.FullName
    Copy-Item -LiteralPath (Join-Path $assets 'animation/motions.fbx') -Destination $nested.FullName
    Invoke-Viewer 'skeletal-animation-subdir' 0 @('--animation', $subdirModel, $unicodeCube, $shaderRoot) $switchExe

    $blendSkin = @'
SkinningType: "Blend"
        Indexes: *4 { a: 0,1,2,3 }
        BlendWeights: *4 { a: 0,0,0,0 }
'@
    $blendModel = (Get-Content -LiteralPath $animationModel -Raw).Replace('SkinningType: "Linear"', $blendSkin)
    $zeroBlendPath = Join-Path $subdirRig.FullName 'model-blend-zero.fbx'
    [IO.File]::WriteAllText($zeroBlendPath, $blendModel)
    Invoke-Viewer 'skeletal-animation-blend-zero' 0 @('--animation', $zeroBlendPath, $unicodeCube, $shaderRoot) $switchExe

    $nonzeroBlend = $blendModel.Replace('BlendWeights: *4 { a: 0,0,0,0 }', 'BlendWeights: *4 { a: 0,0,0,0.5 }')
    $nonzeroBlendPath = Write-TestFbx 'model-blend-nonzero' $nonzeroBlend
    $nonzeroBlend = Read-TestInspection 'skeletal-animation-blend-nonzero' $nonzeroBlendPath
    if ($nonzeroBlend.status -ne 'ready' -or $nonzeroBlend.triangle_count -ne 2 -or
        -not ($nonzeroBlend.warnings -like '*Blend with zero dual-quaternion weights*')) {
        throw 'A nonzero Blend skin must remain viewable as a static model with a skinning diagnostic.'
    }
    if ($Vulkan) {
        Invoke-Viewer 'vulkan-unlit' 0 @('--vulkan-unlit', $activeShaderRoot) $switchExe
        Invoke-Viewer 'vulkan-targets' 0 @('--vulkan-targets', $activeShaderRoot) $switchExe
        Invoke-Viewer 'vulkan-hdr' 0 @('--vulkan-hdr', $activeShaderRoot) $switchExe
        Invoke-Viewer 'vulkan-shadows' 0 @('--vulkan-shadows', $unicodeCube, $activeShaderRoot, $materialFbx) $switchExe
        Invoke-Viewer 'vulkan-skinning' 0 @('--vulkan-skinning', $animationModel, $unicodeCube, $activeShaderRoot) $switchExe
        Invoke-Viewer 'vulkan-pack' 0 @('--vulkan-pack', $activeShaderRoot) $switchExe
        if ($VulkanShaderPack) {
            $vkPortablePack = Join-Path $exeDirectory.FullName 'fbxviewer.vulkan.shaderpack'
            Invoke-Viewer 'vulkan-skinning-pack' 0 @('--vulkan-skinning', $animationModel, $unicodeCube, $vkPortablePack) $switchExe
        }
        $vkComputeRoot = Join-Path (Split-Path -Parent $switchExe) 'vulkan-rhi-test'
        if (Test-Path -LiteralPath $vkComputeRoot) {
            Invoke-Viewer 'vulkan-compute' 0 @('--vulkan-compute', $vkComputeRoot) $switchExe
        }
    }
}

$solid = Get-ForegroundCount $solidPng
$wire = Get-ForegroundCount $wirePng
$transformed = Get-ForegroundCount $transformsPng
if ($solid -lt 100 -or $wire -lt 10 -or $wire -ge $solid -or $transformed -lt 100) {
    throw "Unexpected PNG foreground counts: solid=$solid wireframe=$wire transforms=$transformed."
}
Write-Output "FBX smoke passed. PNG samples: solid=$solid wireframe=$wire transforms=$transformed."
Write-Output 'Shader smoke passed. Lit responds to the light and Unlit stays unchanged.'
Write-Output 'PBR smoke passed. Each data map, tangent fallback, and shared UV0 sampling were checked.'
Write-Output 'Shadow smoke passed. Lit and PBR retained ambient lighting with filtered shadows, and the unlit image was unchanged.'
Write-Output 'HDR smoke passed. Studio sky, environment-only lighting and reflections, HDR light intensity and exposure were checked.'
Write-Output 'TGA smoke passed. Uncompressed base-color, RLE normal and RLE grayscale roughness maps matched PNG output.'
Write-Output "Artifacts: $($runDirectory.FullName)"
