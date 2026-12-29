# Run as the FL Studio user. Only the Stars Clique audio processor CID is supported.
[CmdletBinding()]
param([Parameter(Mandatory)][ValidateSet('Apply','Repair','Restore')][string]$Mode)
$ErrorActionPreference = 'Stop'
$name = 'PitchNet (by Stars Clique)'
# FL keeps the name it first saw for this CID. Profiles from before the rename have the old one.
$names = @($name, 'PitchNet (Stars Clique ver)')
$cid = 'ABCDEF019182FAEB534C505350545343'
$key = 'Software\Image-Line\Shared\Plugins\Fruity Wrapper\Plugins\VST3\{ABCDEF01-9182-FAEB-534C-505350545343}'
$receipt = 'Software\Stars Clique\PitchNet\FLWrapper-v1'
$bundle = Join-Path $env:CommonProgramW6432 "VST3\Stars Clique\$name.vst3\Contents"
$hk = [Microsoft.Win32.RegistryKey]::OpenBaseKey('CurrentUser','Registry64')
$flag = 'AllowSmartDisable'
function Read-OriginalSetting([Microsoft.Win32.RegistryKey]$Record) {
    $before = $Record.GetValue('Before')
    if ($before -isnot [string] -or $Record.GetValueKind('Before') -ne 'String' -or
        $before -cnotin @('on','off','absent','new')) { throw 'Unknown receipt' }
    return $before
}
function Remove-EmptyKey([string]$Path) {
    $item = $hk.OpenSubKey($Path)
    if (!$item) { return }
    $empty = $item.ValueCount -eq 0 -and $item.SubKeyCount -eq 0
    $item.Close()
    if ($empty) { $hk.DeleteSubKey($Path, $false) }
}
function Restore-Profile {
    $r = $hk.OpenSubKey($receipt)
    if (!$r) { return }
    try { $before = Read-OriginalSetting $r } finally { $r.Close() }
    # 'off' is only an upgrade marker. We never took ownership of this flag.
    $p = if ($before -ne 'off') { $hk.OpenSubKey($key,$true) }
    try {
        if ($p -and $p.GetValue('Name') -cin $names) {
            $current = $p.GetValue($flag)
            if ($current -is [int] -and $current -eq 0) {
                if ($before -eq 'on') { $p.SetValue($flag,1,'DWord') }
                else { $p.DeleteValue($flag) }
            }
            if ($before -eq 'new' -and $p.ValueCount -eq 1 -and !$p.SubKeyCount -and
                $p.GetValueNames() -contains 'Name') {
                $p.DeleteValue('Name')
            }
        }
    } finally { if ($p) { $p.Close() } }
    if ($before -eq 'new') { Remove-EmptyKey $key }
    $r = $hk.OpenSubKey($receipt,$true)
    $r.DeleteValue('Before')
    $r.Close()
    Remove-EmptyKey $receipt
}
function Set-Profile {
    $info = Get-Content -LiteralPath "$bundle\Resources\moduleinfo.json" -Raw -Encoding UTF8
    # JUCE emits trailing commas. Normalize only delimiters outside strings.
    $info = [regex]::Replace($info, '"(?:\\.|[^"\\])*"|,(?=\s*[\]}])', { param($m) if ($m.Value -ne ',') { $m.Value } })
    $manifest = $info | ConvertFrom-Json
    $audio = @($manifest.Classes | Where-Object Category -eq 'Audio Module Class')
    if ($audio.Count -ne 1 -or $audio[0].CID -ne $cid -or $audio[0].Name -cne $name -or
        !(Test-Path -LiteralPath "$bundle\x86_64-win\$name.vst3" -PathType Leaf)) { throw 'Unexpected VST3 identity' }
    $p = $hk.OpenSubKey($key,$true)
    try {
        $before = 'new'
        if ($p) {
            if ($p.GetValue('Name') -cnotin $names -or $p.GetValueKind('Name') -ne 'String') { throw 'Unexpected wrapper name' }
            $before = 'absent'
            if ($p.GetValueNames() -contains $flag) {
                $value = $p.GetValue($flag)
                if ($value -isnot [int] -or $value -notin @(0,1)) { throw 'Unexpected wrapper setting' }
                $before = if ($value -eq 0) { 'off' } else { 'on' }
            }
        }
        $r = $hk.OpenSubKey($receipt)
        $newReceipt = !$r
        if ($r) {
            try { $null = Read-OriginalSetting $r } finally { $r.Close() }
            if ($before -eq 'off') { return }
            # FL can remember a legacy project's preference on unload. A
            # deliberate user edit looks identical, so ask before repairing.
            if ($Mode -ne 'Repair') { return 22 }
        } else {
            $r = $hk.CreateSubKey($receipt)
            try { $r.SetValue('Before',$before,'String') } finally { $r.Close() }
            if ($before -eq 'off') { return }
        }
        try {
            if (!$p) {
                $p = $hk.CreateSubKey($key)
                $p.SetValue('Name',$name,'String')
            }
            $p.SetValue($flag,0,'DWord')
            if ($p.GetValue($flag) -ne 0) { throw 'Wrapper verification failed' }
        } catch {
            if ($p) { $p.Close(); $p = $null }
            if ($newReceipt) { Restore-Profile }
            elseif ($before -eq 'new') {
                # Repair had to recreate a missing profile. Keep the rollback
                # receipt from the original install, and remove only our stub.
                $stub = $hk.OpenSubKey($key,$true)
                try {
                    if ($stub -and $stub.GetValue('Name') -cin $names -and $stub.ValueCount -eq 1 -and !$stub.SubKeyCount) {
                        $stub.DeleteValue('Name')
                    }
                } finally { if ($stub) { $stub.Close() } }
                Remove-EmptyKey $key
            }
            throw
        }
    } finally { if ($p) { $p.Close() } }
}
try {
    if (Get-Process -Name FL64,FL,ilbridge -ErrorAction SilentlyContinue) { throw 'Close FL Studio first' }
    if ($Mode -eq 'Restore') { Restore-Profile }
    elseif ((Set-Profile) -eq 22) { exit 22 }
} finally { $hk.Close() }
