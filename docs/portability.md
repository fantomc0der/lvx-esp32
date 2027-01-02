# Portability: what the JS runtime actually requires

Answering "would this run on anything other than this board?" The short answer is yes, on **any ESP32 with PSRAM**, driving **any display LVGL can drive**, at any resolution. What's tied to this board is the sketch, not the runtime.

## The split

| Component | Lines | Board-specific? |
|---|---|---|
| `lvgl-js-bindings/src/` | 8080 | **0%** — knows LVGL, QuickJS and the Arduino ESP32 core. No pins, no panel, no resolution. The `sys` and `wifi` modules compile out via `-DJSVM_WITH_SYS=0` / `-DJSVM_WITH_WIFI=0`, and the supervisor (`jsvm_app.cpp`, 768 lines) is optional. |
| `quickjs-ng/src/` | vendored | **0%** — plain C, unmodified upstream, copied in by `tools/vendor-quickjs.ps1`. |
| `boards/<name>/<name>.ino` | 193 | **~95%** — display construction, pin use, SD_MMC wiring, the three host hooks, and a config struct. Almost nothing here is reusable, which is the point: everything that was got moved. |
| `boards/<name>/` hardware headers | — | **Mostly 100%** — this is the board, by definition. Broken down file by file [below](#inside-the-hardware-headers). |
| `app/app.js` and `app/apps/` | — | **~85%** — JavaScript, built from [`app/src/*.jsx`](../app/src). Geometry is derived from `lv.size()`, percentages and alignment rather than written for 320×172, so the apps fill a different panel instead of sitting in a corner of it. The residual 15% is the pixel constants that are tuned to font metrics (a header's height, the gap between two lines), and they are load-bearing: a panel small enough to crowd them still needs a look. |

### Inside the hardware headers

| File | Lines | Board-specific? |
|---|---|---|
| `board_pins.h` | 78 | **100%**. This board's pinout, rewritten entirely for any other board. Two numbers flow from it into buffer sizing and touch clamping: 172 × 320 native, used as 320 × 172 landscape, and the column offset of 34 that centres 172 px in the controller's 240-px RAM. |
| `jd9853_panel.h` | 124 | **100%**. The JD9853 register blob. A panel whose controller Arduino_GFX supports directly needs no blob at all. |
| `axs5106l_touch.{h,cpp}` | 126 | **Mostly**. The I2C protocol is AXS5106L-specific and the axis transform is this panel's measured orientation. The structure is reusable for another touch chip (CST816, GT911, FT6x36…): pulse both reset candidates, poll over I2C instead of trusting INT, then transform. Replace the protocol, keep the shape, and re-measure the axis mapping as in [touch.md](hardware/touch.md) rather than deriving it from the display's rotation. |
| `lv_conf.h` | 1539 | **~1%**. Generic LVGL 9 config; only the enabled font sizes and the size of LVGL's heap were chosen for this board. |

## Hard requirements

**PSRAM, effectively mandatory.** `MALLOC_CAP_SPIRAM` is hardcoded in 5 files (`jsvm_core.cpp`, `jsvm_app.cpp`, `bindings_fs.cpp`, `bindings_sys.cpp`, `bindings_wifi.cpp`), so on a chip without PSRAM the runtime fails to start. This is the one real portability coupling in the library, and it is left as a known limitation rather than fixed because every board on the list has PSRAM. Making it a compile-time choice is a small change: one `BOARD_JS_HEAP_CAPS` macro, five call sites.

This excludes the **ESP32-C3 and C6** (no PSRAM at all) as written. It includes the **S3**, the **S2 with PSRAM**, and the classic **WROVER** modules.

**If you do try a PSRAM-less chip, the answer is `MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA`, not `MALLOC_CAP_INTERNAL`.** This was proven on a classic ESP32 (an ESP32-2432S028R), and the failure mode is worth writing down because it looks like the engine is incompatible with the chip: with plain `INTERNAL`, `JS_NewRuntime2()` panics with `LoadStoreError` on its first sub-word write. The cause is that `INTERNAL` alone can return IRAM, which permits only aligned 32-bit access, and QuickJS writes bytes and shorts. Adding `DMA` restricts the allocation to DRAM and it runs. Two numbers from that experiment: the engine costs about 78.8 kB of internal RAM at rest there, and `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` overstates what is actually usable by roughly 58 kB, because it counts IRAM the allocator cannot hand to a byte-writing caller. Budget against the `INTERNAL|DMA` figure instead.

**Flash: 4 MB realistically, 8–16 MB comfortably.** The engine alone is ~429 KB, plus LVGL, plus the Arduino core and WiFi stack. This project's firmware is about 2 MB, two thirds of its 3 MB app partition. The default 4 MB partition scheme gives roughly 1.2 MB of app space, which is not enough, so a custom partition scheme is part of any port.

**LVGL 9.x and the Arduino ESP32 core.** The bindings call LVGL 9 APIs directly (`lv_obj_remove_flag`, `lv_chart_set_axis_range`, and other names that changed from v8), `WiFi.*` for `wifi.scan()`, `ESP.get*` and `getCpuFrequencyMhz()` for `sys.info()`, `esp_heap_caps.h` for the allocator, `esp_timer.h` for the clock behind `sys.uptime()`, `esp_sntp.h`, `gettimeofday()`, `setenv("TZ")` and newlib's `sys/_tz_structs.h` for the time of day, `esp_system.h` and `esp_attr.h` for the restart when LVGL fails, and `esp_task_wdt.h` for the one when a native function hangs. That set is the entire platform surface.

## What is *not* a requirement

**Screen size and panel type.** No resolution, pin, or controller name appears anywhere in the binding layer. Your sketch registers whatever display LVGL can drive — SPI, parallel, I2C OLED, e-paper, any resolution — and the bindings build widgets into it.

A caveat on "responsive", since LVGL is often assumed to reflow automatically: it does not. Any resolution *works*, but adapting to one is the script's job. A script that hardcodes pixel coordinates keeps those exact coordinates on a bigger panel, sitting in the top-left corner of it. The bindings give a script three ways to avoid that — percentage sizes (`w: "50%"`), flex layout (`flex: "row"`), and `lv.size()` for the arithmetic those cannot express — and the shipped apps use all three, so they fill a taller or wider panel rather than being tuned to this one. See [Writing for more than one screen](binding-api.md#writing-for-more-than-one-screen).

The one thing that genuinely does not scale is text: fonts are fixed-size bitmaps compiled into the firmware, so a label is the same pixel height on every panel. That makes any dimension chosen to fit text a pixel constant rather than a percentage, which is why the apps mix the two.

**Touch.** The bindings use whatever pointer device the sketch registers: for the coordinates when one drove an event, to end a press, and to see that the finger of one has lifted. A display-only board works; `.on("click", …)` simply never fires for a person. The supervisor adds one device of its own, for the [`touch` serial commands](build-and-deploy.md#a-finger-from-the-pc). A port gets those and `tree` for nothing, without a touch panel too, and whichever way `lv_display_set_rotation()` has turned the screen.

**Fonts.** The sizes scripts can select are whichever montserrat fonts `lv_conf.h` compiles in, plus the switch in `font_by_size()`. On this board that is five: 14, 16 and 20 unconditionally, and 28 and 40 guarded by `#if LV_FONT_MONTSERRAT_28` / `_40`, so a board sketch whose `lv_conf.h` omits them silently loses those two rather than failing to build. Different sizes are an `lv_conf.h` edit and a few lines.

**One LVGL setting is needed.** `lv_conf.h` has to define `LV_LED_BRIGHT_MIN` as 0. LVGL draws no LED dimmer than that, and its default of 80 out of 255 would leave [an LED that is off](binding-api.md#an-leds-value-and-brightness) visibly lit. Without it the binding layer does not compile, and the error says what to add.

**Two more decide what an app can do before it stops.** Nothing fails without them, and a port should copy both from this board's `lv_conf.h`:

- `LV_MEM_POOL_EXPAND_SIZE` is how much PSRAM the binding layer adds to LVGL's own heap, 256 KB here. LVGL's default is 0, which leaves the heap at `LV_MEM_SIZE`. The layer [keeps half of the heap free](runtime-architecture.md#a-script-that-uses-up-lvgls-memory) whatever its size, so with 48 KB in all a script gets its `RangeError` after 24. A larger one lets an app make more widgets than LVGL can keep up with: [adding each one takes longer than the last](binding-api.md#how-many-widgets-fit).
- `LV_ASSERT_HANDLER` is `jsvm_lvgl_failed();` here, with its declaration beside it, which restarts the board when LVGL has no way on, and [leaves out the script on the boot that follows](runtime-architecture.md#a-script-that-crashes-the-board). LVGL's default is an endless loop.

Leaving out a script that crashed the board needs nothing from a port: `esp_reset_reason()` and `RTC_NOINIT_ATTR` memory are ESP-IDF's, on the classic ESP32 as on the S3.

[The watchdog](runtime-architecture.md#a-native-function-that-hangs) needs nothing either, as long as `loop()` comes round to `jsvm_pump()` within 30 seconds (`kJsvmHangMs`) while a script runs. A sketch that does something longer there, such as a firmware update, calls `jsvm_feed_watchdog()` meanwhile, or `jsvm_stop()` first. The timeout also becomes that of whatever else the sketch has the task watchdog look at. A slower chip or a much larger heap for LVGL makes layouts longer, so measure the longest again there.

A board that sets `LV_USE_STDLIB_MALLOC` to another allocator than LVGL's own compiles, and has no limit on how much a script makes: the layer cannot tell what is left there.

## Porting scenarios

| Target | Work required |
|---|---|
| Same board, new UI | Edit `app.js`. No firmware change at all. |
| Another ESP32-S3 board with a display | New sketch: LVGL display/indev setup for that panel, the three host hooks, and a `JsvmAppConfig`. Both libraries unchanged, no policy to copy, and the shipped apps adapt to the new resolution without editing. Around 190 lines, most of it the display stack. |
| ESP32-S2 or WROVER | As above, plus check flash size and partition scheme. `wifi.scan()` and `sys.info()` still work. |
| ESP32-C3 / C6 (no PSRAM) | Not supported as written, but the engine does run without PSRAM: proven on a classic ESP32 once the heap caps became `INTERNAL\|DMA` (see above). Costs ~79 kB of internal RAM and leaves a heap small enough that script size starts to matter. |
| Non-ESP32 (RP2040, STM32…) | The binding layer's *design* ports, but `esp_heap_caps.h`, `esp_timer.h`, `WiFi.h`, and `ESP.*` do not. Expect to replace the allocator and the clock, and drop or reimplement `wifi.scan()` and `sys.info()`. |

## The porting contract

Everything board-specific reaches the library through three functions, declared in `js_bindings.h` and implemented in the sketch:

```cpp
uint32_t jsvm_host_fps();                  // frames in the last second, or 0
void     jsvm_host_backlight(uint8_t pct); // 0-100, already clamped
float    jsvm_host_battery();              // volts, or NAN for "unavailable"
```

The sketch also owns `Serial`, and has to size its receive buffer before opening it:

```cpp
Serial.setRxBufferSize(kJsvmSerialRxBytes);  // from js_bindings.h, before begin()
Serial.begin(115200);
```

This is required on any board that uses the supervisor's serial protocol, and nothing fails at build time without it. The core's default is 256 bytes, the USB CDC driver drops whatever does not fit with no error, and the supervisor recognises an overflow by the buffer coming within one byte of this size, so pass the constant rather than a number of your own. A sketch that skips the call silently corrupts every serial line of 256 bytes or more. It costs 4 KB of internal RAM.

And it sizes the stack of the task that everything runs on, at the top level of the sketch:

```cpp
SET_LOOP_TASK_STACK_SIZE(kJsvmTaskStackBytes);  // from js_bindings.h
```

That is 48 KB of internal RAM. Another size works too: the layer reads what the task has and gives scripts all but 10 KB of it, so a board short of internal RAM can give less, and gets [shallower component trees](ui-runtime.md#how-deep-a-tree-can-nest) for it. With under 18 KB left, which includes the core's default of 8 KB, no script starts, and a line on serial says why.

Return `0` and `NAN` for anything a board lacks, and the corresponding script calls degrade to zero and `null` rather than failing.

Everything in the other direction, the parts about *running* scripts, is a struct:

```cpp
JsvmAppConfig cfg;
cfg.sd = &SD_MMC;                 // or null
cfg.flash = &FFat;                // or null
cfg.launcher = "/app.js";
cfg.wifi_app = "/apps/wifi.js";   // null to not offer setup
cfg.time_server = "time.google.com"; // asked for the time while on a network; null to ask none; this one if you leave it out
cfg.home_button_pin = 0;          // active low, long-press opens the launcher; -1 for none
cfg.backlight = 80;               // 0-100, the level every script starts at; 80 if you leave it out
jsvm_app_begin(cfg);              // in setup(), after LVGL and storage
jsvm_app_service();               // in loop(), after lv_timer_handler()
```

The supervisor sets `cfg.backlight` through `jsvm_host_backlight()` before every script, the first one included, so `setup()` can keep the panel dark while it initialises and never has to turn it on. The PWM pin has to be ready by the time `jsvm_app_begin()` is called. A board that needs the level changed from C calls `jsvm_set_backlight()` rather than writing the pin, or `sys.backlight()` reports a level the panel is not at.

`cfg.sd` and `cfg.flash` also say how much of a file is written in one piece, which is what [a small `fs.write()`](binding-api.md#what-a-write-promises) relies on: 512 bytes for the first, and the sector size of wear levelling that the core was built with (`CONFIG_WL_SECTOR_SIZE`, 4096 in the Arduino core) for the second, or 512 with a core that does not define it, which is slower for a text over that size and always safe. So a card does not belong in `cfg.flash`.

One rule about that struct: everything in it is borrowed. `jsvm_app_begin()` copies the struct and keeps it forever, but not what the pointers point at, so the two paths and the time server have to be literals or other storage that outlives the call — a `String`'s `c_str()` dangles the moment the `String` does, and the supervisor reads through those pointers on every service pass.

So a whole board sketch is: bring LVGL up however the hardware requires, implement three hooks, fill in that struct, and call two functions. This board's is 193 lines, and roughly 70 of them are the display stack.

The supervisor is opt-in. A product that wants its own boot rules, no corner button, or a different serial protocol skips `jsvm_app_begin()` entirely and drives `jsvm_start()`, `jsvm_stop()` and `jsvm_pump()` itself, turning the panel on with `jsvm_set_backlight()`, since nothing else will, and replacing a script that hung once `jsvm_script_ended()` says so; that is the interface the supervisor is written against, with no privileged access.

Worth knowing why it exists at all, since it reads like premature generality: it was in the sketch first. A port attempt to a different board copied those 388 lines, both copies then acquired separate bugs, and the port was abandoned partly because of the divergence. Policy that gets copied per board is policy that drifts, so it lives on the library side of the seam.

### The time server

The time server is what `sys.time()` and `Date` get [the time](binding-api.md#what-time-it-is) from. A board with a clock chip can set the system clock itself, with `settimeofday()` in `setup()`, and needs no network for it: `sys.time()` looks at the clock and not at who set it. Without the supervisor, `jsvm_set_time_server()` changes the server.

**What the board contacts, and how often.** With nothing in `cfg.time_server`, that is `time.google.com`, Google Public NTP, with one small UDP request (SNTP, port 123) when the board joins a network and one every 3 hours while it stays on it. Until there is an answer it asks again after 15 seconds, and then ever less often. This happens on every board with a saved network, whatever app it runs, because [the board joins at every boot](binding-api.md#wifi).

**To change it or turn it off**, set `cfg.time_server` before `jsvm_app_begin()`: `"ntp.example.com"` or an address asks that one, and `nullptr` asks nobody, so that `sys.time()` stays `null` unless the sketch sets the clock.

**Why this one.** A default is in every copy of a firmware, so it has to be a server whose operator allows that. [Google says](https://developers.google.com/time/faq) that its service "can be used on any device that supports NTP or SNTP", that it can "accept traffic from any number of NTP clients", and to whether it may be used in products, "Yes, subject to our terms of service", which are the [Google APIs Terms of Service](https://developers.google.com/terms/). They hold for whoever distributes or runs a board with this default, and they ask that users are told what the service learns from them: that is the address the board's requests come from, which [Google keeps for up to 30 days](https://developers.google.com/time/privacy). `pool.ntp.org`, the usual choice, is not free to take here: [the pool](https://www.ntppool.org/en/vendors.html) asks every project that ships it as a default, open source included, to get a zone of its own first. An owner may set any server that they may use, the pool's too.

**A sketch that asks by itself**, by calling `configTime()` or `esp_sntp_init()`, is left alone. There is one SNTP client on the chip, so while the sketch's runs the library starts none, does not stop it, and does not use `cfg.time_server`. The zone is another matter: every script starts with the one from `sys.timezone()`, or UTC, whatever `configTime()` or `configTzTime()` was given.
