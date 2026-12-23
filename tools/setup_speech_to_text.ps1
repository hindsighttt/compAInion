param([ValidateSet('all', 'parakeet', 'whisper', 'whisper-base', 'zipformer')][string]$Engine = 'all')

$ErrorActionPreference = 'Stop'
$project = Split-Path -Parent $PSScriptRoot
$venv = Join-Path $project 'build/stt-venv'
$runtime = Join-Path $venv 'Scripts/python.exe'
$models = (New-Item -ItemType Directory -Force (Join-Path $project 'build/stt-models')).FullName
$releases = 'https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models'

function Save-ModelFile($Url, $Destination) {
    $temporary = "$Destination.part"
    & curl.exe --fail --location --silent --show-error --retry 2 --connect-timeout 15 --speed-limit 1024 --speed-time 60 $Url -o $temporary
    if ($LASTEXITCODE -ne 0) { throw "Download failed for $(Split-Path -Leaf $Destination)." }
    Move-Item -LiteralPath $temporary -Destination $Destination -Force
}

function Install-SherpaModel($Name, $Encoder, $Decoder, $Joiner) {
    $target = Join-Path $models $Name
    foreach ($asset in @('tokens.txt', $Encoder, $Decoder, $Joiner)) {
        if (-not (Test-Path -LiteralPath (Join-Path $target $asset) -PathType Leaf)) {
            $archive = Join-Path $models "$Name.tar.bz2"
            Save-ModelFile "$releases/$Name.tar.bz2" $archive
            & $runtime -m tarfile --filter data -e $archive $models
            if ($LASTEXITCODE -ne 0) { throw "Could not extract $Name." }
            Remove-Item -LiteralPath $archive
            return
        }
    }
}

function Install-WhisperModel($Name, $Repository, $Assets) {
    $target = (New-Item -ItemType Directory -Force (Join-Path $models $Name)).FullName
    foreach ($asset in $Assets) {
        $path = Join-Path $target $asset
        if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or (Get-Item -LiteralPath $path).Length -eq 0) {
            Save-ModelFile "https://huggingface.co/$Repository/resolve/main/$asset" $path
        }
    }
}

if (-not (Test-Path -LiteralPath $runtime)) {
    & python -m venv $venv
    if ($LASTEXITCODE -ne 0) { throw 'Could not create the speech-to-text Python environment.' }
}
& $runtime -m pip install --disable-pip-version-check 'faster-whisper==1.2.1' 'sherpa-onnx>=1.12,<2' 'sounddevice>=0.5,<1' 'comtypes>=1.4,<2'
if ($LASTEXITCODE -ne 0) { throw 'Could not install the speech-to-text dependencies.' }
# The DirectML build replaces the plain ONNX Runtime that faster-whisper installs; both use the same folder.
& $runtime -m pip uninstall --yes --quiet onnxruntime
& $runtime -m pip install --disable-pip-version-check --no-deps --force-reinstall 'onnxruntime-directml==1.24.4'
if ($LASTEXITCODE -ne 0) { throw 'Could not install the graphics card support.' }

if ($Engine -in 'parakeet', 'whisper', 'whisper-base', 'all') {
    $vad = Join-Path $models 'silero_vad.onnx'
    if (-not (Test-Path -LiteralPath $vad -PathType Leaf)) { Save-ModelFile "$releases/silero_vad.onnx" $vad }
}
if ($Engine -in 'parakeet', 'all') {
    Install-SherpaModel 'sherpa-onnx-nemo-parakeet-tdt-0.6b-v3-int8' 'encoder.int8.onnx' 'decoder.int8.onnx' 'joiner.int8.onnx'
}
if ($Engine -in 'zipformer', 'all') {
    Install-SherpaModel 'sherpa-onnx-streaming-zipformer-en-20M-2023-02-17' 'encoder-epoch-99-avg-1.int8.onnx' 'decoder-epoch-99-avg-1.onnx' 'joiner-epoch-99-avg-1.int8.onnx'
}
if ($Engine -in 'whisper', 'all') {
    Install-WhisperModel 'whisper-turbo' 'mobiuslabsgmbh/faster-whisper-large-v3-turbo' @('config.json', 'preprocessor_config.json', 'tokenizer.json', 'vocabulary.json', 'model.bin')
}
if ($Engine -in 'whisper-base', 'all') {
    Install-WhisperModel 'whisper-base' 'Systran/faster-whisper-base' @('config.json', 'tokenizer.json', 'vocabulary.txt', 'model.bin')
}
