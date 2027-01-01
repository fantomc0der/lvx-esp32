# flash.ps1 - build + upload a board firmware from the command line.
#
# Builds one of firmware/boards/*, linking the two shared libraries
# (quickjs-ng, lvgl-js-bindings) via --library because they live in
# firmware/ rather than in the Arduino libraries folder.
#
#   .\flash.ps1                            # build the default board, upload, monitor
#   .\flash.ps1 -Board other-board         # build a different board
#   .\flash.ps1 -Port COM7                 # force a port
#   .\flash.ps1 -BuildOnly                 # compile only
#   .\flash.ps1 -NoMonitor                 # build and upload, for use from another script
#   .\flash.ps1 -Monitor                   # just open the serial monitor

param(
    [string]$Board = 'waveshare-s3-touch-147',
    [string]$Port,
    [switch]$BuildOnly,
    [switch]$NoMonitor,
    [switch]$Monitor
)

$ErrorActionPreference = 'Stop'

if ($Monitor -and $NoMonitor) { throw 'Pick one of -Monitor and -NoMonitor.' }

$Firmware   = Join-Path $PSScriptRoot 'firmware'
$SketchPath = Join-Path $Firmware "boards/$Board"
if (-not (Test-Path $SketchPath)) {
    $available = (Get-ChildItem (Join-Path $Firmware 'boards') -Directory).Name -join ', '
    throw "No such board '$Board'. Available: $available"
}
# Vendored/shared code lives in libraries beside the boards, not inside them.
$Libs = @(
    Join-Path $Firmware 'quickjs-ng'        # the JS engine
    Join-Path $Firmware 'lvgl-js-bindings'  # the LVGL bindings
) | ForEach-Object { '--library', $_ }
# What decides the binary and is in the repository: this script for the options below.
$Sources = @("firmware/boards/$Board", 'firmware/quickjs-ng', 'firmware/lvgl-js-bindings', 'flash.ps1')
$Stamp = Join-Path $Firmware 'lvgl-js-bindings/src/build_stamp.h'
$BuildInfo = Join-Path $Firmware 'lvgl-js-bindings/src/build_info.cpp'
$Lock = Join-Path $Firmware 'flash.lock'
$Fqbn   = 'esp32:esp32:esp32s3:' + (@(
    'PSRAM=opi'                          # ESP32-S3R8 = OCTAL psram. Wrong value -> boot loop.
    'FlashSize=16M'
    'PartitionScheme=app3M_fat9M_16MB'   # 3MB app + the 9.9MB FATFS that can hold app.js
    'CDCOnBoot=cdc'                      # needed for Serial over the native USB-C port
    'FlashMode=qio'
    'USBMode=hwcdc'
) -join ',')

function Get-Cli {
    $cmd = Get-Command arduino-cli -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $bundled = 'C:\Program Files\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe'
    if (Test-Path $bundled) { return $bundled }
    throw 'arduino-cli not found. Install it, or use Arduino IDE directly.'
}

function Find-Port {
    $json = & $cli board list --format json 2>$null | ConvertFrom-Json
    foreach ($p in $json.detected_ports) {
        if ($p.matching_boards) { return $p.port.address }
    }
    $ports = [System.IO.Ports.SerialPort]::GetPortNames()
    if ($ports.Count -eq 1) { return $ports[0] }
    if ($ports.Count -eq 0) {
        throw @"
No serial port found. Check, in order:
  1. Is it a DATA USB-C cable? Charge-only cables enumerate nothing.
  2. Try the bootloader: hold BOOT, tap RESET, release BOOT, then re-run.
  3. Confirm Windows sees it - an Espressif board shows up as VID_303A:
       Get-PnpDevice -PresentOnly | Where-Object { `$_.InstanceId -match 'VID_303A' }
"@
    }
    throw "Multiple ports found ($($ports -join ', ')). Pick one with -Port COMx."
}

# Which source a build is of: the short hash of the commit, with -dirty after it when
# $Sources are not what that commit holds, untracked files included. Nothing else counts,
# so an edited app leaves the firmware clean. Empty without git, in a copy that is not a
# git checkout, and in one that sits somewhere inside another repository, whose commit
# would say nothing about it.
function Get-BuildCommit {
    # Windows PowerShell makes an error of every line that git writes to stderr.
    $ErrorActionPreference = 'Continue'
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) { return '' }
    if (& git -C $PSScriptRoot rev-parse --show-prefix 2>$null) { return '' }
    $commit = & git -C $PSScriptRoot rev-parse --short=7 --verify HEAD 2>$null
    if ($LASTEXITCODE -ne 0) { return '' }
    $changed = & git -C $PSScriptRoot status --porcelain --untracked-files=all -- $Sources 2>$null
    if ($LASTEXITCODE -ne 0) { return '' }
    if ($changed) { return "$commit-dirty" }
    return "$commit"
}

# What build_info.cpp gets to know about this build. The header is there only while the
# build runs, or a later one by other means would pass off this commit as its own.
# arduino-cli compiles a file again when it is newer than its object, or when something it
# included is newer or gone. So build_info.cpp is made new here, since an object from a
# build without the header does not have it on its list, and after this build it is
# compiled again because the header is gone. No other file is: a define on the command
# line would be a new build of everything. A header that a killed run left is replaced.
function Write-BuildStamp([string]$Commit) {
    $time = [DateTime]::UtcNow.ToString("yyyy-MM-dd'T'HH:mm:ss'Z'", [Globalization.CultureInfo]::InvariantCulture)
    $lines = @('// Written by flash.ps1 for one build, and removed after it.')
    if ($Commit) { $lines += "#define JSVM_BUILD_COMMIT `"$Commit`"" }
    $lines += "#define JSVM_BUILD_TIME `"$time`"", ''
    [IO.File]::WriteAllText($Stamp, ($lines -join "`n"), [Text.Encoding]::ASCII)
    [IO.File]::SetLastWriteTimeUtc($BuildInfo, [DateTime]::UtcNow)
}

# What .NET reports for a file that another process has locked: a sharing violation on
# Windows, and elsewhere the system's own number for EWOULDBLOCK, which is 11 on Linux and
# 35 on macOS and the BSDs. Each of the two is another error to the other system.
function Get-LockedCode($Windows, $Linux) {
    if ($Windows) { return 0x80070020 }
    if ($Linux) { return 11 }
    return 35
}

# Keeps every other run in this folder out until what it puts in $Held is closed. What
# holds them off is that the file is open, not that it exists, so one that was left behind
# is in nobody's way.
#
# arduino-cli inherits an open file. If this script is killed, arduino-cli goes on, and the
# next run has to wait for that too. On Windows the lock file itself is inherited. .NET on
# Linux locks a file that is to be inherited only against those who open it for themselves
# alone, which would let a second run in. So the lock ends with this script there, and what
# arduino-cli inherits is a second file, which whoever has the lock opens for itself alone
# once, to see that no arduino-cli has it. Any file that is there for every build will do.
#
# One gap is left on Linux, where the name of a lock file goes before the lock does. A run
# that opened the file before that and locks it after has a lock on a file without a name,
# and a third run can make a new one. Both get in only if the third also looks at
# build_info.cpp before the other one holds it, and all of that takes microseconds.
function Lock-Folder {
    $windows = $env:OS -eq 'Windows_NT'
    $share = if ($windows) { [IO.FileShare]::Inheritable } else { [IO.FileShare]::None }
    try {
        $Held.Add([IO.FileStream]::new($Lock, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::Write, $share, 1, [IO.FileOptions]::DeleteOnClose))
        if (-not $windows) {
            [IO.File]::Open($BuildInfo, 'Open', 'Read', 'None').Dispose()
            $Held.Add([IO.File]::Open($BuildInfo, 'Open', 'Read', 'Inheritable'))
        }
    } catch [IO.IOException] {
        if ($_.Exception.HResult -ne (Get-LockedCode $windows $IsLinux)) { throw }
        throw 'Another build or upload is running in this folder. Wait for it, or build in another git worktree. If its flash.ps1 was killed, its arduino-cli is still running.'
    }
}

$cli = Get-Cli
Write-Host "arduino-cli : $cli"
Write-Host "board       : $Board"
Write-Host "sketch      : $SketchPath"
Write-Host "fqbn        : $Fqbn`n"

if ($Monitor) {
    if (-not $Port) { $Port = Find-Port }
    Write-Host "Monitoring $Port at 115200 (Ctrl+C to stop)`n"
    & $cli monitor -p $Port --config baudrate=115200
    return
}

Write-Host '--- compiling ---'
$commit = Get-BuildCommit
Write-Host "commit      : $(if ($commit) { $commit } else { 'unknown' })"
$Held = New-Object 'Collections.Generic.List[IO.FileStream]'
try {
    Lock-Folder
    try {
        Write-BuildStamp $commit
        & $cli compile @Libs -b $Fqbn $SketchPath
        $compiled = $LASTEXITCODE -eq 0
    } finally {
        [IO.File]::Delete($Stamp)
    }
    if (-not $compiled) { throw 'Compile failed.' }
    Write-Host "compile OK`n"

    if ($BuildOnly) { Write-Host 'BuildOnly set - not uploading.'; return }

    # The upload reads what was built from a folder that every build of this sketch writes
    # to, so the lock is held until it is done. The monitor reads nothing and can stay open
    # for hours, so it runs without.
    if (-not $Port) { $Port = Find-Port }
    Write-Host "--- uploading to $Port ---"
    & $cli upload -b $Fqbn -p $Port $SketchPath
    if ($LASTEXITCODE -ne 0) {
        throw @"
Upload failed. Most common cause is the board not being in download mode:
  hold BOOT, tap RESET, release BOOT, then re-run this script.
Note the port number often CHANGES in bootloader mode - re-check with -Port.
"@
    }
} finally {
    # The lock last, or the next run could have it and still find the other file taken.
    $Held.Reverse()
    foreach ($file in $Held) { $file.Dispose() }
}

# A monitor ends when its input does or when somebody stops it. Without a person at the
# keyboard that can be never, and nothing else can open the port until then. Input that is
# redirected gives such a run away, but one that has a console window of its own looks like
# a person's, so a script that starts this one should say -NoMonitor.
if ($NoMonitor) { Write-Host "`nupload OK - NoMonitor set, not opening the monitor."; return }
if ([Console]::IsInputRedirected) {
    Write-Host "`nupload OK - input is redirected, not opening the monitor. -Monitor opens it."
    return
}
Write-Host "`nupload OK - opening monitor (Ctrl+C to stop)`n"
& $cli monitor -p $Port --config baudrate=115200
