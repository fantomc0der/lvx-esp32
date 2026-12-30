# test-push.ps1 - push.ps1 against a fake board: what it waits for, what it says
# and the code it exits with.
#
#   .\tools\test-push.ps1      # in Windows PowerShell 5.1 and in PowerShell 7
#
# CI does not run it. The whole of push.ps1 runs here: New-Object is replaced for
# the serial port alone, and Start-Sleep by nothing. The fake prints the
# firmware's own lines, read out of its source, and answers the checksum by
# running the expression it was sent in Node.

$ErrorActionPreference = 'Stop'

$Repo = Split-Path $PSScriptRoot
$Push = Join-Path $Repo 'push.ps1'
$Src = Join-Path $Repo 'firmware/lvgl-js-bindings/src'
$Firmware = [IO.File]::ReadAllText((Join-Path $Src 'jsvm_app.cpp')) + [IO.File]::ReadAllText((Join-Path $Src 'jsvm_core.cpp'))
$null = [IO.File]::ReadAllText((Join-Path $Src 'js_bindings.h')) -match 'kJsvmMaxSerialLine = (\d+);'
$MaxLine = [int]$Matches[1]

# How each line starts. The rest of it comes from the source, so a line that
# push.ps1 no longer recognises fails the cases that need it.
$Says = @{
    receiving = '[app] receiving into %s'
    wrote     = '[app] wrote %u bytes to %s'
    unwritten = '[app] write to %s FAILED'
    aborted   = '[app] upload aborted: %s'
    tooLong   = '[app] path too long '
    running   = '[app] running %s'
    notFound  = '[app] %s not found'
    fallback  = '[app] falling back to the launcher'
    builtIn   = '[app] no launcher, using the built-in screen'
    error     = '[js] ERROR: %s'
    eval      = '[js] %s: eval %s in %lu ms'
    repl      = '[repl] %s'
}
foreach ($name in @($Says.Keys)) {
    # One literal that is a whole line: it ends in \n, or println() ends it.
    $start = [regex]::Escape($Says[$name])
    $rest = '(?:[^"\\]|\\[^n])*'
    $found = [regex]::Matches($Firmware, "`"(?<line>$start$rest)\\n`"|println\(`"(?<line>$start$rest)`"\)")
    if ($found.Count -ne 1) { throw "$($found.Count) lines in the firmware start with: $($Says[$name])" }
    $Says[$name] = $found[0].Groups['line'].Value
}

function Say([string]$Name) {
    $text = $Says[$Name]
    foreach ($a in $args) { $text = ([regex]'%l?[su]').Replace($text, ([string]$a).Replace('$', '$$'), 1) }
    return "$text`n"
}

# What the fake does is a list of lines for each step, as a script block that may
# use $board. A step left out does what a healthy board does.
class FakeBoard {
    [string]$NewLine; $Encoding; [bool]$DtrEnable; [bool]$RtsEnable; [int]$ReadTimeout
    [hashtable]$Does
    [bool]$Closed; [bool]$Uploading
    [string]$Dest; [string]$File = ''; [string]$Card = ''; [string]$Line = ''
    [string]$Out = ''
    [string]$Asked = ''            # the last line for the REPL
    [int]$Quiet = 0                 # reads that find nothing, before the next one
    [Collections.ArrayList]$Took = @()

    [scriptblock]$Sum; [int]$MaxLine

    FakeBoard([hashtable]$does, [scriptblock]$sum, [int]$maxLine) {
        $this.Does = $does; $this.Sum = $sum; $this.MaxLine = $maxLine
    }
    [void] Open() { }
    [void] Close() { $this.Closed = $true }
    [void] DiscardInBuffer() { $this.Out = ''; $this.Step('settle', {}) }

    # A few characters at a time, so that lines arrive in pieces.
    [string] ReadExisting() {
        if (($this.Does.unplugged -or $this.Does.dead) -and $this.Uploading) { throw 'the port is gone' }
        if ($this.Quiet -gt 0) { $this.Quiet--; return '' }
        $n = [Math]::Min(17, $this.Out.Length)
        $some = $this.Out.Substring(0, $n)
        $this.Out = $this.Out.Substring($n)
        return $some
    }
    [void] Write([string]$s) { $b = [Text.Encoding]::UTF8.GetBytes($s); $this.Write($b, 0, $b.Length) }
    [void] Write([byte[]]$buf, [int]$at, [int]$n) {
        if ($this.Does.dead -and $n -gt $this.MaxLine) { throw 'the port is still gone' }
        $this.Line += [Text.Encoding]::GetEncoding(28591).GetString($buf, $at, $n)
        while (($end = $this.Line.IndexOf("`n")) -ge 0) {
            $bytes = [Text.Encoding]::GetEncoding(28591).GetBytes($this.Line.Substring(0, $end))
            $this.Line = $this.Line.Substring($end + 1)
            $this.Take([Text.Encoding]::UTF8.GetString($bytes), $bytes.Length)
        }
    }
    [void] Step([string]$name, [scriptblock]$healthy) {
        $act = $healthy
        if ($this.Does.ContainsKey($name)) { $act = $this.Does[$name] }
        $this.Out += -join (& $act $this)
    }
    [void] Take([string]$s, [int]$bytes) {
        if ($this.Uploading -and $bytes -gt $this.MaxLine) {
            $this.Uploading = $false
            [void]$this.Took.Add('gave up')
        } elseif ($this.Uploading -and $s -eq 'app-end') {
            $this.Uploading = $false
            [void]$this.Took.Add('app-end')
            $this.Card = $this.File
            $this.Step('write', { param($b) Say wrote $b.File.Length $b.Dest })
            $this.Step('start', { param($b) Say running $b.Dest })
            $this.Step('eval', { param($b) Say eval $b.Dest ok 12 })
            $this.Step('after', {})
        } elseif ($this.Uploading) {
            if ($this.File -eq '') { $this.Step('upload', {}) }
            $this.File += "$s`n"
        } elseif ($s.StartsWith('app-begin ')) {
            [void]$this.Took.Add('app-begin')
            $this.Dest = $s.Substring(10)
            $this.Uploading = $true
            $this.Step('begin', { param($b) Say receiving $b.Dest })
        } else {
            [void]$this.Took.Add('sum')
            $this.Asked = $s
            $this.Step('sum', $this.Sum)
        }
    }
}

$Sum = {
    param($b)
    $ascii = { param($m) '\u{0:x4}' -f [int][char]$m.Value }
    $file = [regex]::Replace($b.Card, '[^ !#-\[\]-~]', $ascii)
    "const fs = { read: p => p === '$($b.Dest)' ? `"$file`" : null }; console.log($($b.Asked))" | node - | ForEach-Object { Say repl $_ }
}

# The one that push.ps1 opens is the fake. Everything else is made as usual.
function New-Object {
    if ($args[0] -eq 'System.IO.Ports.SerialPort') { return $board }
    Microsoft.PowerShell.Utility\New-Object @args
}
function Start-Sleep { }

$pass = 0
$fail = 0
$app = Join-Path ([IO.Path]::GetTempPath()) "test-push-$PID.js"
[IO.File]::WriteAllText($app, "// 21$([char]0xB0)`r`nconsole.log(`"\\ 'quoted'`");`n", (Microsoft.PowerShell.Utility\New-Object Text.UTF8Encoding $false))

# $Took is what the board was sent, in order.
function Test-Push([string]$Name, [hashtable]$Does, [int]$Code, [string[]]$Prints, [string]$Took, [hashtable]$With = @{}, [string]$Not) {
    $script:board = [FakeBoard]::new($Does, $Sum, $MaxLine)
    $global:LASTEXITCODE = -1
    $given = @{ Path = $app; Dest = '/apps/x.js'; Port = 'COM0'; TimeoutSec = 5 }
    foreach ($k in $With.Keys) { $given[$k] = $With[$k] }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $out = & { try { & $Push @given } catch { "THREW $_" } } 6>&1 | Out-String -Width 1000
    $wrong = @()
    if ($out.Contains('THREW ')) { $global:LASTEXITCODE = 1 }
    if ($LASTEXITCODE -ne $Code) { $wrong += "exit code $LASTEXITCODE, not $Code" }
    foreach ($p in $Prints) { if (-not $out.Contains($p)) { $wrong += "does not print '$p'" } }
    if ($Not -and $out.Contains($Not)) { $wrong += "prints '$Not'" }
    if (($board.Took -join ' ') -ne $Took) { $wrong += "sent '$($board.Took -join ' ')', not '$Took'" }
    if (-not $board.Closed) { $wrong += 'left the port open' }
    if ($clock.Elapsed.TotalSeconds -gt $given.TimeoutSec + 5) { $wrong += "took $($clock.Elapsed.TotalSeconds) s" }
    if ($board.RtsEnable -or -not $board.DtrEnable) { $wrong += 'set RTS or cleared DTR' }
    if ($wrong) {
        $script:fail++
        Write-Host "FAIL $Name - $($wrong -join '; ')`n$out"
    } else {
        $script:pass++
        Write-Host "PASS $Name"
    }
}

$Whole = 'app-begin app-end sum'
$Boot = { "ESP-ROM:esp32s3-20210327`n" }
$Silent = {}
$Quick = @{ TimeoutSec = 1 }
$Threw = { param($b) (Say error 'SyntaxError: no'), "    at $($b.Dest):1:1`n", (Say eval $b.Dest FAILED 3), (Say fallback), (Say running /app.js), (Say eval /app.js ok 70) }
$Damage = { param($b) $b.Card = $b.Card.Replace('quoted', 'quted'); Say wrote 1 $b.Dest }

try {
    # ---- the healthy board
    Test-Push 'a push that goes well is verified' @{} 0 '[js] /apps/x.js: eval ok in 12 ms', 'verified: 36 chars, checksum ' $Whole
    Test-Push 'an evaluation that takes long is waited for' @{ eval = { param($b) $b.Quiet = 3000; Say eval $b.Dest ok 9000 } } 0 'eval ok in 9000 ms', 'verified: ' $Whole
    Test-Push 'and so is the checksum' @{ sum = { param($b) $b.Quiet = 3000; "PASS late SUM 1 1`n", (& $Sum $b) } } 0 'PASS late', 'verified: ' $Whole
    Test-Push 'a line that starts like the checksum is not it' @{ sum = { param($b) "[repl] SUM 1 1 more`n", (& $Sum $b) } } 0 'SUM 1 1 more', 'verified: ' $Whole
    Test-Push '-NoVerify does not ask for the checksum' @{} 0 'eval ok', 'NoVerify set' 'app-begin app-end' @{ NoVerify = $true } 'verified'
    Test-Push 'the time before app-begin and the upload do not count' @{ settle = { [Threading.Thread]::Sleep(1100) }; upload = { [Threading.Thread]::Sleep(1100) } } 0 'verified: ' $Whole $Quick

    Test-Push 'what the board says during the upload is read as it comes' @{ upload = { "chat`n" }; write = { param($b) if ($b.Out) { "unread`n" }; Say wrote 1 $b.Dest } } 0 'chat', 'verified: ' $Whole @{} 'unread'
    Test-Push 'a path with regex characters in it' @{} 0 'verified: ' $Whole @{ Dest = '/apps/x+(1).js' }
    Test-Push 'an example''s built .js goes to /apps under its own name' @{} 0 '[js] /apps/focus.js: eval ok', 'verified: ' $Whole @{ Path = (Join-Path $PSScriptRoot '..\examples\focus\focus.js'); Dest = '' }

    # ---- -Until
    $after = @{ after = { param($b) $b.Quiet = 50; "PASS one`r`n", "TEST 2 passed`r`n" } }
    Test-Push '-Until listens on after the evaluation, and the checksum comes after' (@{ sum = { param($b) if ($b.Out) { "asked too early`n" }; Say repl 'SUM 1 1' } } + $after) 2 'PASS one', 'TEST 2 passed' $Whole @{ Until = 'TEST \d+ passed' } 'asked too early'
    Test-Push '-Until with a line that comes' $after 0 'TEST 2 passed', 'verified: ' $Whole @{ Until = '^TEST \d+ passed$' }
    Test-Push '-Until and -NoVerify together' $after 0 'TEST 2 passed', 'NoVerify set' 'app-begin app-end' @{ Until = 'TEST \d+ passed'; NoVerify = $true }
    Test-Push '-Until takes a line printed during the evaluation' @{ eval = { param($b) "TEST 2 passed`n", (Say eval $b.Dest ok 5) } } 0 'verified: ' $Whole @{ Until = 'TEST'; TimeoutSec = 2 }
    Test-Push '-Until does not take a line of the script before' @{ upload = { "TEST 2 passed`n" }; write = { param($b) "TEST 2 passed`n", (Say wrote 1 $b.Dest), "TEST 2 passed`n" } } 7 'NO MATCH' 'app-begin app-end' @{ Until = 'TEST'; TimeoutSec = 1 }
    Test-Push '-Until minds case' $after 7 'NO MATCH' 'app-begin app-end' @{ Until = 'test'; TimeoutSec = 1 }
    Test-Push 'and so during the evaluation' @{ eval = { param($b) "TEST 2 passed`n", (Say eval $b.Dest ok 5) } } 7 'NO MATCH' 'app-begin app-end' @{ Until = 'test'; TimeoutSec = 1 }
    Test-Push '-Until does not wait for a script that threw' @{ eval = $Threw } 3 'EVAL FAILED' $Whole @{ Until = 'TEST'; TimeoutSec = 2 }

    # ---- a script that does not run
    Test-Push 'a script that throws is still verified' @{ eval = $Threw } 3 'verified: ', 'EVAL FAILED - /apps/x.js is on the board, and it throws: [js] ERROR: SyntaxError: no' $Whole
    Test-Push 'and reported with -NoVerify' @{ eval = $Threw } 3 'EVAL FAILED' 'app-begin app-end' @{ NoVerify = $true } 'verified'
    Test-Push 'and a damaged file is reported as that' @{ write = $Damage; eval = $Threw } 2 'MISMATCH', 'EVAL FAILED' $Whole @{} 'verified: '
    Test-Push 'an eval line after a stack with no newline' @{ eval = { param($b) (Say error no), ('own stack' + (Say eval $b.Dest FAILED 3)), (Say fallback) } } 3 'EVAL FAILED' $Whole
    Test-Push 'a script that quotes the eval line' @{ eval = { param($b) "not [js] $($b.Dest): eval ok in 1 ms`n"; & $Threw $b } } 3 'EVAL FAILED' $Whole
    Test-Push 'a path too long to run' @{ start = { Say tooLong 127 /apps/x.js }; eval = $Silent } 4 'verified: ', 'the path is too long' $Whole
    Test-Push 'a file that cannot be loaded' @{ start = { (Say notFound /apps/x.js), (Say fallback), (Say running /app.js) }; eval = $Silent } 4 'verified: ', 'could not load it' $Whole
    Test-Push 'an engine that does not start' @{ eval = { (Say fallback), (Say running /app.js) } } 4 'could not load it' $Whole
    Test-Push 'the same for the launcher' @{ eval = { Say builtIn } } 4 'could not load it' $Whole @{ Dest = '/app.js' }
    Test-Push 'another script launched in its place' @{ start = { Say running /apps/x.jsx }; eval = $Silent } 4 'another script' $Whole

    # ---- a file that does not arrive
    Test-Push 'a failed write' @{ write = { param($b) Say unwritten $b.Dest }; start = $Silent; eval = $Silent } 5 'could not write' 'app-begin app-end'
    Test-Push 'an upload the board gave up on' @{ write = { Say aborted why }; start = $Silent; eval = $Silent } 5 'gave up on the upload' 'app-begin app-end'
    Test-Push 'what the script before did to the same path does not count' @{ upload = { param($b) (Say running $b.Dest), (Say eval $b.Dest ok 1), (Say fallback) }; write = { param($b) Say unwritten $b.Dest }; start = $Silent; eval = $Silent } 5 'could not write' 'app-begin app-end'
    Test-Push 'a damaged file' @{ write = $Damage } 2 'eval ok', 'MISMATCH', 'length   local 36  board 35' $Whole @{} 'verified'
    Test-Push 'one of the same length' @{ write = { param($b) $b.Card = $b.Card.Replace('quoted', 'qouted'); Say wrote 1 $b.Dest } } 2 'MISMATCH', 'length   local 36  board 36' $Whole
    Test-Push 'one with the same checksum' @{ write = { param($b) $b.Card += [char]0; Say wrote 1 $b.Dest } } 2 'MISMATCH', 'length   local 36  board 37' $Whole
    Test-Push 'a file that is not there to read back' @{ write = { param($b) $b.Dest = '/gone.js'; Say wrote 1 /apps/x.js }; start = { Say running /apps/x.js }; eval = { Say eval /apps/x.js ok 1 } } 2 'SUM failed: TypeError', 'NOT VERIFIED' $Whole
    Test-Push 'the port failing during the upload' @{ unplugged = $true } 1 'the port is gone' 'app-begin gave up'
    Test-Push 'and staying gone still closes it' @{ dead = $true } 1 'the port is gone' 'app-begin'

    # ---- a board that does not answer
    Test-Push 'no answer to app-begin sends nothing, and leaves no upload open' @{ begin = $Silent } 6 'did not answer app-begin' 'app-begin gave up' $Quick
    Test-Push 'no word of the write' @{ write = $Silent; start = $Silent; eval = $Silent } 6 'did not say in 1 s whether it wrote' 'app-begin app-end' $Quick
    Test-Push 'an evaluation that does not end' @{ eval = $Silent } 6 'was not done evaluating it after 1 s', 'may still be fine' 'app-begin app-end' $Quick 'MISMATCH'
    Test-Push 'no checksum' @{ sum = $Silent } 6 'did not read /apps/x.js back', 'may still be fine' $Whole $Quick
    Test-Push 'no checksum after a script that threw' @{ eval = $Threw; sum = $Silent } 6 'did not read /apps/x.js back', 'EVAL FAILED' $Whole $Quick

    # ---- a board that restarts
    Test-Push 'a restart before the upload' @{ begin = $Boot } 8 'before it took the file' 'app-begin gave up'
    Test-Push 'a restart during the upload' @{ upload = $Boot; write = $Silent; start = $Silent; eval = $Silent } 8 'before it said that it wrote' 'app-begin app-end'
    Test-Push 'a restart during the evaluation' @{ eval = $Boot } 8 'before it finished evaluating' 'app-begin app-end'
    Test-Push 'a restart while listening' @{ after = $Boot } 8 'before a line matched' 'app-begin app-end' @{ Until = 'TEST' }
    Test-Push 'a restart before the checksum' @{ sum = $Boot } 8 'before it read /apps/x.js back' $Whole
} finally {
    Remove-Item $app
}

Write-Host "`n$pass passed, $fail failed"
exit [int]($fail -gt 0)
