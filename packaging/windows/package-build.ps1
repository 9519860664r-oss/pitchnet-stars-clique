[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildDirectory,
    [Parameter(Mandatory)][string]$Configuration,
    [Parameter(Mandatory)][string]$PackageDirectory,
    [Parameter(Mandatory)][string]$ModelFreePackageDirectory
)

$ErrorActionPreference = 'Stop'
$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$standalone = Join-Path $build "PitchNet_artefacts/$Configuration"
$bundles = @(Get-ChildItem -LiteralPath (Join-Path $build "PitchNetPlugin_artefacts/$Configuration/VST3") -Directory -Filter '*.vst3')
if ($bundles.Count -ne 1) {
    throw "Expected one VST3 bundle, found $($bundles.Count)."
}
$bundle = $bundles[0]
$exe = Join-Path $standalone ([IO.Path]::GetFileNameWithoutExtension($bundle.Name) + '.exe')
$models = Join-Path $bundle.FullName 'Contents/Resources/models'
$moduleDirectory = Join-Path $bundle.FullName 'Contents/x86_64-win'
$requiredFiles = @(
    $exe
    (Join-Path $standalone 'onnxruntime.dll')
    (Join-Path $moduleDirectory $bundle.Name)
    (Join-Path $moduleDirectory 'onnxruntime.dll')
    (Join-Path $bundle.FullName 'Contents/Resources/moduleinfo.json')
)
$requiredModels = @(
    'fcpe.onnx', 'mel_filterbank.bin', 'cent_table.bin', 'pc_nsf_hifigan.onnx',
    'GAME/encoder.onnx', 'GAME/segmenter.onnx', 'GAME/estimator.onnx',
    'GAME/bd2dur.onnx', 'GAME/config.json'
)
$requiredFiles += $requiredModels | ForEach-Object { Join-Path $models $_ }
foreach ($file in $requiredFiles) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) {
        throw "The Windows build is missing $file"
    }
}

foreach ($destination in $PackageDirectory, $ModelFreePackageDirectory) {
    if (Test-Path -LiteralPath $destination) {
        throw "Package directory already exists: $destination"
    }
}

$package = New-Item -ItemType Directory -Path $PackageDirectory
$modelFree = New-Item -ItemType Directory -Path $ModelFreePackageDirectory
$appFiles = @($exe) + @(Get-ChildItem -LiteralPath $standalone -File -Filter '*.dll' | ForEach-Object FullName)
foreach ($destination in $package.FullName, $modelFree.FullName) {
    Copy-Item -LiteralPath $appFiles -Destination $destination
}

Copy-Item -LiteralPath $bundle.FullName -Destination $package.FullName -Recurse
Copy-Item -LiteralPath $models -Destination $package.FullName -Recurse

$modelFreeBundle = Join-Path $modelFree.FullName $bundle.Name
foreach ($file in Get-ChildItem -LiteralPath $bundle.FullName -Recurse -File) {
    $relative = [IO.Path]::GetRelativePath($bundle.FullName, $file.FullName)
    if ($relative -like 'Contents\Resources\models\*') {
        continue
    }
    $target = Join-Path $modelFreeBundle $relative
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target) | Out-Null
    Copy-Item -LiteralPath $file.FullName -Destination $target
}
New-Item -ItemType Directory -Force -Path (Join-Path $modelFree.FullName 'models') | Out-Null
