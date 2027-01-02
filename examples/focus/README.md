# Focus

An offline work/break interval timer for the desk. Three peer screens share one running countdown, so a block keeps counting whichever of them is showing.

- **Timer.** A ring with `mm:ss` inside it that takes the colour of the phase, a phase lamp, an "n of 4 done" bar and one button: tap to start, pause and resume, hold for a second to abandon the block. While idle the ring is a dial, and dragging it sets the focus length from 1 to 60 minutes. The board has no speaker, so a block ends with three flashes of the backlight.
- **Log.** Finished and abandoned blocks, newest first, with a confirmed clear. A block that ended while the board knew the time (`sys.time()`, which needs the board to have been on a network since it got its power) shows when: the time of day for today's, the month and day for an older one. The others show their number only, which is also what orders them.
- **Settings.** Focus length, break length, whether the break starts by itself, whether the panel dims while a block runs, and brightness.

From the repo root:

```powershell
node tools/build-app.mjs focus            # after editing focus.jsx
node examples/focus/focus.test.mjs
.\push.ps1 examples\focus\focus.js        # -> /apps/focus.js
```

It keeps its files in `/focus` on the board: `settings.json`, `log.jsonl` (one JSON line per block) and `count.json`. Without storage it still runs, on defaults and without saving.

It needs firmware that has `lv.box`, since its screens are grouped with `<box>`; on an older one it does not start. Its log wants firmware that gives a list row columns, and its clock one that has `fixedDigits`: on an older one the columns are squeezed beside an empty caption, and the clock shifts sideways as it ticks. The other newer calls it uses (`sys.time()`, `fs.rename()`) it does without when they are not there.

## What it demonstrates

- **State shared by several screens.** A module-level store with one pure reducer, `reduce()`, sits outside the components. The buttons, the timer and the serial hook all go through `dispatch()`, and `App` reads it with `useStore()`. `createStore()` and `useStore()` are the pattern in [`docs/ui-runtime.md`](../../docs/ui-runtime.md), copied as it stands there.
- **Timekeeping.** A running block stores the `sys.uptime()` value it ends at, and every repaint works out what is left. Nothing counts ticks, so a late timer costs a late repaint and never a wrong time.
- **Input widgets.** `roller`, `dropdown`, `checkbox`, `switch`, `slider`, and an `arc` that is a dial while idle and, with its `knob` taken away, the progress ring while a block runs, beside the display-only `bar` and `led`.
- **Storage that can fail.** Settings are validated field by field, and a missing card, a refused write or a damaged log costs only what was damaged. The log file is cut back to its newest entries by writing a new one beside it and moving it over the old with `fs.rename()`, so a card with no room keeps the log it has. A changed setting is written once the changes have stopped for 600 ms, with a one-shot timer that each change restarts, or on the way out if the app is left inside that wait (`sys.onExit()`). A log that is there and could not be read to its end (`fs.read()` gives `null` for it since #238) is left as it is and only added to until the app starts again, because the card may read it the next time.
- **Keyed children.** The log's rows, and the parts of the log screen that come and go.
- **Text that stands still.** The clock is one label with `fixedDigits`, so it does not shift as it ticks, and a log row is a `<row>` with four labels as columns, whose numbers are in line from row to row.

## Debug hook

What is on the screen can be read and touched from the PC with [`drive.ps1`](../../docs/build-and-deploy.md#a-finger-from-the-pc): `.\drive.ps1 'touch tap 261 114' tree` taps the timer's button and prints every widget with its text and value. A built app's variables are still out of the serial REPL's reach, so for the state behind the screen this one publishes `globalThis.__focus`:

| Call | What it does |
|---|---|
| `__focus.dump()` | A snapshot of the state, settings, displayed time and backlight. Wrap it in `JSON.stringify()` to read it over serial. |
| `__focus.do(action, arg)` | Runs `start`, `pause`, `resume`, `toggle`, `abandon`, `screen`, `set` or `clearLog` through the same reducer as the buttons, then returns `dump()`. |
| `__focus.log()` | The log entries held in memory, oldest first. |
| `__focus.geom()` | Where the widgets ended up, from `.bounds()`. |

`do("set", { focusMs: 10000 })` accepts lengths the screen does not offer, so a full cycle can be watched in seconds; such a length is never saved. Every transition also prints one `focus:` line.
