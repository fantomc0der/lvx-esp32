# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this repo is

A scriptable LVGL firmware platform for ESP32 touch panels, developed on a **Waveshare ESP32-S3-Touch-LCD-1.47** (ESP32-S3R8, 172×320 IPS, JD9853 display controller, AXS5106L touch). `firmware/` is flashed once and holds an embedded QuickJS-ng engine plus a curated LVGL binding layer; `app/` holds the JavaScript the firmware loads at boot, editable and hot-reloadable without recompiling. Two seams organize everything: firmware against apps (`firmware/` vs `app/`), and platform against board (`firmware/{quickjs-ng,lvgl-js-bindings}/` vs `firmware/boards/<name>/`). Full picture: `docs/architecture.md`.

## Build, flash, and test commands

Everything uses one fixed FQBN — never change `PSRAM=opi` (this board has octal PSRAM; anything else boot-loops) or `CDCOnBoot=cdc` (without it, serial over the native USB-C port is silent):

```
esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,CDCOnBoot=cdc,FlashMode=qio,USBMode=hwcdc
```

One-time toolchain setup:

```powershell
arduino-cli core install esp32:esp32@3.3.11
arduino-cli lib install "lvgl@9.5.0"
arduino-cli lib install "GFX Library for Arduino@1.6.7"
```

Build/flash (`flash.ps1` encodes the FQBN and finds the port):

```powershell
.\flash.ps1                         # the firmware: -BuildOnly, -Port COMx, -Monitor, -Board <name>
.\push.ps1 app\apps\weather.js      # send one script over serial (never paste by hand)
.\push.ps1 app\ui-selftest.js -Dest /app.js -Until 'UISELFTEST \d+ passed'   # run a selftest and wait for its result
node tools/build-app.mjs            # app/src/*.jsx -> app/apps/*.js, examples/<name>/<name>.jsx -> .js beside it, before pushing a JSX app
```

Manual `arduino-cli compile` must link the two vendored libraries explicitly, since they sit in `firmware/` rather than in the Arduino libraries folder:

```powershell
arduino-cli compile --library firmware/quickjs-ng --library firmware/lvgl-js-bindings -b "$FQBN" firmware/boards/waveshare-s3-touch-147
```

What CI (`.github/workflows/ci.yml`) actually checks, without hardware:

```powershell
node --check <file>                      # every .js under app/ and examples/
node tools/check-js-api.mjs              # fail if a script calls a binding the C layer doesn't register, uses a prop its widget ignores, or shows text the fonts lack
node tools/test-check-js-api.mjs         # that check's own tests
node tools/test-font-glyphs.mjs          # the drawable-character table against LVGL's sources (CI runs it in the firmware job; skips without LVGL)
node tools/test-jsx.mjs                  # the JSX transform
node tools/test-ui.mjs                   # the component runtime, against a fake lv
node tools/test-lv-mock.mjs              # that fake lv, its clock and its storage
node tools/build-app.mjs --check         # fail if a committed built app or example is stale
node tools/test-build-app.mjs            # the build's limit on output line length, and what it does to the runtime
node --test "examples/*/*.test.mjs"      # every example's own tests
```

Plus the host build, which is the one place the C layer is *executed* off-hardware (`docs/host-test.md`). It compiles `jsvm_core.cpp`, `bindings_lv.cpp`, `bindings_sys.cpp` and `bindings_fs.cpp` against Arduino stubs and runs them under AddressSanitizer, with both historical use-after-frees as regression cases. `test_wifi` links a second build that also has `bindings_wifi.cpp`, against a stub radio, and the Wi-Fi retry schedule (`wifi_retry.h`) is tested on its own:

```
cmake -S firmware/host-test -B firmware/host-test/.build -G Ninja
cmake --build firmware/host-test/.build -j
ctest --test-dir firmware/host-test/.build --output-on-failure
```

That needs a C++17 compiler, CMake and Ninja, which the Windows box this is developed on does not have. Run it in a container instead, which is also what CI does:

```powershell
podman run --rm -v "${PWD}:/w" -w /w ubuntu:26.04 bash -lc `
  "apt-get update -qq && apt-get install -y -qq build-essential cmake ninja-build git && cmake -S firmware/host-test -B /tmp/b -G Ninja && cmake --build /tmp/b -j && ctest --test-dir /tmp/b --output-on-failure"
```

What CI *still cannot* do: run `app/selftest.js`, the functional test of the binding layer on real hardware — it executes on the board and reports over serial, so it needs a board (`.\push.ps1 app\selftest.js -Dest /app.js -Until 'SELFTEST \d+ passed'` runs it and waits for the result, or wire up a self-hosted runner). `app/ui-selftest.js` is the same shape for the component runtime, `app/engine-probe.js` for QuickJS itself (run it after re-vendoring the engine or changing `build_opt.h`), and `app/depth-probe.js` for how deep a component tree can nest (run it after changing the runtime's recursion, the task's stack, the engine or a compiler flag). The host build is a regression net under `selftest.js`, not a replacement: it has no panel, no touch, no real PSRAM or DMA, and no input device, so a firmware change still wants a board before you believe it. The JSX layer is mostly coverable without one, because it is pure JavaScript over `lv` calls that `tools/lv-mock.mjs` can fake. `tools/test-push.ps1` tests `push.ps1` against a fake board and CI does not run it, so run it in both `pwsh` and `powershell.exe` after changing `push.ps1` or a line the firmware prints about an upload or an evaluation.

One trap the PC-side checks cannot catch on their own: **Node accepts control characters (a raw NUL) inside a string literal and QuickJS does not**, so such a file passes `node --check`, pushes with a matching checksum, and then fails to evaluate on the panel with a syntax error on a line that looks fine. `tools/build-app.mjs` rejects them; nothing else does.

## Architecture

**The hardware stack:** LVGL 9.5 → `Arduino_GFX` flush → JD9853 panel over SPI, AXS5106L touch over I2C. One rule holds everywhere: **a single FreeRTOS task does everything** — `lv_timer_handler()`, the flush callback, touch polling, and the entire JS VM. There is no LVGL locking anywhere because nothing else ever touches LVGL. Two invariants that matter when touching display code:
- The flush path swaps byte order exactly once: `lv_draw_sw_rgb565_swap()` then `draw16bitBeRGBBitmap()`. Pairing either call with the wrong partner double-corrects colors.
- Draw buffer sizing must use 2 bytes/pixel explicitly, never `sizeof(lv_color_t)` (which is 3 in LVGL 9, unrelated to the RGB565 render format). Buffers are `MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA` — SPI DMA cannot reach PSRAM.

**`firmware/`** splits into a reusable half and a board-specific half:
- `quickjs-ng/` — vendored JS engine (v0.17.0), Arduino library, unmodified upstream. `tools/vendor-quickjs.ps1 -Target <tag>` re-vendors it; never hand-edit `src/`. It is vendored only because QuickJS-ng is not in the Arduino library index. Through v0.15.1 it carried a local Xtensa `int32_t` patch that upstream has since taken (history: `docs/engine-notes.md`). One Xtensa-only miscompile of the same root cause is still in upstream (string iteration never advancing, which hangs or OOMs the VM), so `build_opt.h` passes `-fno-strict-aliasing`: do not drop that flag without re-running `app/engine-probe.js` on the board (Trap 5 in `docs/engine-notes.md`).
- `lvgl-js-bindings/` — the LVGL binding layer exposed to scripts, plus the app supervisor (`jsvm_app.cpp`: the boot chain, the corner button, the serial protocol, the built-in fallback script). An Arduino library with no pin numbers, no resolution, and no panel name in it. Keep it that way; `MALLOC_CAP_SPIRAM` in 5 files is the one real coupling, documented in `docs/portability.md` rather than fixed. **Policy about running scripts belongs here, not in a board sketch** — a second board must not need a copy of it.
- `boards/<name>/` — one sketch per board, hardware only: pinout (`board_pins.h`), panel init (`jd9853_panel.h`), touch, `lv_conf.h`, the display stack, the three host hooks (`jsvm_host_fps()`, `jsvm_host_backlight()`, `jsvm_host_battery()`), and a `JsvmAppConfig` handed to `jsvm_app_begin()`, which includes the backlight level every script starts at. 193 lines here; resist adding policy back. **This is the hardware source of truth — fix bugs here.** Its `lv_conf.h` enables Montserrat 28 and 40 on purpose, because scripts can select them, and sets `LV_LED_BRIGHT_MIN` to 0, without which the binding layer does not compile.

**`app/`** — `app.js` is the launcher shipped to the board; `apps/*.js` are individual apps (`sys.launch(path)` switches between them); `selftest.js` is the on-hardware binding-layer test, deployed in place of `app.js`.

`lib/ui.js` and `src/*.jsx` are the optional component layer: JSX with React-style hooks and a reconciler, written in JavaScript over the same `lv` bindings, bundled into an app by `tools/build-app.mjs`. **The firmware knows nothing about it** — that is the whole design, and the reason `docs/design-rationale.md` can still say the firmware has no JSX, no React and no virtual DOM while apps can be written with all three. Two firmware methods exist for it (`.delete()`, `.index()`) and are useful imperatively too. An input with a `value` prop is controlled, as in React: `putBack()` in `lib/ui.js` returns it to the prop after every change a person makes, and writes only when the widget shows something else, because writing a textarea's text moves its cursor. `defaultValue` is the uncontrolled form, and exists only in the runtime. A parent holds one tree: `roots` in `lib/ui.js` maps each parent's handle to its live root, with the screen under `null` because `lv.screen()` returns a new handle on every call. `takeOver()` unmounts the old tree before `render()` empties the parent, and refuses while that tree is being rendered or taken down (`busy`). A tree that loses its parent while it is busy is only marked `lost`, and `doneWith()` unmounts it when that work ends, because what a first render has under way is not listed yet. A diff ends when `holds()` says its owner is gone or has been given other children, so nothing is mounted where `unmount()` cannot find it. Outputs under `app/apps/`, `app/ui-selftest.js` and `app/depth-probe.js` are **generated and committed** (the card layout is what ships), so edit `app/src/*.jsx` and rebuild; CI fails on a stale output. A source can redirect its output with a `// @out <path>` line, which is how `ui-selftest` stays out of the launcher's app list and how `app.jsx` builds to `app/app.js`. **Every shipped app is now a port**; each one's pre-port original is frozen in `tools/fixtures/` and `tools/test-parity.mjs` fails if a port stops building the same widget tree. `app/selftest.js` stays imperative on purpose, since it is the test of the bindings themselves. Full model and limits: `docs/ui-runtime.md`.

**`examples/`** — apps built with this project that do not ship on the card, one folder each: `examples/<name>/<name>.jsx`, its committed build `<name>.js`, its test `<name>.test.mjs`, and a README. `push.ps1` sends one to `/apps/<name>.js`. The build, the binding check and CI find examples by location, so adding one needs no tool or workflow edit. See `examples/README.md`.

Script boot order: the pinned app if one is set (`sys.pin()` / the `pin` serial command, stored in NVS) → `/app.js` on the SD card → `/app.js` on the flash FATFS partition → a built-in fallback screen. A pin also suppresses the firmware's corner button while the pinned app runs, so BOOT long-press is the only way back to the launcher on a pinned board. Edit loop: edit on PC → reinsert card → long-press BOOT (≥700 ms) to reload, no recompile.

A pin is exactly those two effects, what boots and what the firmware draws over it. It is **not** a restriction on what can run: the launcher is still reachable by BOOT long-press and still launches anything in `/apps`, where a tap runs an app without touching the pin and a long-press silently retargets the pin to that app. So there is no single-app-only mode in this firmware, and "appliance" describes a default rather than a lockdown. `sys.pin()` accepts any absolute path, including `/app.js`, while the serial `pin` command refuses the launcher; that asymmetry is real and deliberate on the serial side only. Nothing on screen teaches the BOOT long-press, which is the known discoverability gap.

The bottom-right corner is one firmware-owned slot on `lv_layer_top()` holding at most one control, picked in `updateCornerButton()` (`jsvm_app.cpp`): **Wi-Fi** → `/apps/wifi.js` when `jsvm_network_setup_needed()`, else **back** → the pinned app, else **home** → the launcher, else nothing when you are already at the target. Wi-Fi ranks first because a pinned board draws nothing there otherwise, leaving no discoverable route to network setup.

`jsvm_network_setup_needed()` is true when the running script used `fetch()`/`wifi.status()`, is not connected, and the failure is one a person can fix: nothing saved, a rejected password, or a network missing for 6 retry attempts (≈64 s). Transient failures stay hidden so the supervisor can retry and the app can just say "offline" — that split lives in `failure_needs_a_person()` in `bindings_wifi.cpp`, keyed on the same reason codes as `reason_name()`, so the two must stay in agreement.

**JS binding surface** (`lv`, `sys`, `fs`, `wifi`, `fetch`, `console` — full reference in `docs/binding-api.md`): 17 widget makers plus ~30 module functions and the `lv.symbol` icon table, curated rather than a full binding. Key invariants when changing the binding layer (`firmware/lvgl-js-bindings/src`):
- Callbacks passed to `.on()`/`lv.timer()` are retained with `JS_DupValue` and released exactly once, via an `LV_EVENT_DELETE` hook or `.stop()`.
- Widget handles are weak pointers; using one after its container is `.clean()`'d throws a JS `TypeError` rather than corrupting memory.
- A widget gets one LVGL event callback, and `.on()` appends to the layer's own handler list (`EventHub` in `jsvm_core.cpp`) rather than calling `lv_obj_add_event_cb()` again, because LVGL dispatches from a copy of the widget's callback array header, and adding a callback to a widget that may be mid-dispatch can reallocate the array and leave that copy dangling.
- A time that is stored and compared later uses `jsvm_uptime_ms()` (64-bit, the clock behind `sys.uptime()`); `millis()` wraps every 49.7 days and is only for subtracting two readings.
- Converting a script's value can run script (a getter, `toString()`, `valueOf()`, a Proxy trap, `Error.prepareStackTrace()`), and that script can delete the widget. So a binding converts every argument to a plain C value first and calls `jsvm_arg_widget()` after the last conversion; a conversion that throws is returned as `JS_EXCEPTION` with nothing applied. A new prop is a field in `Props`, a line in `read_props()` (which gets no widget) and a block in `apply_props()` (which gets no `JSContext`). `test_reentrancy` in the host build finds new props itself and fails for a new method that has no case.
- A roller, a tabview and a textarea are built by LVGL out of ordinary children that it finds by position or by a stored pointer. `kMadeOfParts[]` in `bindings_lv.cpp` lists them, and both `clean()` and every maker given one as its parent throw a `TypeError`. A new widget kind built that way needs a row there; `tools/widget-methods.mjs` derives the rule from the table, and `MADE_OF_PARTS` in `tools/lv-mock.mjs` is tested against it.
- LVGL pairs a tabview's buttons with its pages by position, counts tabs by the buttons and keeps the active one as a number, with no call to remove a tab. So `.delete()` on a tab page goes through `tab_delete()` in `bindings_lv.cpp`, which deletes the button too and sets the active tab again; a new binding that removes a page has to do the same. `.index(n)` on a page leaves the buttons where they are. `tools/lv-mock.mjs` follows both rules (`goToTab()`, `shownTab()`). In the component runtime, `onlyAppends()` in `lib/ui.js` keeps a `<tabview>` when tabs only go, or come last, and anything else makes it again.
- A tabview's tab changes only by a tap, a swipe, `value` and `tab_delete()`. `value` goes through `tabview_select()` in `bindings_lv.cpp`, which keeps one past the last tab in the tabview's `user_data` until `addTab()` gets there; a person's change, another value or a deleted page drops it. `selectTab()` in `tools/lv-mock.mjs` follows the same rule, and `diffKids()` in `lib/ui.js` applies a `<tabview>`'s `value` again after its tabs change.
- A dropdown's list is a label on the screen that borrows the dropdown's own copy of the options, from the first time it opens and on after it closes. So options are only ever replaced through `dropdown_set_options()` in `bindings_lv.cpp`, which makes the label let go first and refits a list that is open. A new binding that hands LVGL text to keep (any `_static` setter), or that makes LVGL free text another object shows, has to answer who clears the pointer.
- An LED's `value` (lit or not) and `brightness` (how bright while lit) are separate to a script and one number to LVGL. Both are packed into the LED's `user_data`, and only `led_set()` in `bindings_lv.cpp` writes them or calls `lv_led_set_brightness()`. Never call `lv_led_on()`, `lv_led_off()` or `lv_led_toggle()`, which overwrite the brightness, and never work out whether an LED is on from its brightness. `lamp()` in `tools/lv-mock.mjs` follows the same rule.
- `"change"` means that a person changed something, and nothing a script does raises it, on any widget. LVGL raises it from two places that are not a person: `lv_textarea_set_text()`, so a textarea's text is only ever set through `textarea_set_text()` in `bindings_lv.cpp`, which mutes it and holds a password to `maxLength` as well, and a tabview whose pages stop scrolling for any reason but a finger, which `tabview_scrolled_cb()` keeps from LVGL. A new setter that makes LVGL raise an event has to be muted the same way. `nothing_a_script_does_raises_change()` in `test_ownership.cpp` tries every prop and method of every kind, and `tools/lv-mock.mjs` follows the same rule.
- Any handler may delete its own widget or an ancestor on the spot. LVGL goes on using the widget after a few events (a dropdown's `ready` and `cancel`, a slider's `change` on release, a keyboard's enter key), so the layer raises those itself once LVGL is done: `postpone_event_cb()` and `keyboard_key_cb()` in `bindings_lv.cpp`. A new widget kind or event needs a row in `kHandled[]` in `test_ownership.cpp`, which tries every deletion under ASan.
- Taking touch away ends the press in progress, for every kind, in one place: `end_presses()` in `bindings_lv.cpp`, which `apply_props()` calls last (`hidden: true`, `clickable: false`, an arc's `knob: false`, and `scroll: false` on what the finger is scrolling). A new prop that should stop a finger is added there, never handled with its own `lv_indev_wait_release()`, which lets a slider and a roller move and raise `"change"` when the finger lifts. A widget LVGL builds out of parts that a finger can be on needs a line in `whole_of()`.
- LVGL divides by the size or range of a tabview, an arc, a spinner, a slider and a chart without checking for zero, which resets the board. Sizes come out of layout, so the guard is on the widget's LVGL events and not on a prop: `tabview_scrolled_cb()`, and `before_lvgl_cb()` with `after_lvgl_cb()`, which must stay the first ordinary callback on the widget. A new widget kind needs a row in `kKinds[]` in `test_degenerate.cpp`, and a new size or range prop needs its extremes in `kStates[]`. A chart's `points` is held to 1 to `kMaxChartPoints` in `apply_props()`, because LVGL halts the board when its own heap cannot hold them and the host build cannot show that; `MAX_CHART_POINTS` in `tools/lv-mock.mjs` has to be the same number.
- LVGL multiplies the range of a slider, a bar and an arc by a length or an angle in 32 bits, which overflows for a wide one. So their `range` is only ever set through `set_held_range()` in `bindings_lv.cpp`, which holds the second end to `kMaxRangeSpan` from the first and the first to `kMaxRangeStart` either way; `MAX_RANGE_SPAN` and `MAX_RANGE_START` in `tools/lv-mock.mjs` have to be the same numbers, and `tools/test-lv-mock.mjs` compares them. A chart's `range` is not held. A chart's `points` is only ever set through `chart_set_points()`, because LVGL empties the newest value of a full chart that grows and puts the new points on the wrong side of the values.
- A boolean prop, and one with named values, goes both ways: `kTwoWay[]` in `test_props.cpp` sets each back and forth with the other props given along the way, and a new one needs a row. What each maker leaves set of `clickable`, `scroll` and `flex` is `kMade[]` there, and `MADE_WITHOUT` and `MADE_FLEX` in `app/lib/ui.js` and in `tools/lv-mock.mjs` and the docs (`docs/binding-api.md`) must agree with it. `tools/test-check-js-api.mjs` compares `kMade[]` and the "Touch and scrolling" table in the docs with the mock's tables, over every maker in `kMakers[]`, so a new maker needs a row in both; `tools/test-ui.mjs` compares the runtime's with the mock's. In the runtime a prop that is left out, `null` or `undefined` goes back to its entry in `RESET` through `madeWith()`, or keeps its last value if it has none. `false` counts as left out too for the props in `NEVER_FALSE`, which take a word or a pair. `tools/test-ui.mjs` compares `NEVER_FALSE` with the keys that `read_props()` and the makers read with `word()`, `pair()` or `flex_align()`, and a new `PropReader` method needs an entry in `REFUSES_FALSE` there. Only a prop that starts as the same value on every kind that has it, or has a per-tag table, belongs in `RESET`; `docs/ui-runtime.md` lists the others and why. A new entry needs a row in `kResets[]` in `test_props.cpp`, one for each kind if only some have it, which reads the table's keys and fails without one, and what it changes has to be in `state_of()` there.
- `x`, `y` and `align` are separate: `apply_props()` sets each on its own, and only when it is given. Never use `lv_obj_align()` or `lv_obj_set_pos()` there, which write 0 for the ones that were not given. `a_place_keeps_what_is_not_given()` in `test_props.cpp` tries the combinations on every kind.
- Teardown order on reload is fixed: JS timers → `lv_obj_clean(screen)` → screen-level bindings → JS context → runtime.
- The backlight is only ever set through `jsvm_set_backlight()` (`jsvm_core.cpp`), which keeps the level `sys.backlight()` reads. The supervisor sets it to `cfg.backlight` before every script, in `startScript()` in `jsvm_app.cpp`, so a new path that starts a script goes through `startScript()` and never calls `jsvm_start()` itself.
- The JavaScript stack limit is worked out in `set_stack_limit()` in `jsvm_core.cpp` from the stack of the task it runs on, less a 10 KB reserve for native code. A sketch only passes `kJsvmTaskStackBytes` (`js_bindings.h`) to `SET_LOOP_TASK_STACK_SIZE`; never set a second number. `docs/ui-runtime.md` promises 30 levels of nesting on it, and `test_depth` in the host build fails if the runtime needs more. In `app/lib/ui.js`, `room()` runs before a mount or a diff changes anything, so that a stack overflow leaves a tree the next render can fix.
- `tools/check-js-api.mjs` derives the binding surface by scanning `JS_SetPropertyStr` calls in `lvgl-js-bindings/src/*.cpp` and the `kMakers[]` table — if you add a binding, it's picked up automatically as long as it goes through `JS_SetPropertyStr`; nothing needs updating in the checker itself.
- It also checks widget methods against the widget's kind (`tools/widget-methods.mjs`), deriving that table the same way: `kMakers[]` plus `js_lv_make`'s switch give tag → LVGL class, and a method's `if (!lv_obj_check_type(...)) return JS_ThrowTypeError` guard gives method → the classes it accepts. So a method whose restriction changes in C changes here too. A receiver is only followed when the file settles its kind beyond doubt (every declaration a direct `lv.<tag>()`, never a parameter, never reassigned); anything else is left unchecked rather than guessed, and a line that means to call the wrong method — `app/selftest.js` proving the C guard throws — says so with `// check-js-api: wrong kind on purpose`.
- One scanner reads JavaScript for all the tools: `reader()` in `tools/jsx.mjs`, behind `transformJsx()`, `scanJs()` and `stripComments()`. `tokenize()` in `tools/widget-methods.mjs` only reshapes its tokens, and also reads the C sources with it. A rule about what a `/` or a `<` means is changed there and nowhere else, with a case in one of the tables in `tools/test-jsx.mjs` that `readsLike()` runs over, since only those cases go to all three readers.
- It checks props too (`tools/widget-props.mjs`): the keys come from the `in.number("...")` style reads in `read_props()`, and the kinds each one works on from the `cls ==` tests there and the `lv_obj_check_type()` and `lv_obj_has_class()` tests around what `apply_props()` does with its field, helpers included (an is-a test also admits the makers derived from that class, listed in `DERIVED` in `tools/widget-methods.mjs`). A prop added there is picked up automatically as long as its key is a string literal; anything the derivation cannot follow stops the tool. It covers JSX attributes in the `.jsx` sources and object literals passed to a maker or to `.set()` on a widget of known kind, knows the runtime's own `defaultValue` from the `INPUT` table in `app/lib/ui.js`, skips spreads and computed keys, and fails on both an unknown key and a key that does nothing on that widget. The board still ignores both. A line that means it says `// check-js-api: ignored prop on purpose`.
- It checks string literals for characters the compiled fonts lack (`tools/font-glyphs.mjs`), which the panel draws as an empty box: printable ASCII, `°`, `•` and the `lv.symbol` icons are all there is. A literal that is certainly a widget's text is an error, any other a warning, `console.*()` arguments are ignored, and `// check-js-api: undrawable character on purpose` opts a line out. The symbol names come from `kSymbols[]`; the character table is written out by hand and `tools/test-font-glyphs.mjs` compares it with LVGL, so an LVGL upgrade or a new font size may need it updated.

Full internals (JSValue ownership, call/event flow, memory map): `docs/runtime-architecture.md`. What a port to another board must supply: `docs/portability.md`.

## Board-specific facts worth knowing before changing hardware code

- ESP32-S3**R8** has octal PSRAM — `PSRAM=opi` is non-negotiable, everything else boot-loops.
- Touch axis mapping is a measured plain transpose, `sx = raw_y; sy = raw_x`, with no mirroring — do not "fix" this by reasoning from the display's MADCTL rotation bits (that was the original bug).
- Touch INT/RST pins are ambiguous between Waveshare's BSP and community sketches, so `touch_begin()` pulses both pins and polls over I2C rather than trusting either assignment.
- Battery voltage (`sys.battery()` / GPIO12) reads `null`-ish while WiFi is active — GPIO12 is an ADC2 channel and the radio arbitrates ADC2.
- This board variant has **no addressable RGB LED** (GPIO38 is the LCD clock here, unlike the non-touch 1.47" variant where it's a WS2812).
- Only the native USB-C port with a **data** cable works for flashing/serial; charge-only cables enumerate nothing, with no error.

Deeper board/chip detail: `docs/hardware/README.md`. Per-topic post-mortems: `docs/hardware/touch.md` (axis-mapping bug), `docs/hardware/display-pipeline.md`, `docs/engine-notes.md` (QuickJS heap-poisoning trap, job pump, DTR/RTS bootloader trap).

## Documentation conventions

Prose in `docs/` and `README.md` files is never hard-wrapped: one continuous line per paragraph or list item, letting it soft-wrap in the reader's editor. Line breaks are only for structure (list items, paragraphs, code blocks, table rows). Match this when editing existing docs.
