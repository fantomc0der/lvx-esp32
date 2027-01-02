# Examples

An example is a complete app built with this project that is not part of what ships. [`app/`](../app/) is the card layout: whatever is in `app/apps/` goes onto the board and the launcher lists it. The apps here stay in the repo until you push one, and exist to be read, tried and copied from.

| Example | What it is | Read it for |
|---|---|---|
| [`focus`](focus/README.md) | An offline work/break interval timer with a log and settings | Several screens sharing one piece of state, timekeeping from `sys.uptime()`, saving settings and an append-only log, a serial debug hook |

## Build, test and push one

From the repo root:

```powershell
node tools/build-app.mjs focus            # examples/focus/focus.jsx -> examples/focus/focus.js
node examples/focus/focus.test.mjs        # its tests, on the PC
.\push.ps1 examples\focus\focus.js        # -> /apps/focus.js on the board, and runs it
```

The built `.js` is committed, so the push works without a build unless you have edited the source. Once pushed, an example is an app like any other: the launcher lists it, and a long-press on its row pins it. To take it off again, send `rm /apps/focus.js` over serial; anything the app saved has its own path, which its README names.

## Add one

1. Write `examples/<name>/<name>.jsx`. The folder and the file share the name, which is how the build finds it, and the name must not be one `app/src/` already uses, because both end up in the card's `/apps`. [`docs/ui-runtime.md`](../docs/ui-runtime.md) covers the component layer and [`docs/binding-api.md`](../docs/binding-api.md) the props and functions underneath it.
2. Build it with `node tools/build-app.mjs <name>` and commit `<name>.js` beside the source. The output is generated, so edit the `.jsx` and rebuild rather than touching it.
3. If it has logic worth testing, add `<name>.test.mjs`: a plain script that exits non-zero on failure. [`focus.test.mjs`](focus/focus.test.mjs) runs the built file against the fake `lv` in [`tools/lv-mock.mjs`](../tools/lv-mock.mjs).
4. Add a `README.md` in the folder and a row to the table above.

No tool or workflow needs editing. CI finds the example by its location: it syntax-checks the built script, checks that it only calls bindings the firmware registers, fails if it is stale against its source, and runs its test. `node --test "examples/*/*.test.mjs"` runs every example's tests the way CI does.

An example written in plain JavaScript against the bindings works too: commit `examples/<name>/<name>.js` with no `.jsx` and skip the build.
