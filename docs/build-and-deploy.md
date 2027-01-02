# Build & deploy

Building the firmware and getting `app.js` onto the board. Toolchain setup, the FQBN, and general USB/serial troubleshooting are in [`BUILDING.md`](../BUILDING.md).

## Building the firmware

`flash.ps1` at the repo root wraps everything (`-BuildOnly`, `-Port COMx`, `-Monitor` and `-NoMonitor` as usual, plus `-Board` to pick one of `firmware/boards/*`). What it does that a bare compile does not: the two Arduino libraries live in `firmware/` rather than in the Arduino libraries folder, so both are linked explicitly:

```powershell
$fqbn = 'esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,CDCOnBoot=cdc,FlashMode=qio,USBMode=hwcdc'
arduino-cli compile --library .\firmware\quickjs-ng --library .\firmware\lvgl-js-bindings -b $fqbn .\firmware\boards\waveshare-s3-touch-147
arduino-cli upload  -b $fqbn -p COM4 .\firmware\boards\waveshare-s3-touch-147
```

Omitting either `--library` fails fast, with `js_bindings.h: No such file or directory` for the bindings or `quickjs.h` for the engine. The `app3M_fat9M_16MB` partition scheme matters doubly here: it also provides the 9.9 MB FATFS partition the runtime can load scripts from.

Both libraries compile against the **sketch-local** `lv_conf.h`, because the sketch folder is on the include path for library units. A new board sketch therefore needs its own `lv_conf.h`, or LVGL and the bindings will disagree about its configuration.

### Flashing from another script

`flash.ps1` opens the serial monitor after an upload, and the monitor keeps the port until somebody presses Ctrl+C or its input ends. A script, a scheduled task or an agent that starts `flash.ps1` has nobody to do that, so start it with `-NoMonitor`: it then ends after the upload and leaves the port free. Started as below, its exit code is 0 if all went well and 1 if anything failed.

```powershell
pwsh -NoProfile -File .\flash.ps1 -Port COM4 -NoMonitor
```

Without the switch the monitor is also left out when the input of `flash.ps1` is redirected, from a file, a pipe or nothing at all, and the last line says so. That does not cover `Start-Process` on its own, which gives `flash.ps1` a console window like the one a person types in. `-Monitor`, which opens the monitor and does nothing else, does so whatever the input is.

### Which build a board runs

The supervisor's first line at boot names the source the firmware was built from, and [`sys.info()`](binding-api.md#sys) has the same in `commit` and `built`, for a board that is already running. Put that line in a bug report:

```
[app] firmware 6c47126, built 2026-12-30T21:06:05Z, LVGL 9.5.0, QuickJS 0.17.0
```

| It says | The firmware was built |
|---|---|
| `6c47126` | from that commit, exactly |
| `6c47126-dirty` | from that commit with changes to the board's folder, to one of the two libraries or to `flash.ps1`, which has the board options, a new file included. Edited apps and docs do not count, since they are not in the firmware |
| `unknown` | with `flash.ps1` but not in a git checkout, as from a downloaded archive (then it still has the time), or by other means, as with the commands above or in CI (then it does not) |

`flash.ps1` gives this to the build in a header, `build_stamp.h` in `firmware/lvgl-js-bindings/src/`, which it writes before it compiles and removes afterwards. So a later build by other means says `unknown` rather than the commit of an earlier one. Only [`build_info.cpp`](../firmware/lvgl-js-bindings/src/build_info.cpp) includes it, and that one small file is all that a new commit or a new time has `arduino-cli` compile again; a `-D` on the command line would have it compile LVGL and the engine too. Two builds of one commit in the same folder differ in the time, and in the checksums that cover it, and in nothing else. If `flash.ps1` is killed while it compiles, the header stays behind: git ignores it and the next run replaces it, but a build by hand before that would take it along, and so would one by hand while `flash.ps1` compiles in the same folder. The [host build](host-test.md) never looks at the header and can run at any time.

A second `flash.ps1` in the same folder stops with a message while the first one compiles or uploads, for another board too, so build in two git worktrees to build two things at once. What stops it is `firmware/flash.lock`, which the first one keeps open until the compiler is done, or the upload if there is one: `arduino-cli upload` takes the firmware from a folder that every build of the same sketch writes to. The monitor that opens afterwards holds nobody off. Ctrl+C ends `arduino-cli` along with `flash.ps1`, but killing `flash.ps1` alone (`Stop-Process`, for example) leaves `arduino-cli` running. The next run then stops with the same message until that `arduino-cli` is done or you end it. If the lock file cannot be opened for any other reason, `flash.ps1` stops with that error instead.

The commit covers what is in the repository. The ESP32 core, LVGL and the display library are installed on the PC, and a different version of one, or a change made to it there, does not make a build `-dirty`. The boot line has LVGL's version; the versions to install are in [`BUILDING.md`](../BUILDING.md#one-time-setup).

[`tools/test-flash.ps1`](../tools/test-flash.ps1) tests this, and when the monitor opens, without a board or a compiler, in small git repositories of its own. CI runs it in PowerShell 7, so after a change to `flash.ps1` run it in Windows PowerShell as well: `powershell.exe -ExecutionPolicy Bypass -File tools\test-flash.ps1`.

## Deploying app.js

Flashing is a one-time step; after that the UI is data, not firmware. The board boots `/app.js` — the launcher — which lists `/apps/*.js` and runs whichever you tap. An app that is missing or throws falls back to the launcher, and a missing launcher falls back to a screen built into the firmware, so the panel is never dead. Paths prefer the SD card and fall back to the flash partition, so the same layout works with or without a card fitted.

To ship one app rather than a menu, pin it: long-press its row in the launcher (or send `pin /apps/clock.js`). The board then boots straight into that script with nothing drawn over it. A long-press of **BOOT** still opens the launcher, which is where you release the pin.

Pinning changes what boots and what the firmware draws over it; it does not stop other apps running. The launcher still lists everything in `/apps` and still launches it, so a pinned board is an appliance by default rather than by restriction. In the launcher, a tap runs an app without touching the pin, and a long-press moves the pin to that app, replacing whatever was pinned before with no confirmation. Full rules, including the back arrow you get after tapping an app on a pinned board: [Pinning one app](binding-api.md#pinning-one-app).

One thing a pinned board still draws in that corner: if the pinned app asks about the network and none is set up, a Wi-Fi button appears and opens `/apps/wifi.js`, with a back arrow to return. Pin an app that needs the network on a board you have not joined to one, and you can still fix that from the touchscreen.

Two ways to ship a script:

- **SD card:** copy [`app/app.js`](../app/app.js) to the root of a FAT-formatted microSD, insert it, long-press **BOOT** (≥ 700 ms). The card always wins over the flash partition. It is mounted once in `setup()` and handed to the supervisor, so swapping cards needs a reset rather than just a reload: a reload re-reads the file, not the filesystem.
- **Over serial:** send the line `app-begin`, then the script's lines, then `app-end`. The board writes the script and reloads immediately — no card handling, works from any terminal or script talking to the COM port at 115200.

[`push.ps1`](../push.ps1) drives the serial route, which is worth using rather than pasting by hand:

```powershell
# from the repo root
.\push.ps1 app\apps\weather.js         # -> /apps/weather.js, then reloads it
.\push.ps1 app\app.js                  # -> /app.js
.\push.ps1 app\selftest.js -Dest /app.js -Until 'SELFTEST \d+ passed'
```

An app written in JSX has to be built first, since the board parses plain JavaScript. The output is committed, so this only matters when you have edited the source:

```powershell
node tools/build-app.mjs tasks         # app\src\tasks.jsx -> app\apps\tasks.js
.\push.ps1 app\apps\tasks.js
```

The destination mirrors the repo layout under `app\`, because that layout *is* the card layout. An [example](../examples/README.md) lives outside `app\`, and its built script defaults to `/apps/<name>.js`, so the launcher lists it.

It exists because both ways this route goes wrong leave a file that still parses, so the board reloads without complaint and the damage only shows on the panel: the encoding trap under [Serial commands & the REPL](#serial-commands--the-repl) below, and pacing — the host reads serial one character at a time from `loop()`, so a file pushed as fast as the port accepts it overflows the receive buffer and loses bursts out of the middle. `push.ps1` forces UTF-8, paces the lines, sends a long line in 192-byte pieces with the same gap between them (so it also works on firmware whose receive buffer is the 256-byte default), refuses a file with a line over 4 KB before sending anything, and then reads the file back off the board and compares a position-sensitive checksum against the local copy, so a mangled push fails loudly. Raise `-LineDelayMs` if a mismatch ever repeats.

The board runs the pushed file on the one task that also reads serial, so it answers nothing until the file has been evaluated. `push.ps1` therefore waits for the board's own lines rather than for a fixed time, printing everything the board says meanwhile: that it took `app-begin`, that it wrote the file, and `[js] <path>: eval ok in N ms` or the error. Only then does it ask for the checksum, and it ends with `verified: N chars, checksum X`. A pin makes no difference: a pushed file runs whatever is pinned.

A push that was stopped, with Ctrl+C or because the board was busy for too long, can leave the board discarding what it is sent until it has heard nothing for 2 seconds. If the `app-begin` of the next push is discarded that way, `push.ps1` sends it again once the board takes input, within the time that `-TimeoutSec` allows.

A push that was killed, or whose cable was pulled while the board has other power, says nothing to the board. The board then goes on taking what it is sent as lines of the file. The next push gets past that at once, because `app-begin` starts over inside an upload too, and `push.ps1` sends a line break before it in case the last line was cut short. With no next push, the board ends the upload when it has heard nothing for 30 seconds, says `[app] no app-end, accepting input again`, and takes commands. The running script is not disturbed by any of this, and the file on the card stays as it was: an upload is held in memory and nothing is written before `app-end`. What an interruption after that leaves is under [When an upload is cut off](#when-an-upload-is-cut-off). `push.ps1` stops sending as soon as the board says that the upload is over, prints what the board said, and ends with exit code 5: when the board gave up on it (out of memory, or over the 256 KB cap), and when it is the push that paused for those 30 seconds (a click in a console window holds the script up until a key is pressed). The rest of the file would otherwise run in the REPL.

`push.ps1` also refuses, before it opens the port, a file with a character that the board reads differently from Node. `node --check` accepts each of them, and the checksum matches, since the copy is what was sent. The message has the path, the line and the column of the first one:

| Character | What the board makes of it |
|---|---|
| A CR with no LF after it | The upload drops every CR, so the next line joins this one. After a `//` comment it becomes part of the comment |
| U+2028, U+2029 | QuickJS takes one that ends a `//` comment as part of the comment, so no semicolon goes in there: `return // c`, a U+2028 and then `7` returns 7, where Node returns `undefined` |
| NUL | Mostly what Node makes of it, in a string, a template, a regular expression or a comment. But QuickJS looks past some comments for the next word, and that look ends at a NUL: `async /* NUL */ function f() {}` is a syntax error. And firmware built before the board passed on the length of a script ends it at the first NUL. In a string that is a syntax error, and in a comment the rest of the file is left out with no error at all |

In a string, write the escape instead (`\u2028`). Other control characters reach the script as they are. Nothing looks at a file that is copied onto the card by hand. A line that is exactly `app-end` or `app-begin`, or starts with `app-begin` and a space, is refused as well, because the board takes it as a command even inside a comment or a template literal. Indenting it is enough. A `-Dest` with a control character in it is refused before the port is opened as well.

| Option | What it does |
|---|---|
| `-Until '<regex>'` | Keep listening until a line the script prints matches, for a script that goes on after it has been evaluated. Lines count from the moment the script starts, and case matters. The checksum comes after that line, because working it out holds the board up for as much as 0.7 s for a file the size of the selftests, and that would hold up the script's timers too |
| `-TimeoutSec N` | How long the board gets to take `app-begin`, and then for everything after `app-end`, `-Until` included. 300 if not given |
| `-NoVerify` | Leave the checksum out |
| `-LineDelayMs N` | The gap after each line and between the pieces of a long one, 0 to 1000. 25 if not given. It has to stay below the 2 seconds of silence after which the board takes input again once it has given up on an upload, or what is left of the file could run in the REPL |

The exit code says what happened, and so does the last thing printed. It is `$LASTEXITCODE` after `.\push.ps1` in a session, and the exit code of the process with `pwsh -File`; `pwsh -Command` makes 1 of every code but 0.

| Code | Meaning |
|---|---|
| 0 | It was evaluated, the `-Until` line came, and the copy is verified (`-Until` and the copy only as far as asked for) |
| 1 | Nothing was sent because an argument is wrong, the file has something in it that the board would misread, or the port did not open, or the port failed on the way, which includes a write that it did not take in 5 seconds |
| 2 | The board's copy is not the file that was pushed, or it could not be read back |
| 3 | The script threw while it was evaluated, and the message repeats the error. The file is on the board |
| 4 | The file was written and did not run: its path is over 127 characters, it could not be loaded, the engine did not start, or another script was launched in its place |
| 5 | The file was not written |
| 6 | The board did not answer in time. If it had written the file, that may still be fine |
| 7 | The script was evaluated and the `-Until` line did not come in time. The checksum was not asked for. The message repeats the last `[js] ERROR` line since the script was started, if there was one, since a callback that throws or [a promise that is rejected](binding-api.md#an-error-that-nothing-catches) ends neither the script nor the wait |
| 8 | The board restarted |
| 9 | The script was evaluated, and then [did not return](binding-api.md#a-call-has-5-seconds) and was ended before the `-Until` line came. The message repeats what the board said. This is only about the script that was pushed, not about another one that it started. Without `-Until` nothing is waited for, so that goes unnoticed |

After 3, 4 and 9 the copy is still verified, because a file damaged on the way is one reason a script does not parse; if it is damaged the code is 2. An exit code of 0 with `-Until` says that the line came and not what is in it, so read the count of a selftest. PowerShell itself turns down an option with no value after it (`-Port` at the end of the line) or an abbreviation that fits two options (`-P`). `push.ps1` never starts then, so in a session `$LASTEXITCODE` keeps the value it had.

A change to `push.ps1` has a test that needs no board, [`tools/test-push.ps1`](../tools/test-push.ps1). It runs the whole script against a fake one that prints the firmware's lines, read out of its source, so it also fails when one of them changes into something `push.ps1` does not recognise. It needs Node. CI runs it in PowerShell 7 on Linux, so what is left to do by hand is Windows PowerShell: `powershell.exe -ExecutionPolicy Bypass -File tools\test-push.ps1`.

Note that the stored copy always ends with exactly one more newline than the file on disk: the protocol writes `line + "\n"` for every line, including the last. That is expected and is what the checksum accounts for.

### When an upload is cut off

The board does not write an upload over the old file. It writes the text beside it, as `/app.js.upload-new` for `/app.js`. Once that is whole it becomes `/app.js.upload-over`, the old file is removed, and the new one gets its name. The filesystem renames nothing over a file that is there, so for a moment neither has that name. That moment is what the second temporary name is for: a file that has it is whole, so it can take the place of an old one that is gone. A file that is new goes from `.upload-new` to its name directly. The launcher lists neither, since they do not end in `.js`. Before it starts the first script, the board looks for both, on the card and in flash, in the folder of the launcher, in `/apps` and in the folder of the pinned app:

| The power goes | What is there then | What the next start does |
|---|---|---|
| before `app-end`, or before anything is written | the old file | nothing |
| while the text is written | the old file, and a part of the new one or all of it as `.upload-new` | removes `.upload-new`, and runs the old file |
| after that, before the old file is removed | the old file, and the whole new one as `.upload-over` | removes `.upload-over`, and runs the old file |
| after the old file was removed, before the new one has its name | the whole new file as `.upload-over`, and nothing under the name itself | gives it its name, and runs it |
| after that | the new file | nothing |
| at any time before a file that is new has its name | a part of it or all of it as `.upload-new` | removes that |

It says what it does: `[app] an upload to /app.js was cut off, putting the new file in place`, or `removing what came of it`, with ` FAILED` behind it if that did not work. In flash the path is `flash:/app.js`. In any other folder nothing is looked for. There a file can be left under its temporary name, for `rm` to remove or `fs.rename()` to put in place.

**The two endings are the firmware's**, in every folder. The board goes by the name alone when it starts, so in the folders where it looks it would remove a file of an app's own just the same, and a file or a folder of that name anywhere can be in the way of an upload. `fs.write()`, `fs.append()`, `fs.rename()` and `fs.mkdir()` [refuse to put one there](binding-api.md#what-each-call-gives-back), in upper case as well, which is the same name on the card. (One in upper case that a PC put on the card is left alone at the start.) An upload to such a name, or into a folder of such a name that is not there yet, fails too, with `[fs] names ending in .upload-new and .upload-over are the firmware's`.

**A folder that has such a name already**, made on a PC or by firmware built before it was refused, is left alone. The start of the board passes over it, and an upload that would need the name changes nothing and fails with the path that is in the way: `[fs] /apps/x.js.upload-over is a folder, and in the way of the upload`, or `[fs] flash:/apps/x.js.upload-over is …` for one in flash. That goes for an empty folder and for a file that is new as well. Rename the folder on a PC if it is on the card, or remove it with `rm` and the path as it is printed, which takes an empty one, and send the file again.

**A file that is there and cannot be opened** is not replaced, because nobody can say what is in it. The upload changes nothing and names it: `[fs] /apps/x.js cannot be opened, and is in the way of the upload`. That is said of the `.upload-over` beside an old file too, and when the card gives an error instead of saying whether there is a file. If the error comes earlier, while the folders are looked through, it says `[fs] the filesystem gives an error for that path`. If you can do without it, remove it with `rm` and send the script again. If the start of the board finds a whole `.upload-over` for such a file, it says that putting the new one in place ` FAILED`, and both stay until a start can open the old one or finds it gone.

An error is handled in the same way. If the text cannot be written, because the card is full for example, the part that was is removed at once, or when the board starts if that fails too, the board says `write to /app.js FAILED`, and the old file is as it was. If the old file cannot be removed, it stays. Only if the last step fails, the rename, is there no file under the name until the next start. So a filesystem needs room for the old file and the new one at the same time. An upload to the path of a folder fails, and says that the folder is in the way.

What this cannot help with is a power cut in the middle of one of these steps. FAT has no journal, and a rename writes the new name before it takes away the old one, so for an instant both lead to the same data.

## Checking the binding layer

[`app/selftest.js`](../app/selftest.js) is a script you deploy exactly like `app.js`, and `-Until` waits for its result:

```powershell
.\push.ps1 app\selftest.js -Dest /app.js -Until 'SELFTEST \d+ passed'
```

It takes about 32 seconds on the board, after a little over a minute to send it. It exercises the binding surface and prints a `PASS`/`FAIL` line per check, or `SKIP` and why for one that the board's state rules out, ending with a count:

```
SELFTEST 256 passed, 0 failed, 1 skipped
```

Anything other than `0 failed` means the bindings regressed. Two checks need Wi-Fi to be connected, one of them with a time server in reach, and one needs it not to be, so at least one is always skipped; run it connected after a change to `fetch()`. It covers widget construction, props, values, chaining, misuse rejection, `sys.*`, `fs.*`, timers, promise resolution, and the `.delete()`/`.index()` pair the component runtime is built on, plus regression checks for two use-after-free bugs that were found on hardware (a timer callback stopping its own timer, and a widget handle used after its container was cleaned). The last checks are what one app leaves the next, and what its [exit handlers](binding-api.md#when-the-app-is-left) did, so the script finishes by launching a second one it writes to `/selftest-next.js`, which makes those checks and has already deleted its own file. That one then hangs on purpose, for [the firmware to end it](binding-api.md#a-call-has-5-seconds) and go back to `/app.js`, which is the selftest again. This time it finds what the second one noted, checks how long that took and prints the `SELFTEST` line. So a red bar at the top of the screen near the end belongs to the test, and so do the `[js] ERROR` lines: it rejects promises, throws and hangs on purpose. Deployed under another path the script skips that part. Touch-driven behaviour is not covered, since no script can make a tap. [The driven check](#checking-what-a-finger-does) does that from the PC. Of what a network answers only the time is covered. Run it after any change to the binding library, then re-deploy `app.js`.

It is also the only functional test of the binding layer, and it cannot run in CI: it executes on the board and reports over serial. CI syntax-checks every script and verifies they only call bindings the C layer registers, on a widget of a kind that has them, with props that widget uses, text its fonts can draw and paths the board takes ([`tools/check-js-api.mjs`](../tools/check-js-api.mjs)), which catches a typo, a removed binding, a method or prop on the wrong widget, a character that would show as a box, or one that ends a path, but not a behavioural regression. It also warns about [two ways to write a box](binding-api.md#a-box-and-a-card) that does not do what it looks like, and about [a handler that is never called](binding-api.md#events). Now that the supervisor lives in the library rather than in each sketch, a bug there reaches every board, which makes running this by hand after binding-layer changes the actual gate.

## Checking what a finger does

[`tools/drive-check.ps1`](../tools/drive-check.ps1) touches the screen of a board by itself, and looks at what comes of it:

```powershell
.\tools\drive-check.ps1
```

It pushes [`app/drive-check.js`](../app/drive-check.js), a screen of widgets that note what they hear, and then moves a finger over them with the [`touch` and `tree` commands](#a-finger-from-the-pc). LVGL raises the events as it does for a person's finger, so this covers what neither selftest can: a click, a long press, a slider dragged to a value, a switch, a checkbox, a dropdown opened, chosen from and dismissed, by a finger and by the script, a button that deletes itself under the finger, a script that starts while a finger is down, a tabview swiped and tapped, a list scrolled, one whose rows have columns tapped and scrolled by a column, a roller, a dial, one that is at -32768, a finger that goes past the end of a dial and of a dropdown's list, a text field that is dragged while it is disabled and after, and the firmware's corner button. After that it scrolls the launcher, taps Vitals, and drags the dot and the backlight slider there. It takes about 30 seconds and ends with a count:

```
DRIVECHECK 86 passed, 0 failed
```

Run it after a change to the event code, to anything under [the press rules](runtime-architecture.md#a-press-that-a-script-ends), or to the commands themselves. It needs `/apps/vitals.js` on the card. It takes its own script off the card again, moves no pin, and leaves the board in the launcher. It says nothing about the touch panel: the points come from the PC, so the chip, its wiring and the mapping of its axes are as untested as before, and so is what a picture looks like.

## Checking the component runtime

[`app/ui-selftest.js`](../app/ui-selftest.js) does the same job for the JSX layer, and is deployed the same way:

```powershell
node tools/build-app.mjs ui-selftest
.\push.ps1 app\ui-selftest.js -Dest /app.js -Until 'UISELFTEST \d+ passed'
```

It takes about a minute on the board. Most of that comes after the `eval ok` line, in two checks that run the stack out at every position and print nothing until they are done, a few positions at a time, since [a call has 5 seconds](binding-api.md#a-call-has-5-seconds). Like the binding selftest it ends in a second script, `/ui-selftest-next.js`, which sees whether leaving the first ran its effect cleanups:

```
UISELFTEST 77 passed, 0 failed
```

Unlike the binding selftest, most of this ground *is* covered without hardware — [`tools/test-ui.mjs`](../tools/test-ui.mjs) runs the reconciler against a fake `lv` in CI, and covers more cases than this does, since a mock can count widget creations and inspect the props of each `.set()`. What only the board can show is that the bookkeeping matches LVGL: that `lv_obj_move_to_index` really reorders, that a deleted widget really invalidates its handle, and that a render deferred into a promise microtask really lands within a frame. Run it after changing [`app/lib/ui.js`](../app/lib/ui.js), then put the launcher back with `.\push.ps1 app\app.js`.

[`app/depth-probe.js`](../app/depth-probe.js), built from `app/src/depth-probe.jsx`, measures how deep a component tree can nest on the board it runs on. Run it after changing the runtime's recursion, the task's stack, the engine or a compiler flag:

```powershell
.\push.ps1 app\depth-probe.js -Dest /app.js -Until 'DEPTHPROBE \d+ passed'
```

It takes about a minute and a half, prints a line for each kind of tree, and ends with the shallowest of them beside the depth that [ui-runtime.md](ui-runtime.md#how-deep-a-tree-can-nest) promises:

```
DEPTHPROBE 24 passed, 0 failed, shallowest 32, promised 30
```

## Checking the engine

[`app/engine-probe.js`](../app/engine-probe.js) tests QuickJS-ng itself rather than the bindings, and is deployed the same way:

```powershell
.\push.ps1 app\engine-probe.js -Dest /app.js -Until 'ENGINEPROBE \d+ passed'
```

It takes about 3 seconds on the board:

```
ENGINEPROBE 49 passed, 0 failed, 0 skipped
```

It covers the engine code a re-vendor or a compiler-flag change can break on this toolchain: the sites upstream retyped for Xtensa, string iteration (the miscompile in [engine-notes.md](engine-notes.md), Trap 5), regex, Unicode tables, number formatting, promises, and the recursion limit. A check whose feature the engine lacks reports `SKIP` rather than passing. Run it after re-vendoring QuickJS or changing a board's `build_opt.h`, and after changing flags rebuild with `arduino-cli compile --clean` first, since cached library objects can hide the change. Then put the launcher back with `.\push.ps1 app\app.js`.

## Serial commands & the REPL

While the firmware runs, the serial port accepts one line at a time:

| Input | Effect |
|---|---|
| `home` | open the launcher (same as the on-screen home button, or a BOOT long-press) |
| `reload` | restart the current app from storage |
| `pin [path]` | boot straight into this app from now on and stop drawing over it. With no path it pins whatever is running. Replaces any existing pin, and refuses to pin the launcher, a path that does not begin with `/` or `flash:/`, or one with a control character in it |
| `unpin` | back to booting the launcher |
| `ls [dir]` | list a directory, default `/` |
| `rm <path>` | delete a file |
| `tree [n]` | print [every widget on the screen](#what-is-on-the-screen), from the n-th on |
| `touch <gesture>` | [touch the screen](#a-finger-from-the-pc) as a finger does: `tap`, `hold`, `drag`, or `down`, `move` and `up` |
| `app-begin [path]` … `app-end` | receive a script and write it, then run it. With no path it replaces whatever is running, which is the usual edit loop; give a path to add a new app, e.g. `app-begin /apps/clock.js`. The whole transfer is capped at 256 KB, and is held in PSRAM until `app-end`. Going over that, running out of memory, a line over the 4 KB cap, or input arriving faster than it is read aborts the upload rather than writing a truncated script, and the board then ignores input until the sender pauses for 50 ms after `app-end`, or for 2 seconds without one, so the rest of the file does not run in the REPL. Anything sent straight after that `app-end` with no pause is ignored too. An upload that hears nothing for 30 seconds ends by itself and writes nothing, so what is sent after that is a command again. `app-begin` inside an upload starts over, with the path it gives |
| anything else | evaluated as JavaScript in the running app; result or exception prints back. The result of a call to an `async` function is `[repl] [object Promise]`, and if that is rejected, [the line about it](binding-api.md#an-error-that-nothing-catches) comes behind |

Paths are on the SD card, or on the flash partition with a `flash:` prefix. `ls`, `rm` and `app-begin` refuse [one that the filesystem would take for another](binding-api.md#which-names-a-path-can-have), with a control character in it or too long, and say so: `rm` would delete a file that nobody named. An upload can have a path of 1012 bytes, 12 fewer than `fs` takes, for the longer name that it has until it is whole. That is said at `app-end`, like everything else that keeps an upload from being written. `push.ps1` looks at the length and for a control character before it opens the port.

None of them takes [a file for another](binding-api.md#two-names-that-the-filesystem-takes-for-one), and nor does what starts an app: the boot, a pin, `sys.launch()` and the corner button. With `/apps/cafe.js` on the card, `rm /apps/café.js` is ` FAILED`, a pin to it is `not found` at boot, and an upload to it fails with `[fs] another file or folder there has the same short name, and the filesystem cannot hold both`. A slash at the end of a path is right for a folder only: `ls /apps/` lists it, `rm` of an empty folder takes one, and an upload says `[fs] path ends in a slash, and only that of a folder can`. Each of these changes nothing.

A line can be up to 4 KB (4096 bytes, newline excluded) and can arrive in a single write. A longer one is refused with a message and never evaluated or stored. The receive buffer holds one such line plus 256 bytes; if a burst fills it, the board says so and discards input until the sender has paused for 50 ms (an upload is aborted instead, as above), because the bytes the USB driver dropped may have included a newline. Leave a gap between long lines, as `push.ps1` does, and that never comes up. Firmware built before this buffer was enlarged silently corrupts any line of 256 bytes or more.

**Send UTF-8.** The upload is a plain byte stream, so a terminal that transmits ASCII silently replaces every non-ASCII character with `?` — a `°` in a script becomes `?` on screen, and nothing reports an error. In PowerShell that means setting the encoding explicitly, since `SerialPort` defaults to ASCII:

```powershell
$port.Encoding = [System.Text.Encoding]::UTF8
Get-Content script.js -Encoding UTF8 | ForEach-Object { $port.WriteLine($_) }
```

Copying the file onto the SD card sidesteps this entirely, and so does [`push.ps1`](../push.ps1), which sets the encoding and then verifies the transfer. Arriving intact is only half of it: the compiled fonts have `°` but almost nothing else outside ASCII, so `é` or `✓` is drawn as an empty box however it was sent ([which characters a label can show](binding-api.md#symbols)).

Worth knowing that this section existing was not enough: the trap was documented here and still cost an afternoon, because the natural way to script the upload (.NET `SerialPort`) defaults to ASCII and reports nothing. That is the argument for using the script rather than rolling the loop again.

The REPL shares the app's global scope, so `sys.heap()`, poking widgets held in top-level `const`s, or arming a quick `lv.timer` all work live. A line that does not return is stopped after [5 seconds](binding-api.md#a-call-has-5-seconds), and the app goes on.

### What is on the screen

`tree` prints the widgets of the active screen, and then those of LVGL's top layer, where the firmware draws its corner button and its messages. Each one is a JSON object on a line of its own, parents before their children, between a first and a last line:

```
[tree] begin 0 of 8 in /apps/counter.js
{"depth":0,"kind":"screen","x":0,"y":0,"w":320,"h":172,"clickable":true,"scrollable":true}
{"depth":1,"kind":"button","x":96,"y":44,"w":128,"h":44,"clickable":true,"text":"Count: 3"}
{"depth":2,"kind":"label","part":true,"x":130,"y":58,"w":60,"h":16,"scrollable":true,"text":"Count: 3"}
{"depth":1,"kind":"slider","x":60,"y":120,"w":200,"h":12,"clickable":true,"value":40}
{"depth":0,"kind":"top","x":0,"y":0,"w":320,"h":172,"scrollable":true}
{"depth":1,"kind":"button","part":true,"x":283,"y":135,"w":34,"h":34,"clickable":true,"text":"\uf053"}
{"depth":2,"kind":"label","part":true,"x":296,"y":144,"w":9,"h":16,"scrollable":true,"text":"\uf053"}
{"depth":1,"kind":"label","part":true,"x":0,"y":0,"w":320,"h":28,"hidden":true,"scrollable":true,"text":"Text"}
[tree] end 8 of 8
```

A line has `depth`, `kind`, `x`, `y`, `w` and `h`, and of the others only those that say something:

| Key | What it is |
|---|---|
| `depth` | 0 for the screen and for the top layer, 1 for what is on them, and so on |
| `kind` | the name of the maker in [`lv`](binding-api.md#lv--widgets), such as `button`. Also `screen`, `top`, `row` for a row of a list and `tab` for a page of a tabview. For something LVGL builds inside a widget it is LVGL's own name, such as `dropdown-list` or `roller_label` |
| `part` | `true` for a widget that no script has made or been given: the label in a button, the bar of a tabview, and everything the firmware draws |
| `x`, `y`, `w`, `h` | the whole widget, in pixels of the screen, border included. (`.bounds()` is the area inside the border and the padding.) What is scrolled away is outside the screen |
| `hidden`, `clickable`, `disabled`, `pressed`, `scrollable` | `true`, or not there. They are the widget's own: one inside a hidden widget is not `hidden` itself. LVGL has labels as `scrollable`, though a finger goes through one that is not `clickable`, and a `disabled` widget too, though [no drag scrolls it](binding-api.md#disabled) |
| `beyond` | how many pixels of content are out of sight on the left, at the top, on the right and at the bottom, if there are any. The second is how far a list is scrolled down |
| `text` | of a label, a checkbox or a textarea, the selected option of a dropdown or a roller, and the caption of a button, a row or a tab's button, which is the first label in it. So for [a row with columns](binding-api.md#a-row-with-columns) it is the first column, and the labels that follow the row have each their own. A row with no label has no `text`. A label shows its text as it is on the screen, dots included |
| `cut` | `true` if the text has more than 200 characters, of which the first 200 are here |
| `password` | how many characters a textarea with `password` holds. The text is never printed |
| `value` | a number for a slider, a bar, an arc, a roller, a dropdown and a tabview, `true` or `false` for a switch, a checkbox and an LED |
| `open` | whether a dropdown's list is open |

All of it is ASCII, with everything else as `\u` escapes, so the encoding of the port does not matter. At most 500 widgets come at a time. If the last line says `end 500 of 1005`, then `tree 500` goes on from there. The tree can have changed in between. There has to be a line for each widget between the first number and the last: the board's USB driver drops one now and then, if what reads the port is slow, so a program should count them and ask again. `drive.ps1` does, and starts over when the number of widgets has changed between two parts. A change that leaves the number as it was cannot be seen.

`tree` runs no script and changes nothing, so it works at any time, on the built-in screen as well. All it does early is a layout that is due, which would otherwise come with the next frame. Scripts have no such call: a script has the handles of its own widgets, and `.value()` and `.bounds()` on them.

### A finger from the PC

| Command | What the finger does |
|---|---|
| `touch tap X Y` | comes down and lifts |
| `touch hold X Y MS` | stays for that long before it lifts. A long press takes 400 ms |
| `touch drag X1 Y1 X2 Y2 MS` | moves from the one place to the other in that time, and lifts there |
| `touch down X Y` | comes down, and stays down |
| `touch move X Y` | is somewhere else at once |
| `touch up` | lifts where it is |

Places are pixels of the screen, as in the tree, and MS goes from 0 to 10000. The board answers every command with one line, which quotes the first 39 characters of it:

| Answer | Meaning |
|---|---|
| `[touch] done tap 160 80` | LVGL has seen all of it, and what the handlers did is done: a render of the component runtime, or the start of another app. Animations, such as a list that rolls to a stop, go on |
| `[touch] refused tap 400 80: that is not on the screen` | nothing was touched. The others are: a command that is none, a time out of range, another gesture that is not done yet, a finger that has to go up first or is not down, and a finger on the panel |
| `[touch] stopped hold 160 80 3000: a finger is on the panel` | it was under way, and ended before its time: for that reason, because the script was replaced, or because a finger that was put down heard of nothing for 10 seconds |

**To a script this is a person.** The firmware gives LVGL a second input device, and LVGL does the rest, so every rule about events holds, `"change"` and the [5 seconds](binding-api.md#a-call-has-5-seconds) a handler has included. That gives whoever has the port no power that they did not have, since they can replace the script as well. A pinned board takes these commands for the same reason, as it takes an upload.

**A real finger goes first.** Nothing starts while one is on the panel, and one that comes down stops the gesture under way. The widget under that hears [its `"release"`](binding-api.md#one-release-for-each-press) and no `"click"`.

**During an upload these are lines of the file**, like every command but `app-begin` and `app-end`, and get no answer. A gesture that was sent before the upload began goes on.

[`drive.ps1`](../drive.ps1) sends commands and prints what the board says. It waits for each answer before it sends the next, and stops at a gesture that is not carried out:

```powershell
.\drive.ps1 tree
.\drive.ps1 'touch drag 250 90 60 90 200' tree
```

| Exit code | Meaning |
|---|---|
| 0 | all of it was carried out |
| 1 | an argument is wrong or the port failed |
| 3 | the board refused or stopped a gesture, or a line of JavaScript threw. What came after it was not sent |
| 6 | the board did not answer in time, which is 10 seconds, or what `-TimeoutSec` says, on top of the length of the gesture, or its answer was lost on the way. Only `tree` is ever sent again. A gesture or a line of JavaScript goes out once, so after this code it may have been carried out: look at the tree before you repeat it |
| 8 | the board restarted |

It takes any other line the REPL takes, too. To decide on what is there, dot-source [`tools/board.ps1`](../tools/board.ps1), which gives the tree as objects, and keep the port open for all of it:

```powershell
. .\tools\board.ps1
Open-Board
try {
    $save = Get-BoardTree | Where-Object { $_.kind -eq 'button' -and $_.text -eq 'Save' }
    (Invoke-Board "touch tap $($save.x + 5) $($save.y + 5)").Answer
} finally { Close-Board }
```

[`tools/test-drive.ps1`](../tools/test-drive.ps1) tests both against a fake board. CI runs it in PowerShell 7 on Linux, so run it in Windows PowerShell after a change: `powershell.exe -ExecutionPolicy Bypass -File tools\test-drive.ps1`.

### Opening the port can restart the board

**The board may restart the moment a program opens its serial port.** What was running is gone with everything it had in memory, and the board comes up in the pinned app or the launcher, not in the script that was pushed last. A command sent afterwards then talks to another app than the one that is meant, with nothing to say so.

So ask for the uptime first: `sys.uptime()` answers with the milliseconds since the start. A number of a few thousand means that the board has just restarted, and `reload` or another push is needed before anything else is worth asking. A program that reads the port from the start also sees the boot log, which begins with `rst:0x15 (USB_UART_CHIP_RESET)`.

The USB port carries two lines besides the data, DTR and RTS, and the chip takes **RTS on with DTR off** as a request to restart, which is how an upload restarts it. A program that only wants to read asks for no such thing, but it can pass through that state on the way. Windows remembers how the last program left the lines:

| What opened the port before | Opening it with `push.ps1`, or with .NET's `SerialPort` in general |
|---|---|
| `flash.ps1`'s monitor or `arduino-cli monitor`, which turn both lines on | restarts the board |
| `push.ps1`, or anything else that leaves RTS off | does not |
| an upload | does not |

- **Open a monitor with RTS off** and neither it nor what comes after it restarts the board: `arduino-cli monitor -p COM4 --config baudrate=115200,rts=off`. In another terminal program, turn off RTS or hardware flow control.
- **Keep DTR on.** It does no harm by itself.
- **A push needs no care.** `push.ps1` leaves RTS off and starts the script it sends in any case. What a restart takes with it is what the script before had in memory, and its [exit handlers](binding-api.md#when-the-app-is-left) do not run.

This was measured on Windows. Another system may set the lines in another order, so look at the uptime there too. Rarely the same two lines leave the board in its bootloader, where it answers nothing at all: [Trap 4](engine-notes.md#trap-4-dtrrts-can-trap-the-board-in-the-rom-bootloader) says how to get it out.

## Expected boot log

```
[boot] waveshare-s3-touch-147 starting
[boot] display 320x172
[touch] AXS5106L ok, id = 51 06 01
[app] firmware 6c47126, built 2026-12-30T21:06:05Z, LVGL 9.5.0, QuickJS 0.17.0
[app] storage: sd ok, flash ok
[app] running /app.js
[js] vm ready: 168332 bytes to start, 8069156 free for scripts, 38100 of stack
launcher: 3 app(s) found
[js] /app.js: eval ok in 74 ms
[app] ready — serial is a JS REPL; 'reload' restarts the app, 'home' opens the launcher
```

The `[boot]` lines come from the sketch and the `[app]`/`[js]` lines from the library, which is the seam visible in the log: everything after storage is mounted is board-independent. On a pinned board the launcher line is replaced by `[app] <path> is pinned — skipping the launcher`.

A script that throws at boot is reported over serial (message + stack) and replaced by the launcher, or by the fallback screen if it is the launcher; the firmware does not go down with the script. One that hangs, at boot or later, is [ended after 5 seconds](binding-api.md#a-call-has-5-seconds) with `[js] ERROR: the script did not return for 5000 ms and was ended`, and replaced the same way. A push of a script that hangs while it is evaluated therefore ends with exit code 3, and the next push works as usual. One that hangs later has been reported as a success by then, unless [`-Until`](#deploying-appjs) is still waiting for a line, which ends with code 9. So look at the panel or keep a monitor open. A callback that throws later, or [a promise that is rejected and that nothing handles](binding-api.md#an-error-that-nothing-catches), is reported in the same form and replaces nothing.

If a script does take the board down, through a bug in the firmware, the board restarts and says whose it was after its `[app] firmware` line: `[app] the board crashed (panic) while /apps/x.js ran, opening the launcher`. It [leaves that script out for that one boot](runtime-architecture.md#a-script-that-crashes-the-board) if it is the launcher or the pinned app. `LVGL failed` in place of `the board crashed (panic)` is LVGL without a way on, most often for want of memory, and `(task watchdog)` is a native function that [did not come back for 30 seconds](runtime-architecture.md#a-native-function-that-hangs). A push that meets such a restart ends with exit code 8 as for any other, and the next one works as usual.

Engine-level traps (heap poisoning vs `usable_size`, the promise job pump, the DTR/RTS bootloader trap) live in [`engine-notes.md`](engine-notes.md).
