$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\build'))
$dir = Join-Path $root ('FLProject-test-' + [guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($dir)
$exe = Join-Path $dir 'PitchNetFLProject.exe'
& "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /codepage:65001 /target:winexe "/out:$exe" "$PSScriptRoot\PitchNetFLProject.cs"
if ($LASTEXITCODE -ne 0) { throw 'C# compilation failed' }

function Assert-ExitCode([int]$expected, [string[]]$command) {
    & $exe @command | Out-Null
    if ($LASTEXITCODE -ne $expected) { throw "$command returned $LASTEXITCODE, expected $expected" }
    Write-Output "PASS $($command[0]) $([IO.Path]::GetFileName($command[1])) -> $expected"
}

function Assert-Contents($path, [byte[]]$expected) {
    if ([Convert]::ToBase64String([IO.File]::ReadAllBytes($path)) -cne [Convert]::ToBase64String($expected)) {
        throw "Unexpected byte change in $path"
    }
}

function New-EventBytes([byte]$id, [byte[]]$data) {
    $size = $data.Length
    $id
    while ($size -ge 128) {
        ($size -band 127) -bor 128
        $size = $size -shr 7
    }
    $size
    $data
}

function New-ChunkBytes([uint32]$id, [byte[]]$data) {
    [BitConverter]::GetBytes($id)
    [BitConverter]::GetBytes([uint64]$data.Length)
    $data
}

function New-SlotBytes([int]$slot, [bool]$smart, [bool]$allow, [string]$variant) {
    $wrapper = New-Object byte[] 52
    $wrapper[0] = 67
    $wrapper[4] = $slot
    $wrapper[16] = if ($smart) { 0x61 } else { 0x41 }
    $wrapper[17] = 1
    $flags = New-Object byte[] 25
    $flags[12] = if ($allow) { 0xb4 } else { 0x94 }
    $cid = ([guid]'ABCDEF01-9182-FAEB-534C-505350545343').ToByteArray()
    if ($variant -eq 'foreign-id') { $cid[15] = 0 }
    $name = switch ($variant) { 'foreign-name' { 'PitchNet' } 'old-name' { 'PitchNet (Stars Clique ver)' } default { 'PitchNet (by Stars Clique)' } }
    New-EventBytes 201 ([Text.Encoding]::Unicode.GetBytes("Fruity Wrapper" + [char]0))
    New-EventBytes 212 $wrapper
    [byte[]]$payload = @(
        13,0,0,0
        New-ChunkBytes 2 $flags
        if ($variant -eq 'duplicate') { New-ChunkBytes 2 $flags }
        New-ChunkBytes 52 $cid
        New-ChunkBytes 54 ([Text.Encoding]::ASCII.GetBytes($name))
        New-ChunkBytes 53 (New-Object byte[] 140)
    )
    if ($variant -eq 'overrun') { $payload[15] = 255 }
    New-EventBytes 213 $payload
    98,$slot,0
}

function New-ProjectBytes([string]$variant) {
    [byte[]]$events = @(
        New-EventBytes 199 ([Text.Encoding]::ASCII.GetBytes("26.2.1.5875" + [char]0))
        # Extended byte, word, dword and length-prefixed events.
        172,1,0,0,0,1
        172,1,0,0,64,1,2
        172,1,0,0,128,1,2,3,4
        172,1,1,0,192,3,212,213,236
        # A channel with the same identity must stay untouched.
        New-SlotBytes 0 $true $true 'channel'
        New-EventBytes 236 (New-Object byte[] 12)
        New-SlotBytes 0 $true $true 'foreign-id'
        New-SlotBytes 1 $true $true 'foreign-name'
        if ($variant -ne 'unrelated') {
            $allowed = $variant -notin 'off','macro'
            $smart = $variant -notin 'off','allow'
            New-SlotBytes 2 $smart $allowed $variant
            New-SlotBytes 3 $smart $false 'smart-only'
            New-SlotBytes 4 $false $allowed 'allow-only'
            if ($variant -eq 'duplicate-slot') { New-SlotBytes 4 $true $true 'other' }
        }
        147,255,255,255,255
        if ($variant -eq 'bad-length') { 213,128,128,128,128,128 }
    )
    [Text.Encoding]::ASCII.GetBytes('FLhd')
    6,0,0,0,0,0,1,0,96,0
    [Text.Encoding]::ASCII.GetBytes('FLdt')
    [BitConverter]::GetBytes($events.Length)
    $events
}

$source = Join-Path $dir 'source mix.flp'
$output = Join-Path $dir 'output.flp'
$repeat = Join-Path $dir 'repeat.flp'
[byte[]]$before = New-ProjectBytes 'on'
[byte[]]$after = New-ProjectBytes 'off'
[IO.File]::WriteAllBytes($source, $before)
$stamp = [IO.File]::GetLastWriteTimeUtc($source)
Assert-ExitCode 10 @('--check', $source)
Assert-ExitCode 0 @('--copy', $source, $output)
Assert-Contents $output $after
Assert-ExitCode 0 @('--check', $output)
Assert-ExitCode 0 @('--copy', $output, $repeat)
Assert-Contents $repeat $after
Assert-ExitCode 13 @('--copy', $output, $source)
Assert-ExitCode 13 @('--copy', $source, $source)
Assert-Contents $source $before
if ([IO.File]::GetLastWriteTimeUtc($source) -ne $stamp) { throw 'Source timestamp changed' }

$zip = Join-Path $dir 'renamed.zip'
[IO.File]::WriteAllBytes($zip, $before)
Assert-ExitCode 12 @('--check', $zip)
Assert-ExitCode 12 @('--copy', $source, "$output.zip")
Assert-ExitCode 13 @('--check', "$source.missing.flp")
$blocked = Join-Path $dir 'unavailable.flp'
$lock = [IO.File]::Open($source, 'Open', 'ReadWrite', 'None')
try {
    Assert-ExitCode 13 @('--check', $source)
    Assert-ExitCode 13 @('--copy', $source, $blocked)
} finally { $lock.Close() }
if (Test-Path -LiteralPath $blocked) { throw 'Published a locked source' }
Assert-ExitCode 13 @('--copy', $source, (Join-Path $dir 'missing\out.flp'))
[void][IO.Directory]::CreateDirectory($blocked)
Assert-ExitCode 13 @('--copy', $source, $blocked)
if (!(Test-Path -LiteralPath $blocked -PathType Container)) { throw 'Destination directory replaced' }
if (Test-Path -LiteralPath "$output.zip") { throw 'Published with an invalid extension' }
Assert-Contents $source $before
Assert-Contents $zip $before

# The macro may set only the dormant slot request when Allow is off.
$macro = Join-Path $dir 'macro.flp'
[byte[]]$dormant = New-ProjectBytes 'macro'
[IO.File]::WriteAllBytes($macro, $dormant)
Assert-ExitCode 0 @('--check', $macro)
Assert-ExitCode 0 @('--copy', $macro, "$macro.copy.flp")
Assert-Contents $macro $dormant
Assert-Contents "$macro.copy.flp" $after

$allow = Join-Path $dir 'allow.flp'
[byte[]]$eligible = New-ProjectBytes 'allow'
[IO.File]::WriteAllBytes($allow, $eligible)
Assert-ExitCode 10 @('--check', $allow)
Assert-ExitCode 0 @('--copy', $allow, "$allow.copy.flp")
Assert-Contents $allow $eligible
Assert-Contents "$allow.copy.flp" $after

# Projects saved before the product was renamed.
$old = Join-Path $dir 'old-name.flp'
[IO.File]::WriteAllBytes($old, [byte[]](New-ProjectBytes 'old-name'))
Assert-ExitCode 10 @('--check', $old)
Assert-ExitCode 0 @('--copy', $old, "$old.copy.flp")
Assert-ExitCode 0 @('--check', "$old.copy.flp")

foreach ($case in 'unrelated','duplicate','duplicate-slot','overrun','bad-length','truncated','version') {
    $file = Join-Path $dir "$case.flp"
    [byte[]]$bytes = New-ProjectBytes $case
    if ($case -eq 'truncated') { $bytes = $bytes[0..($bytes.Length - 2)] }
    if ($case -eq 'version') { $bytes[24] = 49 }
    [IO.File]::WriteAllBytes($file, $bytes)
    $expected = if ($case -eq 'unrelated') { 11 } else { 12 }
    Assert-ExitCode $expected @('--check', $file)
    Assert-ExitCode $expected @('--copy', $file, "$file.copy.flp")
    Assert-Contents $file $bytes
    if (Test-Path -LiteralPath "$file.copy.flp") { throw 'Published a rejected project' }
}
Write-Output "PASS exact byte comparison, source preservation, idempotence and rejection cases in $dir"
