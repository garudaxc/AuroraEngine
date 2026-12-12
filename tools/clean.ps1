$ErrorActionPreference = 'Stop'
$repoRoot = (Get-Item -LiteralPath (Join-Path $PSScriptRoot '..')).FullName
$rootPrefix = $repoRoot.TrimEnd('\') + '\'
$failed = $false

function Assert-NotReparsePoint($Item) {
    if ($Item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Refusing to clean a reparse point: $($Item.FullName)"
    }
}

function Get-BuildItem([string]$RelativePath) {
    $target = [IO.Path]::GetFullPath((Join-Path $repoRoot $RelativePath))
    if (!$target.StartsWith($rootPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Path is outside the repository: $target"
    }

    $path = $repoRoot
    foreach ($part in $target.Substring($rootPrefix.Length).Split('\')) {
        $path = Join-Path $path $part
        try {
            $item = Get-Item -LiteralPath $path -Force
        }
        catch [System.Management.Automation.ItemNotFoundException] {
            return
        }
        Assert-NotReparsePoint $item
    }
    return $item
}

function Remove-BuildItem([string]$RelativePath, [string[]]$GeneratedNames) {
    try {
        $item = Get-BuildItem $RelativePath
        if (!$item) {
            return
        }
        if ($GeneratedNames) {
            foreach ($child in Get-ChildItem -LiteralPath $item.FullName -Force) {
                if ($child.Name -in $GeneratedNames) {
                    Remove-BuildItem "$RelativePath\$($child.Name)"
                }
            }
            return
        }
        if ($item.PSIsContainer) {
            $directories = [Collections.Generic.Stack[string]]::new()
            $directories.Push($item.FullName)
            while ($directories.Count) {
                $directory = $directories.Pop()
                foreach ($child in Get-ChildItem -LiteralPath $directory -Force) {
                    Assert-NotReparsePoint $child
                    if ($child.PSIsContainer) {
                        $directories.Push($child.FullName)
                    }
                }
            }
            Remove-Item -LiteralPath $item.FullName -Recurse -Force
        }
        else {
            Remove-Item -LiteralPath $item.FullName -Force
        }
        Write-Output "Removed $RelativePath"
    }
    catch {
        [Console]::Error.WriteLine("Could not clean '$RelativePath': $($_.Exception.Message)")
        $script:failed = $true
    }
}

@(
    'intermediate\windows\Debug', 'intermediate\windows\Release', 'intermediate\android'
    'android\.gradle', 'android\.cxx', 'android\.externalNativeBuild'
    'android\app\.cxx', 'android\app\.externalNativeBuild'
) | ForEach-Object { Remove-BuildItem $_ }

foreach ($directory in 'android\build', 'android\app\build') {
    foreach ($name in 'generated', 'intermediates', 'tmp') {
        Remove-BuildItem "$directory\$name"
    }
}

# Preserve artifacts and reports in the old build trees.
$targets = @(
    'engine', 'ufbx', 'OpenGLTest', 'SampleDX11', 'ShaderSystemTest'
    'FBXViewer', 'FBXViewerSwitchTest', 'ShaderPackDX11', 'FBXViewerPublish'
)
$generatedFiles = @(
    'CMakeCache.txt', 'CMakeFiles', 'cmake_install.cmake', 'compile_commands.json'
    'build.ninja', 'rules.ninja', '.ninja_deps', '.ninja_log', 'Makefile'
    'AuroraEngine.sln', 'ALL_BUILD.vcxproj', 'ALL_BUILD.vcxproj.filters'
    'ZERO_CHECK.proj', 'ZERO_CHECK.proj.filters', 'ZERO_CHECK.vcxproj', 'ZERO_CHECK.vcxproj.filters'
)
foreach ($target in $targets) {
    $generatedFiles += "$target.dir", "$target.vcxproj", "$target.vcxproj.filters"
}
$linkFiles = foreach ($target in $targets) {
    foreach ($extension in 'lib', 'exp', 'ilk', 'pdb') {
        "$target.$extension"
    }
}

foreach ($directory in 'build', 'build\dx11', 'build\fbxviewer', 'intermediate', 'source\build') {
    Remove-BuildItem $directory ($generatedFiles + $linkFiles)
    foreach ($config in 'Debug', 'Release', 'RelWithDebInfo', 'MinSizeRel') {
        Remove-BuildItem "$directory\$config" $linkFiles
        Remove-BuildItem "$directory\x64\$config" @('ALL_BUILD', 'ZERO_CHECK', 'FBXViewerPublish')
    }
}

Remove-BuildItem 'tools\androidTest' @(
    'CMakeCache.txt', 'CMakeFiles', 'cmake_install.cmake', 'compile_commands.json'
    'build.ninja', 'rules.ninja', '.ninja_deps', '.ninja_log'
)

if ($failed) {
    exit 1
}
Write-Output 'Project build files cleaned.'
