// js_bindings.h — public interface of the QuickJS <-> LVGL binding layer.
//
// This library knows about LVGL, QuickJS-ng, and the ESP32 Arduino core. It
// knows nothing about any particular board: everything board-specific reaches
// it through the host hooks at the bottom of this file. To run it on different
// hardware, bring LVGL up however that board requires, implement the three
// hooks, and call jsvm_start().
//
// THREADING: every function here must be called from the same task that runs
// lv_timer_handler() (loopTask under the Arduino core), and no other task may
// touch the VM or LVGL. That single-task rule is what makes the whole design
// lock-free; violating it corrupts memory rather than failing cleanly. To feed
// the VM from an async network callback, queue the payload there and drain the
// queue from the LVGL task. See docs/runtime-architecture.md.
#pragma once

#include <Arduino.h>
#include <FS.h>
#include <esp_timer.h>

// Optional modules, on by default. Define to 0 in your sketch's build_opt.h to
// leave one out of the build entirely (e.g. -DJSVM_WITH_WIFI=0 on a board with
// no radio, which also drops WiFi.h from the firmware). The `lv` and `console`
// globals are core and always present.
#ifndef JSVM_WITH_SYS
#define JSVM_WITH_SYS 1
#endif
#ifndef JSVM_WITH_WIFI
#define JSVM_WITH_WIFI 1
#endif
#ifndef JSVM_WITH_FS
#define JSVM_WITH_FS 1
#endif

// The stack to give the task that calls into this library, which under the Arduino core
// is one line at the top level of the sketch:
//
//   SET_LOOP_TASK_STACK_SIZE(kJsvmTaskStackBytes);
//
// The engine recurses on it, and how deep a script can call, or a component tree can
// nest, follows from its size: docs/ui-runtime.md gives the depth for this one. Any
// other size works too. A script gets what the task has, less a reserve for LVGL, and
// jsvm_start() refuses a task with too little for that, the core's default included. It
// has to be internal RAM, which is also what the radio and the draw buffers live in.
constexpr size_t kJsvmTaskStackBytes = 48 * 1024;

// Milliseconds since boot, in 64 bits. millis() is the same clock cut to 32 bits,
// which returns to zero every 49.7 days. Subtracting two millis() readings is
// right across that for a span shorter than one wrap; comparing two, or keeping
// one as a deadline, is not. Anything stored to be compared later uses this.
static inline int64_t jsvm_uptime_ms() { return esp_timer_get_time() / 1000; }

// How long one call into a script may take: its evaluation, one event handler or timer
// callback, or one turn of the promise queue, whatever that calls included. Everything
// else the board does waits for it. A script that is still running after this is ended with
// an error it cannot catch. The clock is looked at after every 10,000 calls or loop turns of
// the script, before a native function that can take long, and whenever the engine asks for
// memory. A native function that has begun is finished first.
constexpr uint32_t kJsvmCallBudgetMs = 5000;

// Creates a runtime and context (JS heap in PSRAM), installs the lv/sys/wifi/
// console globals, and evaluates the len bytes at src, which need a NUL behind
// them that len does not count. Any previously running script is torn
// down first. Returns false if evaluation threw or took longer than
// kJsvmCallBudgetMs, in which case the exception has been reported to Serial
// and whatever partial UI the script built is
// still on screen — call jsvm_stop() before starting a replacement. filename
// only labels exceptions and log lines.
bool jsvm_start(const char *src, size_t len, const char *filename);

// The same for a script that ends at its first NUL, such as a literal.
inline bool jsvm_start(const char *src, const char *filename) { return jsvm_start(src, strlen(src), filename); }

// First calls what the script registered with sys.onExit(), for up to 2 seconds in
// all, so a call can take that long. A script whose evaluation threw has nothing left
// registered.
//
// Then tears the JS world down in the only safe order: the WiFi scan and JS-owned
// lv_timers first (they can re-enter the VM), then lv_obj_clean(screen) so the
// LV_EVENT_DELETE hooks release per-widget callbacks while the context is
// still alive, then any bindings left on the screen object itself, then the
// context and runtime. The screen is also reset to its theme defaults, so
// nothing a script styled onto it outlives the script. Safe to call when
// nothing is running.
void jsvm_stop();

bool jsvm_running();

// True once the running script was ended for taking longer than kJsvmCallBudgetMs, until
// jsvm_stop() or the next jsvm_start(). What it was doing was cut off anywhere, so nothing
// of it is called from then on except its exit handlers, and its screen stays as it is:
// the host has to replace it. Poll this from loop().
bool jsvm_script_ended();

// Has fn called every so often while script runs, from inside the engine, so that a host
// can notice what would be over by the time the script returns, such as a button being
// held. fn must not touch the VM or LVGL. Null for none.
void jsvm_set_watch(void (*fn)());

// Evaluates one line in the running context and prints the result, or the
// exception, to Serial. No-op when the VM is down. A line that takes longer than
// kJsvmCallBudgetMs is stopped, and the script goes on.
void jsvm_repl_line(const char *src);

// Runs QuickJS's pending-job queue (promise reactions, async/await
// continuations). quickjs-libc's event loop normally does this; without your
// own pump a .then() callback would never fire. Before that it raises a "release"
// that LVGL has no event for, on a widget whose finger has lifted since the press on it
// was ended. Last it gives the script's timers their next turn: each is called once
// between two calls of this at most. Call once per loop(), after lv_timer_handler().
void jsvm_pump();

// ---- when a native function hangs -------------------------------------------

// From jsvm_start() to jsvm_stop() the chip's task watchdog restarts the board when it is not
// fed for this long, and jsvm_failed_script() then says which script ran. The layer feeds it
// in jsvm_pump() and wherever it is done with a piece of work, so a loop() that comes round
// need not. That watchdog has one timeout for all it looks at, so from the first script on this
// is also what the idle task of core 0 gets, for which the Arduino core sets 5 seconds.
constexpr uint32_t kJsvmHangMs = 30000;

// For a sketch that does something of its own for longer than that while a script runs, such
// as a firmware update: call it every so often, on the task that runs scripts. Does
// nothing when none runs.
void jsvm_feed_watchdog();

// ---- when LVGL fails --------------------------------------------------------

// What a board's lv_conf.h gives LV_ASSERT_HANDLER, in place of LVGL's endless loop. Says
// so on Serial and restarts the board. A script that makes too many widgets gets a
// RangeError long before this, and what there is no memory to draw is left out.
extern "C" void jsvm_lvgl_failed(void);

// The script that ran when the board went down, if that is why it started this time, or
// null. Starting it again would most likely end the same way. It went down if
// jsvm_lvgl_failed() restarted it, or by a panic or a watchdog. The RESET button, the USB
// port, a flash, ESP.restart(), the power and a brownout are no failure of a script.
// *how is then what happened, for a message.
//
// It is known from boot on until the first call of this or the first script, whichever
// comes first. The supervisor makes that call.
const char *jsvm_failed_script(const char **how);

// ---- storage ---------------------------------------------------------------

// Registers the filesystems the fs.* bindings operate on. Paths are relative
// to `sd` by default; a "flash:" prefix targets `flash`. Either may be null,
// and calls against a null filesystem throw rather than failing silently.
// Mounting and unmounting stay the host's business — the library only reads
// and writes through what it is given.
void jsvm_set_filesystem(fs::FS *sd, fs::FS *flash);

// ---- network ---------------------------------------------------------------

#if JSVM_WITH_WIFI
// Joins the access point whose credentials a script previously stored with
// wifi.save(). Call once from setup(); returns false when nothing is saved.
// Reconnection after that is automatic and event-driven.
bool jsvm_wifi_autoconnect();

// True when the running script has used the network bindings, is not getting
// a network, and a person at a setup screen could change that. It answers the
// question "would this app be better off if the user opened Wi-Fi setup right
// now?", which a host can turn into an offer to do so.
//
// Interest resets with every script, so an app that never touches the network
// never reports true. Beyond that it reports true in three situations: nothing
// saved at all; a saved password the access point rejects; and a saved network
// that has not been seen for about a minute, which is the board having moved
// or the router having been replaced rather than one rebooting.
//
// It stays false while connected, and false for failures that retrying can
// still fix — a dropped beacon, a refused association, the first few attempts
// at anything. Those are the supervisor's to solve, and an app should report
// them as "offline" rather than sending anyone somewhere with nothing to fix.
// Cheap enough to poll from loop().
bool jsvm_network_setup_needed();

// Where the time comes from while a host does not say: Google Public NTP, whose operator lets
// any device and any product use it, subject to its terms. Not every time server is free to be
// named by default: pool.ntp.org wants to be asked first. docs/portability.md has both.
constexpr const char *kJsvmDefaultTimeServer = "time.google.com";

// The time server (SNTP) to ask while the board is on a network that jsvm_wifi_autoconnect()
// or a script joined: a name or an address, or null to ask none. Its answer sets the system
// clock, which Date and sys.time() read. The pointer is borrowed for good, so give it a
// string literal. Without the supervisor below, call this before jsvm_wifi_autoconnect().
//
// Nothing is asked for as long as a sketch runs lwIP's SNTP client itself, with
// configTime() for instance, and that client is never stopped from here.
void jsvm_set_time_server(const char *server);
#endif

// ---- backlight --------------------------------------------------------------

// The level a board gets when it does not choose one.
constexpr uint8_t kJsvmDefaultBacklight = 80;

// Sets the panel backlight, 0-100, through jsvm_host_backlight(), and remembers
// the level, which is what sys.backlight() with no argument reads. Over 100 is
// 100. Set the level here rather than on the pin, or scripts read a level the
// panel is not at.
void jsvm_set_backlight(uint8_t percent);

// The level last set, or kJsvmDefaultBacklight before any was.
uint8_t jsvm_backlight();

// ---- build identity ---------------------------------------------------------

// Which source this firmware was built from: the short hash of the git commit, with
// "-dirty" after it when the source, flash.ps1 included, is not what that commit holds.
// And when it was built, in UTC: "2026-12-30T21:06:05Z". Either is null when the build did
// not say.
//
// flash.ps1 says it, and a build by other means does not: see build_info.cpp.
const char *jsvm_build_commit();
const char *jsvm_build_time();

// Prints both to Serial on one line, with the versions of LVGL and the engine. The
// supervisor does this as it starts.
void jsvm_print_build();

// ---- app switching ---------------------------------------------------------

// The longest path of a script that can be launched or pinned, in bytes.
constexpr size_t kJsvmMaxAppPath = 127;

// Returns the script a running app asked to launch via sys.launch(), or null
// if none is pending, clearing it either way. Poll this from loop().
//
// It has to work this way: a script cannot switch apps synchronously, because
// doing so would destroy the JSContext while that very call is still running
// inside it. sys.launch() therefore only records the request, and the host
// performs the switch afterwards from outside the VM.
const char *jsvm_take_pending_launch();

#if JSVM_WITH_SYS
// The script a user pinned with sys.pin(), or null when nothing is pinned. The
// pin is stored in NVS, so it survives reboots and reflashes.
//
// The library only remembers the preference; acting on it is host policy. A
// host that honours it boots straight into that script instead of its launcher,
// and stops drawing whatever it normally draws over apps to get back. Reading
// this is cheap — the value is cached, not fetched from NVS on every call — so
// it is fine to poll from loop().
const char *jsvm_pinned_app();

// Pins a script, or clears the pin when path is null. Same store sys.pin()
// writes to, so a host command line and a script agree on one setting.
// Returns false, with the pin as it was, if NVS could not be opened or the path is
// longer than kJsvmMaxAppPath.
bool jsvm_set_pinned_app(const char *path);
#endif

// ---- the app supervisor -----------------------------------------------------
//
// Optional, and the reason a board sketch is short. It owns the parts of running
// scripts that are policy rather than hardware: which file boots, what happens
// when one throws, the button the firmware draws so no app can trap you, and the
// serial protocol that uploads a script and reloads it.
//
// A sketch that wants its own answers to those questions can ignore all of this
// and drive jsvm_start()/jsvm_stop()/jsvm_pump() directly.

// The longest line the serial protocol accepts, in bytes, newline excluded.
// push.ps1 and tools/build-app.mjs read the number out of this line, so keep it
// a plain literal.
constexpr size_t kJsvmMaxSerialLine = 4096;

// The receive buffer the sketch must give Serial, before Serial.begin():
//
//   Serial.setRxBufferSize(kJsvmSerialRxBytes);
//   Serial.begin(115200);
//
// The port is read once per loop(), so a burst has to fit here whole. The USB
// CDC driver has no backpressure: its interrupt drops whatever does not fit,
// newline included, and its default is 256 bytes. The margin over one line is
// for the newline and a short command queued ahead of it. The supervisor
// takes a buffer within one byte of this full as one that has overflowed, so a
// smaller one loses input silently and a larger one refuses input that arrived
// intact.
constexpr size_t kJsvmSerialRxBytes = kJsvmMaxSerialLine + 256;

// jsvm_app_begin() copies this struct but not what its pointers point at, and
// keeps the copy for the life of the board. Every pointer in it is borrowed:
// the filesystems, the two paths and the time server, which must be string literals or other
// storage that outlives the call. A String's c_str() is the trap — it dangles
// as soon as the String goes out of scope, and the supervisor then compares
// and loads through it on every service pass.
struct JsvmAppConfig {
  // Where scripts are read from. Unprefixed paths prefer `sd` and fall back to
  // `flash`; a "flash:" prefix always means `flash`. Either may be null. These
  // are also what the fs bindings get, so there is no need to call
  // jsvm_set_filesystem() as well.
  fs::FS *sd = nullptr;
  fs::FS *flash = nullptr;

  // The script that lists the others. Everything else is reached from it, and it
  // is where a failed app lands you. Defaults to "/app.js" when null.
  const char *launcher = "/app.js";

  // Where the corner button sends an app that wants a network it hasn't got.
  // Null disables that offer, which on a pinned board leaves no route to setup.
  const char *wifi_app = nullptr;

#if JSVM_WITH_WIFI
  // Asked for the time whenever the board is on a network: see jsvm_set_time_server().
  // Null for a board that must not ask, whose sys.time() then stays null unless the
  // sketch sets the clock.
  const char *time_server = kJsvmDefaultTimeServer;
#endif

  // A button that opens the launcher on a long-press (>= 700 ms), active low.
  // This is the escape hatch that survives an app covering the corner button, a
  // pin removing it, or the touch panel failing outright. -1 for a board with no
  // spare button, which gives up that guarantee.
  int home_button_pin = -1;

  // The backlight level every script starts at, 0-100. The supervisor sets it
  // before each one, so a level an app chose ends with that app. The first of
  // those is also what turns the panel on, so setup() need not.
  uint8_t backlight = kJsvmDefaultBacklight;
};

// Mounts the supervisor and boots the first script: the pinned app if one is
// set, else the launcher, else the built-in fallback screen. Call once from
// setup(), after LVGL and storage are up, since it creates LVGL objects and
// evaluates a script immediately.
void jsvm_app_begin(const JsvmAppConfig &cfg);

// Pumps the supervisor: the long-press check, the serial protocol, the promise
// queue, the corner button, and any pending app switch. Call once per loop(),
// after lv_timer_handler(). Replaces calling jsvm_pump() yourself.
void jsvm_app_service();

// Queues an app switch, performed on the next jsvm_app_service(). Switching is
// never immediate: the caller is usually inside an LVGL callback or the REPL,
// and tearing the context down there would free the code that is running.
// Returns false, having queued nothing and said so on Serial, for a path
// longer than kJsvmMaxAppPath.
bool jsvm_app_request(const char *path);

// The script currently running, or null when only the built-in fallback is up.
const char *jsvm_app_current();

// ---- host hooks: implement these in your sketch -----------------------------
// These are what sys.fps(), jsvm_set_backlight() and sys.battery() call.

// Frames pushed to the panel in the last second; return 0 if you don't track it.
uint32_t jsvm_host_fps();

// Set panel backlight, 0-100. Already clamped to that range.
void jsvm_host_backlight(uint8_t percent);

// Battery voltage, or NAN when unavailable (no divider fitted, or the ADC is
// busy). NAN surfaces to scripts as null.
float jsvm_host_battery();
