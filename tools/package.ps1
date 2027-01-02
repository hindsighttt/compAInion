# Builds the compAInion installer (src/setup): one per-user setup program that carries its own Python, Node.js and
# FFmpeg, so the person installing it needs nothing else. The speech model is downloaded on first run.
#
#   .\tools\package.ps1 -Version 1.0.0
#
# Output: build\package\compAInion-Setup-<version>.exe (and the staged folder in build\package\stage).
# With -Website also build\package\website\compAInion-Setup-<version>.exe. Its program has a part that isn't in this
# repository, and one more file makes signing in to a compAInion account required. It belongs in the website's own
# releases, never next to the other one.
# Needs: Visual Studio C++ tools, Python 3 with Jinja2 and pip, and internet access.
param(
    [string]$Version = '0.13.0',
    [switch]$SkipBuild,        # Reuse build\package\cmake from an earlier run.
    [string]$Website,          # The folder with the website version's own part. Also makes the website's installer.
    [string]$AzureSigningMetadata, # Opt in to signing with an Azure Artifact Signing metadata JSON file.
    [string]$SignToolPath,
    [string]$ArtifactSigningDlibPath
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$project = Split-Path -Parent $PSScriptRoot
$work = Join-Path $project 'build/package'
$stage = Join-Path $work 'stage'
$cache = Join-Path $work 'downloads'
$pythonVersion = '3.12.8'
$nodeVersion = '22.24.0'
# From a build made on the last day of a month: FFmpeg-Builds keeps those for years, and the others for two weeks.
$ffmpegBuild = 'autobuild-2026-11-30-12-45'
$ffmpegName = 'ffmpeg-n8.1.3-1018-g945159fc5b-win64-lgpl-8.1.zip'
# Every download has to match, so the same version of compAInion always ships the same files. When updating one, take
# the new hash from its publisher: nodejs.org/dist/v<version>/SHASUMS256.txt, or the file's digest on GitHub.
$hashes = @{
    "python-$pythonVersion-embed-amd64.zip" = '8d3f33be9eb810f23c102f08475af2854e50484b8e4e06275e937be61ce3d2fb'
    "node-v$nodeVersion-win-x64.zip" = '4263b6f719b291ceec663d4416100e745429f3981e76eb97d362409e635e3366'
    $ffmpegName = 'a38f0e8a61686838186ac51e7b81afe3e23a5950b5e9346b38114689da8e02bc'
}

function Step($text) { Write-Host ''; Write-Host "== $text" -ForegroundColor Cyan }
function Get-File($url, $name) {
    New-Item -ItemType Directory -Force $cache | Out-Null
    $path = Join-Path $cache $name
    if (-not (Test-Path -LiteralPath $path)) {
        Write-Host "Downloading $name"
        Invoke-WebRequest -Uri $url -OutFile "$path.part" -UseBasicParsing
        Move-Item "$path.part" $path
    }
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash
    if ($hash -ne $hashes[$name]) {
        Remove-Item -LiteralPath $path # So the next run downloads it again.
        throw "$name is not the expected file. Its SHA-256 is $hash."
    }
    return $path
}
function Find-Cmake {
    $vs = Get-ChildItem "${env:ProgramFiles}\Microsoft Visual Studio\*\*\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -First 1
    if ($vs) { return $vs.FullName }
    return (Get-Command cmake -ErrorAction Stop).Source
}

# Every program and library in a folder, whatever it is called: Smart App Control checks each one that gets loaded.
function Get-Binaries($folder) {
    Get-ChildItem -LiteralPath $folder -Recurse -File | Where-Object {
        $stream = [IO.File]::OpenRead($_.FullName)
        try { $stream.ReadByte() -eq 0x4D -and $stream.ReadByte() -eq 0x5A } finally { $stream.Dispose() }
    }
}
# The ones without a signature of their own. A damaged or untrusted one stops the packaging.
function Get-UnsignedBinaries($folder) {
    foreach ($file in Get-Binaries $folder) {
        $signature = Get-AuthenticodeSignature -LiteralPath $file.FullName
        if ($signature.Status -eq 'NotSigned' -or ($signature.Status -eq 'Valid' -and $signature.SignatureType -ne 'Authenticode')) { $file.FullName }
        elseif ($signature.Status -ne 'Valid') { throw "$($file.FullName) has a bad signature: $($signature.Status)." }
    }
}
# Programs and libraries in the Python packages that compAInion never loads.
function Remove-UnusedBinaries($packages) {
    foreach ($folder in 'bin', 'Scripts') { # pip's launchers, and second copies of sherpa-onnx's libraries.
        $path = Join-Path $packages $folder
        if (Test-Path -LiteralPath $path) { Remove-Item -Recurse -Force -LiteralPath $path }
    }
    Get-ChildItem (Join-Path $packages '_sounddevice_data/portaudio-binaries') -Filter '*.dll' |
        Where-Object { $_.Name -ne 'libportaudio64bit.dll' } | Remove-Item -Force
    Get-ChildItem (Join-Path $packages 'numpy/_core') -Filter '*_tests.*.pyd' | Remove-Item -Force
}

function Sign-ReleaseFile([string[]]$path) {
    & $SignToolPath sign /fd SHA256 /tr 'http://timestamp.acs.microsoft.com/' /td SHA256 /dlib $ArtifactSigningDlibPath /dmdf $AzureSigningMetadata $path
    if ($LASTEXITCODE -ne 0) { throw "Signing failed for $path (SignTool exit $LASTEXITCODE)." }
    & $SignToolPath verify /pa /v /tw $path
    if ($LASTEXITCODE -ne 0) { throw "Signature verification failed for $path (SignTool exit $LASTEXITCODE)." }
}

if ($AzureSigningMetadata) {
    $AzureSigningMetadata = (Resolve-Path -LiteralPath $AzureSigningMetadata).Path
    $metadata = Get-Content -Raw -LiteralPath $AzureSigningMetadata | ConvertFrom-Json
    foreach ($field in 'Endpoint', 'CodeSigningAccountName', 'CertificateProfileName') {
        if ($metadata.$field -isnot [string] -or [string]::IsNullOrWhiteSpace($metadata.$field)) {
            throw "Azure signing metadata must include a nonempty $field."
        }
    }
    if (-not $SignToolPath) {
        $sdkBin = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits/10/bin'
        $SignToolPath = Get-ChildItem -LiteralPath $sdkBin -Directory -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -match '^10\.0\.\d+\.\d+$' } |
            Sort-Object { [version]$_.Name } -Descending |
            ForEach-Object { Join-Path $_.FullName 'x64/signtool.exe' } |
            Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } |
            Select-Object -First 1
    }
    if (-not $ArtifactSigningDlibPath) {
        $client = Join-Path $env:ProgramFiles 'Microsoft/ArtifactSigningClientTools'
        $ArtifactSigningDlibPath = @('bin/Azure.CodeSigning.Dlib.dll', 'bin/x64/Azure.CodeSigning.Dlib.dll') |
            ForEach-Object { Join-Path $client $_ } |
            Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } |
            Select-Object -First 1
    }
    if (-not $SignToolPath -or -not (Test-Path -LiteralPath $SignToolPath -PathType Leaf)) {
        throw 'Install Windows SDK SignTool (x64) or pass -SignToolPath.'
    }
    if (-not $ArtifactSigningDlibPath -or -not (Test-Path -LiteralPath $ArtifactSigningDlibPath -PathType Leaf)) {
        throw 'Install Azure Artifact Signing Client Tools (x64) or pass -ArtifactSigningDlibPath.'
    }
    $SignToolPath = (Resolve-Path -LiteralPath $SignToolPath).Path
    $ArtifactSigningDlibPath = (Resolve-Path -LiteralPath $ArtifactSigningDlibPath).Path
} elseif ($SignToolPath -or $ArtifactSigningDlibPath) {
    throw 'Signing tool paths require -AzureSigningMetadata.'
}

if ($Website) {
    $Website = (Resolve-Path -LiteralPath $Website).Path -replace '\\', '/'
    if (-not (Test-Path -LiteralPath "$Website/website.cmake")) { throw "$Website has no website.cmake." }
}

# Setup compares versions to tell an update from a repair, so the program and its installer have to agree.
$built = [regex]::Match((Get-Content -Raw (Join-Path $project 'CMakeLists.txt')), 'project\([^)]*VERSION\s+([\d.]+)').Groups[1].Value
if ($built -ne $Version) { throw "CMakeLists.txt says version $built, not $Version." }

# Without the sample a new install cannot start.
foreach ($asset in 'assets/CesiumMan.glb', 'assets/fonts/InterVariable.ttf') {
    if (-not (Test-Path -LiteralPath (Join-Path $project $asset))) { throw "Missing $asset. Copy it in before packaging." }
}
# Her looks aren't in Git either, so a fresh checkout doesn't have them. 0.10.0 shipped without them and couldn't start.
$character = Get-Content -Raw (Join-Path $project 'tools/default-character.json') | ConvertFrom-Json
$looks = $character.looks.file
foreach ($look in $looks) {
    if (-not (Test-Path -LiteralPath (Join-Path $project "models/$look"))) { throw "Missing models/$look. Copy it in before packaging." }
}
# The one model that is packaged: the app's own character. models\ may hold others that aren't ours to share.
$herModel = Join-Path $project "models/$($character.model)"
if (-not (Test-Path -LiteralPath $herModel -PathType Leaf)) { throw "Missing models/$($character.model). Copy it in before packaging." }

# 1. Build compAInion in its own folder, so a running development copy never blocks the link step.
$cmake = Find-Cmake
$out = Join-Path $work 'cmake'
$outWebsite = Join-Path $work 'cmake-website' # Apart, so the two programs can't be mixed up.
if (-not $SkipBuild) {
    Step 'Building compAInion (Release)'
    # Keep the packaged viewer independent of a machine-wide Visual C++ redistributable.
    & $cmake -S $project -B $out '-DWAIFU_WEBSITE_SOURCE=' '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>'
    if ($LASTEXITCODE) { throw 'CMake configure failed.' }
    # The build only adds files here, so anything an earlier version copied would be packaged too.
    $assets = Join-Path $out 'Release/assets'
    if (Test-Path -LiteralPath $assets) { Remove-Item -Recurse -Force -LiteralPath $assets }
    & $cmake --build $out --config Release --parallel --target waifu_viewer waifu_setup waifu_setup_pack
    if ($LASTEXITCODE) { throw 'Build failed.' }
    if ($Website) {
        Step "Building the website's version"
        & $cmake -S $project -B $outWebsite "-DWAIFU_WEBSITE_SOURCE=$Website" '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>'
        if ($LASTEXITCODE) { throw "CMake configure failed for the website's version." }
        & $cmake --build $outWebsite --config Release --parallel --target waifu_viewer
        if ($LASTEXITCODE) { throw "Building the website's version failed." }
    }
}
$release = Join-Path $out 'Release'
if (-not (Test-Path (Join-Path $release 'compAInion.exe'))) { throw "Missing $release\compAInion.exe" }

# 2. Stage the application in the same layout the source checkout uses (build\Release, tools, runtime).
Step 'Staging files'
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
$app = New-Item -ItemType Directory -Force (Join-Path $stage 'build/Release')
# cissia.png is a local placeholder portrait that isn't ours to share.
robocopy $release $app /E /NFL /NDL /NJH /NJS /XF *.lib *.exp *.pdb *.ilk waifu_viewer*.exe *_previous_* cissia.png /XD CMakeFiles | Out-Null
if ($LASTEXITCODE -ge 8) { throw 'Copying the build output failed.' }
$tools = New-Item -ItemType Directory -Force (Join-Path $stage 'tools')
# Only files in Git: the folder may also hold scripts for a character that is still being made.
$tracked = git -C $project ls-files -- 'tools/*'
if ($LASTEXITCODE -or -not $tracked) { throw 'Git could not list the files in tools\. Without them the installer would have no voice chat.' }
$tracked | Where-Object { $_ -notmatch '^tools/.*/' } | ForEach-Object { Get-Item -LiteralPath (Join-Path $project $_) } |
    Where-Object { $_.Extension -in '.py', '.mjs', '.json', '.txt' -and $_.Name -notmatch '^(test_|run_tests|setup_harness|apply_|import_|make_|patch_|merge-|zzz_)' } |
    Copy-Item -Destination $tools
# The phone bridge serves the stage and shader sources from the install folder.
Copy-Item (Join-Path $project 'tools/remote_stage') $tools -Recurse
Copy-Item (Join-Path $project 'shaders') $stage -Recurse
# play_lipsync.mjs imports desktop_agent.mjs, mcp_client.mjs, providers.mjs and shared_files.mjs from its own folder (build\Release) as well.
# voice_chat.py reads the prompt from the install root; the viewer's copy stays in build\Release.
# Her personality is tools\default-personality.txt: a cissia-system-prompt.txt is somebody's own and stays here.
Copy-Item (Join-Path $project 'cissia-operating-prompt.txt') $stage
Remove-Item -LiteralPath (Join-Path $app 'cissia-system-prompt.txt') -ErrorAction SilentlyContinue
Copy-Item -LiteralPath $herModel (New-Item -ItemType Directory -Force (Join-Path $stage 'models'))
Copy-Item (Join-Path $project 'README.md') $stage

# Nothing but the sample may lie next to the art and fonts, such as pictures of an unfinished character.
$extra = Get-ChildItem (Join-Path $app 'assets') -File | Where-Object { $_.Name -notlike 'CesiumMan*' }
if ($extra) { throw "Unexpected files in the staged assets: $($extra.Name -join ', ')" }

foreach ($look in $looks) {
    if (-not (Test-Path -LiteralPath (Join-Path $app "presets/$look"))) { throw "The build has no presets/$look. Package again without -SkipBuild." }
}

# 3. Python: the embeddable distribution plus the pinned packages.
Step "Bundling Python $pythonVersion"
$python = New-Item -ItemType Directory -Force (Join-Path $stage 'runtime/python')
$zip = Get-File "https://www.python.org/ftp/python/$pythonVersion/python-$pythonVersion-embed-amd64.zip" "python-$pythonVersion-embed-amd64.zip"
Expand-Archive -LiteralPath $zip -DestinationPath $python -Force
$short = ($pythonVersion -split '\.')[0..1] -join ''
$shortDotted = ($pythonVersion -split '\.')[0..1] -join '.'
# The _pth file replaces the normal search path: add the tools folder (scripts import each other) and site-packages.
@("python$short.zip", '.', '../../tools', 'Lib/site-packages', 'import site') | Set-Content (Join-Path $python "python$short._pth") -Encoding ascii
$packages = Join-Path $python 'Lib/site-packages'
python -m pip install --disable-pip-version-check --no-compile --only-binary=:all: --platform win_amd64 `
    --python-version $shortDotted --implementation cp --target $packages `
    -r (Join-Path $PSScriptRoot 'requirements-runtime.txt')
if ($LASTEXITCODE) { throw 'Installing the Python packages failed.' }
# Runs Fluid Speech Pro on the graphics card. It needs only numpy; its listed dependencies would add 70 MB.
python -m pip install --disable-pip-version-check --no-compile --only-binary=:all: --platform win_amd64 `
    --python-version $shortDotted --implementation cp --target $packages --no-deps 'onnxruntime-directml==1.24.4'
if ($LASTEXITCODE) { throw 'Installing the graphics card support failed.' }
Remove-UnusedBinaries $packages
# Only scripts in Git are staged, so a new one that wasn't added yet would leave her without a voice.
& (Join-Path $python 'python.exe') -B -c 'import voice_chat, first_start'
if ($LASTEXITCODE) { throw 'The staged voice scripts do not load. Is a new file in tools missing from Git?' }

# 4. Node.js.
Step "Bundling Node.js $nodeVersion"
$nodeZip = Get-File "https://nodejs.org/dist/v$nodeVersion/node-v$nodeVersion-win-x64.zip" "node-v$nodeVersion-win-x64.zip"
$nodeTemp = Join-Path $work 'node-extract'
if (Test-Path $nodeTemp) { Remove-Item -Recurse -Force $nodeTemp }
Expand-Archive -LiteralPath $nodeZip -DestinationPath $nodeTemp
$nodeRoot = Get-ChildItem $nodeTemp -Directory | Select-Object -First 1
$nodeDir = New-Item -ItemType Directory -Force (Join-Path $stage 'runtime/node')
Copy-Item (Join-Path $nodeRoot.FullName 'node.exe') $nodeDir

# 5. FFmpeg (LGPL build: no GPL-only components, so it can ship alongside a program under any license).
Step 'Bundling FFmpeg (LGPL)'
$ffZip = Get-File "https://github.com/BtbN/FFmpeg-Builds/releases/download/$ffmpegBuild/$ffmpegName" $ffmpegName
$ffTemp = Join-Path $work 'ffmpeg-extract'
if (Test-Path $ffTemp) { Remove-Item -Recurse -Force $ffTemp }
Expand-Archive -LiteralPath $ffZip -DestinationPath $ffTemp
$ffRoot = Get-ChildItem $ffTemp -Directory | Select-Object -First 1
Copy-Item (Join-Path $ffRoot.FullName 'bin/ffmpeg.exe') (Join-Path $stage 'runtime')

# 6. Licenses.
Step 'Collecting licenses'
$licenses = New-Item -ItemType Directory -Force (Join-Path $stage 'licenses')
Copy-Item (Join-Path $project 'licenses/THIRD-PARTY-NOTICES.md') $licenses
Copy-Item (Join-Path $nodeRoot.FullName 'LICENSE') (Join-Path $licenses 'node-LICENSE')
Copy-Item (Join-Path $python 'LICENSE.txt') (Join-Path $licenses 'python-LICENSE.txt')
$ffLicense = Get-ChildItem $ffRoot.FullName -Filter 'LICENSE*' | Select-Object -First 1
if (-not $ffLicense) { throw 'The FFmpeg download has no license file; refusing to ship it.' }
Copy-Item $ffLicense.FullName (Join-Path $licenses 'ffmpeg-LICENSE.txt')
$ffInfo = & (Join-Path $stage 'runtime/ffmpeg.exe') -version | Select-Object -First 12
if ($ffInfo -match '--enable-(gpl|nonfree)') { throw 'This FFmpeg build is GPL or nonfree. Use an LGPL build.' }
$ffInfo | Set-Content (Join-Path $licenses 'ffmpeg-build-info.txt') -Encoding utf8
$packageLicenses = New-Item -ItemType Directory -Force (Join-Path $licenses 'python-packages')
Get-ChildItem $packages -Directory -Filter '*.dist-info' | ForEach-Object {
    $name = $_.Name -replace '\.dist-info$', ''
    $found = Get-ChildItem $_.FullName -Recurse -File | Where-Object { $_.Name -match '^(LICEN[CS]E|COPYING|NOTICE)' }
    foreach ($file in $found) { Copy-Item $file.FullName (Join-Path $packageLicenses "$name-$($file.Name)") }
    if (-not $found) { Write-Host "No license file in $name; check its metadata." -ForegroundColor Yellow }
}

# 7. Sign the uninstaller and everything else that has no signature yet before packing, then the complete installer.
# Smart App Control checks every program and library as it is loaded, not only the installer.
$setup = Join-Path $out 'setup/Release'
$setupProgram = Join-Path $setup 'compAInion-setup.exe'
if ($AzureSigningMetadata) {
    Step 'Signing the programs and libraries'
    $uninstaller = Join-Path $stage 'Uninstall.exe'
    Copy-Item -LiteralPath $setupProgram -Destination $uninstaller
    Sign-ReleaseFile @(Get-UnsignedBinaries $stage)
    $left = @(Get-UnsignedBinaries $stage)
    if ($left) { throw "Still not signed: $($left -join ', ')" }
} else {
    Write-Host "Not signing: $(@(Get-UnsignedBinaries $stage).Count) programs and libraries, and the installer. Smart App Control may block them." -ForegroundColor Yellow
}

function New-Installer($folder) {
    New-Item -ItemType Directory -Force $folder | Out-Null
    $installer = Join-Path $folder "compAInion-Setup-$Version.exe"
    $pending = Join-Path $folder "compAInion-Setup-$Version-$([guid]::NewGuid().ToString('N')).exe"
    try {
        & (Join-Path $setup 'waifu_setup_pack.exe') $setupProgram $stage $Version $pending
        if ($LASTEXITCODE) { throw 'Packing the installer failed.' }
        if ($AzureSigningMetadata) {
            Step 'Signing the installer'
            Sign-ReleaseFile $pending
        }
        Move-Item -LiteralPath $pending -Destination $installer -Force
    } finally {
        if (Test-Path -LiteralPath $pending) { Remove-Item -LiteralPath $pending -Force }
    }
    Write-Host "Installer: $installer" -ForegroundColor Green
}

# The one for GitHub first, while the mark can't be there yet.
$mark = Join-Path $stage 'website-version.txt'
if (Test-Path -LiteralPath $mark) { throw 'The staged files already have the mark of the website version.' }
Step 'Packing the installer'
New-Installer $work
if ($Website) {
    Step "Packing the website's installer"
    $program = Join-Path $app 'compAInion.exe'
    Copy-Item -LiteralPath (Join-Path $outWebsite 'Release/compAInion.exe') -Destination $program -Force
    if ($AzureSigningMetadata) { Sign-ReleaseFile $program }
    'This is the version from compainion.cc. It runs with a compAInion account.' | Set-Content -LiteralPath $mark -Encoding ascii
    try { New-Installer (Join-Path $work 'website') } finally {
        # The staged files stay those of the one for GitHub.
        Remove-Item -LiteralPath $mark -Force
        Copy-Item -LiteralPath (Join-Path $release 'compAInion.exe') -Destination $program -Force
    }
}
