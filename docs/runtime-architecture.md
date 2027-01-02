# Runtime architecture

How the JavaScript runtime actually works, for someone modifying it. If you only want to *write* scripts, [`binding-api.md`](binding-api.md) is the reference you want; this document is the layer beneath it. The design rationale and the alternatives that were rejected live in [`design-rationale.md`](design-rationale.md), and engine-level measurements and traps are in [`engine-notes.md`](engine-notes.md).

## The stack

```
        app.js                      data on SD or FATFS, never compiled
          │  loaded at boot / on reload
          ▼
    QuickJS-ng VM                   firmware/quickjs-ng/, heap in PSRAM
          │  lv.button(p,{...}) / widget.on("click", fn)
          ▼
    binding layer                   firmware/lvgl-js-bindings/
          │  lv_button_create() / lv_obj_add_event_cb()
          ▼
       LVGL 9.5                     widget tree, layout, rendering
          │  flush callback, RGB565 little-endian
          ▼
  Arduino_GFX → JD9853 panel        firmware/boards/<name>/
```

The split between the sketch and the binding library is a deliberate boundary rather than filing. Two Arduino libraries sit beside the sketch and are linked with `--library`: `quickjs-ng/` (the vendored engine) and `lvgl-js-bindings/` (the bindings). Neither knows anything about this board.

Inside the binding library, one file owns correctness and the rest own vocabulary:

| File | Owns |
|---|---|
| `js_bindings.h` | the entire public surface: start, stop, eval a line, pump jobs, the supervisor, plus the three host hooks |
| `jsvm_internal.h` | what the core shares with the modules, and nothing more |
| `jsvm_core.cpp` | QuickJS lifecycle, the PSRAM allocator, JSValue ownership, the trampolines, teardown order, `console` |
| `jsvm_app.cpp` | the supervisor: the boot chain, the corner button, the serial protocol, the built-in fallback script |
| `tree_dump.h`, `tree_dump.cpp` | the [`tree` serial command](build-and-deploy.md#what-is-on-the-screen), which reads LVGL's widgets and never asks the engine |
| `virtual_touch.h`, `virtual_touch.cpp` | the [`touch` serial commands](#a-finger-that-a-program-moves) |
| `bindings_lv.cpp` | the `lv` global: widget constructors, props, widget methods |
| `bindings_sys.cpp` | the `sys` global |
| `bindings_fs.cpp` | the `fs` global |
| `write_file.h`, `write_file.cpp` | writing a file for `fs.write()`, `fs.append()` and an upload, which goes past the core's `File` because that says nothing about an error in what it writes last; for an upload also putting it in the place of the old file, and finishing that after a power cut |
| `fat_path.h`, `fat_path.cpp` | whether a path leads to the file that it names, or to one that FatFs takes for it because of its short name, for everything that is given a path |
| `bindings_wifi.cpp` | the `wifi` global and `fetch` |
| `build_info.cpp` | [which source the firmware was built from](build-and-deploy.md#which-build-a-board-runs), in a file by itself because it is compiled again for every build |
| `wifi_retry.h` | when the Wi-Fi supervisor retries, and after how many attempts the network counts as gone; no radio in it, so the host build tests it |
| `time_zone.h` | which strings `sys.timezone()` takes, and how far a zone is from UTC at a moment, for `sys.utcOffset()`; nothing of the board in it either |

The rule that keeps the split honest: **a module hands its callbacks to the core rather than owning them.** Anything that must outlive a call goes through `jsvm_bind_event()` or `jsvm_create_timer()`, which dup it and free it at one place, so the ownership rules for every event handler and every timer can be reasoned about by reading `jsvm_core.cpp` alone.

`bindings_wifi.cpp` is the one module that does hold `JSValue`s itself, because neither of its two cases fits that shape: a scan callback is a single slot rather than one per widget (`g_scan.cb`), and `fetch` has to keep the resolve and reject functions `JS_NewPromiseCapability` hands back (`g_fetch_resolve`, `g_fetch_reject`). Both are released through `js_teardown_wifi()`, which the core calls first during teardown, and both follow the trampoline discipline described below: hold a reference across the call, release the slot *before* settling, so a `.then()` handler can start the next request. `fetch` adds one wrinkle a widget binding never needs, because its work outlives the slot: a worker task may still be mid-request when teardown abandons it, so `js_teardown_wifi()` bumps a generation counter rather than trying to kill the task. The result, with a body of up to 128 KB, is in the queue by then or gets there later. Teardown empties the queue after it has bumped the counter, and the worker looks at the counter after it has put the result in, so whichever of the two comes second frees it, and it never waits for the next `fetch()`. The result carries its generation too, and the poll frees one that is not the current one's, so that a result which got past all that would be lost and not be handed to the next script.

`jsvm_core.cpp` is also the composition root, so it is the one place naming the modules: it calls each `js_install_*()` on every start, since a reload builds a fresh context. Modules holding state across calls also expose a teardown, which the core runs after the script's [exit handlers](#exit-handlers) and before any widget is deleted. Today only `wifi` needs one. `sys`, `fs` and `wifi` can be compiled out entirely with `-DJSVM_WITH_SYS=0` / `-DJSVM_WITH_FS=0` / `-DJSVM_WITH_WIFI=0`, which is what makes the library usable on a board with no radio or no storage without editing it.

Per-widget files were considered and rejected. `lv_binding_js` needs them because a React reconciler wants per-component prop diffing; here all eighteen widgets share one `apply_props`, so a widget is an enum value, a `switch` case, and a table row. Eighteen files of ten lines would be more structure describing less code.

That choice is what let the component runtime land in the app layer rather than in C: a reconciler needs create, set, delete and reorder, and a single shared `apply_props` already gave it the second of those for every widget at once.

`jsvm_app.cpp` is a second boundary inside the library, and a more recent one. It holds everything about *running* scripts that turned out not to depend on the board: which file boots and in what order, what happens when one throws, the corner button, the long-press, and the serial protocol. That code lived in the sketch until it became clear a second board would have to copy it verbatim and then drift, which is the specific failure a closed port branch demonstrated. It is optional: a sketch with its own answers can drive `jsvm_start()`/`jsvm_stop()`/`jsvm_pump()` directly and never call `jsvm_app_begin()`.

The sketch is now hardware only: display bring-up, touch, LVGL wiring, storage mounting, the three host hooks, and a `loop()` that calls `lv_timer_handler()` then `jsvm_app_service()`. That is 193 lines, of which the policy extraction removed 388. The hardware headers (`board_pins.h`, `jd9853_panel.h`, `axs5106l_touch.*`, `lv_conf.h`) sit beside it in the same folder.

Note the direction of the dependency. The bindings never reach into the sketch's globals; where they need something only the host knows, the host supplies it through `jsvm_host_fps()`, `jsvm_host_backlight()`, and `jsvm_host_battery()`, declared in the library header and defined in the `.ino`. Those three functions plus a `JsvmAppConfig` are the entire porting contract: bring LVGL up however a different board requires, implement them, and the binding library compiles unchanged.

One build subtlety worth knowing: the sketch folder is on the include path for library compilation units (verified in the build's `-I` flags), which is how the sketch-local `lv_conf.h` governs LVGL *and* the binding library. Both see the same LVGL configuration, so there is no risk of the two disagreeing about struct layouts.

## The threading rule

**Everything JavaScript-related runs on `loopTask`, the same FreeRTOS task that calls `lv_timer_handler()`. Nothing else may touch the VM or LVGL.**

This single rule is what the entire design rests on, and it buys a great deal: no mutexes anywhere, no LVGL locking, no atomics, no concurrent GC hazards. A JS event callback cannot interleave with rendering because rendering is a function call on the same stack. It also means the rule is load-bearing rather than incidental: violating it does not produce a clean crash, it produces intermittent memory corruption.

It also means that [script that does not return](#script-that-does-not-return) would stop everything, which is why each call into it is bounded.

Three places the rule shows up concretely. Timers are `lv_timer_create`, never FreeRTOS timers, so their callbacks are dispatched from inside `lv_timer_handler()`. The WiFi scan is asynchronous in the radio driver but its *completion* is detected by polling from an `lv_timer`, so the JS callback still runs on `loopTask`. Promise reactions are drained by `jsvm_pump()` at the bottom of `loop()` rather than from any callback context.

The rule is also the main constraint on future work. Every asynchronous network library on ESP32 (ESPAsyncWebServer, most MQTT clients) invokes its callbacks on its own task. Calling `jsvm_repl_line()`, `jsvm_start()`, or any `lv_*` function from such a callback breaks the invariant. The pattern that stays safe: the network callback copies its payload into a queue and returns, and `loop()` drains that queue and does the real work. A synchronous server polled from `loop()` sidesteps the problem entirely.

## Boot and lifecycle

```
setup()                              the sketch: hardware only
  backlight off ─ panel reset ─ gfx->begin ─ jd9853_init ─ rotation
  Wire + touch_begin
  WiFi.mode(STA)                     radio up, not connected (scan needs this)
  lv_init, tick cb, draw buffers, display, pointer indev
  SD_MMC + FFat mount
  jsvm_app_begin(cfg) ──────────────► the library takes over
    corner button, wifi autoconnect
    runApp() ───────────────────────► backlight on, first script starts here

loop()  (forever)
  lv_timer_handler()                 renders, fires lv_timers → JS callbacks
  fps accounting                     flush_count over a 1 s window
  jsvm_app_service()
    long-press check                 ≥ 700 ms → queue the launcher
    a script that was ended          leaveEnded() → launcher or built-in screen
    pollSerialRepl()                 host commands, or eval one line
    jsvm_pump()                      raise a "release" LVGL has no event for, drain promise jobs,
                                     report rejections, end the timers' pass
    updateCornerButton()
    pending switch                   sys.launch() / corner / serial / button
  delay(idle_ms)                     LVGL's own sleep hint, capped at 16 ms
```

`runApp()` is the only entry point that starts a script, and it is deliberately re-runnable at any time. It calls `jsvm_stop()` first (safe when nothing is running), searches storage in a fixed order, then starts the VM:

1. the pinned script, if one is set, which replaces the launcher rather than being searched for alongside it.
2. `/app.js` on the SD card.
3. `/app.js` on the 9.9 MB FATFS partition.
4. `kFallbackScript`, compiled into `jsvm_app.cpp`.

Before the first of these, `finishUploads()` looks for [an upload that was cut off](build-and-deploy.md#when-an-upload-is-cut-off) and finishes or removes it, so the search finds a whole launcher.

A script is run only if all of it was read. A read that gives fewer bytes than the file has, which is how an error of the card shows, is reported as `[app] /app.js: only 4096 of its 9000 bytes could be read`, and the search goes on as if the file were not there. Half a script can be a script too, and would run as if it were the whole app.

Both filesystems are mounted once by the sketch and handed to `jsvm_app_begin()`, which is what lets scripts have a real `fs` API. The tradeoff is hot-swapping: changing cards needs a reset.

The script source is read into a PSRAM buffer, evaluated with the length that was read, and freed; QuickJS copies what it needs during compilation. A script that throws during its top-level evaluation is reported with its stack, torn down, and replaced by the launcher, or by the fallback screen if it is the launcher, so a syntax error in `app.js` cannot leave the board dark or wedged. One that [does not return](#script-that-does-not-return) is treated the same.

So is one that gets no VM, because memory ran out while `jsvm_start()` made the runtime, the context, the classes or the modules. Few of those calls are looked at one by one, and the engine has allocations that fail with no error. So one that failed anywhere on the way, which the allocator hooks see, ends the start, with `[js] setting up the VM failed` and how much is free where nothing else has said so. `no_vm()` frees what there is and clears [the record](#a-script-that-crashes-the-board), since the script never ran. One case is left: when the second allocation of `JS_NewContextRaw()` fails, the engine frees the context and leaves it on a list that `JS_FreeRuntime()` goes through.

## Anatomy of a call, JavaScript into C

Take `lv.button(parent, { text: "Scan", w: 84 })`.

All eighteen constructors are the same C function. `js_lv_make` is registered once per widget type with `JS_NewCFunctionMagic`, and QuickJS passes back the `magic` integer it was registered with, which is the `WidgetKind` enum value. That is why adding a widget type is a two-line change rather than a new function.

The call reads the props into C values, and then unwraps its parent with `jsvm_arg_widget()`, which is `JS_GetOpaque2` against the widget class ID: it both fetches the `lv_obj_t*` and type-checks the JS object, throwing if a script passes something that is not a widget. It creates the LVGL object, applies the values, and wraps the result. That order is a safety rule, explained under [Script that runs while arguments are converted](#script-that-runs-while-arguments-are-converted).

Props take two functions. `read_props()` is one line for each key, naming the key, how to convert it, and the field of a `Props` it goes to; `apply_props()` is one block for each field, and makes the LVGL calls. Unknown keys are ignored rather than rejected, so a script written for newer firmware degrades on older firmware instead of throwing; `tools/check-js-api.mjs` reports them on the PC instead, from the keys in the first function and the `lv_obj_check_type()` and `lv_obj_has_class()` tests in the second. That is why a key has to be a string literal in the `in.number("...")` call and its kin, and why both functions have to keep to that shape (the check stops with an error otherwise). The `JSValue` of each prop is freed in one place, `PropReader::read()`, and the strings a `Props` holds go with it, so a new prop has nothing to free.

Every key is asked for on every call, whatever the script gave: 25 of them for a label. To the engine a name is an *atom*, a number it has for the text, and it forgets one that nobody holds. `JS_GetPropertyStr()` takes a text, so for a name that no script mentions it would allocate the text, enter it in the table, look for the property and take it all out again. So the keys are listed in `kPropNames`, and the layer makes the atom of each when it is first asked for and holds it until the script is torn down. `PropName` turns the key in an `in.number("...")` into its place in that list while the firmware is compiled, and a key that is not in the list does not compile. A name is made on first use rather than when the VM starts so that nothing new can fail there, and a script pays only for the kinds it uses. If there is no memory for one, the call throws and has changed nothing.

On the board a `.set({})` on a label is about 7,400 instructions: 1,000 for the call and the two looks at whether the widget is there, 4,700 for the 25 keys and 1,600 for `apply_props()` with nothing to apply. The time depends as much on where the code is, because it runs from flash through a cache, and well over half of the call is the wait for it. Four builds that differ by nothing but where the linker put things took from 0.11 to 0.17 ms. So compare instructions, which the chip counts (`xtensa_perfmon_init()`), or the times of several builds.

Wrapping is `wrap_widget()`: a new object of the widget class with the `lv_obj_t*` stored as its opaque pointer. The class has **no finalizer**, deliberately, which is the subject of the ownership section below.

## Anatomy of an event, C into JavaScript

```
finger on glass
  └─ lv_touch_cb                 (indev read cb, polls AXS5106L over I2C)
      └─ LVGL hit-tests, sends LV_EVENT_CLICKED to the widget
          └─ event_trampoline    (user_data = EventHub*, one per widget)
              ├─ find the bindings for this event
              ├─ lv_indev_active() non-null → read the point
              └─ JS_Call(binding->fn, [widget, x, y])
                  └─ script's handler runs
```

`.on(name, fn)` allocates an `EventBinding` holding a duped reference to the function and to the widget wrapper, and appends it to the widget's `EventHub`, which keeps the widget's handlers in the order they were added. The hub is what LVGL knows about: the first `.on()` registers **one** LVGL callback for it, `event_trampoline` for every event, and later ones register nothing. The trampoline runs the bindings that match, and on `LV_EVENT_DELETE` releases them all, which is the ownership mechanism described next. Why it is one callback and not one per handler is under [Handlers that delete what LVGL is working on](#handlers-that-delete-what-lvgl-is-working-on).

Arguments are shaped by whether an input device is mid-dispatch. When `lv_indev_active()` returns a device, the handler receives `(widget, x, y)` in screen coordinates, which is what the Touch tab uses to put a dot under the finger, combined with `.bounds()` to convert into a container's content area. Otherwise it receives only `(widget)`, except that a `"release"` always comes with [the last place of the finger that lifted](#a-press-that-a-script-ends). The test is the device and not the event, so `x, y` mean "where the finger is right now", which need not be on the widget: a textarea's change event carries the place of the key that typed.

Exceptions never propagate into C. `js_call_reporting()` prints the message and stack to serial and continues, so a broken handler produces a stream of complaints rather than a dead board. This was verified on hardware by arming a timer whose callback always throws.

### Promises that nothing handles

A `throw` in an `async` function never gets to C: it becomes the reason of a promise. `JS_SetHostPromiseRejectionTracker()` gives the engine a function to call when a promise is rejected that has no handler, with `is_handled` false, and when such a promise gets its first one after all, with `is_handled` true. (A promise that had one when it was rejected is never mentioned.) The second call often comes only some jobs after the first, so neither is the moment to say anything. `note_rejection()` keeps the promise and lets go of it at the second call, and `jsvm_pump()` says what is left once the jobs are through, which is when Node and browsers look too. quickjs-libc, whose event loop is not vendored, does the same and then ends the process. Here the script goes on, as it does after a callback that throws, and `report_error()` prints both.

- **The tracker runs no script and allocates nothing**, because the engine is in the middle of settling the promise. It has an array of 32 promises. What does not fit is only counted, since a script can reject thousands in one call and each can hold an `Error` with its stack. When a promise that is not in the array gets a handler, it was either one of those or one that was said in an earlier pass. The count goes down either way, so it can be too low. It is taken before the reasons are read, so it is one too high for each counted promise that a reason's text handles. Nothing is said with its reason that was handled in time.
- **Putting a reason into words is script**, so `report_rejections()` has a `JsvmScriptCall`, one for all of them. A `toString()` that never returns ends the script, as it does for an error that a callback throws. What a `toString()` rejects waits for the next pass, when its own jobs have run, so one that always rejects another gives a line a pass and holds up nothing. What it handles is taken off the list, `g_rejected_due` included, and is not said.
- **`run_exit_handlers()` says the last ones**, in the time of the handlers and before anything is taken down. No job of the script will run any more, so what is waiting then is what nobody handled. That covers a promise that an exit handler rejects, a script that threw while it was evaluated, and one that was ended: there it is often the only word of where a promise's executor hung. What is rejected in the course of that is let go without a word.

A late handler gets no second line. Node prints a warning for one and browsers raise `rejectionhandled`, but both keep track of every rejected promise for that, and here that would be memory for as long as the script runs.

## Script that does not return

There is one task, so script that does not return takes the display, the touch panel, the serial port and the BOOT button with it. Every stretch of script that C starts is therefore inside a `JsvmScriptCall` (`jsvm_internal.h`), an object on the stack of the C function: `jsvm_call_reporting()` has one for each handler, timer and scan callback, `jsvm_start()` for the evaluation, `jsvm_pump()` for one turn of the job queue and for what it says of [rejected promises](#promises-that-nothing-handles), `jsvm_repl_line()` for a line, and the two poll timers of `bindings_wifi.cpp` for the results they build, since a setter on `Object.prototype` is script too. The outermost one has `kJsvmCallBudgetMs`, 5 seconds, and the ones inside it share that. Script that is already inside one and calls a binding needs no other, which is what keeps the converters and the makers out of this.

**What ends it.** `JS_SetInterruptHandler()` gives the engine a function to ask after every 10,000 calls or loop turns (`JS_INTERRUPT_COUNTER_INIT`), and as many steps of a regular expression. Once the time is up `is_overdue()` answers with an error that script cannot catch. The engine can: a `Promise` turns what its executor throws into a rejection, so a loop that makes promises whose executors never return would go on for ever. The function therefore also takes the stack limit down to nothing, after which any call throws, and a loop with no calls in it is ended by the next answer. The limit comes back when the outermost call is over, and for as long as `report_error()` puts the error into words, whose `toString()` can hang as well and has a limit of its own then, described below. Jobs that each queue the next can all be too short for the engine to ask, so `jsvm_pump()` looks at the clock between two jobs too.

**A loop of slow native calls** would get to its 10,000 far too late: with an `fs.read()` in each turn that is minutes. So the bindings that can take long ask `jsvm_in_time()` before they begin, which throws the same error once the time is up. `jsvm_arg_widget()` asks for everything that is done to a widget, and `PathArg::read()` in `bindings_fs.cpp` for every file. `test_wifi`, whose build has every module, finds each function that the layer registers and calls it when the time is up: one that does not ask fails the suite unless it has its reason there. The engine's own functions cannot be made to ask, but those that take long mostly work with large blocks of memory, so the allocator hooks look too. They are no answer for a binding that makes an object of a few numbers, because the engine takes small blocks from pages it has already, and the hooks do not hear of it. A hook cannot throw, since it is called in the middle of anything, but it can take the stack limit down, and the script's next call then fails. Both read the tick count, not `esp_timer_get_time()`, because a hook is called often. A native function that has begun is never cut short.

**An error that is thrown at the end of the time** is put into words after it, by `report_error()`. That takes memory, from the allocator that looks at the time, and can take script. With no time left the error would lose its message for being reported late, and with no limit an error whose `toString()` loops over `JSON.parse()` would keep the board until the engine asks, which is minutes. So `report_error()` moves both limits, the one for script and the one for native functions, to `kErrorTextMs` (250 ms) from where it begins if they would come sooner, and puts them back when the words are out. What goes on after that, an outer handler or the next exit handler, has the time it had before. An error that the limit itself threw has those 250 ms too, since a script can replace `Error.prototype.toString()`. So a call ends after 5.25 seconds at the latest, apart from a native function that was under way. The reason of a rejected promise is put into words in a call of its own and gets nothing extra.

**What is counted is one call from C**, and for promises one turn of the queue. Not one job: every step of an endless chain is short. Not the time since the last frame either: an event, a timer and the promises they lead to may each take seconds in one pass of `loop()`, and that is slow but gets there. The queue is run until it is empty, with nothing drawn before, so its turn is exactly as long as the board waits for it. Leaving the queue half done to draw a frame would let a chain go on for ever at no cost to the screen, but the component runtime renders in jobs, and a frame in between would show half of what it renders. Work that should let the screen through goes into [a timer](binding-api.md#timers-and-the-screen).

**A place without a `JsvmScriptCall`** gives its script no time at all. `is_overdue()` stops such a script the first time it is asked, and prints `[js] BUG: script was started outside of a JsvmScriptCall`. Script that does not get to 10,000 calls there is not noticed on the board, but it is in the host build, where every call from the layer to a function of the engine that can run script is checked, and fails the suite: `stubs/script_call_watch.cpp`.

**Out of memory in a promise** would be silent if the promise has a handler that says nothing, or if a `catch` does. The hooks note an allocation that failed, `report_error()` clears that when it is this error that it reports, and the outermost `JsvmScriptCall` prints a line if it is still set.

**Why 5 seconds.** It has to be longer than anything a working app does and short enough that somebody in front of a frozen panel is still there. Measured on the board, the longest call for each:

| What ran | Longest call |
|---|---|
| Evaluating a shipped app, first render included | 0.24 to 0.35 s |
| Anything else in one (`weather.js`, showing a forecast that has arrived) | 0.67 s |
| Parsing 235 KB of JSON, nearly the most that `fs.read()` returns | 0.85 s |
| Building that text | 1.9 s |
| Making labels until [LVGL's memory is full](#a-script-that-uses-up-lvgls-memory) | 2.3 s |
| An empty loop of 1,000,000 turns | 2.4 s |
| The longest of the three parts of `app/selftest.js` | 1.5 to 2.6 s, as fast as the card writes |

So 5 seconds are seven times what any shipped app needs, and nearly twice what the longest part of the selftest does. All three together take 4 to 5 seconds, so it has a `pause()` between the parts, and a long check added there may need another. `app/ui-selftest.js` and `app/depth-probe.js` search for longer than that, so they pause for a frame between the steps.

**What is over then.** The whole script, except for a line over serial. It was cut off at an arbitrary point, no `finally` ran, and what looped once will loop again: letting a timer go on would give a panel that freezes for 5 seconds at a time. So the destructor of the outermost `JsvmScriptCall` sets `jsvm_script_ended()` and drops a pending launch, `allowed()` is false from then on, and nothing of the script is called again. An LVGL pass that is under way goes on, with every trampoline returning at once. Nothing is torn down there, because LVGL, and possibly the engine, is still on the stack. The exit handlers are the exception. They run as part of the `jsvm_stop()` that follows, since what a person had not saved yet is worth 2 more seconds, and state that a call left half-way is no different from what a handler that threw leaves. If they hang, their own time ends them. A script that was ended while it evaluated is a script that failed to evaluate: `jsvm_start()` returns false, and the handlers are dropped.

A line typed over serial ends without the script (`JsvmScriptCall call(false)`). The person who typed it is there, reads the error, and can `reload`.

**What comes next** is the supervisor's to say. `jsvm_app_service()` looks at `jsvm_script_ended()` before it reads serial, so that what was sent meanwhile finds a script that works, and `leaveEnded()` opens the launcher, or the built-in screen when it is the launcher that hung. Serial has `[app] a call did not return while /apps/x.js ran, opening the launcher`. What a person asked for during the hang goes first, except that BOOT is not allowed to lead back into a launcher that has just hung. `showNotice()` puts the reason on `lv_layer_top()` for 10 seconds, in a label that takes no touch. No script that failed is started again without somebody asking, and none of this writes to NVS. `runInsteadOf()` is the one place that says what follows a failure, whether the script hung, threw, was missing, had [LVGL fail under it](#when-lvgl-fails-all-the-same) or [crashed the board](#a-script-that-crashes-the-board): after the launcher the built-in screen, after anything else the launcher. The two kinds of failure can come together, and still end. LVGL fails under the pinned app and the launcher then hangs: the built-in screen. The pinned app hangs and LVGL fails under the launcher: after the restart the built-in screen, without trying the pinned app. Only what takes the board down has to be remembered over a restart, since a script that hangs is replaced without one. So a boot into a bad script needs no counter of failed boots: it costs 5 seconds, or 10 if the pinned app and the launcher both hang, and ends on a screen that works, each time. Clearing the pin would throw away a setting that a person made because of what may be one bad push, and they would not know it was gone.

**BOOT is looked at from inside, and only noted.** `jsvm_set_watch()` lets a host be called whenever the engine asks for the time, which the supervisor uses for `pollHomeButton()`. The core still knows no pin: the button is the one in `JsvmAppConfig`. A long-press that starts and ends within a slow call would otherwise be missed. It queues the launcher as it always does and does not cut the call short, because a script that is slow may be writing files, and one that hangs is ended within 5 seconds anyway. The serial port needs no such look. What arrives waits in the receive buffer, and `push.ps1` sends one line and waits for the answer before it sends more.

### Timers that are always due

The time is per call, and `lv_timer_handler()` makes many. It goes round its timers from the newest to the oldest, and starts over after a callback during which one was created or deleted, for fear that the next one it had in mind is gone. The display's refresh timer and the touch panel's are the oldest there are. So with stock LVGL a callback that makes a one-shot and then works for longer than its period starts a pass that never gets to them, although every call is short: the new timer is at the head and due when the pass starts over. Nothing else in `loop()` gets a turn either, serial included.

- **The layer does not make LVGL start over.** `jsvm_lv_timer_create()` puts LVGL's `timer_created` flag back as it was. That is safe, because LVGL has taken the next timer from its list before it calls one, and a new one goes in at the head, behind both. `jsvm_lv_timer_delete()` cannot do the same, because the timer may be the next one or the one that is running. During a pass it pauses the timer and links it into `g_over`, and `end_timer_pass()` deletes it once LVGL is through. So a pass goes down the list once and ends. This holds for whoever calls script in that pass, a `"pressing"` handler that LVGL runs from the touch panel's timer included, and the polls of `wifi.scan()` and `fetch()` use the same two functions.
- **The callbacks share 100 ms a pass** (`kTimerShareMs`). Forty timers that are always due and take 30 ms each would otherwise keep the display waiting for more than a second. `has_turn()` lets no callback begin after that, and marks the timer ready, so it is still due in the next pass. LVGL always starts at the newest, so without more the oldest would never have a turn. Hence rounds: a timer that was called, or started, in this round is not called again before a pass has left none waiting.

100 ms is what a person takes for at once, and a frame more often than that would cost a busy app a good part of its time. `jsvm_pump()` ends a pass, after the jobs, so a host has to call it for timers to go on. What LVGL itself does with its timers is left alone: its animations have one, which it makes once.

## Handles and ownership

This is the part to understand before changing anything, because it is where a mistake costs memory corruption rather than a compile error.

**Every JSValue stored on the C side is duplicated once at store time and released at exactly one well-defined point.**

| Stored value | Acquired at | Released at |
|---|---|---|
| `EventBinding.fn`, `.widget` | `.on()`, duped | the widget's `LV_EVENT_DELETE`, or the `jsvm_stop()` sweep |
| `TimerBinding.fn` | `lv.timer()`, duped | the handle's finalizer |
| `TimerBinding.self`, the handle | `lv.timer()`, or `.restart()` of a timer that had ended, duped | `timer_end()`: from `.stop()`, after the callback of a one-shot or of a timer that stopped itself, or from `jsvm_stop()` |
| `ExitHandler.fn` | `sys.onExit()`, duped | after its one call in `jsvm_stop()`, by the function `sys.onExit()` returned, or by `drop_exit_handlers()` |
| `g_rejected[]`, the promises | the rejection tracker, duped | the tracker when a handler comes, `say_rejections()`, or `drop_rejections()` in `jsvm_stop()` |
| `g_scan.cb` | `wifi.scan()`, duped | scan completion, released *before* the callback runs, or `js_teardown_wifi()` |
| `g_fetch_resolve`, `g_fetch_reject` | `fetch()`, owned outright: `JS_NewPromiseCapability` hands back references rather than borrowing them, so there is nothing to dup | the settle in `fetch_poll_timer()`, released *before* settling, or `js_teardown_wifi()` |

Two QuickJS classes exist. `LvWidget` stores an `lv_obj_t*` and `LvTimer` stores a `TimerBinding*`. Only the second has a finalizer.

For widgets, LVGL owns the tree; the JS object is a **weak reference**. Wrappers are cheap and duplicable (`lv.screen()` called twice yields two objects pointing at one widget), so a finalizer that deleted the widget would be wrong.

For timers, the handle owns the binding, callback included, so that `.restart()` can start a timer that was stopped or has fired. While the LVGL timer exists the C side holds a reference to the handle, which keeps a timer alive that no script can reach. `timer_end()` deletes the LVGL timer, clears the pointer to it, which is what makes a later `.stop()` do nothing, and lets that reference go. The finalizer then frees the callback and the binding, at once if nobody else has the handle. A callback that refers to its own handle makes a cycle, which reference counting cannot free, so the class also has a `gc_mark` hook that shows the engine's collector the callback, and the binding is allocated from the engine's heap, whose growth is what makes the collector run.

LVGL has one-shots of its own (`lv_timer_set_repeat_count()`), and the layer does not use them. LVGL deletes a timer that has run out as soon as its callback returns, but not if any timer was deleted during that callback: then the timer stays, and is deleted without a call when its period has passed again. The layer deletes the timer itself instead, in the trampoline once the callback has returned, so there is one point at which it goes. A timer that restarts itself keeps its LVGL timer. How a callback that makes or ends timers is kept from [holding up the display](#timers-that-are-always-due) is another matter.

### Re-entrancy: trampolines must hold their own references

A callback is allowed to destroy the binding that invoked it. A click handler calling `lv.screen().clean()` deletes the very widget being dispatched, which frees the binding, and with it the `JSValue`s the trampoline is mid-call on.

`JS_Call` **borrows** its function and arguments; it neither consumes nor retains a reference (that is what the separate `JS_CallFree` is for). So releasing the last reference to a function while it is executing frees the closure underneath the interpreter. On hardware this presents as a `LoadProhibited` panic, not a clean error.

The event trampoline therefore dups what it passes in, calls, then frees. The timer trampoline puts the end off instead: `.stop()` from the timer's own callback only notes that it was asked, and `timer_end()` runs when the callback has returned. `wifi_poll_timer()` shows the same shape for a different reason: it releases the scan slot before invoking the callback, so the callback may start a new scan, and holds the function alive across the call by hand.

The intrusive lists (`g_hubs`, `g_timers`) exist because `LV_EVENT_DELETE` does not cover everything. `lv_obj_clean(screen)` deletes the screen's *children*, so a binding attached to the screen object itself never receives `LV_EVENT_DELETE`. The lists let teardown find those stragglers.

### Stale widget handles

Because wrappers are weak, a handle whose widget has been deleted points at freed memory. `.clean()` deletes children, so holding a handle to a child across a `.clean()` of its container reaches that state within a single script run. (Across a reload the question does not arise, since teardown destroys the context holding every handle.)

Left unchecked this had the worst failure mode available: writing through a stale handle **silently succeeded**, corrupting the heap with no crash and no error, confirmed on hardware. So `jsvm_arg_widget()`, which every binding call goes through to unwrap its subject, now validates with `lv_obj_is_valid()` and throws a JS `TypeError: widget has been deleted` instead. Scripts can catch that; freed memory they cannot.

The check is affordable because of what `lv_obj_is_valid()` does: it walks the screen tree comparing pointers and never dereferences the candidate, which is both why it is safe on an already-freed pointer and why it costs only a few hundred comparisons on a UI this size. Measured frame rate is unchanged.

### Script that runs while arguments are converted

A validated pointer is good only until script runs again, and a binding can run script without calling a handler. Reading a property runs a getter or a Proxy's trap. Converting a value to a number or a string runs its `valueOf()` or `toString()`. A conversion that fails builds an `Error`, which runs `Error.prepareStackTrace` if the script has set one, and so does every `JS_Throw*()`. Any of these may delete the widget the binding was called on, delete or clean an ancestor, call the same binding again, or throw. Of what the bindings use, only `JS_ToBool()`, the `JS_Is*()` tests and `JS_GetOpaque2()` on a widget never run script.

So **a binding converts everything it was given to C values first, looks the widget up last, and runs no script between that and the end of its work.** The other order, checking the handle again after each conversion, is also safe, but has to be remembered at each new conversion.

- **Props.** `read_props()` is given a `JSContext` and a widget class, and no widget. `apply_props()` is given the widget and no `JSContext`. So neither can do the other's part, and a prop added to them is safe without its author thinking about it. A `Props` is a few hundred bytes, and it is not on the stack: script runs on top of it while it is filled, which at the bottom of [a deep component tree](ui-runtime.md#how-deep-a-tree-can-nest) is where the stack is shortest. The script that a conversion runs can make such a call again, which then ends before the outer one goes on. So the outermost call uses one place that is always there, 372 bytes of internal RAM, and only a call made inside another takes its own from the engine's heap (`HeldProps`). Without memory for it the inner call throws before it has read anything. `options` allocates as well, for its text.
- **Methods** convert into locals and then call `jsvm_arg_widget()`. How `.set()` and `.value()` convert depends on the kind of widget, so they ask `jsvm_arg_class()` for that first. It returns a class, which is constant data, rather than a pointer that could go stale. They hand it to `jsvm_arg_widget()` afterwards, which refuses a widget of any other class: script that deleted the widget may have made another at the same address. One of the same class at that address is not told apart, and is a live widget the values fit.
- **Makers** read the props before they create anything, so a throw leaves no widget behind.
- **State that is not a widget** follows the same rule. `fetch()` converts its URL before it checks that no request is in flight, since the conversion can start one. `wifi.save()` has both strings before it stores either. `options` converts each item once and grows its buffer, because an item measured by one conversion and copied by another can come back longer. `fs.write()` opens the file after both conversions. `sys.launch()` only records a name, so calling it from a conversion does nothing to the call under way.

An exception from a conversion is passed on, and since nothing has been applied by then there is nothing to undo. `console.log()` drops it instead and prints `(unprintable)`: a diagnostic should not be what stops an app, and the component runtime prints what a component threw from the middle of a render. Only the error that ends the script gets out. Whoever drops an exception also takes it from the engine, with `JS_GetException()`: a function that returns a value while one is pending leaves the engine in a state it promises nothing for. An object or an array that a binding fills for script is filled through a `JsvmFill` (`jsvm_internal.h`), since a setter on `Object.prototype` can throw and memory can run out. The first property that cannot be set ends the filling, and the call ends with that exception. No other setter runs, because one that calls `lv.size()` in a `try` would catch the exception that is pending, and the call it belongs to would return as if nothing had happened.

Handing an object back can run script too, because setting a property finds a setter the script put on `Object.prototype`. That is harmless where it happens (`.bounds()`, `sys.info()`, the results of `fs.list()`, a scan and a fetch), because each has its numbers by then and touches no widget afterwards.

`test_reentrancy` in the [host build](host-test.md) tries all of this. It finds the props by asking the firmware which keys it reads, so a new one is covered as it is added, and it fails when a widget method or an `lv`, `sys` or `fs` function appears that it has no case for.

### Pointers LVGL keeps from one widget to another

Validating handles protects what a script passes in, not what LVGL has already stored. LVGL 9.5 has two such pointers this layer can reach and LVGL itself never clears:

- **A keyboard's textarea.** `lv_keyboard_set_textarea()` stores it, and every key press and the next `lv_keyboard_set_textarea()` go through it. Every textarea therefore gets an `LV_EVENT_DELETE` hook when it is made, which detaches each keyboard that points at it. It finds them in a list of all keyboards, linked through their `user_data`, and a hook on each keyboard takes it off that list when it is deleted. LVGL frees both hooks with the widgets they sit on and neither holds a `JSValue`, so teardown needs no step for them.
- **A textarea's label.** The label that draws the text is an ordinary child, so `lv_obj_clean()` on the textarea would delete it and leave the textarea using it. `.clean()` refuses a textarea instead. It refuses a roller and a tabview too: LVGL looks up their label, bar and pages by child index rather than by pointer, so losing those is a NULL assert, which [restarts the board](#when-lvgl-fails-all-the-same), rather than a dangling pointer. Adding to those children is the other half of the hazard. A widget a script moved to the front of a roller with `.index(0)` is what `lv_roller_set_options()` takes for the label and writes through, past the end of its allocation if it is not a label. In a tabview it would be taken for the tab bar, and the next tab would go inside it. In a textarea it is only in the way, but there too the children are not the script's to manage, `.clean()` being refused. So a maker refuses the same three kinds as a parent, from the one table (`kMadeOfParts[]` in `bindings_lv.cpp`), and with nothing of the script's in there `.index()` needs no rule of its own.

A dropdown and its list also point at each other, but LVGL clears that pair itself: the list's destructor nulls the dropdown's pointer and the dropdown's deletes the list. What it does not clear is the text between them. The list is a label that `lv_dropdown_open()` points at the dropdown's own copy of the options (`lv_label_set_text_static()`), and closing only hides it. `lv_dropdown_set_options()` frees that copy, after which a list that is open, or has ever been, reads freed memory as soon as it is drawn, scrolled to a selection or given a new style by its screen. So `dropdown_set_options()` in `bindings_lv.cpp` points the label at an empty string first, and gives an open list its new text by calling `lv_dropdown_open()` again. That is the only text the layer leaves LVGL borrowing: every other string a script passes is copied by the setter that takes it. A binding that hands one widget to another has to answer the same question: who clears the pointer when the widget it names is deleted first.

### A press that a script ends

`LV_OBJ_FLAG_CLICKABLE`, `LV_OBJ_FLAG_HIDDEN` and `LV_OBJ_FLAG_SCROLLABLE` only decide what a new touch lands on. LVGL keeps the widget under a finger in the input device (`act_obj`, and `scroll_obj` for what it scrolls) and goes on sending it events whatever its flags say by then. So `apply_props()` finishes with `end_presses()`, the one place that decides whether what was just set takes a finger off, for every kind of widget, and `end_press()` does what LVGL does when the widget is deleted: `lv_indev_wait_release()`, so that the finger is ignored until it lifts, and `lv_indev_reset()`, so that LVGL forgets the widget now.

`LV_STATE_DISABLED` keeps LVGL from sending a widget what a finger does, and not from scrolling it. So `set_disabled()` also sets the directions that it can be scrolled in to none, and back to all of them. Nothing else in the layer uses those, which leaves `LV_OBJ_FLAG_SCROLLABLE` to the script's `scroll` alone: the two can be set in any order, with nothing to remember.

`lv_indev_wait_release()` alone is not enough. The press then lasts until the finger lifts, when LVGL sends `LV_EVENT_PRESS_LOST`, and a slider and a roller handle that like a release: they move to where the finger is and raise `"change"`. So `end_press()` sends that event itself, muted, for the cleaning up that the kinds do on it, and puts the value back. It also settles what the finger was scrolling, since the end of a scroll is otherwise part of the lift. In a handler of the release itself the finger is up already and only `"click"` is to come, which the reset calls off. Waiting for a release there could swallow a touch that follows at once, so that part is left out.

LVGL raises a slider's or an arc's `"change"` while it handles the event that a script hears as `"pressing"`, so a press that a `"change"` handler ends has one more on its way. `event_trampoline()` drops it, by asking the input device whether it is waiting for a release.

A script still hears [one `"release"` for each `"press"`](binding-api.md#one-release-for-each-press), and LVGL has no event that means that. It raises `LV_EVENT_RELEASED` on the widget the finger is on when it lifts. After an ended press that is none, and after a slide from the screen object onto a widget it is that widget and not the screen. `LV_EVENT_PRESS_LOST` is no help: `end_press()` raises it in the middle of a script's own `.set()`, where a handler could delete what is being worked on, and the finger is still down; a scroll does not raise it at all. So `event_trampoline()` remembers which widget heard a `"press"` and from which input device, and passes `LV_EVENT_RELEASED` on for that widget only. If the device reports the finger up and that has not happened, `jsvm_pump()` runs the handlers itself, right after the `lv_timer_handler()` call that read it. Deleting the widget forgets the press. One case is left for the next `"press"`: LVGL can read the panel twice in one `lv_timer_handler()` call when a script has kept it waiting, so a finger may be down again before `jsvm_pump()` looks. The old press is then ended first if the new one is on a widget that has handlers, and otherwise when that finger lifts, with the place of that one. For the same reason the layer keeps the last place of the finger itself, from each event of the press and each `jsvm_pump()` until the lift: LVGL has only the newest one, and none once the device is gone. An event that LVGL passes on from a child to its parent (`LV_OBJ_FLAG_EVENT_BUBBLE`, which no prop sets) counts as no press on the parent, so it does not end the child's.

### A finger that a program moves

The [`touch` commands](build-and-deploy.md#a-finger-from-the-pc) make no events. `virtual_touch.cpp` gives LVGL a second pointer device and answers when LVGL reads it, so clicks, long presses, scrolls and what a slider does with a drag are LVGL's work, as for the panel. The gesture moves on in the read callback alone. However long a script has kept LVGL waiting, it sees a finger come down, sees it at the end of its way, and sees it lift, in that order. The device's timer is paused while there is nothing to read.

LVGL would let the two devices press at the same time. Little else would: `g_pressed` in `jsvm_core.cpp` is one widget, and a slider or a roller keeps the state of one drag. So there is one finger at a time, and a person's comes first:

- **A command is refused while another pointer is pressed**, and the first read looks again.
- **A callback on the other devices ends the gesture under way.** LVGL raises `LV_EVENT_PRESSED` on the device before it does on the widget, so the old press is over, its `"release"` included, before the new one reaches a script. It ends as [a press that a script ends](#a-press-that-a-script-ends) does, through `end_press()`. LVGL raises no such event for a press on nothing, or on something disabled, so `jsvm_touch_service()` looks at the state of the other devices as well.
- **What was pressed last is handed over.** LVGL keeps `last_pressed` for each device and takes the focus from that widget when the same device presses another, which is what closes a dropdown's list. Without the handover a list that one finger opened would stay open under the other.

After `end_press()` LVGL ignores the device until it has read it as released, so the next read says that whatever is asked for by then. Before another script starts, `startScript()` stops the gesture, or its finger would come down on a widget of the next app.

### Handlers that delete what LVGL is working on

LVGL mostly covers this itself. Deleting an object marks every event in flight on it, `lv_obj_send_event()` then returns `LV_RESULT_INVALID`, and the button matrix, the pointer device and the keyboard's handler stop there. Three places go back to the widget regardless, and the layer keeps a script's handlers out of each until LVGL is done with it. In a fourth the deletion itself is what goes wrong, whoever asks for it. With those seen to, any handler may delete its own widget or an ancestor on the spot:

- **The enter key.** `lv_keyboard_def_event_cb()` types the newline and then reads the keyboard's textarea again, with either possibly gone. `keyboard_key_cb()` replaces it on every keyboard, types that newline itself as its last act, and passes every other key on.
- **A dropdown opening and closing.** `lv_dropdown_open()` raises `"ready"` before it has filled and placed the list, and the code that calls `lv_dropdown_close()` when a row or the dropdown is tapped reads the dropdown after its `"cancel"`. LVGL also closes the list, and raises that event, each time the dropdown loses the focus, whether or not the list is open.
- **Letting go of a slider.** `lv_slider_event()` ignores the result when the release itself moves the knob, which every tap does, so the `"change"` it raises is followed by writes to the slider.
- **A textarea that a finger is scrolling.** `lv_obj_delete()` deletes the children first and only then takes the finger off the widget, which ends its pressed and scrolled states. A state that changes the style makes a textarea look for its cursor in the label, which has just been freed. `textarea_deleted_cb()` takes the finger off before that.

The dropdown and the slider share one callback, `postpone_event_cb()`, that every dropdown and slider has from the start. It stops the early event, notes it in the widget's `user_data`, and raises it again from the event LVGL was handling at the time (the release, the loss of focus, or the `"change"` that follows a picked row). A widget's callbacks run after LVGL's own handler for the event, so nothing of LVGL's is left to touch the widget. For a dropdown it also keeps whose list is open, in `g_open`, and drops a `"cancel"` of any other, so a script hears of a list that closes only if one was open. The order a script hears is the same as LVGL's: `"cancel"` before `"change"`, and both before `"release"` and `"click"`. A `"release"` handler itself needs no such care, since it runs after LVGL's own handler for the event, and the input device stops when the widget is gone.

LVGL also has to survive a handler that **adds a callback and then deletes the widget**, and there it does not. `lv_event_send()` copies the header of the widget's callback array before it calls anything, and when the widget has been deleted meanwhile it frees the array through that copy. An `lv_obj_add_event_cb()` on the same widget in between can reallocate the array, after which the copy points at freed memory. So no binding adds or removes an LVGL callback on a widget that may be mid-dispatch. `.on()` appends to the `EventHub`, and what a textarea, a tabview, a keyboard, a dropdown, a slider, a roller, an arc, a spinner or a chart needs is registered by `js_lv_make()`. The first `.on()` on a widget still registers the hub, which is safe because a widget with no handler is not being dispatched to when a script runs. The one exception is a keyboard, whose key press runs the field's handlers, so `js_lv_make()` calls `jsvm_prepare_events()` on it.

LVGL raises `LV_EVENT_VALUE_CHANGED` for two things that are not a person's doing, and the layer [keeps both from scripts](binding-api.md#who-raises-change), which also keeps handlers out of places where LVGL could not stand them. `lv_textarea_set_text()` raises `LV_EVENT_VALUE_CHANGED`, once more for each character when there is a `maxLength`, with more to do to the widget afterwards; a callback that every textarea has from the start stops the event while the layer sets the text. And a tabview works its tab out again from how far its pages are scrolled, each time a scroll of them ends. A resize ends one, inside `lv_obj_update_layout()`, when the pages have their new width and not yet their new place, so LVGL would pick another tab, raise the event for it in the middle of walking the widget tree, and [divide by the width of the pages](#sizes-that-lvgl-divides-by). `tabview_scrolled_cb()`, on the container of the pages, lets through only the end of a scroll that a finger made, and for the others clears the state that marks the pages as being scrolled, as LVGL would have. The tab is then only ever changed by a tap, a swipe, `value` and `tab_delete()`, and LVGL scrolls to the page of the tab it has after every new size.

### Sizes that LVGL divides by

LVGL 9.5.0 divides by the size or the range of some widgets without asking whether it is zero. That raises an exception on the ESP32-S3, so the board resets.

| Widget | When | Divides by |
|---|---|---|
| tabview | a scroll of its pages ends, which a resize does too | the width of the pages |
| arc, and a spinner that is `clickable` | a finger moves on it | its radius, and its range |
| slider | a finger is on it, or lifts | its length less the padding |
| chart | a finger comes down on it | the width inside its padding |

A chart that has less than no room, because its padding is larger than it is, also takes the negative size for a huge one while it draws, and can write past the end of its buffer: five points and a padding of just over half the width panic the board.

The props are the wrong place to catch these. A width can come out as zero from the parent, the padding, a percentage or a flex row, for a widget whose own props never change, and LVGL may work it out long after the script has run. So the check is on the widget's own LVGL events, right before LVGL uses the size: `tabview_scrolled_cb()` for a tabview, and `before_lvgl_cb()` with `after_lvgl_cb()` for the rest. Those two take away what LVGL would work with, the finger or the chart's line and grid, for the length of its own handling of that one event, so a script's handlers still hear the press. (They also stand in for LVGL's arithmetic in two places [below](#ranges-that-lvgl-multiplies-by).) A chart's point count is held to between 1 and `kMaxChartPoints` where the prop is applied, since only that prop sets it. The upper end is there because LVGL has [no answer to a heap](#a-script-that-uses-up-lvgls-memory) that cannot hold the points, and on a 32-bit chip a count of 2³⁰ makes the size it asks for come round to zero, neither of which the host build can show. `test_degenerate` in the [host build](host-test.md) looks for the next one.

### Radii that LVGL cannot cut

LVGL 9.5.0 cuts a round corner with a table that it works out for the radius (`circ_calc_aa4()`). For 922 and most radii above that the two halves of its circle do not meet where it looks for them, so it never gets to the end of the table and writes on past its buffer, without a limit. 921 is the largest radius with none below it that does this. LVGL 9.6.0 has a fix for it.

A radius is no prop to be held to that, or not only: it is half of a slider's height, an arc's width or an LED's, which come out of a percentage or a layout, and one widget is drawn with several. So the check is where all of them come together. LVGL makes a draw task for everything it draws and asks the renderer about each before any is drawn, and `guard_lvgl()` puts `sw_evaluate_cb()` in front of the software renderer's answer. It knows that renderer by its name, `SW` or one that starts with it, and on a board where LVGL has none it says so on serial once. The five kinds of task that lead to such a table are a fill, a border, a shadow, an arc and the mask that clips a bar. `hold_radius()` lowers the radius in the task's own copy of its settings, or takes the task for finished where lowering it would draw something else (an arc and the shadow), which is [said on serial](#drawing-without-the-memory-for-it). A shadow is held to far less than 921, because it takes two bytes for each pixel of a square of its radius and blur: `kMaxShadowCorner` keeps that under 32 KB, which fits in what [the check for memory](#a-script-that-uses-up-lvgls-memory) leaves in one piece. Images have a radius too (`clip_radius`), which no binding sets. One below 0 comes from nowhere but the prop, and is held to 0 there: LVGL draws the middle of such a shape past its ends, and takes the radius from a place on the screen in 32 bits.

### Drawing without the memory for it

Besides its widgets LVGL's heap has to hold what one frame needs, and some of that follows from a size that comes out of a layout. LVGL answers a lack of it badly: for a layer it tries again for ever, and for most other things it goes on with a null pointer. `guard_lvgl()` has two more hooks for that, in front of the software renderer's `event_cb` and `dispatch_cb`.

**The filled part of a bar or a slider** is drawn in a layer where it is less round than the whole, as it is while it is short. LVGL makes that layer as large as the filled part, at 4 bytes a pixel: 288 KB for a bar of 600 x 600 at 20 of 100. `cut_bar_layer()` makes it as large as what is drawn of it instead, when LVGL has just created it and not yet asked for its memory. LVGL draws the screen in strips of 40 lines, so that is 27.5 KB at most on this board. Nothing looks different, and `a_bar_looks_the_same_with_less_of_its_layer()` in `test_degenerate` compares each pixel with the whole layer's. `place_cut_layer()` then puts it where it belongs, since the bar places it by the size it had.

**Everything else is looked at right before it is drawn.** `sw_dispatch_cb()` works out what the next task takes (`bytes_to_draw()`: the table for its round corners, a shadow, the ends of an arc, the letters of a text, the layer it is in if that has none yet) and asks LVGL's heap for a block of that size. If there is none, the task counts as done and nothing of it is drawn. This is what happens to lists with round corners that fill one another: each has a layer of about 9 KB for its corners, and they are all there at the same time, so no limit for one of them would do. What is missing then is the content of the innermost ones in the strips at their top and bottom that the corners take up. The layer is there again as soon as there is memory for it.

What is left out, here and for a radius, is said on serial once for each script, `[js] LVGL cannot draw a layer of 320 x 7 pixels, so it is left out`, and once more for a text, a shadow or a round shape. On the board 31 such lists were drawn whole with nothing else there and 32 not, and with half of the heap taken 16. (With their border they get smaller at each level, and 48 were drawn.) The round ends of an arc take a square of memory as wide as its line, and losing them would show, so `arcWidth` is held to 100 as well.

### Layouts that never settle

`lv_obj_update_layout()` goes on for as long as laying out the screen changes something, and that is inside one call, where neither the limit on [a script that does not return](#script-that-does-not-return) nor anything else can stop it. A child with a size in percent in a parent as large as its content can keep it going. LVGL has a rule for that, by which such a child is left out when the parent's size is worked out, and it does not hold in two places:

- **A flex layout** adds up its children with those in percent, so the parent grows by what the child has just grown by. `flex_min_size_cb()` stands in front of flex's own `get_min_size_cb`, which is the one function LVGL asks for the size of a parent with flex. If a child has a size in percent there, it works the size out from the others only, and from nothing that depends on the result, so it comes to the same in every pass. Without such a child LVGL's own answer is used.
- **A size in percent that comes to exactly the least size**, which is 0 until it is set, is taken by LVGL for a fixed one. A child with `w: "50%"` and `x: 10` alone in a box is then 0 wide, which counts, so the box is 10 wide, so the child is 5 and does not count, and so on. `set_size()` gives a widget with a size in percent a least size of `0%`, which is the same size and still a percentage. It does so together with the size and not once all props are set, because a textarea lays out the screen from inside a setter, and takes it off again after a size that is no percentage, which would be left out as well if it came to 0. So a new binding that sets a size goes through it.

Neither asks what the props were, so a size given later, on either side, or by a class of LVGL's own (a list row is `100%` wide) is covered as well. LVGL 9.6 gives up after 100 passes, with whatever size it has then.

### Ranges that LVGL multiplies by

LVGL also multiplies by the range, in 32 bits: a slider's and a bar's by a length or a finger's place in pixels, an arc's by up to 360 degrees. That does not reset the board, but the product comes round to a number that has nothing to do with the value, which draws the knob somewhere else and, under a finger, becomes the value. Here the prop is the right place, since the range is only ever set there: `set_held_range()` holds its span to `kMaxRangeSpan`, which leaves room for 536 pixels. [What a script sees of that](binding-api.md#how-wide-a-range-can-be) is that the second end comes nearer the first.

For a slider LVGL then adds the first end, before it cuts the value to the range. A finger 200 pixels off the end of a slider 3 pixels long is 67 times the range away, which is past 32 bits for a range that starts near their end. So `before_lvgl_cb()` moves the range of a slider to start at 0 while LVGL looks at the finger, and `after_lvgl_cb()` moves it back.

A chart's range is multiplied by its height, which only LVGL knows and which can change after the range is set, so no limit on the prop would be right: one that is safe for a tall chart would spoil a short one that is drawn correctly. When the width of the range times the height is over 2³¹ - 1, `before_lvgl_cb()` works out the pixel that each value comes to in 64 bits, and gives LVGL those for values and the height for a range while it draws. That is the same division LVGL makes, so the line is where it would be if LVGL had the bits. The pixels are in a buffer of 4 KB, one number for each of the `kMaxChartPoints` a chart can have, which is always there so that drawing cannot run out of memory for it.

A range may go down, with the larger end first. LVGL takes that as it is for a slider, a bar and a chart, but an arc holds its value to the first end from below and the second from above, which leaves only one value. `arc_set_range()` gives it the ends in order and LVGL's reverse mode, where the arc starts at the larger one.

LVGL marks an arc that has been given no value with -32768, and works out no angles for one that has it. An arc whose range includes that number can really be there, and would then keep the ring and the knob where the value before it had put them, for a finger to turn on from as well. What is drawn depends only on how far the value is into the range, so `arc_place_knob()` makes all three one higher while LVGL works the angles out, and puts them back. It runs after everything that can change the value, the range or the angles: a prop, `.value()`, and LVGL's own handling of a finger.

A border and a padding are added up rather than multiplied: LVGL takes both sides of each off the size of a widget to get the room inside, and makes a roller's height of its rows and two borders. Near the end of 32 bits those sums come round, and a roller then has a height in percent or below nothing. A wide border costs time before that. On round corners LVGL draws it line by line, those off the screen included, about 1.3 ms for every thousand on the board, and no limit on scripts reaches into that loop. This is so for every kind, and both numbers come from nowhere but the prop, so `apply_props()` holds them there, to `kMaxEdge`.

An arc's `rotation` and `angles` are not multiplied but counted down, 360 at a time: the first as it is set, which takes the board 0.2 s for 2147483647, and the others in every frame. `within_turns()` takes the whole turns off before LVGL gets them.

### A finger past the end of an arc or a list

LVGL 9.5.0 handles a finger that leaves the end of something in three places in a way that no script could make up for, since the wrong value is what the script hears.

**An arc's other end.** `lv_arc_event()` means a drag to stop at an end: it keeps which end the finger was nearer to, and compares the finger's new place with that. But `lv_arc_angle_within_bg_bounds()` has written the new one over it by then. So a finger that passes the point where a full circle begins, or comes out on the other side of a gap, is taken for one at the other end, and the arc turns all the way back to it. The layer keeps count itself. `arc_find_finger()`, from `before_lvgl_cb()`, follows how far along the ring the finger has gone, on past either end. While it is past one, LVGL does not get to see the finger, and `arc_turn_to_end()` turns the arc to that end, at LVGL's own speed and with a `"change"` for each step. [The API reference](binding-api.md#angles-and-values) says what counts as past an end.

**An arc's few values.** LVGL lets an arc turn by the time since its value last changed, and at either end it counts from zero again each time it looks, so that a finger that rests there does not save up a jump. If the turn for one look is less than half of the way to the next value, the arc never gets away. `arc_save_time()`, from `after_lvgl_cb()`, lets the time add up, but to no more than that half takes, so there is still no jump to save up.

**A dropdown's list.** `get_id_on_point()` divides how far below the first row the finger is by the height of a row and keeps the result without a sign, so a finger well above the list picks the last row. `list_released_cb()`, on the list from the start, stops a release above or below it before LVGL sees it. The list itself is placed at the left edge of its dropdown however wide it is, and one pixel too low when it exactly fits. As a child of the screen it then makes the screen scroll, and LVGL does not scroll that back when it hides the list. So the list gets a greatest width as LVGL opens it, `list_hold_on_screen()` moves it before the script hears `"ready"`, and `postpone_event_cb()` puts the screen back at the `"cancel"`.

### A list that is open without a finger

LVGL has a dropdown's list on the screen object and ties it to the dropdown in two ways: a tap opens it, and it closes when the dropdown loses the focus. That leaves two gaps, which `jsvm_follow_open_list()` fills once a pass, from `jsvm_pump()`.

**A dropdown that goes out of sight** tells its list nothing. `dropdown_in_sight()` cuts the dropdown's area down to that of everything it is in, and if nothing is left, or something is hidden, the list is closed. Once a pass is enough for whatever layout moves. What a script does in one call, hiding something, showing another tab or moving a widget among its siblings, looks by itself as well (`close_list_out_of_sight()`), so that `.isOpen()` is right when the call returns. What scrolling the screen does is taken out of it, since that moves the list too and is how a person gets to see the rest of one. With no list open this costs one comparison a pass. With one it is a walk up the dropdown's parents, and a layout that has mostly nothing to do.

**A list that a script opened** belongs to a dropdown that no finger pressed, so a touch beside it would take the focus from some other widget and leave the list open. So the dropdown takes the place of what each pointer pressed last, as [between two pointers](#a-finger-that-a-program-moves), and what had it is told that it lost the focus. That waits for the end of the pass, because `.open()` can be called from a handler that LVGL runs while it gives the focus to something else, after which it would write over what was set.

`dropdown_open()` and `dropdown_close()` end a press on the dropdown or its list first, through `end_press()`, because LVGL decides what a tap does when the finger lifts, by what is open then. They are muted like [everything a script does](binding-api.md#who-raises-change).

A handler that calls `sys.launch()` needs nothing here, since that only records a name.

## Teardown, and why the order is what it is

`jsvm_stop()` runs six steps, and each is where it is for a reason:

1. **Call the exit handlers**, which the script registered with [`sys.onExit()`](binding-api.md#when-the-app-is-left). They are script, so they run while everything they could touch is there, and nothing after them calls into the VM, so what they leave behind (a timer, a widget, a promise job) goes in the steps below. [How they are bounded](#exit-handlers) is a section of its own.
2. **Release the WiFi scan and the names of the props, then delete every JS timer.** The scan and the timers can re-enter the VM. Killing them first guarantees no callback fires into a half-dismantled world. The names are atoms that `bindings_lv.cpp` holds for `read_props()`. An exit handler may still set props, and nothing after the handlers does, so any place from here until the context is freed would do. Not after that: the atoms belong to the runtime, but `js_teardown_lv()` frees them through the context.
3. **`lv_obj_clean(lv_screen_active())`, then reset the screen itself.** The clean deletes the widget tree, which fires `LV_EVENT_DELETE` on every widget carrying a binding, which releases those bindings *while the context is still alive*. Freeing the context before this point would mean calling `JS_FreeValue` against a dead context. What the clean does *not* touch is the screen object, and `lv.screen().set(...)` writes local styles and flags directly onto it, so a background colour or a disabled scroll would otherwise show through the next app wherever that app does not set the same property. `lv_obj_remove_style_all()` plus `lv_theme_apply()` and the two flags a script can flip, `scroll` and `clickable`, put it back to what a freshly created screen has, and so does taking off the states that a touch leaves on it, focused and hovered. `hidden` is not among them, because the layer [ignores it on the screen](binding-api.md#the-screen): to show a widget again LVGL writes to the one it is in, and the screen is in none.
4. **Sweep whatever remains in `g_hubs`.** That is the screen object's own hub, with its bindings. Its LVGL callback is detached explicitly with `lv_obj_remove_event_cb_with_user_data` before the struct is freed, so LVGL cannot later dispatch through a dangling `user_data`.
5. **Take away every finger that is down, and stop what one has thrown.** LVGL has a finger on the widget it came down on, and the screen object is the same one for the next script. Left there, a finger that was on the bare screen would raise a `"click"` in a script that never heard its `"press"`. `jsvm_end_press()` ends the press in LVGL and has the device ignored until it lifts, as LVGL does by itself for a finger whose widget the clean deletes. (A finger is always on something: LVGL has a layer under the screen that takes what a screen with `clickable: false` does not.) It comes after the hubs because LVGL raises events for it, on the screen object or on the firmware's corner button, and none of those may reach the script. The [finger from the PC](build-and-deploy.md#a-finger-from-the-pc) is a device like any other here, and `startScript()` then also ends its gesture and says so. A finger that has lifted can have thrown the screen, and LVGL goes on scrolling it until the throw has run down, with an animation that belongs to the input device and not to the screen, so the clean does not end it. The next script could find its own screen moving. `lv_indev_reset()` has LVGL forget what the device scrolls. Anything else that glides is deleted by the clean, which ends it.
6. **Free the context, then the runtime, then zero the class IDs.** The IDs come from a per-runtime counter, so zeroing them makes the next `JS_NewClassID` allocate fresh rather than reuse another runtime's numbering.

Reload correctness was checked on hardware with five consecutive cycles: internal RAM was identical before and after, and PSRAM drifted 56 bytes total.

### Exit handlers

`jsvm_stop()` is the one place, because every way of leaving a script goes through it, `jsvm_start()` with another still up included, and because it is only ever called with no script on the stack: a switch is [queued and performed from `jsvm_app_service()`](#switching-apps). So a handler never runs in the middle of an event, a timer callback or a promise job, however the exit was asked for.

- **Each is taken off the list before it is called**, so it runs at most once. The list has the newest first. That order lets the component runtime register before the app does and still unmount after the app's own handlers, and it lets a handler that an effect registered, and that effect's cleanup takes back, run at all.
- **A deadline bounds them**, the same way as [any other call](#script-that-does-not-return), only that all of them together have 2 seconds, on top of the 5 of a call that was ended just before.
- **Nothing else goes on meanwhile.** The one task is busy with the handlers, so what arrives over serial waits in the [receive buffer](build-and-deploy.md#serial-commands--the-repl), and a burst that fills it is refused with a message, as at any other time.
- **A launch is refused while they run**, since `g_pending_launch` outlives the script and the request would be carried out against the next one.
- **`jsvm_start()` drops them when the evaluation threw or was ended**, before `runApp()` stops what is left of the script.

## Switching apps

A script cannot switch apps synchronously. `sys.launch()` would have to call `jsvm_stop()`, which destroys the `JSContext` while the calling function is still executing inside it — the same use-after-free class as the trampoline hazard above. So it only records a name. The host collects it with `jsvm_take_pending_launch()` at the end of `loop()`, after LVGL dispatch, the serial REPL, and the promise queue have all unwound, and performs the switch there. The corner button and the BOOT long-press feed the same queue rather than acting directly, for the same reason.

Every script the supervisor starts, the built-in fallback included, goes through `startScript()`, which sets the backlight to `cfg.backlight` and then calls `jsvm_start()`. `jsvm_stop()` does not reset the level itself, because what to put it back to is the board's choice and the core does not know it. It is set before the script evaluates, so that a level the script sets as it starts stands, and after the old one is torn down. LVGL has not drawn yet at that point, so between two apps that both dim the panel, the old app's last frame is briefly shown at the board's level.

The way back is deliberately not the app's responsibility. The firmware creates a button on `lv_layer_top()`, which is not a child of the active screen, so `jsvm_stop()`'s `lv_obj_clean(lv_screen_active())` cannot delete it and no script can reach it to break it. An app that draws over its whole screen, or throws while building, still leaves you a way out — and BOOT works even if touch has stopped responding.

## The corner button

The bottom-right corner is one slot holding at most one control, and `updateCornerButton()` decides which, from three inputs: what is running, whether a pin is set, and whether the running app wants a network the board has not got. It runs once per `loop()` and touches LVGL only when the answer changes, so nothing that causes a change has to remember to announce it.

| State | Shown when | Goes to |
| --- | --- | --- |
| Wi-Fi | `jsvm_network_setup_needed()`, and the Wi-Fi app is not already what's running | `cfg.wifi_app` |
| Back | a pin is set and something other than the pinned app is running | the pinned app |
| Home | no pin, and something other than the launcher is running | `cfg.launcher` |
| nothing | you are already where the button would take you | — |

Setup outranks navigation because it is the more actionable of the two and the harder one to reach by other means: a pinned board draws no back button while its app is running, so without the Wi-Fi state that corner is empty and the only route to network setup is a BOOT long-press nobody discovers. Ranking it above Home costs an unpinned user one extra tap through the launcher, which is a fair trade for a rule that reads the same on both kinds of board.

## Pinning one app

A pin is a single NVS string, written by `sys.pin()` or the `pin` serial command and read back by `jsvm_pinned_app()`. `bindings_sys.cpp` only remembers the preference; acting on it is the supervisor's job, and the separation still earns its keep — the `sys` module knows nothing about launchers or corner buttons, so a host that ignores the supervisor entirely can honour a pin however it likes. `jsvm_app.cpp` reads it in two places: `jsvm_app_begin()` boots the pinned script instead of `cfg.launcher`, and `updateCornerButton()` treats a pin as "the launcher is not part of this product", which both hides the button while the pinned app is running and redefines the way back as the pinned app rather than the launcher. The value is cached in RAM, so polling it every pass does not hit NVS.

Two properties are worth preserving if this changes. A pinned script that fails to load, hangs or [crashes the board](#a-script-that-crashes-the-board) still falls back to the launcher, so a bad pin cannot brick the panel. And the long-press deliberately ignores the pin: it is the only route back to the launcher once the corner button no longer offers one, and therefore the only way to unpin a board with nothing plugged into it. A board that sets `cfg.home_button_pin = -1` gives that guarantee up, which is a real choice rather than an omission.

What the firmware does *not* enforce is single-app operation. A pin changes the boot target and the corner, and nothing else: the launcher remains reachable and remains able to launch anything. So the two states the corner distinguishes are not two modes of the device, and the difference between a pinned board and an unpinned one is a default plus a hidden control, not a capability boundary. Worth knowing before adding anything that reads like a kiosk guarantee, because there is no mechanism here that would back one.

The rest of the pin's behaviour is not firmware at all, which is easy to miss when tracing it. `cornerBackTarget()` returns the pinned app rather than a history entry, so Back after tapping an app from the launcher goes to the pin instead of returning to the launcher: there is no navigation stack, by choice, since one screen of history would have to survive a VM teardown that deliberately destroys everything a script created. And retargeting a pin is a gesture in [`app/app.js`](../app/app.js), not a supervisor feature. `sys.pin()` overwrites unconditionally, and the launcher wires a row long-press straight to it, so which gestures manage a pin is a decision a replacement launcher gets to make differently.

## Knowing an app wants the network

`jsvm_network_setup_needed()` is true when the running script has called `fetch()` or `wifi.status()`, is not connected, and a person at the setup screen could do something about that. It is what the corner button's Wi-Fi state is gated on, and it exists so that a board pinned to a network app is not a dead end.

It decides about the button and nothing else. The radio does not wait for an app to show interest: this board's sketch turns it on in `setup()`, and `jsvm_app_begin()` calls `jsvm_wifi_autoconnect()` before the first script, whatever that script is. So an offline app on a board with a saved network runs with the radio on and connected, `sys.battery()` unavailable for the most part (GPIO12 is an ADC2 channel, which the Wi-Fi driver takes), and one request to a time server every 3 hours.

Interest is inferred from use rather than declared through an API such as `sys.needsWifi()`. A declaration is one more thing every app author has to remember, and forgetting it fails in exactly the confusing way the button is there to prevent; using the network, on the other hand, is not something an app that needs it can omit, nor something an app that doesn't need it does by accident. The cost is timing — the flag is set on the first call, not at load — which is invisible in practice because a network app asks about the radio in its opening lines.

`wifi.status()` counts alongside `fetch()` because the polite form of a network app checks before it fetches (`weather.js` does), so keying on a thrown `fetch()` alone would miss the apps that behave best. The flag is per-script: `js_teardown_wifi()` clears it, so interest never outlives the app that showed it.

The device-side half is not simply "is anything saved". Saved credentials that the access point rejects, or a saved network that has not been seen since the board moved, leave an app exactly as stuck as no credentials at all, and no amount of retrying gets there — `failure_needs_a_person()` sorts the reason codes the disconnect handler already records into the ones a person can fix and the ones only time can:

| Reason | Corner shows Wi-Fi | Why |
| --- | --- | --- |
| nothing saved | immediately | there is nothing to wait for |
| wrong password (auth fail, auth expire, 4-way timeout) | immediately | retyping is the only cure, and retrying is not it |
| network not found | after 6 attempts (≈ 64 s of backoff) | by then it is a board that moved or a router that was replaced, not one rebooting |
| lost the access point, association failed, early attempts | never | the supervisor's job; the app should say "offline" |
| connected | never | — |

The threshold matters in both directions. Too eager and a router reboot pushes a setup screen at someone who only had to wait; too patient and a board carried to a new house sits saying "offline" with no visible way to retarget it. The sixth attempt lands about 64 seconds in (`2+2+4+8+16+32`), which is longer than a reboot and shorter than anyone's patience. It is counted in attempts rather than seconds so that it tracks the retry schedule automatically if the backoff is ever retuned.

An active connection suppresses everything, which also covers a board that joined by some route other than `wifi.save()`.

What none of this covers is a deliberate switch between two working networks: the board has no signal for "I would like a different SSID", and the BOOT long-press is the right amount of friction for reconfiguring an appliance on purpose.

## A script that uses up LVGL's memory

LVGL allocates every widget, style and text from a heap of its own, and it takes what it needs to draw a frame from the same one. When an allocation there fails, it raises `LV_ASSERT_HANDLER`, goes on with a null pointer, or, for a layer, tries again for ever. None of these is an error that a binding could pass on, and most come up in the next frame, when no script is running that could be told. On the 48 KB that this board's `lv_conf.h` gave it, 90 buttons with a text, or a little over 200 labels, took the board down.

So a binding asks first. `jsvm_lvgl_room()` in `jsvm_core.cpp` is called before LVGL is changed and throws a `RangeError` when too little would be left:

| What the call does | Refused when less than this would be left |
|---|---|
| makes something: a maker, `.add()`, `.addTab()`, `lv.timer()` | half of the heap |
| changes something: `.set()`, `.on()`, `.value(text)` on a textarea, `.restart()` of a timer that is not running | a quarter of it |
| `.delete()`, `.clean()`, `.index()`, `.bounds()`, `.push()`, reading a value | never |

The two levels are there for the app that made all it could: it can still change what it has, and say that it is full. The last quarter is for drawing. LVGL draws one thing at a time here, so what a frame needs does not grow with the number of widgets, but with the size of the largest thing that needs memory of its own: a layer for each list with round corners that is inside another, and a shadow of a button or an LED, which takes two bytes for each pixel of a square of its radius and blur, and is [left out](#radii-that-lvgl-cannot-cut) where that is over 32 KB. The check also asks for an eighth of the heap in one piece, since a text, a layer and a shadow each need theirs whole. For a text it counts the bytes on top of that, as often as LVGL copies them: 8 times for a password and 32 times for the options of an infinite roller (`bytes_for()` in `bindings_lv.cpp`). A new prop that has LVGL keep something of the script's length has to be counted there.

The heap has two parts. The first `LV_MEM_SIZE` bytes are LVGL's own array in internal RAM. `grow_lvgl_heap()` adds `LV_MEM_POOL_EXPAND_SIZE` from PSRAM when the first script starts, and it stays. LVGL takes the smallest free block that fits, so a small app has all its widgets in internal RAM, and what comes after them goes to PSRAM. An app that fits in the 48 KB is as fast as with those alone: 190 labels, 60 buttons and 50 list rows each took as long to make and to draw, to within 5%. Past that, redrawing the whole screen took 73 ms with 80 rows in the list and 101 ms with 300. The size is a compromise. With 512 KB in PSRAM twice as many widgets fit, and a script that adds labels until the error came held the board for 10 s instead of 2.3, before the first frame.

A widget inside another has a second limit, because LVGL lays out and draws children by recursion on the task's stack. On this board 75 plain containers inside one another were drawn and 78 overflowed it. `jsvm_nesting_ok()` holds the depth to one level for each 768 bytes of what a script has of the stack, which comes to 49.

What that takes was measured on the board, with a build that paints the unused stack and reads back how much of it was touched. Each kind that can hold another was put inside itself down to the limit, tab pages and list rows as well, and then ten kinds at the bottom of 48 boxes and of 48 lists (label, keyboard, roller, dropdown, textarea, chart, arc, spinner, button, checkbox). Drawing took about 640 bytes a level whatever the kind, and at most 34.6 KB of the 48 in all, for sliders, bars and charts. Making and laying out took up to 7.2 KB, finding the widget under a finger 5 KB and deleting 4.2 KB. In that run kinds that shrink with each level (keyboard, tabs with a bar) were too small to be drawn after a few, so theirs is the figure for the levels that show. A finger's own events were not measured.

### When LVGL fails all the same

The check cannot know how much memory one widget will take to draw, so that is [looked at again at the draw](#drawing-without-the-memory-for-it). For what is left, which is any assert of LVGL's, the board's `lv_conf.h` has `LV_ASSERT_HANDLER` call `jsvm_lvgl_failed()`. It says on serial which script ran and restarts the board. `watch_draw_buffers()` sends a layer without memory there as well. What follows is the same as [after a crash](#a-script-that-crashes-the-board).

This covers what LVGL notices, an assert or a layer it could not allocate. In a few places LVGL writes through a pointer it has not checked, and running out there is a panic, which the next section is about.

### A script that crashes the board

No script should be able to, and one that does has found a bug in the firmware. The board restarts by itself, and would do so for ever if the script were the pinned app or the launcher. So the boot that follows leaves that script out.

**The record.** `jsvm_start()` writes down the path of the script before it makes the VM, and `jsvm_stop()` takes that back as its last step, in `RTC_NOINIT` memory (`g_record` in `jsvm_core.cpp`, 136 bytes). A restart leaves that memory alone, and writing to it costs nothing, where the same record in NVS would be a write to flash for each app that is opened. After the power was off it holds anything at all, and after a flash it may hold what another build put there, so it has a checksum (FNV-1a) and counts only if that is right. `jsvm_failed_script()` reads it first thing in `jsvm_app_begin()` and clears it there, so that a crash later in the boot is not held against the script.

**Which restarts count** is up to `esp_reset_reason()`, in `crash_of()`:

| The board restarted because of | The script that ran |
|---|---|
| a panic (`ESP_RST_PANIC`: a bad pointer, `abort()`), a watchdog (`ESP_RST_INT_WDT`, `ESP_RST_TASK_WDT`, `ESP_RST_WDT`), a CPU lockup (`ESP_RST_CPU_LOCKUP`) | is left out |
| `esp_restart()` in `jsvm_lvgl_failed()`, which notes in the record that it was the one | is left out |
| any other `esp_restart()`, the power, the RESET button, a flash, the USB port, a wake from deep sleep | starts as ever |
| a brownout (`ESP_RST_BROWNOUT`) | starts as ever |

Each of these was tried on the board with a build that has a function to crash it, but for a CPU lockup, `ESP_RST_WDT`, the power, the RESET button and deep sleep, and with a brownout only as the reason of an `esp_restart()`. An overflow of the stack by plain C calls came as the interrupt watchdog, because it runs over what the panic handler needs. A flash with a script running gives `ESP_RST_USB` and finds its record whole.

A brownout is a supply that is too weak, a battery near its end for instance. It comes under any script, though a bright screen and the radio bring it on, and leaving the script out would change what the board shows without mending anything. The board does not get far until the supply is back, and then it should show its app.

**One crash is enough, and it holds for one boot.** That is the rule for a script that hangs as well: nothing that failed is started again by itself, and the next restart, or a person, tries it again. A count of crashes would need a limit, and a time after which a crash no longer counts, and for the apps that it was for it would make the board restart several times in a row first. The price is paid by a pinned app that crashes once in a while. The board then shows the launcher, with the back arrow to the app, until somebody taps that or the board restarts.

**What runs then** is `runInsteadOf()` again. After the pinned app that is the launcher, and after the launcher the built-in screen, on a board with a pin as well, since a pinned app and a launcher that both fail would otherwise take turns for ever. So two restarts are the most before a screen that stays. After any other app the board starts as usual, because that does not lead back to it. The pin is never cleared. Serial has `[app] the board crashed (panic) while /apps/x.js ran, opening the launcher`, or `LVGL failed while ...`, and the 10 second notice on the screen is shown here as well. `sys.info()` has nothing about it.

**What this does not end** is a launcher or a pinned app that launches another app by itself, with no tap, when that other one crashes: the board starts as usual and comes back to it.

### A native function that hangs

Script that does not return [is ended](#script-that-does-not-return), but a native function that has begun cannot be, be it the engine's, LVGL's or the layer's. It holds the one task that does everything, so the board stands still. The chip's task watchdog ends that with a restart, whose reason is `ESP_RST_TASK_WDT`, and the record leaves the script out as after a panic. With a build that has an endless loop in C the board restarted 30 seconds after it began, and serial had `[app] the board crashed (task watchdog) while /app.js ran, using the built-in screen`.

The Arduino core starts that watchdog with 5 seconds, but it looks only at the idle task of core 0, and scripts run on core 1. So `watch_for_a_hang()` in `jsvm_core.cpp` adds the script to what it watches, from the moment `jsvm_start()` has written the record to the moment `jsvm_stop()` or a failed start clears it. What is added is a user of the watchdog and not the task, so a sketch can still call `enableLoopWDT()`, and the panic names the script.

**30 seconds without a feed is a hang** (`kJsvmHangMs`). It has to be longer than any piece of work that would have come to an end. These are the longest found on the board, in apps that do nothing but fill LVGL's memory:

| One stretch without a feed | Longest |
|---|---|
| layout of 760 labels on one spot, before the first of them is drawn | 9.2 s |
| layout of 914 round buttons | 7.9 s |
| layout of 250 flex rows with two labels each | 5.8 s |
| a label with 180,000 characters in a column 30 pixels wide | 5.5 s |
| a call into script, which ends after 5 s | 5.4 s |
| a block of 64 KB written to flash | 0.7 s |
| `fs.read()` of a file of 256 KB, the most it takes, from the card or from flash | 0.13 s |

A call can begin one more native function just before its 5 seconds are over, and a `.bounds()` then does a layout that is due, so 15 seconds are possible, half of the limit. In the selftests no stretch was longer than the 5 seconds of a script that hangs on purpose.

**It is fed between two pieces of work**, by `jsvm_feed_watchdog()`: once a pass in `jsvm_pump()`, before and after each outermost call into script and the exit handlers, and before the text of an error. What is long only by being much feeds it for each part: a block of 64 KB in `jsvm_write_file()` (a megabyte takes 9 s in flash), an entry in `fs.list()` and `ls`, a word of `console.log()` and a widget in `tree` (a write to a USB port that is open and that nobody reads waits up to 2 s), and a draw task in `sw_dispatch_cb()`. `fs.read()` needs no feed of its own, because it refuses a file over 256 KB. Nothing feeds it inside a layout, because [a layout that never settles](#layouts-that-never-settle) is one of the hangs it is there for. A feed belongs after a part that is done and never into a loop that waits.

**What it takes for a hang and is none** is a native function of the engine's that would come to an end after more than 30 seconds, since nothing can look at the time inside one or feed the watchdog there. `3n ** 600000n` is one. The script would have been ended for it anyway, as the call has only 5 seconds.

The chip has one timeout for everything that its watchdog looks at, so from the first script on the idle task of core 0 gets 30 seconds too. If the timeout cannot be set or nothing can be added, serial says `[js] no task watchdog: a native function that hangs will stop the board for good`, and the script runs without.

## Asynchronous work

There is no event loop in the usual sense. Two mechanisms cover what scripts need.

**Native async** follows the `wifi.scan` pattern: start the operation, create an `lv_timer` that polls for completion, and invoke the stored JS callback from that timer. Note the ordering inside `wifi_poll_timer()`: scan state is released *before* the callback is invoked (with the function reference held alive across the call), so the callback is free to start another scan immediately without tripping the "already scanning" guard.

**The time of day** needs none of that, because nothing is handed over. `supervise()` in `bindings_wifi.cpp`, on the LVGL task, starts lwIP's SNTP client when the board has joined a network and stops it when the network is gone. The client runs on lwIP's own task and sets the system clock, which `gettimeofday()` reads for both `Date` and `sys.time()`. So there is no callback, and no flag that says whether the time is known: `sys.time()` takes a clock from 2026 on for one that somebody has set, since one that starts at 1970 with the power does not get there. That is also why it needs nothing kept across a reset, which the clock itself goes on through. lwIP has one client, so while a sketch runs it, `ask_time()` neither starts nor stops it. Nothing in this library measures time with that clock: deadlines and timers use `jsvm_uptime_ms()` and LVGL's tick.

**The time zone** is an environment variable to the C library, which the engine's `Date` goes by. `apply_zone()` in `bindings_sys.cpp` sets it before each script, to `UTC0` for none. newlib reads the time of a change in it without its sign, so that the `/-1` of Greenland would be hour 65535, and summer time there would last from January on. So `apply_zone()` puts the two times into newlib's own table (`sys/_tz_structs.h`) as `time_zone.h` read them. The host build has another C library, which reads the sign, so only `app/selftest.js` on the board tests this.

**Promises** are QuickJS's own job queue. `JS_ExecutePendingJob` normally belongs to quickjs-libc's event loop, which is not vendored here, so `jsvm_pump()` drains it once per `loop()`. Without that pump `.then()` and `await` continuations queue forever while everything else appears to work, which is a memorably confusing failure mode. There is no `setTimeout`; `lv.timer` with `{ once: true }` fills that role.

## Where memory goes

| Region | Contents |
|---|---|
| Flash (3 MB app partition) | firmware, about 2 MB (two thirds), of which the QuickJS engine is ~429 KB |
| Flash (9.9 MB FATFS) | `app.js` when deployed to internal storage |
| Internal SRAM | two LVGL draw buffers, 13,440 bytes each, which **must** be internal and DMA-capable because SPI DMA cannot reach PSRAM; the first 48 KB of LVGL's heap, with its object tree, styles and texts; the WiFi stack; the 372 bytes that the props of a call are read into, and the 188 of their names' atoms; ~350 bytes of QuickJS bookkeeping |
| PSRAM | the entire JS heap, ~80 KB at rest, via the custom `JSMallocFunctions`; the `app.js` source buffer while loading; 256 KB more of LVGL's heap, which it uses once the first 48 KB are full |
| `loopTask` stack | 48 KB of internal SRAM via `SET_LOOP_TASK_STACK_SIZE(kJsvmTaskStackBytes)`. `set_stack_limit()` in `jsvm_core.cpp` reads how much of it is left when a script starts and gives QuickJS that less 10 KB, which is 37 KB here, so the interpreter hits its own guard before smashing the task stack. The 10 KB are for what a native function does after the engine's last check, and for interrupts. It cannot be PSRAM, which is out of reach while flash is being written |

The allocator has one non-negotiable rule, learned by crashing: `js_malloc_usable_size` must report 0. See [`engine-notes.md`](engine-notes.md). The hooks also see to it that [large garbage is collected in time](engine-notes.md#trap-6-large-blocks-do-not-count-toward-a-collection), which that 0 hides from the engine.

## Extending it

**A new prop:** add a field to `Props`, its key to `kPropNames`, a line to `read_props()` that reads the key into the field, and a block to `apply_props()` that acts if it was given. Where the line is decides whose getter or `toString()` runs first, so the prop also goes in the same place in `READS` in `tools/lv-mock.mjs` and in the table `READ` in `test_props`, whose tests fail without it. Type-specific props are read under a `cls ==` test and applied inside an `lv_obj_check_type()` guard, as the arc and chart props are. That matches one class exactly, which keeps a spinner (derived from the arc) and a slider (from the bar) out of their parent's branch; use `lv_obj_has_class()` where a derived widget should count too, as `text` does for a list row, which is a kind of button.

**A new widget:** add an enum value to `WidgetKind`, a `case` in `js_lv_make`'s switch, and an entry in the `kMakers` table. If LVGL builds it out of children that it finds by position or by pointer, add it to `kMadeOfParts` too ([why](#pointers-lvgl-keeps-from-one-widget-to-another)). If it needs post-creation setup, follow the chart precedent, which stashes its series pointer in the widget's `user_data` so `.push()` can find it later. An LED keeps two values there that LVGL has only one place for, packed into the pointer itself (`led_set()`), so there is nothing to free.

**A new event:** add a row to `kEvents`. The trampoline and the DELETE-hook ownership come for free. An event that LVGL does not raise at the moment a script should hear it needs more, as [`"release"`](#a-press-that-a-script-ends) does. The table under [Events](binding-api.md#events), the message `.on()` throws for an unknown name, `EVENTS` in `app/lib/ui.js`, [the event props](ui-runtime.md#event-props) in the docs of the runtime, `RAISES` in `tools/lv-mock.mjs` and `kEventNames[]` in `test_ownership.cpp` list the names as well, and `tools/test-check-js-api.mjs` fails until they agree.

**A new native call:** write a `JSValue fn(JSContext*, JSValueConst, int argc, JSValueConst*)`, check `argc` before touching `argv`, convert every argument before looking up any widget or state ([why](#script-that-runs-while-arguments-are-converted)), and register it with `JS_SetPropertyStr` in the owning module's `js_install_*()` (or `install_core_globals()` in the core, for something that belongs to no module). Going through `JS_SetPropertyStr` is also what puts it in front of `tools/check-js-api.mjs`, which derives the whole surface by scanning for that call, so a new binding is checked against the scripts without touching the checker. A function of `lv` or a method of a widget also goes in `tools/lv-mock.mjs` and gets rows in `kArguments` in `test_props`, a script that holds the fake to the same conversions, messages and results as the C code, and that fails until a row calls it. One of `fs`, `sys`, `wifi` or `console` goes in the same file and gets rows in `kModules` in `test_wifi`, which does the same for those. If it stores a JS callback, add a row to the ownership table above and make sure it is released on teardown.

**A new module:** write `js_install_<name>()` taking the context, call it from `jsvm_core.cpp`'s start path, and guard the file with a `JSVM_WITH_<NAME>` macro defaulted to 1 in `js_bindings.h` so a board can compile it out. Hand callbacks to the core rather than storing them; if the module genuinely cannot (the two `wifi` cases above), add a `js_teardown_<name>()` and call it from the core's teardown.

**Anything involving another task:** re-read the threading rule first. Queue the payload, do the work in `loop()`.

## Deliberate limitations

One script file per app, no module system and no `import`; `sys.launch()` switches whole apps rather than composing them. Five font sizes, whichever montserrat faces `lv_conf.h` compiles in, because each one costs flash. No `setTimeout`; `lv.timer` with `{ once: true }` fills that role. One `fetch` in flight at a time.

The surface is 18 widget makers and around 30 module functions, held there because every addition is a permanent maintenance and correctness obligation, and the [stated risk](design-rationale.md) was scope creep rather than scarcity. Two of the original limitations have since been spent deliberately rather than eroded: `fs` exists because an app that cannot keep a config or cache a response has to be rewritten to change a setting, and `textarea`/`keyboard` exist because Wi-Fi setup needs a password typed on the panel with nothing else attached. Each was a case where the missing binding pushed the work onto every app author instead of paying for it once.
