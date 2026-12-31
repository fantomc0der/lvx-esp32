// test_timers.cpp — whatever a script does with timers, the display and the touch panel
// get their turn, and so does every other timer.
//
// LVGL runs all of these from one lv_timer_handler() call, which starts over whenever a
// callback created or deleted a timer. The work a callback does is pass(ms) here, which moves
// the clock, so that a timer can be due again before its callback has returned.

#include "host_test.h"

#include <algorithm>

#include <lvgl.h>

#include "jsvm_internal.h"

using namespace host_test;

namespace {

int64_t now() { return millis(); }

// What a pass of lv_timer_handler() has kept waiting, and for how long at most.
struct Gap {
  int64_t last = 0, longest = 0;
  int seen = 0;
  void begin() { *this = {}; last = now(); }
  void here() {
    longest = std::max(longest, now() - last);
    last = now();
    seen++;
  }
};
Gap g_frames, g_touch;
int g_frames_before = 0;
bool g_finger = false;
int g_calls = 0;

// A pass that never ends would hang the suite. After this many calls script stops working,
// and the case has failed.
constexpr int kTooMany = 400;
int g_calls_in_pass = 0;
bool g_starved = false;

// pass(ms) takes that long, and is false when the script has to give up.
JSValue js_pass(JSContext *ctx, JSValueConst, int, JSValueConst *argv) {
  int32_t ms = 0;
  if (JS_ToInt32(ctx, &ms, argv[0])) return JS_EXCEPTION;
  g_calls++;
  if (++g_calls_in_pass > kTooMany) g_starved = true;
  if (!g_starved) host_clock_advance(ms);
  return JS_NewBool(ctx, !g_starved);
}

void read_finger(lv_indev_t *, lv_indev_data_t *data) {
  g_touch.here();
  data->point = {20, 20};
  data->state = g_finger ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

bool start(const std::string &body) {
  g_starved = false;
  g_calls = g_calls_in_pass = 0;
  const std::string src = R"JS(
    const label = lv.label(lv.screen(), { text: "0" });
    let n = 0;
    const work = ms => { label.set({ text: "" + ++n }); return pass(ms); };
    const once = { once: true };
  )JS" + body;
  // Nothing of the script runs before the first turn(), so this is there in time.
  const bool ok = jsvm_start(("globalThis.begin = () => {" + src + "};").c_str(), "<test>");
  {
    JsvmScriptCall call;
    JSValue global = JS_GetGlobalObject(jsvm_ctx);
    JS_SetPropertyStr(jsvm_ctx, global, "pass", JS_NewCFunction(jsvm_ctx, js_pass, "pass", 1));
    JS_FreeValue(jsvm_ctx, global);
  }
  jsvm_repl_line("begin(); 0");
  g_frames_before = host_frames();
  g_frames.begin();
  g_touch.begin();
  return ok;
}

void turn() {
  host_clock_advance(5);
  g_calls_in_pass = 0;
  lv_timer_handler();
  if (host_frames() != g_frames_before) g_frames.here();
  g_frames_before = host_frames();
  jsvm_pump();
}

void stop() {
  jsvm_stop();
  host_settle();
}

int lvgl_timers() {
  int n = 0;
  for (lv_timer_t *t = lv_timer_get_next(nullptr); t; t = lv_timer_get_next(t)) n++;
  return n;
}

// The callbacks of a pass have 100 ms, and what the last one takes. Then come the frame and
// the touch panel, both of which are due every 33 ms here.
void draws_all_the_same(const char *name, const std::string &body, int longest_callback, bool finger = false) {
  g_finger = finger;
  const size_t mark = host_serial_mark();
  const bool ok_start = start(body);
  const int64_t from = now();
  for (int i = 0; i < 60 && !g_starved; i++) turn();
  const std::string n = name;
  check((n + ": LVGL gets through its timers each time").c_str(), ok_start && !g_starved);
  const int64_t limit = 100 + longest_callback + 5 + 33;
  if (g_frames.seen >= 20 && g_frames.longest <= limit) ok((n + ": the screen is drawn").c_str());
  else bad((n + ": the screen is drawn").c_str(), std::to_string(g_frames.seen) + " frames in " + std::to_string(now() - from) +
           " ms, one after " + std::to_string(g_frames.longest) + " ms");
  if (g_touch.seen >= 20 && g_touch.longest <= limit) ok((n + ": and the touch panel read").c_str());
  else bad((n + ": and the touch panel read").c_str(), std::to_string(g_touch.seen) + " times, once after " +
           std::to_string(g_touch.longest) + " ms");
  check((n + ": the script went on working").c_str(), g_calls >= 20);
  check((n + ": and is not ended").c_str(), !jsvm_script_ended() && !host_serial_contains_since(mark, "ERROR"));
  g_finger = false;
  stop();
}

void every_way_to_use_them() {
  for (const char *ms : {"0", "1", "10", "25"}) {
    const std::string p = ms;
    draws_all_the_same(("a chain of one-shots of " + p + " ms, the next one made first").c_str(),
                       "const step = () => { if (work(30)) lv.timer(" + p + ", step, once); }; "
                       "const first = () => { lv.timer(" + p + ", first, once); work(30); }; first();", 30);
  }
  draws_all_the_same("a chain whose calls are slower than the share of a pass",
                     "const step = () => { lv.timer(10, step, once); work(400); }; step();", 400);
  draws_all_the_same("two that start each other again", R"JS(
    let a, b;
    a = lv.timer(10, () => { b.restart(); work(30); }, once);
    b = lv.timer(10, () => { a.restart(); work(30); }, once);
    b.stop();
  )JS", 30);
  draws_all_the_same("one that restarts itself, slower than its period",
                     "const t = lv.timer(10, () => { t.restart(); work(30); }, once);", 30);
  draws_all_the_same("one that restarts itself last", "const t = lv.timer(1, () => { work(30); t.restart(); }, once);", 30);
  draws_all_the_same("one that stops itself and makes the next",
                     "let t; const again = () => { if (t) t.stop(); t = lv.timer(10, again); work(30); }; again();", 30);
  draws_all_the_same("each making several", R"JS(
    let alive = 0;
    const many = () => {
      for (let i = 0; i < 3 && alive < 40; i++) { alive++; lv.timer(1, () => { alive--; many(); }, once); }
      work(30);
    };
    many();
  )JS", 30);
  draws_all_the_same("forty that are always due", "for (let i = 0; i < 40; i++) lv.timer(1, () => work(30));", 30);
  draws_all_the_same("one that repeats, slower than its period", "lv.timer(0, () => work(30));", 30);
  draws_all_the_same("a handler that makes a timer while a finger is down", R"JS(
    lv.button(lv.screen(), { w: 100, h: 100 }).on("pressing", () => { lv.timer(1000, () => {}, once); work(50); });
  )JS", 50, true);
  draws_all_the_same("a handler that stops a timer while a finger is down", R"JS(
    let t = lv.timer(1000, () => {});
    lv.button(lv.screen(), { w: 100, h: 100 }).on("pressing", () => { t.stop(); t.restart(); work(50); });
  )JS", 50, true);
}

std::string said(const char *what) {
  const size_t mark = host_serial_mark();
  jsvm_repl_line(what);
  const std::string got = host_serial_since(mark);
  return got.substr(7, got.size() - 8);  // "[repl] " and the line's end
}

void check_said(const char *name, const char *what, const char *want) {
  const std::string got = said(what);
  if (got == want) ok(name);
  else bad(name, std::string("wanted ") + want + ", got " + got);
}

void every_timer_gets_its_turn() {
  start(R"JS(
    globalThis.ran = Array(12).fill(0);
    for (let i = 0; i < 12; i++) lv.timer(10, () => { ran[i]++; work(30); });
  )JS");
  for (int i = 0; i < 61; i++) turn();
  check_said("turns: none of many that are always due is called more often than another",
             "Math.min(...ran) >= 15 && Math.max(...ran) - Math.min(...ran) <= 1", "true");
  stop();

  start(R"JS(
    globalThis.ran = [0, 0];
    lv.timer(10, () => { ran[0]++; });
    const step = () => { ran[1]++; for (let i = 0; i < 2; i++) if (ran[1] < 2000) lv.timer(1, step, once); work(60); };
    step(); step();
  )JS");
  for (int i = 0; i < 300; i++) turn();
  check_said("turns: an old timer has its own beside ever more new ones", "ran[0] >= 5", "true");
  stop();

  start(R"JS(
    globalThis.order = "";
    lv.timer(10, () => { order += "a"; });
    lv.timer(10, () => { order += "b"; lv.timer(10, () => { order += "c"; }, once); pass(20); }, once);
  )JS");
  turn(); turn();
  check_said("turns: a timer that a callback made waits for the next pass, due or not", "order", "ba");
  turn();
  check_said("turns: and is the first in that", "order", "bac");
  stop();

  start(R"JS(
    globalThis.order = "";
    for (const n of "abcd") lv.timer(10, () => { order += n; pass(60); }, once);
  )JS");
  turn(); turn();
  check_said("turns: a pass begins no other callback after 100 ms", "order", "dc");
  turn();
  check_said("turns: those that waited are called in the next", "order", "dcba");
  stop();

  start(R"JS(
    globalThis.order = "";
    const a = lv.timer(10, () => { order += "a"; }, once), b = lv.timer(500, () => { order += "b"; }, once);
    b.stop();
    const c = lv.timer(10, () => { order += "c"; });
    lv.timer(10, () => { order += "d"; pass(120); c.stop(); }, once);
    lv.timer(20, () => { a.stop(); a.restart(); }, once);
  )JS");
  turn(); turn();
  check_said("turns: one that waited and is stopped is not called", "order", "d");
  for (int i = 0; i < 6; i++) turn();
  check_said("turns: one that is started again has its period first, and is called once", "order", "da");
  stop();
}

// A timer that is stopped in a pass stays with LVGL until the pass is over.
void what_is_over_goes() {
  const int none = lvgl_timers();
  start("lv.timer(10, () => { for (let i = 0; i < 200; i++) lv.timer(1, () => work(0)).stop(); pass(20); }, once);");
  const int before = lvgl_timers();
  turn();
  host_clock_advance(5);
  lv_timer_handler();
  check("over: they are kept while LVGL may look at them", lvgl_timers() >= before + 200);
  lv_timer_handler();
  check_eq("over: none of them is called", g_calls, 1);
  jsvm_pump();
  check_eq("over: and they are gone after it, with the one that made them", lvgl_timers(), before - 1);
  stop();
  start("lv.timer(10, () => { lv.timer(1, () => {}).stop(); }, once);");
  host_settle();
  host_clock_advance(20);
  lv_timer_handler();
  check_eq("over: two are kept of one that made one and stopped it", lvgl_timers(), none + 2);
  stop();
  check_eq("over: or with the script", lvgl_timers(), none);
  start("lv.timer(1000, () => {}).stop();");
  check_eq("over: outside of a pass they go at once", lvgl_timers(), none);
  stop();
}

}  // namespace

int main() {
  host_lvgl_begin();
  lv_indev_t *finger = lv_indev_create();
  lv_indev_set_type(finger, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(finger, read_finger);
  host_settle();

  every_way_to_use_them();
  every_timer_gets_its_turn();
  what_is_over_goes();

  lv_indev_delete(finger);
  const int rc = report("test_timers");
  host_lvgl_end();
  return rc;
}
