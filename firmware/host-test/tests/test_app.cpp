// test_app.cpp — the supervisor: what it starts, what it does when a script hangs, and
// what it makes of its serial port.
//
// What is typed goes through its serial protocol, and turn() is loop() in the sketch.

#include "host_test.h"

#include <lvgl.h>
#include <lvgl_private.h>  // the renderer

#include <algorithm>
#include <vector>

#include "esp_system.h"
#include "esp_task_wdt.h"
#include "jsvm_internal.h"
#include "stubs/Preferences.h"
#include "stubs/freertos/task.h"
#include "write_file.h"

using namespace host_test;

// AddressSanitizer's own count. Its header is not in every GCC package.
extern "C" size_t __sanitizer_get_current_allocated_bytes();

namespace {

fs::FS g_sd, g_flash;
constexpr int kButton = 0;

const char kEnded[] = "[js] ERROR: the script did not return for 5000 ms and was ended\n";
const char kLauncher[] = "console.log('up=launcher');";
const char kHangs[] = "while (true) {}";
const char kHangsLater[] = "console.log('up=it'); lv.timer(20, () => { while (true) {} });";

// Makes the folders too.
void put(const std::string &path, const std::string &text, fs::FS &fs = g_sd) {
  for (size_t at = path.find('/', 1); at != std::string::npos; at = path.find('/', at + 1)) fs.mkdir(path.substr(0, at).c_str());
  fs.open(path.c_str(), FILE_WRITE).write(reinterpret_cast<const uint8_t *>(text.data()), text.size());
}

std::string read(const char *path, fs::FS &fs = g_sd) {
  File f = fs.open(path);
  std::string text(f.size(), '\0');
  f.read(reinterpret_cast<uint8_t *>(&text[0]), text.size());
  return text;
}

// The names in a directory, each with a space behind it.
std::string names(const char *dir, fs::FS &fs = g_sd) {
  std::string all;
  File d = fs.open(dir);
  for (File e = d.openNextFile(); e; e = d.openNextFile()) all += std::string(e.name()) + " ";
  return all;
}

void turn(int passes = 1) {
  while (passes--) {
    host_clock_advance(10);
    lv_timer_handler();
    jsvm_app_service();
  }
}

// With the clock moving by itself, so that a script that hangs gets to the end of its time.
void hang(int passes = 4) {
  host_clock_run(100);
  turn(passes);
  host_clock_run(0);
}

int times(size_t mark, const std::string &what) {
  const std::string got = host_serial_since(mark);
  int n = 0;
  for (size_t at = got.find(what); at != std::string::npos; at = got.find(what, at + 1)) n++;
  return n;
}

// Starts the board with what is on its card and in its flash.
size_t start(fs::FS *sd = &g_sd) {
  jsvm_stop();
  lv_obj_clean(lv_layer_top());
  for (fs::FS *f : {&g_sd, &g_flash}) f->host_cut_after(SIZE_MAX);
  JsvmAppConfig cfg;
  cfg.sd = sd;
  cfg.flash = &g_flash;
  cfg.home_button_pin = kButton;
  const size_t mark = host_serial_mark();
  host_clock_run(100);
  jsvm_app_begin(cfg);
  host_clock_run(0);
  return mark;
}

// With these files on its card and nothing in its flash.
size_t boot(const char *launcher, const char *app, bool pinned = false) {
  g_sd.host_clear();
  g_flash.host_clear();
  if (launcher) put("/app.js", launcher);
  if (app) put("/apps/it.js", app);
  jsvm_set_pinned_app(pinned ? "/apps/it.js" : nullptr);
  return start();
}

lv_obj_t *notice() { return lv_obj_get_child(lv_layer_top(), 1); }

std::string noticed() {
  return lv_obj_has_flag(notice(), LV_OBJ_FLAG_HIDDEN) ? "" : lv_label_get_text(notice());
}

std::string corner() {
  lv_obj_t *button = lv_obj_get_child(lv_layer_top(), 0);
  return lv_obj_has_flag(button, LV_OBJ_FLAG_HIDDEN) ? "" : lv_label_get_text(lv_obj_get_child(button, 0));
}

void check_text(const std::string &name, const std::string &got, const std::string &want) {
  if (got == want) ok(name.c_str());
  else bad(name.c_str(), "wanted \"" + want + "\", got \"" + got + "\"");
}

std::string current() { return jsvm_app_current() ? jsvm_app_current() : "built-in"; }

void type(const std::string &text) { host_serial_type(text); }

// In pieces that the port has room for, as push.ps1 does.
void send(const std::string &text) {
  for (size_t at = 0; at < text.size(); at += 4000) {
    type(text.substr(at, 4000));
    turn();
  }
}

std::string upload(const std::string &path, const std::string &text) {
  return "app-begin " + path + "\n" + text + "\napp-end\n";
}

void an_app_that_hangs() {
  size_t mark = boot(kLauncher, "sys.onExit(() => console.log('up=saved')); lv.timer(20, () => { sys.launch('/apps/it.js'); while (true) {} });");
  check_text("app: nothing is said at first", noticed(), "");
  jsvm_app_request("/apps/it.js");
  turn();
  check_text("app: it runs", current(), "/apps/it.js");
  hang();
  check_text("app: the launcher takes its place", current(), "/app.js");
  check("app: which is said over serial", host_serial_contains_since(mark, "[app] a call did not return while /apps/it.js ran, opening the launcher\n"));
  check_text("app: and on the screen", noticed(), "/apps/it.js was ended: it did not return for 5 s");
  check_eq("app: its exit handler has run", times(mark, "up=saved\n"), 1);
  check_eq("app: the launch it asked for has not", times(mark, "[app] running /apps/it.js\n"), 1);
  turn(900);
  check("app: the message stays for a while", !noticed().empty());
  turn(200);
  check_text("app: and goes", noticed(), "");
  check_text("app: the launcher stays", current(), "/app.js");

  mark = boot(kLauncher, kHangs);
  type("app-begin /apps/it.js\nwhile (true) {}\napp-end\n");
  hang();
  check_text("push: one that hangs as it starts gives way to the launcher", current(), "/app.js");
  check("push: and is reported as failed", host_serial_contains_since(mark, "[js] /apps/it.js: eval FAILED in "));
  check_text("push: with the message", noticed(), "/apps/it.js was ended: it did not return for 5 s");

  mark = boot(kLauncher, "sys.launch('/apps/it.js'); throw new Error('no');");
  jsvm_app_request("/apps/it.js");
  turn(3);
  check_eq("throw: a script that asks for a launch and throws is not started again", times(mark, "[app] running /apps/it.js\n"), 1);
  check_text("throw: the launcher stays", current(), "/app.js");
  check_text("throw: and that is no hang", noticed(), "");
}

// It is an error like one that a handler throws: said, and not held against the script.
void a_rejection_that_nobody_handles() {
  const std::string said = "[js] ERROR: a promise was rejected and nothing handled it: Error: ";
  const char kRejects[] = "const fail = async what => { throw new Error(what); }; fail('start'); lv.timer(20, () => { fail('later'); }, { once: true }); sys.onExit(() => { fail('exit'); });";
  for (const bool launcher : {true, false}) {
    const std::string name = launcher ? "rejected by the launcher" : "rejected by an app";
    const char *path = launcher ? "/app.js" : "/apps/it.js";
    size_t mark = boot(launcher ? kRejects : kLauncher, kRejects, !launcher);
    turn(5);
    check_eq((name + ": as it starts").c_str(), times(mark, said + "start\n"), 1);
    check_eq((name + ": and later").c_str(), times(mark, said + "later\n"), 1);
    check_text(name + ": it stays", current(), path);
    check_text(name + ": with no message on the screen", noticed(), "");
    mark = host_serial_mark();
    jsvm_app_request("/apps/other.js");
    put("/apps/other.js", "1;");
    turn();
    const std::string got = host_serial_since(mark);
    check((name + ": one of its exit handler is said before the next one runs").c_str(),
          got.find(said + "exit\n") < got.find("[app] running /apps/other.js\n"));
  }
  size_t mark = boot(nullptr, nullptr);
  type("Promise.reject(new Error('typed'))\n");
  turn();
  check_text("rejected on the built-in screen: which is up", current(), "built-in");
  check("rejected on the built-in screen: behind the answer",
        host_serial_contains_since(mark, ("[repl] [object Promise]\n" + said + "typed\n").c_str()));
  mark = boot(kLauncher, "Promise.reject(new Error('first')); throw new Error('then');", true);
  turn(3);
  check_eq("rejected by an app that then throws: it is said too", times(mark, said + "first\n"), 1);
  check_text("rejected by an app that then throws: and the launcher is up", current(), "/app.js");
}

// The way out of these must not need a PC.
void a_board_that_boots_into_it() {
  size_t mark = boot(kLauncher, kHangs, true);
  check_text("pin: the launcher comes up", current(), "/app.js");
  check_text("pin: and says why", noticed(), "/apps/it.js was ended: it did not return for 5 s");
  check("pin: over serial too",
        host_serial_contains_since(mark, "[app] a call did not return while /apps/it.js ran, opening the launcher\n"));
  check("pin: the pin stays", jsvm_pinned_app() && strcmp(jsvm_pinned_app(), "/apps/it.js") == 0);
  check_text("pin: the corner leads back to it", corner(), LV_SYMBOL_LEFT);
  hang(50);
  check_eq("pin: which is not tried again by itself", times(mark, "[app] running /apps/it.js\n"), 1);

  mark = boot(kLauncher, kHangsLater, true);
  check_text("pin, later: it runs", current(), "/apps/it.js");
  check_text("pin, later: with nothing in the corner", corner(), "");
  hang();
  check_text("pin, later: then the launcher", current(), "/app.js");
  hang(50);
  check_eq("pin, later: once", times(mark, "[app] running /apps/it.js\n"), 1);

  mark = boot(kHangs, nullptr);
  check_text("launcher: the built-in screen comes up", current(), "built-in");
  check_text("launcher: and says why", noticed(), "/app.js was ended: it did not return for 5 s");
  turn();
  check_text("launcher: it can be tried again", corner(), LV_SYMBOL_HOME);

  mark = boot(kHangs, kHangs, true);
  check_text("both: the built-in screen comes up", current(), "built-in");
  check_eq("both: after one try each", times(mark, kEnded), 2);

  mark = boot("sys.onExit(() => sys.backlight(5)); lv.timer(20, () => { while (true) {} });", nullptr);
  check_text("launcher, later: with nothing in the corner", corner(), "");
  hang(50);
  check_text("launcher, later: the built-in screen", current(), "built-in");
  check_text("launcher, later: with a way back", corner(), LV_SYMBOL_HOME);
  check_eq("launcher, later: as bright as any, whatever its exit handler did", jsvm_backlight(), JsvmAppConfig().backlight);
  check_eq("launcher, later: it is not tried again by itself", times(mark, "[app] running /app.js\n"), 1);
  type("home\n");
  turn();
  check_text("launcher, later: but when asked for", current(), "/app.js");

  boot(nullptr, nullptr);
  put("/app.js", kLauncher);
  type("lv.timer(20, () => { while (true) {} }); 0\n");
  hang(8);
  check_text("built-in: a line can hang that too", noticed(), "the built-in screen was ended: it did not return for 5 s");
  check_text("built-in: and then the launcher is tried", current(), "/app.js");
}

void the_button() {
  // Down for as long as the script is busy, and up again before that returns.
  boot(kLauncher, "lv.timer(20, () => { for (let i = 0; i < 200000; i++); up(); console.log('up=done'); }, { once: true });");
  jsvm_app_request("/apps/it.js");
  turn();
  JSValue global = JS_GetGlobalObject(jsvm_ctx);
  JS_SetPropertyStr(jsvm_ctx, global, "up", JS_NewCFunction(jsvm_ctx, [](JSContext *, JSValueConst, int, JSValueConst *) {
    host_pin_set(kButton, HIGH);
    return JS_UNDEFINED;
  }, "up", 0));
  JS_FreeValue(jsvm_ctx, global);
  size_t mark = host_serial_mark();
  host_pin_set(kButton, LOW);
  hang();
  check_eq("button: a slow script is let finish", times(mark, "up=done\n"), 1);
  check("button: and is not ended", !times(mark, kEnded));
  check_text("button: a long-press meanwhile counts", current(), "/app.js");

  mark = boot(kHangsLater, nullptr);
  host_pin_set(kButton, LOW);
  hang();
  check_text("button: held while the launcher hangs, it leads out of that", current(), "built-in");
  check_eq("button: and not into it", times(mark, "[app] running /app.js\n"), 1);
  host_pin_set(kButton, HIGH);
  turn(3);
  host_pin_set(kButton, LOW);
  for (int i = 0; i < 80 && times(mark, "[app] running /app.js\n") < 2; i++) turn();
  host_pin_set(kButton, HIGH);
  check_eq("button: the next press does that", times(mark, "[app] running /app.js\n"), 2);

  host_pin_set(kButton, LOW);
  mark = boot(kLauncher, kHangs, true);
  turn(3);
  host_pin_set(kButton, HIGH);
  check_eq("button: held while the board boots, it starts the launcher once", times(mark, "[app] running /app.js\n"), 1);
  turn();
}

void what_somebody_asked_for_meanwhile() {
  size_t mark = boot(kLauncher, kHangsLater);
  put("/apps/other.js", "console.log('up=other');");
  jsvm_app_request("/apps/it.js");
  turn();
  host_clock_advance(20);
  jsvm_app_request("/apps/other.js");
  hang();
  check_text("asked: another app comes instead of the launcher", current(), "/apps/other.js");
  check_eq("asked: at once", times(mark, "[app] running /app.js\n"), 1);
  check_text("asked: and the message with it", noticed(), "/apps/it.js was ended: it did not return for 5 s");

  mark = boot(kLauncher, kHangsLater);
  jsvm_app_request("/apps/it.js");
  turn();
  hang(1);
  type("'line'\n");
  hang();
  check("asked: a line typed meanwhile finds the launcher", host_serial_contains_since(mark, "[repl] line\n"));

  mark = boot(kHangsLater, nullptr);
  type(upload("/app.js", kLauncher));
  hang();
  check_eq("asked: a launcher that is mended while it hangs", times(mark, "up=launcher\n"), 1);
  check_text("asked: is run", current(), "/app.js");
}

// LVGL fails under the script that is running.
void lvgl_fails() {
  if (setjmp(host_restart.back)) return;
  host_restart.armed = true;
  jsvm_lvgl_failed();
}

using RtcMemory = std::vector<unsigned char>;

RtcMemory rtc_memory() {
  const HostRtcMemory rtc = host_rtc_memory();
  return RtcMemory(rtc.at, rtc.at + rtc.size);
}

// The board starts again for this reason, with what was in the memory that a restart leaves
// alone. The host has to take the script down first, which a board that goes down does not.
size_t restart(esp_reset_reason_t reason, const RtcMemory &kept = rtc_memory()) {
  jsvm_stop();
  std::copy(kept.begin(), kept.end(), host_rtc_memory().at);
  host_set_reset_reason(reason);
  return start();
}

bool still_pinned() { return jsvm_pinned_app() && strcmp(jsvm_pinned_app(), "/apps/it.js") == 0; }

const char kUp[] = "console.log('up=it');";

// The board finds out only after a restart, and the same rule holds as for a script that
// hangs: nothing that failed is started again by itself.
void when_the_board_goes_down() {
  static const struct { const char *name, *how; esp_reset_reason_t reason; bool lvgl; } kDown[] = {
      {"lvgl", "LVGL failed", ESP_RST_SW, true},
      {"a crash while lvgl's failure is dealt with", "the board crashed (panic)", ESP_RST_PANIC, true},
      {"a panic", "the board crashed (panic)", ESP_RST_PANIC, false},
      {"the interrupt watchdog", "the board crashed (interrupt watchdog)", ESP_RST_INT_WDT, false},
      {"the task watchdog", "the board crashed (task watchdog)", ESP_RST_TASK_WDT, false},
      {"another watchdog", "the board crashed (watchdog)", ESP_RST_WDT, false},
      {"a lockup", "the board crashed (CPU lockup)", ESP_RST_CPU_LOCKUP, false},
  };
  for (const auto &d : kDown) {
    const auto goes_down = [&] {
      if (d.lvgl) lvgl_fails();
      return restart(d.reason);
    };
    const auto name = [&](const char *what) { return std::string(d.name) + what; };
    const auto said = [&](size_t mark, const char *path, const char *next) {
      return times(mark, std::string("[app] ") + d.how + " while " + path + " ran, " + next + "\n");
    };

    boot(kLauncher, kUp, true);
    size_t mark = goes_down();
    check_text(name(", pinned: the launcher comes up"), current(), "/app.js");
    check_eq(name(", pinned: which is said over serial").c_str(), said(mark, "/apps/it.js", "opening the launcher"), 1);
    check_text(name(", pinned: and on the screen"), noticed(), "/apps/it.js took the board down, which restarted");
    check_eq(name(", pinned: it is not started").c_str(), times(mark, "[app] running /apps/it.js\n"), 0);
    check(name(", pinned: the pin stays").c_str(), still_pinned());
    check_text(name(", pinned: and the corner leads back to it"), corner(), LV_SYMBOL_LEFT);

    mark = goes_down();
    check_text(name(", then under the launcher: the built-in screen"), current(), "built-in");
    check_eq(name(", then under the launcher: is said").c_str(), said(mark, "/app.js", "using the built-in screen"), 1);
    check_eq(name(", then under the launcher: nothing else is started").c_str(), times(mark, "[app] running "), 0);
    check(name(", then under the launcher: the pin stays").c_str(), still_pinned());
    restart(ESP_RST_POWERON);
    check_text(name(", then started by a person: the pinned app is tried again"), current(), "/apps/it.js");
    check_text(name(", then started by a person: with nothing to say"), noticed(), "");

    put("/app.js", kHangs);
    mark = goes_down();
    check_text(name(", pinned, and the launcher hangs: the built-in screen"), current(), "built-in");
    check_eq(name(", pinned, and the launcher hangs: the pinned app is not started").c_str(), times(mark, "[app] running /apps/it.js\n"), 0);

    // The launcher is only running because the pinned app hung.
    boot(kLauncher, kHangs, true);
    mark = goes_down();
    check_text(name(" under the launcher, after a hang: the built-in screen"), current(), "built-in");
    check_eq(name(" under the launcher, after a hang: nothing else is started").c_str(), times(mark, "[app] running "), 0);

    boot(kLauncher, kUp);
    mark = goes_down();
    check_text(name(", no pin, under the launcher: the built-in screen"), current(), "built-in");
    check_eq(name(", no pin, under the launcher: is said").c_str(), said(mark, "/app.js", "using the built-in screen"), 1);

    mark = goes_down();
    check_text(name(" under the built-in screen: the board starts as usual"), current(), "/app.js");
    check_eq(name(" under the built-in screen: is said").c_str(), said(mark, "built-in fallback", "starting as usual"), 1);

    jsvm_app_request("/apps/it.js");
    turn();
    mark = goes_down();
    check_text(name(", no pin, under an app: the board starts as usual"), current(), "/app.js");
    check_eq(name(", no pin, under an app: is said").c_str(), said(mark, "/apps/it.js", "starting as usual"), 1);
    check_text(name(", no pin, under an app: and on the screen"), noticed(), "/apps/it.js took the board down, which restarted");

    boot(kLauncher, kUp, true);
    put("/apps/other.js", "1;");
    jsvm_app_request("/apps/other.js");
    turn();
    mark = goes_down();
    check_text(name(", pinned, under another app: the pinned one starts"), current(), "/apps/it.js");
    check_eq(name(", pinned, under another app: is said").c_str(), said(mark, "/apps/other.js", "starting as usual"), 1);
  }
}

// Somebody restarted the board, or it lost its power, and the script has nothing to do with it.
void when_the_board_is_restarted() {
  static const struct { const char *name; esp_reset_reason_t reason; } kOthers[] = {
      {"no reason", ESP_RST_UNKNOWN}, {"the power", ESP_RST_POWERON}, {"a pin", ESP_RST_EXT}, {"ESP.restart()", ESP_RST_SW},
      {"deep sleep", ESP_RST_DEEPSLEEP}, {"a brownout", ESP_RST_BROWNOUT}, {"SDIO", ESP_RST_SDIO}, {"the USB port", ESP_RST_USB},
      {"JTAG", ESP_RST_JTAG}, {"the fuses", ESP_RST_EFUSE}, {"a glitch", ESP_RST_PWR_GLITCH},
  };
  for (const auto &o : kOthers) {
    for (const bool pinned : {true, false}) {
      const std::string name = std::string("restarted by ") + o.name + (pinned ? ", pinned" : "");
      boot(kLauncher, kUp, pinned);
      const size_t mark = restart(o.reason);
      check_text(name + ": the board starts as usual", current(), pinned ? "/apps/it.js" : "/app.js");
      check_text(name + ": with no message", noticed(), "");
      check_eq((name + ": nor one over serial").c_str(), times(mark, " while "), 0);
    }
  }
  boot(kLauncher, kUp, true);
  lvgl_fails();
  restart(ESP_RST_USB);
  check_text("restarted by the USB port as LVGL fails: the board starts as usual", current(), "/apps/it.js");
}

// What is there after the power was off, or from another build, counts for nothing.
void a_record_that_is_not_whole() {
  boot(kLauncher, kUp, true);
  const RtcMemory whole = rtc_memory();
  const auto as_usual = [](const RtcMemory &kept) {
    restart(ESP_RST_PANIC, kept);
    return current() == "/apps/it.js" && noticed().empty();
  };
  check("record: whole, it counts", !as_usual(whole));
  int wrong = 0;
  for (size_t i = 0; i < whole.size(); i++) {
    RtcMemory one = whole;
    one[i] ^= 0x40;
    if (!as_usual(one)) wrong++;
  }
  check_eq("record: with any one byte changed it does not", wrong, 0);
  for (const int fill : {0x00, 0xff, 0x55}) {
    check(("record: nor is memory full of " + std::to_string(fill) + " one").c_str(), as_usual(RtcMemory(whole.size(), fill)));
  }
}

// It is there while the script is, its first line and its last included, and no longer.
void how_long_the_record_holds() {
  boot(kLauncher, kUp, true);
  static RtcMemory during;
  jsvm_set_watch([] { during = rtc_memory(); });
  host_clock_run(1);
  jsvm_start("for (let i = 0; i < 200000; i++);", "/apps/it.js");
  host_clock_run(0);
  const RtcMemory evaluating = during;
  jsvm_start("sys.onExit(() => { for (let i = 0; i < 200000; i++); });", "/apps/it.js");
  during.clear();
  host_clock_run(1);
  jsvm_stop();
  host_clock_run(0);
  const RtcMemory leaving = during, left = rtc_memory();
  check("holds: the script was looked at", !evaluating.empty() && !leaving.empty());
  restart(ESP_RST_PANIC, evaluating);
  check_text("holds: a script that crashes as it is evaluated is left out", current(), "/app.js");
  restart(ESP_RST_PANIC, leaving);
  check_text("holds: and one that crashes in an exit handler", current(), "/app.js");
  restart(ESP_RST_PANIC, left);
  check_text("holds: between two scripts nobody has", current(), "/apps/it.js");

  jsvm_stop();
  lvgl_fails();
  restart(ESP_RST_SW);
  check_text("holds: nor when LVGL fails there", current(), "/apps/it.js");
  check_text("holds: and nothing is said of it", noticed(), "");
}

// A script that got no VM never ran, so a crash that comes before the next one is not its doing.
void a_start_that_gets_no_vm() {
  static const struct { const char *name, *says; } kFails[] = {
      {"no runtime", "[js] runtime creation failed"},
      {"no stack", "[js] the task has "},
      {"no context", "[js] context creation failed"},
  };
  for (const auto &f : kFails) {
    boot(kLauncher, kUp, true);
    jsvm_stop();
    bool failed = false, started = true;
    size_t mark = host_serial_mark();
    if (f.name == std::string("no stack")) {
      host_set_task_stack(4096);
      started = jsvm_start("1;", "/apps/it.js");
      host_set_task_stack(kHostTaskStackBytes);
      failed = host_serial_contains_since(mark, f.says);
    } else {
      // With more and more memory, up to the first time that it fails at this step.
      for (size_t left = 0; left < 256 * 1024 && !failed; left += 1024) {
        void *rest = heap_caps_malloc(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) - left, MALLOC_CAP_SPIRAM);
        mark = host_serial_mark();
        started = jsvm_start("1;", "/apps/it.js");
        failed = host_serial_contains_since(mark, f.says);
        heap_caps_free(rest);
      }
    }
    const std::string name = f.name;
    check((name + ": the start fails there").c_str(), failed && !started && !jsvm_running());
    check((name + ": and nothing is watched").c_str(), host_watchdog.watched == nullptr);
    restart(ESP_RST_PANIC);
    check_text(name + ": a crash after it is not held against the script", current(), "/apps/it.js");
    check_text(name + ": and nothing is said of it", noticed(), "");
  }
}

// One allocation of a start after the other fails, alone and then with all that come after it,
// from the first of the runtime to the last of the modules. The engine does not tell of every
// one, and with one missing a script would run without something it can count on.
void a_start_that_runs_out_of_memory() {
  constexpr size_t kNone = size_t(1) << 30, kTooMany = 10000;
  boot(kLauncher, kUp, true);
  jsvm_stop();
  const size_t live = host_heap_live_bytes();
  size_t all = 0;  // how many a start makes before the script
  for (const size_t count : {size_t(1), kNone}) {
    const std::string name = count == 1 ? "memory: one allocation fails" : "memory: none is left from one on";
    int going = 0, told = 0, kept = 0, tried = 0;
    bool context = false;  // one has failed there
    for (all = 0; all < kTooMany; all++) {
      const size_t mark = host_serial_mark();
      host_heap_refuse(all, count);
      const bool started = jsvm_start("1;", "/apps/it.js");
      host_heap_refuse(0, 0);
      if (host_serial_contains_since(mark, "[js] vm ready")) break;
      tried++;
      if (started || jsvm_running() || host_watchdog.watched) going++;
      if (host_heap_live_bytes() != live) kept++;
      const int no_context = times(mark, "[js] context creation failed (");
      if (no_context + times(mark, "[js] runtime creation failed (") + times(mark, "[js] setting up the VM failed (") == 1) told++;
      // The first of the context is the context, and the next is its table of prototypes.
      // JS_NewContextRaw() frees the context when that fails, but leaves it on a list that
      // JS_FreeRuntime() goes through. So that one is left out here.
      if (no_context && !context) all++;
      context = context || no_context;
    }
    jsvm_stop();
    check((name + ": a start with all of them gets through").c_str(), all < kTooMany && tried > 1000);
    check_eq((name + ": any other ends with no VM and nobody watched").c_str(), going, 0);
    check_eq((name + ": and says so, once").c_str(), told, tried);
    check_eq((name + ": and keeps no memory").c_str(), kept, 0);
  }

  // One of the last, which is in the modules.
  const size_t last = host_serial_mark();
  host_heap_refuse(all - 100, 1);
  jsvm_start("1;", "/apps/it.js");
  host_heap_refuse(0, 0);
  check_eq("memory: a start that fails once there is a context", times(last, "[js] setting up the VM failed ("), 1);
  restart(ESP_RST_PANIC);
  check_text("memory: a crash after such a start is not held against the script", current(), "/apps/it.js");
  check_text("memory: and nothing is said of it", noticed(), "");

  boot(kLauncher, kUp);
  const size_t mark = host_serial_mark();
  jsvm_app_request("/apps/it.js");
  host_heap_refuse(all - 100, 1);
  turn();
  host_heap_refuse(0, 0);
  check_eq("memory: an app that gets no VM", times(mark, "[js] setting up the VM failed ("), 1);
  check_eq("memory: is not run", times(mark, "up=it\n"), 0);
  check_eq("memory: and gives way to the launcher", times(mark, "[app] falling back to the launcher\n"), 1);
  check_eq("memory: which is", times(mark, "up=launcher\n"), 1);
  check_text("memory: what runs then", current(), "/app.js");
}

// Where the timeout cannot be set, the one that is there is shorter than what a script may
// take. Before any other script, since it is set only once.
void a_watchdog_that_cannot_be_set() {
  host_watchdog.refuses_config = true;
  const size_t mark = host_serial_mark();
  jsvm_start("1;", "/apps/it.js");
  check("watchdog: with a timeout that is not ours nobody is watched", host_watchdog.watched == nullptr);
  check_eq("watchdog: which is said", times(mark, "[js] no task watchdog: "), 1);
  host_watchdog.refuses_config = false;
  jsvm_start("1;", "/apps/it.js");
  check("watchdog: and the next script tries again", host_watchdog.watched != nullptr);
  jsvm_stop();
}

// How often the watchdog is fed while fn runs.
template <typename Fn>
uint32_t fed_by(Fn fn) {
  const uint32_t before = host_watchdog.fed;
  fn();
  return host_watchdog.fed - before;
}

const char kSpins[] = "while (true) {}\n";

// What the watchdog does to the board is for the board to show. Here is whom it watches, and
// that it is fed after every piece of work, so that what takes long by being much is no hang.
void the_watchdog() {
  boot(kLauncher, kUp);
  check_text("watchdog: it watches the script that runs", host_watchdog.watched ? host_watchdog.watched : "nobody", "/app.js");
  jsvm_app_request("/apps/it.js");
  turn();
  check_text("watchdog: and the next one", host_watchdog.watched ? host_watchdog.watched : "nobody", "/apps/it.js");
  check_eq("watchdog: it has the layer's timeout", host_watchdog.config.timeout_ms, kJsvmHangMs);
  check("watchdog: and restarts the board", host_watchdog.config.trigger_panic);
  check_eq("watchdog: the idle task of the first core stays watched", host_watchdog.config.idle_core_mask, 1);
  check_eq("watchdog: it is set once for all scripts", host_watchdog.configured, 1);
  jsvm_stop();
  check("watchdog: with no script it watches nobody", host_watchdog.watched == nullptr);
  check_eq("watchdog: nor is it fed then", fed_by([] { jsvm_pump(); jsvm_feed_watchdog(); }), 0);

  boot(kLauncher, kUp);
  lv_refr_now(nullptr);
  check_eq("watchdog: a pass with nothing to do feeds it", fed_by([] { jsvm_pump(); }), 1);
  check_eq("watchdog: so does a call into script, as it begins and ends", fed_by([] { JsvmScriptCall call; }), 2);
  check_eq("watchdog: and one inside another does not", fed_by([] { JsvmScriptCall call; JsvmScriptCall inside; }), 2);

  // Each of these has 5 seconds.
  host_watchdog_longest();
  for (int i = 0; i < 10; i++) type(kSpins);
  hang(1);
  const uint32_t lines = host_watchdog_longest();
  check("watchdog: ten lines that hang, in one pass, are ten stretches", lines >= 5000 && lines < 7000);

  // What the host does before and after a call is a stretch of its own.
  host_clock_advance(20000);
  host_clock_run(100);
  jsvm_repl_line(kSpins);
  host_clock_run(0);
  host_clock_advance(20000);
  const uint32_t around = host_watchdog_longest();
  check("watchdog: nor does a call count with what is before and after it", around >= 20000 && around < 22000);

  jsvm_start("sys.onExit(() => { while (true) {} });", "/apps/it.js");
  host_watchdog_longest();
  host_clock_advance(20000);
  host_clock_run(100);
  jsvm_stop();
  host_clock_run(0);
  const uint32_t leaving = host_watchdog_longest();
  check("watchdog: nor do the exit handlers", leaving >= 20000 && leaving < 21000);

  boot(kLauncher, kUp);
  for (int i = 0; i < 20; i++) put("/many/" + std::to_string(i) + ".txt", "x");
  check("watchdog: a long folder feeds it for each file", fed_by([] { jsvm_repl_line("fs.list('/many').length"); }) >= 20);
  type("ls /many\n");
  check("watchdog: and so does ls", fed_by([] { jsvm_app_service(); }) >= 20);
  const std::string text(300 * 1024, 'x');
  g_sd.host_most_at_once = 0;
  check("watchdog: a long file does for each piece",
        fed_by([&] { jsvm_write_file(g_sd, "/long.txt", text.data(), text.size(), false, kJsvmCardSector); }) >= 5);
  check_eq("watchdog: of 64 KB", g_sd.host_most_at_once, 64 * 1024);
  check("watchdog: and is written whole", read("/long.txt") == text);
  const auto words = [](const char *line) { return fed_by([&] { jsvm_repl_line(line); }); };
  check_eq("watchdog: a long line does for each word",
           words("console.log(1, 2, 3, 4, 5, 6, 7, 8, 9, 10)") - words("console.log(1)"), 9);
  check_eq("watchdog: and an error for its text", words("throw 1") - words("1"), 1);
  jsvm_repl_line("for (let i = 0; i < 20; i++) lv.label(lv.screen(), { text: 'x', y: i * 8 });");
  type("tree\n");
  check("watchdog: tree does for each widget", fed_by([] { jsvm_app_service(); }) >= 21);
  lv_obj_invalidate(lv_screen_active());
  check("watchdog: and a frame for each thing that is drawn", fed_by([] { lv_refr_now(nullptr); }) >= 20);
  check_eq("watchdog: nobody is fed who is not watched", host_watchdog.mistakes, 0);

  lv_layer_t empty = {};
  lv_draw_unit_t *const renderer = LV_GLOBAL_DEFAULT()->draw_info.unit_head;
  check_eq("watchdog: but not LVGL looking for something to draw where there is nothing",
           fed_by([&] { renderer->dispatch_cb(renderer, &empty); }), 0);

  jsvm_stop();
  host_watchdog.refuses_users = true;
  const size_t mark = boot(kLauncher, kUp);
  turn(3);
  jsvm_stop();
  host_watchdog.refuses_users = false;
  check_eq("watchdog: a board that has none says so", times(mark, "[js] no task watchdog: "), 1);
  check_eq("watchdog: and runs the script", times(mark, "up=launcher\n"), 1);
  check_eq("watchdog: which feeds nobody", host_watchdog.mistakes, 0);
}

void an_upload_that_does_not_fit() {
  size_t mark = boot(kLauncher, nullptr);
  type(upload("/apps/it.js", "console.log('up=it');"));
  turn();
  check_eq("upload: what is stored is said to be", times(mark, "[app] wrote 22 bytes to /apps/it.js\n"), 1);
  check_text("upload: and runs", current(), "/apps/it.js");

  mark = boot(kLauncher, nullptr);
  g_sd.host_set_capacity(strlen(kLauncher) + 10);
  type(upload("/apps/it.js", "console.log('up=it');"));
  turn();
  check_eq("upload: one that does not fit is said to have failed", times(mark, "[app] write to /apps/it.js FAILED\n"), 1);
  check_text("upload: and is not run", current(), "/app.js");
  check_text("upload: nothing of it stays", names("/apps"), "");

  mark = boot(kLauncher, nullptr);
  g_sd.host_set_capacity(2 * strlen(kLauncher));
  send(upload("/app.js", kLauncher));  // a line break too long
  check_eq("upload: one that has no room beside the old file has failed too", times(mark, "[app] write to /app.js FAILED\n"), 1);
  check_text("upload: the old file is as it was", read("/app.js"), kLauncher);
  check_text("upload: and alone", names("/"), "app.js ");
}

// The script behind comments of at least so many bytes.
std::string longer(const std::string &script, size_t bytes) {
  std::string text;
  while (text.size() < bytes) text += "// 0123456789012345678901234567890123456789\n";
  return text + script;
}

// The power goes after every number of changes that an upload makes to the card, one after
// the other. Then the board starts again.
void an_upload_that_is_cut_off() {
  const std::string script = longer("console.log('up=new');", 6000);  // two pieces to write
  const std::string stored = script + "\n";

  std::string left, ran;
  for (size_t changes = 0; changes < 8; changes++) {
    size_t mark = boot(kLauncher, "", false);
    g_sd.host_cut_after(changes);
    send(upload("/app.js", script));
    if (times(mark, "[app] wrote ") != (changes >= 6)) bad("cut: it is said to be stored when it is", std::to_string(changes));
    const std::string text = read("/app.js");
    left += text == kLauncher ? "old " : text == stored ? "new " : text.empty() ? "none " : "part ";
    mark = start();
    ran += times(mark, "up=launcher\n") ? "old " : times(mark, "up=new\n") ? "new " : "none ";
    if (names("/") != "app.js apps " || (read("/app.js") != kLauncher && read("/app.js") != stored))
      bad("cut: one whole launcher is all there is", std::to_string(changes) + ": " + names("/"));
    const int finished = times(mark, "[app] an upload to /app.js was cut off, putting the new file in place\n");
    const int removed = times(mark, "[app] an upload to /app.js was cut off, removing what came of it\n");
    if (finished != (changes == 5) || removed != (changes >= 1 && changes <= 4)) bad("cut: what is done about it is said", std::to_string(changes));
  }
  // The temporary file made, both pieces written, that said to be whole by its name, the old
  // one removed, the new one renamed.
  check_text("cut: the launcher is the old one or the new one, or away for a moment", left, "old old old old old none new new ");
  check_text("cut: and the next start has one of them", ran, "old old old old old new new new ");

  std::string apps, listed;
  for (size_t changes = 0; changes < 6; changes++) {
    boot(kLauncher, nullptr);
    put("/apps/other.js", "");
    g_sd.host_cut_after(changes);
    send(upload("/apps/it.js", script));
    const std::string during = names("/apps");
    listed += during.find("it.js ") == std::string::npos ? "no " : "yes ";
    start();
    const std::string all = names("/apps");
    apps += all == "other.js " ? "no " : all == "it.js other.js " && read("/apps/it.js") == stored ? "yes " : all;
  }
  for (const bool card : {true, false}) {
    const std::string cut = "[app] an upload to " + std::string(card ? "" : "flash:") + "/app.js was cut off, ", name = card ? "cut: on the card, " : "cut: in flash, ";
    fs::FS &fs = card ? g_sd : g_flash;
    boot(nullptr, nullptr);
    put("/app.js.upload-over", kLauncher, fs);
    size_t mark = start();
    check_eq((name + "where a file is put in place is said").c_str(), times(mark, cut + "putting the new file in place\n"), 1);
    put("/app.js.upload-over", kLauncher, fs);
    fs.host_fail_remove();
    mark = start();
    check_eq((name + "and where one could not be removed").c_str(), times(mark, cut + "removing what came of it FAILED\n"), 1);
  }
  check_text("cut: a new app is not listed before it is whole", listed, "no no no no yes yes ");
  check_text("cut: and what was there of it goes", apps, "no no no no yes yes ");
}

void an_upload_that_gets_no_folder() {
  for (const bool card : {true, false}) {
    const std::string at = card ? "" : "flash:", name = card ? "mkdir: on the card, " : "mkdir: in flash, ";
    boot(kLauncher, nullptr);
    fs::FS &fs = card ? g_sd : g_flash;
    put("/apps", "a file", fs);
    size_t mark = host_serial_mark();
    send(upload(at + "/apps/more/it.js", "1;"));
    check_eq((name + "the folder that could not be made is named with where it is").c_str(), times(mark, "[fs] mkdir " + at + "/apps/more FAILED\n"), 1);
    check_eq((name + "and the upload has failed").c_str(), times(mark, "[app] write to " + at + "/apps/more/it.js FAILED\n"), 1);
  }
  // Without a card a path with no prefix is in flash as well.
  boot(nullptr, nullptr);
  put("/apps", "a file", g_flash);
  const size_t mark = start(nullptr);
  send(upload("/apps/more/it.js", "1;"));
  check_eq("mkdir: with no card it is said to be in flash", times(mark, "[fs] mkdir flash:/apps/more FAILED\n"), 1);
}

void an_upload_that_meets_an_error() {
  size_t mark = boot(kLauncher, nullptr);
  g_sd.host_fail_close();
  send(upload("/app.js", "console.log('up=new');"));
  check_eq("error: a file that cannot be closed is not stored", times(mark, "[app] write to /app.js FAILED\n"), 1);
  check_text("error: and leaves the old one", read("/app.js"), kLauncher);
  check_text("error: alone", names("/"), "app.js ");

  mark = boot(kLauncher, nullptr);
  g_sd.host_fail_remove();
  send(upload("/app.js", "console.log('up=new');"));
  check_eq("error: nor is one whose old file does not go", times(mark, "[app] write to /app.js FAILED\n"), 1);
  check_text("error: which stays", read("/app.js"), kLauncher);
  mark = start();
  check_eq("error: and runs the next time", times(mark, "up=launcher\n"), 1);
  check_text("error: with the new one removed", names("/"), "app.js ");

  mark = boot(kLauncher, nullptr);
  g_sd.host_fail_rename();
  send(upload("/app.js", "console.log('up=new');"));
  check_eq("error: nor one that cannot be said to be whole", times(mark, "[app] write to /app.js FAILED\n"), 1);
  check_text("error: which leaves the old one", read("/app.js"), kLauncher);
  check_text("error: alone too", names("/"), "app.js ");

  mark = boot(kLauncher, nullptr);
  g_sd.host_fail_rename(2);
  send(upload("/app.js", "console.log('up=new');"));
  check_eq("error: nor one that does not get its name", times(mark, "[app] write to /app.js FAILED\n"), 1);
  check_text("error: the launcher that runs goes on", current(), "/app.js");
  g_sd.host_fail_rename();
  mark = start();
  check_eq("error: a start that cannot give it that either says so",
           times(mark, "[app] an upload to /app.js was cut off, putting the new file in place FAILED\n"), 1);
  check_text("error: and still has a screen", current(), "built-in");
  mark = start();
  check_eq("error: the start after that has the new one", times(mark, "up=new\n"), 1);
  check_text("error: under its name", names("/"), "app.js ");

  // A part of a file that could not even be removed is still never taken for a whole one,
  // whatever becomes of the old file.
  mark = boot(kLauncher, "console.log('up=old');");
  g_sd.host_fail_close();
  g_sd.host_fail_remove();
  send(upload("/apps/it.js", "console.log('up=new');"));
  check_eq("error: two at once are a failure like one", times(mark, "[app] write to /apps/it.js FAILED\n"), 1);
  check_text("error: with the old file as it was", read("/apps/it.js"), "console.log('up=old');");
  send("rm /apps/it.js\n");
  start();
  check_text("error: and no part of the new one in its place later", names("/apps"), "");

  // What such an error left is in the way of the next upload, but no longer than that.
  for (const bool there : {true, false}) {
    const std::string name = there ? "left: beside the old file, " : "left: in place of the old file, ";
    boot(kLauncher, there ? "1;" : nullptr);
    put("/apps/it.js.upload-over", "console.log('up=left');");
    g_sd.host_cut_after(there ? 3 : 2);  // that one removed, if it may be, and the new one written
    send(upload("/apps/it.js", "console.log('up=new');"));
    mark = start();
    jsvm_app_request("/apps/it.js");
    turn();
    check_text(name + "it is given up only for a file that is whole", read("/apps/it.js"), there ? "1;" : "console.log('up=left');");
    put("/apps/it.js.upload-over", "console.log('up=left');");
    if (!there) g_sd.remove("/apps/it.js");
    mark = host_serial_mark();
    send(upload("/apps/it.js", "console.log('up=new');"));
    check_eq((name + "the next upload is stored").c_str(), times(mark, "up=new\n"), 1);
    check_text(name + "and alone", names("/apps"), "it.js ");
  }

  mark = boot(kLauncher, nullptr);
  g_sd.mkdir("/apps");
  send(upload("/apps", "x"));
  check_eq("error: a directory is not replaced", times(mark, "[app] write to /apps FAILED\n"), 1);
  check_eq("error: which is said to be one", times(mark, "[fs] /apps is a folder, and in the way of the upload\n"), 1);
  File apps = g_sd.open("/apps");
  check("error: and stays one", apps.isDirectory());
  check_text("error: with nothing beside it", names("/"), "app.js apps ");

  mark = boot(kLauncher, nullptr);
  String::host_longest = strlen("app-begin /app.js");
  send(upload("/app.js", "1;"));
  String::host_longest = SIZE_MAX;
  check_eq("error: without memory for the temporary name nothing is written", times(mark, "[app] write to /app.js FAILED\n"), 1);
  check_text("error: and never under the name itself", read("/app.js"), kLauncher);
}

// Where the start of the board looks for what an upload left, and what it leaves alone.
void what_a_start_finishes() {
  boot(kLauncher, nullptr);
  for (fs::FS *f : {&g_sd, &g_flash}) {
    f->mkdir("/apps");
    put("/apps/it.js.upload-over", "console.log('up=it');", *f);
    put("/own/pinned.js.upload-over", "console.log('up=pinned');", *f);
    put("/apps/x.js.upload-new", "x", *f);
    put("/.upload-over", "x", *f);
    put("/film.upload", "x", *f);
    put("/focus/log.upload-new", "x", *f);
    f->mkdir("/apps/d.upload-new");
  }
  jsvm_set_pinned_app("flash:/own/pinned.js");
  size_t mark = start();
  check_eq("start: a pinned app is finished in time to run", times(mark, "up=pinned\n"), 1);
  for (fs::FS *f : {&g_sd, &g_flash}) {
    const char *where = f == &g_sd ? "start, card: " : "start, flash: ";
    check_text(std::string(where) + "the apps", names("/apps", *f), "d.upload-new it.js ");
    check_text(std::string(where) + "the pinned app", names("/own", *f), "pinned.js ");
    check_text(std::string(where) + "a file elsewhere is nobody's business", names("/focus", *f), "log.upload-new ");
    check_text(std::string(where) + "the root", names("/", *f), f == &g_sd ? "app.js apps film.upload focus own " : "apps film.upload focus own ");
  }

  boot(kLauncher, nullptr);
  jsvm_set_pinned_app("nowhere");
  mark = start();
  check_eq("start: a pin with no folder in it leaves the launcher", times(mark, "up=launcher\n"), 1);
  jsvm_set_pinned_app(nullptr);
}

// The names of those files are nobody else's.
void a_name_that_is_the_firmwares() {
  size_t mark = boot(kLauncher, nullptr);
  send(upload("/x.upload-new", "1;"));
  check_eq("names: an upload cannot have one", times(mark, "[app] write to /x.upload-new FAILED\n"), 1);
  check_eq("names: which is said", times(mark, "[fs] names ending in .upload-new and .upload-over are the firmware's\n"), 1);
  check_text("names: and leaves nothing", names("/"), "app.js ");
  mark = host_serial_mark();
  send(upload("/a/x.js.upload-over/it.js", "1;"));
  check_eq("names: nor can a folder that it would make", times(mark, "[fs] names ending in .upload-new and .upload-over are the firmware's\n"), 1);
  check_text("names: which is not made", names("/a"), "");
}

// FatFs ends a path at a control character, and one that is too long where its buffer ends. So
// the file that is there has the path that would be left.
void a_path_that_would_be_cut() {
  using namespace std::string_literals;
  const std::string file = "/apps/it.js", old = "console.log('up=old');";
  const std::string control = "[fs] path has a control character in it, and the filesystem would end it there\n";
  const std::string too_long = "[fs] path is too long, and the filesystem would cut it\n";
  std::string deep;
  for (int i = 0; i < 5; i++) deep += "/" + std::string(200, 'y');
  for (fs::FS *f : {&g_sd, &g_flash}) {
    const std::string at = f == &g_sd ? "" : "flash:";
    // Sends a line or an upload that is refused for this reason and changes nothing.
    const auto refused = [&](const std::string &what, const std::string &text, const std::string &why, const std::string &answer) {
      f->host_cut_after(100);
      const size_t mark = host_serial_mark();
      send(text);
      const std::string name = "cut off, " + what + (f == &g_sd ? ", card" : ", flash");
      check_eq((name + ": nothing is changed").c_str(), static_cast<int>(f->host_cut_after(SIZE_MAX)), 100);
      check_eq((name + ": the reason is said").c_str(), times(mark, why), 1);
      check_eq((name + ": and that it failed").c_str(), times(mark, answer), 1);
      check_text(name + ": the launcher goes on", current(), "/app.js");
    };
    boot(kLauncher, nullptr);
    put(file, old, *f);
    check_text("cut off: the filesystem here ends a path as the board's does", read("/apps/it.js\tx", *f) + read("/apps/it.js\x1f/x", *f) + names("/apps\n/x", *f) + names("/\x01x", *f).substr(0, 4), old + old + "it.js " + (f == &g_sd ? "app." : "apps"));
    f->rename("/apps/it.js", "/apps/IT.js\tx");
    check_text("cut off: and a new name too", names("/apps", *f), "IT.js ");
    f->rename("/apps/IT.js", "/apps/it.js");
    for (const std::string &tail : {"\t"s, "\tx"s, "\x01x"s, "\x1f"s, "\0"s, "\0x"s}) {
      // A line on serial shows a path as far as C reads it.
      const std::string path = at + file + tail, shown = path.c_str();
      const std::string what = std::to_string(tail[0]) + (tail.size() == 1 ? " at the end" : " in the middle");
      refused("an upload to one with " + what, upload(path, "1;"), control, "[app] write to " + shown + " FAILED\n");
      refused("rm of one with " + what, "rm " + path + "\n", control, "[fs] rm " + shown + " FAILED\n");
      refused("ls of one with " + what, "ls " + at + "/apps" + tail + "\n", control, " is not a directory\n");
    }
    refused("an upload with one in a folder", upload(at + "/new\t/x/it.js", "1;"), control, "/x/it.js FAILED\n");
    check_text("cut off: the file is as it was", read(file.c_str(), *f), old);

    const std::string longest = deep + "/" + std::string(18, 'x');  // 1024 bytes
    put(longest, old, *f);
    refused("rm of one that is a byte too long", "rm " + at + longest + "x\n", too_long, "x FAILED\n");
    check_text("cut off: a path of 1024 bytes is whole", read(longest.c_str(), *f), old);
    check_text("cut off: and not the one of 1023", read(longest.substr(0, 1023).c_str(), *f), "");
    check_text("cut off: and the filesystem here cuts one that is longer", read((longest + "x").c_str(), *f), old);
    const size_t mark = host_serial_mark();
    send("rm " + at + longest + "\n");
    check_eq("cut off: and can be removed", times(mark, "x ok\n"), 1);
    check_text("cut off: as it is then", names(deep.c_str(), *f), "");
    // Twelve of them are for what comes behind the name of an upload until it is whole.
    refused("an upload to one that is a byte too long", upload(at + deep + "/it12.js", "1;"), too_long, "/it12.js FAILED\n");
    const size_t sent = host_serial_mark();
    send(upload(at + deep + "/it1.js", "1;"));
    send(upload(at + deep + "/it1.js", "2;"));
    check_eq("cut off: an upload to one of 1012 bytes is stored, over an old one too", times(sent, "[app] wrote 3 bytes to "), 2);
    check_text("cut off: under its name", names(deep.c_str(), *f), "it1.js ");
    check_text("cut off: and whole", read((deep + "/it1.js").c_str(), *f), "2;\n");
  }
}

// FatFs finds a file by its short name as well, which has no accents. What runs, is written and
// is removed is what was named, or nothing. So it is with a slash at the end, which only the path
// of a folder can have.
void a_path_that_leads_to_another() {
  const std::string it = "/apps/it.js", accent = "/apps/ít.js", old = "console.log('up=old');";
  const std::string taken = "[fs] another file or folder there has the same short name, and the filesystem cannot hold both\n";
  const std::string slash = "[fs] path ends in a slash, and only that of a folder can\n";
  for (fs::FS *f : {&g_sd, &g_flash}) for (const bool first : {false, true}) {
    const std::string at = f == &g_sd ? "" : "flash:", there = first ? accent : it, other = first ? it : accent;
    const std::string name = "another, " + at + other + " for " + there + ": ", dir = "/ápps";
    boot(kLauncher, nullptr);
    put(there, old, *f);
    const std::string before = names("/apps", *f);
    check_text(name + "the filesystem here takes one for the other", read(other.c_str(), *f) + names(dir.c_str(), *f), old + before);
    // Sends this, which has one answer and changes nothing.
    const auto refused = [&](const std::string &what, const std::string &text, const std::string &answer, const std::string &why = "") {
      f->host_cut_after(100);
      const size_t mark = host_serial_mark();
      send(text);
      check_eq((name + what + " changes nothing").c_str(), static_cast<int>(f->host_cut_after(SIZE_MAX)), 100);
      check_eq((name + what + " says so").c_str(), times(mark, answer), 1);
      check_eq((name + what + " says why").c_str(), times(mark, taken) + times(mark, slash), why.empty() ? 0 : times(mark, why));
      check_eq((name + what + " says why once").c_str(), why.empty() ? 1 : times(mark, why), 1);
      check_text(name + what + " leaves the launcher", current(), "/app.js");
    };
    const auto failed = [&](const std::string &path) { return "[app] write to " + at + path + " FAILED\n"; };
    refused("an upload", upload(at + other, "1;"), failed(other), taken);
    refused("an upload to the other folder", upload(at + dir + "/new.js", "1;"), failed(dir + "/new.js"), taken);
    refused("an upload to a folder below it", upload(at + dir + "/more/new.js", "1;"), failed(dir + "/more/new.js"), taken);
    refused("an upload with a slash", upload(at + there + "/", "1;"), failed(there + "/"), slash);
    refused("a new upload with a slash", upload(at + "/apps/new.js/", "1;"), failed("/apps/new.js/"), slash);
    refused("an upload to a folder with a slash", upload(at + "/apps/", "1;"), failed("/apps/"), slash);
    refused("rm", "rm " + at + other + "\n", "[fs] rm " + at + other + " FAILED\n");
    refused("rm in the other folder", "rm " + at + dir + "/" + there.substr(6) + "\n", "[fs] rm " + at + dir + "/" + there.substr(6) + " FAILED\n");
    refused("rm with a slash", "rm " + at + there + "/\n", "[fs] rm " + at + there + "/ FAILED\n");
    refused("ls", "ls " + at + dir + "\n", "[fs] " + at + dir + " is not a directory\n");
    size_t mark = host_serial_mark();
    send("ls " + at + "/apps\nls " + at + "/apps/\nls " + at + "/apps\\\n");
    check_eq((name + "ls takes a slash").c_str(), times(mark, "  " + there.substr(6) + " "), 3);
    for (const std::string &path : {at + other, at + there + "/"}) {
      mark = host_serial_mark();
      jsvm_app_request(path.c_str());
      turn();
      check_eq((name + "a launch of " + path + " finds nothing").c_str(), times(mark, "[app] " + path + " not found\n"), 1);
      check_eq((name + "and runs nothing").c_str(), times(mark, "up=old\n"), 0);
      check_text(name + "but the launcher", current(), "/app.js");
    }
    jsvm_set_pinned_app((at + other).c_str());
    mark = start();
    check_eq((name + "nor does a pin").c_str(), times(mark, "[app] " + at + other + " not found\n"), 1);
    jsvm_set_pinned_app(nullptr);
    check_text(name + "all is as it was", names("/apps", *f) + read(there.c_str(), *f), before + old);

    // Cut off before its old file was removed, and then a PC gave that another name.
    put(other + ".upload-over", "2;", *f);
    mark = start();
    check_eq((name + "a start cannot put a new file in its place").c_str(), times(mark, "[app] an upload to " + at + other + " was cut off, putting the new file in place FAILED\n"), 1);
    check_text(name + "and keeps both", read((other + ".upload-over").c_str(), *f) + read(there.c_str(), *f), "2;" + old);
    f->remove((other + ".upload-over").c_str());
    f->mkdir("/apps/empty");
    mark = host_serial_mark();
    send("rm " + at + "/apps/empty/\n");
    check_eq((name + "rm takes the slash of a folder").c_str(), times(mark, "[fs] rm " + at + "/apps/empty/ ok\n"), 1);
  }
  // One that a PC wrote has the accent in its short name too, and is in nobody's way.
  boot(kLauncher, nullptr);
  g_sd.mkdir("/apps");
  g_sd.host_written_by_a_pc(accent, "\xa1T      JS ", old);
  const size_t pc = host_serial_mark();
  send(upload(it, "console.log('up=new');"));
  check_eq("another: an upload beside one that a PC wrote is stored", times(pc, "[app] wrote 23 bytes to /apps/it.js\n"), 1);
  check_eq("another: and runs", times(pc, "up=new\n"), 1);
  check_text("another: and the other is as it was", g_sd.host_text(accent), old);

  boot(nullptr, nullptr);
  put("/ápp.js", kLauncher);
  start();
  check_text("another: the launcher is what it is called", current(), "built-in");
}

// A folder can have one all the same: made on a PC, or by firmware that did not refuse it.
void a_folder_that_has_such_a_name() {
  for (fs::FS *f : {&g_sd, &g_flash})
    for (const char *ending : {".upload-new", ".upload-over"})
      for (const bool full : {false, true})
        for (const bool there : {false, true}) {
          const std::string dir = std::string("/apps/it.js") + ending;
          const std::string name = "folder: " + std::string(f == &g_sd ? "" : "flash:") + dir + (full ? ", with a file" : ", empty") + (there ? ", beside the old file" : "");
          boot(kLauncher, nullptr);
          f->mkdir("/apps");
          if (there) put("/apps/it.js", "console.log('up=old');", *f);
          f->mkdir(dir.c_str());
          if (full) put(dir + "/mine.txt", "mine", *f);
          const std::string before = names("/apps", *f);
          size_t mark = host_serial_mark();
          f->host_cut_after(100);
          send(upload((f == &g_sd ? "" : "flash:") + std::string("/apps/it.js"), "console.log('up=new');"));
          check_eq((name + ": nothing is changed").c_str(), static_cast<int>(f->host_cut_after(SIZE_MAX)), 100);
          check_eq((name + ": it is said to be in the way").c_str(), times(mark, "[fs] " + std::string(f == &g_sd ? "" : "flash:") + dir + " is a folder, and in the way of the upload\n"), 1);
          check_eq((name + ": and the upload to have failed").c_str(), times(mark, "[app] write to " + std::string(f == &g_sd ? "" : "flash:") + "/apps/it.js FAILED\n"), 1);
          start();
          check_text(name + ": it is there after a start", names("/apps", *f), before);
          if (full) check_text(name + ": with what is in it", read((dir + "/mine.txt").c_str(), *f), "mine");
          if (there) check_text(name + ": and the old file", read("/apps/it.js", *f), "console.log('up=old');");
          if (full) f->remove((dir + "/mine.txt").c_str());
          f->remove(dir.c_str());
          mark = host_serial_mark();
          send(upload((f == &g_sd ? "" : "flash:") + std::string("/apps/it.js"), "console.log('up=new');"));
          check_eq((name + ": without it the upload is stored").c_str(), times(mark, "up=new\n"), 1);
        }

  // Without a card a path with no prefix is in flash as well.
  boot(nullptr, nullptr);
  put("/app.js", kLauncher, g_flash);
  g_flash.mkdir("/apps");
  const size_t mark = start(nullptr);
  send(upload("/apps", "1;"));
  check_eq("folder: with no card it is said to be in flash", times(mark, "[fs] flash:/apps is a folder, and in the way of the upload\n"), 1);
}

// Nobody can say what is in such a file, so nothing takes its place and nothing is removed for
// it, but the upload names it.
void an_upload_that_meets_a_file_it_cannot_open() {
  const std::string path = "/apps/it.js", over = path + ".upload-over", temp = path + ".upload-new";
  const std::string old = "console.log('up=old');", left = "console.log('up=left');", fresh = "console.log('up=new');";
  for (fs::FS *f : {&g_sd, &g_flash}) {
    const std::string at = f == &g_sd ? "" : "flash:", where = "shut, " + std::string(f == &g_sd ? "card: " : "flash: ");
    const auto in_the_way = [&](const std::string &p) { return "[fs] " + at + p + " cannot be opened, and is in the way of the upload\n"; };
    const std::string failed = "[app] write to " + at + path + " FAILED\n";
    const auto lay = [&](bool there, bool stale) {
      boot(kLauncher, nullptr);
      f->mkdir("/apps");
      if (there) put(path, old, *f);
      if (stale) put(over, left, *f);
    };
    const auto send_it = [&] {
      const size_t mark = host_serial_mark();
      send(upload(at + path, fresh));
      return mark;
    };

    struct Case { const char *what; bool there, stale; std::string shut; };
    for (const Case &c : {Case{"the old file", true, false, path}, Case{"the old file, beside one that was left", true, true, path},
                          Case{"one that was left, beside the old file", true, true, over}}) {
      const std::string name = where + c.what;
      lay(c.there, c.stale);
      const std::string before = names("/apps", *f);
      f->host_refuse_path(c.shut);
      f->host_cut_after(100);
      size_t mark = send_it();
      check_eq((name + ": nothing is changed").c_str(), static_cast<int>(f->host_cut_after(SIZE_MAX)), 100);
      check_eq((name + ": it is named").c_str(), times(mark, in_the_way(c.shut)), 1);
      check_eq((name + ": and the upload has failed").c_str(), times(mark, failed), 1);
      f->host_refuse_open(false);
      check_text(name + ": it is all there", names("/apps", *f), before);
      check_text(name + ": the old file as it was", read(path.c_str(), *f), old);
      mark = send_it();
      check_eq((name + ": once it can be opened the upload is stored").c_str(), times(mark, "up=new\n"), 1);
      check_text(name + ": and alone", names("/apps", *f), "it.js ");
    }

    // With no file at the path there is nothing to lose, and what was left stays for the start.
    lay(false, true);
    f->host_refuse_path(over);
    size_t mark = send_it();
    check_eq((where + "one that was left, and no old file: the upload is stored").c_str(), times(mark, "up=new\n"), 1);
    f->host_refuse_open(false);
    check_text(where + "and what was left is not removed for it", names("/apps", *f), "it.js it.js.upload-over ");
    check_text(where + "the new file has the name", read(path.c_str(), *f), fresh + "\n");

    // The card does not say whether there is a file.
    lay(false, false);
    f->host_fail_lookup(EIO);
    mark = send_it();
    check_eq((where + "a path that cannot be followed is refused").c_str(), times(mark, "[fs] the filesystem gives an error for that path\n"), 1);
    check_text(where + "and nothing is written", names("/apps", *f), "");
    f->host_fail_lookup(EIO, 2);
    mark = send_it();
    check_eq((where + "a path that cannot be looked up is named").c_str(), times(mark, in_the_way(path)), 1);
    check_text(where + "and nothing is written either", names("/apps", *f), "");
    lay(true, false);
    f->host_fail_lookup(EIO);
    mark = send_it();
    check_eq((where + "a file that can be opened is replaced whatever the lookup says").c_str(), times(mark, "up=new\n"), 1);
    check_text(where + "and is alone", names("/apps", *f), "it.js ");

    // The start of the board, with an upload that was cut off before the old file was removed.
    lay(true, true);
    f->host_refuse_path(path);
    mark = start();
    check_eq((where + "a start cannot put the new file in place of one that cannot be opened").c_str(),
             times(mark, "[app] an upload to " + at + path + " was cut off, putting the new file in place FAILED\n"), 1);
    f->host_refuse_open(false);
    check_text(where + "and keeps both", read(path.c_str(), *f) + read(over.c_str(), *f), old + left);
    lay(false, true);
    f->host_fail_lookup(EIO);
    start();
    f->host_fail_lookup(0);
    check_text(where + "a start that cannot look the old file up still finds that it is gone", read(path.c_str(), *f), left);
  }
}

// A part of a script can be a script as well.
void a_script_that_is_read_short() {
  const char kWhole[] = "console.log('up=half');\nconsole.log('up=whole');";
  const char kShort[] = "[app] /apps/it.js: only 23 of its 48 bytes could be read\n";
  size_t mark = boot(kLauncher, kWhole);
  g_sd.host_cut_read(23);
  jsvm_app_request("/apps/it.js");
  turn();
  check_eq("short: nothing of it runs", times(mark, "up=half\n"), 0);
  check_eq("short: which is said", times(mark, kShort), 1);
  check_eq("short: and not that it is not there", times(mark, "[app] /apps/it.js not found\n"), 0);
  check_text("short: the launcher takes its place", current(), "/app.js");
  jsvm_app_request("/apps/it.js");
  turn();
  check_eq("short: a read that gets all of it runs it", times(mark, "up=whole\n"), 1);

  mark = host_serial_mark();
  jsvm_app_request("/apps/none.js");
  turn();
  check_eq("short: as is said of one that is not", times(mark, "[app] /apps/none.js not found\n"), 1);

  put("/apps/it.js", "console.log('up=flash');", g_flash);
  g_sd.host_cut_read(0);
  jsvm_app_request("/apps/it.js");
  turn();
  check_eq("short: the one in flash comes next, as for a file that the card lacks", times(mark, "up=flash\n"), 1);

  boot(kWhole, nullptr);
  g_sd.host_cut_read(23);
  mark = start();
  check_text("short: a launcher gives way to the built-in screen", current(), "built-in");
  check_eq("short: and does not run in part either", times(mark, "up=half\n"), 0);
}

void what_pin_takes() {
  const char kRefused[] = "[app] pin refused: the path must be absolute, e.g. /apps/clock.js\n";
  const struct { const char *path; bool taken; } rows[] = {
    {"/apps/it.js", true}, {"flash:/apps/it.js", true}, {"apps/it.js", false}, {" /apps/it.js", false}, {"flash:it.js", false},
  };
  for (const auto &row : rows) {
    const size_t mark = boot(kLauncher, "1;");
    send(std::string("pin ") + row.path + "\n");
    const std::string name = std::string("pin: \"") + row.path + "\"";
    check_text(name, jsvm_pinned_app() ? jsvm_pinned_app() : "", row.taken ? row.path : "");
    check_eq((name + (row.taken ? ", with no complaint" : ", with the reason")).c_str(), times(mark, kRefused), row.taken ? 0 : 1);
  }
  for (const std::string &path : {std::string("/apps/it.js\tx"), std::string("flash:/apps/it.js\x1f"), std::string("/apps/it.js\0", 12)}) {
    const size_t mark = boot(kLauncher, "1;");
    send("pin " + path + "\n");
    const std::string name = "pin: one with a " + std::to_string(path[path.find_first_of(std::string("\t\x1f\0", 3))]) + " in it";
    check((name + " is not pinned").c_str(), !jsvm_pinned_app());
    check_eq((name + ", with the reason").c_str(), times(mark, "[app] pin refused: the path has a control character in it, and the filesystem would end it there\n"), 1);
  }
  const struct { std::string path; const char *why; } long_ones[] = {
    {"/" + std::string(126, 'x'), nullptr},
    {"/" + std::string(127, 'x'), "[app] pin refused: a path can have at most 127 bytes, and this one has 128\n"},
    {"flash:/" + std::string(126, 'x'), "[app] pin refused: a path can have at most 127 bytes, and this one has 133\n"},
  };
  for (const auto &row : long_ones) {
    const std::string name = "pin: one of " + std::to_string(row.path.size()) + " bytes";
    const size_t mark = boot(kLauncher, "1;");
    send("pin /apps/it.js\n");
    send("pin " + row.path + "\n");
    check_text(name, jsvm_pinned_app() ? jsvm_pinned_app() : "", row.why ? "/apps/it.js" : row.path);
    check_eq((name + ", with the reason if it is refused").c_str(), times(mark, row.why ? row.why : "[app] pinned /x"), 1);
    check_eq((name + ", which is not NVS").c_str(), times(mark, "NVS"), 0);
  }
  for (void (*refuse)(bool) : {Preferences::host_refuse_open, Preferences::host_refuse}) {
    const std::string name = refuse == Preferences::host_refuse ? "pin, NVS that is full: " : "pin, NVS that cannot be opened: ";
    const size_t mark = boot(kLauncher, "1;");
    send("pin /apps/it.js\n");
    refuse(true);
    send("pin /apps/other.js\nunpin\n");
    jsvm_repl_line("console.log('is=' + [sys.pin('/apps/other.js'), sys.unpin(), sys.pinned()])");
    refuse(false);
    check_eq((name + "the reason is given").c_str(), times(mark, "[app] pin FAILED: NVS could not store it\n"), 1);
    check_eq((name + "and for unpin").c_str(), times(mark, "[app] unpin FAILED: NVS could not clear the pin\n"), 1);
    check_eq((name + "a script is told, and the pin there is stays").c_str(), times(mark, "is=false,false,/apps/it.js\n"), 1);
    check_eq((name + "nothing is said to be pinned").c_str(), times(mark, "[app] pinned /apps/other.js\n") + times(mark, "[app] unpinned\n"), 0);
    send("unpin\nunpin\n");
    check_eq((name + "then it can be cleared, and there being none is no failure").c_str(), times(mark, "[app] unpinned\n"), 2);
  }
  jsvm_set_pinned_app(nullptr);
}

// The engine gets the whole of a file, and reads a NUL in it as Node does, but for a few
// comments.
void a_script_with_a_nul_in_it() {
  const std::string nul(1, '\0');
  const struct { const char *name; std::string text; const char *want; } rows[] = {
    {"string", "console.log('up=' + 'a" + nul + "b'.length);", "up=3\n"},
    {"template", "console.log('up=' + `a" + nul + "b`.length);", "up=3\n"},
    {"line comment", "// a" + nul + "b\nconsole.log('up=on');", "up=on\n"},
    {"block comment", "/* a" + nul + "b */ console.log('up=on');", "up=on\n"},
    {"regular expression", "console.log('up=' + /a" + nul + "b/.source.length);", "up=3\n"},
    {"name", "let a" + nul + "b = 1;", "SyntaxError"},
    {"space", "let a" + nul + " = 1;", "SyntaxError"},
    {"end", "console.log('up=on');" + nul, "SyntaxError"},
    // What Node takes and the engine does not: it looks past a comment for the next word,
    // and that look ends at a NUL.
    {"comment before a word it looks for", "async /* " + nul + " */ function f() {} console.log('up=on');", "SyntaxError"},
  };
  for (const auto &row : rows) {
    boot(kLauncher, nullptr);
    put("/apps/it.js", row.text);
    const size_t mark = host_serial_mark();
    jsvm_app_request("/apps/it.js");
    turn();
    check((std::string("nul: from the card, ") + row.name).c_str(), times(mark, row.want) == 1);
    const size_t sent = host_serial_mark();
    send(upload("flash:/it.js", row.text));
    check((std::string("nul: uploaded, ") + row.name).c_str(), times(sent, row.want) == 1);
    check_text(std::string("nul: and stored, ") + row.name, read("/it.js", g_flash), row.text + "\n");
  }
}

void the_protocol_of_an_upload() {
  size_t mark = boot(kLauncher, nullptr);
  send("app-begin /apps/one.js\nconsole.log('up=one');\napp-begin /apps/two.js\nconsole.log('up=two');\napp-end\n");
  check_text("protocol: app-begin inside an upload starts it over", read("/apps/two.js"), "console.log('up=two');\n");
  check_text("protocol: and leaves nothing of the first", names("/apps"), "two.js ");
  send("app-begin\nconsole.log('up=again');\napp-end\n");
  check_text("protocol: without a path it replaces what runs", read("/apps/two.js"), "console.log('up=again');\n");
  check_eq("protocol: which then runs", times(mark, "up=again\n"), 1);

  const char kAgain[] = "[app] no app-end, accepting input again\n";
  mark = boot(kLauncher, nullptr);
  send("app-begin /apps/it.js\n1;\n2");
  turn(2990);
  check_eq("protocol: an upload waits for its sender", times(mark, kAgain), 0);
  send("+3\n");
  turn(2990);
  check_eq("protocol: for as long after each thing it hears", times(mark, kAgain), 0);
  turn(20);
  check_eq("protocol: and ends by itself after 30 s", times(mark, kAgain), 1);
  check_text("protocol: with nothing written", names("/apps"), "");
  send("'line'\n");
  check_eq("protocol: what comes then is a command", times(mark, "[repl] line\n"), 1);

  const struct { const char *name; std::string text; const char *why; } rows[] = {
    {"a line that is too long", std::string(4090, 'x') + std::string(10, 'y') + "\n", "a line was too long or memory ran out"},
    {"more than 256 KB", longer("", 256 * 1024 + 100), "exceeds 256 KB cap"},
    {"more than there is memory for", longer("", 1100), "out of memory"},
  };
  for (const auto &row : rows) {
    const std::string name = std::string("protocol: ") + row.name;
    mark = boot(kLauncher, nullptr);
    String::host_longest = strcmp(row.why, "out of memory") == 0 ? 1000 : SIZE_MAX;
    send("app-begin /app.js\n" + row.text);
    String::host_longest = SIZE_MAX;
    check_eq((name + " ends the upload").c_str(), times(mark, std::string("[app] upload aborted: ") + row.why + "; "), 1);
    send("'rest'\n");
    turn(190);
    check_eq((name + ", and the rest is not run").c_str(), times(mark, "[repl] "), 0);
    turn(20);
    check_eq((name + ", for 2 s").c_str(), times(mark, kAgain), 1);
    send("'line'\n");
    check_eq((name + ", and then a line is").c_str(), times(mark, "[repl] line\n"), 1);
    check_text(name + ", with the old file as it was", read("/app.js"), kLauncher);
  }

  mark = boot(kLauncher, nullptr);
  send("app-begin /app.js\n");
  type(std::string(kJsvmSerialRxBytes - 1, 'x'));
  turn();
  check_eq("protocol: a full buffer ends the upload", times(mark, "[app] upload aborted: serial input arrived faster than it could be read; "), 1);
  send("\napp-end\n'at once'\n");
  turn(6);
  send("'line'\n");
  check_eq("protocol: after app-end a pause of 50 ms is enough", times(mark, "[repl] line\n"), 1);
  check_eq("protocol: and what came before it is gone", times(mark, "[repl] "), 1);
}

// On the board that memory is what the radio and TLS live from, or the scripts.
void an_upload_gives_its_memory_back() {
  const std::string text = longer("", 200 * 1024);
  const struct { const char *name; std::string rest; int turns; } rows[] = {
    {"that cannot be written", "app-end\n", 1},
    {"that is aborted", std::string(4100, 'x') + "\n", 1},
    {"that is left", "", 3010},
  };
  boot(kLauncher, nullptr);
  send("app-begin /app.js\n" + text + "app-end\n");  // what the harness keeps of one
  boot(kLauncher, nullptr);
  g_sd.host_set_capacity(strlen(kLauncher));
  for (const auto &row : rows) {
    turn(300);
    const size_t before = __sanitizer_get_current_allocated_bytes();
    send("app-begin /app.js\n" + text);
    const size_t held = __sanitizer_get_current_allocated_bytes();
    send(row.rest);
    turn(row.turns);
    const size_t after = __sanitizer_get_current_allocated_bytes();
    check((std::string("memory: an upload is held, ") + row.name).c_str(), held > before + text.size());
    check((std::string("memory: and given back, ") + row.name).c_str(), after < before + 50 * 1024);
  }
}

void the_card_and_the_flash() {
  const char kFlash[] = "console.log('up=flash');";
  size_t mark = boot(kLauncher, nullptr);
  put("/app.js", kFlash, g_flash);
  put("/apps/it.js", "console.log('up=it');", g_flash);
  mark = start();
  check_eq("storage: the card's launcher comes first", times(mark, "up=launcher\n"), 1);
  jsvm_app_request("/apps/it.js");
  turn();
  check_eq("storage: what the card lacks comes from flash", times(mark, "up=it\n"), 1);
  jsvm_app_request("flash:/app.js");
  turn();
  check_eq("storage: and what is asked for from there", times(mark, "up=flash\n"), 1);
  mark = start(nullptr);
  check_eq("storage: without a card the launcher is flash's", times(mark, "up=flash\n"), 1);
  send(upload("/app.js", "console.log('up=sent');"));
  check_eq("storage: which is where an upload goes then", times(mark, "up=sent\n"), 1);
  check_text("storage: whole", read("/app.js", g_flash), "console.log('up=sent');\n");
  check_text("storage: with the card's as it was", read("/app.js"), kLauncher);

  boot(kLauncher, "1");
  put("/x.js", "x", g_flash);
  mark = host_serial_mark();
  send("ls\nls /apps\nls flash:/\nls /app.js\n");
  check_text("storage: ls", host_serial_since(mark),
             "  app.js                             27\n  apps                                0  <dir>\n"
             "  it.js                               1\n  x.js                                1\n"
             "[fs] /app.js is not a directory\n");
  mark = host_serial_mark();
  send("rm /apps/it.js\nrm flash:/x.js\nrm /apps/it.js\n");
  check_text("storage: rm", host_serial_since(mark),
             "[fs] rm /apps/it.js ok\n[fs] rm flash:/x.js ok\n[fs] rm /apps/it.js FAILED\n");
  check_text("storage: and they are gone", names("/apps") + names("/", g_flash), "");
}

}  // namespace

int main() {
  host_lvgl_begin();

  a_watchdog_that_cannot_be_set();
  an_upload_that_does_not_fit();
  an_upload_that_is_cut_off();
  an_upload_that_gets_no_folder();
  an_upload_that_meets_an_error();
  what_a_start_finishes();
  a_name_that_is_the_firmwares();
  a_path_that_would_be_cut();
  a_path_that_leads_to_another();
  a_folder_that_has_such_a_name();
  an_upload_that_meets_a_file_it_cannot_open();
  a_script_that_is_read_short();
  what_pin_takes();
  a_script_with_a_nul_in_it();
  the_protocol_of_an_upload();
  an_upload_gives_its_memory_back();
  the_card_and_the_flash();
  a_rejection_that_nobody_handles();
  an_app_that_hangs();
  a_board_that_boots_into_it();
  the_button();
  what_somebody_asked_for_meanwhile();
  when_the_board_goes_down();
  when_the_board_is_restarted();
  a_record_that_is_not_whole();
  how_long_the_record_holds();
  a_start_that_gets_no_vm();
  a_start_that_runs_out_of_memory();
  the_watchdog();

  jsvm_stop();
  host_lvgl_end();
  return report("test_app");
}
