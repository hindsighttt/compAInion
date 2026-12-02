# One-time setup for compAInion voice chat: checks Python and Node.js, installs local speech-to-text,
# saves the DeepSeek and Fish Audio keys to ignored files, and offers a desktop shortcut.
param([switch]$SkipShortcut)

$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$voice = Join-Path $project 'build/voice-chat'
$exe = Join-Path $project 'build/Release/compAInion.exe'

function Step($text) { Write-Host ''; Write-Host "== $text" -ForegroundColor Cyan }
function Fail($text) { Write-Host ''; Write-Host $text -ForegroundColor Red; exit 1 }

function Get-Version($command) {
    try {
        $output = & $command --version 2>&1 | Select-Object -First 1
        if ("$output" -match '(\d+)\.(\d+)') { return [version]"$($Matches[1]).$($Matches[2])" }
    } catch { }
    return $null
}

Step 'Checking Python and Node.js'
$python = Get-Version 'python'
if (-not $python -or $python -lt [version]'3.10') {
    Fail ('Python 3.10 or newer is required. Install it from https://www.python.org/downloads/windows/ ' +
          '(tick "Add python.exe to PATH"), then run Setup.cmd again.')
}
Write-Host "Python $python found."
$node = Get-Version 'node'
if (-not $node -or $node -lt [version]'20.0') {
    Fail 'Node.js 20 or newer is required. Install the LTS version from https://nodejs.org, then run Setup.cmd again.'
}
Write-Host "Node.js $node found."
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { Fail "Missing $exe. Extract the whole compAInion folder." }

Step 'Installing local speech-to-text (about 650 MB, first run only)'
& (Join-Path $PSScriptRoot 'setup_speech_to_text.ps1') -Engine parakeet
if (-not $?) { Fail 'Speech-to-text setup failed. Check your internet connection and run Setup.cmd again.' }

Step 'API keys'
New-Item -ItemType Directory -Force $voice | Out-Null
$keys = @(
    @{ Name = 'DeepSeek'; File = 'deepseek.key'; Variable = 'DEEPSEEK_API_KEY'; Url = 'https://platform.deepseek.com/api_keys' },
    @{ Name = 'Fish Audio'; File = 'fish.key'; Variable = 'FISH_API_KEY'; Url = 'https://fish.audio/app/api-keys/' }
)
foreach ($key in $keys) {
    $path = Join-Path $voice $key.File
    $fromEnvironment = [Environment]::GetEnvironmentVariable($key.Variable)
    if (-not [string]::IsNullOrWhiteSpace($fromEnvironment)) {
        Write-Host "$($key.Name): using the $($key.Variable) environment variable."
        continue
    }
    if ((Test-Path -LiteralPath $path -PathType Leaf) -and (Get-Content -LiteralPath $path -Raw).Trim()) {
        Write-Host "$($key.Name): key already saved."
        continue
    }
    Write-Host "$($key.Name) key (get one at $($key.Url))"
    $secure = Read-Host -AsSecureString "Paste your $($key.Name) API key"
    $value = [Runtime.InteropServices.Marshal]::PtrToStringBSTR([Runtime.InteropServices.Marshal]::SecureStringToBSTR($secure)).Trim()
    if (-not $value) { Fail "No $($key.Name) key entered. Run Setup.cmd again when you have one." }
    Set-Content -LiteralPath $path -Value $value -Encoding ascii -NoNewline
    Write-Host "$($key.Name): saved to build\voice-chat\$($key.File) (never shared or committed)."
}

if (-not $SkipShortcut) {
    Step 'Desktop shortcut'
    $answer = Read-Host 'Add a compAInion shortcut to your desktop? [Y/n]'
    if ($answer -notmatch '^[nN]') {
        $shell = New-Object -ComObject WScript.Shell
        $link = $shell.CreateShortcut((Join-Path ([Environment]::GetFolderPath('Desktop')) 'compAInion.lnk'))
        $link.TargetPath = $exe
        $link.WorkingDirectory = Split-Path -Parent $exe
        $link.Description = 'compAInion'
        $link.Save()
        Write-Host 'Shortcut added.'
    }
}

Step 'Done'
Write-Host 'Start compAInion by double-clicking build\Release\compAInion.exe (or the desktop shortcut).'
Write-Host 'Use "Launch compAInion.cmd" to pick a character first.'
