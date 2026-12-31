# test-drive.ps1 - drive.ps1 and board.ps1 against a fake board: what they send, what they
# take for an answer, and the code drive.ps1 exits with.
#
#   .\tools\test-drive.ps1      # in Windows PowerShell 5.1 and in PowerShell 7
#
# New-Object is replaced for the serial port alone, as in test-push.ps1. The fake answers
# with the firmware's own lines, read out of its source, so a line that board.ps1 no longer
# recognises fails here. What the commands do is test_remote's business, in the host build.

$ErrorActionPreference = 'Stop'

$Repo = Split-Path $PSScriptRoot
$Drive = Join-Path $Repo 'drive.ps1'
$Src = Join-Path $Repo 'firmware/lvgl-js-bindings/src'
$Firmware = -join ('virtual_touch.cpp', 'tree_dump.cpp', 'jsvm_core.cpp' | ForEach-Object { [IO.File]::ReadAllText((Join-Path $Src $_)) })
if ($Firmware -notmatch 'char g_command\[(\d+)\]') { throw 'g_command not found' }
$MaxQuoted = [int]$Matches[1] - 1

$Says = @{
    done    = '[touch] done %s'
    refused = '[touch] refused %.*s: %s'
    stopped = '[touch] stopped %s: %s'
    begin   = '[tree] begin %u of %u in %s'
    end     = '[tree] end %u of %u'
    badTree = '[tree] refused: '
    repl    = '[repl] %s'
    noVm    = '[repl] no VM running'
    error   = '[js] ERROR: %s'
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
    foreach ($a in $args) { $text = ([regex]'%(\.\*)?[su]').Replace($text, ([string]$a).Replace('$', '$$'), 1) }
    return "$text`n"
}

class FakeBoard {
    [string]$NewLine; $Encoding; [bool]$DtrEnable; [bool]$RtsEnable; [int]$ReadTimeout; [int]$WriteTimeout = -1; [int]$ReadBufferSize
    [hashtable]$Answers               # what it says to a line, in place of what is healthy
    [scriptblock]$Healthy
    [bool]$Opened; [bool]$Closed
    [string]$Line = ''; [string]$Out = ''
    [Collections.ArrayList]$Took = @()
    [int]$MaxWrite = 0
    [Diagnostics.Stopwatch]$Since = [Diagnostics.Stopwatch]::StartNew()
    FakeBoard([hashtable]$answers, [scriptblock]$healthy) { $this.Answers = $answers; $this.Healthy = $healthy }
    [void] Open() { if ($this.Answers.noPort) { throw 'there is no such port' }; $this.Opened = $true }
    [void] Close() { $this.Closed = $true }
    [void] DiscardInBuffer() { $this.Out = '' }
    # A few characters at a time, so that lines arrive in pieces.
    [string] ReadExisting() {
        if ($this.Answers.late -and $this.Took.Count -and $this.Since.ElapsedMilliseconds -lt $this.Answers.late) { return '' }
        $n = [Math]::Min(700, $this.Out.Length)
        $some = $this.Out.Substring(0, $n)
        $this.Out = $this.Out.Substring($n)
        return $some
    }
    [void] Write([string]$s) { $b = [Text.Encoding]::UTF8.GetBytes($s); $this.Write($b, 0, $b.Length) }
    [void] Write([byte[]]$buf, [int]$at, [int]$n) {
        if (-not $this.Opened -or $this.Closed) { throw 'the port is closed' }
        $this.MaxWrite = [Math]::Max($n, $this.MaxWrite)
        $this.Line += [Text.Encoding]::GetEncoding(28591).GetString($buf, $at, $n)
        while (($end = $this.Line.IndexOf("`n")) -ge 0) {
            $s = [Text.Encoding]::UTF8.GetString([Text.Encoding]::GetEncoding(28591).GetBytes($this.Line.Substring(0, $end)))
            $this.Line = $this.Line.Substring($end + 1)
            if (-not $s) { continue }
            if ($s -notmatch '^touch end-of-|^sys\.uptime') { [void]$this.Took.Add($s); $this.Since.Restart() }
            $act = $this.Healthy
            foreach ($k in $this.Answers.Keys) { if ($s -ceq $k) { $act = $this.Answers[$k] } }
            $this.Out += -join (& $act $s)
        }
    }
}

$Healthy = {
    param($s)
    if ($s -cmatch '^touch end-of-') { Say refused $s.Substring(6) 'no such thing' }
    elseif ($s -cmatch '^touch') {
        $gesture = $s.Substring(5).Trim()
        Say done $gesture.Substring(0, [Math]::Min($MaxQuoted, $gesture.Length))
    }
    elseif ($s -ceq 'tree') { Say begin 0 2 /app.js; "{`"depth`":0,`"kind`":`"screen`"}`n{`"depth`":1,`"kind`":`"label`",`"text`":`"21\u00b0`"}`n"; Say end 2 2 }
    elseif ($s -ceq 'sys.uptime()') { Say repl 90000 }
    else { Say repl "<$s>" }
}

function New-Object {
    if ($args[0] -eq 'System.IO.Ports.SerialPort') { return $board }
    Microsoft.PowerShell.Utility\New-Object @args
}
function Start-Sleep { }

$pass = 0
$fail = 0

function Note([string]$Name, [string[]]$Wrong, [string]$Out) {
    if ($Wrong) { $script:fail++; Write-Host "FAIL $Name - $($Wrong -join '; ')`n$Out" }
    else { $script:pass++; Write-Host "PASS $Name" }
}

# $Took is what the board was sent, but for what only asks for an answer.
function Test-Drive([string]$Name, [string[]]$Commands, [hashtable]$Answers, [int]$Code, [string[]]$Prints, [string[]]$Took = $Commands, $TimeoutSec = 2) {
    $script:board = [FakeBoard]::new($Answers, $Healthy)
    $global:LASTEXITCODE = -1
    $out = & { try { & $Drive @Commands -Port COM0 -TimeoutSec $TimeoutSec } catch { "THREW $_" } } 6>&1 | Out-String -Width 1000
    $wrong = @()
    if ($LASTEXITCODE -ne $Code) { $wrong += "exit code $LASTEXITCODE, not $Code" }
    foreach ($p in $Prints) { if (-not $out.Contains($p)) { $wrong += "does not print '$p'" } }
    if (($board.Took -join '|') -cne ($Took -join '|')) { $wrong += "sent '$($board.Took -join '|')', not '$($Took -join '|')'" }
    if ($out.Contains('THREW ')) { $wrong += 'throws' }
    if ($board.Opened -and -not $board.Closed) { $wrong += 'left the port open' }
    if ($board.Opened -and ($board.RtsEnable -or -not $board.DtrEnable)) { $wrong += 'set RTS or cleared DTR' }
    if ($board.Opened -and $board.WriteTimeout -le 0) { $wrong += 'set no timeout for a write' }
    if ($board.MaxWrite -gt 256) { $wrong += "wrote $($board.MaxWrite) bytes at once" }
    Note $Name $wrong $out
}

# ---- drive.ps1
$W = "{`"depth`":0,`"kind`":`"label`"}`n"
Test-Drive 'a tap' @('touch tap 5 6') @{} 0 '[touch] done tap 5 6'
Test-Drive 'several commands, in order' @('touch tap 5 6', 'tree', '1+1') @{} 0 '[touch] done tap 5 6', '[tree] end 2 of 2', '[repl] <1+1>'
Test-Drive 'spaces do not matter' @('touch  tap   5 6 ') @{} 0 '[touch] done tap 5 6' @('touch tap 5 6')
Test-Drive 'what the app says is printed' @('touch tap 5 6') @{ 'touch tap 5 6' = { "saved`n"; Say done 'tap 5 6' } } 0 'saved', '[touch] done'
Test-Drive 'an answer behind a stack trace with no end' @('touch tap 5 6') @{ 'touch tap 5 6' = { 'at x.js:1' + (Say done 'tap 5 6') } } 0 'at x.js:1[touch] done'
Test-Drive 'the answer to another gesture is none' @('touch tap 5 6') @{ 'touch tap 5 6' = { Say stopped 'tap 5 66' why; Say done 'tap 5 6' } } 0 'stopped tap 5 66', '[touch] done tap 5 6'
Test-Drive 'a gesture that is refused, and the next is not sent' @('touch tap 500 6', 'tree') @{ 'touch tap 500 6' = { Say refused 'tap 500 6' 'not there' } } 3 'refused tap 500 6: not there', 'NOT DONE' @('touch tap 500 6')
Test-Drive 'one that is stopped' @('touch tap 5 6') @{ 'touch tap 5 6' = { Say stopped 'tap 5 6' 'a finger' } } 3 'NOT DONE'
Test-Drive 'touch alone' @('touch') @{ 'touch ' = { Say refused '' usage } } 3 'refused : usage' @('touch ')
Test-Drive 'one that is longer than the board quotes' @("touch $('9' * 60)") @{} 0 "[touch] done $('9' * $MaxQuoted)"
Test-Drive 'a long hold is waited for' @('touch hold 5 6 1500') @{ late = 1500 } 0 '[touch] done' -TimeoutSec 1
Test-Drive 'JavaScript that throws' @('nope') @{ nope = { Say error 'ReferenceError: nope' } } 3 'ReferenceError', 'NOT DONE'
Test-Drive 'and leaves its stack with no end' @('nope') @{ nope = { Say error 'ReferenceError: nope'; '    at <repl>:1:1' } } 3 'at <repl>:1:1', 'NOT DONE'
Test-Drive 'no script to run it' @('1') @{ '1' = { Say noVm } } 3 'no VM running'
Test-Drive 'a command with no answer' @('home', 'tree') @{ home = { } } 0 '[tree] end 2 of 2'
Test-Drive 'a tree that is refused' @('tree x') @{ 'tree x' = { Say badTree } } 3 '[tree] refused: '
Test-Drive 'a tree in parts' @('tree') @{ tree = { Say begin 0 3 /a.js; $W; $W; Say end 2 3 }; 'tree 2' = { Say begin 2 3 /a.js; $W; Say end 3 3 } } 0 'end 2 of 3', 'end 3 of 3' @('tree', 'tree 2')
Test-Drive 'one part of it' @('tree 1') @{ 'tree 1' = { Say begin 1 4 /a.js; $W; $W; Say end 3 4 } } 0 'end 3 of 4'
$script:tries = 0
Test-Drive 'a line of the tree that was lost' @('tree') @{ tree = { Say begin 0 2 /a.js; $W; if ($script:tries++) { $W }; Say end 2 2 } } 0 'end 2 of 2' @('tree', 'tree')
$script:tries = 0
Test-Drive 'its first line that was lost' @('tree') @{ tree = { if ($script:tries++) { Say begin 0 1 /a.js }; $W; Say end 1 1 } } 0 'begin 0 of 1' @('tree', 'tree')
$script:tries = 0
Test-Drive 'one lost in a later part' @('tree') @{ tree = { Say begin 0 2 /a.js; $W; Say end 1 2 }; 'tree 1' = { Say begin 1 2 /a.js; if ($script:tries++) { $W }; Say end 2 2 } } 0 'end 1 of 2', 'end 2 of 2' @('tree', 'tree 1', 'tree 1')
Test-Drive 'one that is lost each time' @('tree') @{ tree = { Say begin 0 2 /a.js; $W; Say end 2 2 } } 1 'LOST' @('tree', 'tree', 'tree', 'tree', 'tree')
Test-Drive 'no answer' @('touch tap 5 6', 'tree') @{ 'touch tap 5 6' = { } } 6 'NO ANSWER', "'touch tap 5 6'" @('touch tap 5 6') 1
Test-Drive 'a restart' @('touch tap 5 6') @{ 'touch tap 5 6' = { "ESP-ROM:esp32s3-20210327`n" } } 8 'RESTARTED'
Test-Drive 'a board that restarted when the port opened' @('tree') @{ 'sys.uptime()' = { Say repl 1500 } } 0 'only just started'
Test-Drive 'no such port' @('tree') @{ noPort = $true } 1 'there is no such port' @()
Test-Drive 'an upload is not for this' @('app-begin /x.js') @{} 1 'push.ps1' @()
Test-Drive 'two lines in one' @("tree`ntree") @{} 1 'one line' @()
Test-Drive 'an empty line' @(' ') @{} 1 'no command' @()
Test-Drive 'a line that is too long' @('9' * 4097) @{} 1 'over 4096' @()
Test-Drive 'one that just fits goes out in pieces' @("'$([char]0xB0)$('9' * 4092)'") @{} 0 '[repl] '
Test-Drive 'a timeout that is none' @('tree') @{} 1 '-TimeoutSec is' @() 'soon'
Test-Drive 'no command' @() @{} 1 'Say what to do' @()

# ---- board.ps1, for a script that decides on what it sees
. (Join-Path $PSScriptRoot 'board.ps1')
$board = [FakeBoard]::new(@{}, $Healthy)
Open-Board COM0
$tree = @(Get-BoardTree)
$wrong = @()
if ($tree.Count -ne 2 -or $tree[1].kind -cne 'label' -or $tree[1].text -cne "21$([char]0xB0)" -or $null -ne $tree[1].hidden) { $wrong += "read $($tree -join ' ')" }
Note 'the tree comes as objects' $wrong ''
$board.Answers['tree 999999'] = { Say begin 7 7 '/apps/my app.js'; Say end 7 7 }
$app = Get-BoardApp
$wrong = @()
if ($app -cne '/apps/my app.js') { $wrong += "read '$app'" }
Note 'the app that is running' $wrong ''
Close-Board
Note 'the port is closed' @(if (-not $board.Closed) { 'left open' }) ''

Write-Host "`n$pass passed, $fail failed"
exit [int]($fail -gt 0)
