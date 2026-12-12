[CmdletBinding(DefaultParameterSetName = 'Verify')]
param(
    [Parameter(ParameterSetName = 'Verify')]
    [string]$Viewer,
    [Parameter(ParameterSetName = 'Verify')]
    [string]$Model,
    [Parameter(ParameterSetName = 'Verify')]
    [ValidateSet('dx11', 'vulkan')]
    [string]$Renderer = 'dx11',
    [Parameter(Mandatory, ParameterSetName = 'Request')]
    [ValidatePattern('^[A-Za-z0-9_.-]{1,200}$')]
    [string]$PipeName,
    [Parameter(Mandatory, ParameterSetName = 'Request')]
    [string]$Command,
    [Parameter(ParameterSetName = 'Request')]
    [hashtable]$Parameters = @{},
    [ValidateRange(1, 120000)]
    [int]$TimeoutMs = 35000
)

$ErrorActionPreference = 'Stop'

function Invoke-PipeRequest([string]$Name, [string]$Operation, [hashtable]$Arguments, [int]$DeadlineMs) {
    $encoding = [System.Text.UTF8Encoding]::new($false, $true)
    $stream = [System.IO.Pipes.NamedPipeClientStream]::new('.', $Name,
        [System.IO.Pipes.PipeDirection]::InOut, [System.IO.Pipes.PipeOptions]::Asynchronous)
    $timer = [System.Diagnostics.Stopwatch]::StartNew()
    try {
        $stream.Connect($DeadlineMs)
        $request = @{ command = $Operation; params = $Arguments } | ConvertTo-Json -Depth 8 -Compress
        $bytes = $encoding.GetBytes($request + "`n")
        $sendDeadline = [System.Threading.CancellationTokenSource]::new(
            [Math]::Max(1, [int]($DeadlineMs - $timer.ElapsedMilliseconds)))
        try {
            [void]$stream.WriteAsync($bytes, 0, $bytes.Length, $sendDeadline.Token).GetAwaiter().GetResult()
        } finally {
            $sendDeadline.Dispose()
        }

        $reader = [System.IO.StreamReader]::new($stream, $encoding, $false, 4096, $true)
        try {
            $read = $reader.ReadLineAsync()
            if (!$read.Wait([Math]::Max(1, [int]($DeadlineMs - $timer.ElapsedMilliseconds)))) {
                throw [System.TimeoutException]::new("Timed out waiting for the '$Operation' reply.")
            }
            $line = $read.GetAwaiter().GetResult()
            if ($null -eq $line) {
                throw "Pipe '$Name' closed before replying to '$Operation'."
            }
            return ($line | ConvertFrom-Json)
        } finally {
            $reader.Dispose()
        }
    } finally {
        $stream.Dispose()
    }
}

function Assert-PipeState($Reply, [string]$Stage, $ExpectedModel, [string]$ExpectedMode) {
    if ($Reply.ok -ne $true) {
        throw "${Stage}: $($Reply.error.code) $($Reply.error.message)"
    }
    if (($null -eq $Reply.result.model_path) -ne ($null -eq $ExpectedModel) -or
        ![StringComparer]::OrdinalIgnoreCase.Equals($Reply.result.model_path, $ExpectedModel) -or
        $Reply.result.wireframe -cne $ExpectedMode) {
        throw "${Stage}: expected model '$ExpectedModel' and wireframe '$ExpectedMode'. Got $($Reply.result | ConvertTo-Json -Compress)."
    }
}

function Assert-PipeError($Reply, [string]$Stage, [string]$ExpectedCode) {
    if ($Reply.ok -ne $false -or $Reply.error.code -cne $ExpectedCode) {
        throw "${Stage}: expected error '$ExpectedCode'. Got $($Reply | ConvertTo-Json -Depth 8 -Compress)."
    }
}

if ($PSCmdlet.ParameterSetName -eq 'Request') {
    $reply = Invoke-PipeRequest $PipeName $Command $Parameters $TimeoutMs
    $reply | ConvertTo-Json -Depth 8 -Compress
    if ($reply.ok -ne $true) { exit 1 }
    return
}

if (!('FbxViewerVerificationWindow' -as [type])) {
    Add-Type @'
using System;
using System.Runtime.InteropServices;

public static class FbxViewerVerificationWindow
{
    [DllImport("user32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern IntPtr FindWindowExW(IntPtr parent, IntPtr after, string windowClass, string title);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr window, out uint processId);

    [DllImport("user32.dll", ExactSpelling = true)]
    private static extern bool PostMessageW(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);

    private static IntPtr Find(int processId, string title)
    {
        IntPtr window = IntPtr.Zero;
        while ((window = FindWindowExW(IntPtr.Zero, window, "Aurora Engine", title)) != IntPtr.Zero)
        {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner == processId)
                return window;
        }
        return IntPtr.Zero;
    }

    public static bool Close(int processId, string title)
    {
        IntPtr window = Find(processId, title);
        return window != IntPtr.Zero && PostMessageW(window, 0x0010, IntPtr.Zero, IntPtr.Zero);
    }

    public static bool Resize(int processId, string title)
    {
        IntPtr window = Find(processId, title);
        const uint noMoveOrActivation = 0x0016;
        return window != IntPtr.Zero && SetWindowPos(window, IntPtr.Zero, 0, 0, 940, 625, noMoveOrActivation);
    }
}
'@
}

if (!$Viewer) { $Viewer = Join-Path $PSScriptRoot '../Binaries/FBXViewer/Release/FBXViewer.exe' }
if (!$Model) { $Model = Join-Path $PSScriptRoot '../tests/assets/fbx/cube.fbx' }
$viewerPath = (Resolve-Path -LiteralPath $Viewer).ProviderPath
$modelPath = (Resolve-Path -LiteralPath $Model).ProviderPath
$name = 'GaEngine.FBXViewer.' + [Guid]::NewGuid().ToString('N')
$title = if ($Renderer -eq 'vulkan') { 'FBXViewer [Vulkan]' } else { 'FBXViewer' }
$startInfo = [System.Diagnostics.ProcessStartInfo]::new($viewerPath, "--renderer $Renderer --ipc-pipe $name")
$startInfo.WorkingDirectory = Split-Path -Parent $viewerPath
$startInfo.UseShellExecute = $false
$startInfo.CreateNoWindow = $true
$startInfo.RedirectStandardError = $true
$startInfo.RedirectStandardOutput = $true
$process = [System.Diagnostics.Process]::Start($startInfo)
$diagnostics = $process.StandardError.ReadToEndAsync()
$stdout = $process.StandardOutput.ReadToEndAsync()
try {
    $startupTimer = [System.Diagnostics.Stopwatch]::StartNew()
    $initial = $null
    $lastError = $null
    while ($startupTimer.ElapsedMilliseconds -lt $TimeoutMs) {
        if ($process.HasExited) {
            throw "FBXViewer exited before IPC was ready (code $($process.ExitCode)). $($diagnostics.GetAwaiter().GetResult())"
        }
        try {
            $attemptMs = [Math]::Min(500, [int]($TimeoutMs - $startupTimer.ElapsedMilliseconds))
            $initial = Invoke-PipeRequest $name get_state @{} ([Math]::Max(1, $attemptMs))
            if ($initial.ok -eq $true) { break }
            $lastError = $initial.error.message
        } catch {
            $lastError = $_.Exception.Message
        }
    }
    if ($initial.ok -ne $true) {
        throw "FBXViewer IPC was not ready within $TimeoutMs ms. $lastError"
    }

    Assert-PipeState $initial 'Initial state' $null off
    Assert-PipeState (Invoke-PipeRequest $name get_state @{} $TimeoutMs) 'Reconnected state' $null off
    Assert-PipeState (Invoke-PipeRequest $name open_model @{ path = $modelPath } $TimeoutMs) 'Open model' $modelPath off

    $missing = Join-Path (Split-Path -Parent $modelPath) ($name + '.fbx')
    if ($Renderer -eq 'vulkan') {
        if (![FbxViewerVerificationWindow]::Resize($process.Id, $title)) {
            throw 'Could not resize the Vulkan Viewer.'
        }
        Assert-PipeState (Invoke-PipeRequest $name open_model @{ path = $modelPath } $TimeoutMs) 'Reopen after resize' $modelPath off
        Assert-PipeError (Invoke-PipeRequest $name open_model @{ path = $missing } $TimeoutMs) 'Open missing model' 'model_load_failed'
    } else {
        foreach ($mode in 'off', 'overlay', 'only') {
            Assert-PipeState (Invoke-PipeRequest $name set_wireframe @{ mode = $mode } $TimeoutMs) "Set wireframe $mode" $modelPath $mode
            Assert-PipeState (Invoke-PipeRequest $name get_state @{} $TimeoutMs) "Read wireframe $mode" $modelPath $mode
        }
        Assert-PipeError (Invoke-PipeRequest $name open_model @{ path = $missing } $TimeoutMs) 'Open missing model' 'model_load_failed'
        Assert-PipeState (Invoke-PipeRequest $name get_state @{} $TimeoutMs) 'State after failed open' $modelPath only
        Assert-PipeError (Invoke-PipeRequest $name set_wireframe @{ mode = 'invalid' } $TimeoutMs) 'Set invalid wireframe' 'invalid_mode'
        Assert-PipeState (Invoke-PipeRequest $name get_state @{} $TimeoutMs) 'State after invalid mode' $modelPath only
        Assert-PipeState (Invoke-PipeRequest $name set_wireframe @{ mode = 'off' } $TimeoutMs) 'Turn wireframe off' $modelPath off
    }
    Assert-PipeState (Invoke-PipeRequest $name get_state @{} $TimeoutMs) 'Final state' $modelPath off

    if (![FbxViewerVerificationWindow]::Close($process.Id, $title) -or !$process.WaitForExit(5000)) {
        throw 'FBXViewer did not close normally.'
    }
    if ($process.ExitCode -ne 0) {
        throw "FBXViewer exited with code $($process.ExitCode). $($diagnostics.GetAwaiter().GetResult())"
    }
    $output = $stdout.GetAwaiter().GetResult() + $diagnostics.GetAwaiter().GetResult()
    if ($Renderer -eq 'vulkan' -and $output -match 'Validation Error') {
        throw "Vulkan validation failed. $output"
    }
    $closedPipe = [System.IO.Pipes.NamedPipeClientStream]::new('.', $name, [System.IO.Pipes.PipeDirection]::InOut)
    try {
        $closedPipe.Connect(100)
        throw 'The IPC pipe still accepted connections after FBXViewer exited.'
    } catch [System.TimeoutException] {
        # The pipe is gone.
    } finally {
        $closedPipe.Dispose()
    }
    Write-Output 'FBXViewer named pipe verification passed.'
} finally {
    if (!$process.HasExited) {
        if (![FbxViewerVerificationWindow]::Close($process.Id, $title) -or !$process.WaitForExit(2000)) {
            if (!$process.HasExited) { $process.Kill() }
            [void]$process.WaitForExit(5000)
        }
    }
    $process.Dispose()
}
