# push.ps1 - send a script to the board over serial, without reflashing.
#
# The UI is data, not firmware: flash.ps1 rebuilds the firmware, this pushes the
# JavaScript it runs. Uses the host's app-begin/app-end protocol, so the board
# writes the file to storage and reloads that app immediately.
#
#   .\push.ps1 app\apps\weather.js      # -> /apps/weather.js on the board
#   .\push.ps1 app\app.js               # -> /app.js (the launcher)
#   .\push.ps1 examples\focus\focus.js # -> /apps/focus.js, where the launcher lists it
#   .\push.ps1 app\selftest.js -Dest /app.js -Until 'SELFTEST \d+ passed'
#                                       # run the selftest in place of the launcher
#   .\push.ps1 app\apps\clock.js -Port COM7
#
# The destination mirrors the repo layout under app\, because that layout is
# the card layout. An example's built .js goes to /apps under its own name.
# Anything else needs an explicit -Dest.
#
# Two things this exists to get right, both of which produce a file that still
# parses and therefore fails silently on the panel:
#
#   Encoding. .NET's SerialPort defaults to US-ASCII, which rewrites every
#   non-ASCII character as "?" - the degree sign in weather.js being the one
#   that shows up on screen. The port is forced to UTF-8 below.
#
#   Pacing. The host reads serial one character at a time from loop(), so a
#   file pushed as fast as the port accepts it loses bursts in the middle.
#   Lines go out with a gap between them, a long line goes out in pieces with
#   the same gap, and the result is read back and checksummed rather than
#   trusted.
#
# A file with a lone CR, a U+2028, a U+2029 or a NUL is refused before the port is
# opened: the board does not read it as Node does, and the checksum would match.
#
# The board runs the pushed file on the one task that also reads serial, and a
# selftest keeps it busy for longer than any fixed wait. So each step waits for
# the board's own line about it, printing what it says meanwhile:
#
#   1. it took app-begin, and it wrote the file
#   2. it evaluated the file, or could not
#   3. -Until: a line of the script's own, matched by a regular expression
#      (case matters) from the moment the script starts, or the board's line that
#      it ended this script. Not of another one: a selftest starts an app that
#      hangs, and is started again after it
#   4. the checksum of its copy. This comes last because it is one more script
#      for the board to run, which would hold up the timers of a selftest.
#
# A push that was stopped can leave the board discarding what it is sent. If
# that takes app-begin, it goes out again once the board takes input. One that was
# killed can leave the board in the middle of an upload or of a line. The new line
# before app-begin ends that line, and app-begin starts the upload over.
#
# -TimeoutSec is how long the board gets to take app-begin, and then how long it
# gets for everything after app-end.
#
# Exit codes: 0 all of that went well, 1 nothing was sent (a bad argument, a
# file the board would misread, no such port) or the port failed, 2 the board's
# copy differs or cannot be read back, 3 the script threw while it was
# evaluated, 4 the file was written and not run, 5 the file was not written, 6
# the board did not answer in time, 7 the -Until line did not come in time, 8
# the board restarted, 9 the board ended the script before the -Until line, because
# it did not return. After 3, 4 and 9 the copy is still checked, since a damaged
# file is one reason for them, and 2 is the code if it is damaged.

# No type here that a value could fail to convert to, and nothing mandatory:
# PowerShell would turn the call down before the first line of this script, and
# leave $LASTEXITCODE at what the last command set.
param(
    [string]$Path,
    [string]$Dest,
    [string]$Port,
    $LineDelayMs = 25,
    [switch]$NoVerify,
    $Until,
    $TimeoutSec = 300,
    [Parameter(ValueFromRemainingArguments = $true)]$Rest
)

$ErrorActionPreference = 'Stop'

# Every error below that nothing catches ends here, after any finally on the way.
# An uncaught one is only an exit code to a process of its own.
trap {
    Write-Host "`n$_" -ForegroundColor Red
    exit 1
}

if ($Rest) { throw "push.ps1 has no use for: $Rest" }
if (-not $Path) { throw 'Say which script to push: .\push.ps1 app\apps\weather.js' }
# After it gives up on an upload the board takes input again once nothing has come
# for kUploadGoneMs (jsvm_app.cpp). The longest gap is well below that, or what is
# left of the file could run in the REPL.
$LineDelayMs = $LineDelayMs -as [int]
if ($LineDelayMs -notin 0..1000) { throw '-LineDelayMs is a whole number of milliseconds from 0 to 1000.' }
$TimeoutSec = $TimeoutSec -as [int]
if ($TimeoutSec -notin 1..86400) { throw '-TimeoutSec is a whole number of seconds from 1 to 86400.' }
try { $Until = [regex]$Until } catch { throw "-Until is not a regular expression: $_" }

$Local = Resolve-Path $Path
$AppRoot = Join-Path $PSScriptRoot 'app'

if (-not $Dest) {
    # Mirror the path under app\ onto the card: app\apps\x.js -> /apps/x.js
    $full = $Local.Path
    $root = (Resolve-Path $AppRoot).Path
    $examples = (Join-Path $PSScriptRoot 'examples') + [System.IO.Path]::DirectorySeparatorChar
    if ($full.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) {
        $Dest = '/' + $full.Substring($root.Length).TrimStart('\', '/').Replace('\', '/')
    } elseif ($full.StartsWith($examples, [StringComparison]::OrdinalIgnoreCase) -and $full -like '*.js') {
        $Dest = '/apps/' + (Split-Path $full -Leaf)
    } else {
        throw "$Path is neither under $AppRoot nor an example's built .js, so there is no implied destination. Pass -Dest /apps/whatever.js."
    }
}

# The board's filesystem would end the path there, and a line break would end the app-begin.
if ($Dest -match '[\x00-\x1f]') { throw "-Dest has a control character in it, U+$('{0:X4}' -f [int][char]$Matches[0])." }

# Nor does it take a path that it would cut, which the board says only once it has the whole
# file. The limit is read from the firmware source, in bytes and without the prefix.
$Header = Join-Path $PSScriptRoot 'firmware/lvgl-js-bindings/src/write_file.h'
if ([System.IO.File]::ReadAllText($Header) -notmatch '(?s)kJsvmMaxPath = (\d+);.*kJsvmMaxUploadPath = kJsvmMaxPath - (\d+);') {
    throw "kJsvmMaxUploadPath not found in $Header"
}
$MaxPathBytes = [int]$Matches[1] - [int]$Matches[2]
$bytes = [System.Text.Encoding]::UTF8.GetByteCount(($Dest -creplace '^flash:', ''))
if ($bytes -gt $MaxPathBytes) { throw "-Dest is $bytes bytes, and the board takes no path over $MaxPathBytes for an upload." }

function Find-Port {
    $cmd = Get-Command arduino-cli -ErrorAction SilentlyContinue
    if ($cmd) {
        $json = & $cmd.Source board list --format json 2>$null | ConvertFrom-Json
        foreach ($p in $json.detected_ports) {
            if ($p.matching_boards) { return $p.port.address }
        }
    }
    $ports = [System.IO.Ports.SerialPort]::GetPortNames()
    if ($ports.Count -eq 1) { return $ports[0] }
    if ($ports.Count -eq 0) { throw 'No serial port found. Is it a DATA USB-C cable, and is the board running (not in bootloader)?' }
    throw "Multiple ports found ($($ports -join ', ')). Pick one with -Port COMx."
}

$text = [System.IO.File]::ReadAllText($Local)

# The build refuses some of these in a .jsx, but a script written by hand gets here
# without it, and node --check has nothing to say about any of them.
$odd = [regex]::Match($text, '\r(?!\n)|[\u2028\u2029\0]')
if ($odd.Success) {
    $before = $text.Substring(0, $odd.Index) -split '\n'
    $u = '{0:X4}' -f [int][char]$odd.Value
    $why = switch ($u) {
        '000D' { "line break U+$u in the script. The board does not read it as Node does: the upload drops a \r, " +
                 "so the next line joins this one. End the line with \n, or write \u$u in a string." }
        '0000' { "control character U+$u in the script. Node accepts it, and the board can take it for the " +
                 "end of the script. Write \u$u in a string." }
        default { "line break U+$u in the script. The board does not read it as Node does: QuickJS takes one that " +
                  "ends a // comment as part of the comment. End the line with \n, or write \u$u in a string." }
    }
    throw "${Path}:$($before.Count):$($before[-1].Length + 1): $why"
}

# Normalise line endings: the host strips \r and re-appends \n per line, so CRLF
# on disk would otherwise make the readback length disagree with the file for
# reasons that have nothing to do with a bad transfer.
$text = $text -replace "`r", ''
$lines = $text -split "`n"

# What the board will actually hold. It writes "line + \n" for every line, so
# whatever the file does or does not end with, the stored copy ends with
# exactly one more newline than the text on disk. Comparing against the file
# itself reports a mismatch on every healthy push.
$expected = $text + "`n"

# The host aborts an upload containing a line over its cap, so say which line
# before sending anything. The cap is read from the firmware source.
$Header = Join-Path $PSScriptRoot 'firmware/lvgl-js-bindings/src/js_bindings.h'
if ([System.IO.File]::ReadAllText($Header) -notmatch 'kJsvmMaxSerialLine = (\d+);') {
    throw "kJsvmMaxSerialLine not found in $Header"
}
$MaxLineBytes = [int]$Matches[1]
$utf8 = New-Object System.Text.UTF8Encoding $false
for ($i = 0; $i -lt $lines.Count; $i++) {
    $bytes = $utf8.GetByteCount($lines[$i])
    if ($bytes -gt $MaxLineBytes) {
        throw "${Path}:$($i + 1): line is $bytes bytes, and the board refuses a serial line over $MaxLineBytes. Break the line up."
    }
    # The protocol's own lines, inside a comment or a template literal.
    if ($lines[$i] -cmatch '^(app-end$|app-begin( |$))') {
        throw "${Path}:$($i + 1): the board takes a line that is '$($lines[$i])' as a command about the upload. Indent the line."
    }
}

# The most that goes out in one write, newline included. Firmware that leaves
# the USB CDC receive buffer at its 256-byte default silently drops whatever
# part of a burst does not fit, and this tool has to work against that too.
$MaxBurstBytes = 192

function Send-Line([string]$s) {
    $buf = $utf8.GetBytes($s + "`n")
    for ($at = 0; $at -lt $buf.Length; $at += $MaxBurstBytes) {
        if ($at -gt 0) { Start-Sleep -Milliseconds $LineDelayMs }
        $sp.Write($buf, $at, [Math]::Min($MaxBurstBytes, $buf.Length - $at))
    }
}

# Position-sensitive checksum over the same text the board should end up
# holding. Kept inside 2^31 so both sides can compute it without overflow.
function Get-ScriptSum([string]$s) {
    $h = [int64]0
    for ($i = 0; $i -lt $s.Length; $i++) {
        $h = ($h + ([int64]($i + 1) * [int64][char]$s[$i])) % 2147483647
    }
    return $h
}

# Prints what the board says until a line matches one of $Answers (name =
# pattern), and returns the name: 'timeout' if none comes in time, 'restarted'
# if the board's boot ROM speaks. $said is then the line. The time is what is left
# of $TimeoutSec on $clock, or $Seconds from now.
function Wait-Board([hashtable]$Answers, [double]$Seconds) {
    $limit = $TimeoutSec
    if ($Seconds) { $limit = $clock.Elapsed.TotalSeconds + $Seconds }
    while ($true) {
        $end = $script:heard.IndexOf("`n")
        if ($end -lt 0) {
            if ($clock.Elapsed.TotalSeconds -ge $limit) { return 'timeout' }
            Start-Sleep -Milliseconds 20
            $script:heard += $sp.ReadExisting()
            continue
        }
        $script:said = $script:heard.Substring(0, $end).TrimEnd("`r")
        $script:heard = $script:heard.Substring($end + 1)
        Write-Host $said
        if ($said -cmatch '^ESP-ROM:') { return 'restarted' }
        if ($said -cmatch '^\[js\] ERROR: ') { $script:lastError = $said }
        if ($said -cmatch '^\[fs\] mkdir .* FAILED$') { $script:noFolder = ": $said" }
        if ($running -and $Until -and $Until.IsMatch($said)) { $script:seen = $true }
        foreach ($name in $Answers.Keys) {
            if ($said -cmatch $Answers[$name]) { return $name }
        }
    }
}

# What has come and was not printed yet, a line with no end included.
function Show-Rest {
    if ($script:heard) { Write-Host "`n$($script:heard.TrimEnd())" }
}

function Stop-Push([int]$Code, [string]$Message) {
    Show-Rest
    Write-Host "`n$Message" -ForegroundColor Red
    exit $Code
}

if (-not $Port) { $Port = Find-Port }

Write-Host "file : $Local"
Write-Host "dest : $Dest"
Write-Host "port : $Port"
Write-Host "size : $($text.Length) chars, $($lines.Count) lines`n"

$sp = New-Object System.IO.Ports.SerialPort $Port, 115200, 'None', 8, 'One'
$sp.NewLine = "`n"
# The whole point (see the header): without this, every non-ASCII character
# silently becomes "?".
$sp.Encoding = $utf8
# DTR on, RTS off: asserting RTS is what drops this board into the bootloader.
$sp.DtrEnable = $true
$sp.RtsEnable = $false
$sp.ReadTimeout = 1500
# A write is infinite without this, so a device that stops taking data would hang
# the script. No write of a 50 KB push took 6 ms on the board.
$sp.WriteTimeout = 5000
$sp.Open()

# What the firmware prints about a push (firmware/lvgl-js-bindings/src/,
# jsvm_app.cpp and the "eval" lines in jsvm_core.cpp). "eval FAILED" may follow the
# end of a stack trace on the same line, hence no ^ on that one.
$to = [regex]::Escape($Dest)
$Again = '^\[app\] no app-end, accepting input again$'
$Aborted = '^\[app\] upload aborted: '
$Ended = "^\[app\] a call did not return while $to ran, "
$Fallback = '^\[app\] (falling back to the launcher|no launcher, using the built-in screen)$'

$heard = ''          # received and not yet printed
$said = ''           # the last line printed
$lastError = ''      # the last [js] ERROR line
$noFolder = ''       # the board's line about a folder it could not make
$ignoring = $false   # the board's last word is that it ignores input
$running = $false    # what the board says is the pushed script's
$seen = $false       # the -Until line was among it
$uploading = $false  # the board takes what it is sent as lines of the file
$clock = [System.Diagnostics.Stopwatch]::StartNew()

try {
    Start-Sleep -Milliseconds 2500   # the native USB CDC re-enumerates on open
    $sp.DiscardInBuffer()

    $clock.Restart()
    $uploading = $true
    # The board may first have to read what a push that was stopped left it: an
    # app-begin and the overlong line from the finally below. It then discards what
    # comes behind them, this app-begin included, until 2 s of silence, and says so
    # when that is over. If the leftovers filled its receive buffer it discards
    # until 50 ms of silence, and only says so at the start.
    do {
        Send-Line "`napp-begin $Dest"
        $sent = $clock.Elapsed.TotalSeconds
        do {
            $answer = Wait-Board @{
                ready   = "^\[app\] receiving into $to; "
                again   = $Again
                ignored = '^\[app\] input ignored: '
            }
            if ($answer -eq 'ready') {
                # It may be the answer to the app-begin that was left. The board
                # gives up on that one some 15 ms later.
                $next = Wait-Board @{ aborted = $Aborted } 0.5
                if ($next -ne 'timeout') { $answer = $next }
            } elseif ($answer -eq 'ignored') {
                $next = Wait-Board @{ ready = "^\[app\] receiving into $to; " } 0.5
                if ($next -ne 'timeout') { $answer = $next }
            }
            if ($answer -ne 'timeout') { $ignoring = $answer -eq 'aborted' }
            # Had this app-begin been discarded, the 2 s would have started over with
            # it. So if they end sooner the board has yet to read it, and a second
            # one would become a line of the file.
        } while ($answer -eq 'aborted' -or ($answer -eq 'again' -and $clock.Elapsed.TotalSeconds - $sent -lt 1))
    } while ($answer -in 'again', 'ignored')
    if ($answer -eq 'restarted') { Stop-Push 8 'RESTARTED - the board restarted before it took the file, so nothing was written.' }
    if ($answer -eq 'timeout') {
        $why = 'It is busy with a script, or stuck; press RESET if it stays that way.'
        if ($ignoring) { $why = 'It was ignoring input, as it says above, which ends by itself; push again.' }
        Stop-Push 6 "NO ANSWER - the board did not answer app-begin in $TimeoutSec s, so the file was not sent. $why"
    }

    $n = 0
    foreach ($l in $lines) {
        Send-Line $l
        $n++
        if ($n % 20 -eq 0) { Write-Host -NoNewline "`r  sent $n/$($lines.Count) lines" }
        Start-Sleep -Milliseconds $LineDelayMs
        $heard += $sp.ReadExisting()
        # The upload is over early if the board could not go on with it, restarted,
        # or heard nothing for too long: a click in a console window can hold this
        # script up for any time. What is left of the file could run in the REPL.
        if ($heard -cmatch "(?m)$Aborted|$($Again.TrimEnd('$'))|^ESP-ROM:") {
            $uploading = $false
            break
        }
    }
    Write-Host "`r  sent $n/$($lines.Count) lines`n"
    if ($uploading) {
        Start-Sleep -Milliseconds 300
        Send-Line 'app-end'
        $uploading = $false
    }
    $clock.Restart()

    $answer = Wait-Board @{
        written = "^\[app\] wrote \d+ bytes to $to$"
        failed  = "^\[app\] write to $to FAILED$"
        aborted = $Aborted
        again   = $Again
    }
    switch ($answer) {
        'failed' { Stop-Push 5 "NOT WRITTEN - the board could not write $Dest$noFolder." }
        'again' { Stop-Push 5 "NOT WRITTEN - the push paused for so long that the board gave up on the upload, and left $Dest as it was." }
        'aborted' {
            $why = $said -creplace "$Aborted([^;]*).*", '$1'
            Stop-Push 5 "NOT WRITTEN - the board gave up on the upload ($why) and left $Dest as it was."
        }
        'restarted' { Stop-Push 8 "RESTARTED - the board restarted before it said that it wrote $Dest." }
        'timeout' { Stop-Push 6 "NO ANSWER - the board did not say in $TimeoutSec s whether it wrote $Dest." }
    }

    # A pin does not matter here: the board runs what it was sent, pinned or not.
    $answer = Wait-Board @{
        started  = "^\[app\] running $to$"
        tooLong  = '^\[app\] path too long '
        fallback = $Fallback
        other    = "^\[app\] running (?!$to$)"
    }
    if ($answer -eq 'started') {
        $running = $true
        $lastError = ''
        $answer = Wait-Board @{
            ok       = "^\[js\] ${to}: eval ok in \d+ ms$"
            threw    = "\[js\] ${to}: eval FAILED in \d+ ms$"
            fallback = $Fallback
        }
    }

    $code = 0
    $problem = ''
    switch ($answer) {
        'threw' { $code = 3; $problem = "EVAL FAILED - $Dest is on the board, and it throws: $lastError" }
        'tooLong' { $code = 4; $problem = "NOT RUN - the board wrote $Dest, and the path is too long for it to run." }
        'fallback' { $code = 4; $problem = "NOT RUN - the board wrote $Dest and could not load it or start the engine; it says why above." }
        'other' { $code = 4; $problem = "NOT RUN - the board wrote $Dest, and another script was launched in its place." }
        'restarted' { Stop-Push 8 "RESTARTED - the board wrote $Dest and restarted before it finished evaluating it." }
        'timeout' {
            Stop-Push 6 ("NO ANSWER - the board wrote $Dest and was not done evaluating it after $TimeoutSec s. " +
                         'The file may still be fine: it has not been read back.')
        }
    }

    if ($Until -and $code -eq 0 -and -not $seen) {
        $answer = Wait-Board @{ line = $Until; ended = $Ended }
        # Which of the two it is called if a line is both is up to the hashtable.
        if ($answer -eq 'ended' -and -not $seen) {
            $code = 9
            $problem = "ENDED - the board evaluated $Dest, and ended it before a line matched '$Until': $said"
        }
        if ($answer -eq 'restarted') { Stop-Push 8 "RESTARTED - the board evaluated $Dest and restarted before a line matched '$Until'." }
        if ($answer -eq 'timeout') {
            $why = ''
            if ($lastError) { $why = " The last error that the board reported meanwhile: $lastError" }
            Stop-Push 7 ("NO MATCH - the board evaluated $Dest, and no line matched '$Until' in $TimeoutSec s. " +
                         "The file may still be fine: it has not been read back.$why")
        }
    }

    if ($NoVerify) {
        Write-Host "`nNoVerify set - not reading it back."
        if ($code) { Stop-Push $code $problem }
        exit 0
    }

    # Read it back. A dropped burst leaves a file that still parses, so
    # "it reloaded without an error" is not evidence that it arrived intact.
    # A board that is busy again answers when it is done, since the line waits
    # in its receive buffer. It answers lines in order, so the answer to a second
    # line means that the first one has had whatever answer it gets.
    $js = '(() => { try { const s = fs.read("' + $Dest + '"); let h = 0; ' +
          'for (let i = 0; i < s.length; i++) h = (h + (i + 1) * s.charCodeAt(i)) % 2147483647; ' +
          'return "SUM " + s.length + " " + h; } catch (e) { return "SUM failed: " + e; } })()'
    Send-Line $js
    Send-Line '"SUM asked"'
    $answer = Wait-Board @{ sum = '^\[repl\] SUM \d+ \d+$'; unread = '^\[repl\] (SUM asked|no VM running)$' }
    switch ($answer) {
        'unread' { Stop-Push 2 "NOT VERIFIED - the board could not read $Dest back; it says why above. $problem" }
        'restarted' { Stop-Push 8 "RESTARTED - the board restarted before it read $Dest back. $problem" }
        'timeout' {
            Stop-Push 6 ("NO ANSWER - the board did not read $Dest back in what was left of $TimeoutSec s. " +
                         "The file may still be fine. $problem")
        }
    }
    $null = $said -match 'SUM (\d+) (\d+)'
    $gotLen = [int]$Matches[1]
    $gotSum = [int64]$Matches[2]
    $wantSum = Get-ScriptSum $expected

    if ($gotLen -eq $expected.Length -and $gotSum -eq $wantSum) {
        Write-Host "`nverified: $gotLen chars, checksum $gotSum" -ForegroundColor Green
        if ($code) { Stop-Push $code $problem }
        exit 0
    }
    Write-Host "`nMISMATCH - the board's copy is not the file you pushed." -ForegroundColor Red
    Write-Host "  length   local $($expected.Length)  board $gotLen"
    Write-Host "  checksum local $wantSum  board $gotSum"
    Write-Host '  Re-run, and if it repeats raise -LineDelayMs (the host reads serial from loop()).'
    if ($code) { Write-Host "  $problem" }
    exit 2
} catch {
    Show-Rest
    throw
} finally {
    # Left in the middle of an upload, the board would take the next push as more
    # of this file. A line over its cap makes it drop the upload.
    try { if ($uploading) { Send-Line ('x' * ($MaxLineBytes + 1)) } } catch { }
    $sp.Close()
}
