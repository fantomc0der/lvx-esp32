# Focus

An offline work/break interval timer for the desk. Three peer screens share one running countdown, so a block keeps counting whichever of them is showing.

- **Timer.** A ring with `mm:ss` inside it, a phase lamp, an "n of 4 done" bar and one button: tap to start, pause and resume, hold for a second to abandon the block. While idle the ring is a dial, and dragging it sets the focus length from 1 to 60 minutes. The board has no speaker, so a block ends with three flashes of the backlight.
- **Log.** Finished and abandoned blocks, newest first, with a confirmed clear.
- **Settings.** Focus length, break length, whether the break starts by itself, whether the panel dims while a block runs, and brightness.

From the repo root:

```powershell
node tools/build-app.mjs focus            # after editing focus.jsx
node examples/focus/focus.test.mjs
.\push.ps1 examples\focus\focus.js        # -> /apps/focus.js
```

It keeps its files in `/focus` on the board: `settings.json`, `log.jsonl` (one JSON line per block) and `count.json`. Without storage it still runs, on defaults and without saving.

## What it demonstrates

- **State shared by several screens.** A module-level store with one pure reducer, `reduce()`, sits outside the components. The buttons, the timer and the serial hook all go through `dispatch()`, and `App` subscribes to the store with one effect.
- **Timekeeping.** A running block stores the `sys.uptime()` value it ends at, and every repaint works out what is left. Nothing counts ticks, so a late timer costs a late repaint and never a wrong time.
- **Input widgets.** `roller`, `dropdown`, `checkbox`, `switch`, `slider`, and an `arc` that is a dial while idle and, with its `knob` taken away, the progress ring while a block runs, beside the display-only `bar` and `led`.
- **Storage that can fail.** Settings are validated field by field, and a missing card, a refused write or a damaged log costs only what was damaged.
- **Keyed children.** The log's rows, and the parts of the log screen that come and go.

## Debug hook

A built app's variables are out of the serial REPL's reach, so this one publishes `globalThis.__focus`:

| Call | What it does |
|---|---|
| `__focus.dump()` | A snapshot of the state, settings, displayed time and backlight. Wrap it in `JSON.stringify()` to read it over serial. |
| `__focus.do(action, arg)` | Runs `start`, `pause`, `resume`, `toggle`, `abandon`, `screen`, `set` or `clearLog` through the same reducer as the buttons, then returns `dump()`. |
| `__focus.log()` | The log entries held in memory, oldest first. |
| `__focus.geom()` | Where the widgets ended up, from `.bounds()`. |

`do("set", { focusMs: 10000 })` accepts lengths the screen does not offer, so a full cycle can be watched in seconds; such a length is never saved. Every transition also prints one `focus:` line.

## Workarounds in the source

These are there because of a gap in the platform, not because they are good patterns to copy. Each is commented where it sits.

| In the source | Why | Issue |
|---|---|---|
| A hand-written store and reducer | There is no shipped store or `useReducer` | [#68](https://github.com/fantomc0der/lvx-esp32/issues/68) |
| `__focus` itself | A built app cannot be inspected or driven over serial | [#55](https://github.com/fantomc0der/lvx-esp32/issues/55) |
| One label per clock character | The fonts' digits differ in width, so a single label shifts as it ticks | [#76](https://github.com/fantomc0der/lvx-esp32/issues/76) |
| Two keyed arcs, one dial and one progress ring | `knob: false` cannot be undone on a live arc | [#78](https://github.com/fantomc0der/lvx-esp32/issues/78) |
| The hold-to-abandon counts `pressing` events, falling back to LVGL's 400 ms long press | There is no release event, and the long-press time is fixed | [#48](https://github.com/fantomc0der/lvx-esp32/issues/48), [#65](https://github.com/fantomc0der/lvx-esp32/issues/65) |
| `saveSoon()`, a timer that stops itself | There is no one-shot timer to debounce with | [#72](https://github.com/fantomc0der/lvx-esp32/issues/72) |
| The log is rewritten from memory at twice its cap | Nothing can trim a file or report its size | [#64](https://github.com/fantomc0der/lvx-esp32/issues/64) |
| `Box`, a container with five props turned off | A plain `obj` arrives with the theme's card styling | [#69](https://github.com/fantomc0der/lvx-esp32/issues/69) |
| Log entries are numbered, not dated | There is no wall clock | [#49](https://github.com/fantomc0der/lvx-esp32/issues/49) |
