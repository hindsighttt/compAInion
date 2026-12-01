param([switch]$Pro)

$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$launcher = Join-Path $project 'build/Release/play_lipsync.mjs'
$model = Join-Path $project 'models/Cissia-Animations.glb'
$preset = Join-Path $project 'models/cissia-studio-render.cfg'
if (-not (Test-Path -LiteralPath $launcher -PathType Leaf)) {
    throw 'Build WaifuAI in Release before running the voice test.'
}

$previousKey = $env:FISH_API_KEY
try {
    if ([string]::IsNullOrWhiteSpace($env:FISH_API_KEY)) {
        $readme = Get-Content -LiteralPath (Join-Path $project 'README.md') -Raw
        $keyEntry = [regex]::Match($readme, '(?m)^Fish Audio test API key is `([^`\r\n]+)`\.')
        if (-not $keyEntry.Success) { throw 'Set FISH_API_KEY to run the voice test.' }
        $env:FISH_API_KEY = $keyEntry.Groups[1].Value
    }
    $mode = if ($Pro) { '--fish-test-pro' } else { '--fish-test' }
    & node $launcher $mode --settings $preset $model
    if ($LASTEXITCODE -ne 0) { throw "The Cissia voice test exited with code $LASTEXITCODE." }
} finally {
    $env:FISH_API_KEY = $previousKey
}
