# board.ps1 - talks to a running board over serial, for drive.ps1 and drive-check.ps1.
#
# Dot-source it. It holds the port from Open-Board to Close-Board, so a program can send a
# command, look at what came of it and decide on the next one. push.ps1 sends scripts, and
# only one program can have the port at a time.
#
#   . .\tools\board.ps1
#   Open-Board COM4
#   try {
#       $button = Get-BoardTree | Where-Object { $_.kind -eq 'button' -and $_.text -eq 'Save' }
#       (Invoke-Board "touch tap $($button.x + 5) $($button.y + 5)").Answer      # [touch] done tap 25 45
#   } finally { Close-Board }
#
# Every function throws if the port fails, if the board says nothing for too long and if it
# restarts. $BoardFailure is then 1, 6 or 8, which are push.ps1's exit codes for the same.

$BoardPort = $null       # the open port
$BoardHeard = ''         # received, and not looked at yet
$BoardFailure = 1
$BoardMarks = 0          # how many marks were sent
$BoardMark = 0           # the number of the mark that the last line answers, or 0

# The board's commands but for `tree` and `touch` (pollSerialRepl() in jsvm_app.cpp). Any
# other line is JavaScript.
$BoardCommands = 'home', 'reload', 'pin', 'unpin', 'ls', 'rm'
$BoardRestarted = $false # whether the board had only just started when the port was opened

function Stop-Board([int]$Code, [string]$Message) {
    $script:BoardFailure = $Code
    throw $Message
}

function Find-BoardPort {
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

function Open-Board([string]$Port) {
    $script:BoardFailure = 1
    if (-not $Port) { $Port = Find-BoardPort }
    $sp = New-Object System.IO.Ports.SerialPort $Port, 115200, 'None', 8, 'One'
    $sp.NewLine = "`n"
    # The default is ASCII, which makes a "?" of everything else.
    $sp.Encoding = New-Object System.Text.UTF8Encoding $false
    # DTR on, RTS off: the other way round restarts the board, and can leave it in its
    # bootloader (docs/engine-notes.md, Trap 4).
    $sp.DtrEnable = $true
    $sp.RtsEnable = $false
    $sp.ReadTimeout = 1500
    $sp.WriteTimeout = 5000
    # A tree is some 50 KB in a burst. The default of 4 KB makes the board wait for this end.
    $sp.ReadBufferSize = 65536
    $sp.Open()
    $script:BoardPort = $sp
    $script:BoardHeard = ''
    Start-Sleep -Milliseconds 2500   # the native USB CDC re-enumerates on open
    $sp.DiscardInBuffer()
    # A program that was killed can have left half a line.
    $sp.Write("`n")
    $up = (Invoke-Board 'sys.uptime()').Answer
    $script:BoardRestarted = $up -match '^\[repl\] (\d+)' -and [double]$Matches[1] -lt 5000
}

function Close-Board {
    if ($script:BoardPort) { $script:BoardPort.Close() }
    $script:BoardPort = $null
}

# The next line that the board says, or an error if none has come when $Clock is at $Limit.
# If it is the answer to a mark, $BoardMark is the number of that, and the line is only what
# stood in front of it: the end of a stack trace, or nothing.
function Read-BoardLine([Diagnostics.Stopwatch]$Clock, [double]$Limit, [string]$Command) {
    while (($end = $script:BoardHeard.IndexOf("`n")) -lt 0) {
        if ($Clock.Elapsed.TotalSeconds -ge $Limit) {
            Stop-Board 6 ("NO ANSWER - the board did not answer '$Command' in $Limit s. It is busy, or an upload that was cut off is " +
                          'still open (it ends after 30 s of silence), or its firmware is older than these commands, or the ' +
                          'answer was lost on the way. It may have carried the command out.')
        }
        Start-Sleep -Milliseconds 10
        $script:BoardHeard += $script:BoardPort.ReadExisting()
    }
    $line = $script:BoardHeard.Substring(0, $end).TrimEnd("`r")
    $script:BoardHeard = $script:BoardHeard.Substring($end + 1)
    if ($line -cmatch '^ESP-ROM:') { Stop-Board 8 "RESTARTED - the board restarted at '$Command'." }
    $script:BoardMark = 0
    if ($line -cmatch '^(.*)\[touch\] refused end-of-(\d+): ') {
        $script:BoardMark = [int]$Matches[2]
        $line = $Matches[1]
    }
    return $line
}

function Send-BoardLine([string]$Line) {
    $bytes = $script:BoardPort.Encoding.GetBytes("$Line`n")
    # In pieces with a gap, as push.ps1 does, for a receive buffer of 256 bytes.
    for ($at = 0; $at -lt $bytes.Length; $at += 192) {
        if ($at) { Start-Sleep -Milliseconds 25 }
        $script:BoardPort.Write($bytes, $at, [Math]::Min(192, $bytes.Length - $at))
    }
}

# Sends a gesture that does not exist, which the board refuses at once, even under another
# gesture. Returns its number.
function Send-BoardMark {
    $script:BoardMarks++
    Send-BoardLine "touch end-of-$($script:BoardMarks)"
    return $script:BoardMarks
}

# Sends one line and waits until the board is done with it. Returns an object:
#
#   Said     every line that came meanwhile, the app's own included
#   Answer   the line that answers it, or '' for a command that has none of its own
#   Ok       whether it was carried out: false for a touch that was refused or stopped,
#            for a refused `tree` and for JavaScript that threw
#   Widgets  for `tree`, its widgets as objects
#
# The board's USB driver drops output now and then when this end is slow to read. `tree`
# changes nothing, so what did not come whole is asked for again. Nothing else is ever sent
# twice: a second tap would be another tap. If its answer is lost, that is an error.
function Invoke-Board([string]$Command, [double]$TimeoutSec = 10) {
    $Command = $Command.Trim()
    if (-not $Command) { Stop-Board 1 'There is no command in an empty line.' }
    if ($Command -match '[\r\n]') { Stop-Board 1 'A command is one line.' }
    if ($Command -cmatch '^app-(begin|end)( |$)') { Stop-Board 1 'push.ps1 is what uploads a script.' }
    if ([Text.Encoding]::UTF8.GetByteCount($Command) -gt 4096) { Stop-Board 1 'The board refuses a line over 4096 bytes.' }

    if ($Command -cmatch '^tree( |$)') { return Get-WholeTree $Command $TimeoutSec }

    $said = New-Object Collections.Generic.List[string]
    $clock = [Diagnostics.Stopwatch]::StartNew()

    if ($Command -cmatch '^touch( |$)') {
        # The board quotes the first 39 characters.
        $gesture = ($Command.Substring(5).Trim() -replace '\s+', ' ')
        # A gesture of its own length comes on top.
        if ($gesture -match '^(hold|drag) .* (\d{1,5})$') { $TimeoutSec += [int]$Matches[2] / 1000 }
        $quoted = [regex]::Escape($gesture.Substring(0, [Math]::Min(39, $gesture.Length)))
        Send-BoardLine "touch $gesture"
        while ($true) {
            $line = Read-BoardLine $clock $TimeoutSec $Command
            if ($BoardMark -and -not $line) { continue }
            $said.Add($line)
            # The end of a stack trace can be on the same line, in front.
            if ($line -cmatch "\[touch\] (done|refused|stopped) $quoted(: .*)?$") {
                return [pscustomobject]@{ Said = $said.ToArray(); Answer = $Matches[0]; Ok = $Matches[1] -ceq 'done' }
            }
        }
    }

    # What the others answer differs, and some say nothing. The board takes one line after
    # the other, so when it has answered a mark it is done with what came before.
    Send-BoardLine $Command
    $mark = Send-BoardMark
    $answer = ''
    $ok = $true
    while ($true) {
        $line = Read-BoardLine $clock $TimeoutSec $Command
        if ($line -or -not $BoardMark) { $said.Add($line) }
        if ($BoardMark -eq $mark) {
            # JavaScript always has an answer.
            if (-not $answer -and $Command -cnotmatch "^($($BoardCommands -join '|'))( |$)") {
                Stop-Board 6 "NO ANSWER - the board's answer to '$Command' was lost on the way. It was sent once, and the board is done with it."
            }
            return [pscustomobject]@{ Said = $said.ToArray(); Answer = $answer; Ok = $ok }
        }
        if (-not $answer -and $line -cmatch '^\[repl\] ') { $answer = $line }
        if ($line -cmatch '^\[js\] ERROR: |^\[repl\] no VM running$') {
            $ok = $false
            if (-not $answer) { $answer = $line }
        }
    }
}

# Invoke-Board for `tree` and `tree N`. `tree` alone goes on until it has every part.
#
# Each request goes out between two marks. What comes ahead of the first belongs to an
# earlier request, and the second says that no more will come. A part counts only if it is
# whole: its first line, a readable line for each widget that the last line says there are,
# and the last line.
function Get-WholeTree([string]$Command, [double]$TimeoutSec) {
    $said = New-Object Collections.Generic.List[string]     # the parts that are whole, and what the app said
    $widgets = New-Object Collections.Generic.List[object]
    $part = $Command
    $total = -1       # what the parts so far say there are
    $tries = 0        # at this part
    $changes = 0      # how often the parts did not fit together
    $clock = New-Object Diagnostics.Stopwatch

    while ($true) {
        if ($tries++ -eq 5) { Stop-Board 1 "LOST - lines of '$part' went missing on the way, five times." }
        $clock.Restart()
        $before = Send-BoardMark
        Send-BoardLine $part
        $after = Send-BoardMark
        $mine = $false    # the first mark has come
        $begin = $null    # the first line, as a match
        $end = $null
        $lines = New-Object Collections.Generic.List[string]
        while (-not $end) {
            $line = Read-BoardLine $clock $TimeoutSec $Command
            if ($BoardMark -eq $before) { $mine = $true }
            if ($BoardMark -eq $after) { break }
            if ($BoardMark -and -not $line) { continue }
            if ($line -cmatch '\[tree\] refused: .*' -and $mine) {
                $said.Add($line)
                return [pscustomobject]@{ Said = $said.ToArray(); Answer = $Matches[0]; Ok = $false; Widgets = @() }
            }
            # The end of a stack trace can be on the same line, in front.
            $first = [regex]::Match($line, '\[tree\] begin (\d+) of (\d+) in ')
            if ($first.Success) {
                if ($mine) { $begin = $first; $lines.Clear(); $lines.Add($line) }
            } elseif ($line.StartsWith('[tree] end ')) {
                if ($mine) { $lines.Add($line); $end = [regex]::Match($line, '^\[tree\] end (\d+) of (\d+)$') }
            } elseif ($line.StartsWith('{"depth":')) {
                $lines.Add($line)
            } else { $said.Add($line) }
        }
        if (-not $begin -or -not $end -or -not $end.Success) { continue }

        $from = [int]$begin.Groups[1].Value
        $to = [int]$end.Groups[1].Value
        $of = [int]$end.Groups[2].Value
        if ($lines.Count - 2 -ne $to - $from -or [int]$begin.Groups[2].Value -ne $of) { continue }
        $found = New-Object Collections.Generic.List[object]
        try { for ($i = 1; $i -lt $lines.Count - 1; $i++) { $found.Add((ConvertFrom-Json $lines[$i])) } } catch { continue }

        if ($total -ge 0 -and $of -ne $total) {
            # The screen has changed since the part before, so the parts do not fit together.
            if (++$changes -eq 5) { Stop-Board 1 "CHANGING - the number of widgets changed five times while the tree came in parts. 'tree 0' gives one part." }
            $part = $Command
            $total = -1
            $tries = 0
            $kept = @($said | Where-Object { $_ -cnotmatch '^\{"depth":|\[tree\] (begin|end) ' })
            $said.Clear()
            $kept | ForEach-Object { $said.Add($_) }
            $widgets.Clear()
            continue
        }
        $said.AddRange($lines)
        $widgets.AddRange($found)
        if ($Command -cne 'tree' -or $to -ge $of) {
            return [pscustomobject]@{ Said = $said.ToArray(); Answer = $lines[$lines.Count - 1]; Ok = $true; Widgets = $widgets.ToArray() }
        }
        $total = $of
        $tries = 0
        $part = "tree $to"
    }
}

# The widgets on the screen, as objects with the properties that the lines have
# (docs/build-and-deploy.md). A property that a line leaves out is $null.
function Get-BoardTree { return (Invoke-Board 'tree').Widgets }

# The path of the app that is on the screen. It asks for no widget.
function Get-BoardApp {
    $first = (Invoke-Board 'tree 999999').Said | Where-Object { $_ -cmatch '^\[tree\] begin ' } | Select-Object -Last 1
    return $first -creplace '^\[tree\] begin \d+ of \d+ in ', ''
}
