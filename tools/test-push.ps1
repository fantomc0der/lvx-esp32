# test-push.ps1 - push.ps1 against a fake board: what it waits for, what it says
# and the code it exits with.
#
#   .\tools\test-push.ps1      # in Windows PowerShell 5.1 and in PowerShell 7
#
# CI runs it in PowerShell 7 on Linux, so Windows PowerShell is yours to run. The
# whole of push.ps1 runs here: New-Object is replaced for the serial port alone,
# and Start-Sleep by a note that there was a gap. The fake prints the firmware's
# own lines, read out of its source, and answers the checksum by running the
# expression it was sent in Node.

$ErrorActionPreference = 'Stop'

$Repo = Split-Path $PSScriptRoot
$Push = Join-Path $Repo 'push.ps1'
$Src = Join-Path $Repo 'firmware/lvgl-js-bindings/src'
$Firmware = [IO.File]::ReadAllText((Join-Path $Src 'jsvm_app.cpp')) + [IO.File]::ReadAllText((Join-Path $Src 'jsvm_core.cpp'))
$null = [IO.File]::ReadAllText((Join-Path $Src 'js_bindings.h')) -match 'kJsvmMaxSerialLine = (\d+);'
$MaxLine = [int]$Matches[1]
if ([IO.File]::ReadAllText((Join-Path $Src 'js_bindings.h')) -notmatch 'kJsvmSerialRxBytes = kJsvmMaxSerialLine \+ (\d+);') { throw 'kJsvmSerialRxBytes not found' }
$RxBytes = $MaxLine + [int]$Matches[1]
if ($Firmware -notmatch 'kUploadIdleMs = (\d+);') { throw 'kUploadIdleMs not found' }
$IdleMs = [int]$Matches[1]
if ($Firmware -notmatch 'kUploadGoneMs = (\d+);') { throw 'kUploadGoneMs not found' }
$GoneMs = [int]$Matches[1]
if ([IO.File]::ReadAllText((Join-Path $Src 'write_file.h')) -notmatch '(?s)kJsvmMaxPath = (\d+);.*kJsvmMaxUploadPath = kJsvmMaxPath - (\d+);') { throw 'kJsvmMaxUploadPath not found' }
$MaxPath = [int]$Matches[1] - [int]$Matches[2]
$Reasons = [regex]::Matches($Firmware, 'abortUpload\("([^"]+)"\)') | ForEach-Object { $_.Groups[1].Value }
if (@($Reasons).Count -lt 4) { throw "$(@($Reasons).Count) reasons to abort an upload in the firmware" }

# How each line starts. The rest of it comes from the source, so a line that
# push.ps1 no longer recognises fails the cases that need it.
$Says = @{
    receiving = '[app] receiving into %s'
    wrote     = '[app] wrote %u bytes to %s'
    unwritten = '[app] write to %s FAILED'
    aborted   = '[app] upload aborted: %s'
    again     = '[app] no app-end, accepting input again'
    ignored   = '[app] input ignored: '
    tooLong   = '[app] path too long '
    running   = '[app] running %s'
    notFound  = '[app] %s not found'
    fallback  = '[app] falling back to the launcher'
    builtIn   = '[app] no launcher, using the built-in screen'
    error     = '[js] ERROR: %s'
    rejected  = '[js] ERROR: a promise was rejected and nothing handled it: %s'
    ended     = '[js] ERROR: the script did not return for '
    instead   = '[app] %s while %s ran, '
    eval      = '[js] %s: eval %s in %lu ms'
    repl      = '[repl] %s'
    noVm      = '[repl] no VM running'
    noFolder  = '[fs] mkdir %s%s FAILED'
}
foreach ($name in @($Says.Keys)) {
    # One literal that is a whole line: it ends in \n, or println() ends it.
    $start = [regex]::Escape($Says[$name])
    $rest = '(?:[^"\\]|\\[^n])*'
    $found = [regex]::Matches($Firmware, "`"(?<line>$start$rest)\\n`"|println\(`"(?<line>$start$rest)`"\)")
    if ($found.Count -ne 1) { throw "$($found.Count) lines in the firmware start with: $($Says[$name])" }
    $Says[$name] = $found[0].Groups['line'].Value
}

# What the last of them says of a script that hangs.
if ($Firmware -cnotmatch 'kHung\[\] = "(?<text>[^"]+)"') { throw 'The firmware has no kHung' }
$Hung = $Matches['text']

# And what it says, as it starts, of a script that took the board down.
if ($Firmware -cnotmatch 'return "(?<text>the board crashed \(panic\))"') { throw 'The firmware does not say that the board crashed' }
$Crashed = $Matches['text']

function Say([string]$Name) {
    $text = $Says[$Name]
    foreach ($a in $args) { $text = ([regex]'%l?[su]').Replace($text, ([string]$a).Replace('$', '$$'), 1) }
    return "$text`n"
}

# What the fake does is a list of lines for each step, as a script block that may
# use $board. A step left out does what a healthy board does.
class FakeBoard {
    [string]$NewLine; $Encoding; [bool]$DtrEnable; [bool]$RtsEnable; [int]$ReadTimeout; [int]$WriteTimeout = -1
    [hashtable]$Does
    [bool]$Opened; [bool]$Closed; [bool]$Uploading
    [string]$Dest; [string]$File = ''; [string]$Card = ''; [string]$Line = ''
    [string]$Out = ''
    [string]$Asked = ''            # the last line for the REPL
    [int]$Piece = 17                # the most that one read gets
    [int]$Quiet = 0                 # reads that find nothing, before the next one
    [Collections.ArrayList]$Took = @()

    # Like the firmware, it discards what comes in after it gives up on an upload,
    # or after its receive buffer filled, until nothing has come for this long.
    [int]$DiscardMs = 0
    [Diagnostics.Stopwatch]$Since = [Diagnostics.Stopwatch]::StartNew()
    [bool]$Gone                     # the port has failed
    [int]$Burst = 0                 # bytes since the last gap
    [int]$MaxBurst = 0
    [string]$Hung = ''              # a write that would never have ended

    [scriptblock]$Sum; [int]$MaxLine; [int]$RxBytes

    FakeBoard([hashtable]$does, [scriptblock]$sum, [int]$maxLine, [int]$rxBytes) {
        $this.Does = $does; $this.Sum = $sum; $this.MaxLine = $maxLine; $this.RxBytes = $rxBytes
    }
    [void] Open() {
        if ($this.Does.noPort) { throw 'there is no such port' }
        $this.Opened = $true
    }
    [void] NeedsOpen() { if (-not $this.Opened -or $this.Closed) { throw 'the port is closed' } }
    [void] Close() { $this.Closed = $true }
    [void] DiscardInBuffer() { $this.NeedsOpen(); $this.Out = ''; $this.Step('settle', {}) }

    # A few characters at a time, so that lines arrive in pieces.
    [string] ReadExisting() {
        $this.NeedsOpen()
        if (($this.Does.unplugged -or $this.Does.dead) -and $this.Uploading) { $this.Gone = $true; throw 'the port is gone' }
        $this.Listen()
        if ($this.Quiet -gt 0) { $this.Quiet--; return '' }
        $n = [Math]::Min($this.Piece, $this.Out.Length)
        $some = $this.Out.Substring(0, $n)
        $this.Out = $this.Out.Substring($n)
        return $some
    }
    [void] Listen() {
        if ($this.DiscardMs -and $this.Since.ElapsedMilliseconds -ge $this.DiscardMs) {
            $ms = $this.DiscardMs
            $this.DiscardMs = 0
            if ($ms -eq 2000) { $this.Step('again', { Say again }) }
        }
    }
    # The end of an upload that heard nothing for kUploadIdleMs.
    [string] GoIdle() {
        $this.Uploading = $false
        $this.Line = ''
        [void]$this.Took.Add('idle')
        return Say again
    }
    [void] Discard([int]$ms) { $this.DiscardMs = $ms; $this.Line = ''; $this.Since.Restart() }
    [void] Write([string]$s) { $b = [Text.Encoding]::UTF8.GetBytes($s); $this.Write($b, 0, $b.Length) }
    [void] Write([byte[]]$buf, [int]$at, [int]$n) {
        $this.NeedsOpen()
        if ($this.Does.dead -and $this.Gone) { throw 'the port is still gone' }
        if ($this.Does.stuck -and $this.Took.Count) {
            if ($this.WriteTimeout -le 0) { $this.Hung = "a write of $n bytes" }
            throw 'the write timed out'
        }
        $this.Burst += $n
        $this.MaxBurst = [Math]::Max($this.Burst, $this.MaxBurst)
        $this.Listen()
        if ($this.DiscardMs) {
            if (($this.Took -join ' ') -notmatch 'discarded$') { [void]$this.Took.Add('discarded') }
            $this.Since.Restart()
            return
        }
        $this.Line += [Text.Encoding]::GetEncoding(28591).GetString($buf, $at, $n)
        if ($this.Line.Length -ge $this.RxBytes - 1) {
            [void]$this.Took.Add('ignored')
            $this.Step('ignored', { Say ignored })
            $this.Discard(50)
        }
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
            if ($this.Line) { [void]$this.Took.Add('discarded') }
            $this.Step('gaveUp', { Say aborted why })
            $this.Discard(2000)
        } elseif ($s.StartsWith('app-begin ')) {
            [void]$this.Took.Add('app-begin')
            $this.Dest = $s.Substring(10)
            $this.File = ''
            $this.Uploading = $true
            $this.Step('begin', { param($b) Say receiving $b.Dest })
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
        } elseif ($s -eq '') {
        } elseif ($s -notmatch 'fs\.read') {
            $this.Asked = $s.Trim('"')
            if ($this.Asked -ne 'SUM asked') { [void]$this.Took.Add('repl') }
            $this.Step('repl', { param($b) Say repl $b.Asked })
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
function Start-Sleep {
    if ($args[1] -isnot [int]) { throw "a gap of $($args[1])" }
    $board.Burst = 0
}

$pass = 0
$fail = 0
$app = Join-Path ([IO.Path]::GetTempPath()) "test-push-$PID.js"
$odd = Join-Path ([IO.Path]::GetTempPath()) "test-push-$PID-odd.js"
[IO.File]::WriteAllText($app, "// 21$([char]0xB0)`r`nconsole.log(`"\\ 'quoted'`");`n", (Microsoft.PowerShell.Utility\New-Object Text.UTF8Encoding $false))

# $Took is what the board was sent, in order. $Extra is how many seconds a case may take on
# top of its -TimeoutSec, so that a wait that ignores that fails the quick ones.
function Test-Push([string]$Name, [hashtable]$Does, [int]$Code, [string[]]$Prints, [string]$Took, [hashtable]$With = @{}, [string]$Not, [int]$Extra = 5) {
    $script:board = [FakeBoard]::new($Does, $Sum, $MaxLine, $RxBytes)
    $global:LASTEXITCODE = -1
    $given = @{ Path = $app; Dest = '/apps/x.js'; Port = 'COM0'; TimeoutSec = 5 }
    foreach ($k in $With.Keys) { $given[$k] = $With[$k] }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $out = & { try { & $Push @given } catch { "THREW $_" } } 6>&1 | Out-String -Width 1000
    $wrong = @()
    if ($LASTEXITCODE -ne $Code) { $wrong += "exit code $LASTEXITCODE, not $Code" }
    foreach ($p in $Prints) { if (-not $out.Contains($p)) { $wrong += "does not print '$p'" } }
    if ($Not -and $out.Contains($Not)) { $wrong += "prints '$Not'" }
    if (($board.Took -join ' ') -ne $Took) { $wrong += "sent '$($board.Took -join ' ')', not '$Took'" }
    if ($out.Contains('THREW ')) { $wrong += 'throws' }
    if ($board.Opened -and -not $board.Closed) { $wrong += 'left the port open' }
    if ($board.Hung) { $wrong += "set no timeout for $($board.Hung) that hangs" }
    if ($board.MaxBurst -gt 256) { $wrong += "sent $($board.MaxBurst) bytes with no gap" }
    if ($clock.Elapsed.TotalSeconds -gt ($given.TimeoutSec -as [int]) + $Extra) { $wrong += "took $($clock.Elapsed.TotalSeconds) s" }
    if ($board.Opened -and ($board.RtsEnable -or -not $board.DtrEnable)) { $wrong += 'set RTS or cleared DTR' }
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
    # Everything else has to fit into the time that is given, on a PC with other work too.
    Test-Push 'the time before app-begin and the upload do not count' @{ settle = { [Threading.Thread]::Sleep(4100) }; upload = { [Threading.Thread]::Sleep(4100) } } 0 'verified: ' $Whole @{ TimeoutSec = 4 } -Extra 15

    Test-Push 'what the board says during the upload is read as it comes' @{ upload = { "chat`n" }; write = { param($b) if ($b.Out) { "unread`n" }; Say wrote 1 $b.Dest } } 0 'chat', 'verified: ' $Whole @{} 'unread'
    Test-Push 'a path with regex characters in it' @{} 0 'verified: ' $Whole @{ Dest = '/apps/x+(1).js' }
    Test-Push 'an example''s built .js goes to /apps under its own name' @{} 0 '[js] /apps/focus.js: eval ok', 'verified: ' $Whole @{ Path = (Join-Path $Repo 'examples/focus/focus.js'); Dest = '' }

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

    # ---- an error that ends nothing, while -Until listens
    $named = 'The last error that the board reported meanwhile: '
    foreach ($kind in 'error', 'rejected') {
        $line = (Say $kind 'Error: lost').TrimEnd()
        Test-Push "-Until listens on after an error ($kind)" @{ after = { $line, "`n    at f (/apps/x.js:1:1)`n", "TEST 2 passed`n" }.GetNewClosure() } 0 $line, 'verified: ' $Whole @{ Until = 'TEST' } $named
        Test-Push "and names it if the line does not come ($kind)" @{ after = { $line, "`n    at f (/apps/x.js:1:1)`n" }.GetNewClosure() } 7 'NO MATCH', "$named$line" 'app-begin app-end' @{ Until = 'TEST'; TimeoutSec = 1 }
    }
    Test-Push 'but not one of the script before' @{ write = { param($b) (Say wrote 1 $b.Dest), (Say rejected 'Error: old') } } 7 'NO MATCH', 'Error: old' 'app-begin app-end' @{ Until = 'TEST'; TimeoutSec = 1 } $named

    # ---- one that the board ends while -Until listens
    $hangs = @{ after = { param($b) $b.Quiet = 50; "PASS one`n", (Say error 'InternalError: interrupted'), "    at $($b.Dest):1:1", (Say ended 5000), (Say instead $Hung $b.Dest 'opening the launcher'), (Say running /app.js), (Say eval /app.js ok 70) } }
    $theEnd = '[app] a call did not return while /apps/x.js ran, opening the launcher'
    Test-Push '-Until does not wait for a script that was ended' $hangs 9 'PASS one', 'verified: ', "ENDED - the board evaluated /apps/x.js, and ended it before a line matched 'TEST': ", $theEnd $Whole @{ Until = 'TEST' } 'NO MATCH'
    Test-Push 'and with -NoVerify' $hangs 9 'ENDED - ' 'app-begin app-end' @{ Until = 'TEST'; NoVerify = $true } 'verified'
    Test-Push 'and a damaged file is reported as that then too' ($hangs + @{ write = $Damage }) 2 'MISMATCH', 'ENDED - ' $Whole @{ Until = 'TEST' }
    Test-Push '-Until with a line that came before the end' $hangs 0 'verified: ' $Whole @{ Until = 'PASS one' } 'ENDED - '
    Test-Push '-Until that waits for the end itself' $hangs 0 $theEnd, 'verified: ' $Whole @{ Until = 'did not return while' } 'ENDED - '
    Test-Push 'the end of another script that it started is not its own' @{ after = { (Say running /next.js), (Say ended 5000), (Say instead $Hung /next.js 'opening the launcher'), (Say running /apps/x.js), "TEST 2 passed`n" } } 0 'verified: ' $Whole @{ Until = 'TEST' } 'ENDED - '

    # ---- a script that does not run
    Test-Push 'a script that throws is still verified' @{ eval = $Threw } 3 'verified: ', 'EVAL FAILED - /apps/x.js is on the board, and it throws: [js] ERROR: SyntaxError: no' $Whole
    Test-Push 'one that hangs is reported as that' @{ eval = { param($b) (Say error 'InternalError: interrupted'), "    at $($b.Dest):1:1`n", (Say ended 5000), (Say eval $b.Dest FAILED 5001), (Say fallback) } } 3 'verified: ', 'EVAL FAILED - /apps/x.js is on the board, and it throws: [js] ERROR: the script did not return for 5000 ms and was ended' $Whole
    Test-Push 'and one that throws, with -NoVerify' @{ eval = $Threw } 3 'EVAL FAILED' 'app-begin app-end' @{ NoVerify = $true } 'verified'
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
    Test-Push 'and one for want of a folder' @{ write = { param($b) (Say noFolder '' /apps), (Say unwritten $b.Dest) }; start = $Silent; eval = $Silent } 5 'could not write /apps/x.js: [fs] mkdir /apps FAILED' 'app-begin app-end'
    Test-Push 'an upload the board gave up on' @{ write = { Say aborted why }; start = $Silent; eval = $Silent } 5 'gave up on the upload' 'app-begin app-end'
    Test-Push 'what the script before did to the same path does not count' @{ upload = { param($b) (Say running $b.Dest), (Say eval $b.Dest ok 1), (Say fallback) }; write = { param($b) Say unwritten $b.Dest }; start = $Silent; eval = $Silent } 5 'could not write' 'app-begin app-end'
    Test-Push 'a damaged file' @{ write = $Damage } 2 'eval ok', 'MISMATCH', 'length   local 36  board 35' $Whole @{} 'verified'
    Test-Push 'one of the same length' @{ write = { param($b) $b.Card = $b.Card.Replace('quoted', 'qouted'); Say wrote 1 $b.Dest } } 2 'MISMATCH', 'length   local 36  board 36' $Whole
    Test-Push 'one with the same checksum' @{ write = { param($b) $b.Card += [char]0; Say wrote 1 $b.Dest } } 2 'MISMATCH', 'length   local 36  board 37' $Whole
    Test-Push 'a file that is not there to read back' @{ write = { param($b) $b.Dest = '/gone.js'; Say wrote 1 /apps/x.js }; start = { Say running /apps/x.js }; eval = { Say eval /apps/x.js ok 1 } } 2 'SUM failed: TypeError', 'NOT VERIFIED' $Whole

    # ---- behind a push that was stopped, which left its app-begin and an overlong line
    $Left = { param($to) "app-begin $to`n$('x' * ($MaxLine + 1))`n" }
    $Again = 'app-begin gave up discarded app-begin app-end sum'
    Test-Push 'a push behind a stopped one to the same path' @{ settle = { param($b) $b.Line = & $Left /apps/x.js } } 0 'accepting input again', 'verified: ' $Again
    Test-Push 'and behind one to another path' @{ settle = { param($b) $b.Line = & $Left /apps/y.js } } 0 'receiving into /apps/y.js', 'verified: ' $Again
    Test-Push 'a board that is discarding already' @{ settle = { param($b) $b.Discard(2000) } } 0 'accepting input again', 'verified: ' 'discarded app-begin app-end sum'
    Test-Push 'one that stopped just before app-begin came' @{ settle = { Say again } } 0 'accepting input again', 'verified: ' $Whole
    Test-Push 'a push behind two stopped ones, which fill the buffer' @{ settle = { param($b) $b.Line = (& $Left /apps/x.js) + (& $Left /apps/x.js).Substring(0, 230) } } 0 'input ignored', 'verified: ' 'ignored app-begin app-end sum'
    Test-Push 'a buffer that was full just before app-begin came' @{ settle = { Say ignored } } 0 'input ignored', 'verified: ' $Whole
    Test-Push 'a board that is not done discarding in time' @{ settle = { param($b) $b.Discard(2000) } } 6 'did not answer app-begin' 'discarded' $Quick
    Test-Push 'two rounds of discarding' @{ settle = { param($b) $b.Discard(2000) }; again = { param($b) if ($b.Took -notcontains 'again') { [void]$b.Took.Add('again'); $b.Discard(2000) }; Say again } } 0 'verified: ' 'discarded again discarded app-begin app-end sum' @{ TimeoutSec = 10 }
    Test-Push 'a board that says it is ignoring input until the time is up' @{ settle = { param($b) $b.Line = & $Left /apps/x.js } } 6 'It was ignoring input' 'app-begin gave up discarded' $Quick 'RESET'
    Test-Push 'and one that took input again and does not answer' @{ settle = { param($b) $b.Discard(2000) }; begin = $Silent } 6 'press RESET' 'discarded app-begin gave up' @{ TimeoutSec = 3 } 'It was ignoring'
    Test-Push 'a restart right after input was ignored' @{ begin = { (Say ignored), (& $Boot) } } 8 'before it took the file' 'app-begin gave up'

    # ---- an upload that ends early
    foreach ($why in $Reasons) {
        foreach ($gap in 25, 1000) {
            Test-Push "an upload aborted, $gap ms apart: $why" @{ upload = { param($b) $b.Piece = 400; $b.Uploading = $false; "chat`n", (Say aborted $why) }.GetNewClosure() } 5 'chat', "[app] upload aborted: $why; ", "gave up on the upload ($why) and left /apps/x.js" 'app-begin' @{ LineDelayMs = $gap } 'paused'
        }
        Test-Push "and then silence: $why" @{ upload = { param($b) $b.Piece = 400; $b.Uploading = $false; (Say aborted $why), (Say again) } } 5 "gave up on the upload ($why)", 'accepting input again' 'app-begin' @{} 'paused'
    }
    Test-Push 'what the board said before the port failed is shown' @{ upload = { param($b) $b.Piece = 400; $b.Does.stuck = $true; 'last words' } } 1 'last words', 'the write timed out' 'app-begin'
    Test-Push 'and so is a line with no end' @{ write = { 'half a line' }; start = $Silent; eval = $Silent } 6 'half a line', 'NO ANSWER' 'app-begin app-end' $Quick

    # ---- behind a push that was killed, which left no overlong line
    Test-Push 'an upload left open' @{ settle = { param($b) $b.Uploading = $true; $b.File = "old`n" } } 0 'verified: ' $Whole
    Test-Push 'one left in the middle of a line' @{ settle = { param($b) $b.Uploading = $true; $b.Line = 'const half = "of a' } } 0 'verified: ' $Whole
    Test-Push 'an app-begin that the board had yet to read' @{ settle = { param($b) $b.Line = "app-begin /apps/x.js`n" } } 0 'verified: ' 'app-begin app-begin app-end sum'
    Test-Push 'an upload that ended by itself just before app-begin came' @{ settle = { param($b) $b.GoIdle() } } 0 'accepting input again', 'verified: ' 'idle app-begin app-end sum'
    Test-Push 'a checksum line left half sent' @{ settle = { param($b) $b.Line = '(() => { try { const s = fs.' } } 0 'verified: ' 'repl app-begin app-end sum'
    Test-Push 'a push that paused until the board gave up on it' @{ upload = { param($b) $b.Piece = 99; $b.GoIdle() }; repl = { Say error no } } 5 'the push paused for so long' 'app-begin idle'
    Test-Push 'and one that paused right before app-end' @{ upload = { param($b) $b.Quiet = 50; $b.GoIdle() }; repl = { Say error no } } 5 'the push paused for so long' 'app-begin idle repl repl'

    Test-Push 'a restart right after app-begin' @{ begin = { param($b) (Say receiving $b.Dest), (& $Boot) } } 8 'before it took the file' 'app-begin gave up'

    # ---- a port that fails, or stops taking data
    Test-Push 'a port that stops taking the file' @{ stuck = $true } 1 'the write timed out' 'app-begin'
    Test-Push 'and one that stops after app-begin' @{ stuck = $true; begin = $Silent } 6 'did not answer app-begin' 'app-begin' $Quick
    Test-Push 'the port failing during the upload' @{ unplugged = $true } 1 'the port is gone' 'app-begin gave up'
    Test-Push 'and staying gone still closes it' @{ dead = $true } 1 'the port is gone' 'app-begin'

    # ---- a checksum line with no checksum for an answer
    Test-Push 'no engine to read the file back' @{ eval = { (Say fallback), (Say builtIn) }; sum = { Say noVm }; repl = { Say noVm } } 2 'no VM running', 'NOT VERIFIED', 'could not load it' $Whole
    Test-Push 'an error for an answer' @{ sum = { Say error 'InternalError: out of memory' } } 2 'out of memory', 'it says why above' $Whole
    Test-Push 'some other answer' @{ sum = { Say repl '(unprintable)' } } 2 'NOT VERIFIED' $Whole
    Test-Push 'an error of the script before the answer' @{ sum = { param($b) (Say error 'Error: from a timer'), (& $Sum $b) } } 0 'from a timer', 'verified: ' $Whole

    # ---- nothing sent
    Test-Push 'no file named' @{} 1 'which script' '' @{ Path = '' }
    Test-Push 'a file that is not there' @{} 1 'no-such-file.js' '' @{ Path = 'no-such-file.js' }
    Test-Push 'a file outside app with no -Dest' @{} 1 'Pass -Dest' '' @{ Dest = '' }
    foreach ($bad in 0, 9, 10, 31) { Test-Push "a -Dest with a U+00$('{0:X2}' -f $bad)" @{} 1 "-Dest has a control character in it, U+00$('{0:X2}' -f $bad)" '' @{ Dest = "/apps/x.js$([char]$bad)y" } }
    # In bytes of UTF-8, and without the prefix, which the board takes off first.
    $accents = '/' + ([string][char]0xE9) * (($MaxPath - 2) / 2)
    foreach ($root in '', 'flash:') {
        Test-Push "a -Dest as long as one can be, '$root'" @{} 0 'verified: ' $Whole @{ Dest = "$root$accents" + 'x' }
        Test-Push "a -Dest of a byte more, '$root'" @{} 1 "-Dest is $($MaxPath + 1) bytes, and the board takes no path over $MaxPath" '' @{ Dest = "$root$accents" + 'xy' }
    }
    Test-Push 'a prefix in capitals is part of the path' @{} 1 "-Dest is $($MaxPath + 6) bytes" '' @{ Dest = "FLASH:$accents" + 'x' }
    Test-Push 'an -Until that is no regex' @{} 1 '-Until' '' @{ Until = '(' }
    foreach ($bad in 0, 86401, 'soon') { Test-Push "-TimeoutSec $bad" @{} 1 '-TimeoutSec' '' @{ TimeoutSec = $bad } }
    Test-Push '-TimeoutSec that is not whole is rounded' @{ begin = $Silent } 6 'did not answer app-begin in 1 s' 'app-begin gave up' @{ TimeoutSec = '0.6' }
    foreach ($bad in -1, 1001, 'slow') { Test-Push "-LineDelayMs $bad" @{} 1 '-LineDelayMs' '' @{ LineDelayMs = $bad } }
    # The most of each is taken. With the longest gap the board still discards what
    # comes after an upload it gave up on, and with a write that just fits its
    # timeout on top it does not give up on one.
    foreach ($good in 0, '25.4', 1000) { Test-Push "-LineDelayMs $good" @{} 0 'verified: ' $Whole @{ LineDelayMs = $good } }
    Test-Push '-TimeoutSec 86400' @{} 0 'verified: ' $Whole @{ TimeoutSec = 86400 }
    if ($GoneMs -ge 2 * 1000 -and $IdleMs -ge 2 * (1000 + 5000)) { $pass++; Write-Host 'PASS the longest gap is well below what the board waits' }
    else { $fail++; Write-Host "FAIL the longest gap is well below what the board waits - that is $GoneMs and $IdleMs" }
    Test-Push 'an option there is not' @{} 1 '-Unitl' '' @{ Unitl = 'x' }
    Test-Push 'no such port' @{ noPort = $true } 1 'there is no such port' ''

    # ---- a file that the board would read differently
    $cases = @(
        @('a lone CR', "// a`r`nlet b;`n  // c`rfoo();`n", ':3:7: line break U+000D', 'the upload drops a \r'),
        @('a CR at the very end', "foo();`r", ':1:7: line break U+000D', 'End the line with \n'),
        @('a CR before a CRLF', "foo();`r`r`n", ':1:7: line break U+000D', 'or write \u000D in a string'),
        @('U+2028', "`n// c$([char]0x2028)foo();", ':2:5: line break U+2028', 'QuickJS takes one that ends a // comment'),
        @('U+2029 at the very start', "$([char]0x2029)foo();`r", ':1:1: line break U+2029', 'or write \u2029 in a string'),
        @('a NUL', "foo();`n'$([char]0)'", ':2:2: control character U+0000', 'can take it for the end of the script'),
        @('app-end on a line of its own', "/*`r`napp-end`r`n*/", ":2: the board takes a line that is 'app-end' as a command", 'Indent the line'),
        @('app-begin with a path', "/*`napp-begin /x.js`n*/", ":2: the board takes a line that is 'app-begin /x.js'", 'Indent the line'),
        @('app-begin alone', 'app-begin', ":1: the board takes a line that is 'app-begin'", 'Indent the line'))
    foreach ($c in $cases) {
        [IO.File]::WriteAllText($odd, $c[1])
        Test-Push "$($c[0]) is refused" @{} 1 @("$odd$($c[2])", $c[3]) '' @{ Path = $odd } 'port :'
    }
    [IO.File]::WriteAllText($odd, "/*`r`n app-end`r`napp-ending`r`napp-beginning`r`nApp-End*/ '\u2028\r\0$([char]1)$([char]0x202A)';`t`r`n")
    Test-Push 'what only looks like those is not' @{} 0 'verified: ' $Whole @{ Path = $odd }

    # As a process of its own, where the code is the one the process ends with.
    $null = & (Get-Process -Id $PID).Path -NoProfile -File $Push no-such-file.js
    if ($LASTEXITCODE -eq 1) { $pass++; Write-Host 'PASS a file that is not there, in a new process' }
    else { $fail++; Write-Host "FAIL a file that is not there, in a new process - exit code $LASTEXITCODE, not 1" }

    # ---- a board that does not answer
    Test-Push 'no answer to app-begin sends nothing, and leaves no upload open' @{ begin = $Silent } 6 'did not answer app-begin' 'app-begin gave up' $Quick
    Test-Push 'no word of the write' @{ write = $Silent; start = $Silent; eval = $Silent } 6 'did not say in 1 s whether it wrote' 'app-begin app-end' $Quick
    Test-Push 'an evaluation that does not end' @{ eval = $Silent } 6 'was not done evaluating it after 1 s', 'may still be fine' 'app-begin app-end' $Quick 'MISMATCH'
    Test-Push 'no checksum' @{ sum = $Silent; repl = $Silent } 6 'did not read /apps/x.js back', 'may still be fine' $Whole $Quick
    Test-Push 'no checksum after a script that threw' @{ eval = $Threw; sum = $Silent; repl = $Silent } 6 'did not read /apps/x.js back', 'EVAL FAILED' $Whole $Quick

    # ---- a board that restarts
    Test-Push 'a restart before the upload' @{ begin = $Boot } 8 'before it took the file' 'app-begin gave up'
    Test-Push 'a restart during the upload' @{ upload = $Boot; write = $Silent; start = $Silent; eval = $Silent } 8 'before it said that it wrote' 'app-begin'
    Test-Push 'a restart during the evaluation' @{ eval = $Boot } 8 'before it finished evaluating' 'app-begin app-end'
    Test-Push 'a restart while listening' @{ after = $Boot } 8 'before a line matched' 'app-begin app-end' @{ Until = 'TEST' }
    foreach ($how in $Crashed, 'LVGL failed') {
        $left = { param($b) (Say instead $how $b.Dest 'opening the launcher'), (Say running /app.js), (Say eval /app.js ok 70) }.GetNewClosure()
        Test-Push "a board that has just left the same script out is sent it again ($how)" @{ begin = { param($b) (-join (& $left $b)), (Say receiving $b.Dest) }.GetNewClosure() } 0 "$how while /apps/x.js ran", 'verified: ' $Whole
        Test-Push "and -Until is not about that time ($how)" @{ begin = { param($b) (-join (& $left $b)), (Say receiving $b.Dest) }.GetNewClosure(); after = { "TEST 2 passed`n" } } 0 'verified: ' $Whole @{ Until = 'TEST' } 'ENDED - '
        Test-Push "a restart is one, whatever the board then says of it ($how)" @{ after = { param($b) (& $Boot), (-join (& $left $b)) }.GetNewClosure() } 8 'before a line matched' 'app-begin app-end' @{ Until = 'TEST' } 'ENDED - '
    }
    Test-Push 'a restart before the checksum' @{ sum = $Boot } 8 'before it read /apps/x.js back' $Whole
} finally {
    Remove-Item $app
    if (Test-Path $odd) { Remove-Item $odd }
}

Write-Host "`n$pass passed, $fail failed"
exit [int]($fail -gt 0)
