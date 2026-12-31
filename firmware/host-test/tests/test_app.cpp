// test_app.cpp — the supervisor, when a script hangs.
//
// The rest of it (uploads, listing, removing) has no cases here. What is typed goes
// through its serial protocol, and turn() is loop() in the sketch.

#include "host_test.h"

#include <lvgl.h>

#include "esp_system.h"
#include "jsvm_internal.h"
#include "stubs/Preferences.h"

using namespace host_test;

namespace {

fs::FS g_sd;
constexpr int kButton = 0;

const char kEnded[] = "[js] ERROR: the script did not return for 5000 ms and was ended\n";
const char kLauncher[] = "console.log('up=launcher');";
const char kHangs[] = "while (true) {}";
const char kHangsLater[] = "console.log('up=it'); lv.timer(20, () => { while (true) {} });";

void put(const char *path, const char *text) { g_sd.open(path, FILE_WRITE).print(text); }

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

// Starts the board with these files on its card.
size_t boot(const char *launcher, const char *app, bool pinned = false) {
  jsvm_stop();
  lv_obj_clean(lv_layer_top());
  g_sd.host_clear();
  if (launcher) put("/app.js", launcher);
  if (app) put("/apps/it.js", app);
  jsvm_set_pinned_app(pinned ? "/apps/it.js" : nullptr);
  JsvmAppConfig cfg;
  cfg.sd = &g_sd;
  cfg.home_button_pin = kButton;
  const size_t mark = host_serial_mark();
  host_clock_run(100);
  jsvm_app_begin(cfg);
  host_clock_run(0);
  return mark;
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

void type(const std::string &text) { host_serial_type(text.c_str()); }

std::string upload(const char *path, const char *text) {
  return std::string("app-begin ") + path + "\n" + text + "\napp-end\n";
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

// What failed is known until the next restart, which only this is in here. So a board that
// starts with nothing to remember is one where something else failed that it does not run.
size_t boot_afresh(const char *launcher, const char *app, bool pinned = false) {
  jsvm_start("", "none of these");
  lvgl_fails();
  return boot(launcher, app, pinned);
}

// The board finds out only after a restart, and the same rule holds as for a script that
// hangs: nothing that failed is started again by itself.
void when_lvgl_fails() {
  const char kUp[] = "console.log('up=it');";
  boot_afresh(kLauncher, kUp, true);
  lvgl_fails();
  size_t mark = boot(kLauncher, kUp, true);
  check_text("lvgl, pinned: the launcher comes up", current(), "/app.js");
  check("lvgl, pinned: which is said over serial",
        host_serial_contains_since(mark, "[app] LVGL failed while /apps/it.js ran, opening the launcher\n"));
  check_text("lvgl, pinned: and on the screen", noticed(), "/apps/it.js took the display down, and the board restarted");
  check_eq("lvgl, pinned: it is not started", times(mark, "[app] running /apps/it.js\n"), 0);
  check("lvgl, pinned: the pin stays", jsvm_pinned_app() && strcmp(jsvm_pinned_app(), "/apps/it.js") == 0);

  boot_afresh(kLauncher, kUp, true);
  lvgl_fails();
  mark = boot(kHangs, kUp, true);
  check_text("lvgl, pinned, and the launcher hangs: the built-in screen", current(), "built-in");
  check_eq("lvgl, pinned, and the launcher hangs: the pinned app is not started", times(mark, "[app] running /apps/it.js\n"), 0);

  // The launcher is only running because the pinned app hung.
  boot_afresh(kLauncher, kHangs, true);
  lvgl_fails();
  mark = boot(kLauncher, kHangs, true);
  check_text("hang, then lvgl under the launcher: the built-in screen", current(), "built-in");
  check("hang, then lvgl under the launcher: is said",
        host_serial_contains_since(mark, "[app] LVGL failed while /app.js ran, using the built-in screen\n"));
  check_eq("hang, then lvgl under the launcher: nothing else is started", times(mark, "[app] running "), 0);

  boot_afresh(kLauncher, kUp);
  jsvm_app_request("/apps/it.js");
  turn();
  lvgl_fails();
  mark = boot(kLauncher, kUp);
  check_text("lvgl, an app: the board starts as usual", current(), "/app.js");
  check_text("lvgl, an app: and says why", noticed(), "/apps/it.js took the display down, and the board restarted");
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
}

}  // namespace

int main() {
  host_lvgl_begin();

  an_upload_that_does_not_fit();
  an_app_that_hangs();
  a_board_that_boots_into_it();
  the_button();
  what_somebody_asked_for_meanwhile();
  when_lvgl_fails();  // last: what failed is known until the next restart

  jsvm_stop();
  host_lvgl_end();
  return report("test_app");
}
