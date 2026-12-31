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
$BoardMarks = 0          # how many lines that only ask for an answer were sent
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
function Read-BoardLine([Diagnostics.Stopwatch]$Clock, [double]$Limit, [string]$Command) {
    while (($end = $script:BoardHeard.IndexOf("`n")) -lt 0) {
        if ($Clock.Elapsed.TotalSeconds -ge $Limit) {
            Stop-Board 6 ("NO ANSWER - the board did not answer '$Command' in $Limit s. It is busy, or an upload that was cut off is " +
                          'still open (it ends after 30 s of silence), or its firmware is older than these commands.')
        }
        Start-Sleep -Milliseconds 10
        $script:BoardHeard += $script:BoardPort.ReadExisting()
    }
    $line = $script:BoardHeard.Substring(0, $end).TrimEnd("`r")
    $script:BoardHeard = $script:BoardHeard.Substring($end + 1)
    if ($line -cmatch '^ESP-ROM:') { Stop-Board 8 "RESTARTED - the board restarted at '$Command'." }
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

# Sends one line and waits until the board is done with it. Returns an object:
#
#   Said     every line that came meanwhile, the app's own included
#   Answer   the line that answers it, or '' for a command that has none of its own
#   Ok       whether it was carried out: false for a touch that was refused or stopped,
#            for a refused `tree` and for JavaScript that threw
#
# `tree` alone goes on until it has the whole tree. A part of which a line was lost on the
# way is asked for again.
function Invoke-Board([string]$Command, [double]$TimeoutSec = 10) {
    $Command = $Command.Trim()
    if (-not $Command) { Stop-Board 1 'There is no command in an empty line.' }
    if ($Command -match '[\r\n]') { Stop-Board 1 'A command is one line.' }
    if ($Command -cmatch '^app-(begin|end)( |$)') { Stop-Board 1 'push.ps1 is what uploads a script.' }
    if ([Text.Encoding]::UTF8.GetByteCount($Command) -gt 4096) { Stop-Board 1 'The board refuses a line over 4096 bytes.' }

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
            $said.Add($line)
            # The end of a stack trace can be on the same line, in front.
            if ($line -cmatch "\[touch\] (done|refused|stopped) $quoted(: .*)?$") {
                return [pscustomobject]@{ Said = $said.ToArray(); Answer = $Matches[0]; Ok = $Matches[1] -ceq 'done' }
            }
        }
    }

    if ($Command -cmatch '^tree( |$)') {
        # The board's USB driver drops a line now and then when this end is slow to read, so
        # each part is counted, and asked for again if it is not whole.
        $part = $Command
        $lost = 0
        $first = 0
        $from = 0
        Send-BoardLine $part
        while ($true) {
            $line = Read-BoardLine $clock $TimeoutSec $Command
            $said.Add($line)
            if ($line -cmatch '\[tree\] begin (\d+) of \d+ in ') {
                $first = $said.Count
                $from = [int]$Matches[1]
            }
            if ($line -cmatch '\[tree\] refused: .*') { return [pscustomobject]@{ Said = $said.ToArray(); Answer = $Matches[0]; Ok = $false } }
            if ($line -cmatch '^\[tree\] end (\d+) of (\d+)$') {
                if (-not $first -or $said.Count - 1 - $first -ne [int]$Matches[1] - $from) {
                    if (++$lost -eq 5) { Stop-Board 1 "LOST - lines of '$part' went missing on the way, five times." }
                    if ($first) { $said.RemoveRange($first - 1, $said.Count - $first + 1) } else { $said.RemoveAt($said.Count - 1) }
                    $first = 0
                    Send-BoardLine $part
                    continue
                }
                $first = 0
                if ($Command -cne 'tree' -or [int]$Matches[1] -ge [int]$Matches[2]) {
                    return [pscustomobject]@{ Said = $said.ToArray(); Answer = $line; Ok = $true }
                }
                $part = "tree $($Matches[1])"
                Send-BoardLine $part
            }
        }
    }

    # What the others answer differs, and some say nothing. The board takes one line after
    # the other, so the refusal of a gesture that does not exist means that it is done.
    $script:BoardMarks++
    $mark = "end-of-$($script:BoardMarks)"
    Send-BoardLine $Command
    Send-BoardLine "touch $mark"
    $answer = ''
    $ok = $true
    while ($true) {
        $line = Read-BoardLine $clock $TimeoutSec $Command
        if ($line -cmatch "^(.*)\[touch\] refused ${mark}: ") {
            if ($Matches[1]) { $said.Add($Matches[1]) }
            return [pscustomobject]@{ Said = $said.ToArray(); Answer = $answer; Ok = $ok }
        }
        $said.Add($line)
        if (-not $answer -and $line -cmatch '^\[repl\] ') { $answer = $line }
        if ($line -cmatch '^\[js\] ERROR: |^\[repl\] no VM running$') {
            $ok = $false
            if (-not $answer) { $answer = $line }
        }
    }
}

# The widgets on the screen, as objects with the properties that the lines have
# (docs/build-and-deploy.md). A property that a line leaves out is $null.
function Get-BoardTree {
    foreach ($line in (Invoke-Board 'tree').Said) {
        if ($line.StartsWith('{"depth":')) { ConvertFrom-Json $line }
    }
}

# The path of the app that is on the screen. It asks for no widget.
function Get-BoardApp {
    $first = (Invoke-Board 'tree 999999').Said | Where-Object { $_ -cmatch '^\[tree\] begin ' } | Select-Object -Last 1
    return $first -creplace '^\[tree\] begin \d+ of \d+ in ', ''
}
