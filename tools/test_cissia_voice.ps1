param([switch]$Pro)

$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$launcher = Join-Path $project 'build/Release/play_lipsync.mjs'
$model = Join-Path $project 'models/Cissia-Animations.glb'
$preset = Join-Path $project 'models/cissia-studio-render.cfg'
if (-not (Test-Path -LiteralPath $launcher -PathType Leaf)) {
    throw 'Build compAInion in Release before running the voice test.'
}

$previousKey = $env:FISH_API_KEY
try {
    if ([string]::IsNullOrWhiteSpace($env:FISH_API_KEY)) {
        $keyFile = Join-Path $project 'build/voice-chat/fish.key'
        if (-not (Test-Path -LiteralPath $keyFile -PathType Leaf)) {
            throw 'Set FISH_API_KEY or create build/voice-chat/fish.key to run the voice test.'
        }
        $env:FISH_API_KEY = (Get-Content -LiteralPath $keyFile -Raw).Trim()
    }
    $mode = if ($Pro) { '--fish-test-pro' } else { '--fish-test' }
    & node $launcher $mode --settings $preset $model
    if ($LASTEXITCODE -ne 0) { throw "The Cissia voice test exited with code $LASTEXITCODE." }
} finally {
    $env:FISH_API_KEY = $previousKey
}
