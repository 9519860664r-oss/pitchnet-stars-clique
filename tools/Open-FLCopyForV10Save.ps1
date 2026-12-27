# Open a new sibling FLP in a fresh FL process. Press Ctrl+S there with the
# current PitchNet still loaded. File.Copy alone cannot change the archive.
[CmdletBinding(SupportsShouldProcess)]
param(
    [Parameter(Mandatory)][string] $Project,
    [Parameter(Mandatory)][string] $FLStudioPath
)
$ErrorActionPreference = 'Stop'
$inputFile = Get-Item -LiteralPath $Project
$hostFile = Get-Item -LiteralPath $FLStudioPath
if ($inputFile.PSIsContainer -or $inputFile.Extension -ne '.flp' -or
    $hostFile.PSIsContainer -or $hostFile.Name -ne 'FL64.exe') {
    throw 'Specify an existing FLP and the installed FL64.exe.'
}
if (Get-Process -Name FL64 -ErrorAction SilentlyContinue) {
    throw 'Save your work and close FL Studio first. The copy needs a fresh host process.'
}
$copy = Join-Path $inputFile.DirectoryName ($inputFile.BaseName + ' - PitchNet v10.flp')
if (Test-Path -LiteralPath $copy) {
    throw "The copy already exists. Nothing was overwritten. $copy"
}
if ($PSCmdlet.ShouldProcess($copy, 'Open a duplicate for saving PitchNet v10 data in FL Studio')) {
    [IO.File]::Copy($inputFile.FullName, $copy, $false)
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.UseShellExecute = $false
    $start.FileName = $hostFile.FullName
    $start.WorkingDirectory = $hostFile.DirectoryName
    $start.Arguments = '"' + $copy + '"'
    $start.EnvironmentVariables['PITCHNET_SAVE_LEGACY_V10'] = '1'
    [void][Diagnostics.Process]::Start($start)
    Write-Output "Wait for all plug-ins to load, then save this copy in FL Studio before rolling back. $copy"
}
