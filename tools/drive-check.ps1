# drive-check.ps1 - the touch behaviour of the firmware, checked on a board with no finger.
#
#   .\tools\drive-check.ps1            # -Port COMx if there is more than one
#
# It pushes app\drive-check.js, and then the firmware's `touch` command moves a finger over
# it while `tree` says what is on the screen before and after. LVGL raises every event as it
# does for a person. Then it goes through the launcher to the Vitals app, which has to be
# in /apps, and back by the firmware's corner button. It ends with
#
#   DRIVECHECK 86 passed, 0 failed
#
# The exit code is 0 if none failed and 1 otherwise, or push.ps1's when the push failed.
#
# It takes /drive-check.js off the card again, moves no pin, and leaves the board in the
# launcher. Of what the board says it prints only what a failed check compared, so nothing
# that another app logs is in the output.

param([string]$Port)

$ErrorActionPreference = 'Stop'
$Repo = Split-Path $PSScriptRoot
. (Join-Path $PSScriptRoot 'board.ps1')

if (-not $Port) { $Port = Find-BoardPort }
$Script = '/drive-check.js'

& (Join-Path $Repo 'push.ps1') -Path (Join-Path $Repo 'app/drive-check.js') -Dest $Script -Port $Port
if ($LASTEXITCODE) { exit $LASTEXITCODE }

$pass = 0
$fail = 0

function Assert-Board([string]$Name, [bool]$Ok, [string]$Got) {
    if ($Ok) { $script:pass++; Write-Host "PASS $Name" }
    else { $script:fail++; Write-Host "FAIL $Name - got: $Got" -ForegroundColor Red }
}

function Assert-Equal([string]$Name, $Got, $Want) { Assert-Board $Name ("$Got" -ceq "$Want") "'$Got', not '$Want'" }

# A gesture that is not carried out is an error of its own, whatever it was to show.
function Touch([string]$Gesture) {
    $answer = (Invoke-Board "touch $Gesture").Answer
    if ($answer -cne "[touch] done $Gesture") { $script:fail++; Write-Host "FAIL $answer" -ForegroundColor Red }
}

function Ask([string]$Js) { return (Invoke-Board $Js).Answer -creplace '^\[repl\] ', '' }

# The first widget that $Is is true for, or $null. A widget in a part of the screen that is
# scrolled away is in the tree too.
function Find-Widget([scriptblock]$Is) { return Get-BoardTree | Where-Object $Is | Select-Object -First 1 }

# The same, for something that takes a few frames, like a list that rolls to a stop.
function Wait-Widget([scriptblock]$Is) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    do { $found = Find-Widget $Is } while (-not $found -and $clock.Elapsed.TotalSeconds -lt 4)
    return $found
}

function Wait-App([string]$Path) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    do { $app = Get-BoardApp } while ($app -cne $Path -and $clock.Elapsed.TotalSeconds -lt 8)
    return $app
}

function Center($Widget) { return "$([int][Math]::Floor($Widget.x + $Widget.w / 2)) $([int][Math]::Floor($Widget.y + $Widget.h / 2))" }

# A row of a list by the text that it has, and the labels in it.
function Get-Row([string]$Text) {
    $all = @(Get-BoardTree)
    for ($i = 0; $i -lt $all.Count; $i++) {
        if ($all[$i].kind -ne 'row' -or $all[$i].text -cne $Text) { continue }
        $columns = @()
        for ($n = $i + 1; $n -lt $all.Count -and $all[$n].depth -gt $all[$i].depth; $n++) { $columns += $all[$n] }
        return @{ row = $all[$i]; columns = $columns }
    }
    throw "there is no row '$Text'"
}

# A point on the ring of a square arc, clockwise from its right.
function On-Ring($Arc, [int]$Angle) {
    $turn = $Angle * [Math]::PI / 180
    $half = $Arc.w / 2
    return "$([int]($Arc.x + $half + ($half - 6) * [Math]::Cos($turn))) $([int]($Arc.y + $half + ($half - 6) * [Math]::Sin($turn)))"
}

function Start-Script {
    # Opening the port can have restarted the board into another app.
    $null = Invoke-Board "sys.launch('$Script')"
    $app = Wait-App $Script
    if ($app -cne $Script) { throw "$Script does not start" }
}

try {
    Open-Board $Port
    Start-Script

    $size = (Ask "S.w + ' ' + S.h") -split ' ' | ForEach-Object { [int]$_ }

    # ---- a button
    $button = Find-Widget { $_.kind -eq 'button' -and $_.text -eq 'Tap me' }
    Assert-Board 'the tree has the button' ($button.w -eq 90 -and $button.h -eq 36 -and $button.clickable -and -not $button.part) "$button"
    Touch "tap $(Center $button)"
    Assert-Equal 'a tap is a click' (Ask 'take()') 'button:press button:release button:click'
    Touch "hold $(Center $button) 700"
    Assert-Equal 'a hold is a long press' (Ask 'take()') 'button:press button:longpress button:release button:click'
    Touch "down $(Center $button)"
    Assert-Equal 'a finger that is down is a press' (Ask 'take()') 'button:press'
    Assert-Board 'and the button shows it' ([bool](Find-Widget { $_.text -eq 'Tap me' -and $_.pressed })) 'not pressed'
    Touch "move $(Center $button)"
    Touch 'up'
    Assert-Board 'until it lifts' (-not (Find-Widget { $_.text -eq 'Tap me' -and $_.pressed })) 'pressed'
    $null = Ask 'take()'
    Touch "drag $(Center $button) $($button.x + 45) 120 200"
    # LVGL leaves a finger on the widget that it pressed, wherever it goes.
    Assert-Equal 'one that slides off stays on the button' (Ask 'take()') 'button:press button:release button:click'

    # ---- a finger that is down when the script is started again
    Touch "down $(Center $button)"
    $null = Ask "globalThis.before = 1; sys.launch('$Script')"
    $clock = [Diagnostics.Stopwatch]::StartNew()
    do { $before = Ask 'typeof before' } while ($before -cne 'undefined' -and $clock.Elapsed.TotalSeconds -lt 8)
    Assert-Equal 'the script starts again under a finger' $before 'undefined'
    $lift = (Invoke-Board 'touch up').Answer
    Assert-Board 'which is off the screen by then' ($lift -clike '`[touch`] refused up: *') $lift
    Assert-Equal 'and it hears nothing of it' (Ask 'take()') ''
    Touch "tap $(Center $button)"
    Assert-Equal 'but all of the next tap' (Ask 'take()') 'button:press button:release button:click'

    # ---- widgets with a value
    $switch = Find-Widget { $_.kind -eq 'switch' }
    Assert-Equal 'a switch is off' $switch.value 'False'
    Touch "tap $(Center $switch)"
    Assert-Equal 'a tap turns it on' (Find-Widget { $_.kind -eq 'switch' }).value 'True'
    Assert-Equal 'and raises a change' (Ask 'take()') 'switch:change=true'

    $box = Find-Widget { $_.kind -eq 'checkbox' }
    Touch "tap $(Center $box)"
    Assert-Equal 'a checkbox is checked by a tap' (Find-Widget { $_.kind -eq 'checkbox' }).value 'True'
    Assert-Equal 'which is a change too' (Ask 'take()') 'checkbox:change=true'

    $slider = Find-Widget { $_.kind -eq 'slider' }
    Assert-Equal 'a slider starts at 10' $slider.value 10
    $y = $slider.y + 6
    Touch "drag $($slider.x + 15) $y $($slider.x + 112) $y 400"
    $value = (Find-Widget { $_.kind -eq 'slider' }).value
    Assert-Board 'and goes where it is dragged' ($value -ge 72 -and $value -le 78) $value
    $heard = Ask 'take()'
    Assert-Board 'with a change for each step, the last one its value' ($heard -cmatch "^slider:press (slider:change=\d+ ){3,}.*slider:release" -and $heard -cmatch "slider:change=$value( slider:release)?$") $heard

    # ---- a dropdown
    $dropdown = Find-Widget { $_.kind -eq 'dropdown' }
    Assert-Equal 'a dropdown is closed, on its first row' "$($dropdown.text) $($dropdown.open)" 'red False'
    Touch "tap $(Center $dropdown)"
    Assert-Equal 'a tap opens it' (Find-Widget { $_.kind -eq 'dropdown' }).open 'True'
    $rows = Find-Widget { $_.kind -eq 'dropdown-list' -and -not $_.hidden }
    Touch "tap $([int]($rows.x + 20)) $([int][Math]::Floor($rows.y + $rows.h * 5 / 6))"
    $dropdown = Find-Widget { $_.kind -eq 'dropdown' }
    Assert-Equal 'a tap on its last row picks that, and closes it' "$($dropdown.text) $($dropdown.value) $($dropdown.open)" 'blue 2 False'
    $heard = Ask 'take()'
    Assert-Board 'which is a change' ($heard -cmatch 'dropdown:ready' -and $heard -cmatch 'dropdown:change=2') $heard
    Touch "tap $(Center $dropdown)"
    Touch 'tap 10 165'
    $dropdown = Find-Widget { $_.kind -eq 'dropdown' }
    Assert-Equal 'a tap beside an open list closes it' "$($dropdown.value) $($dropdown.open)" '2 False'
    Assert-Equal 'and is a cancel' (Ask 'take()') 'dropdown:ready dropdown:cancel'

    # ---- a list that the script opens or closes
    Assert-Equal 'a script opens it' (Ask 'colors.open().isOpen()') 'true'
    Assert-Equal 'which the tree says' (Find-Widget { $_.kind -eq 'dropdown' }).open 'True'
    $rows = Find-Widget { $_.kind -eq 'dropdown-list' -and -not $_.hidden }
    $row = "$([int]($rows.x + 20)) $([int][Math]::Floor($rows.y + $rows.h / 6))"
    Assert-Equal 'and no event' (Ask 'take()') ''
    Touch "tap $row"
    Assert-Equal 'a finger picks a row of it' (Ask 'take()') 'dropdown:cancel dropdown:change=0'
    $null = Ask 'colors.open()'
    Touch 'tap 10 165'
    Assert-Equal 'or closes it with a tap beside it' (Ask "take() + ' ' + colors.isOpen()") 'dropdown:cancel false'
    $null = Ask 'colors.value(2).open()'
    Touch "down $row"
    $null = Ask 'colors.close()'
    Touch 'up'
    Assert-Equal 'one that closes under a finger has nothing picked' (Ask "take() + ' ' + colors.value() + ' ' + colors.isOpen()") ' 2 false'
    foreach ($way in @(@('hidden', 'colors.set({ hidden: true })', 'colors.set({ hidden: false })'), @('on another tab', 'tabs.value(1)', 'tabs.value(0)'))) {
        Touch "tap $(Center $dropdown)"
        Assert-Equal 'a tap opens it again' (Ask "take() + ' ' + colors.isOpen()") 'dropdown:ready true'
        $null = Ask $way[1]
        $lists = @(Get-BoardTree | Where-Object { $_.kind -eq 'dropdown-list' -and -not $_.hidden })
        Assert-Equal "with the dropdown $($way[0]) there is no list" $lists.Count 0
        Touch "tap $row"
        $null = Ask $way[2]
        Assert-Equal 'nor anything to pick where it was' (Ask "colors.value() + ' ' + colors.isOpen()") '2 false'
        $null = Ask 'take()'
    }

    # ---- a widget that deletes itself under the finger
    $gone = Find-Widget { $_.text -eq 'Delete me' }
    Touch "hold $(Center $gone) 600"
    Assert-Equal 'a button that deletes itself is pressed once' (Ask 'take()') 'gone:press'
    Assert-Board 'and gone' (-not (Find-Widget { $_.text -eq 'Delete me' })) 'still there'

    # ---- tabs and a list
    Touch 'drag 280 150 60 150 200'
    Assert-Equal 'a swipe goes to the next tab' (Wait-Widget { $_.kind -eq 'tabview' -and $_.value -eq 1 }).value 1
    Start-Sleep -Milliseconds 500
    Assert-Equal 'and is one change' (Ask 'take()') 'tabs:change=1'

    $list = Find-Widget { $_.kind -eq 'list' }
    Assert-Board 'a list has more below' ($list.beyond[1] -eq 0 -and $list.beyond[3] -gt 200) "$($list.beyond)"
    Touch 'drag 100 160 100 50 300'
    Start-Sleep -Milliseconds 1200
    $list = Find-Widget { $_.kind -eq 'list' }
    Assert-Board 'and scrolls under a finger' ($list.beyond[1] -ge 80) "$($list.beyond)"
    $heard = Ask 'take()'
    Assert-Board 'which is no click' ($heard -cnotmatch 'click') $heard
    $row = Find-Widget { $_.kind -eq 'row' -and $_.y -gt 70 -and $_.y + $_.h -lt 170 }
    Touch "tap $(Center $row)"
    $number = $row.text -replace '\D', ''
    Assert-Equal 'a row is where the tree says it is now' (Ask 'take()') "row${number}:release row${number}:click"

    $tab = Find-Widget { $_.kind -eq 'button' -and $_.part -and $_.text -eq 'Turn' }
    Touch "tap $(Center $tab)"
    Assert-Equal 'a tap on a tab goes there' (Find-Widget { $_.kind -eq 'tabview' }).value 2
    Start-Sleep -Milliseconds 700
    $null = Ask 'take()'

    $roller = Find-Widget { $_.kind -eq 'roller' }
    $x = [int]($roller.x + 40)
    Touch "drag $x $($roller.y + $roller.h - 10) $x $($roller.y + 10) 500"
    Start-Sleep -Milliseconds 1000
    $roller = Find-Widget { $_.kind -eq 'roller' }
    Assert-Board 'a roller rolls' ($roller.value -gt 0 -and $roller.text -ne 'one') "$($roller.text) $($roller.value)"
    $heard = Ask 'take()'
    Assert-Board 'which is a change' ($heard -cmatch "roller:change=$($roller.value)$") $heard

    $arc = Find-Widget { $_.kind -eq 'arc' }
    Touch "hold $($arc.x + 55) $($arc.y + 6) 1000"
    $value = (Find-Widget { $_.kind -eq 'arc' }).value
    Assert-Board 'an arc turns to a finger at its top, the middle of its range' ($value -ge 47 -and $value -le 53) $value
    $heard = Ask 'take()'
    Assert-Board 'and says so' ($heard -cmatch "arc:change=$value$") $heard

    # ---- past the end of a dial and of a list
    $tab = Find-Widget { $_.kind -eq 'button' -and $_.part -and $_.text -eq 'Ends' }
    Touch "tap $(Center $tab)"
    Start-Sleep -Milliseconds 700
    $null = Ask 'take()'

    $full, $few = Get-BoardTree | Where-Object { $_.kind -eq 'arc' -and $_.w -eq 100 }
    Touch "down $(On-Ring $full 198)"
    for ($angle = 210; $angle -le 390; $angle += 12) { Touch "move $(On-Ring $full $angle)" }
    Assert-Equal 'a full circle stays at its end when the finger goes past it' (Ask 'full.value()') 100
    $heard = Ask 'take()'
    Assert-Board 'and has only gone up' ($heard -cmatch 'full:change=100$' -and $heard -cnotmatch 'full:change=[1-7]?\d( |$)') $heard
    for ($angle = 378; $angle -ge 180; $angle -= 12) { Touch "move $(On-Ring $full $angle)" }
    Start-Sleep -Milliseconds 200
    $value = [int](Ask 'full.value()')
    Assert-Board 'until the finger comes back over it' ($value -ge 73 -and $value -le 77) $value
    Touch 'up'
    $null = Ask 'take()'
    Touch "hold $(On-Ring $few 0) 800"
    Assert-Equal 'a dial of six values leaves its end, one value at a time' (Ask 'take()') 'few:change=1 few:change=2 few:change=3 few:change=4'

    $on, $long = Get-BoardTree | Where-Object { $_.kind -eq 'dropdown' -and $_.w -eq 90 }
    Touch "tap $(Center $on)"
    $rows = Find-Widget { $_.kind -eq 'dropdown-list' -and -not $_.hidden }
    Touch "drag $($rows.x + 20) $($rows.y + 20) $(Center $on) 200"
    Assert-Equal 'a finger that slides off a list picks nothing' (Ask 'take()') 'onoff:ready'
    Assert-Board 'and the list stays open' ([bool](Find-Widget { $_.kind -eq 'dropdown-list' -and -not $_.hidden })) 'closed'
    Touch "drag $($rows.x + 20) $($rows.y + 20) $($rows.x + 20) $($rows.y + 60) 200"
    Assert-Equal 'one that slides to the other row picks that' (Ask 'take()') 'onoff:cancel onoff:change=1'

    Touch "tap $(Center $long)"
    $rows = Find-Widget { $_.kind -eq 'dropdown-list' -and -not $_.hidden }
    Assert-Equal 'a list with a long row is as wide as the screen' "$($rows.x) $($rows.w)" "0 $($size[0])"
    Touch "drag 280 $($rows.y + 20) 80 $($rows.y + 20) 200"
    Start-Sleep -Milliseconds 800
    $rows = Find-Widget { $_.kind -eq 'dropdown-list' -and -not $_.hidden }
    Assert-Board 'and scrolls sideways by itself' ($rows.x -eq 0 -and $rows.beyond[0] -gt 100) "$($rows.x) $($rows.beyond)"
    Touch "tap 100 $($rows.y + 60)"
    Assert-Equal 'a row of it can be picked then' (Ask 'take()') 'long:ready long:cancel long:change=1'

    # ---- a list whose rows have columns
    $tab = Find-Widget { $_.kind -eq 'button' -and $_.part -and $_.text -eq 'Columns' }
    Touch "tap $(Center $tab)"
    Assert-Equal 'a tap goes to the tab with columns' (Find-Widget { $_.kind -eq 'tabview' }).value 4
    Start-Sleep -Milliseconds 700
    $null = Ask 'take()'
    $one = Get-Row '#1'
    $two = Get-Row '#2'
    Assert-Equal 'the tree has the columns of a row after it' "$($one.columns.text) / $($two.columns.text)" '#1 Focus 11:11 / #2 Long break 0:00'
    Assert-Equal 'those of two rows are in line' "$($two.columns.x) $($two.columns.w)" "$($one.columns.x) $($one.columns.w)"
    $left = $one.columns[0].x - $one.row.x
    $right = $one.row.x + $one.row.w - $one.columns[2].x - $one.columns[2].w
    Assert-Board 'and the last one ends at the edge' ($left -gt 0 -and $right -ge $left -and $right - $left -lt 3) "$left $right"
    for ($i = 0; $i -lt 3; $i++) {
        Touch "tap $(Center $two.columns[$i])"
        Assert-Equal "a tap on column $($i + 1) is one on the row" (Ask 'take()') 'log2:press log2:release log2:click'
    }
    $from = Get-BoardTree | Where-Object { $_.kind -eq 'label' -and $_.text -cmatch '^(Focus|Long break)$' -and $_.y + 8 -lt $size[1] } | Select-Object -Last 1
    Touch "drag $($from.x + 10) $($from.y + 8) $($from.x + 10) $($from.y - 90) 300"
    Start-Sleep -Milliseconds 1200
    $list = Get-BoardTree | Where-Object { $_.kind -eq 'list' } | Select-Object -Last 1
    Assert-Board 'a drag that starts on a column scrolls the list' ($list.beyond[1] -ge 60) "$($list.beyond)"
    $heard = Ask 'take()'
    Assert-Board 'and is no click' ($heard -cnotmatch 'click') $heard

    # ---- a field that is disabled, and then not
    $tab = Find-Widget { $_.kind -eq 'button' -and $_.part -and $_.text -eq 'Field' }
    Touch "tap $(Center $tab)"
    Start-Sleep -Milliseconds 700
    $null = Ask 'take()'
    $field = Find-Widget { $_.kind -eq 'textarea' }
    Assert-Board 'a disabled field has more text above' ($field.disabled -and $field.beyond[1] -gt 80) "$($field.disabled) $($field.beyond)"
    $at = "$($field.beyond)"
    # What is seen with the finger still down, since a field goes back to its cursor after.
    function Drag-Field {
        Touch "down $($field.x + 60) $($field.y + 15)"
        foreach ($y in 30, 45, 60, 75) { Touch "move $($field.x + 60) $($field.y + $y)" }
        $seen = Find-Widget { $_.kind -eq 'textarea' }
        Touch 'up'
        Start-Sleep -Milliseconds 1200
        return $seen
    }
    foreach ($order in 'field', 'field.set({ scroll: false }).set({ scroll: true })') {
        $null = Ask $order
        Assert-Equal "a drag leaves it where it is, after $order" "$((Drag-Field).beyond)" $at
    }
    Assert-Equal 'and is not heard' (Ask 'take()') ''
    $null = Ask 'field.set({ disabled: false })'
    Start-Sleep -Milliseconds 700
    $seen = Drag-Field
    Assert-Board 'once it is enabled a drag scrolls it' (-not $seen.disabled -and $seen.beyond[1] -lt $field.beyond[1] - 30) "$($seen.beyond), from $at"
    Assert-Equal 'which it hears' (Ask 'take()') 'field:press field:release'

    # ---- a dial at -32768, LVGL's mark for one that was given no value
    $tab = Find-Widget { $_.kind -eq 'button' -and $_.part -and $_.text -eq 'Turn' }
    Touch "tap $(Center $tab)"
    Start-Sleep -Milliseconds 700
    $null = Ask 'take()'
    $low = Find-Widget { $_.kind -eq 'arc' -and $_.w -eq 66 }
    Assert-Equal 'a dial can be at -32768' $low.value -32768
    Touch "hold $(On-Ring $low 270) 1000"
    $steps = [int[]]@([regex]::Matches((Ask 'take()'), 'low:change=(-\d+)') | ForEach-Object { $_.Groups[1].Value })
    Assert-Board 'and a finger turns it up from there' ($steps.Count -ge 3 -and $steps[0] -lt -32740 -and "$steps" -ceq "$($steps | Sort-Object)") "$steps"
    $value = (Find-Widget { $_.kind -eq 'arc' -and $_.w -eq 66 }).value
    Assert-Board 'as far as the middle, where the finger is' ($value -ge -32721 -and $value -le -32715) $value

    # ---- what the board refuses
    Assert-Equal 'a tap off the screen is refused' (Invoke-Board "touch tap $($size[0]) 5").Answer "[touch] refused tap $($size[0]) 5: that is not on the screen"

    # ---- the firmware's corner button, which leads to the pinned app or to the launcher
    $target = Ask "sys.pinned() || '/app.js'"
    $corner = Get-BoardTree | Where-Object { $_.kind -eq 'button' -and $_.x -gt $size[0] - 40 -and $_.y -gt $size[1] - 40 } | Select-Object -Last 1
    Touch "tap $(Center $corner)"
    Assert-Equal 'the corner button leaves the app' (Wait-App $target) $target

    # ---- a shipped app, from the launcher and back
    $null = Invoke-Board 'home'
    Assert-Equal 'the launcher is there' (Wait-App '/app.js') '/app.js'
    $row = Find-Widget { $_.kind -eq 'row' -and $_.text -eq 'Vitals' }
    # The rows can be further down than the screen.
    for ($i = 0; $row -and $row.y + $row.h / 2 -gt $size[1] - 12 -and $i -lt 10; $i++) {
        Touch 'drag 100 150 100 70 200'
        Start-Sleep -Milliseconds 800
        $row = Find-Widget { $_.kind -eq 'row' -and $_.text -eq 'Vitals' }
    }
    Assert-Board 'Vitals is in its list' ([bool]$row) 'no such row'
    Touch "tap $(Center $row)"
    Assert-Equal 'a tap starts it' (Wait-App '/apps/vitals.js') '/apps/vitals.js'
    Touch 'drag 280 100 60 100 200'
    $null = Wait-Widget { $_.kind -eq 'tabview' -and $_.value -eq 1 }
    Start-Sleep -Milliseconds 700
    # Down rather than across, which would swipe the tabs.
    Touch 'drag 150 80 152 130 200'
    Assert-Board 'its dot follows the finger' ([bool](Find-Widget { $_.kind -eq 'label' -and $_.text -eq 'x 152  y 130' })) 'another label'
    $dot = Find-Widget { $_.w -eq 10 -and $_.h -eq 10 -and $_.kind -eq 'obj' }
    Assert-Board 'to where it lifts' ([Math]::Abs($dot.x + 5 - 152) -le 2 -and [Math]::Abs($dot.y + 5 - 130) -le 2) "$($dot.x) $($dot.y)"
    $tab = Find-Widget { $_.kind -eq 'button' -and $_.part -and $_.text -eq 'System' }
    Touch "tap $(Center $tab)"
    Start-Sleep -Milliseconds 700
    $slider = Find-Widget { $_.kind -eq 'slider' }
    $y = [int]($slider.y + $slider.h / 2)
    # The knob is at its value, which is the light that the script started with.
    Touch "drag $([int]($slider.x + $slider.w * 0.8)) $y $([int]($slider.x + $slider.w / 2)) $y 300"
    $value = (Find-Widget { $_.kind -eq 'slider' }).value
    Assert-Board 'its slider sets the backlight' ([int](Ask 'sys.backlight()') -eq $value -and $value -gt 40 -and $value -lt 65) $value
} catch {
    $fail++
    Write-Host "FAIL $_" -ForegroundColor Red
} finally {
    try {
        if ($BoardPort) {
            $null = Invoke-Board 'home'
            $null = Invoke-Board "rm $Script"
        }
    } catch { Write-Host "$Script is still on the card: $_" -ForegroundColor Red }
    Close-Board
}

Write-Host "`nDRIVECHECK $pass passed, $fail failed"
exit [int]($fail -gt 0)
