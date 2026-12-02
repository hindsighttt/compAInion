# Watchable demo of mid-speech gestures. Opens its own compAInion window with Cissia, speaks a scripted reply
# through the real Fish Audio and gesture path (no DeepSeek call), and logs when each gesture fires.
# It uses a throwaway controls folder, so your real settings and running session are untouched.
param(
    [string]$Reply = "[surprised] Wait, hold on, you did what, all by yourself, while I was gone? [shy] Okay, that is honestly kind of sweet of you, and now I'm blushing a little, so please don't look at me. [annoyed] But you really should have told me before you did it! [curious] So, what are we doing next?",
    [int]$Seconds = 30,
    [string]$Viewer = '',
    [switch]$NoHold
)
$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$launcher = Join-Path $project 'build/Release/play_lipsync.mjs'
$viewer = if ($Viewer) { (Resolve-Path -LiteralPath $Viewer).Path } else { Join-Path $project 'build/Release/compAInion.exe' }
$model = Join-Path $project 'models/Cissia-Animations.glb'
$preset = Join-Path $project 'models/cissia-studio-render.cfg'
$real = Join-Path $project 'build/voice-chat/controls.cfg'
foreach ($path in $launcher, $viewer, $model, $preset, $real) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing $path. Build compAInion in Release first." }
}

$demo = Join-Path $project 'build/gesture-demo'
Remove-Item -LiteralPath $demo -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $demo | Out-Null
# Start from the real voice settings, then force what the demo needs: buffered replies, emotions, animation
# control, audible volume.
$f = (Get-Content -LiteralPath $real -TotalCount 1).Trim() -split '\s+'
$f[1] = '70'; $f[3] = '1'; $f[17] = '1'; $f[18] = '1'
Set-Content -LiteralPath (Join-Path $demo 'controls.cfg') -Value ($f -join ' ') -Encoding ascii
Set-Content -LiteralPath (Join-Path $demo 'speech-gestures.txt') -Value 'on' -Encoding ascii
Set-Content -LiteralPath (Join-Path $demo 'hold-gestures.txt') -Value ($(if ($NoHold) { 'off' } else { 'on' })) -Encoding ascii
Set-Content -LiteralPath (Join-Path $demo 'duck-apps.txt') -Value 'off' -Encoding ascii
$voice = $f[15]

$key = $env:FISH_API_KEY
if ([string]::IsNullOrWhiteSpace($key)) {
    $keyFile = Join-Path $project 'build/voice-chat/fish.key'
    if (-not (Test-Path -LiteralPath $keyFile -PathType Leaf)) {
        throw 'Set FISH_API_KEY or create build/voice-chat/fish.key to run the demo.'
    }
    $key = (Get-Content -LiteralPath $keyFile -Raw).Trim()
}

$info = New-Object System.Diagnostics.ProcessStartInfo
$info.FileName = 'node'
$info.Arguments = "`"$launcher`" --deepseek-chat --settings `"$preset`" --voice-controls `"$demo`" `"$model`""
$info.UseShellExecute = $false
$info.RedirectStandardInput = $true
$info.RedirectStandardOutput = $true
$info.EnvironmentVariables['FISH_API_KEY'] = $key
$info.EnvironmentVariables['DEEPSEEK_API_KEY'] = 'demo-not-used'
$info.EnvironmentVariables['WAIFU_DEMO_REPLY'] = $Reply
$info.EnvironmentVariables['WAIFU_VIEWER_EXECUTABLE'] = $viewer
$chat = [System.Diagnostics.Process]::Start($info)
try {
    # Give the demo window time to load Cissia and publish her animation list.
    $deadline = (Get-Date).AddSeconds(20)
    while (-not (Test-Path (Join-Path $demo 'animations.txt')) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 300 }
    if (-not (Test-Path (Join-Path $demo 'animations.txt'))) { throw 'The demo window did not start.' }
    Start-Sleep -Seconds 2
    $command = @{ text = 'demo'; replyDelayMs = 0; bufferReply = $true; fishModel = [int]$f[12]; fishQuality = [int]$f[13]
        fishSpeed = [double]$f[14]; fishVoiceReference = $voice; emotions = $true; animationControl = $true } | ConvertTo-Json -Compress
    # Raw bytes: StandardInput's writer can prepend a byte-order mark that breaks the JSON line.
    $bytes = (New-Object System.Text.UTF8Encoding($false)).GetBytes($command + "`n")
    $chat.StandardInput.BaseStream.Write($bytes, 0, $bytes.Length)
    $chat.StandardInput.BaseStream.Flush()
    $start = Get-Date
    $requestFile = Join-Path $demo 'animation-request.txt'
    $lastRequest = (Get-Content -LiteralPath $requestFile -ErrorAction SilentlyContinue)
    $lastStatus = ''
    $lastClip = ''
    $readLine = $chat.StandardOutput.ReadLineAsync()
    $done = $false
    while (-not $done -and ((Get-Date) - $start).TotalSeconds -lt $Seconds) {
        Start-Sleep -Milliseconds 100
        $t = '{0,5:N1}s' -f ((Get-Date) - $start).TotalSeconds
        $status = Get-Content -LiteralPath (Join-Path $demo 'status.txt') -TotalCount 1 -ErrorAction SilentlyContinue
        if ($status -and $status -ne $lastStatus) { "$t status: $status"; $lastStatus = $status }
        $request = Get-Content -LiteralPath $requestFile -ErrorAction SilentlyContinue
        $window = Get-CimInstance Win32_Process -Filter "Name = 'compAInion.exe'" | Where-Object { $_.CommandLine -match 'gesture-demo' } | Select-Object -First 1
        if ($window) {
            $title = (Get-Process -Id $window.ProcessId -ErrorAction SilentlyContinue).MainWindowTitle
            $clip = ($title -split ' \| ')[2]
            if ($clip -and $clip -ne $lastClip) { "$t   clip playing: $clip"; $lastClip = $clip }
        }
        if ($request -and $request -ne $lastRequest) { "$t GESTURE: $(($request -split ' ', 2)[1])"; $lastRequest = $request }
        if ($readLine.IsCompleted) {
            $line = $readLine.Result
            if ($line -match '"done"') { $done = $true } elseif ($line -match '"error"') { throw $line }
            else { $readLine = $chat.StandardOutput.ReadLineAsync() }
        }
    }
    Start-Sleep -Seconds 3
    'Demo finished.'
} finally {
    $chat.StandardInput.Close()
    if (-not $chat.WaitForExit(5000)) { $chat.Kill() }
}
