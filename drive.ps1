# drive.ps1 - look at what is on the board's screen, and touch it, from a PC.
#
#   .\drive.ps1 tree                                  # every widget on the screen
#   .\drive.ps1 'touch tap 160 80'                    # a tap there
#   .\drive.ps1 'touch drag 250 90 60 90 200' tree    # a swipe, and what came of it
#   .\drive.ps1 'sys.uptime()' -Port COM7             # any other line the board takes
#
# It sends the commands in order, each one when the board is done with the one before, and
# prints everything the board says. The commands and the lines of the tree are described
# in docs/build-and-deploy.md. For a check that decides on what it sees, dot-source
# tools/board.ps1 as tools/drive-check.ps1 does.
#
# A finger that is put down with `touch down` stays down when this ends, for 10 seconds.
#
# Exit codes, which are push.ps1's where they mean the same: 0 all of it was carried out,
# 1 nothing was sent or the port failed, 3 the board refused or stopped one of them or a
# line of JavaScript threw, and the ones after it were not sent, 6 the board did not answer
# in time, 8 it restarted.

[CmdletBinding(PositionalBinding = $false)]   # or the first command would be the port
param(
    [string]$Port,
    $TimeoutSec = 10,
    [Parameter(ValueFromRemainingArguments = $true)]$Commands
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'tools/board.ps1')

trap {
    Write-Host "`n$_" -ForegroundColor Red
    exit $BoardFailure
}

$TimeoutSec = $TimeoutSec -as [int]
if ($TimeoutSec -notin 1..86400) { throw '-TimeoutSec is a whole number of seconds from 1 to 86400.' }
if (-not $Commands) { throw "Say what to do: .\drive.ps1 tree, or .\drive.ps1 'touch tap 160 80'" }

try {
    Open-Board $Port
    if ($BoardRestarted) { Write-Host 'The board has only just started, so it may not be in the app you left it in.' -ForegroundColor Yellow }
    foreach ($command in $Commands) {
        Write-Host "> $command" -ForegroundColor DarkGray
        $result = Invoke-Board $command $TimeoutSec
        $result.Said | ForEach-Object { Write-Host $_ }
        if (-not $result.Ok) {
            Write-Host "`nNOT DONE - $command" -ForegroundColor Red
            exit 3
        }
    }
    exit 0
} finally {
    Close-Board
}
