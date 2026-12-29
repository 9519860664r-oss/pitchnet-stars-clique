$ErrorActionPreference = 'Stop'
$src = Get-Content -Raw -LiteralPath "$PSScriptRoot\PitchNetFLProfile.ps1"
$testKey = 'Software\Stars Clique\PitchNetTest-' + [guid]::NewGuid().ToString('N')
$profile = "$testKey\Profile"
$backup = "$testKey\Receipt"
$script = $src.Replace("Software\Image-Line\Shared\Plugins\Fruity Wrapper\Plugins\VST3\{ABCDEF01-9182-FAEB-534C-505350545343}",$profile).Replace('Software\Stars Clique\PitchNet\FLWrapper-v1',$backup)
if (!$script.Contains($profile) -or !$script.Contains($backup) -or $script.Contains('Software\Image-Line')) { throw 'Fixture isolation' }
# A stand-in bundle, so the test needs no installed plug-in.
$fixture = Join-Path ([IO.Path]::GetTempPath()) ('PitchNetFLBundle-' + [guid]::NewGuid().ToString('N'))
$bundleLine = '$bundle = Join-Path $env:CommonProgramW6432 "VST3\Stars Clique\$name.vst3\Contents"'
if (!$script.Contains($bundleLine)) { throw 'Fixture bundle' }
$script = $script.Replace($bundleLine, "`$bundle = '$fixture'")
$block = [scriptblock]::Create($script)
$testScript = Join-Path ([IO.Path]::GetTempPath()) ('PitchNetFLProfile-' + [guid]::NewGuid().ToString('N') + '.ps1')
$powershell = "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe"
$db = [Microsoft.Win32.RegistryKey]::OpenBaseKey('CurrentUser','Registry64')
$label = 'PitchNet (by Stars Clique)'
$setting = 'AllowSmartDisable'
function Check($ok,$message) { if (!$ok) { throw $message }; Write-Output "PASS $message" }
function SetFixture($value) {
    $p = $db.CreateSubKey($profile)
    $p.SetValue('Name',$label)
    $p.SetValue('Other',42)
    if ($null -ne $value) { $p.SetValue($setting,$value) }
    $p.Close()
}
function ReadFlag {
    $p = $db.OpenSubKey($profile)
    if ($p) { try { return $p.GetValue($setting) } finally { $p.Close() } }
}
try {
    [void][IO.Directory]::CreateDirectory("$fixture\Resources")
    [void][IO.Directory]::CreateDirectory("$fixture\x86_64-win")
    [IO.File]::WriteAllText("$fixture\Resources\moduleinfo.json",
        '{"Classes":[{"CID":"ABCDEF019182FAEB534C505350545343","Category":"Audio Module Class","Name":"' + $label + '",},],}')
    [IO.File]::WriteAllText("$fixture\x86_64-win\$label.vst3",'')
    # Use a real script boundary to check the installer-facing exit code.
    [IO.File]::WriteAllText($testScript,$script)
    & $block Apply
    Check ((ReadFlag) -eq 0) 'first insertion profile'
    & $block Apply
    & $block Restore
    Check ($null -eq $db.OpenSubKey($profile)) 'clean rollback'
    SetFixture $null
    & $block Apply
    & $block Restore
    Check ($null -eq (ReadFlag)) 'missing value rollback'
    SetFixture 1
    & $block Apply
    Check ((ReadFlag) -eq 0) 'existing enabled'
    & $block Apply
    & $block Restore
    Check ((ReadFlag) -eq 1) 'upgrade rollback'
    & $block Apply
    SetFixture 1
    & $block Restore
    Check ((ReadFlag) -eq 1) 'user change preserved'
    SetFixture 0
    & $block Apply
    $r = $db.OpenSubKey($backup)
    try { Check ($r.GetValue('Before') -ceq 'off') 'existing off marked for upgrades only' }
    finally { $r.Close() }
    & $powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $testScript -Mode Apply
    Check ($LASTEXITCODE -eq 0 -and (ReadFlag) -eq 0) 'unchanged off skips repair prompt'
    & $block Restore
    Check ((ReadFlag) -eq 0 -and $null -eq $db.OpenSubKey($backup)) 'existing off retained, marker removed'
    & $block Apply
    SetFixture 1
    & $powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $testScript -Mode Apply
    Check ($LASTEXITCODE -eq 22 -and (ReadFlag) -eq 1) 'initially off then enabled prompts on upgrade'
    & $block Restore
    Check ((ReadFlag) -eq 1) 'uninstall leaves initially unowned user change alone'
    # A profile from before the product was renamed is still ours.
    $label = 'PitchNet (Stars Clique ver)'
    SetFixture 1
    $label = 'PitchNet (by Stars Clique)'
    & $block Apply
    Check ((ReadFlag) -eq 0) 'profile with the old product name accepted'
    & $block Restore
    Check ((ReadFlag) -eq 1) 'profile with the old product name restored'
    SetFixture 'wrong'
    $rejected = $false
    try { & $block Apply } catch { $rejected = $true }
    Check ($rejected -and (ReadFlag) -eq 'wrong') 'invalid type rejected'
    $p = $db.OpenSubKey($profile,$true)
    Check ($p.GetValue('Other') -eq 42) 'unrelated value preserved'
    $p.SetValue('Name','Other')
    $p.Close()
    $rejected = $false
    try { & $block Apply } catch { $rejected = $true }
    Check $rejected 'incorrect name rejected'

    $db.DeleteSubKey($profile)
    foreach ($prior in @('new','absent','on','off')) {
        if ($prior -eq 'absent') { SetFixture $null }
        if ($prior -eq 'on') { SetFixture 1 }
        if ($prior -eq 'off') { SetFixture 0 }
        & $block Apply
        SetFixture 1
        & $powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $testScript -Mode Apply
        Check ($LASTEXITCODE -eq 22 -and (ReadFlag) -eq 1) "$prior changed profile reported without overwrite"
        & $block Repair
        Check ((ReadFlag) -eq 0) "$prior repair confirmed"
        & $block Restore
        $expected = if ($prior -eq 'on') { 1 } elseif ($prior -eq 'off') { 0 } else { $null }
        Check ($expected -eq (ReadFlag)) "$prior original value restored after repair"
        $p = $db.OpenSubKey($profile)
        try { Check ($p.GetValue('Other') -eq 42) "$prior FL values preserved after repair" }
        finally { $p.Close() }
        $db.DeleteSubKey($profile)
    }

    # Exercise an update after FL has removed its whole wrapper profile.
    # Simulate a failure between creating Name and writing Allow.
    & $block Apply
    $db.DeleteSubKey($profile)
    $broken = $script.Replace('$p.SetValue($flag,0,''DWord'')', 'throw ''injected failure''')
    if ($broken -ceq $script) { throw 'Missing failure injection point' }
    $failed = $false
    try { & ([scriptblock]::Create($broken)) Repair }
    catch { $failed = $_.Exception.Message -eq 'injected failure' }
    Check ($failed -and $null -eq $db.OpenSubKey($profile)) 'failed repair removes only its stub'
    $p = $db.OpenSubKey($backup)
    try { Check ($p.GetValue('Before') -ceq 'new') 'failed repair retains first receipt' }
    finally { $p.Close() }
    & $block Repair
    Check ((ReadFlag) -eq 0) 'repair can recreate a missing profile'
    & $block Restore
    Check ($null -eq $db.OpenSubKey($profile)) 'clean profile restored after repair retry'

    # Reject invalid records without treating a list as a scalar Before.
    SetFixture 1
    $r = $db.CreateSubKey($backup)
    $r.SetValue('Before',[string[]]@('on','off'),'MultiString')
    $r.Close()
    foreach ($mode in 'Apply','Repair','Restore') {
        $rejected = $false
        try { & $block $mode } catch { $rejected = $_.Exception.Message -eq 'Unknown receipt' }
        Check ($rejected -and (ReadFlag) -eq 1) "invalid receipt rejected for $mode"
    }
} finally {
    if ([IO.File]::Exists($testScript)) { [IO.File]::Delete($testScript) }
    if ([IO.Directory]::Exists($fixture)) { [IO.Directory]::Delete($fixture,$true) }
    if ($testKey -match '^Software\\Stars Clique\\PitchNetTest-[a-f0-9]{32}$') { $db.DeleteSubKeyTree($testKey,$false) }
    $db.Close()
}
