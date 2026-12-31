# test-flash.ps1 - what flash.ps1 tells a build about the source it is made from.
#
#   .\tools\test-flash.ps1      # in Windows PowerShell 5.1 and in PowerShell 7
#
# CI runs it in PowerShell 7 on Linux, so Windows PowerShell is yours to run. The
# whole of flash.ps1 runs here, in small repositories made for it, with an
# arduino-cli that compiles nothing and keeps the build_stamp.cpp it finds. Needs git.

$ErrorActionPreference = 'Stop'

$Repo = Split-Path $PSScriptRoot
$Temp = Join-Path ([IO.Path]::GetTempPath()) "test-flash-$PID"
$Bin = Join-Path $Temp 'bin'
$Seen = Join-Path $Temp 'seen.txt'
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
function Get-Told([string]$At, [string]$Compiles = 'yes') {
    Write-Text (Join-Path $Bin 'compiles.txt') $Compiles
    if (Test-Path $Seen) { Remove-Item $Seen }
    $script:threw = ''
    try { $null = & (Join-Path $At 'flash.ps1') -BuildOnly 6>&1 } catch { $script:threw = "$_" }
    if (Test-Path "$At/firmware/lvgl-js-bindings/src/build_stamp.cpp") { return 'the stamp is still there' }
    if (-not (Test-Path $Seen)) { return 'no stamp was there' }
    $script:stamp = [IO.File]::ReadAllText($Seen)
    if ($script:stamp -notmatch 'jsvm_build_commit\(\) \{ return (?:"([^"]+)"|nullptr); \}') { return 'no commit in it' }
    if ($Matches[1]) { return $Matches[1] }
    return 'null'
}

try {
    Write-Text (Join-Path $Bin 'arduino-cli.ps1') @'
$sketch = $args[-1]
$stamp = Join-Path $sketch '../../lvgl-js-bindings/src/build_stamp.cpp'
if ($args[0] -eq 'compile' -and (Test-Path $stamp)) { Copy-Item $stamp (Join-Path $PSScriptRoot '../seen.txt') }
if ([IO.File]::ReadAllText((Join-Path $PSScriptRoot 'compiles.txt')) -eq 'yes') { exit 0 }
exit 1
'@
    $env:PATH = $Bin + [IO.Path]::PathSeparator + $PathBefore

    $at = New-Repo 'repo'
    $head = Invoke-Git $at rev-parse --short=7 HEAD
    Is 'a clean checkout is its commit' (Get-Told $at) $head
    Is 'and the build is fine' $script:threw ''
    $path = 'firmware/lvgl-js-bindings/src/build_stamp.cpp'
    Is 'and the stamp of one that is killed would be ignored by git' (Invoke-Git $at check-ignore $path) $path

    # Declared in js_bindings.h, or the stamp would define something that nobody calls.
    $header = [IO.File]::ReadAllText((Join-Path $Repo 'firmware/lvgl-js-bindings/src/js_bindings.h'))
    $defines = @([regex]::Matches($script:stamp, '(?m)^(const char \*\w+\(\)) \{ return .*; \}$') | ForEach-Object { $_.Groups[1].Value })
    Is 'the stamp defines two functions' $defines.Count 2
    foreach ($f in $defines) { Is "js_bindings.h declares $f" $header.Contains("$f;") True }
    # jsvm_app.cpp is in no host test that could watch it start.
    $begin = ([IO.File]::ReadAllText((Join-Path $Repo 'firmware/lvgl-js-bindings/src/jsvm_app.cpp')) -split 'void jsvm_app_begin\(')[1]
    Is 'the supervisor prints both as it starts' ($begin -match '(?m)^  jsvm_print_build\(\);$') True
    $time = [regex]::Match($script:stamp, 'jsvm_build_time\(\) \{ return "([^"]*)"').Groups[1].Value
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
    $new = "$at/firmware/lvgl-js-bindings/src/new.cpp"
    Write-Text $new 'new'
    Is 'a file that git does not know is marked, since it is compiled' (Get-Told $at) "$head-dirty"
    $null = Invoke-Git $at add $new
    Is 'and so is one that is only staged' (Get-Told $at) "$head-dirty"

    Is 'a build that fails takes the stamp along' (Get-Told $at 'no') "$head-dirty"
    Is 'and says so' $script:threw 'Compile failed.'
    Write-Text "$at/firmware/lvgl-js-bindings/src/build_stamp.cpp" 'left by a build that was killed'
    Is 'one that was left behind is replaced' (Get-Told $at) "$head-dirty"

    Is 'a copy without git builds, and says nothing' (Get-Told (New-Copy 'tarball')) 'null'
    Is 'and the build is fine there' $script:threw ''
    Is 'but has the time' ($script:stamp -match 'jsvm_build_time\(\) \{ return "2') True
    Is "a copy inside another repository does not take that one's commit" (Get-Told (New-Copy 'repo/inside')) 'null'
    $empty = New-Copy 'empty'
    $null = Invoke-Git $empty init
    Is 'nor is there one before the first commit' (Get-Told $empty) 'null'
    $broken = New-Repo 'broken'
    Write-Text "$broken/.git/index" 'not an index'
    Is 'nor where git cannot say what has changed' (Get-Told $broken) 'null'
    $env:PATH = $Bin
    Is 'without git on the PATH the build says nothing' (Get-Told $at) 'null'
    Is 'and is fine' $script:threw ''
} finally {
    $env:PATH = $PathBefore
    if (Test-Path $Temp) { Remove-Item -Recurse -Force $Temp }
}

Write-Host "`n$($script:passed) passed, $($script:failed) failed"
if ($script:failed) { exit 1 }
exit 0
