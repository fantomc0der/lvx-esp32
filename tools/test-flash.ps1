# test-flash.ps1 - what flash.ps1 tells a build about the source it is made from, whom it
# keeps out meanwhile, and when it opens the monitor.
#
#   .\tools\test-flash.ps1      # in Windows PowerShell 5.1 and in PowerShell 7
#
# CI runs it in PowerShell 7 on Linux, so Windows PowerShell is yours to run. The
# whole of flash.ps1 runs here, in small repositories made for it, with an
# arduino-cli that compiles nothing and keeps the build_stamp.h it finds. Needs git, and
# on Linux script(1) of util-linux, for a terminal.

$ErrorActionPreference = 'Stop'

$Repo = Split-Path $PSScriptRoot
$Temp = Join-Path ([IO.Path]::GetTempPath()) "test-flash-$PID"
$Bin = Join-Path $Temp 'bin'
$Seen = Join-Path $Temp 'seen.txt'
$Uploads = Join-Path $Temp 'uploads.txt'
$Second = Join-Path $Temp 'second.txt'
$Fqbn = Join-Path $Temp 'fqbn.txt'
$Blocked = Join-Path $Temp 'blocked.txt'
$Monitors = Join-Path $Temp 'monitors.txt'
$Output = Join-Path $Temp 'output.txt'
$Slow = Join-Path $Temp 'slow'
$Board = 'waveshare-s3-touch-147'
$PathBefore = $env:PATH
$script:passed = 0
$script:failed = 0

function Is([string]$Name, $Got, $Want) {
    if ("$Got" -ceq "$Want") { $script:passed++; Write-Host "PASS $Name" }
    else { $script:failed++; Write-Host "FAIL ${Name}: got '$Got', wanted '$Want'" }
}

function Invoke-Git([string]$At) {
    $ErrorActionPreference = 'Continue'
    $out = & git -C $At -c user.name=test -c user.email=test@example.invalid -c commit.gpgsign=false $args 2>$null
    if ($LASTEXITCODE -ne 0) { throw "git $args failed" }
    return $out
}

function Write-Text([string]$Path, [string]$Text) {
    $null = New-Item -ItemType Directory -Force (Split-Path $Path)
    [IO.File]::WriteAllText($Path, $Text)
}

# A folder with what flash.ps1 looks at, and nothing of git's.
function New-Copy([string]$Name) {
    $at = Join-Path $Temp $Name
    foreach ($dir in "boards/$Board", 'quickjs-ng/src', 'lvgl-js-bindings/src') { Write-Text "$at/firmware/$dir/a.cpp" 'a' }
    Write-Text "$at/firmware/lvgl-js-bindings/src/build_info.cpp" 'a'
    Write-Text "$at/app/app.js" 'a'
    Write-Text "$at/firmware/README.md" 'a'
    foreach ($file in 'flash.ps1', '.gitignore') { Copy-Item (Join-Path $Repo $file) $at }
    return $at
}
function New-Repo([string]$Name) {
    $at = New-Copy $Name
    $null = Invoke-Git $at init
    $null = Invoke-Git $at add .
    $null = Invoke-Git $at commit -m one
    return $at
}

# Runs flash.ps1 there and says which commit the build was told, or what went wrong.
# $Works has the commands of arduino-cli that end well.
function Get-Told([string]$At, [string]$Works = 'compile upload monitor', [hashtable]$Options = @{ BuildOnly = $true }) {
    Write-Text (Join-Path $Bin 'works.txt') $Works
    if (Test-Path $Seen) { Remove-Item $Seen }
    $script:threw = ''
    try { $null = & (Join-Path $At 'flash.ps1') @Options 6>&1 } catch { $script:threw = "$_" }
    if (Test-Path "$At/firmware/lvgl-js-bindings/src/build_stamp.h") { return 'the stamp is still there' }
    if (-not (Test-Path $Seen)) { return 'no stamp was there' }
    $script:stamp = [IO.File]::ReadAllText($Seen)
    if ($script:stamp -match '(?m)^#define JSVM_BUILD_COMMIT (.*)$') { return $Matches[1] -replace '^"(.+)"$', '$1' }
    return 'none'
}

# Runs flash.ps1 in a process of its own and says what the monitor was started with.
# $From is its input: a 'console', as for a person, or a 'pipe' that nobody writes to or
# closes. The input of this test is either, depending on who runs it.
function Get-Watched([string]$At, [string]$From, [string]$Options, [string]$Works = 'compile upload monitor') {
    Write-Text (Join-Path $Bin 'works.txt') $Works
    foreach ($file in $Monitors, $Output) { if (Test-Path $file) { Remove-Item $file } }
    $run = Join-Path $Temp 'run.ps1'
    Write-Text $run "& '$At/flash.ps1' $Options *> '$Output'"
    $start = New-Object Diagnostics.ProcessStartInfo (Get-Process -Id $PID).Path
    $start.Arguments = "-NoProfile -ExecutionPolicy Bypass -File `"$run`""
    $start.UseShellExecute = $false
    if ($From -eq 'pipe') {
        $start.RedirectStandardInput = $true
    } elseif ($env:OS -eq 'Windows_NT') {
        # Only this way does it get a console of its own.
        $start.UseShellExecute = $true
        $start.WindowStyle = 'Hidden'
    } else {
        $start.Arguments = "-qec `"'$($start.FileName)' -NoProfile -File '$run'`" /dev/null"
        $start.FileName = 'script'
        $start.RedirectStandardInput = $true
    }
    # What does not go to the file is the shell's own, such as the progress of a copy.
    $start.RedirectStandardOutput = -not $start.UseShellExecute
    $process = [Diagnostics.Process]::Start($start)
    if ($start.RedirectStandardOutput) { $null = $process.StandardOutput.ReadToEndAsync() }
    if (-not $process.WaitForExit(60000)) { $process.Kill(); return 'it does not end' }
    $script:code = $process.ExitCode
    $script:said = if (Test-Path $Output) { [IO.File]::ReadAllText($Output) } else { '' }
    if (Test-Path $Monitors) { return [IO.File]::ReadAllText($Monitors) }
    return 'no monitor'
}

try {
    Write-Text (Join-Path $Bin 'arduino-cli.ps1') @'
# A monitor is not told the sketch.
$last = Join-Path $PSScriptRoot '../sketch.txt'
$sketch = if ($args[0] -eq 'monitor') { [IO.File]::ReadAllText($last) } else { $args[-1] }
[IO.File]::WriteAllText($last, $sketch)
if ($args[0] -eq 'compile') { [IO.File]::WriteAllText((Join-Path $PSScriptRoot '../fqbn.txt'), "$args") }
$stamp = Join-Path $sketch '../../lvgl-js-bindings/src/build_stamp.h'
$second = Join-Path $PSScriptRoot '../second.txt'
if ($args[0] -eq 'upload') { [IO.File]::WriteAllText((Join-Path $PSScriptRoot '../uploads.txt'), "stamp: $(Test-Path $stamp)") }
if ($args[0] -eq 'monitor') { [IO.File]::AppendAllText((Join-Path $PSScriptRoot '../monitors.txt'), "$args") }
if ((Test-Path $second) -and [IO.File]::ReadAllText($second) -eq $args[0]) {
    [IO.File]::WriteAllText($second, 'it ran')
    if ($args[0] -eq 'compile') { [IO.File]::AppendAllText($stamp, '// of the first') }
    try { $null = & (Join-Path $sketch '../../../flash.ps1') -BuildOnly 6>&1 } catch { [IO.File]::WriteAllText($second, "$_") }
    # What the second run's compiler saw, if it came to that.
    if ($args[0] -eq 'compile') { Remove-Item (Join-Path $PSScriptRoot '../seen.txt') -ErrorAction SilentlyContinue }
}
if ($args[0] -eq 'compile' -and (Test-Path $stamp)) { Copy-Item $stamp (Join-Path $PSScriptRoot '../seen.txt') }
if (Test-Path (Join-Path $PSScriptRoot '../blocked.txt')) {
    # A directory in its place is a header that cannot be removed.
    Remove-Item $stamp
    $null = New-Item -ItemType Directory $stamp
}
if ([IO.File]::ReadAllText((Join-Path $PSScriptRoot 'works.txt')) -match $args[0]) { exit 0 }
exit 1
'@
    $env:PATH = $Bin + [IO.Path]::PathSeparator + $PathBefore

    $at = New-Repo 'repo'
    $head = Invoke-Git $at rev-parse --short=7 HEAD
    Is 'a clean checkout is its commit' (Get-Told $at) $head
    Is 'and the build is fine' $script:threw ''
    $path = 'firmware/lvgl-js-bindings/src/build_stamp.h'
    Is 'and leaves no file behind' (Invoke-Git $at status --porcelain --ignored) ''
    Is 'and the stamp of one that is killed would be ignored by git' (Invoke-Git $at check-ignore $path) $path
    $lock = 'firmware/flash.lock'
    Is 'and so would its lock' (Invoke-Git $at check-ignore $lock) $lock

    # build_info.cpp takes a name that it does not know for a build that says nothing.
    $info = [IO.File]::ReadAllText((Join-Path $Repo 'firmware/lvgl-js-bindings/src/build_info.cpp'))
    $names = @([regex]::Matches($script:stamp, '(?m)^#define (\w+) "[^"]+"$') | ForEach-Object { $_.Groups[1].Value })
    Is 'the stamp defines two names' $names.Count 2
    foreach ($n in $names) { Is "build_info.cpp knows $n" ($info -match "return $n;") True }
    Is 'and includes the file by its name' $info.Contains('#include "' + (Split-Path -Leaf $path) + '"') True
    # Or arduino-cli would go on using what it compiled for a build without the stamp.
    $source = "$at/firmware/lvgl-js-bindings/src/build_info.cpp"
    [IO.File]::SetLastWriteTimeUtc($source, [DateTime]::UtcNow.AddDays(-9))
    $null = Get-Told $at
    Is 'build_info.cpp is new for each build' ([IO.File]::GetLastWriteTimeUtc($source) -gt [DateTime]::UtcNow.AddMinutes(-2)) True
    # jsvm_app.cpp is in no host test that could watch it start.
    $begin = ([IO.File]::ReadAllText((Join-Path $Repo 'firmware/lvgl-js-bindings/src/jsvm_app.cpp')) -split 'void jsvm_app_begin\(')[1]
    Is 'the supervisor prints both as it starts' ($begin -match '(?m)^  jsvm_print_build\(\);$') True
    $time = [regex]::Match($script:stamp, '#define JSVM_BUILD_TIME "([^"]*)"').Groups[1].Value
    Is 'the time is in UTC, to the second' ($time -match '^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$') True
    $age = [DateTimeOffset]::UtcNow - [DateTimeOffset]::Parse($time, [Globalization.CultureInfo]::InvariantCulture)
    Is 'and is that of the build' ($age.TotalSeconds -ge 0 -and $age.TotalSeconds -lt 120) True

    Write-Text "$at/app/app.js" 'changed'
    Write-Text "$at/firmware/README.md" 'changed'
    Is 'a change to what is not compiled leaves it clean' (Get-Told $at) $head
    foreach ($dir in "boards/$Board", 'quickjs-ng/src', 'lvgl-js-bindings/src') {
        Write-Text "$at/firmware/$dir/a.cpp" 'changed'
        Is "a change in $dir is marked" (Get-Told $at) "$head-dirty"
        Write-Text "$at/firmware/$dir/a.cpp" 'a'
        Is "and not once it is taken back" (Get-Told $at) $head
    }
    # flash.ps1 has the options of the board, which no source file says.
    $flash = [IO.File]::ReadAllText("$at/flash.ps1")
    Write-Text "$at/flash.ps1" $flash.Replace('PSRAM=opi', 'PSRAM=qspi')
    Is 'a change to the FQBN in flash.ps1 is marked' (Get-Told $at) "$head-dirty"
    Is 'and reaches the build' ([IO.File]::ReadAllText($Fqbn) -match 'PSRAM=qspi') True
    Write-Text "$at/flash.ps1" $flash
    Is 'and not once it is taken back' (Get-Told $at) $head
    $new = "$at/firmware/lvgl-js-bindings/src/new.cpp"
    Write-Text $new 'new'
    Is 'a file that git does not know is marked, since it is compiled' (Get-Told $at) "$head-dirty"
    $null = Invoke-Git $at add $new
    Is 'and so is one that is only staged' (Get-Told $at) "$head-dirty"

    Is 'a build that fails takes the stamp along' (Get-Told $at 'upload') "$head-dirty"
    Is 'and says so' $script:threw 'Compile failed.'
    Write-Text "$at/firmware/lvgl-js-bindings/src/build_stamp.h" 'left by a build that was killed'
    Is 'one that was left behind is replaced' (Get-Told $at) "$head-dirty"
    Write-Text "$at/$lock" 'left by a build that was killed'
    Is 'a lock that was left behind stops nobody' (Get-Told $at) "$head-dirty"
    Is 'and is gone afterwards' (Test-Path "$at/$lock") False
    # Open is enough, whatever the other one allows, or two that start together both get in.
    $open = [IO.File]::Open("$at/$lock", 'OpenOrCreate', 'Read', 'ReadWrite, Delete')
    Is 'but one that is open does' (Get-Told $at) 'no stamp was there'
    Is 'which says why' ($script:threw -match '^Another build or upload is running') True
    $open.Dispose()
    Is 'until it is closed' (Get-Told $at) "$head-dirty"
    # The other way round, a run that starts in between would lose its stamp to this one.
    # Register-ObjectEvent hands two events over in the wrong order now and then.
    Add-Type @"
public class Deletions {
    readonly System.Collections.Generic.List<string> names = new System.Collections.Generic.List<string>();
    public Deletions(System.IO.FileSystemWatcher watcher) {
        watcher.Deleted += (sender, e) => { lock (names) names.Add(System.IO.Path.GetFileName(e.Name)); };
    }
    public string[] Names { get { lock (names) return names.ToArray(); } }
}
"@
    $watcher = New-Object IO.FileSystemWatcher (Join-Path $at 'firmware') -Property @{ IncludeSubdirectories = $true }
    $gone = New-Object Deletions $watcher
    $watcher.EnableRaisingEvents = $true
    $null = Get-Told $at
    $until = [DateTime]::UtcNow.AddSeconds(10)
    while ($gone.Names.Count -lt 2 -and [DateTime]::UtcNow -lt $until) { Start-Sleep -Milliseconds 50 }
    $watcher.Dispose()
    Is 'and goes after the stamp' ($gone.Names -join ' ') 'build_stamp.h flash.lock'

    # arduino-cli starts a second run in the same folder at the command that second.txt has.
    Write-Text $Second 'compile'
    Is 'a build keeps its stamp when another is started in its folder' (Get-Told $at) "$head-dirty"
    Is 'and it is the one it wrote' ($script:stamp -match '// of the first$') True
    Is 'and is fine' $script:threw ''
    Is 'and the other one says why it does not build' ([IO.File]::ReadAllText($Second) -match '^Another build or upload is running') True
    Remove-Item $Second
    Is 'and builds once the first is done' (Get-Told $at) "$head-dirty"

    # Another build would write to the folder that the upload reads from.
    $upload = @{ Port = 'COM99' }
    Write-Text $Second 'upload'
    Is 'a build that is uploaded' (Get-Told $at -Options $upload) "$head-dirty"
    Is 'is fine too' $script:threw ''
    Is 'and its stamp is gone by then' ([IO.File]::ReadAllText($Uploads)) 'stamp: False'
    Is 'and others are kept out until it is on the board' ([IO.File]::ReadAllText($Second) -match '^Another build or upload is running') True
    Write-Text $Second 'monitor'
    $null = Get-Watched $at 'console' '-Port COM99'
    Is 'but not while it is watched' ([IO.File]::ReadAllText($Second)) 'it ran'
    Remove-Item $Second
    $null = Get-Told $at 'compile' $upload
    Is 'an upload that fails says so' ($script:threw -match '^Upload failed\.') True
    Is 'and does not keep the next build out' (Get-Told $at) "$head-dirty"

    # Who gets a monitor after the upload, which keeps the port until somebody ends it.
    $monitor = 'monitor -p COM99 --config baudrate=115200'
    Is 'a person gets a monitor after the upload' (Get-Watched $at 'console' '-Port COM99') $monitor
    Is 'and is told' ($script:said -match 'upload OK - opening monitor') True
    Is 'but not with -NoMonitor' (Get-Watched $at 'console' '-Port COM99 -NoMonitor') 'no monitor'
    Is 'which says so' ($script:said -match 'upload OK - NoMonitor set') True
    Is 'and is no error' $script:code 0
    Is 'a run whose input is redirected gets none either' (Get-Watched $at 'pipe' '-Port COM99') 'no monitor'
    Is 'and says why' ($script:said -match 'upload OK - input is redirected') True
    Is 'and is no error' $script:code 0
    Is 'unless it asks for nothing else' (Get-Watched $at 'pipe' '-Port COM99 -Monitor') $monitor
    Is 'and then nothing is uploaded' ($script:said -match 'upload OK|compiling') False
    Is 'nobody gets one after an upload that fails' (Get-Watched $at 'console' '-Port COM99' 'compile') 'no monitor'
    Is 'and that is an error' $script:code 1
    Is 'nor after a build that is not uploaded' (Get-Watched $at 'console' '-BuildOnly') 'no monitor'
    Is 'which is none' $script:code 0
    Is 'a monitor and none at once' (Get-Watched $at 'console' '-Port COM99 -Monitor -NoMonitor') 'no monitor'
    $null = Get-Told $at -Options @{ Port = 'COM99'; Monitor = $true; NoMonitor = $true }
    Is 'is refused' $script:threw 'Pick one of -Monitor and -NoMonitor.'

    # On Linux two files are open, and the next run wants the lock first.
    $closed = Join-Path $Temp 'closed.txt'
    $close = '$file.Dispose()'
    Write-Text "$at/flash.ps1" $flash.Replace($close, "$close; [IO.File]::AppendAllText('$closed', (Split-Path -Leaf `$file.Name) + ' ')")
    $null = Get-Told $at
    Is 'the lock is closed last' ([IO.File]::ReadAllText($closed)) $(if ($env:OS -eq 'Windows_NT') { 'flash.lock ' } else { 'build_info.cpp flash.lock ' })
    Write-Text "$at/flash.ps1" $flash

    # The number for a locked file is the system's own, so only a table has them all.
    $parsed = [Management.Automation.Language.Parser]::ParseInput($flash, [ref]$null, [ref]$null)
    . ([scriptblock]::Create($parsed.Find({ $args[0].Name -eq 'Get-LockedCode' }, $false).Extent.Text))
    Is 'a locked file is a sharing violation on Windows' (Get-LockedCode $true $null) 0x80070020
    Is 'and EWOULDBLOCK on Linux' (Get-LockedCode $false $true) 11
    Is 'and EWOULDBLOCK on macOS' (Get-LockedCode $false $false) 35

    # What is wrong with these is not another build. The errors differ between the shells.
    foreach ($name in ('long' * 75), 'nowhere/flash.lock') {
        Write-Text "$at/flash.ps1" $flash.Replace("'flash.lock'", "'$name'")
        Is "a lock that cannot be made ($($name.Substring(0, 7))...) stops the build" (Get-Told $at) 'no stamp was there'
        Is 'and is not put down to another one' ($script:threw -notmatch '^Another') True
        Is 'but to what is wrong' ($script:threw -match 'longlong|too long|nowhere') True
    }
    Write-Text "$at/flash.ps1" $flash

    Write-Text $Blocked ''
    Is 'a stamp that cannot be removed' (Get-Told $at) 'the stamp is still there'
    Is 'is an error' ($script:threw -match 'build_stamp\.h') True
    Remove-Item $Blocked
    Remove-Item "$at/$path"
    Is 'that does not keep the next build out' (Get-Told $at) "$head-dirty"

    # A run of its own, whose arduino-cli is a program and compiles until compiling.txt is
    # gone. Killing the run leaves the program going.
    $compiling = Join-Path $Slow 'compiling.txt'
    if ($env:OS -eq 'Windows_NT') {
        $program = "@echo off`r`necho 1 > `"%~dp0compiling.txt`"`r`n:wait`r`nping -n 2 127.0.0.1 > nul`r`nif exist `"%~dp0compiling.txt`" goto wait`r`n"
        Write-Text (Join-Path $Slow 'arduino-cli.cmd') $program
    } else {
        $program = "#!/bin/sh`necho 1 > `"`$(dirname `"`$0`")/compiling.txt`"`nwhile [ -e `"`$(dirname `"`$0`")/compiling.txt`" ]; do sleep 1; done`n"
        Write-Text (Join-Path $Slow 'arduino-cli') $program
        & chmod +x (Join-Path $Slow 'arduino-cli')
    }
    $env:PATH = $Slow + [IO.Path]::PathSeparator + $PathBefore
    $run = @{ FilePath = (Get-Process -Id $PID).Path; PassThru = $true; RedirectStandardOutput = (Join-Path $Temp 'slow.txt') }
    $run.ArgumentList = '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$at/flash.ps1`"", '-BuildOnly'
    $killed = Start-Process @run
    $env:PATH = $Bin + [IO.Path]::PathSeparator + $PathBefore
    try {
        $until = [DateTime]::UtcNow.AddSeconds(60)
        while (-not (Test-Path $compiling) -and [DateTime]::UtcNow -lt $until) { Start-Sleep -Milliseconds 100 }
        Is 'a build in a process of its own compiles' (Test-Path $compiling) True
        Is 'and keeps others out' (Get-Told $at) 'the stamp is still there'
        Is 'which say why' ($script:threw -match '^Another build or upload is running') True
        $killed.Kill()
        # Without a limit it also waits for the output, which the compiler holds open on Linux.
        Is 'one that is killed is gone' $killed.WaitForExit(10000) True
        Is 'as does its compiler when it is killed' (Get-Told $at) 'the stamp is still there'
        Is 'and they say why' ($script:threw -match '^Another build or upload is running') True
    } finally {
        if (Test-Path $compiling) { Remove-Item $compiling }
        if (-not $killed.HasExited) { $killed.Kill() }
    }
    # The compiler looks for its file once a second.
    $until = [DateTime]::UtcNow.AddSeconds(30)
    do { Start-Sleep -Milliseconds 200; $told = Get-Told $at } while ($script:threw -and [DateTime]::UtcNow -lt $until)
    Is 'and once that has ended the next one builds' $told "$head-dirty"
    Is 'and leaves no lock behind' (Test-Path "$at/$lock") False

    Is 'a copy without git builds, and says nothing' (Get-Told (New-Copy 'tarball')) 'none'
    Is 'and the build is fine there' $script:threw ''
    Is 'but has the time' ($script:stamp -match '#define JSVM_BUILD_TIME "2') True
    Is "a copy inside another repository does not take that one's commit" (Get-Told (New-Copy 'repo/inside')) 'none'
    $empty = New-Copy 'empty'
    $null = Invoke-Git $empty init
    Is 'nor is there one before the first commit' (Get-Told $empty) 'none'
    $broken = New-Repo 'broken'
    Write-Text "$broken/.git/index" 'not an index'
    Is 'nor where git cannot say what has changed' (Get-Told $broken) 'none'
    $env:PATH = $Bin
    Is 'without git on the PATH the build says nothing' (Get-Told $at) 'none'
    Is 'and is fine' $script:threw ''
} finally {
    $env:PATH = $PathBefore
    if (Test-Path $Temp) { Remove-Item -Recurse -Force $Temp }
}

Write-Host "`n$($script:passed) passed, $($script:failed) failed"
if ($script:failed) { exit 1 }
exit 0
