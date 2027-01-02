// test_ownership.cpp — the JSValue lifetime rules, which is where this repo's
// real bugs have been.
//
// Both use-after-frees in the project's history are reproduced here as
// regression cases, and both are documented in docs/runtime-architecture.md:
//
//   1. A timer callback that stops its own timer. `const t = lv.timer(ms, () =>
//      t.stop())` can leave nothing else holding the closure that is mid-call.
//      JS_Call only borrows func_obj, so a binding let go there would free the
//      running closure underneath the interpreter (a LoadProhibited panic on
//      hardware). It is let go when the callback has returned.
//      The layer has two trampolines and the same hazard on both, so the event
//      one is here too: a click handler that cleans the screen it is attached to.
//
//   2. A widget handle used after its container was cleaned. Writing through a
//      stale handle used to silently corrupt the heap; jsvm_arg_widget() now
//      validates every handle and throws a JS TypeError instead.
//
// app/selftest.js covers both on hardware. The difference here is ASan: on the
// board a leaked dup is invisible and a freed-closure call sometimes survives by
// luck, whereas here either one fails the build.

#include <lvgl.h>
#include <src/indev/lv_indev_private.h>
#include <src/misc/lv_text_private.h>
#include <src/widgets/arc/lv_arc_private.h>
#include <src/widgets/buttonmatrix/lv_buttonmatrix_private.h>

#include "host_test.h"
#include "jsvm_internal.h"

using namespace host_test;

namespace {

// ---- regression 1: a timer that stops itself -------------------------------

void timer_stopping_itself_is_safe() {
  const char *kSrc = R"JS(
    globalThis.fired = 0;
    const t = lv.timer(20, () => { globalThis.fired++; t.stop(); });
  )JS";

  check("ownership: self-stopping timer script evaluates", run_script(kSrc));

  // Well past the interval: a one-shot must fire exactly once however long we
  // wait, and must not be re-entered after freeing its own binding.
  host_tick(500);

  // Assert through the script itself rather than reaching into the VM: this is
  // the same observation app/selftest.js makes, so both targets check one thing.
  // check_printed rather than a substring search, because "fired=1" is a prefix
  // of "fired=10" — which is exactly what a broken self-stop produces over this
  // many ticks.
  const size_t mark = host_serial_mark();
  jsvm_repl_line("console.log('fired=' + globalThis.fired)");
  check_printed("ownership: self-stopping timer fires exactly once", mark, "fired", "1");

  jsvm_stop();
  host_settle();
}

// A timer that stops itself while other timers are still live. The list-unlink
// path is what this exercises: the binding freed sits in the middle of g_timers
// rather than at the head, and getting the doubly-linked unlink wrong there
// corrupts the list without necessarily crashing straight away.
void stopping_one_timer_leaves_others() {
  const char *kSrc = R"JS(
    globalThis.a = 0; globalThis.b = 0; globalThis.c = 0;
    const t1 = lv.timer(20, () => { globalThis.a++; });
    const t2 = lv.timer(20, () => { globalThis.b++; t2.stop(); });
    const t3 = lv.timer(20, () => { globalThis.c++; });
  )JS";

  check("ownership: three-timer script evaluates", run_script(kSrc));
  host_tick(200);

  const size_t mark = host_serial_mark();
  jsvm_repl_line("console.log('b=' + globalThis.b)");
  check_printed("ownership: the self-stopping one of three fires once", mark, "b", "1");

  // The survivors must have kept ticking after their neighbour was unlinked, and
  // must have ticked the number of times the elapsed 200 ms allows. Asserting the
  // count rather than "more than one" means a .stop() that leaked into its
  // neighbours — unlinking the wrong node — shows up here rather than only under
  // ASan.
  const size_t mark2 = host_serial_mark();
  jsvm_repl_line("console.log('a=' + globalThis.a)");
  check_printed("ownership: an untouched neighbour fires every interval", mark2, "a", "10");

  const size_t mark3 = host_serial_mark();
  jsvm_repl_line("console.log('c=' + globalThis.c)");
  check_printed("ownership: the other neighbour does too", mark3, "c", "10");

  jsvm_stop();
  host_settle();
}

// ---- timers that fire once, and starting one again --------------------------

// Lets time pass inside a callback, as slow work does.
JSValue js_pass(JSContext *ctx, JSValueConst, int, JSValueConst *argv) {
  int32_t ms = 0;
  if (JS_ToInt32(ctx, &ms, argv[0])) return JS_EXCEPTION;
  host_clock_advance(ms);
  return JS_UNDEFINED;
}

// Runs src with `at`, a list for it to push to, and now(), the time since it started,
// lets `ms` pass, and compares the list. Then checks that nothing is left behind.
void timers_come_out_as(const char *name, const char *src, uint32_t ms, const char *want) {
  const size_t base = host_heap_live_bytes();
  run_script("const at = [], began = sys.uptime(), now = () => sys.uptime() - began;");
  JSValue global = JS_GetGlobalObject(jsvm_ctx);
  JS_SetPropertyStr(jsvm_ctx, global, "pass", JS_NewCFunction(jsvm_ctx, js_pass, "pass", 1));
  JS_FreeValue(jsvm_ctx, global);
  jsvm_repl_line(src);
  host_tick(ms);
  const size_t mark = host_serial_mark();
  jsvm_repl_line("console.log('at=' + at)");
  check_printed((std::string("timer: ") + name).c_str(), mark, "at", want);
  jsvm_stop();
  host_settle();
  check_eq((std::string("timer: ") + name + ", and it leaks nothing").c_str(), host_heap_live_bytes(), base);
}

void one_shot_timers() {
  timers_come_out_as("a one-shot fires once",
                     "lv.timer(50, () => at.push(now()), { once: true })", 500, "50");
  timers_come_out_as("any true value for once will do, and false or nothing repeats", R"JS(
    lv.timer(50, () => at.push("a"), { once: [1] });
    lv.timer(50, () => at.push("b"), { once: 0 });
    lv.timer(50, () => at.push("c"), {});
    lv.timer(50, () => at.push("d"), undefined);
  )JS", 100, "d,c,b,a,d,c,b");
  timers_come_out_as("a one-shot has the floor and the ceiling of any timer", R"JS(
    for (const ms of [0, -5, NaN, 2 ** 31, Infinity]) lv.timer(ms, () => at.push(ms + ":" + now()), { once: true });
  )JS", 100, "NaN:10,-5:10,0:10");
  timers_come_out_as("options that are not an object are refused, and make no timer", R"JS(
    for (const o of [true, null, 1, "once"]) {
      try { lv.timer(20, () => at.push("ran"), o); } catch (e) { at.push(e instanceof TypeError); }
    }
  )JS", 100, "true,true,true,true");
  timers_come_out_as("a one-shot stopped in time never fires", R"JS(
    const t = lv.timer(50, () => at.push(now()), { once: true });
    t.stop();
    t.stop();
  )JS", 200, "");
  timers_come_out_as("stopping one that has fired is harmless", R"JS(
    const t = lv.timer(50, () => at.push(now()), { once: true });
    lv.timer(100, () => { t.stop(); at.push("stopped"); }, { once: true });
  )JS", 200, "50,stopped");
  timers_come_out_as("a one-shot may stop itself while it runs", R"JS(
    const t = lv.timer(50, () => { t.stop(); t.stop(); at.push(now()); }, { once: true });
  )JS", 300, "50");
  timers_come_out_as("a one-shot that throws is over too",
                     "lv.timer(50, () => { at.push(now()); throw new Error('mine'); }, { once: true })", 300, "50");
  timers_come_out_as("a one-shot stops being one timer among others", R"JS(
    lv.timer(20, () => at.push("a"));
    lv.timer(20, () => at.push("b"), { once: true });
    lv.timer(20, () => at.push("c"));
  )JS", 60, "c,b,a,c,a,c,a");
  timers_come_out_as("a one-shot may start another from its callback", R"JS(
    lv.timer(50, () => { at.push(now()); lv.timer(30, () => at.push(now()), { once: true }); }, { once: true });
  )JS", 300, "50,80");
  // LVGL leaves a timer whose repeat count has run out for another period when one was
  // deleted in the same pass.
  timers_come_out_as("a one-shot that stops another timer still fires once", R"JS(
    const other = lv.timer(20, () => at.push("other"));
    const t = lv.timer(20, () => { at.push(now()); other.stop(); }, { once: true });
  )JS", 200, "20");
}

void timers_started_again() {
  timers_come_out_as("a one-shot put off fires once, a period after the last time", R"JS(
    const t = lv.timer(50, () => at.push(now()), { once: true });
    let n = 0;
    const user = lv.timer(20, () => { if (++n === 5) user.stop(); t.restart(); });
  )JS", 500, "150");
  timers_come_out_as("a one-shot that has fired can be started again", R"JS(
    const t = lv.timer(50, () => at.push(now()), { once: true });
    lv.timer(100, () => t.restart(), { once: true });
  )JS", 500, "50,150");
  timers_come_out_as("one that was stopped can be started again", R"JS(
    const t = lv.timer(50, () => at.push(now()), { once: true });
    t.stop();
    lv.timer(100, () => t.restart(), { once: true });
  )JS", 500, "150");
  timers_come_out_as("a one-shot that restarts itself fires that often", R"JS(
    const t = lv.timer(50, () => { at.push(now()); if (at.length < 3) t.restart(); }, { once: true });
  )JS", 500, "50,100,150");
  timers_come_out_as("the last of stop() and restart() in a callback counts", R"JS(
    const a = lv.timer(50, () => { at.push("a"); a.restart(); a.stop(); }, { once: true });
    const b = lv.timer(50, () => { at.push("b"); b.stop(); if (at.length < 4) b.restart(); });
  )JS", 500, "b,a,b,b");
  timers_come_out_as("a repeating timer starts its period over and goes on", R"JS(
    const t = lv.timer(50, () => at.push(now()));
    lv.timer(30, () => t.restart(), { once: true });
  )JS", 200, "80,130,180");
  timers_come_out_as("a repeating timer that was stopped repeats again", R"JS(
    const t = lv.timer(50, () => at.push(now()));
    t.stop();
    t.restart();
    t.restart();
  )JS", 120, "50,100");
  timers_come_out_as("a timer that has fired is stopped from outside", R"JS(
    const t = lv.timer(50, () => at.push(now()));
    const o = lv.timer(50, () => at.push("once"), { once: true });
    lv.timer(120, () => { t.stop(); o.restart(); o.stop(); }, { once: true });
  )JS", 500, "once,50,100");
  timers_come_out_as("the period of one that restarts itself runs from there", R"JS(
    const t = lv.timer(50, () => { at.push(now()); pass(20); if (at.length < 2) t.restart(); }, { once: true });
  )JS", 300, "50,120");
  // Its timer is another one to LVGL each time. test_timers has more of these.
  timers_come_out_as("one slower than its period leaves the others their turn", R"JS(
    lv.timer(20, () => at.push("other"));
    const t = lv.timer(20, () => {
      at.push("slow");
      if (at.length > 5) return;
      t.stop();
      t.restart();
      pass(30);
    }, { once: true });
  )JS", 20, "slow,other");
  timers_come_out_as("restart() of something else does nothing", R"JS(
    const t = lv.timer(50, () => at.push(now()), { once: true });
    t.restart.call({});
    t.stop.call({});
  )JS", 100, "50");
}

// Nobody keeps the handle, so the callback goes as soon as it has run.
void a_one_shot_lets_go_of_its_callback() {
  run_script(R"JS(
    let ran = 0;
    const burst = () => { for (let i = 0; i < 100; i++) lv.timer(20, () => { ran += i >= 0; }, { once: true }); };
    burst();
  )JS");
  host_tick(40);
  const size_t blocks = host_heap_live_blocks();
  for (int i = 0; i < 20; i++) {
    jsvm_repl_line("burst()");
    host_tick(40);
  }
  const size_t mark = host_serial_mark();
  jsvm_repl_line("console.log('ran=' + ran)");
  check_printed("timer: every one of many fires", mark, "ran", "2100");
  check("timer: the callbacks of those that fired are let go", host_heap_live_blocks() < blocks + 50);
  jsvm_stop();
  host_settle();
}

// Each callback refers to its own handle, which only the engine's collector can undo.
void handles_their_callbacks_refer_to_are_collected() {
  run_script(R"JS(
    const burst = () => { for (let i = 0; i < 100; i++) { const t = lv.timer(20, () => t.stop(), { once: true }); } };
    burst();
  )JS");
  host_tick(40);
  JS_RunGC(JS_GetRuntime(jsvm_ctx));
  const size_t blocks = host_heap_live_blocks();
  for (int i = 0; i < 20; i++) {
    jsvm_repl_line("burst()");
    host_tick(40);
  }
  JS_RunGC(JS_GetRuntime(jsvm_ctx));
  check("timer: callbacks that refer to their own timer are collected", host_heap_live_blocks() < blocks + 50);
  jsvm_stop();
  host_settle();
}

// The collector must leave alone a timer that no script can reach but LVGL will fire.
void a_running_timer_survives_the_collector() {
  const size_t mark = host_serial_mark();
  run_script("{ const t = lv.timer(50, () => { t.stop(); console.log('kept=yes'); }, { once: true }); }");
  JS_RunGC(JS_GetRuntime(jsvm_ctx));
  host_tick(100);
  check_printed("timer: one that nothing refers to still fires", mark, "kept", "yes");
  jsvm_stop();
  host_settle();
}

void one_shots_at_a_reload() {
  const size_t base = host_heap_live_bytes();
  const size_t mark = host_serial_mark();
  run_script(R"JS(
    const waiting = lv.timer(50, () => console.log("late=waiting"), { once: true });
    const fired = lv.timer(10, () => {}, { once: true });
    const stopped = lv.timer(50, () => console.log("late=stopped"), { once: true });
    stopped.stop();
    const again = lv.timer(10, () => { again.restart(); }, { once: true });
    lv.timer(50, () => console.log("late=unheld"), { once: true });
  )JS");
  host_tick(30);
  check("timer: the next script evaluates", run_script("lv.timer(100, () => console.log('next=ran'), { once: true })"));
  host_tick(200);
  check_printed("timer: the next script's one-shot fires", mark, "next", "ran");
  check("timer: none waiting at a reload fires after it", !host_serial_contains_since(mark, "late="));
  jsvm_stop();
  host_settle();
  check_eq("timer: a reload lets go of them all", host_heap_live_bytes(), base);
}

// ---- regression 2: a stale widget handle ----------------------------------

void stale_handle_throws_rather_than_corrupting() {
  // The handle outlives the widget: clean() deletes the child, then the script
  // writes through the handle it kept. Must be a JS TypeError, not a write into
  // freed memory. Under ASan a regression here is a use-after-free report.
  const char *kSrc = R"JS(
    const scr = lv.screen();
    const box = lv.obj(scr, { w: 100, h: 50 });
    const label = lv.label(box, { text: "doomed" });
    scr.clean();
    let threw = false;
    try { label.set({ text: "after free" }); } catch (e) { threw = true; }
    console.log('stale=' + threw);
  )JS";

  const size_t mark = host_serial_mark();
  check("ownership: stale-handle script evaluates", run_script(kSrc));
  check_printed("ownership: writing through a stale handle throws", mark, "stale", "true");

  jsvm_stop();
  host_settle();
}

// Reading through a stale handle has to fail the same way. Easy to get wrong by
// validating on the write path only, which would leave a getter dereferencing a
// freed object.
void stale_handle_read_also_throws() {
  const char *kSrc = R"JS(
    const scr = lv.screen();
    const box = lv.obj(scr, { w: 100, h: 50 });
    const slider = lv.slider(box, { value: 30 });
    scr.clean();
    let threw = false;
    try { slider.value(); } catch (e) { threw = true; }
    console.log('staleread=' + threw);
  )JS";

  const size_t mark = host_serial_mark();
  check("ownership: stale-read script evaluates", run_script(kSrc));
  check_printed("ownership: reading through a stale handle throws", mark, "staleread",
                "true");

  jsvm_stop();
  host_settle();
}

// ---- regression 1's twin, on the event trampoline --------------------------

// The trampoline dups its fn and widget for the duration of the call, for the
// same reason the timer one does: a handler is allowed to destroy the widget it
// is attached to, which fires LV_EVENT_DELETE and frees the binding holding the
// last reference mid-call.
//
// Every name in kEvents is a code an input device raises, and the harness
// registers none, so nothing a script can do from inside the VM reaches
// event_trampoline. lv_obj_send_event() from here does, and it is not a
// contrivance: it is the same entry point LVGL's own widgets use to raise an
// event outside a touch, and lv_indev_active() being null is exactly what a
// handler sees then. What this cannot reach is the other branch, fn(widget,x,y),
// which needs a real indev to have a point to report.
void event_trampoline_runs_the_handler() {
  const char *kSrc = R"JS(
    globalThis.clicks = 0;
    globalThis.gotSelf = false;
    const b = lv.button(lv.screen(), { text: "tap" });
    b.on("click", (self) => { globalThis.clicks++; globalThis.gotSelf = (self === b); });
  )JS";

  check("ownership: click-handler script evaluates", run_script(kSrc));

  lv_obj_t *btn = lv_obj_get_child(lv_screen_active(), 0);
  check("ownership: the button is on the screen", btn != nullptr);
  lv_obj_send_event(btn, LV_EVENT_CLICKED, nullptr);
  host_settle();

  // Exactly once, not merely non-zero, and both directions are reachable. Zero is
  // what a trampoline that is never entered gives: that was this suite's state
  // before this case existed. Above one is what a callback registered on both of
  // event_send_core's passes would give, since it calls lv_event_send() twice and
  // only the filter keeps a normal handler out of the first. check_printed matches
  // the whole line, so clicks=1 cannot be satisfied by clicks=10.
  const size_t mark = host_serial_mark();
  jsvm_repl_line("console.log('clicks=' + globalThis.clicks)");
  check_printed("ownership: a dispatched event calls the handler exactly once", mark,
                "clicks", "1");

  // The argument is the widget wrapper, not a fresh one: jsvm_bind_event dups the
  // `this` of .on(), so identity holds. Without this the first assertion would
  // pass on a trampoline that called fn with no arguments at all.
  const size_t mark2 = host_serial_mark();
  jsvm_repl_line("console.log('gotself=' + globalThis.gotSelf)");
  check_printed("ownership: the handler receives its own widget", mark2, "gotself", "true");

  jsvm_stop();
  host_settle();
}

// The hazard the fn dup exists for. The handler cleans the screen it sits on, so
// the button is deleted while LVGL is dispatching to it: hub_release() frees
// the binding whose fn is the closure currently
// executing. That drops the closure's last reference, and QuickJS frees its
// bytecode while the interpreter is still reading it — verified by deleting the
// dup, which reports a heap-use-after-free in JS_CallInternal with
// free_function_bytecode on the freeing stack. On hardware it was a
// LoadProhibited panic. The widget dup is a separate question and not covered
// here; see the case below.
//
// LVGL supports the shape, so a failure here is ours rather than a misuse of the
// API. What makes it legal is a mark-and-check pair rather than anything about the
// event list: lv_obj_send_event() pushes the lv_event_t onto a global in-flight
// list, lv_obj_delete() calls lv_event_mark_deleted() to set e->deleted on any
// whose target is going away, and lv_event_send() re-tests e->deleted after every
// callback returns and breaks out before touching the freed list again
// (lv_event.c:125, :141, :318). The back_array_head copy at :117 is a separate
// concern, freeing the array's contents once the header is gone.
void a_handler_may_clean_its_own_screen() {
  // Two counters, one either side of the clean(). `entered` alone would only say
  // the handler started, since the increment happens before the delete — what
  // proves it ran to the end is `finished`, set from a statement the interpreter
  // reaches only after the closure's binding has been freed underneath it. That
  // also catches a failure that unwinds the handler without aborting the process,
  // e.g. an exception thrown out of the delete path, which jsvm_call_reporting()
  // swallows into jsvm_report_exception() rather than propagating.
  const char *kSrc = R"JS(
    globalThis.entered = 0;
    globalThis.finished = 0;
    const b = lv.button(lv.screen(), { text: "self-destruct" });
    b.on("click", () => { globalThis.entered++; lv.screen().clean(); globalThis.finished++; });
  )JS";

  check("ownership: self-cleaning-handler script evaluates", run_script(kSrc));

  lv_obj_t *btn = lv_obj_get_child(lv_screen_active(), 0);
  check("ownership: the self-cleaning button is on the screen", btn != nullptr);
  lv_obj_send_event(btn, LV_EVENT_CLICKED, nullptr);
  host_settle();

  const size_t mark = host_serial_mark();
  jsvm_repl_line("console.log('entered=' + globalThis.entered)");
  check_printed("ownership: a handler that cleans its own screen is entered once", mark,
                "entered", "1");

  const size_t mark2 = host_serial_mark();
  jsvm_repl_line("console.log('finished=' + globalThis.finished)");
  check_printed("ownership: and runs past the delete to its last statement", mark2,
                "finished", "1");

  // And the widget really is gone, so the assertion above is about surviving the
  // delete rather than about a clean() that quietly did nothing.
  check_eq("ownership: the handler's clean() emptied the screen",
           lv_obj_get_child_count(lv_screen_active()), 0u);

  jsvm_stop();
  host_settle();
}

// Regression 2's rule, on the event path: a handler that outlives its own widget
// must get a TypeError from it, not a dangling lv_obj_t. The two cases above delete
// the widget too, but neither touches it afterwards, so nothing there exercises
// jsvm_arg_widget() from inside a live dispatch.
//
// What this deliberately does *not* prove is the trampoline's widget dup, and the
// reason is not the one it looks like. Deleting that dup together with its matching
// JS_FreeValue leaves every assertion in this suite green, and not because the
// wrapper is freed and the throw coincides: in *this* case the wrapper is never
// freed. JS_Call always passes JS_CALL_FLAG_COPY_ARGV (quickjs.c:20378), so the
// condition at :17632 holds whatever argc is, and a bytecode callee copies its
// arguments into its own frame at :17655, one js_dup per argument actually passed,
// capped at the declared count (n = min_int(argc, b->arg_count) at :17652; any
// remaining declared slots get JS_UNDEFINED rather than a dup, at :17656-17657). The
// handler here declares `self`, so it gets a reference of its own for the frame's
// lifetime, and the binding dropping its reference mid-handler takes the refcount
// to 1 rather than to 0. Measured rather than argued: with the dup gone, a handler
// that deletes its widget and then churns 20000 allocations still reads `self` with
// no sanitizer report.
//
// Be exact about the scope, because two neighbouring shapes do not get that
// protection. The copy is sized by the callee's declared parameter count
// (arg_allocated_size = b->arg_count at :17633, gated at :17651), so a handler
// declaring no parameters gets no copy and arg_buf stays the borrowed argv from
// :17645 — which is the shape of a_handler_may_clean_its_own_screen just above,
// where what keeps the wrapper alive is that script's own `const b`. And the copy
// is bytecode-only: :17620-17628 hands argv straight to call_func for a native or
// bound-to-native callable, which .on() accepts. Neither shape reads the widget
// after triggering the delete today, which is why the mutation still survives, but
// the dup is what makes that a property of the trampoline rather than of the
// handler someone happens to write. It stays for that reason, and because deleting
// it while leaving the JS_FreeValue *is* caught here, as an over-release. The fn
// dup is covered outright, by the case above this one. See docs/host-test.md.
//
// One trap worth recording, since it cost a round: `typeof self` looks like it
// touches the wrapper and does not. A JSValue carries its tag inline, so typeof
// reads the stack copy and never dereferences the object. Calling a method does.
void a_handler_whose_widget_is_unreferenced_by_script() {
  const char *kSrc = R"JS(
    globalThis.tag = "";
    lv.button(lv.screen(), { text: "unheld" }).on("click", (self) => {
      lv.screen().clean();
      let threw = false;
      try { self.bounds(); } catch (e) { threw = true; }
      globalThis.tag = threw ? "threw" : "returned";
    });
  )JS";

  check("ownership: unheld-widget script evaluates", run_script(kSrc));

  lv_obj_t *btn = lv_obj_get_child(lv_screen_active(), 0);
  check("ownership: the unheld button is on the screen", btn != nullptr);
  lv_obj_send_event(btn, LV_EVENT_CLICKED, nullptr);
  host_settle();

  const size_t mark = host_serial_mark();
  jsvm_repl_line("console.log('tag=' + globalThis.tag)");
  check_printed("ownership: a handler touching its deleted widget gets a TypeError",
                mark, "tag", "threw");

  jsvm_stop();
  host_settle();
}

// ---- the two release paths for event bindings ------------------------------

// A handler on the screen object and a handler on a child are released by
// different code: the child's on LV_EVENT_DELETE during
// lv_obj_clean(), the screen's only by jsvm_stop()'s explicit sweep, because
// lv_obj_clean() does not delete the screen it is cleaning. Both must run, and
// neither may double-free.
void screen_and_child_handlers_both_release() {
  const size_t base = host_heap_live_bytes();

  const char *kSrc = R"JS(
    const scr = lv.screen();
    scr.on("click", () => {});
    scr.on("press", () => {});
    const b = lv.button(scr, { text: "tap" });
    b.on("click", () => {});
    b.on("longpress", () => {});
  )JS";

  check("ownership: mixed-handler script evaluates", run_script(kSrc));
  host_tick(50);
  jsvm_stop();
  host_settle();

  check_eq("ownership: screen and child handlers both released",
           host_heap_live_bytes(), base);
}

// Many handlers on one widget, then deleting just that widget: every binding
// must come back through the single DELETE hook.
void deleting_a_widget_releases_all_its_handlers() {
  const size_t base = host_heap_live_bytes();

  const char *kSrc = R"JS(
    const scr = lv.screen();
    const b = lv.button(scr, { text: "many" });
    for (let i = 0; i < 12; i++) b.on("click", () => {});
    b.delete();
  )JS";

  check("ownership: many-handler script evaluates", run_script(kSrc));
  host_settle();
  jsvm_stop();
  host_settle();

  check_eq("ownership: deleting a widget releases all its handlers",
           host_heap_live_bytes(), base);
}

// Timers with no .stop() anywhere, so teardown is the only release point. This
// is the case the g_timers sweep in jsvm_stop() exists for.
void timers_left_running_at_teardown_are_released() {
  const size_t base = host_heap_live_bytes();

  const char *kSrc = R"JS(
    for (let i = 0; i < 6; i++) lv.timer(20, () => {});
  )JS";

  check("ownership: unstopped-timer script evaluates", run_script(kSrc));
  host_tick(120);
  jsvm_stop();
  host_settle();

  check_eq("ownership: timers left running at teardown are released",
           host_heap_live_bytes(), base);
}

// Calling .stop() twice must be a no-op the second time. timer_end() clears the
// binding's LVGL timer precisely so a later .stop() finds nothing; without that
// this is a double free.
void stopping_a_timer_twice_is_a_no_op() {
  const char *kSrc = R"JS(
    const t = lv.timer(20, () => {});
    t.stop();
    let threw = false;
    try { t.stop(); } catch (e) { threw = true; }
    console.log('doublestop_threw=' + threw);
  )JS";

  const size_t mark = host_serial_mark();
  check("ownership: double-stop script evaluates", run_script(kSrc));
  check_printed("ownership: stopping a timer twice does not throw", mark,
                "doublestop_threw", "false");

  host_tick(100);
  jsvm_stop();
  host_settle();
}

// ---- a widget LVGL keeps a pointer to --------------------------------------

// lv_keyboard_t holds a bare pointer to its textarea and LVGL clears it nowhere,
// so after keyboard.target(ta) the binding layer has to: every key pressed, and
// the next target(), goes through that pointer.

lv_obj_t *on_screen(const lv_obj_class_t *cls, int32_t i = 0) {
  return lv_obj_get_child_by_type(lv_screen_active(), i, cls);
}

// Presses a key the way lv_buttonmatrix delivers one: the button is selected,
// then the keyboard is sent LV_EVENT_VALUE_CHANGED, which its own handler takes.
bool press_key(lv_obj_t *kb, const char *key) {
  for (uint32_t i = 0;; i++) {
    const char *txt = lv_keyboard_get_button_text(kb, i);
    if (!txt) return false;
    if (strcmp(txt, key) != 0) continue;
    lv_buttonmatrix_set_selected_button(kb, i);
    lv_obj_send_event(kb, LV_EVENT_VALUE_CHANGED, nullptr);
    host_settle();
    return true;
  }
}

// Reads an expression back out of the running script.
void check_js(const char *name, const char *expr, const char *want) {
  const size_t mark = host_serial_mark();
  jsvm_repl_line((std::string("console.log('got=' + (") + expr + "))").c_str());
  check_printed(name, mark, "got", want);
}

void a_key_goes_to_the_targeted_textarea() {
  check("target: script evaluates", run_script(R"JS(
    globalThis.a = lv.textarea(lv.screen(), {});
    globalThis.b = lv.textarea(lv.screen(), {});
    globalThis.kb = lv.keyboard(lv.screen(), {});
    globalThis.chained = kb.target(a) === kb;
  )JS"));
  lv_obj_t *kb = on_screen(&lv_keyboard_class);
  check_js("target: returns the keyboard", "chained", "true");
  lv_obj_send_event(kb, LV_EVENT_VALUE_CHANGED, nullptr);
  check_js("target: with no key selected nothing is typed", "a.value() + '|' + b.value()", "|");
  check("target: the q key exists", press_key(kb, "q"));
  check_js("target: a key is typed into the field", "a.value() + '|' + b.value()", "q|");

  jsvm_repl_line("kb.target(b)");
  press_key(kb, "w");
  check_js("target: a new target takes the keys", "a.value() + '|' + b.value()", "q|w");

  jsvm_repl_line("kb.target(null)");
  check("target: null detaches", lv_keyboard_get_textarea(kb) == nullptr);
  press_key(kb, "e");
  press_key(kb, LV_SYMBOL_NEW_LINE);
  check_js("target: a detached keyboard types nowhere", "a.value() + '|' + b.value()", "q|w");

  jsvm_stop();
  host_settle();
}

// Anything but a textarea must be refused before LVGL is given it: the key
// handler casts whatever it holds to lv_textarea_t.
void target_refuses_anything_but_a_textarea() {
  check("target: wrong-kind script evaluates", run_script(R"JS(
    const scr = lv.screen();
    globalThis.ta = lv.textarea(scr, {});
    globalThis.kb = lv.keyboard(scr, {});
    kb.target(ta);
    const dead = lv.textarea(scr, {});
    dead.delete();
    const why = (...args) => {
      try { kb.target(...args); return "accepted"; }
      catch (e) { return e instanceof TypeError ? e.message : "not a TypeError"; }
    };
    globalThis.label = why(lv.label(scr, {}));
    globalThis.obj = why(lv.obj(scr, {}));
    globalThis.self = why(kb);
    globalThis.gone = why(dead);
    globalThis.none = why();
    globalThis.undef = why(undefined);
    globalThis.plain = why({});
  )JS"));
  const char *kKind = "target() needs an lv.textarea, or null to detach";
  check_js("target: a label is refused", "label", kKind);
  check_js("target: an obj is refused", "obj", kKind);
  check_js("target: the keyboard itself is refused", "self", kKind);
  check_js("target: a deleted textarea is refused", "gone", "widget has been deleted");
  check_js("target: no argument is refused", "none", kKind);
  check_js("target: undefined is refused", "undef !== 'accepted'", "true");
  check_js("target: a plain object is refused", "plain !== 'accepted'", "true");

  press_key(on_screen(&lv_keyboard_class), "q");
  check_js("target: a refused call leaves the target alone", "ta.value()", "q");

  jsvm_stop();
  host_settle();
}

// Every way a script can delete the field, each followed by a key press and by a
// new target, which are the two things that go through the pointer.
void deleting_the_targeted_textarea_detaches_it() {
  static const struct { const char *how; const char *line; } kRoutes[] = {
      {"delete()", "ta.delete()"},
      {"clean() on its container", "box.clean()"},
      {"delete() on its container", "box.delete()"},
  };
  for (auto &r : kRoutes) {
    const std::string name = std::string("target: field gone by ") + r.how;
    check((name + ", script evaluates").c_str(), run_script(R"JS(
      globalThis.box = lv.obj(lv.screen(), {});
      globalThis.ta = lv.textarea(box, {});
      globalThis.other = lv.textarea(lv.screen(), {});
      globalThis.kb = lv.keyboard(lv.screen(), {});
      kb.target(ta);
    )JS"));
    lv_obj_t *kb = on_screen(&lv_keyboard_class);
    jsvm_repl_line(r.line);
    check((name + ", the keyboard lets go").c_str(), lv_keyboard_get_textarea(kb) == nullptr);
    press_key(kb, "q");
    jsvm_repl_line("kb.target(other)");
    press_key(kb, "w");
    check_js((name + ", the next field works").c_str(), "other.value()", "w");
    jsvm_stop();
    host_settle();
  }
}

// The tick key sends "ready" to the keyboard and then to its textarea, so a
// handler that dismisses the field deletes it between the two.
void a_ready_handler_may_delete_the_field() {
  check("target: ready-handler script evaluates", run_script(R"JS(
    globalThis.ready = 0;
    const ta = lv.textarea(lv.screen(), {});
    const kb = lv.keyboard(lv.screen(), {});
    kb.target(ta);
    kb.on("ready", () => { globalThis.ready++; ta.delete(); });
  )JS"));
  press_key(on_screen(&lv_keyboard_class), LV_SYMBOL_OK);
  check_js("target: a ready handler that deletes the field runs once", "ready", "1");
  check("target: and the field is gone", on_screen(&lv_textarea_class) == nullptr);
  jsvm_stop();
  host_settle();
}

// The field looks for its keyboards in the list of all of them, so one that goes
// first has to leave that list, by either route.
void deleting_the_keyboard_first_is_safe() {
  for (const char *line : {"kb.delete()", "box.clean()"}) {
    const std::string name = std::string("target: keyboard gone by ") + line;
    check((name + ", script evaluates").c_str(), run_script(R"JS(
      globalThis.ta = lv.textarea(lv.screen(), {});
      globalThis.box = lv.obj(lv.screen(), {});
      globalThis.kb = lv.keyboard(box, {});
      globalThis.kb2 = lv.keyboard(lv.screen(), {});
      kb.target(ta);
      kb2.target(ta);
    )JS"));
    jsvm_repl_line(line);
    lv_obj_t *kb2 = on_screen(&lv_keyboard_class);
    press_key(kb2, "q");
    check_js((name + ", the other keyboard still types").c_str(), "ta.value()", "q");
    jsvm_repl_line("ta.delete()");
    check((name + ", then the field: the other lets go").c_str(),
          lv_keyboard_get_textarea(kb2) == nullptr);
    press_key(kb2, "w");
    jsvm_stop();
    host_settle();
  }
}

void two_keyboards_on_one_textarea_both_let_go() {
  check("target: two-keyboard script evaluates", run_script(R"JS(
    globalThis.ta = lv.textarea(lv.screen(), {});
    lv.keyboard(lv.screen(), {}).target(ta);
    lv.keyboard(lv.screen(), {}).target(ta);
  )JS"));
  jsvm_repl_line("ta.delete()");
  for (int32_t i = 0; i < 2; i++) {
    lv_obj_t *kb = on_screen(&lv_keyboard_class, i);
    check("target: each keyboard lets go", lv_keyboard_get_textarea(kb) == nullptr);
    press_key(kb, "q");
  }
  jsvm_stop();
  host_settle();
}

// A field the keyboard has moved on from must not take the current target with
// it.
void a_former_target_has_no_hold_on_the_keyboard() {
  check("target: retarget script evaluates", run_script(R"JS(
    globalThis.a = lv.textarea(lv.screen(), {});
    globalThis.b = lv.textarea(lv.screen(), {});
    globalThis.kb = lv.keyboard(lv.screen(), {});
  )JS"));
  lv_obj_t *b = on_screen(&lv_textarea_class, 1);
  lv_obj_t *kb = on_screen(&lv_keyboard_class);

  jsvm_repl_line("kb.target(a).target(a).target(a)");
  jsvm_repl_line("kb.target(b)");
  jsvm_repl_line("a.delete()");
  check("target: deleting the former field changes nothing", lv_keyboard_get_textarea(kb) == b);
  press_key(kb, "q");
  check_js("target: the current field still gets the keys", "b.value()", "q");
  jsvm_stop();
  host_settle();
}

// Teardown deletes the screen's children oldest first, so each order of creation
// is a different order of deletion. The second script runs in what is left.
void a_targeted_keyboard_survives_reload() {
  for (const char *src : {
           "const t = lv.textarea(lv.screen(), {}); lv.keyboard(lv.screen(), {}).target(t);",
           "const k = lv.keyboard(lv.screen(), {}); k.target(lv.textarea(lv.screen(), {}));"}) {
    const size_t base = host_heap_live_bytes();
    check("target: reload script evaluates", run_script(src));
    press_key(on_screen(&lv_keyboard_class), "q");
    check("target: the next script starts over it", run_script(src));
    press_key(on_screen(&lv_keyboard_class), "q");
    jsvm_stop();
    host_settle();
    check_eq("target: teardown gives everything back", host_heap_live_bytes(), base);
  }
}

// The tick key reaches the field's own handler, which sets the text and then
// deletes the field. The text set before that leaves LVGL's event list full, so
// the next callback added to it moves it.
void a_ready_handler_may_set_the_text_and_delete_the_field() {
  check("target: set-then-delete script evaluates", run_script(R"JS(
    globalThis.ready = 0;
    const ta = lv.textarea(lv.screen(), {});
    const kb = lv.keyboard(lv.screen(), {});
    kb.target(ta);
    ta.on("ready", () => { globalThis.ready++; ta.value(""); ta.delete(); });
    ta.value("x");
  )JS"));
  press_key(on_screen(&lv_keyboard_class), LV_SYMBOL_OK);
  check_js("target: a ready handler that sets the text and deletes the field runs once", "ready", "1");
  check("target: and that field is gone", on_screen(&lv_textarea_class) == nullptr);
  jsvm_stop();
  host_settle();
}

// ---- handlers that delete what LVGL is typing with --------------------------

// LVGL frees a widget deleted by its own handler through a copy of its event list
// taken before the handlers ran, so a callback added by one of them must not make
// the list move. It moves when it is full, which removing a callback leaves it.
void fill_event_list(lv_obj_t *obj) {
  static const lv_event_cb_t none = [](lv_event_t *) {};
  lv_obj_add_event_cb(obj, none, LV_EVENT_CLICKED, nullptr);
  lv_obj_remove_event_cb(obj, none);
}

// Everything above sends events by hand. These cases tap the panel instead, with
// a pointer device of their own, so that every LVGL frame a real key press has on
// the stack is there to touch what the handler deleted.
struct Finger {
  static inline lv_point_t at = {0, 0};
  static inline bool down = false;
  lv_indev_t *indev = lv_indev_create();
  Finger() {
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, [](lv_indev_t *, lv_indev_data_t *d) {
      d->point = at;
      d->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    });
  }
  ~Finger() { lv_indev_delete(indev); }

  void tap(int32_t x, int32_t y, uint32_t hold) {
    at.x = x;
    at.y = y;
    down = true;
    host_tick(hold);
    down = false;
    host_tick(50);
  }

  void tap_middle(lv_obj_t *obj, uint32_t hold) {
    lv_obj_update_layout(obj);
    tap((obj->coords.x1 + obj->coords.x2) / 2, (obj->coords.y1 + obj->coords.y2) / 2, hold);
  }

  bool tap_key(lv_obj_t *kb, const char *key, uint32_t hold) {
    lv_obj_update_layout(kb);
    for (uint32_t i = 0;; i++) {
      const char *txt = lv_keyboard_get_button_text(kb, i);
      if (!txt) return false;
      if (strcmp(txt, key) != 0) continue;
      const lv_area_t &a = reinterpret_cast<lv_buttonmatrix_t *>(kb)->button_areas[i];
      tap(kb->coords.x1 + (a.x1 + a.x2) / 2, kb->coords.y1 + (a.y1 + a.y2) / 2, hold);
      return true;
    }
  }
};

// A null `key` taps the field itself.
struct Trigger { const char *name, *props, *on, *event, *key; };
const Trigger kTriggers[] = {
    {"field change, a letter", "", "ta", "change", "q"},
    {"field change, enter", "", "ta", "change", LV_SYMBOL_NEW_LINE},
    {"field change, backspace", "", "ta", "change", LV_SYMBOL_BACKSPACE},
    {"field change, a letter under maxLength", "maxLength: 5", "ta", "change", "q"},
    {"field change, enter under maxLength", "maxLength: 5", "ta", "change", LV_SYMBOL_NEW_LINE},
    {"field change, a letter in a password", "password: true", "ta", "change", "q"},
    {"field ready, tick", "", "ta", "ready", LV_SYMBOL_OK},
    {"field ready, enter in one line", "oneLine: true", "ta", "ready", LV_SYMBOL_NEW_LINE},
    {"field cancel", "", "ta", "cancel", LV_SYMBOL_KEYBOARD},
    {"keyboard change, a letter", "", "kb", "change", "q"},
    {"keyboard change, enter", "", "kb", "change", LV_SYMBOL_NEW_LINE},
    {"keyboard ready", "", "kb", "ready", LV_SYMBOL_OK},
    {"keyboard cancel", "", "kb", "cancel", LV_SYMBOL_KEYBOARD},
    {"field press", "", "ta", "press", nullptr},
    {"field pressing", "", "ta", "pressing", nullptr},
    {"field longpress", "", "ta", "longpress", nullptr},
    {"field release", "", "ta", "release", nullptr},
    {"field click", "", "ta", "click", nullptr},
    {"keyboard press", "", "kb", "press", "q"},
    {"keyboard pressing", "", "kb", "pressing", "q"},
    {"keyboard longpress", "", "kb", "longpress", "q"},
    {"keyboard release", "", "kb", "release", "q"},
    {"keyboard release, tick", "", "kb", "release", LV_SYMBOL_OK},
    {"keyboard click", "", "kb", "click", "q"},
};

// `gone` is which of the two handles must be refused once the action has run.
struct Action { const char *js, *gone; };
const Action kActions[] = {
    {"ta.delete()", "ta"},
    {"kb.delete()", "kb"},
    {"tabox.clean()", "ta"},
    {"kbox.clean()", "kb"},
    {"box.delete()", "ta kb"},
    {"box.clean()", "ta kb"},
    {"lv.screen().clean()", "ta kb"},
    {"root.unmount()", "ta kb"},
    {"kb.target(null)", ""},
    {"kb.target(spare)", ""},
    {"ta.value('x'); ta.delete()", "ta"},
    {"ta.set({ value: 'x' }); tabox.clean()", "ta"},
    {"kb.target(null).target(ta); ta.delete()", "ta"},
    {"kb.target(spare).target(ta); box.delete()", "ta kb"},
    {"ta.on('press', () => {}); ta.delete()", "ta"},
    {"kb.on('press', () => {}); kb.delete()", "kb"},
    {"ta.on('press', () => {}); kb.on('press', () => {}); lv.screen().clean()", "ta kb"},
    {"ta.on('press', () => {}); kb.on('press', () => {}); root.unmount()", "ta kb"},
    {"sys.launch('/next.js')", ""},
};

std::string read_file(const char *path) {
  std::string out;
  if (FILE *f = fopen(path, "rb")) {
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) out.append(buf, n);
    fclose(f);
  }
  return out;
}

// The runtime mounts the field and the keyboard for root.unmount(), so that the
// unmount is the real one, and is left out of the rest. It mounts them straight
// into `box`, since all it is ever asked to do is to unmount the two.
void key_handler_case(const Trigger &t, const Action &a) {
  static const std::string ui = read_file(UI_RUNTIME_PATH);
  const bool jsx = strstr(a.js, "root.") != nullptr;
  const std::string name = std::string("keys: ") + t.name + ", " + a.js;
  const std::string field = std::string("{ w: 200, h: 40, value: 'ab', ") + t.props + " }";
  const std::string build = jsx ? R"JS(
    const keep = name => w => { if (w) globalThis[name] = w; };
    globalThis.root = UI.render([
      UI.h("textarea", Object.assign()JS" + field + R"JS(, { ref: keep("ta") })),
      UI.h("keyboard", { ref: keep("kb"), w: "100%", h: 130, align: "bottom-mid" }),
    ], box);
  )JS" : R"JS(
    globalThis.tabox = lv.obj(box, { w: "100%", h: 40, pad: 0, border: 0, scroll: false });
    globalThis.kbox = lv.obj(box, { w: "100%", h: 130, align: "bottom-mid", pad: 0, border: 0 });
    globalThis.ta = lv.textarea(tabox, )JS" + field + R"JS();
    globalThis.kb = lv.keyboard(kbox, { w: "100%", h: "100%" });
  )JS";
  const std::string src = (jsx ? ui : "") + R"JS(
    globalThis.box = lv.obj(lv.screen(), { w: "100%", h: "100%", pad: 0, border: 0, scroll: false });
  )JS" + build + R"JS(
    globalThis.spare = lv.textarea(lv.screen(), { hidden: true });
    kb.target(ta).target(spare).target(ta);
    ta.value("ab");
    globalThis.ran = 0;
    globalThis.finished = 0;
    )JS" + t.on + ".on('" + t.event + "', () => { if (ran++) return; " + a.js + R"JS(; finished++; });
    globalThis.gone = () => Object.entries({ ta, kb }).filter(([, w]) => {
      try { w.index(); return false; } catch (e) { return e.message === "widget has been deleted"; }
    }).map(([k]) => k).join(" ");
  )JS";
  const size_t mark = host_serial_mark();
  if (!run_script(src.c_str())) return bad(name.c_str(), host_serial_since(mark));

  {
    Finger finger;
    lv_obj_t *box = lv_obj_get_child(lv_screen_active(), 0);
    lv_obj_t *ta = lv_obj_get_child(box, 0);
    lv_obj_t *kb = lv_obj_get_child(box, 1);
    if (!jsx) {
      ta = lv_obj_get_child(ta, 0);
      kb = lv_obj_get_child(kb, 0);
    }
    fill_event_list(ta);
    fill_event_list(kb);
    const uint32_t hold = strcmp(t.event, "longpress") == 0 ? 500 : 50;
    if (!t.key) finger.tap_middle(ta, hold);
    else if (!finger.tap_key(kb, t.key, hold)) bad(name.c_str(), "no such key");
  }
  // "pressing" repeats while the finger is down; every other event comes once.
  const char *ran = strcmp(t.event, "pressing") == 0 ? "Math.min(ran, 1)" : "ran";
  check_js(name.c_str(), (std::string(ran) + " + '/' + finished + ' ' + gone()").c_str(), (std::string("1/1 ") + a.gone).c_str());

  // What the supervisor does with sys.launch() once loop() has unwound.
  if (jsvm_take_pending_launch()) run_script("lv.textarea(lv.screen(), {});");
  jsvm_stop();
  host_settle();
}

void handlers_may_delete_what_lvgl_is_typing_with() {
  for (const Trigger &t : kTriggers)
    for (const Action &a : kActions) key_handler_case(t, a);
}

// The same for a widget of any other kind: a handler adds some of its own and then
// deletes the widget it is running for, which the handler after it must not see.
void a_handler_may_add_a_handler_and_delete_its_widget() {
  for (const char *tag : {"button", "obj", "slider"}) {
    for (const char *event : {"press", "pressing", "longpress", "release", "click"}) {
      for (const char *gone : {"w.delete()", "box.clean()", "box.delete()", "lv.screen().clean()"}) {
        const std::string name = std::string("add then delete: ") + tag + " " + event + ", " + gone;
        if (!run_script((std::string(R"JS(
          globalThis.ran = 0;
          const box = lv.obj(lv.screen(), { w: "100%", h: "100%" });
          const w = lv.)JS") + tag + "(box, { w: 100, h: 60 }); w.on('" + event + R"JS(', () => {
            ran++;
            for (const e of ["press", "click", "change"]) w.on(e, () => { ran += 100; });
            )JS" + gone + "; }); w.on('" + event + "', () => { ran += 1000; });").c_str())) {
          bad(name.c_str(), "script did not evaluate");
          continue;
        }
        lv_obj_t *w = lv_obj_get_child(lv_obj_get_child(lv_screen_active(), 0), 0);
        fill_event_list(w);
        {
          Finger finger;
          finger.tap_middle(w, strcmp(event, "longpress") == 0 ? 500 : 50);
        }
        check_js(name.c_str(), "ran", "1");
        jsvm_stop();
        host_settle();
      }
    }
  }
}

// The deletion can also come from an event raised while a handler of the same widget
// is running. No call a script makes raises one, so a callback of the test's does it
// here, when the handler makes a label.
void a_nested_handler_may_delete_the_widget() {
  check("nested: script evaluates", run_script(R"JS(
    globalThis.log = "";
    const box = lv.obj(lv.screen(), {});
    globalThis.b = lv.button(lv.screen(), {});
    b.on("click", () => {
      log += "<";
      if (log === "<") lv.label(box, {});
      else b.delete();
      log += ">";
    });
    b.on("click", () => { log += "x"; });
  )JS"));
  lv_obj_t *b = on_screen(&lv_button_class);
  lv_obj_add_event_cb(on_screen(&lv_obj_class), [](lv_event_t *e) {
    lv_obj_send_event(static_cast<lv_obj_t *>(lv_event_get_user_data(e)), LV_EVENT_CLICKED, nullptr);
  }, LV_EVENT_CHILD_CREATED, b);
  lv_obj_send_event(b, LV_EVENT_CLICKED, nullptr);
  check_js("nested: both calls finish and no other handler runs", "log", "<<>>");
  check("nested: the widget is gone", on_screen(&lv_button_class) == nullptr);
  jsvm_stop();
  host_settle();
}

// Handlers run in the order they were added, and one added by a handler waits for
// the next event.
void handlers_run_in_order_and_new_ones_wait() {
  check("order: script evaluates", run_script(R"JS(
    globalThis.log = "";
    let added = false;
    const b = lv.button(lv.screen(), {});
    b.on("click", () => { log += "a"; if (!added) { added = true; b.on("click", () => { log += "c"; }); } });
    b.on("press", () => { log += "p"; });
    b.on("click", () => { log += "b"; });
  )JS"));
  lv_obj_t *b = on_screen(&lv_button_class);
  lv_obj_send_event(b, LV_EVENT_CLICKED, nullptr);
  check_js("order: a handler added by a handler waits", "log", "ab");
  lv_obj_send_event(b, LV_EVENT_CLICKED, nullptr);
  check_js("order: and then runs last", "log", "ababc");
  lv_obj_send_event(b, LV_EVENT_PRESSED, nullptr);
  check_js("order: each event reaches only its own", "log", "ababcp");
  jsvm_stop();
  host_settle();
}

// What keeps the list from moving: once a widget has a handler, and from the start
// on a keyboard, nothing a script calls adds or removes a callback.
void a_script_never_changes_a_live_event_list() {
  check("event list: script evaluates", run_script(R"JS(
    globalThis.ta = lv.textarea(lv.screen(), {});
    globalThis.kb = lv.keyboard(lv.screen(), {});
    globalThis.b = lv.button(lv.screen(), {});
    ta.on("click", () => {});
    b.on("click", () => {});
  )JS"));
  lv_obj_t *const objs[] = {on_screen(&lv_textarea_class), on_screen(&lv_keyboard_class),
                            on_screen(&lv_button_class)};
  uint32_t before[3];
  for (int i = 0; i < 3; i++) before[i] = lv_obj_get_event_count(objs[i]);
  for (const char *line : {"ta.value('x')", "ta.set({ value: 'y' })", "kb.target(ta)", "kb.target(null)",
                           "ta.on('ready', () => {})", "kb.on('ready', () => {})", "b.on('press', () => {})"}) {
    jsvm_repl_line(line);
    for (int i = 0; i < 3; i++)
      check_eq((std::string("event list: unchanged by ") + line).c_str(), lv_obj_get_event_count(objs[i]), before[i]);
  }
  jsvm_stop();
  host_settle();
}

// ---- widgets made of parts ---------------------------------------------------

// Everything a script can hold. LVGL finds a roller's label and a tabview's bar and
// pages by child index, and a textarea's label by pointer, so the children of those
// three are not a script's to delete or to add to. The rest are cleaned, filled and
// reordered here and then used, which is what `use` is for, so one LVGL starts
// building out of children fails rather than halting a panel.
const struct { const char *tag; bool refused; const char *use; } kKinds[] = {
    {"obj", false, "lv.label(w, {})"},
    {"button", false, "w.set({ text: 'again' })"},
    {"label", false, "w.set({ text: 'again' })"},
    {"slider", false, "w.value(3); w.value()"},
    {"switch", false, "w.value(true); w.value()"},
    {"arc", false, "w.value(3); w.value()"},
    {"list", false, "w.add('again').set({ text: 'x' })"},
    {"chart", false, "w.push(3)"},
    {"tabview", true, "w.addTab('again'); w.set({ bar: 20 })"},
    {"textarea", true, "w.value('again'); w.value()"},
    {"keyboard", false, "w.target(null)"},
    {"bar", false, "w.value(3); w.value()"},
    {"checkbox", false, "w.set({ text: 'again', value: true }); w.value()"},
    {"roller", true, "w.set({ options: ['c', 'd'], value: 1 }); w.value()"},
    {"dropdown", false, "w.set({ options: ['c', 'd'], value: 1 }); w.value()"},
    {"spinner", false, "w.set({ duration: 500 })"},
    {"led", false, "w.value(true); w.value()"},
    {"box", false, "lv.label(w, {})"},
    {"list row", false, "w.set({ text: 'again' })"},
    {"tab page", false, "tabs.addTab('again'); tabs.set({ bar: 20 })"},
    {"screen", false, "lv.label(w, {})"},
};

// Makes w of the kind and use() from the table. A row and a page have one before them.
bool make_kind(const char *tag, const char *use) {
  return run_script((std::string(R"JS(
    const make = {
      "list row": () => { const l = lv.list(lv.screen(), {}); l.add("first"); return l.add("row"); },
      "tab page": () => { globalThis.tabs = lv.tabview(lv.screen(), {}); tabs.addTab("first"); return tabs.addTab("one"); },
      "screen": () => lv.screen(),
    };
    lv.obj(lv.screen(), { hidden: true });
    const tag = ")JS") + tag + R"JS(";
    globalThis.w = make[tag] ? make[tag]() : lv[tag](lv.screen(), { text: "x", options: ["a", "b"] });
    globalThis.use = () => { )JS" + use + R"JS(; };
    globalThis.attempt = fn => {
      try { fn(); globalThis.got = "allowed"; }
      catch (e) { globalThis.got = (e instanceof TypeError ? "TypeError: " : "other: ") + e.message; }
      try { use(); } catch (e) { globalThis.got += " | use() threw " + e.message; }
    };
  )JS").c_str());
}

void every_maker_is_in_the_table() {
  std::string tags;
  for (auto &k : kKinds) tags += std::string("'") + k.tag + "',";
  check("kinds: script evaluates", run_script(""));
  check_js("kinds: every lv function is in kKinds, or known not to be a maker",
           ("Object.keys(lv).filter(n => typeof lv[n] === 'function' && !['screen', 'size', 'textWidth', 'timer', " + tags +
            "].includes(n)).join()").c_str(), "");
  jsvm_stop();
  host_settle();
}

void clean_is_refused_where_the_children_are_the_widget() {
  for (auto &k : kKinds) {
    const std::string name = std::string("clean: ") + k.tag;
    check((name + ", script evaluates").c_str(), make_kind(k.tag, k.use));
    jsvm_repl_line(k.refused ? "attempt(() => w.clean())" : "attempt(() => { lv.label(w, {}); w.clean(); })");
    check_js((name + (k.refused ? " is refused" : " is allowed")).c_str(), "got",
             k.refused ? "TypeError: clean() would delete the parts this widget is made of" : "allowed");
    host_tick(50);  // and it can still be drawn
    jsvm_stop();
    host_settle();
  }
}

// A script's own widget among the ones LVGL finds by position is taken for one of
// them once .index() has put it there: a roller given options writes them into
// whatever is its first child as if it were a label.
void a_script_widget_goes_only_where_it_is_safe() {
  static const struct { const char *name, *run; } kMoves[] = {
      {"added", "kid()"},
      {"moved to the front", "const k = kid(); k.index(0); if (k.index() !== 0) throw Error('not moved')"},
      {"moved among others", "const k = kid(); kid(); for (const at of [1, -1, 0]) { k.index(at); use(); }"},
      {"moved and deleted", "const k = kid(); k.index(0); use(); k.delete()"},
      {"inside one that moves", "kid(); for (const at of [0, 1, 0]) { w.index(at); use(); }"},
  };
  Finger finger;
  for (auto &k : kKinds) {
    for (auto &move : kMoves) {
      for (const char *kid : {"obj", "label", "button"}) {
        const std::string name = std::string(k.tag) + ": " + kid + " " + move.name;
        check((name + ", script evaluates").c_str(), make_kind(k.tag, k.use));
        jsvm_repl_line((std::string("globalThis.kid = () => lv.") + kid + "(w, { text: 'kid' })").c_str());
        // w, but for a row or a page the list or the tabview it is in.
        const bool screen = strcmp(k.tag, "screen") == 0;
        lv_obj_t *w = screen ? lv_screen_active() : lv_obj_get_child(lv_screen_active(), 1);
        const uint32_t parts = lv_obj_get_child_count(w);
        jsvm_repl_line((std::string("attempt(() => { ") + move.run + "; })").c_str());
        const std::string refusal = std::string("TypeError: an lv.") + k.tag + " cannot have other widgets inside it";
        check_js(name.c_str(), "got", k.refused ? refusal.c_str() : "allowed");
        if (k.refused) {
          check_eq((name + ", nothing was made").c_str(), lv_obj_get_child_count(w), parts);
        } else {
          finger.tap_middle(w, 50);
        }
        jsvm_stop();
        host_settle();
      }
    }
  }
}

// The one widget a script can hold that LVGL does find by position. Nothing breaks:
// the page is shown by the tab whose place it took.
void moving_a_tab_page_swaps_the_tabs_pages() {
  check("tab page: script evaluates", run_script(R"JS(
    const tabs = lv.tabview(lv.screen(), {});
    globalThis.a = tabs.addTab("a");
    globalThis.b = tabs.addTab("b");
    globalThis.shown = () => [a, b].map(p => { const x = p.bounds().x; return x >= 0 && x < lv.size().w; }).join();
  )JS"));
  check_js("tab page: the first tab shows the first page", "shown()", "true,false");
  jsvm_repl_line("b.index(0)");
  check_js("tab page: and the page moved to its place after that", "shown()", "false,true");
  jsvm_stop();
  host_settle();
}

// Three children, and where .index(n) puts the middle one.
void a_position_out_of_range_moves_nothing() {
  check("index: script evaluates", run_script(R"JS(
    globalThis.order = n => {
      const box = lv.obj(lv.screen(), {});
      const kids = ["a", "b", "c"].map(text => lv.label(box, { text }));
      const same = kids[1].index(n) === kids[1];
      const got = ["a", "b", "c"].map((name, i) => [kids[i].index(), name]).sort().map(k => k[1]).join("");
      box.delete();
      return same ? got : "not chainable";
    };
  )JS"));
  static const struct { const char *n, *want; } kCases[] = {
      {"0", "bac"}, {"1", "abc"}, {"2", "acb"}, {"3", "abc"}, {"4", "abc"}, {"99", "abc"},
      {"-1", "acb"}, {"-2", "abc"}, {"-3", "bac"}, {"-4", "abc"}, {"-99", "abc"},
      {"2.9", "acb"}, {"'2'", "acb"}, {"NaN", "bac"}, {"null", "bac"}, {"undefined", "bac"}, {"2 ** 32 + 2", "acb"},
  };
  for (auto &c : kCases)
    check_js((std::string("index: ") + c.n).c_str(), (std::string("order(") + c.n + ")").c_str(), c.want);
  check_js("index: the screen", "[lv.screen().index(), lv.screen().index(0).index()].join()", "-1,-1");
  jsvm_stop();
  host_settle();
}

// ---- a dropdown and its list ----------------------------------------------------

// LVGL draws the list as a label on the screen that borrows the dropdown's own copy
// of the options, and goes on pointing at them after it has closed. So the cases
// here change or delete the dropdown under a list that is open, or has been, and
// then draw and use what is left.

lv_obj_t *list_label(lv_obj_t *dd) { return lv_obj_get_child(lv_dropdown_get_list(dd), 0); }

void draw_a_frame() {
  lv_obj_invalidate(lv_screen_active());
  host_tick(50);
}

// The screen's y of a row of the list, whether or not it is scrolled to there.
int32_t row_y(lv_obj_t *dd, int32_t row) {
  lv_obj_t *label = list_label(dd);
  const int32_t h = lv_font_get_line_height(lv_obj_get_style_text_font(label, LV_PART_MAIN)) +
                    lv_obj_get_style_text_line_space(label, LV_PART_MAIN);
  return label->coords.y1 + row * h + h / 3;
}

// A row the user can see that is not the selected one, or the only one there is.
int32_t another_row(lv_obj_t *dd) {
  const lv_area_t &a = lv_dropdown_get_list(dd)->coords;
  const int32_t count = lv_dropdown_get_option_count(dd), selected = lv_dropdown_get_selected(dd);
  for (int32_t i = 0; i < count; i++)
    if (i != selected && row_y(dd, i) > a.y1 && row_y(dd, i) < a.y2) return i;
  return selected;
}

lv_obj_t *find_dropdown(lv_obj_t *in) {
  for (uint32_t i = 0; i < lv_obj_get_child_count(in); i++) {
    lv_obj_t *c = lv_obj_get_child(in, i);
    if (lv_obj_check_type(c, &lv_dropdown_class)) return c;
    if (lv_obj_t *deeper = find_dropdown(c)) return deeper;
  }
  return nullptr;
}

uint32_t lists_on_screen() {
  uint32_t n = 0;
  for (uint32_t i = 0; i < lv_obj_get_child_count(lv_screen_active()); i++)
    n += lv_obj_check_type(lv_obj_get_child(lv_screen_active(), i), &lv_dropdownlist_class);
  return n;
}

// What a script can do to an open dropdown, with the options and the selection it
// should be left with. A null `options` is for the ones that take it away.
struct WhileOpen { const char *js, *options; int32_t selected; bool closes = false; };
const char *const kSixOptions = "o0\no1\no2\no3\no4\no5";
const WhileOpen kWhileOpen[] = {
    {"d.set({ options: ['a', 'b', 'c', 'd'] })", "a\nb\nc\nd", 2},
    {"d.set({ options: 'a\\nb' })", "a\nb", 1},
    {"d.set({ options: ['a'] })", "a", 0},
    {"d.set({ options: [] })", "", 0},
    {"d.set({ options: OPTS.concat('more', 'and more') })", "o0\no1\no2\no3\no4\no5\nmore\nand more", 2},
    {"d.set({ options: ['new', 'newer'].concat(OPTS) })", "new\nnewer\no0\no1\no2\no3\no4\no5", 4},
    {"d.set({ options: OPTS.concat('more'), value: 2 })", "o0\no1\no2\no3\no4\no5\nmore", 2},
    {"d.set({ options: ['a', 'b'], value: 9 })", "a\nb", 1},
    {"d.set({ options: OPTS })", kSixOptions, 2},
    {"d.set({ options: OPTS, value: 1 })", kSixOptions, 1},
    {"for (let i = 0; i < 9; i++) d.set({ options: OPTS.slice(i % 5), value: 1 })", "o3\no4\no5", 1},
    {"d.set({ value: 4 })", kSixOptions, 4},
    {"d.value(4)", kSixOptions, 4},
    {"d.value(99)", kSixOptions, 5},
    {"d.set({ text: 'x' })", kSixOptions, 2},
    {"d.set({ font: 28 })", kSixOptions, 2},
    {"d.set({ w: 90, h: 50, align: 'top-right', x: -5, y: 5 })", kSixOptions, 2},
    {"d.set({ x: 9, y: 9 })", kSixOptions, 2},
    {"d.set({ bg: 'ff0000', color: '00ff00', border: 2, borderColor: '0000ff', pad: 4, radius: 3 })", kSixOptions, 2},
    {"d.set({ flex: 'row', flexAlign: 'center', scroll: false, clickable: false, range: [0, 9] })", kSixOptions, 2},
    {"d.set({ hidden: true })", kSixOptions, 2, true},
    {"box.set({ hidden: true })", kSixOptions, 2, true},
    {"d.set({ hidden: true, options: ['a', 'b', 'c', 'd'] })", "a\nb\nc\nd", 2, true},
    {"d.close()", kSixOptions, 2, true},
    {"d.close().set({ options: ['a', 'b', 'c', 'd'] })", "a\nb\nc\nd", 2, true},
    {"d.open().set({ options: ['a', 'b', 'c', 'd'] }).close()", "a\nb\nc\nd", 2, true},
    {"lv.screen().set({ font: 20 })", kSixOptions, 2},
    {"d.set({ options: ['a', 'b', 'c', 'd'] }); lv.screen().set({ font: 20 })", "a\nb\nc\nd", 2},
    {"d.index(0).bounds()", kSixOptions, 2},
    {"lv.label(d, {}); d.clean()", kSixOptions, 2},
    {"d.delete()", nullptr, 0},
    {"d.set({ options: ['a', 'b', 'c', 'd'] }).delete()", nullptr, 0},
    {"box.clean()", nullptr, 0},
    {"outer.clean()", nullptr, 0},
    {"box.delete()", nullptr, 0},
    {"outer.delete()", nullptr, 0},
    {"outer.index(-1); lv.screen().clean()", nullptr, 0},
    {"lv.screen().clean()", nullptr, 0},
    {"sys.launch('/next.js')", nullptr, 0},
};

// Where the user is when it happens: looking at the list, holding a finger on a row
// of it, or done with it.
enum class ListIs { Open, Pressed, Closed };

void while_open_case(const WhileOpen &a, ListIs is) {
  const std::string name = std::string("dropdown: ") +
      (is == ListIs::Open ? "open, " : is == ListIs::Pressed ? "pressed, " : "closed again, ") + a.js;
  if (!run_script(R"JS(
    const OPTS = ["o0", "o1", "o2", "o3", "o4", "o5"];
    globalThis.outer = lv.obj(lv.screen(), { w: "100%", h: "100%", pad: 0, border: 0 });
    globalThis.box = lv.obj(outer, { w: "100%", h: "100%", pad: 0, border: 0 });
    globalThis.d = lv.dropdown(box, { w: 120, options: OPTS, value: 2 });
    globalThis.events = "";
    for (const e of ["change", "ready", "cancel"]) d.on(e, w => { events += e + w.value() + " "; });
  )JS")) return bad(name.c_str(), "script did not evaluate");

  Finger finger;
  lv_obj_t *dd = find_dropdown(lv_screen_active());
  finger.tap_middle(dd, 50);
  if (!lv_dropdown_is_open(dd)) return bad(name.c_str(), "a tap did not open the list");
  draw_a_frame();
  if (is == ListIs::Closed) finger.tap_middle(dd, 50);
  if (is == ListIs::Pressed) {
    Finger::at = {lv_dropdown_get_list(dd)->coords.x1 + 10, row_y(dd, another_row(dd))};
    Finger::down = true;
    host_tick(50);
  }
  jsvm_repl_line("events = ''");
  const size_t mark = host_serial_mark();
  jsvm_repl_line(a.js);
  if (host_serial_contains_since(mark, "Error")) bad(name.c_str(), host_serial_since(mark));
  draw_a_frame();
  if (jsvm_take_pending_launch()) run_script("lv.dropdown(lv.screen(), {});");

  if (!a.options) {
    Finger::down = false;
    draw_a_frame();
    check_eq((name + ", its list went with it").c_str(), lists_on_screen(), strstr(a.js, "launch") ? 1 : 0);
  } else {
    check((name + ", the options").c_str(), strcmp(lv_dropdown_get_options(dd), a.options) == 0);
    check_eq((name + ", the selection").c_str(), lv_dropdown_get_selected(dd), a.selected);
    check((name + ", the list stays as it was, or closes").c_str(), lv_dropdown_is_open(dd) == (is != ListIs::Closed && !a.closes));
    check_js((name + ", and the script hears nothing of it").c_str(), "events", "");
    if (is == ListIs::Pressed) {
      Finger::down = false;
      draw_a_frame();
    } else {
      if (strstr(a.js, "hidden: true")) jsvm_repl_line("box.set({ hidden: false }); d.set({ hidden: false })");
      if (is == ListIs::Closed || a.closes) lv_dropdown_open(dd);
      check((name + ", the list shows the options").c_str(), strcmp(lv_label_get_text(list_label(dd)), a.options) == 0);
      const int32_t row = another_row(dd);
      finger.tap(lv_dropdown_get_list(dd)->coords.x1 + 10, row_y(dd, row), 50);
      check_eq((name + ", a row can be picked").c_str(), lv_dropdown_get_selected(dd), row);
    }
    // Taking its touch away takes the finger off the list, so lifting it picks nothing. Nor
    // does it when the list has become too short to reach it.
    const bool let_go = is == ListIs::Pressed && !a.closes && (strstr(a.js, "clickable: false") ||
                                                               Finger::at.y > lv_dropdown_get_list(dd)->coords.y2);
    if (is == ListIs::Pressed && a.closes) check_eq((name + ", and nothing is picked").c_str(), lv_dropdown_get_selected(dd), a.selected);
    check((name + ", which closes the list").c_str(), lv_dropdown_is_open(dd) == let_go);
    draw_a_frame();
  }
  jsvm_stop();
  host_settle();
  check_eq((name + ", stopped").c_str(), lv_obj_get_child_count(lv_screen_active()), 0);
}

void an_open_dropdown_may_be_changed_or_deleted() {
  for (ListIs is : {ListIs::Open, ListIs::Pressed, ListIs::Closed})
    for (auto &a : kWhileOpen) while_open_case(a, is);
}

// An app that refreshes the options every few seconds must not move the list under
// the user's finger. It does move to a row that a value selects, since one that is not
// in view cannot be seen to be the selected one.
void a_refresh_leaves_an_open_list_where_the_user_scrolled_it() {
  check("dropdown refresh: script evaluates", run_script(R"JS(
    globalThis.nets = n => Array.from({ length: n }, (_, i) => "net " + i + " of " + n);
    globalThis.d = lv.dropdown(lv.screen(), { w: 140, options: nets(30), value: 1 });
  )JS"));
  lv_obj_t *dd = on_screen(&lv_dropdown_class), *list = lv_dropdown_get_list(dd);
  Finger finger;
  finger.tap_middle(dd, 50);
  draw_a_frame();
  Finger::at = {list->coords.x1 + 10, list->coords.y2 - 10};
  Finger::down = true;
  host_tick(50);
  for (int i = 0; i < 8; i++) { Finger::at.y -= 10; host_tick(20); }
  const int32_t dragged = lv_obj_get_scroll_y(list);
  check("dropdown refresh: the list was dragged", dragged > 20);

  for (const char *line : {"d.set({ options: nets(31), value: 1 })", "d.set({ options: nets(31) })",
                           "d.set({ options: nets(29), value: 1 })",
                           "d.set({ options: ['new', 'newer'].concat(nets(29)) })"}) {
    jsvm_repl_line(line);
    draw_a_frame();
    check_eq((std::string("dropdown refresh: mid-drag, not scrolled by ") + line).c_str(), lv_obj_get_scroll_y(list), dragged);
  }
  check_eq("dropdown refresh: though the selected option has moved down", lv_dropdown_get_selected(dd), 3);
  Finger::down = false;
  host_tick(1000);
  check("dropdown refresh: a drag does not pick a row", lv_dropdown_is_open(dd));

  jsvm_repl_line("d.set({ options: nets(30), value: 20 })");
  draw_a_frame();
  check("dropdown refresh: a new selection is scrolled to",
        row_y(dd, 20) > list->coords.y1 && row_y(dd, 20) < list->coords.y2);
  const int32_t there = lv_obj_get_scroll_y(list);
  jsvm_repl_line("d.set({ options: nets(29) })");
  check_eq("dropdown refresh: and without one it stays there", lv_obj_get_scroll_y(list), there);

  jsvm_repl_line("d.set({ value: 28 })");
  const int32_t tall = lv_obj_get_height(list);
  jsvm_repl_line("d.set({ options: ['only'] })");
  draw_a_frame();
  check("dropdown refresh: the list shrinks to its options", lv_obj_get_height(list) < tall);
  check("dropdown refresh: and the one row is in view",
        row_y(dd, 0) > list->coords.y1 && row_y(dd, 0) < list->coords.y2);

  jsvm_repl_line("d.set({ options: nets(30), value: 20 })");
  draw_a_frame();
  check("dropdown refresh: a value the old options had no row for is scrolled to",
        row_y(dd, 20) > list->coords.y1 && row_y(dd, 20) < list->coords.y2);
  const char *copy = lv_dropdown_get_options(dd);
  jsvm_repl_line("d.set({ options: nets(30) })");
  check("dropdown refresh: options it already has are not set again", lv_dropdown_get_options(dd) == copy);

  // "ready" is what a script hears when the list opens, and none of the above opened it.
  jsvm_repl_line("globalThis.readies = 0; d.on('ready', () => readies++); d.set({ options: nets(3) })");
  check_js("dropdown refresh: is not heard as opening", "readies", "0");
  finger.tap_middle(dd, 50);
  finger.tap_middle(dd, 50);
  check("dropdown refresh: closed and opened again", lv_dropdown_is_open(dd));
  check_js("dropdown refresh: which is heard", "readies", "1");
  jsvm_stop();
  host_settle();
}

// LVGL raises "ready" from inside lv_dropdown_open(), between showing the list and
// giving it its text, and "change" from the release of a row.
void a_dropdown_handler_may_set_the_options() {
  for (const char *event : {"ready", "change", "cancel"}) {
    const std::string name = std::string("dropdown handler: ") + event;
    check((name + ", script evaluates").c_str(), run_script((std::string(R"JS(
      globalThis.ran = 0;
      globalThis.d = lv.dropdown(lv.screen(), { options: ["a", "b", "c"], value: 2 });
      d.on(")JS") + event + R"JS(", () => { ran++; d.set({ options: ["x", "y", "z", "n" + ran], value: 1 }); });
    )JS").c_str()));
    lv_obj_t *dd = on_screen(&lv_dropdown_class);
    Finger finger;
    finger.tap_middle(dd, 50);
    draw_a_frame();
    finger.tap(lv_dropdown_get_list(dd)->coords.x1 + 10, row_y(dd, another_row(dd)), 50);
    draw_a_frame();
    check_js((name + ", runs once").c_str(), "ran", "1");
    check((name + ", and its options are in").c_str(), strcmp(lv_dropdown_get_options(dd), "x\ny\nz\nn1") == 0);
    jsvm_stop();
    host_settle();
  }
}

// The row a user picks may be what dismisses the picker.
void a_change_handler_may_delete_the_dropdown() {
  for (const char *gone : {"d.delete()", "box.clean()", "box.delete()", "lv.screen().clean()"}) {
    const std::string name = std::string("dropdown handler: change, ") + gone;
    check((name + ", script evaluates").c_str(), run_script((std::string(R"JS(
      globalThis.ran = 0;
      const box = lv.obj(lv.screen(), { w: "100%", h: "100%" });
      const d = lv.dropdown(box, { options: ["a", "b", "c"], value: 2 });
      d.on("change", () => { ran++; )JS") + gone + "; });").c_str()));
    lv_obj_t *dd = find_dropdown(lv_screen_active());
    Finger finger;
    finger.tap_middle(dd, 50);
    finger.tap(lv_dropdown_get_list(dd)->coords.x1 + 10, row_y(dd, another_row(dd)), 50);
    draw_a_frame();
    check_js((name + ", runs once").c_str(), "ran", "1");
    check_eq((name + ", its list went with it").c_str(), lists_on_screen(), 0);
    jsvm_stop();
    host_settle();
  }
}

// The runtime sends options only when their contents change, and deletes what it
// unmounts itself.
void an_open_dropdown_survives_the_component_runtime() {
  check("dropdown jsx: script evaluates", run_script((read_file(UI_RUNTIME_PATH) + R"JS(
    globalThis.opts = ["a", "b", "c"];
    globalThis.sets = 0;
    globalThis.tree = () => UI.h("dropdown", { w: 120, options: opts.slice(), value: 1, ref: w => {
      if (!w || w.counted) return;
      w.counted = true;
      const set = w.set;
      w.set = p => { sets++; return set.call(w, p); };
    } });
    globalThis.root = UI.render(tree());
  )JS").c_str()));
  lv_obj_t *dd = find_dropdown(lv_screen_active());
  Finger finger;
  finger.tap_middle(dd, 50);
  draw_a_frame();
  jsvm_repl_line("root.update(tree())");
  draw_a_frame();
  check_js("dropdown jsx: equal options in a new array are not sent", "sets", "0");
  jsvm_repl_line("opts = ['x', 'y', 'z', 'w']; root.update(tree())");
  draw_a_frame();
  check_js("dropdown jsx: other options are", "sets", "1");
  check("dropdown jsx: the open list shows them",
        lv_dropdown_is_open(dd) && strcmp(lv_label_get_text(list_label(dd)), "x\ny\nz\nw") == 0);
  jsvm_repl_line("root.update(null)");
  draw_a_frame();
  check_eq("dropdown jsx: unmounted while open, its list goes too", lists_on_screen(), 0);
  jsvm_repl_line("root.update(tree())");
  draw_a_frame();
  finger.tap_middle(find_dropdown(lv_screen_active()), 50);
  jsvm_repl_line("root.unmount()");
  draw_a_frame();
  check_eq("dropdown jsx: and with the whole tree", lists_on_screen(), 0);
  jsvm_stop();
  host_settle();
}

// ---- text and data LVGL holds a copy of --------------------------------------------

// A roller's label has a copy of its own, so there is nothing here to dangle, but it
// is replaced under a finger and under the animation that follows one.
void a_rollers_options_may_change_while_it_moves() {
  for (const char *infinite : {"false", "true"}) {
    for (const char *change : {"options: ['a', 'b']", "options: ['a']", "options: ['e', 'd', 'c', 'b', 'a']",
                               "options: ['c', 'e', 'c', 'd', 'e']", "infinite: !INFINITE",
                               "options: OPTS, infinite: !INFINITE", "options: OPTS", "infinite: INFINITE",
                               "options: OPTS.slice(), infinite: INFINITE"}) {
      for (bool held : {true, false}) {
        const std::string name = std::string("roller: ") + change + (held ? " under a finger" : " mid-animation") +
                                 ", infinite " + infinite;
        check((name + ", script evaluates").c_str(), run_script((std::string("globalThis.INFINITE = ") + infinite + R"JS(;
          globalThis.OPTS = ["a", "b", "c", "d", "e"];
          globalThis.r = lv.roller(lv.screen(), { options: OPTS, value: 2, infinite: INFINITE });
          globalThis.change = props => {
            const now = props.options || OPTS, row = r.value(), first = now.indexOf(OPTS[row]);
            globalThis.want = now[row] === OPTS[row] ? row : first < 0 ? Math.min(row, now.length - 1) : first;
            globalThis.passed = first >= 0 && first < want;
            r.set(props);
          };
        )JS").c_str()));
        lv_obj_t *r = on_screen(&lv_roller_class);
        lv_obj_t *label = lv_obj_get_child(r, 0);
        Finger finger;
        lv_obj_update_layout(r);
        const int32_t still = label->coords.y1;
        Finger::at = {(r->coords.x1 + r->coords.x2) / 2, (r->coords.y1 + r->coords.y2) / 2};
        Finger::down = true;
        host_tick(50);
        for (int i = 0; i < 4; i++) { Finger::at.y -= 8; host_tick(20); }
        Finger::down = held;
        host_tick(20);
        lv_obj_update_layout(r);
        const int32_t moved = label->coords.y1;
        check((name + ", it is on the move").c_str(), moved != still);
        jsvm_repl_line((std::string("change({ ") + change + " })").c_str());
        lv_obj_update_layout(r);
        const bool nothing_new = strstr(change, "OPTS") ? !strstr(change, "!") : !strcmp(change, "infinite: INFINITE");
        if (nothing_new) {
          check_eq((name + ", not disturbed").c_str(), label->coords.y1, moved);
          if (!held) {
            host_tick(50);
            check((name + ", and goes on moving").c_str(), label->coords.y1 != moved);
          }
        }
        draw_a_frame();
        check_js((name + ", the option is still selected").c_str(), "r.value() - want", "0");
        if (strstr(change, "'c', 'e', 'c'"))
          check_js((name + ", and not the one like it further up").c_str(), "passed", "true");
        Finger::down = false;
        host_tick(1000);
        lv_obj_update_layout(r);
        // The selected row is the one in the middle.
        const int32_t h = lv_font_get_line_height(lv_obj_get_style_text_font(r, LV_PART_MAIN)) +
                          lv_obj_get_style_text_line_space(r, LV_PART_MAIN);
        const int32_t rows = lv_obj_get_height(label) / h;
        const int32_t middle = ((r->coords.y1 + r->coords.y2) / 2 - label->coords.y1) / h;
        const int32_t count = lv_roller_get_option_count(r);
        check((name + ", a row is in the middle").c_str(), middle >= 0 && middle <= rows);
        check_eq((name + ", and it is the selected one").c_str(), middle % count, lv_roller_get_selected(r));
        jsvm_stop();
        host_settle();
      }
    }
  }
}

// The rest of what a script hands a widget to show, replaced between two frames.
void what_a_widget_shows_may_be_replaced() {
  check("replaced: script evaluates", run_script(R"JS(
    const s = lv.screen();
    const all = [
      [lv.label(s, {}), n => ({ text: "label " + n })], [lv.button(s, {}), n => ({ text: "button " + n })],
      [lv.checkbox(s, {}), n => ({ text: "box " + n })], [lv.list(s, {}).add("row"), n => ({ text: "row " + n })],
      [lv.textarea(s, {}), n => ({ placeholder: "hint " + n })], [lv.textarea(s, {}), n => ({ value: "text " + n })],
      [lv.chart(s, { points: 60 }), n => ({ points: n })],
    ];
    const chart = all.at(-1)[0];
    globalThis.replace = n => {
      for (const [w, props] of all) w.set(props(n));
      for (let i = 0; i < 70; i++) chart.push(i);
    };
  )JS"));
  for (const char *n : {"50", "3", "9999"}) {
    const size_t mark = host_serial_mark();
    jsvm_repl_line((std::string("replace(") + n + "); console.log('done=1')").c_str());
    draw_a_frame();
    check_printed((std::string("replaced: drawn after ") + n).c_str(), mark, "done", "1");
  }
  jsvm_stop();
  host_settle();
}

// ---- handlers that delete their own widget ------------------------------------------

// LVGL's own handler for a widget is still running around every event it raises, and
// some of it goes on using the widget. So each event of each kind is fired by the
// finger that causes it, and its handler deletes the widget by every route there is.

lv_obj_t *nth_child(std::initializer_list<int32_t> path) {
  lv_obj_t *o = lv_screen_active();
  for (int32_t i : path) o = lv_obj_get_child(o, i);
  return o;
}

struct Gesture { const char *name; void (*make)(Finger &, lv_obj_t *); };

// Starts on the widget, to the other side of its middle where there is room for that.
void drag_across(lv_obj_t *obj, int32_t dx, int32_t dy) {
  lv_obj_update_layout(obj);
  const lv_area_t a = obj->coords;
  Finger::at = {LV_CLAMP(a.x1 + 3, (a.x1 + a.x2) / 2 - 3 * dx, a.x2 - 3),
                LV_CLAMP(a.y1 + 3, (a.y1 + a.y2) / 2 - 3 * dy, a.y2 - 3)};
  Finger::down = true;
  host_tick(40);
  for (int i = 0; i < 6; i++) {
    Finger::at.x += dx;
    Finger::at.y += dy;
    host_tick(20);
  }
  Finger::down = false;
  host_tick(600);
}

// Each does nothing once what it was going to touch has gone.
bool still_there(lv_obj_t *obj) { return lv_obj_is_valid(obj); }

lv_obj_t *widget_or_null(const lv_obj_class_t *cls, lv_obj_t *obj) {
  return still_there(obj) && lv_obj_check_type(obj, cls) ? obj : nullptr;
}

void open_and_tap(Finger &f, lv_obj_t *obj, int32_t (*y)(lv_obj_t *dd)) {
  lv_obj_t *dd = widget_or_null(&lv_dropdown_class, obj);
  if (!dd) return;
  f.tap_middle(dd, 50);
  if (!still_there(dd) || !lv_dropdown_is_open(dd)) return;
  f.tap(lv_dropdown_get_list(dd)->coords.x1 + 10, y(dd), 50);
}

const Gesture kGestures[] = {
    {"tap", [](Finger &f, lv_obj_t *w) { f.tap_middle(w, 50); }},
    {"hold", [](Finger &f, lv_obj_t *w) { f.tap_middle(w, 600); }},
    {"drag right", [](Finger &, lv_obj_t *w) { drag_across(w, 12, 0); }},
    {"drag left", [](Finger &, lv_obj_t *w) { drag_across(w, -12, 0); }},
    {"fling up", [](Finger &, lv_obj_t *w) { drag_across(w, 0, -8); }},
    {"tap twice", [](Finger &f, lv_obj_t *w) {
      f.tap_middle(w, 50);
      if (still_there(w)) f.tap_middle(w, 50);
    }},
    {"tap, then elsewhere", [](Finger &f, lv_obj_t *w) {
      f.tap_middle(w, 50);
      f.tap(315, 5, 50);
    }},
    {"open, pick another row", [](Finger &f, lv_obj_t *w) {
      open_and_tap(f, w, [](lv_obj_t *dd) { return row_y(dd, another_row(dd)); });
    }},
    {"open, pick the same row", [](Finger &f, lv_obj_t *w) {
      open_and_tap(f, w, [](lv_obj_t *dd) { return row_y(dd, lv_dropdown_get_selected(dd)); });
    }},
    {"opened by the script, pick another row", [](Finger &f, lv_obj_t *w) {
      if (!widget_or_null(&lv_dropdown_class, w)) return;
      jsvm_repl_line("w.open()");
      f.tap(lv_dropdown_get_list(w)->coords.x1 + 10, row_y(w, another_row(w)), 50);
    }},
    {"opened by the script, then elsewhere", [](Finger &f, lv_obj_t *w) {
      if (!widget_or_null(&lv_dropdown_class, w)) return;
      jsvm_repl_line("w.open()");
      host_settle();
      f.tap(315, 5, 50);
    }},
    {"tap the second tab", [](Finger &f, lv_obj_t *w) {
      // The page a script holds is in the tabview's content, and the bar beside that.
      if (!widget_or_null(&lv_tabview_class, w)) return;
      f.tap_middle(lv_tabview_get_tab_button(w, 1), 50);
    }},
    {"swipe to the next tab", [](Finger &, lv_obj_t *w) {
      if (widget_or_null(&lv_tabview_class, w)) drag_across(lv_tabview_get_content(w), -30, 0);
    }},
    {"key q", [](Finger &f, lv_obj_t *w) { if (widget_or_null(&lv_keyboard_class, w)) f.tap_key(w, "q", 50); }},
    {"key tick", [](Finger &f, lv_obj_t *w) { if (widget_or_null(&lv_keyboard_class, w)) f.tap_key(w, LV_SYMBOL_OK, 50); }},
    {"key keyboard", [](Finger &f, lv_obj_t *w) { if (widget_or_null(&lv_keyboard_class, w)) f.tap_key(w, LV_SYMBOL_KEYBOARD, 50); }},
    {"typed q", [](Finger &f, lv_obj_t *w) {
      if (widget_or_null(&lv_textarea_class, w)) f.tap_key(nth_child({0, 1}), "q", 50);
    }},
    {"typed tick", [](Finger &f, lv_obj_t *w) {
      if (widget_or_null(&lv_textarea_class, w)) f.tap_key(nth_child({0, 1}), LV_SYMBOL_OK, 50);
    }},
    {"typed keyboard", [](Finger &f, lv_obj_t *w) {
      if (widget_or_null(&lv_textarea_class, w)) f.tap_key(nth_child({0, 1}), LV_SYMBOL_KEYBOARD, 50);
    }},
};

const char *const kEventNames[] = {"click", "change", "pressing", "press", "longpress", "release", "ready", "cancel"};

// What each kind is made as, and which events a finger can raise on it. An event
// missing from the list is one that none of the gestures raises.
struct Handled { const char *tag, *make, *fires; };
const char *const kTouchOnly = "click pressing press longpress release";
const Handled kHandled[] = {
    {"obj", "lv.obj(box, { w: 200, h: 80 })", kTouchOnly},
    {"button", "lv.button(box, { w: 200, h: 80 })", kTouchOnly},
    {"label", "lv.label(box, { w: 200, h: 80, clickable: true })", kTouchOnly},
    {"slider", "lv.slider(box, { w: 200, h: 30, value: 30 })", "click change pressing press longpress release"},
    {"switch", "lv.switch(box, { w: 100, h: 50 })", "click change pressing press longpress release"},
    {"arc", "lv.arc(box, { w: 110, h: 110, value: 30 })", "click change pressing press longpress release"},
    {"list", "lv.list(box, { w: 200, h: 80 })", kTouchOnly},
    {"chart", "lv.chart(box, { w: 200, h: 80 })", "click change pressing press longpress release"},
    {"tabview", "lv.tabview(box, { w: 300, h: 110 })", "change"},
    {"textarea", "lv.textarea(box, { w: 200, h: 40, value: 'ab' })", "click change pressing press longpress release ready cancel"},
    {"keyboard", "lv.keyboard(box, { w: '100%', h: 110 })", "click change pressing press longpress release ready cancel"},
    {"bar", "lv.bar(box, { w: 200, h: 80, clickable: true })", kTouchOnly},
    {"checkbox", "lv.checkbox(box, { text: 'pick me' })", "click change pressing press longpress release"},
    {"roller", "lv.roller(box, { options: ['a', 'b', 'c', 'd'], value: 1 })", "click change pressing press longpress release"},
    {"dropdown", "lv.dropdown(box, { w: 120, options: ['a', 'b', 'c', 'd'], value: 1 })", "click change pressing press longpress release ready cancel"},
    {"spinner", "lv.spinner(box, { w: 80, h: 80, clickable: true })", "click change pressing press longpress release"},
    {"led", "lv.led(box, { w: 80, h: 80, clickable: true })", kTouchOnly},
    {"box", "lv.box(box, { w: 200, h: 80, clickable: true })", kTouchOnly},
    {"list row", "lv.list(box, { w: 200, h: 80 }).add('row')", kTouchOnly},
    {"tab page", "tabs(lv.tabview(box, { w: 300, h: 110 }))", kTouchOnly},
};

const char *const kDeletions[] = {
    "w.delete()", "box.delete()", "box.clean()", "outer.delete()", "outer.clean()",
    "lv.screen().clean()", "lv.screen().clean(); lv.slider(lv.button(lv.screen(), { w: 200, h: 90 }), { w: 100 })",
    "sys.launch('/next.js')",
};

// Makes w and runs `handlers` to give it some. Null if the script threw.
lv_obj_t *make_handled(const Handled &k, bool jsx, const std::string &handlers) {
  static const std::string ui = read_file(UI_RUNTIME_PATH);
  // The runtime makes what lv[tag](box, props) would, from the same props.
  std::string made = std::string("globalThis.w = ") + k.make + ";";
  if (jsx) {
    const size_t open = made.find('{');
    made = std::string("const ref = x => { if (x) globalThis.w = x; };\nglobalThis.root = UI.render(UI.h('") + k.tag +
           "', Object.assign(" + made.substr(open, made.rfind(')') - open) + ", { ref })), box);";
  }
  if (!run_script(((jsx ? ui : std::string()) + R"JS(
    const tabs = tv => { const page = tv.addTab("one"); tv.addTab("two"); return page; };
    globalThis.outer = lv.obj(lv.screen(), { w: "100%", h: "100%", pad: 0, border: 0, scroll: false });
    globalThis.box = lv.obj(outer, { w: "100%", h: "100%", pad: 0, border: 0 });
    )JS" + made + R"JS(
    lv.obj(box, { y: 400 });   // so that the box scrolls, which takes a press away from w
    const tag = ")JS" + k.tag + R"JS(";
    if (tag === "tabview") tabs(w);
    if (tag === "textarea") lv.keyboard(outer, { w: "100%", h: 110, align: "bottom-mid" }).target(w);
    if (tag === "keyboard") w.target(lv.textarea(outer, { hidden: true }));
  )JS" + handlers).c_str())) return nullptr;

  lv_obj_t *w = nth_child({0, 0, 0});
  if (strcmp(k.tag, "list row") == 0) w = lv_obj_get_child(w, 0);
  if (strcmp(k.tag, "tab page") == 0) w = lv_obj_get_child(lv_tabview_get_content(w), 0);
  return w;
}

// The same, and then the gesture on it.
bool gesture_case(const Handled &k, const Gesture &g, bool jsx, const std::string &handlers) {
  lv_obj_t *w = make_handled(k, jsx, handlers);
  if (!w) return false;
  Finger finger;
  draw_a_frame();
  fill_event_list(w);
  g.make(finger, w);
  draw_a_frame();
  return true;
}

void end_gesture_case(const std::string &name) {
  jsvm_stop();
  host_settle();
  check_eq((name + ", nothing left").c_str(), lv_obj_get_child_count(lv_screen_active()), 0);
}

// The events of kEventNames that the gesture raises when nothing is deleted.
std::string events_raised(const Handled &k, const Gesture &g) {
  const std::string name = std::string("deleting handler: ") + k.tag + " by " + g.name;
  std::string names;
  for (const char *event : kEventNames) names += std::string("'") + event + "',";
  check((name + ", script evaluates").c_str(),
        gesture_case(k, g, false, "globalThis.heard = {}; for (const e of [" + names + "]) w.on(e, () => { heard[e] = 1; });"));
  const size_t mark = host_serial_mark();
  jsvm_repl_line("console.log('heard= ' + Object.keys(heard).join(' ') + ' ')");
  const std::string said = host_serial_since(mark);
  end_gesture_case(name);
  return said.substr(said.find("heard=") + 6);
}

// Its handler for `event` does `action`, the first time it runs.
void deleting_handler_case(const Handled &k, const char *event, const Gesture &g, const char *action, bool jsx) {
  const std::string name = std::string("deleting handler: ") + k.tag + " " + event + " by " + g.name + ", " + action;
  const std::string on = std::string("w.on('") + event + "', ";
  check((name + ", script evaluates").c_str(), gesture_case(k, g, jsx, R"JS(
    globalThis.end = "did not run";
    let ran = 0;
    )JS" + on + R"JS(() => {
      if (ran++) return;
      )JS" + action + R"JS(;
      try { w.index(); end = "kept"; } catch (e) { end = e.message; }
    });
    )JS" + on + R"JS(() => { if (end !== "kept") end = "another handler ran afterwards"; });
  )JS"));
  check_js(name.c_str(), "end", strstr(action, "launch") ? "kept" : "widget has been deleted");
  jsvm_take_pending_launch();
  end_gesture_case(name);
}

void any_handler_may_delete_its_own_widget() {
  std::string kinds, handled;
  for (auto &k : kKinds) if (strcmp(k.tag, "screen") != 0) kinds += k.tag + std::string(",");
  for (auto &k : kHandled) handled += k.tag + std::string(",");
  check("deleting handler: every kind is in kHandled", kinds == handled);

  for (auto &k : kHandled) {
    bool jsx = false;
    for (const char *tag : {"obj", "button", "slider", "textarea", "keyboard", "roller", "dropdown"})
      jsx = jsx || strcmp(tag, k.tag) == 0;
    std::string raised[std::size(kGestures)];
    for (size_t i = 0; i < std::size(kGestures); i++) raised[i] = events_raised(k, kGestures[i]);

    std::string fires;
    for (const char *event : kEventNames) {
      bool fired = false;
      for (size_t i = 0; i < std::size(kGestures); i++) {
        if (raised[i].find(std::string(" ") + event + " ") == std::string::npos) continue;
        fired = true;
        for (const char *action : kDeletions) deleting_handler_case(k, event, kGestures[i], action, false);
        if (jsx) deleting_handler_case(k, event, kGestures[i], "root.unmount()", true);
      }
      if (fired) fires += (fires.empty() ? "" : " ") + std::string(event);
    }
    check((std::string("deleting handler: ") + k.tag + " raises " + k.fires + ", and did " + fires).c_str(), fires == k.fires);
  }
}

// What tools/box-props.mjs goes by when it says that a handler is never called: a kind that is
// made without `clickable` raises nothing, whatever a finger does on it, on what is in it or
// from the screen onto it. That it would with `clickable` shows that the finger got there.
void a_kind_made_without_clickable_hears_nothing() {
  std::string deaf;
  for (const auto &k : kHandled) {
    std::string make = k.make;
    const std::string given = ", clickable: true";
    if (const size_t at = make.find(given); at != std::string::npos) make.erase(at, given.size());
    const Handled bare = {k.tag, make.c_str(), ""};
    lv_obj_t *w = make_handled(bare, false, "");
    const bool takes_touches = !w || lv_obj_has_flag(w, LV_OBJ_FLAG_CLICKABLE);
    end_gesture_case(std::string("not clickable: ") + k.tag);
    if (takes_touches) continue;
    deaf += k.tag + std::string(" ");

    for (const Gesture &g : kGestures) {
      const std::string raised = events_raised(bare, g);
      for (const char *event : kEventNames)
        check((std::string("not clickable: ") + k.tag + " by " + g.name + " raises no " + event).c_str(),
              raised.find(std::string(" ") + event + " ") == std::string::npos);
    }

    for (const bool clickable : {false, true}) {
      const std::string name = std::string(clickable ? "clickable: " : "not clickable: ") + k.tag;
      std::string names;
      for (const char *event : kEventNames) names += std::string("'") + event + "',";
      check((name + ", script evaluates").c_str(), run_script((std::string(R"JS(
        const s = lv.screen();
        s.set({ scroll: false });
        globalThis.w = lv.)JS") + k.tag + "(s, { x: 100, w: 100, h: 100, clickable: " + (clickable ? "true" : "false") + R"JS( });
        globalThis.heard = {};
        globalThis.take = () => { const was = Object.keys(heard).sort().join(" "); heard = {}; return was; };
        for (const e of [)JS" + names + R"JS(]) w.on(e, () => { heard[e] = 1; });
        globalThis.taps = 0;
        lv.button(w, { align: "bottom-mid", w: 30, h: 30 }).on("click", () => { taps++; });
      )JS").c_str()));
      Finger finger;
      lv_obj_t *w = nth_child({0});
      draw_a_frame();
      Finger::at = {20, 20};
      Finger::down = true;
      host_tick(50);
      for (int x = 30; x <= 150; x += 10) { Finger::at.x = x; host_tick(20); }
      host_tick(600);
      Finger::down = false;
      host_tick(50);
      // A spinner that can be touched is dragged like an arc.
      const std::string reached = std::string(strcmp(k.tag, "spinner") == 0 ? "change " : "") + "longpress pressing";
      check_js((name + ", a finger from the screen onto it").c_str(), "take()", clickable ? reached.c_str() : "");
      finger.tap_middle(lv_obj_get_child(w, -1), 50);
      check_js((name + ", a tap on a button in it").c_str(), "taps + take()", "1");
      end_gesture_case(name);
    }
  }
  check(("not clickable: label, spinner and box, as in MADE_WITHOUT, and here " + deaf).c_str(), deaf == "label spinner box ");
}

// The layer raises these events itself, so a script must hear what LVGL raised: each
// once, in the same order, with the value already set and the finger's position.
void raised_again_events_are_heard_as_lvgl_raised_them() {
  check("raised again: script evaluates", run_script(R"JS(
    globalThis.heard = [];
    globalThis.where = true;
    const s = lv.screen();
    const d = lv.dropdown(s, { w: 120, options: ["a", "b", "c", "d"], value: 1 });
    const l = lv.slider(s, { y: 150, w: 200, h: 30, value: 30 });
    for (const w of [d, l])
      for (const e of ["press", "ready", "cancel", "change", "release", "click"])
        w.on(e, (_, x, y) => { heard.push(e + w.value()); where = where && x > 0 && y > 0; });
    globalThis.take = () => heard.splice(0).join();
  )JS"));
  lv_obj_t *dd = on_screen(&lv_dropdown_class), *slider = on_screen(&lv_slider_class);
  Finger finger;
  auto pick = [&](uint32_t row) { finger.tap(lv_dropdown_get_list(dd)->coords.x1 + 10, row_y(dd, row), 50); };
  finger.tap_middle(dd, 50);
  check_js("raised again: opening", "take()", "press1,ready1,release1,click1");
  pick(2);
  check_js("raised again: picking a row", "take()", "cancel2,change2");
  finger.tap_middle(dd, 50);
  pick(2);
  check_js("raised again: picking the same row", "take()", "press2,ready2,release2,click2,cancel2,change2");
  finger.tap_middle(dd, 50);
  finger.tap_middle(dd, 50);
  check_js("raised again: closing with a second tap", "take()", "press2,ready2,release2,click2,press2,cancel2,release2,click2");
  finger.tap_middle(dd, 50);
  finger.tap(315, 5, 50);
  check_js("raised again: closing with a tap elsewhere", "take()", "press2,ready2,release2,click2,cancel2");
  finger.tap_middle(slider, 50);
  const std::string value = std::to_string(lv_slider_get_value(slider));
  check("raised again: the tap moved the slider", value != "30");
  check_js("raised again: tapping a slider", "take()", ("press30,change" + value + ",release" + value + ",click" + value).c_str());

  // While it is dragged, not only at the end.
  Finger::at = {slider->coords.x1 + 20, (slider->coords.y1 + slider->coords.y2) / 2};
  Finger::down = true;
  host_tick(50);
  for (int i = 0; i < 5; i++) { Finger::at.x += 20; host_tick(40); }
  check_js("raised again: a slider follows the finger", "heard.filter(e => e.startsWith('change')).length > 3", "true");
  Finger::down = false;
  host_tick(50);
  check_js("raised again: with the finger's position", "where", "true");

  // No finger on this board does the rest, but a port with a keypad or an encoder can.
  jsvm_repl_line("take()");
  Finger::at.x = slider->coords.x1 + 20;
  Finger::down = true;
  host_tick(50);
  lv_indev_wait_release(finger.indev);
  Finger::down = false;
  host_tick(50);
  check_js("raised again: a slider that loses the press", "take().replace(/[0-9]/g, '')", "press,change,release");
  uint32_t key = LV_KEY_RIGHT;
  lv_obj_send_event(slider, LV_EVENT_KEY, &key);
  check_js("raised again: a slider and a key", "take().replace(/[0-9]/g, '')", "change");
  int32_t turn = 1;
  lv_obj_send_event(slider, LV_EVENT_ROTARY, &turn);
  check_js("raised again: a slider and an encoder", "take().replace(/[0-9]/g, '')", "change");
  key = LV_KEY_DOWN;
  lv_obj_send_event(dd, LV_EVENT_KEY, &key);
  check_js("raised again: a dropdown opened by a key", "take()", "ready2");
  lv_obj_send_event(dd, LV_EVENT_LEAVE, nullptr);
  check_js("raised again: and closed by leaving it", "take()", "cancel2");
  lv_obj_send_event(dd, LV_EVENT_KEY, &key);
  lv_indev_t *encoder = lv_indev_create();
  lv_indev_set_type(encoder, LV_INDEV_TYPE_ENCODER);
  lv_indev_set_read_cb(encoder, [](lv_indev_t *, lv_indev_data_t *) {
    lv_obj_send_event(on_screen(&lv_dropdown_class), LV_EVENT_FOCUSED, nullptr);
  });
  lv_indev_read(encoder);
  lv_indev_delete(encoder);
  check_js("raised again: or by an encoder that moves on to it", "take()", "ready2,cancel2");
  jsvm_stop();
  host_settle();
}

// LVGL closes a dropdown's list, and says so, whenever the dropdown loses the focus or a
// key or an encoder leaves it, whether or not the list is open. Each way it can do that to
// a closed one is followed by a touch elsewhere, which is one more, and then by a list that
// does open and close, which has to be heard.
void a_dropdown_raises_cancel_only_when_its_list_closes() {
  static const struct { const char *name; void (*act)(Finger &, lv_obj_t *); const char *heard; } kWays[] = {
      {"nothing", [](Finger &, lv_obj_t *) {}, ""},
      {"a row picked",
       [](Finger &f, lv_obj_t *dd) {
         f.tap_middle(dd, 50);
         f.tap(lv_dropdown_get_list(dd)->coords.x1 + 10, row_y(dd, 2), 50);
       },
       "ready cancel change "},
      {"a second tap", [](Finger &f, lv_obj_t *dd) { f.tap_middle(dd, 50); f.tap_middle(dd, 50); }, "ready cancel "},
      {"a scroll that began on it",
       [](Finger &, lv_obj_t *dd) {
         Finger::at = {dd->coords.x1 + 20, dd->coords.y1 + 20};
         Finger::down = true;
         host_tick(50);
         for (int i = 0; i < 6; i++) { Finger::at.y -= 10; host_tick(20); }
         check("cancel: the box scrolled", lv_obj_get_scroll_y(lv_obj_get_parent(dd)) > 0);
         Finger::down = false;
         host_tick(800);
       },
       ""},
      {"a press that a script ended",
       [](Finger &, lv_obj_t *dd) {
         Finger::at = {dd->coords.x1 + 20, dd->coords.y1 + 20};
         Finger::down = true;
         host_tick(50);
         jsvm_repl_line("d.set({ clickable: false }).set({ clickable: true })");
         Finger::down = false;
         host_tick(50);
       },
       ""},
      {"a script that disables it while it is open", [](Finger &f, lv_obj_t *dd) {
         f.tap_middle(dd, 50);
         jsvm_repl_line("d.set({ disabled: true })");
         check("cancel: a disabled dropdown has no list open", !lv_dropdown_is_open(dd));
         f.tap_middle(dd, 50);
         check("cancel: nor opens it", !lv_dropdown_is_open(dd));
         jsvm_repl_line("d.set({ disabled: false })");
       }, "ready "},
      {"a tap, and new options", [](Finger &f, lv_obj_t *dd) {
         f.tap_middle(dd, 50);
         f.tap_middle(dd, 50);
         jsvm_repl_line("d.set({ options: ['x', 'y'] }).set({ options: ['a', 'b', 'c', 'd'], value: 0 })");
       }, "ready cancel "},
      {"new options while it is open", [](Finger &f, lv_obj_t *dd) {
         f.tap_middle(dd, 50);
         jsvm_repl_line("d.set({ options: ['a', 'b', 'c', 'e'] })");
         f.tap(310, 160, 50);
       }, "ready cancel "},
      {"lv_dropdown_close()", [](Finger &, lv_obj_t *dd) { lv_dropdown_close(dd); }, ""},
      {"being left", [](Finger &, lv_obj_t *dd) { lv_obj_send_event(dd, LV_EVENT_LEAVE, nullptr); }, ""},
      {"the escape key", [](Finger &, lv_obj_t *dd) {
         uint32_t key = LV_KEY_ESC;
         lv_obj_send_event(dd, LV_EVENT_KEY, &key);
       }, ""},
      {"an encoder that moves on to it", [](Finger &, lv_obj_t *) {
         lv_indev_t *encoder = lv_indev_create();
         lv_indev_set_type(encoder, LV_INDEV_TYPE_ENCODER);
         lv_indev_set_read_cb(encoder, [](lv_indev_t *, lv_indev_data_t *) {
           lv_obj_send_event(find_dropdown(lv_screen_active()), LV_EVENT_FOCUSED, nullptr);
         });
         lv_indev_read(encoder);
         lv_indev_delete(encoder);
       }, ""},
  };
  for (const auto &way : kWays) {
    const std::string name = std::string("cancel: ") + way.name;
    check((name + ", script evaluates").c_str(), run_script(R"JS(
      const box = lv.obj(lv.screen(), { w: 300, h: 150, pad: 0, border: 0 });
      globalThis.d = lv.dropdown(box, { y: 10, w: 120, options: ["a", "b", "c", "d"], value: 1 });
      lv.obj(box, { y: 400 });   // so that the box scrolls
      globalThis.heard = "";
      for (const e of ["ready", "cancel", "change"]) d.on(e, () => { heard += e + " "; console.log("raised", e); });
      globalThis.take = () => { const was = heard; heard = ""; return was; };
    )JS"));
    Finger finger;
    lv_obj_t *dd = find_dropdown(lv_screen_active());
    draw_a_frame();
    way.act(finger, dd);
    check_js((name + ", raises").c_str(), "take()", way.heard);
    check((name + ", the list is closed").c_str(), !lv_dropdown_is_open(dd));
    finger.tap(310, 160, 50);
    finger.tap(310, 160, 50);
    check_js((name + ", then a touch elsewhere").c_str(), "take()", "");
    lv_obj_scroll_to_y(lv_obj_get_parent(dd), 0, LV_ANIM_OFF);
    draw_a_frame();
    finger.tap_middle(dd, 50);
    check_js((name + ", then it is opened").c_str(), "take()", "ready ");
    finger.tap(310, 160, 50);
    check_js((name + ", and closed").c_str(), "take()", "cancel ");

    // Its end is no "cancel" either, nor that of a list that is open.
    for (const bool open : {false, true}) {
      if (open) finger.tap_middle(dd, 50);
      check((name + ", open or not before the end").c_str(), lv_dropdown_is_open(dd) == open);
      const size_t mark = host_serial_mark();
      if (open) jsvm_stop();
      else jsvm_repl_line("d.delete(); globalThis.d = lv.dropdown(lv.screen(), {}); d.on('cancel', () => console.log('raised', 'cancel'))");
      if (!open) dd = find_dropdown(lv_screen_active());
      draw_a_frame();
      check((name + (open ? ", a new script raises none" : ", deleting it raises none")).c_str(),
            host_serial_since(mark).find("raised") == std::string::npos);
    }
    host_settle();
  }
}

// ---- who raises "change" -------------------------------------------------------

// A person does, and nothing a script calls. `heard` gets the value each one came with.
const char *const kHearChange =
    "globalThis.heard = []; w.on('change', (w, ...at) => heard.push(w.value() + (at.length === 2 ? '' : ' without a place')));";

const Gesture *gesture(const char *name) {
  for (auto &g : kGestures) if (strcmp(g.name, name) == 0) return &g;
  return nullptr;
}

// Every prop a kind reads, found by giving it a Proxy, is set to values of each sort,
// and every method is called. The screen is laid out and drawn after each, because LVGL
// leaves some of the work until then.
void nothing_a_script_does_raises_change() {  // nor "ready" nor "cancel"
  const Gesture none{"none", [](Finger &, lv_obj_t *) {}};
  for (auto &k : kHandled) {
    const std::string name = std::string("script: ") + k.tag;
    check((name + ", script evaluates").c_str(), gesture_case(k, none, false, std::string(kHearChange) + R"JS(
      globalThis.steps = [];
      const step = (name, f) => steps.push([name, f]);
      const keys = [];
      w.set(new Proxy({}, { get(_, k) { if (!keys.includes(k)) keys.push(k); } }));
      const values = { w: [90, 250, "50%"], h: [40, 100], pad: [3, 9], border: [1, 3],
                       options: [["x", "y", "z", "b"], ["b"], "x\ny"], range: [[50, 90], [0, 20], [0, 100]],
                       bg: ["#123456", "none", "theme"], textAlign: ["right", "theme"], opacity: [0.5, 0, "theme"],
                       longMode: ["dots", "scroll", "circular", "clip", "wrap"] };
      const any = [1, 0, 4, true, false, "a longer text", "", [1, 3]];
      for (const k of keys)
        for (const v of values[k] ?? any) step(`${k}: ${JSON.stringify(v)}`, () => w.set({ [k]: v }));
      for (const v of any) step(`value(${JSON.stringify(v)})`, () => w.value(v));
      step("options, value and infinite", () => w.set({ options: ["p", "q", "r"], value: 2, infinite: true }));
      step("value and maxLength", () => w.set({ value: "past the end", maxLength: 3 }));
      const calls = { add: ["row"], addTab: ["tab"], push: [5], target: [null], index: [0], bounds: [], open: [], isOpen: [], close: [], clean: [] };
      for (const e of ["ready", "cancel"]) w.on(e, () => heard.push(e));
      const reads = ["set", "on", "value", "delete"];   // above, or nothing to hear afterwards
      const methods = Object.getOwnPropertyNames(Object.getPrototypeOf(w)).filter(m => m !== "constructor");
      for (const m in calls) step(m, () => w[m](...calls[m]));
      globalThis.missed = methods.filter(m => !(m in calls) && !reads.includes(m)).join();
      globalThis.seen = new Set();
      globalThis.guilty = "";
      globalThis.run = i => {
        try { steps[i][1](); } catch (e) { if (!/only works on|would delete|not a function|convert/.test(e.message)) guilty += e.message; }
        seen.add(w.value());
      };
      globalThis.after = i => { if (heard.splice(0).length) guilty += `[${steps[i][0]}]`; };
    )JS"));
    check_js((name + ", every method is tried").c_str(), "missed", "");
    const size_t mark = host_serial_mark();
    jsvm_repl_line("console.log('steps=' + steps.length)");
    const std::string said = host_serial_since(mark);
    const int steps = atoi(said.c_str() + said.find("steps=") + 6);
    check((name + ", there are steps").c_str(), steps > 100);
    for (int i = 0; i < steps; i++) {
      jsvm_repl_line(("run(" + std::to_string(i) + ")").c_str());
      draw_a_frame();
      jsvm_repl_line(("after(" + std::to_string(i) + ")").c_str());
    }
    check_js((name + ", raised a change or threw").c_str(), "guilty", "");
    // A widget whose value never moved would have had nothing to raise.
    const bool has_value = strstr(" slider switch arc bar checkbox roller dropdown led textarea tabview ",
                                  (std::string(" ") + k.tag + " ").c_str());
    check_js((name + ", its value moved").c_str(), "seen.size > 1", has_value ? "true" : "false");
    jsvm_stop();
    host_settle();
  }
}

// With a maxLength LVGL adds the characters of a text one at a time, and raises the
// event after each. The mute ends with the call, so the next key is heard.
void setting_a_fields_text_is_silent_and_typing_is_not() {
  for (const char *props : {"", "maxLength: 9", "password: true", "oneLine: true", "password: true, maxLength: 9"}) {
    for (const char *call : {"ta.value('hello')", "ta.set({ value: 'hello', pad: 3, placeholder: 'x' })",
                             "ta.value('x').value('').set({ value: 'hello' })"}) {
      const std::string name = std::string("set text: ") + call + " on { " + props + " }";
      check((name + ", evaluates").c_str(), run_script((std::string(R"JS(
        globalThis.heard = [];
        const ta = globalThis.ta = lv.textarea(lv.screen(), { value: "made", )JS") + props + R"JS( });
        lv.keyboard(lv.screen(), {}).target(ta);
        ta.on("change", w => heard.push(w.value()));
      )JS" + call).c_str()));
      check_js((name + ", heard").c_str(), "ta.value() + ' ' + heard.length", "hello 0");
      press_key(on_screen(&lv_keyboard_class), "q");
      check_js((name + ", then a key").c_str(), "heard.join()", "helloq");
      jsvm_stop();
      host_settle();
    }
  }
}

// A field never holds more characters than its maxLength, whichever way the text and the
// limit got there, and a password no other text than a plain one.
void a_field_is_held_to_its_max_length() {
  static const struct { const char *name, *make, *run, *want; int cursor; } kCases[] = {
      {"made with both", "{ maxLength: 4, value: 'longer' }", "", "long", 4},
      {"made with both the other way", "{ value: 'longer', maxLength: 4 }", "", "long", 4},
      {".value()", "{ maxLength: 4 }", "ta.value('longer')", "long", 4},
      {".value() of something shorter", "{ maxLength: 4, value: 'long' }", "ta.value('ab')", "ab", 2},
      {".set()", "{ maxLength: 4 }", "ta.set({ value: 'longer' })", "long", 4},
      {"a higher limit with the text", "{ maxLength: 4, value: 'x' }", "ta.set({ value: 'longer', maxLength: 6 })", "longer", 6},
      {"a lower limit with the text", "{ maxLength: 9, value: 'x' }", "ta.set({ value: 'longer', maxLength: 4 })", "long", 4},
      {"a lower limit later", "{ value: 'longer' }", "ta.set({ maxLength: 4 })", "long", 4},
      {"a lower limit twice", "{ value: 'longer' }", "ta.set({ maxLength: 4 }).set({ maxLength: 2 })", "lo", 2},
      {"a limit that is no lower than the text", "{ value: 'longer' }", "ta.set({ maxLength: 6 })", "longer", 6},
      {"no limit", "{ value: 'longer', maxLength: 0 }", "", "longer", 6},
      {"a limit taken away", "{ value: 'long', maxLength: 4 }", "ta.set({ maxLength: 0 }).value('longer')", "longer", 6},
      {"a limit below zero", "{ value: 'longer', maxLength: -1 }", "", "longer", 6},
      {"characters of two and three bytes", "{ maxLength: 4 }", "ta.value('\u00b0\u2022\u00b0\u2022\u00b0')", "\u00b0\u2022\u00b0\u2022", 4},
      {"the same, cut later", "{ value: '\u00b0\u2022\u00b0\u2022\u00b0' }", "ta.set({ maxLength: 3 })", "\u00b0\u2022\u00b0", 3},
      {"a line break in one line", "{ maxLength: 4, oneLine: true }", "ta.value('a\\nbcdef')", "abcd", 4},
      {"a line break a later limit leaves alone", "{ value: 'a\\nb', oneLine: true }", "ta.set({ maxLength: 9 })", "a\\nb", 3},
      {"a line break in a text of just the limit", "{ value: 'a\\nb', oneLine: true }", "ta.set({ maxLength: 3 })", "a\\nb", 3},
      {"a line break in a text that is cut", "{ value: 'a\\nb', oneLine: true }", "ta.set({ maxLength: 2 })", "ab", 2},
      {"a line break in several", "{ maxLength: 4 }", "ta.value('a\\nbcdef')", "a\\nbc", 4},
      {"password turned on and off", "{ maxLength: 4, value: 'longer' }", "for (const password of [true, false, true, false]) ta.set({ password })", "long", 4},
      {"nothing", "{ maxLength: 4, value: 'long' }", "ta.value('')", "", 0},
      {"text it is given back", "{ maxLength: 4, value: 'longer' }", "ta.value(ta.value())", "long", 4},
  };
  for (auto &c : kCases) {
    for (const char *password : {"none", "from the start", "last", "with the call", "until the call"}) {
      const std::string name = std::string("max length: ") + c.name + ", password " + password;
      std::string run = c.run;
      if (strstr(password, "the call")) {
        const char *with = strcmp(password, "with the call") == 0 ? "password: true, " : "password: false, ";
        const size_t at = run.find(".set({ ");
        if (at == std::string::npos || strstr(c.run, "password")) continue;
        run.insert(at + 7, with);
      }
      check((name + ", evaluates").c_str(), run_script((std::string(R"JS(
        globalThis.heard = 0;
        const make = props => lv.textarea(lv.screen(), { ...props, w: 200, h: 60 )JS") +
          (strcmp(password, "from the start") == 0 || strcmp(password, "until the call") == 0 ? ", password: true" : "") + R"JS( });
        globalThis.ta = make()JS" + c.make + R"JS();
        ta.on("change", () => heard++);
        )JS" + run + (strcmp(password, "last") == 0 ? "; ta.set({ password: true })" : "")).c_str()));
      check_js(name.c_str(), (std::string("ta.value() === '") + c.want + "' || JSON.stringify(ta.value())").c_str(), "true");
      check_js((name + ", heard").c_str(), "heard", "0");
      lv_obj_t *ta = on_screen(&lv_textarea_class);
      check_eq((name + ", the cursor").c_str(), lv_textarea_get_cursor_pos(ta), static_cast<uint32_t>(c.cursor));
      // What is on the panel is as long as the text.
      check_eq((name + ", as shown").c_str(), lv_text_get_encoded_length(lv_label_get_text(lv_textarea_get_label(ta))),
               lv_text_get_encoded_length(lv_textarea_get_text(ta)));
      jsvm_stop();
      host_settle();
    }
  }

  // A cut leaves the cursor in the middle, and a limit that cuts nothing leaves it anywhere.
  for (const char *password : {"false", "true"}) {
    for (const auto &c : {std::pair<const char *, uint32_t>{"3", 2}, {"1", 1}, {"6", 2}, {"0", 2}}) {
      const std::string name = std::string("max length: ") + c.first + " with the cursor at 2, password " + password;
      run_script((std::string("globalThis.ta = lv.textarea(lv.screen(), { value: 'longer', password: ") + password + " })").c_str());
      lv_obj_t *ta = on_screen(&lv_textarea_class);
      lv_textarea_set_cursor_pos(ta, 2);
      jsvm_repl_line((std::string("ta.set({ maxLength: ") + c.first + " })").c_str());
      check_eq(name.c_str(), lv_textarea_get_cursor_pos(ta), c.second);
      jsvm_stop();
      host_settle();
    }
  }
}

// What a finger does is heard, with the value already set and where the finger is.
// A gesture raises one, except that a drag of a slider or an arc raises one for
// each value on the way.
void what_a_person_does_raises_change() {
  static const struct { const char *tag, *by, *expr, *want; } kCases[] = {
      {"slider", "tap", "heard.join()", "50"},
      {"slider", "tap twice", "heard.join()", "50"},
      {"slider", "drag right", "heard.length > 3 && new Set(heard).size === heard.length && heard.at(-1) === String(w.value())", "true"},
      {"switch", "tap", "heard.join()", "true"},
      {"switch", "tap twice", "heard.join()", "true,false"},
      {"checkbox", "tap", "heard.join()", "true"},
      {"checkbox", "tap twice", "heard.join()", "true,false"},
      {"arc", "drag right", "heard.length > 3 && heard.at(-1) === String(w.value())", "true"},
      {"roller", "fling up", "heard.join()", "3"},
      {"roller", "tap", "heard.join()", "1"},
      {"dropdown", "tap", "heard.join()", ""},
      {"dropdown", "tap, then elsewhere", "heard.join()", ""},
      {"dropdown", "open, pick another row", "heard.join()", "0"},
      {"dropdown", "open, pick the same row", "heard.join()", "1"},
      {"textarea", "tap", "heard.join()", ""},
      {"textarea", "typed q", "heard.join()", "abq"},
      {"textarea", "typed tick", "heard.join()", ""},
      {"keyboard", "key q", "heard.join()", "undefined"},
      {"keyboard", "key tick", "heard.join()", "undefined"},
      {"chart", "tap", "heard.join()", "undefined"},
      {"tabview", "tap the second tab", "heard.join()", "1"},
      {"tabview", "swipe to the next tab", "heard.join()", "1"},
  };
  for (auto &c : kCases) {
    const std::string name = std::string("person: ") + c.tag + " by " + c.by;
    const Handled *kind = nullptr;
    for (auto &k : kHandled) if (strcmp(k.tag, c.tag) == 0) kind = &k;
    check((name + ", script evaluates").c_str(), gesture_case(*kind, *gesture(c.by), false, kHearChange));
    check_js(name.c_str(), c.expr, c.want);
    end_gesture_case(name);
  }
}

// One change for each key that alters the text, none for one that does not, and none
// more for a handler that writes the text back.
void typing_raises_one_change_a_key() {
  static const char *const kBack = LV_SYMBOL_BACKSPACE, *const kEnter = LV_SYMBOL_NEW_LINE;
  static const struct { const char *name, *props, *rewrite; std::initializer_list<const char *> keys; const char *want; } kCases[] = {
      {"letters", "", "", {"q", "w"}, "abq,abqw"},
      {"backspace, also once it is empty", "", "", {kBack, kBack, kBack}, "a,"},
      {"enter", "", "", {kEnter, "q"}, "ab\\n,ab\\nq"},
      {"enter in one line", "oneLine: true", "", {kEnter, "q"}, "abq"},
      {"a password", "password: true", "", {"q", kBack}, "abq,ab"},
      {"a password and keys past maxLength", "maxLength: 3, password: true, oneLine: true", "", {"q", "w", kEnter, kBack, "e"}, "abq,ab,abe"},
      {"keys past maxLength", "maxLength: 3", "", {"q", "w", kEnter, kBack, "e"}, "abq,ab,abe"},
      {"the arrows and the shift key", "", "", {LV_SYMBOL_LEFT, "ABC", LV_SYMBOL_RIGHT, "Q"}, "abQ"},
      {"a handler that writes the text back", "", "w.value(w.value().toUpperCase())", {"q", "w"}, "abq,ABQw"},
      {"the same under maxLength", "maxLength: 4", "w.value(w.value().toUpperCase())", {"q", "w", "e"}, "abq,ABQw"},
  };
  for (auto &c : kCases) {
    const std::string name = std::string("typing: ") + c.name;
    check((name + ", script evaluates").c_str(), run_script((std::string(R"JS(
      globalThis.heard = [];
      globalThis.places = [];
      globalThis.ta = lv.textarea(lv.screen(), { w: 200, h: 40, value: "ab", )JS") + c.props + R"JS( });
      ta.on("change", (w, x, y) => { heard.push(w.value()); places.push(x + "/" + y); )JS" + c.rewrite + R"JS( });
      lv.keyboard(lv.screen(), { w: "100%", h: 130, align: "bottom-mid" }).target(ta);
    )JS").c_str()));
    Finger finger;
    for (const char *key : c.keys) {
      check((name + ", there is such a key").c_str(), finger.tap_key(on_screen(&lv_keyboard_class), key, 50));
      const std::string at = std::to_string(Finger::at.x) + "/" + std::to_string(Finger::at.y);
      check_js((name + ", with the place of the key").c_str(), ("places.splice(0).every(p => p === '" + at + "')").c_str(), "true");
    }
    check_js(name.c_str(), "JSON.stringify(heard.join()).slice(1, -1)", c.want);
    jsvm_stop();
    host_settle();
  }
}

// ---- an arc whose knob comes and goes ---------------------------------------

// An arc over a button that hears what goes past it, and a slider beside them.
const char *const kArcScript = R"JS(
  const s = lv.screen();
  globalThis.heard = [];
  globalThis.take = () => heard.splice(0).filter((e, i, all) => e !== all[i - 1]).join();
  globalThis.under = lv.button(s, { w: 160, h: 160, x: 0, y: 0 });
  globalThis.a = lv.arc(under, { w: 120, h: 120, align: "center" });
  globalThis.other = lv.slider(s, { w: 100, h: 20, x: 190, y: 80 });
  globalThis.act = null;
  for (const e of ["press", "pressing", "change", "click", "longpress"]) {
    a.on(e, () => { heard.push(e); if (act && act[0] === e) { const f = act[1]; act = null; f(); } });
    under.on(e, () => heard.push("under " + e));
  }
)JS";

lv_obj_t *arc_on_button() { return lv_obj_get_child(on_screen(&lv_button_class), 0); }

// Puts a finger on the ring, at the top, or moves it `step` pixels along from there.
void finger_on_ring(lv_obj_t *arc, int32_t step) {
  Finger::at = {(arc->coords.x1 + arc->coords.x2) / 2 + step, arc->coords.y1 + 6};
  Finger::down = true;
  host_tick(60);
}

void lift() {
  Finger::down = false;
  host_tick(60);
}

void only_an_arc_with_a_knob_can_be_dragged() {
  check("arc: script evaluates", run_script(kArcScript));
  lv_obj_t *arc = arc_on_button();
  Finger finger;
  lv_obj_update_layout(arc);
  const struct { const char *props; bool dragged; } steps[] = {
      {"{}", true},
      {"{ knob: false }", false},
      {"{ clickable: true }", false},
      {"{ knob: true }", true},
      {"{ knob: true }", true},
      {"{ clickable: false }", false},
      {"{ knob: false }", false},
      {"{ knob: true }", false},
      {"{ clickable: true }", true},
  };
  for (auto &step : steps) {
    const std::string name = std::string("arc: dragged after ") + step.props;
    jsvm_repl_line((std::string("a.set(") + step.props + ").value(0); take()").c_str());
    finger_on_ring(arc, 0);
    finger_on_ring(arc, 15);
    lift();
    check_eq((name + ", moved").c_str(), lv_arc_get_value(arc) != 0, step.dragged);
    check_js((name + ", heard").c_str(), "[...new Set(heard.splice(0))].sort().join()",
             step.dragged ? "change,click,press,pressing" : "under click,under press,under pressing");
  }
  jsvm_stop();
  host_settle();
}

// The finger is let go of there and then: the arc hears nothing more from it, and
// neither does whatever is under the arc, until it is lifted.
void a_drag_ends_when_the_knob_goes() {
  const char *const kGone[] = {"a.set({ knob: false })", "a.set({ clickable: false })",
                               "a.set({ knob: false }).set({ knob: true })",
                               "a.set({ knob: false }); a.delete()"};
  for (const char *gone : kGone) {
    for (const char *from : {"press", "pressing", "change", "longpress", "outside"}) {
      const std::string name = std::string("arc: ") + gone + " from " + from;
      check((name + ", script evaluates").c_str(), run_script(kArcScript));
      lv_obj_t *arc = arc_on_button();
      Finger finger;
      lv_obj_update_layout(arc);
      const bool outside = strcmp(from, "outside") == 0;
      const bool deleted = strstr(gone, "delete");
      if (!outside)
        jsvm_repl_line((std::string("act = ['") + from + "', () => { " + gone + "; heard.length = 0; }]").c_str());
      finger_on_ring(arc, 0);
      if (strcmp(from, "longpress") == 0) host_tick(500);
      if (outside) {
        finger_on_ring(arc, 5);
        jsvm_repl_line((std::string(gone) + "; heard.length = 0").c_str());
      }
      check_js((name + ", it ran").c_str(), "act === null", "true");
      if (deleted) {
        Finger::at.x += 20;
        host_tick(600);
        lift();
        check_js((name + ", nothing more is heard").c_str(), "heard.splice(0).join()", "");
        finger.tap(8, 8, 50);
        check_js((name + ", and the next tap is").c_str(), "take()", "under press,under pressing,under click");
      } else {
        const int32_t value = lv_arc_get_value(arc);
        finger_on_ring(arc, 20);
        host_tick(600);
        finger_on_ring(arc, -20);
        lift();
        check_js((name + ", nothing more is heard").c_str(), "heard.splice(0).join()", "");
        check_eq((name + ", the value stays").c_str(), lv_arc_get_value(arc), value);
        check((name + ", it is not left pressed").c_str(), !lv_obj_has_state(arc, LV_STATE_PRESSED));
        check((name + ", nor dragging").c_str(), !reinterpret_cast<lv_arc_t *>(arc)->dragging);
        jsvm_repl_line("a.set({ knob: true, clickable: true }).value(0)");
        finger_on_ring(arc, 0);
        finger_on_ring(arc, 15);
        lift();
        check((name + ", and it can be dragged again").c_str(), lv_arc_get_value(arc) != 0);
      }
      jsvm_stop();
      host_settle();
    }
  }

  check("arc: script evaluates for a finger elsewhere", run_script(kArcScript));
  lv_obj_t *slider = on_screen(&lv_slider_class);
  Finger finger;
  lv_obj_update_layout(slider);
  Finger::at = {slider->coords.x1 + 20, (slider->coords.y1 + slider->coords.y2) / 2};
  Finger::down = true;
  host_tick(50);
  const int32_t before = lv_slider_get_value(slider);
  jsvm_repl_line("a.set({ knob: false })");
  Finger::at.x += 40;
  host_tick(50);
  check("arc: a finger on another widget keeps hold of it", lv_slider_get_value(slider) > before);
  lift();
  jsvm_stop();
  host_settle();
}

// ---- a press on a widget that stops taking them --------------------------------------

// Where a finger goes down, and how far it moves at each of six steps. A tabview is
// touched on the parts LVGL made for it, and so is a dropdown that is open.
struct Hold { const char *tag, *on; int32_t dx, dy; };
const Hold kHolds[] = {
    {"", "itself", 0, 0}, {"", "itself", 12, 0}, {"", "itself", 0, -8},
    {"tabview", "a tab button", 0, 0}, {"tabview", "its content", -30, 0}, {"tabview", "its content", 30, 0},
    {"dropdown", "its list", 0, 0}, {"dropdown", "its list", 0, -8},
};

// Which events w hears from one touch. `act` is [event, fn], which runs once, from the
// first event of that name, and what was heard before it is forgotten.
const char *const kHearAll = R"JS(
  globalThis.heard = [];
  globalThis.first = w.value();
  globalThis.act = null;
  globalThis.owed = 0;   // presses heard, less releases
  globalThis.take = but => [...new Set(heard.splice(0))].filter(e => e !== but).sort().join();
  globalThis.run = () => { const [, fn] = act; act = null; heard.length = 0; globalThis.kept = w.value(); fn(); };
  w.on("press", () => { owed++; }).on("release", () => { owed--; });
  for (const e of ["press", "pressing", "longpress", "release", "click", "change", "ready", "cancel"])
    w.on(e, () => { heard.push(e); if (act && act[0] === e) run(); });
)JS";

// One touch, from putting the finger down to well after lifting it. `from` is the event
// that act waits for, or "script" and "timer" for a call from outside in the middle.
void hold(const Hold &h, lv_obj_t *w, const char *from) {
  lv_obj_t *on = w;
  if (strcmp(h.on, "a tab button") == 0) on = lv_tabview_get_tab_button(w, lv_tabview_get_tab_active(w) ? 0 : 1);
  if (strcmp(h.on, "its content") == 0) on = lv_tabview_get_content(w);
  if (strcmp(h.on, "its list") == 0) on = lv_dropdown_get_list(w);
  lv_obj_update_layout(on);
  const lv_area_t a = on->coords;
  Finger::at = {(a.x1 + a.x2) / 2 - 3 * h.dx, (a.y1 + a.y2) / 2 - 3 * h.dy};
  if (on != w && lv_obj_check_type(w, &lv_dropdown_class)) Finger::at.y = row_y(w, another_row(w));
  Finger::down = true;
  host_tick(h.dx || h.dy ? 40 : 500);
  for (int i = 0; i < 6; i++) {
    if (i == 3 && strcmp(from, "script") == 0) jsvm_repl_line("run()");
    if (i == 3 && strcmp(from, "timer") == 0) {
      jsvm_repl_line("const t = lv.timer(10, () => { t.stop(); run(); })");
      host_tick(20);
    }
    Finger::at.x += h.dx;
    Finger::at.y += h.dy;
    host_tick(40);
  }
  lift();
  host_tick(700);
}

// The kinds that read_props() reads `disabled` for, CAN_BE_DISABLED in tools/lv-mock.mjs.
bool can_be_disabled(const Handled &k) {
  for (const char *tag : {"button", "list row", "slider", "switch", "arc", "checkbox", "roller", "dropdown", "textarea"})
    if (strcmp(k.tag, tag) == 0) return true;
  return false;
}

// No gesture gets anything out of one, or changes it, and once it is enabled again each does
// what it did before.
void a_disabled_widget_hears_nothing() {
  for (auto &k : kHandled) {
    if (!can_be_disabled(k)) continue;
    for (auto &g : kGestures) {
      if (strncmp(g.name, "typed", 5) == 0) continue;  // which touch a keyboard
      const std::string name = std::string("disabled: ") + k.tag + " by " + g.name;
      std::string plain;
      for (const bool disabled : {false, true}) {
        lv_obj_t *w = make_handled(k, false, kHearAll);
        draw_a_frame();
        Finger finger;
        if (disabled) {
          jsvm_repl_line("w.set({ disabled: true })");
          g.make(finger, w);
          draw_a_frame();
          check_js((name + ", hears nothing").c_str(), "take()", "");
          check_js((name + ", keeps its value").c_str(), "w.value() === first", "true");
          jsvm_repl_line("w.set({ disabled: false }); box.bounds()");
          lv_obj_scroll_to_y(lv_obj_get_child(lv_obj_get_child(lv_screen_active(), 0), 0), 0, LV_ANIM_OFF);
          draw_a_frame();
        }
        g.make(finger, w);
        const size_t mark = host_serial_mark();
        jsvm_repl_line("console.log('heard=' + take() + ';' + w.value())");
        std::string heard = host_serial_since(mark);
        heard = heard.substr(heard.find("heard="));
        if (disabled) check((name + ", and then as ever").c_str(), heard == plain);
        plain = heard;
        jsvm_stop();
        host_settle();
      }
    }
  }
}

// A disabled field takes no key, while the keyboard goes on with those that are its own.
void a_disabled_field_is_not_typed_into() {
  check("disabled field: script evaluates", run_script(R"JS(
    globalThis.a = lv.textarea(lv.screen(), { value: "x", disabled: true });
    globalThis.kb = lv.keyboard(lv.screen(), {}).target(a);
    globalThis.heard = [];
    for (const e of ["change", "ready", "cancel"]) { a.on(e, () => heard.push("a " + e)); kb.on(e, () => heard.push("kb " + e)); }
    globalThis.take = () => a.value() + ":" + heard.splice(0).join();
  )JS"));
  lv_obj_t *kb = on_screen(&lv_keyboard_class);
  for (const char *key : {"q", " ", ".", LV_SYMBOL_BACKSPACE, LV_SYMBOL_NEW_LINE, LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT}) {
    check((std::string("disabled field: there is a key ") + key).c_str(), press_key(kb, key));
    check_js((std::string("disabled field: not typed into by ") + key).c_str(), "take()", "x:kb change");
  }
  check("disabled field: the letters go to capitals", press_key(kb, "ABC") && press_key(kb, "Q"));
  check("disabled field: and to digits", press_key(kb, "1#") && press_key(kb, "7"));
  check("disabled field: and back", press_key(kb, "abc") && press_key(kb, "q"));
  jsvm_repl_line("take()");
  press_key(kb, LV_SYMBOL_OK);
  check_js("disabled field: the tick is heard", "take()", "x:kb ready,a ready,kb change");
  press_key(kb, LV_SYMBOL_KEYBOARD);
  check_js("disabled field: and the key to leave", "take()", "x:kb cancel,a cancel,kb change");
  jsvm_repl_line("a.set({ disabled: false })");
  press_key(kb, "q");
  check_js("disabled field: once it is enabled it is typed into", "a.value()", "xq");
  jsvm_stop();
  host_settle();
}

// It takes the touch and does nothing with it, while what is inside goes on as ever.
void a_disabled_widget_stands_in_the_way() {
  check("disabled: script evaluates", run_script(R"JS(
    globalThis.heard = [];
    const hear = (w, name) => w.on("click", () => heard.push(name));
    const back = hear(lv.button(lv.screen(), { w: 300, h: 160 }), "back");
    const front = hear(lv.button(back, { w: 200, h: 100, disabled: true }), "front");
    hear(lv.switch(front, { w: 60, h: 30 }), "inside");
  )JS"));
  Finger finger;
  draw_a_frame();
  lv_obj_t *front = lv_obj_get_child(on_screen(&lv_button_class), 0), *inside = lv_obj_get_child(front, 0);
  lv_obj_update_layout(front);
  finger.tap(front->coords.x2 - 5, front->coords.y2 - 5, 50);
  check_js("disabled: what is behind does not get the touch", "heard.join()", "");
  finger.tap_middle(inside, 50);
  check_js("disabled: what is inside does", "heard.join()", "inside");
  jsvm_stop();
  host_settle();
}

// What a box groups is touched as if the box were not there, until it is told to be clickable.
void a_touch_goes_through_a_box() {
  for (const bool clickable : {false, true}) {
    check("box: script evaluates", run_script((std::string(R"JS(
      globalThis.heard = [];
      const b = lv.button(lv.screen(), { w: 200, h: 100 }).on("click", () => heard.push("button"));
      lv.box(b, { w: 150, h: 60)JS") + (clickable ? ", clickable: true" : "") + R"JS( }).on("click", () => heard.push("box"));
    )JS").c_str()));
    Finger finger;
    draw_a_frame();
    finger.tap_middle(lv_obj_get_child(on_screen(&lv_button_class), 0), 50);
    check_js("box: a tap on it", "heard.join()", clickable ? "box" : "button");
    jsvm_stop();
    host_settle();
  }
}

// LVGL looks for what to scroll from the widget under the finger upwards, and a box that
// is not clickable is never that widget. So a drag on its labels goes to what is behind.
void a_box_that_scrolls_is_dragged_when_it_is_clickable() {
  static const struct { const char *props; int child; bool scrolls; const char *heard; } kDrags[] = {
      // The children are a label and a button. -1 is below both, on the box itself.
      {"scroll: true", 0, false, "behind"},  {"scroll: true, clickable: true", 0, true, "box"},
      {"scroll: true", -1, false, "behind"}, {"scroll: true, clickable: true", -1, true, "box"},
      {"scroll: true", 1, true, "button"},   {"scroll: true, clickable: true", 1, true, "button"},
      {"clickable: true", 0, false, "box"},  {"", 1, false, "button"},
  };
  for (auto &d : kDrags) {
    const std::string name = std::string("box: { ") + d.props + " } dragged on " +
                             (d.child < 0 ? "itself" : d.child ? "a button" : "a label");
    check((name + ", script evaluates").c_str(), run_script((std::string(R"JS(
      globalThis.heard = [];
      const behind = lv.obj(lv.screen(), { w: 300, h: 160, pad: 0, scroll: false }).on("press", () => heard.push("behind"));
      const b = lv.box(behind, { w: 200, h: 100, )JS") + d.props + R"JS( }).on("press", () => heard.push("box"));
      lv.label(b, { text: "one", w: 100, h: 30 });
      lv.button(b, { y: 30, w: 100, h: 30 }).on("press", () => heard.push("button"));
      lv.label(b, { text: "last", y: 200 });
    )JS").c_str()));
    Finger finger;
    draw_a_frame();
    lv_obj_t *box = nth_child({0, 0});
    lv_obj_t *on = d.child < 0 ? nullptr : lv_obj_get_child(box, d.child);
    Finger::at = {box->coords.x1 + 50, on ? on->coords.y1 + 15 : box->coords.y1 + 80};
    Finger::down = true;
    host_tick(40);
    for (int i = 0; i < 6; i++) { Finger::at.y -= 8; host_tick(20); }
    lift();
    host_tick(600);
    check_eq((name + ", scrolls").c_str(), lv_obj_get_scroll_y(box) > 0, d.scrolls);
    check_js((name + ", who has the press").c_str(), "heard.join()", d.heard);
    jsvm_stop();
    host_settle();
  }

  // The example under "A box and a card" in docs/binding-api.md.
  check("box: a column of labels, script evaluates", run_script(R"JS(
    const lines = lv.box(lv.screen(), { w: "100%", h: 100, flex: "column", gap: 4, scroll: true, clickable: true });
    for (let i = 1; i <= 20; i++) lv.label(lines, { text: "Line " + i });
  )JS"));
  Finger finger;
  draw_a_frame();
  drag_across(lv_obj_get_child(nth_child({0}), 2), 0, -8);
  check("box: a column of labels scrolls by a drag on one", lv_obj_get_scroll_y(nth_child({0})) > 0);
  jsvm_stop();
  host_settle();
}

// How far obj is ever scrolled from where it was, either way, while a finger drags on it and
// after. A field goes back to its cursor when it is let go of.
int32_t scrolled_by(lv_obj_t *obj, int32_t dy, int32_t dx = 0) {
  lv_obj_update_layout(obj);
  const lv_point_t from = {lv_obj_get_scroll_x(obj), lv_obj_get_scroll_y(obj)};
  int32_t most = 0;
  const auto wait = [&](int ms) {
    for (; ms > 0; ms -= 10) {
      host_tick(10);
      most = LV_MAX(most, LV_ABS(lv_obj_get_scroll_x(obj) - from.x));
      most = LV_MAX(most, LV_ABS(lv_obj_get_scroll_y(obj) - from.y));
    }
  };
  Finger::at = {(obj->coords.x1 + obj->coords.x2) / 2 - 3 * dx, (obj->coords.y1 + obj->coords.y2) / 2 - 3 * dy};
  Finger::down = true;
  wait(40);
  for (int i = 0; i < 6; i++) { Finger::at.x += dx; Finger::at.y += dy; wait(20); }
  Finger::down = false;
  wait(600);
  return most;
}

// LVGL scrolls a disabled widget like any other, so the layer keeps a finger from it. What the
// script says with `scroll` counts again once it is enabled, whichever was given first. The
// field and the roller have a text that does not fit, the others a label that is out of sight.
void a_disabled_widget_is_not_scrolled() {
  static const struct { const char *tag, *make; } kinds[] = {
      {"textarea", "lv.textarea(page, { w: 200, h: 80, value: '1\\n2\\n3\\n4\\n5\\n6\\n7\\n8\\n9\\n10', PROPS })"},
      {"button", "far(lv.button(page, { w: 200, h: 80, PROPS }))"},
      {"list row", "far(lv.list(page, { w: 220, h: 120, scroll: false }).add('row').set({ h: 80, flex: 'none', PROPS }))"},
      {"switch", "far(lv.switch(page, { w: 200, h: 80, PROPS }))"},
      {"checkbox", "far(lv.checkbox(page, { w: 200, h: 80, PROPS }))"},
      {"dropdown", "far(lv.dropdown(page, { w: 200, h: 80, PROPS }))"},
      {"slider", "far(lv.slider(page, { w: 200, h: 80, PROPS }))"},
      {"arc", "far(lv.arc(page, { w: 120, h: 80, PROPS }))"},
      {"roller", "lv.roller(page, { w: 200, h: 80, options: ['a', 'b', 'c', 'd', 'e', 'f'], PROPS })"},
  };
  static const struct { const char *props, *then; bool scrolls; } kOrders[] = {
      {"scroll: true", "", true}, {"scroll: false", "", false},
      {"scroll: true, disabled: true", "", false}, {"disabled: true, scroll: true", "", false},
      {"scroll: true", ".set({ disabled: true })", false}, {"disabled: true", ".set({ scroll: true })", false},
      {"", ".set({ scroll: true, disabled: true })", false},
      {"scroll: true, disabled: true", ".set({ disabled: false })", true},
      {"scroll: false, disabled: true", ".set({ disabled: false })", false},
      {"disabled: true", ".set({ scroll: true }).set({ disabled: false })", true},
      {"disabled: true", ".set({ scroll: false }).set({ disabled: false })", false},
      {"scroll: false, disabled: true", ".set({ scroll: true, disabled: false })", true},
      {"scroll: true, disabled: true", ".set({ disabled: true }).set({ disabled: false })", true},
      {"scroll: true", ".set({ disabled: false })", true},
  };
  for (auto &h : kHandled) {
    bool tried = !can_be_disabled(h);
    for (auto &k : kinds) tried = tried || strcmp(k.tag, h.tag) == 0;
    check((std::string("disabled, scrolled: there is a row for ") + h.tag).c_str(), tried);
  }
  for (auto &k : kinds)
    for (auto &o : kOrders) {
      const std::string name = std::string("disabled, scrolled: ") + k.tag + " { " + o.props + " }" + o.then;
      std::string make = k.make;
      make.replace(make.find("PROPS"), 5, o.props);
      check((name + ", script evaluates").c_str(), run_script((std::string(R"JS(
        globalThis.heard = [];
        const far = w => { lv.label(w, { y: 300, text: "far" }); return w; };
        const page = lv.obj(lv.screen(), { w: 300, h: 160, pad: 0, scroll: false });
        globalThis.w = )JS") + make + o.then + R"JS(;
        for (const e of ["press", "pressing", "longpress", "release", "click", "change"]) w.on(e, () => heard.push(e));
      )JS").c_str()));
      Finger finger;
      draw_a_frame();
      lv_obj_t *w = nth_child({0, 0});
      if (strcmp(k.tag, "list row") == 0) w = lv_obj_get_child(w, 0);
      // A field scrolls to its cursor by itself, here to the end, and by part of a line to
      // where a finger puts that.
      host_tick(800);
      const int32_t by = scrolled_by(w, lv_obj_get_scroll_y(w) ? 8 : -8);
      check_eq((name + ", a drag scrolls it").c_str(), by > 20, o.scrolls);
      if (lv_obj_has_state(w, LV_STATE_DISABLED)) {
        check_eq((name + ", or moves it at all").c_str(), by, 0);
        check_js((name + ", and is not heard").c_str(), "heard.join()", "");
      }
      jsvm_stop();
      host_settle();
    }

  // Nor sideways, which is the way that a field of one line scrolls.
  for (const char *props : {"", "disabled: true"}) {
    const std::string name = std::string("disabled, scrolled sideways: { ") + props + " }";
    check((name + ", script evaluates").c_str(), run_script((std::string(R"JS(
      lv.textarea(lv.screen(), { w: 120, oneLine: true, value: "a text that is far too long for a field of this width", )JS") + props + " });").c_str()));
    Finger finger;
    draw_a_frame();
    lv_obj_t *field = on_screen(&lv_textarea_class);
    host_tick(800);
    check((name + ", the field is at its end").c_str(), lv_obj_get_scroll_x(field) > 0);
    const int32_t by = scrolled_by(field, 0, 8);
    if (*props) check_eq((name + ", a drag does not move it").c_str(), by, 0);
    else check((name + ", a drag scrolls it").c_str(), by > 20);
    jsvm_stop();
    host_settle();
  }

  // LVGL keeps the directions in memory that a widget has only once it needs it, which being
  // enabled is no reason for.
  check("disabled, scrolled: two switches, script evaluates", run_script(R"JS(
    lv.switch(lv.screen(), {});
    lv.switch(lv.screen(), {}).set({ disabled: false });
    lv.switch(lv.screen(), { disabled: true }).set({ disabled: false });
  )JS"));
  check("disabled, scrolled: a switch has no memory of its own to begin with", nth_child({0})->spec_attr == nullptr);
  check("disabled, scrolled: and takes none to be enabled", nth_child({1})->spec_attr == nullptr);
  check("disabled, scrolled: one that was disabled has all its directions again", lv_obj_get_scroll_dir(nth_child({2})) == LV_DIR_ALL);
  jsvm_stop();
  host_settle();

  // What it is in still scrolls.
  check("disabled, scrolled: the page, script evaluates", run_script(R"JS(
    const page = lv.obj(lv.screen(), { w: 300, h: 160, pad: 0 });
    lv.textarea(page, { w: 200, h: 80, disabled: true, value: "1\n2\n3\n4\n5\n6\n7\n8\n9\n10" });
    lv.label(page, { y: 400, text: "far" });
  )JS"));
  Finger finger;
  draw_a_frame();
  lv_obj_t *page = nth_child({0}), *field = nth_child({0, 0});
  host_tick(800);
  check("disabled, scrolled: a field is at its end", lv_obj_get_scroll_y(field) > 0);
  lv_obj_scroll_to_y(page, 60, LV_ANIM_OFF);
  check_eq("disabled, scrolled: a drag on a field does not scroll its text", scrolled_by(field, 8), 0);
  check("disabled, scrolled: it scrolls the page that the field is on", lv_obj_get_scroll_y(page) < 60);
  jsvm_stop();
  host_settle();
}

// Taken off every kind of widget in the middle of a touch, from every handler of its own
// that the touch runs and from outside.
void a_press_ends_when_the_widget_stops_taking_them() {
  const char *const kOff[] = {"w.set({ clickable: false })", "w.set({ hidden: true })", "box.set({ hidden: true })",
                              "w.set({ clickable: false }).set({ clickable: true })",
                              "w.set({ hidden: true }).set({ hidden: false })", "w.set({ disabled: true })",
                              "w.set({ disabled: true }).set({ disabled: false })"};
  for (auto &k : kHandled) {
    for (auto &h : kHolds) {
      if (*h.tag && strcmp(h.tag, k.tag) != 0) continue;
      auto start = [&](Finger &finger) {
        lv_obj_t *w = make_handled(k, false, kHearAll);
        draw_a_frame();
        if (strcmp(h.on, "its list") == 0) finger.tap_middle(w, 50);
        jsvm_repl_line("take()");
        return w;
      };
      // What a widget nothing was done to hears.
      std::string plain;
      {
        Finger finger;
        lv_obj_t *w = start(finger);
        hold(h, w, "");
        const size_t mark = host_serial_mark();
        jsvm_repl_line("console.log('heard=' + take())");
        plain = host_serial_since(mark);
        plain = plain.substr(plain.find("heard=") + 6);
        plain = plain.substr(0, plain.find('\n'));
        jsvm_stop();
        host_settle();
      }
      for (const char *from : {"press", "pressing", "longpress", "release", "change", "ready", "cancel", "script", "timer"}) {
        const bool outside = strcmp(from, "script") == 0 || strcmp(from, "timer") == 0;
        if (!outside && ("," + plain + ",").find(std::string(",") + from + ",") == std::string::npos) continue;
        for (const char *off : kOff) {
          if (strstr(off, "disabled") && !can_be_disabled(k)) continue;
          const std::string name = std::string("press ends: ") + k.tag + " touched on " + h.on + " by " +
                                   std::to_string(h.dx) + "," + std::to_string(h.dy) + ", " + off + " from " + from;
          Finger finger;
          lv_obj_t *w = start(finger);
          const lv_obj_flag_t flags = w->flags;
          jsvm_repl_line((std::string("act = ['") + from + "', () => { " + off + "; }]").c_str());
          hold(h, w, from);
          // A row that is picked closes the list, which raises "cancel", and then "change":
          // the finger has lifted by then, and the value it chose is in.
          const bool picked = strcmp(h.on, "its list") == 0 && strcmp(from, "cancel") == 0;
          check_js((name + ", nothing more is heard").c_str(), "act + '/' + take('release')", picked ? "null/change" : "null/");
          check_js((name + ", the press it heard has its release").c_str(), "owed", "0");
          check_js((name + ", the value stays").c_str(), "w.value() === kept", "true");
          check((name + ", it is not left pressed").c_str(),
                !lv_obj_has_state(w, static_cast<lv_state_t>(LV_STATE_PRESSED | LV_STATE_SCROLLED)));
          jsvm_repl_line("w.set({ clickable: true, hidden: false, disabled: false }); box.set({ hidden: false }); "
                         "if (first !== undefined) w.value(first)");
          check((name + ", it is as it was made").c_str(), w->flags == flags);
          if (lv_obj_check_type(w, &lv_tabview_class)) lv_tabview_set_active(w, 0, LV_ANIM_OFF);
          if (lv_obj_check_type(w, &lv_dropdown_class) && lv_dropdown_is_open(w)) finger.tap_middle(w, 50);
          if (lv_obj_check_type(w, &lv_roller_class)) {
            const int32_t y = lv_obj_get_y(lv_obj_get_child(w, 0));
            lv_roller_set_selected(w, lv_roller_get_selected(w), LV_ANIM_OFF);
            check_eq((name + ", and stands on a row").c_str(), y, lv_obj_get_y(lv_obj_get_child(w, 0)));
          }
          draw_a_frame();
          if (strcmp(h.on, "its list") == 0) finger.tap_middle(w, 50);
          jsvm_repl_line("take()");
          hold(h, w, "");
          check_js((name + ", and a new touch is heard as ever").c_str(), "take()", plain.c_str());
          jsvm_stop();
          host_settle();
        }
      }
    }
  }
}

// A finger that scrolls a box by a button in it, or swipes a tabview. What can be disabled is
// a button that stands in for the box.
void a_scroll_ends_with_its_press() {
  const char *const kBox = R"JS(
    globalThis.heard = [];
    globalThis.outer = lv.obj(lv.screen(), { w: 200, h: 120, pad: 0 });
    globalThis.box = lv.obj(outer, { w: 180, h: 100, pad: 0, border: 0 });
    globalThis.b = lv.button(box, { w: 160, h: 250 });
    for (const e of ["press", "pressing", "longpress", "release", "click"]) b.on(e, () => heard.push(e));
  )JS";
  const struct { const char *js; bool ends; } cases[] = {
      {"box.set({ scroll: false })", true}, {"box.set({ scroll: false }).set({ scroll: true })", true},
      {"box.set({ hidden: true }).set({ hidden: false })", true}, {"b.set({ clickable: false })", true},
      {"outer.set({ hidden: true }).set({ hidden: false })", true},
      {"box.set({ clickable: false })", false}, {"b.set({ scroll: false })", false},
      {"outer.set({ scroll: false, clickable: false })", false}, {"box.set({ scroll: true })", false},
      {"box.set({ disabled: true })", true}, {"box.set({ disabled: true }).set({ disabled: false })", true},
      {"box.set({ disabled: false })", false},
  };
  for (auto &c : cases)
    for (const char *where : {"", ", past the top", ", past the end"}) {  // the last two spring back
      const int32_t dy = strstr(where, "top") ? 6 : -6;
      const std::string name = std::string("scroll ends: ") + c.js + where;
      std::string make = kBox;
      if (strstr(c.js, "disabled")) make.replace(make.find("lv.obj(outer, {"), 15, "lv.button(outer, { scroll: true,");
      check((name + ", script evaluates").c_str(), run_script(make.c_str()));
      lv_obj_t *box = nth_child({0, 0});
      lv_obj_update_layout(box);
      const int32_t end = lv_obj_get_scroll_bottom(box);
      if (strstr(where, "end")) lv_obj_scroll_to_y(box, end, LV_ANIM_OFF);
      Finger finger;
      Finger::at = {box->coords.x1 + 50, box->coords.y1 + 50};
      Finger::down = true;
      host_tick(40);
      for (int i = 0; i < 6; i++) { Finger::at.y += dy; host_tick(20); }
      const int32_t from = lv_obj_get_scroll_y(box);
      check((name + ", it scrolls").c_str(), strstr(where, "top") ? from < 0 : strstr(where, "end") ? from > end : from > 0);
      jsvm_repl_line((std::string(c.js) + "; heard.length = 0").c_str());
      if (c.ends) host_tick(800);
      const int32_t rest = lv_obj_get_scroll_y(box);
      if (c.ends) check_eq((name + ", it rests").c_str(), rest, LV_CLAMP(0, from, end));
      for (int i = 0; i < 4; i++) { Finger::at.y += dy; host_tick(20); }
      check((name + ", and goes on only if it may").c_str(), (lv_obj_get_scroll_y(box) == rest) == c.ends);
      check_js((name + ", as does the button under it").c_str(), "heard.length > 0", c.ends ? "false" : "true");
      lift();
      check_js((name + ", which hears the finger lift, once").c_str(), "heard.filter(e => e !== 'pressing').join()", "release");
      host_tick(800);
      if (c.ends) check_eq((name + ", nothing is thrown").c_str(), lv_obj_get_scroll_y(box), rest);
      jsvm_stop();
      host_settle();
    }

  // A box that was thrown and is still gliding has no finger on it, so there is no press.
  for (const char *js : {"box.set({ scroll: false })", "box.set({ clickable: false })", "b.set({ hidden: true })"}) {
    const std::string name = std::string("scroll ends: gliding, ") + js;
    check((name + ", script evaluates").c_str(), run_script(kBox));
    lv_obj_t *box = nth_child({0, 0});
    lv_obj_update_layout(box);
    Finger finger;
    Finger::at = {box->coords.x1 + 50, box->coords.y1 + 90};
    Finger::down = true;
    host_tick(40);
    for (int i = 0; i < 3; i++) { Finger::at.y -= 15; host_tick(35); }
    lift();
    const int32_t from = lv_obj_get_scroll_y(box);
    jsvm_repl_line(js);
    host_tick(1000);
    if (strstr(js, "box")) check((name + ", it glides on").c_str(), lv_obj_get_scroll_y(box) > from);
    finger.tap(box->coords.x1 + 50, box->coords.y1 + 50, 50);
    jsvm_stop();
    host_settle();
  }

  for (const char *js : {"t.set({ clickable: false })", "t.set({ hidden: true }).set({ hidden: false })"}) {
    const std::string name = std::string("scroll ends: a swipe, ") + js;
    check((name + ", script evaluates").c_str(), run_script(R"JS(
      globalThis.changes = 0;
      globalThis.t = lv.tabview(lv.screen(), { w: 300, h: 160 }).on("change", () => changes++);
      for (const n of ["a", "b", "c"]) t.addTab(n);
    )JS"));
    lv_obj_t *t = on_screen(&lv_tabview_class), *content = lv_tabview_get_content(t);
    lv_tabview_set_active(t, 1, LV_ANIM_OFF);
    draw_a_frame();
    const int32_t at = lv_obj_get_scroll_x(content);
    Finger finger;
    Finger::at = {250, 110};
    Finger::down = true;
    host_tick(40);
    for (int i = 0; i < 8; i++) { Finger::at.x -= 25; host_tick(20); }
    check((name + ", it is on its way").c_str(), lv_obj_get_scroll_x(content) > at);
    jsvm_repl_line(js);
    draw_a_frame();
    check_eq((name + ", it is back on its page").c_str(), lv_obj_get_scroll_x(content), at);
    lift();
    host_tick(800);
    check_eq((name + ", and stays there").c_str(), lv_obj_get_scroll_x(content), at);
    check_js((name + ", with nothing heard").c_str(), "changes", "0");
    jsvm_stop();
    host_settle();
  }
}

// The screen object is the same one for the next script, and LVGL goes on scrolling what a
// finger has thrown after that has lifted.
void a_scroll_of_the_screen_ends_with_its_script() {
  const char *const kLong = R"JS(
    globalThis.heard = [];
    lv.box(lv.screen(), { w: 20, h: 900 });
    globalThis.b = lv.button(lv.screen(), { x: 100, w: 100, h: 160 });
    for (const [w, n] of [[lv.screen(), "screen"], [b, "button"]])
      for (const e of ["press", "release", "click"]) w.on(e, () => heard.push(n + " " + e));
  )JS";
  for (const char *how : {"thrown by the screen", "thrown by a button", "under a finger on the screen", "under a finger on a button"}) {
    const std::string name = std::string("screen scroll: ") + how;
    check((name + ", script evaluates").c_str(), run_script(kLong));
    lv_obj_t *screen = lv_screen_active();
    lv_obj_update_layout(screen);
    Finger finger;
    Finger::at = {strstr(how, "button") ? 150 : 50, 150};
    Finger::down = true;
    host_tick(40);
    for (int i = 0; i < 4; i++) { Finger::at.y -= 25; host_tick(35); }
    if (strstr(how, "thrown")) lift();
    const int32_t from = lv_obj_get_scroll_y(screen);
    host_tick(40);
    if (strstr(how, "thrown")) check((name + ", it glides").c_str(), lv_obj_get_scroll_y(screen) > from);
    else check((name + ", it scrolls").c_str(), from > 0);

    jsvm_stop();
    check((name + ", the next script evaluates").c_str(), run_script(kLong));
    int32_t farthest = 0;
    for (int i = 0; i < 100; i++) {
      host_tick(10);
      farthest = LV_MAX(farthest, LV_ABS(lv_obj_get_scroll_y(screen)));
    }
    check_eq((name + ", which does not move").c_str(), farthest, 0);
    lift();
    check_js((name + ", nor hear of it").c_str(), "heard.join()", "");
    finger.tap(150, 80, 50);
    check_js((name + ", but of the next touch").c_str(), "heard.join()", "button press,button release,button click");
    jsvm_stop();

    // The first thing that LVGL reads after the change of scripts can be a finger too.
    if (!strstr(how, "thrown")) continue;
    check((name + ", again").c_str(), run_script(kLong));
    lv_obj_update_layout(screen);
    Finger::at = {strstr(how, "button") ? 150 : 50, 150};
    Finger::down = true;
    host_tick(40);
    for (int i = 0; i < 4; i++) { Finger::at.y -= 25; host_tick(35); }
    lift();
    jsvm_stop();
    check((name + ", and the next script again").c_str(), run_script(kLong));
    lv_obj_update_layout(screen);
    finger.tap(150, 80, 50);
    check_js((name + ", which hears a touch at once").c_str(), "heard.join()", "button press,button release,button click");
    jsvm_stop();
  }
  host_settle();
}

// What ends with the press is the press: a field keeps the focus it was given until
// something else is touched, and a child keeps a finger that its parent would refuse.
void only_the_press_ends() {
  check("press ends: script evaluates for a field", run_script(R"JS(
    globalThis.f = lv.textarea(lv.screen(), { w: 120, h: 60 });
    f.on("pressing", () => f.set({ clickable: false }));
    lv.button(lv.screen(), { w: 80, h: 60, x: 200 });
  )JS"));
  lv_obj_t *field = on_screen(&lv_textarea_class);
  Finger finger;
  finger.tap_middle(field, 50);
  check("press ends: the field has the focus", lv_obj_has_state(field, LV_STATE_FOCUSED));
  finger.tap_middle(on_screen(&lv_button_class), 50);
  check("press ends: and loses it to the next widget", !lv_obj_has_state(field, LV_STATE_FOCUSED));
  jsvm_stop();
  host_settle();

  check("press ends: script evaluates for a child", run_script(R"JS(
    globalThis.clicks = 0;
    globalThis.box = lv.obj(lv.screen(), { w: 200, h: 120 });
    lv.button(box, { w: 100, h: 60 }).on("press", () => box.set({ clickable: false })).on("click", () => clicks++);
  )JS"));
  finger.tap_middle(nth_child({0, 0}), 50);
  check_js("press ends: a button in a box that stops taking touches is still clicked", "clicks", "1");
  jsvm_stop();
  host_settle();

  // A drag keeps what is around a slider from scrolling along the other axis, only.
  check("press ends: script evaluates for an upright slider", run_script(R"JS(
    globalThis.w = lv.slider(lv.screen(), { w: 20, h: 120, x: 40, y: 20 });
  )JS"));
  lv_obj_t *slider = on_screen(&lv_slider_class);
  lv_obj_update_layout(slider);
  const lv_obj_flag_t flags = slider->flags;
  Finger::at = {50, 120};
  Finger::down = true;
  host_tick(50);
  for (int i = 0; i < 4; i++) { Finger::at.y -= 10; host_tick(40); }
  check("press ends: an upright slider is dragged", slider->flags != flags && lv_slider_get_value(slider) > 0);
  jsvm_repl_line("w.set({ clickable: false }).set({ clickable: true })");
  check("press ends: and is as it was made", slider->flags == flags);
  lift();
  jsvm_stop();
  host_settle();

  // What gives a widget touch, or takes it from another, leaves the finger where it is.
  for (const char *js : {"w.set({ clickable: true })", "w.set({ knob: true })", "w.set({ hidden: false })",
                         "w.set({ scroll: true })", "w.set({ scroll: false })", "other.set({ hidden: true })",
                         "other.set({ clickable: false, scroll: false, knob: false })"}) {
    check("press ends: script evaluates for a drag that goes on", run_script(R"JS(
      globalThis.w = lv.arc(lv.screen(), { w: 120, h: 120 });
      globalThis.other = lv.arc(lv.screen(), { w: 80, h: 80, x: 200 });
    )JS"));
    lv_obj_t *arc = on_screen(&lv_arc_class);
    lv_obj_update_layout(arc);
    finger_on_ring(arc, 0);
    finger_on_ring(arc, 5);
    const int32_t before = lv_arc_get_value(arc);
    jsvm_repl_line(js);
    finger_on_ring(arc, 25);
    check((std::string("press ends: not by ") + js).c_str(), lv_arc_get_value(arc) > before);
    lift();
    jsvm_stop();
    host_settle();
  }

  // A press that is ended by a handler of its release has no finger to wait for, so one
  // that is put down before LVGL has looked again is a new one.
  check("press ends: script evaluates for a second touch", run_script(R"JS(
    globalThis.heard = [];
    globalThis.w = lv.switch(lv.screen(), { w: 100, h: 50 });
    w.on("change", () => w.set({ clickable: false }).set({ clickable: true }));
    for (const e of ["press", "change", "release", "click"]) w.on(e, () => heard.push(e));
  )JS"));
  lv_obj_t *sw = on_screen(&lv_switch_class);
  lv_obj_update_layout(sw);
  Finger::at = {50, 25};
  Finger::down = true;
  host_tick(50);
  Finger::down = false;
  const bool was = lv_obj_has_state(sw, LV_STATE_CHECKED);
  for (int i = 0; i < 100 && lv_obj_has_state(sw, LV_STATE_CHECKED) == was; i++) host_tick(1);
  Finger::down = true;
  host_tick(100);
  check_js("press ends: a touch right after it is heard, and no click", "heard.join()", "press,change,release,press");
  lift();
  jsvm_stop();
  host_settle();

  // A key that is held repeats, and what it types runs the handler of another widget.
  check("press ends: script evaluates for a keyboard", run_script(R"JS(
    globalThis.f = lv.textarea(lv.screen(), { w: 200, h: 40 });
    globalThis.kb = lv.keyboard(lv.screen(), { w: "100%", h: 110, align: "bottom-mid" }).target(f);
    f.on("change", () => { if (f.value().length === 3) kb.set({ clickable: false }); });
  )JS"));
  lv_obj_t *kb = on_screen(&lv_keyboard_class);
  lv_obj_update_layout(kb);
  Finger::at = {kb->coords.x1 + 60, kb->coords.y1 + 15};
  Finger::down = true;
  host_tick(2000);
  check_js("press ends: a key held down stops when the field's handler says so", "f.value().length", "3");
  lift();
  check_js("press ends: and lifting it types nothing", "f.value().length", "3");
  jsvm_stop();
  host_settle();
}

// ---- one "release" for each "press" --------------------------------------------------

// `heard` gets each event but "pressing" and "change", and where the finger was if there
// is a place.
const char *const kHearPress = R"JS(
  globalThis.heard = [];
  globalThis.take = () => heard.splice(0).join(" ");
  globalThis.hear = (w, name = "") => {
    for (const e of ["press", "longpress", "release", "click"])
      w.on(e, (_, ...at) => heard.push(name + e + (e === "release" ? "@" + at : "")));
  };
)JS";

void press_at(int32_t x, int32_t y) {
  Finger::at = {x, y};
  Finger::down = true;
  host_tick(50);
}

// Every way a press can go, on widgets in a box that scrolls: one release each time, when
// the finger lifts and not before, ahead of any click.
void every_press_has_one_release() {
  const struct { const char *name, *js; int32_t dx, dy; bool click; } kWays[] = {
      {"a tap", "", 0, 0, true},
      {"a finger that lifts elsewhere", "", 30, 0, true},
      {"a scroll", "", 0, -8, false},
      {"hidden", "w.set({ hidden: true })", 0, 0, false},
      {"hidden with its box", "box.set({ hidden: true })", 0, 0, false},
      {"not clickable", "w.set({ clickable: false })", 0, 0, false},
      {"not clickable for a moment", "w.set({ clickable: false }).set({ clickable: true })", 0, 0, false},
      {"hidden after it left", "w.set({ hidden: true })", 30, 0, false},
      {"hidden while it scrolls", "w.set({ hidden: true })", 0, -8, false},
  };
  for (const char *make : {"button(box, { w: 90, h: 60 })", "slider(box, { w: 90, h: 30 })",
                           "roller(box, { w: 90, options: ['a', 'b', 'c', 'd'], value: 1 })"}) {
    for (auto &way : kWays) {
      const std::string name = std::string("release: ") + std::string(make).substr(0, 6) + ", " + way.name;
      check((name + ", script evaluates").c_str(), run_script((std::string(kHearPress) + R"JS(
        globalThis.box = lv.obj(lv.screen(), { w: 310, h: 160, pad: 0, border: 0 });
        globalThis.w = lv.)JS" + make + R"JS(;
        lv.obj(box, { y: 400 });
        hear(w);
      )JS").c_str()));
      Finger finger;
      for (const char *time : {"", ", and again"}) {
        jsvm_repl_line("w.set({ hidden: false, clickable: true }); box.set({ hidden: false })");
        lv_obj_t *box = nth_child({0}), *w = nth_child({0, 0});
        lv_obj_scroll_to_y(box, 0, LV_ANIM_OFF);
        lv_obj_update_layout(box);
        press_at((w->coords.x1 + w->coords.x2) / 2, (w->coords.y1 + w->coords.y2) / 2);
        for (int i = 0; i < 6; i++) {
          if (i == 3) jsvm_repl_line(way.js);
          Finger::at.x += way.dx;
          Finger::at.y += way.dy;
          host_tick(40);
        }
        check_js((name + time + ", not before the finger lifts").c_str(), "take()", "press");
        lift();
        const std::string at = std::to_string(Finger::at.x) + "," + std::to_string(Finger::at.y);
        check_js((name + time + ", then once").c_str(), "take()", ("release@" + at + (way.click ? " click" : "")).c_str());
        host_tick(600);
        check_js((name + time + ", and no more").c_str(), "take()", "");
      }
      jsvm_stop();
      host_settle();
    }
  }
}

// No handler of it runs inside a call that a script makes, which may be half done with the
// widget: the runtime calls .set() with a render half applied.
void no_release_comes_inside_a_call() {
  const struct { const char *js, *after; } kCalls[] = {
      {"w.set({ hidden: true })", "release"},
      {"w.set({ clickable: false })", "release"},
      {"box.set({ hidden: true })", "release"},
      {"lv.label(box, { text: 'new' })", "release"},
      {"w.index(0)", "release"},
      {"w.delete()", ""},
      {"box.clean()", ""},
  };
  const struct { const char *name, *js; } kFrom[] = {
      {"a press handler", "w.on('press', act)"},
      {"a pressing handler", "w.on('pressing', act)"},
      {"a longpress handler", "w.on('longpress', act)"},
      {"a timer", "w.on('press', () => { const t = lv.timer(100, () => { t.stop(); act(); }); })"},
  };
  for (const char *make : {"button(box, { w: 90, h: 60 })", "slider(box, { w: 90, h: 30 })",
                           "roller(box, { w: 90, options: ['a', 'b', 'c', 'd'], value: 1 })"}) {
    for (auto &call : kCalls) {
      for (auto &from : kFrom) {
        const std::string name = std::string("release: ") + std::string(make).substr(0, 6) + ", " + call.js + " from " + from.name;
        check((name + ", script evaluates").c_str(), run_script((std::string(R"JS(
          globalThis.heard = [];
          globalThis.take = () => heard.splice(0).join(" ");
          globalThis.box = lv.obj(lv.screen(), { w: 310, h: 160, pad: 0, border: 0 });
          globalThis.w = lv.)JS") + make + R"JS(;
          let inside = false, done = false;
          const act = () => {
            if (done) return;
            done = inside = true;
            )JS" + call.js + R"JS(;
            inside = false;
            heard.push("called");
          };
          w.on("press", () => heard.push("press"));
          w.on("release", () => heard.push(inside ? "release-inside" : "release"));
          )JS" + from.js + ";").c_str()));
        Finger finger;
        draw_a_frame();
        press_at(40, 15);
        host_tick(600);
        check_js((name + ", not while the finger is down").c_str(), "take()", "press called");
        lift();
        check_js((name + ", but when it lifts").c_str(), "take()", call.after);
        jsvm_stop();
        host_settle();
      }
    }
  }
}

// LVGL takes the finger off a deleted widget once its children are gone, and a textarea
// that was being scrolled goes to its label then. No handler has to be involved.
void a_scrolled_textarea_may_be_deleted() {
  for (int i = 0; i < 2 * static_cast<int>(std::size(kDeletions)); i++) {
    const char *action = kDeletions[i / 2];
    const bool held = i % 2 == 0;
    if (strstr(action, "launch")) continue;
    const std::string name = std::string("scrolled textarea: ") + action + (held ? " under a finger" : " while it glides");
    check((name + ", script evaluates").c_str(), run_script((std::string(kHearPress) + R"JS(
      globalThis.outer = lv.obj(lv.screen(), { w: "100%", h: "100%", pad: 0, border: 0 });
      globalThis.box = lv.obj(outer, { w: "100%", h: "100%", pad: 0, border: 0 });
      globalThis.w = lv.textarea(box, { w: 200, h: 60, value: "a\nb\nc\nd\ne\nf" });
      hear(w);
    )JS").c_str()));
    lv_obj_t *w = nth_child({0, 0, 0});
    draw_a_frame();
    Finger finger;
    press_at(50, 20);
    for (int n = 0; n < 6; n++) { Finger::at.y += held ? 6 : -6; host_tick(20); }
    if (!held) for (Finger::down = false; finger.indev->state == LV_INDEV_STATE_PRESSED;) host_tick(1);
    check((name + ", it scrolls").c_str(), finger.indev->pointer.scroll_obj == w);
    jsvm_repl_line("take()");
    jsvm_repl_line(action);
    jsvm_repl_line("lv.screen().clean(); hear(lv.screen())");
    // A finger that is still down is not one on what was under the field, which would hear
    // "longpress" from it even though it hears no "press". And one that
    // was up already is not waited for.
    if (held) {
      draw_a_frame();
      host_tick(500);
      lift();
      check_js((name + ", and nothing hears that finger again").c_str(), "take()", "");
    }
    finger.tap(250, 120, 50);
    check_js((name + ", and the next touch counts").c_str(), "take()", "press release@250,120 click");
    jsvm_stop();
    host_settle();
  }
}

void a_release_goes_to_what_was_pressed() {
  check("release: script evaluates for the screen", run_script((std::string(kHearPress) + R"JS(
    hear(lv.screen(), "screen ");
    globalThis.b = lv.button(lv.screen(), { x: 100, y: 50, w: 80, h: 60 });
    hear(b, "button ");
  )JS").c_str()));
  Finger finger;
  // The screen object lets a finger slide onto a widget.
  press_at(20, 80);
  Finger::at.x = 140;
  host_tick(50);
  check_js("release: a slide off the screen object is not the end", "take()", "screen press");
  lift();
  check_js("release: the screen has it, and not the widget the finger is on", "take()", "screen release@140,80");

  // A widget that is deleted hears nothing more, and the next press is a new one.
  press_at(140, 80);
  jsvm_repl_line("b.delete()");
  lift();
  check_js("release: none for a deleted widget", "take()", "button press");
  finger.tap(20, 80, 50);
  check_js("release: and the next press has its own", "take()", "screen press screen release@20,80 screen click");

  // Nor does another script hear the end of a press that was not on it. The screen object is
  // the same one, and LVGL would have the finger on it still.
  press_at(20, 80);
  jsvm_stop();
  check("release: the next script evaluates", run_script((std::string(kHearPress) + "hear(lv.screen());").c_str()));
  lift();
  check_js("release: none for the next script, and no click", "take()", "");
  finger.tap(20, 80, 50);
  check_js("release: which hears the next touch", "take()", "press release@20,80 click");
  jsvm_stop();
  host_settle();

  // A press that ends before its handlers run is one they never hear.
  check("release: script evaluates for a chart", run_script((std::string(kHearPress) + R"JS(
    globalThis.w = lv.chart(lv.screen(), { w: 200, h: 100 });
    w.on("change", () => w.set({ clickable: false }));
    hear(w);
  )JS").c_str()));
  finger.tap_middle(on_screen(&lv_chart_class), 50);
  check_js("release: none without a press", "take()", "");
  jsvm_stop();
  host_settle();
}

// The layer raises a release itself when the press was ended. Its handler may do what any
// other may.
void an_ended_press_has_a_release_like_any_other() {
  const char *const kButton = R"JS(
    globalThis.outer = lv.obj(lv.screen(), { w: "100%", h: "100%", pad: 0, border: 0 });
    globalThis.box = lv.obj(outer, { w: "100%", h: "100%", pad: 0, border: 0 });
    globalThis.w = lv.button(box, { w: 90, h: 60 });
    w.on("press", () => w.set({ clickable: false }).set({ clickable: true }));
  )JS";
  for (const char *action : kDeletions) {
    const std::string name = std::string("release: ended, ") + action;
    check((name + ", script evaluates").c_str(), run_script((std::string(kButton) + R"JS(
      globalThis.ran = 0;
      w.on("release", () => { ran++; )JS" + action + R"JS(; });
      w.on("release", () => { ran += 10; });
    )JS").c_str()));
    Finger finger;
    draw_a_frame();
    fill_event_list(nth_child({0, 0, 0}));
    finger.tap(40, 30, 50);
    check_js(name.c_str(), "ran", strstr(action, "launch") ? "11" : "1");
    jsvm_take_pending_launch();
    jsvm_stop();
    host_settle();
  }

  // LVGL reads the finger up and down again before jsvm_pump() has run.
  for (const char *action : {"", "w.delete()", "w.set({ clickable: false })"}) {
    const std::string name = std::string("release: a quick second touch, ") + action;
    check((name + ", script evaluates").c_str(), run_script((std::string(kHearPress) + kButton + R"JS(
      hear(w);
      w.on("release", () => { )JS" + action + R"JS( });
    )JS").c_str()));
    Finger finger;
    draw_a_frame();
    press_at(40, 30);
    // The press is over for LVGL, but the finger goes on.
    Finger::at = {50, 35};
    host_tick(50);
    Finger::down = false;
    host_clock_advance(10);
    lv_indev_read(finger.indev);
    Finger::at = {70, 20};
    Finger::down = true;
    host_clock_advance(10);
    lv_indev_read(finger.indev);
    check_js((name + ", the first press ends first").c_str(), "take()",
             *action ? "press release@50,35" : "press release@50,35 press");
    lift();
    check_js((name + ", and then the second").c_str(), "take()", *action ? "" : "release@70,20");
    jsvm_stop();
    host_settle();
  }

  // Nor has jsvm_pump() run between any two reads here.
  for (const bool ended : {false, true}) {
    const std::string name = std::string("release: a whole press before the pump, ") + (ended ? "ended" : "not ended");
    check((name + ", script evaluates").c_str(), run_script((std::string(kHearPress) + (ended ? kButton : R"JS(
      globalThis.w = lv.button(lv.screen(), { w: 90, h: 60 });
    )JS") + "hear(w);").c_str()));
    Finger finger;
    draw_a_frame();
    const auto read = [&](lv_point_t at, bool down) {
      Finger::at = at;
      Finger::down = down;
      host_clock_advance(10);
      lv_indev_read(finger.indev);
    };
    read({40, 30}, true);
    if (!ended) read({50, 35}, true);
    read(Finger::at, false);
    read({70, 20}, true);
    check_js(name.c_str(), "take()", ended ? "press release@40,30 press" : "press release@50,35 click press");
    lift();
    jsvm_stop();
    host_settle();
  }

  // An input device that is gone holds nothing.
  check("release: script evaluates for a device that goes", run_script((std::string(kHearPress) + kButton + "hear(w);").c_str()));
  {
    Finger finger;
    draw_a_frame();
    press_at(40, 30);
  }
  Finger::down = false;
  host_settle();
  check_js("release: a device that is deleted lets go", "take()", "press release@40,30");
  jsvm_stop();
  host_settle();
}

// LVGL can pass a child's events on to its parent. No prop asks for that, but the press
// is the child's all the same.
void a_press_passed_on_is_the_childs() {
  for (const bool heard : {true, false}) {
    const std::string name = std::string("release: passed on by a child ") + (heard ? "that is heard" : "that is not");
    check((name + ", script evaluates").c_str(), run_script((std::string(kHearPress) + R"JS(
      globalThis.box = lv.obj(lv.screen(), { w: "100%", h: "100%", pad: 0, border: 0 });
      const w = lv.button(box, { w: 90, h: 60 });
      hear(box, "box ");
    )JS" + (heard ? "hear(w, 'child ');" : "")).c_str()));
    lv_obj_add_flag(nth_child({0, 0}), LV_OBJ_FLAG_EVENT_BUBBLE);
    Finger finger;
    draw_a_frame();
    press_at(40, 30);
    check_js((name + ", the press").c_str(), "take()", heard ? "child press box press" : "box press");
    lift();
    check_js((name + ", the lift").c_str(), "take()",
             heard ? "child release@40,30 box release@40,30 child click box click" : "box release@40,30 box click");
    jsvm_stop();
    host_settle();
  }
}

// ---- an input of the component runtime ----------------------------------------------

// A controlled input goes back to its prop after a change its handler does not store,
// and a declined one before LVGL draws a frame of it.

// Mounts <tag>, whose handler sees the event as `e` and stores with `set`, above a
// keyboard that types into a textarea. Returns the widget.
lv_obj_t *mount_input(const std::string &name, const char *tag, const char *props, const char *first, const char *handler) {
  run_script("");
  jsvm_repl_line((read_file(UI_RUNTIME_PATH) + R"JS(
    globalThis.heard = [];
    globalThis.box = lv.obj(lv.screen(), { w: "100%", h: "100%", pad: 0, border: 0 });
    const typed = s => { try { return JSON.parse(s); } catch { return s; } };
    const kids = ")JS" + tag + R"JS(" === "tabview" ? ["a", "b", "c"].map(name => UI.h("tab", { name })) : [];
    UI.render(UI.h(function Input() {
      const [v, set] = UI.useState(typed(")JS" + first + R"JS("));
      const onChange = e => { heard.push(e.value); )JS" + handler + R"JS( };
      return UI.h(")JS" + tag + R"JS(", Object.assign({ value: v, onChange, ref: w => { if (w) globalThis.w = w; } }, )JS" + props + R"JS(), ...kids);
    }), box);
    if (")JS" + tag + R"JS(" === "textarea") lv.keyboard(lv.screen(), { w: "100%", h: 110, align: "bottom-mid" }).target(w);
  )JS").c_str());
  host_settle();
  draw_a_frame();
  check_js((name + ", mounted").c_str(), "w.value()", first);
  return nth_child({0, 0});
}

void a_controlled_input_shows_its_prop() {
  static const struct { const char *tag, *by, *props, *first; } kCases[] = {
      {"slider", "tap", "{ w: 200, h: 30 }", "30"},
      {"slider", "drag right", "{ w: 200, h: 30 }", "30"},
      {"switch", "tap", "{ w: 100, h: 50 }", "false"},
      {"checkbox", "tap", "{ text: 'pick me' }", "false"},
      {"arc", "drag right", "{ w: 110, h: 110 }", "30"},
      {"roller", "fling up", "{ options: ['a', 'b', 'c', 'd'] }", "1"},
      {"roller", "fling up", "{ options: ['a', 'b', 'c', 'd'], infinite: true }", "1"},
      {"dropdown", "open, pick another row", "{ w: 120, options: ['a', 'b', 'c', 'd'] }", "1"},
      {"tabview", "tap the second tab", "{ w: 300, h: 110 }", "0"},
      {"tabview", "tap the second tab", "{ w: 300, h: 110 }", "2"},
      {"tabview", "swipe to the next tab", "{ w: 300, h: 110 }", "0"},
  };
  static const struct { const char *name, *handler; bool kept; } kHandlers[] = {
      {"declined", "", false}, {"thrown at", "throw new Error('no');", false}, {"stored", "set(e.value);", true},
  };
  for (auto &c : kCases) {
    for (auto &h : kHandlers) {
      const std::string name = std::string("input: ") + c.tag + " by " + c.by + ", " + h.name + ", " + c.props;
      lv_obj_t *w = mount_input(name, c.tag, c.props, c.first, h.handler);
      Finger finger;
      gesture(c.by)->make(finger, w);
      draw_a_frame();
      check_js((name + ", heard").c_str(), (std::string("heard.length > 0 && heard.at(-1) !== ") + c.first).c_str(), "true");
      check_js(name.c_str(), h.kept ? "w.value() === heard.at(-1)" : (std::string("w.value() === ") + c.first).c_str(), "true");
      jsvm_stop();
      host_settle();
    }
  }
}

// The cursor goes to the end when text is written, so one that is still in the middle
// says that nothing was.
void typing_in_the_middle_of_a_controlled_field() {
  static const struct { const char *name, *handler, *text; uint32_t cursor; } kCases[] = {
      {"stored", "set(e.value);", "aqwb", 3},
      {"declined", "", "ab", 2},
      {"made upper case", "set(e.value.toUpperCase());", "AQBW", 4},
  };
  for (auto &c : kCases) {
    const std::string name = std::string("input: typing, ") + c.name;
    lv_obj_t *ta = mount_input(name, "textarea", "{ w: 200, h: 40 }", "ab", c.handler);
    Finger finger;
    lv_textarea_set_cursor_pos(ta, 1);
    for (const char *key : {"q", "w"}) finger.tap_key(on_screen(&lv_keyboard_class), key, 50);
    check_js(name.c_str(), "w.value()", c.text);
    check_eq((name + ", the cursor").c_str(), lv_textarea_get_cursor_pos(ta), c.cursor);
    jsvm_stop();
    host_settle();
  }
}

// A finger that stays down asks again at every reading, and is told no each time.
void a_declined_drag_is_never_drawn() {
  lv_obj_t *slider = mount_input("input: a declined drag", "slider", "{ w: 200, h: 30, x: 20, y: 20 }", "30", "");
  static int frames, moved;
  frames = moved = 0;
  lv_obj_add_event_cb(slider, [](lv_event_t *e) {
    frames++;
    if (lv_slider_get_value(static_cast<lv_obj_t *>(lv_event_get_current_target(e))) != 30) moved++;
  }, LV_EVENT_DRAW_MAIN, nullptr);
  Finger finger;
  Finger::at = {80, 35};
  Finger::down = true;
  host_tick(50);
  for (int i = 0; i < 10; i++) {
    Finger::at.x += 10;
    host_tick(35);
  }
  host_tick(300);
  lift();
  check_js("input: a declined drag is heard, also while the finger rests", "heard.filter(v => v === heard.at(-1)).length > 3", "true");
  check("input: and the slider drawn meanwhile", frames > 5);
  check_eq("input: but never anywhere else", moved, 0);
  jsvm_stop();
  host_settle();
}

// ---- deleting a tab page ----------------------------------------------------------

const char *label_text(lv_obj_t *parent) { return lv_label_get_text(lv_obj_get_child(parent, 0)); }

// What is on the panel, a name for each button in the bar: in brackets if it is the one
// highlighted, with a * if the page it goes with is the one shown, and with that page's
// own name if it is another.
std::string tabs_on(lv_obj_t *tv) {
  lv_obj_update_layout(tv);
  lv_obj_t *bar = lv_tabview_get_tab_bar(tv), *content = lv_tabview_get_content(tv);
  const uint32_t buttons = lv_obj_get_child_count(bar), pages = lv_obj_get_child_count(content);
  std::string out;
  for (uint32_t i = 0; i < buttons || i < pages; i++) {
    lv_obj_t *button = lv_obj_get_child(bar, i), *page = lv_obj_get_child(content, i);
    if (i) out += " ";
    std::string name = button ? label_text(button) : "no button";
    if (button && lv_obj_has_state(button, LV_STATE_CHECKED)) name = "[" + name + "]";
    if (page && page->coords.x1 == content->coords.x1) name += "*";
    if (!page) name += " without a page";
    else if (!button || strcmp(label_text(page), label_text(button)) != 0) name += std::string(" for ") + label_text(page);
    out += name;
  }
  if (pages && lv_tabview_get_tab_active(tv) >= pages) out += " and the active one is none of them";
  return out;
}

// One button is highlighted, and it goes with the one page that is shown.
bool one_is_shown(const std::string &tabs) {
  return tabs.find("]*") != std::string::npos && tabs.find('[') == tabs.rfind('[') && tabs.find('*') == tabs.rfind('*');
}

const char *const kTabNames[] = {"a", "b", "c", "d"};

// `n` tabs, of which the finger goes to `active`. pages[i] is what a script holds.
// LVGL marks the pages while they scroll, whoever scrolls them.
void check_at_rest(const std::string &name, lv_obj_t *tv) {
  check((name + ", the pages are at rest").c_str(), !lv_obj_has_state(lv_tabview_get_content(tv), LV_STATE_SCROLLED));
}

lv_obj_t *make_tabs(const std::string &name, Finger &finger, int n, int active) {
  check((name + ", script evaluates").c_str(), run_script(R"JS(
    globalThis.box = lv.obj(lv.screen(), { w: "100%", h: "100%", pad: 0, border: 0 });
    globalThis.tv = lv.tabview(box, { w: 300, h: 150, bar: 40 });
    globalThis.add = name => { const page = tv.addTab(name); lv.label(page, { text: name }); return page; };
    globalThis.pages = [];
    globalThis.heard = 0;
    tv.on("change", () => { heard++; });
  )JS"));
  for (int i = 0; i < n; i++) jsvm_repl_line((std::string("pages.push(add('") + kTabNames[i] + "'))").c_str());
  lv_obj_t *tv = nth_child({0, 0});
  if (active) finger.tap_middle(lv_tabview_get_tab_button(tv, active), 50);
  jsvm_repl_line("heard = 0");
  return tv;
}

// What tabs_on() should say once `gone` is deleted: the active one stays if it can, or
// else the one after it takes over, or the one before if there is none after.
std::string tabs_without(int n, int active, int gone) {
  int shown = active;
  if (gone == active) shown = active + 1 < n ? active + 1 : active - 1;
  std::string out;
  for (int i = 0; i < n; i++) {
    if (i == gone) continue;
    if (!out.empty()) out += " ";
    out += i == shown ? std::string("[") + kTabNames[i] + "]*" : kTabNames[i];
  }
  return out;
}

void a_deleted_tab_page_takes_its_button_along() {
  Finger finger;
  for (int n = 1; n <= 4; n++) {
    for (int active = 0; active < n; active++) {
      for (int gone = 0; gone < n; gone++) {
        const std::string name = "tabs: " + std::to_string(n) + " with " + kTabNames[active] + " active, " +
                                 kTabNames[gone] + " deleted";
        lv_obj_t *tv = make_tabs(name, finger, n, active);
        std::string want = tabs_without(n, active, gone);
        jsvm_repl_line(("pages.splice(" + std::to_string(gone) + ", 1)[0].delete()").c_str());
        // At once, before the next pass of LVGL's own.
        lv_obj_t *button = n > 1 ? lv_tabview_get_tab_button(tv, lv_tabview_get_tab_active(tv)) : nullptr;
        check((name + ", a tab is highlighted at once").c_str(), n == 1 || (button && lv_obj_has_state(button, LV_STATE_CHECKED)));
        check((name + ", " + tabs_on(tv)).c_str(), tabs_on(tv) == want);
        draw_a_frame();
        host_tick(50);
        check((name + ", later " + tabs_on(tv)).c_str(), tabs_on(tv) == want);
        check_at_rest(name, tv);
        jsvm_repl_line("add('new')");
        want += n > 1 ? " new" : "[new]*";
        check((name + ", and one more " + tabs_on(tv)).c_str(), tabs_on(tv) == want);
        check_js((name + ", raises nothing").c_str(), "heard", "0");
        if (n > 1) {
          finger.tap_middle(lv_tabview_get_tab_button(tv, -1), 50);
          check_js((name + ", and a person's tap is heard").c_str(), "heard", "1");
          check((name + ", which goes there").c_str(), tabs_on(tv).find("[new]*") != std::string::npos);
        }
        jsvm_stop();
        host_settle();
      }
    }
  }
}

// From a timer, as far as LVGL can tell: at a moment when a finger is dragging the pages,
// or has let go of them and they are still on their way. LVGL works out a tab from where
// that ends.
void a_tab_page_may_go_while_the_pages_move() {
  Finger finger;
  for (bool held : {true, false}) {
    for (int dx : {-30, 30}) {
      for (const char *gone : {"[0]", "[1]", "[2]", "[3]", "[1, 0]", "[2, 3]", "[0, 1, 2, 3]"}) {
        for (int wait : {0, 20, 60, 120, 200}) {
          const std::string name = std::string("tabs: ") + gone + " deleted " + std::to_string(wait) + " ms after a drag by " +
                                   std::to_string(dx) + (held ? " that goes on" : " that has ended");
          lv_obj_t *tv = make_tabs(name, finger, 4, 1);
          lv_obj_t *content = lv_tabview_get_content(tv);
          const int32_t still = lv_obj_get_scroll_x(content);
          Finger::at = {(content->coords.x1 + content->coords.x2) / 2, (content->coords.y1 + content->coords.y2) / 2};
          Finger::down = true;
          host_tick(40);
          for (int i = 0; i < 3; i++) {
            Finger::at.x += dx;
            host_tick(20);
          }
          Finger::down = held;
          host_tick(20);
          if (wait) host_tick(wait);
          else check((name + ", they are on the move").c_str(), lv_obj_get_scroll_x(content) != still);
          jsvm_repl_line("heard = 0");
          jsvm_repl_line((std::string("for (const i of ") + gone + ") pages[i].delete()").c_str());
          check_js((name + ", raises nothing").c_str(), "heard", "0");
          Finger::down = false;
          host_tick(1000);
          const std::string now = tabs_on(tv);
          const uint32_t left = lv_obj_get_child_count(content);
          check((name + ", one is shown: " + now).c_str(),
                left ? one_is_shown(now) : now.empty());
          check((name + ", with the right tab").c_str(), now.find(" for ") == std::string::npos &&
                now.find("without") == std::string::npos && now.find("none of them") == std::string::npos);
          check_at_rest(name, tv);
          if (!held || !left) check_js((name + ", nor later").c_str(), "heard", "0");
          jsvm_repl_line("add('new')");
          check((name + ", and one more " + tabs_on(tv)).c_str(), one_is_shown(tabs_on(tv)));
          jsvm_stop();
          host_settle();
        }
      }
    }
  }
}

// Every event that a person's touch raises on the tabview, a page or something in one,
// with a handler that deletes one page or more. The button that was tapped is one of
// the widgets that go, and LVGL is still handling its click.
void a_handler_may_delete_a_tab_page() {
  static const struct { const char *on, *event; const char *gesture; } kFrom[] = {
      {"tv", "change", "tap the second tab"}, {"tv", "change", "swipe to the next tab"},
      {"pages[0]", "press", "swipe to the next tab"}, {"pages[0]", "pressing", "swipe to the next tab"},
      {"pages[0]", "click", "tap the page"}, {"pages[0]", "longpress", "hold the page"},
      {"inside", "press", "tap the page"}, {"inside", "click", "tap the page"}, {"inside", "longpress", "hold the page"},
  };
  // `left` is the letters in what tabs_on() says. A page that was moved before it goes
  // takes along the button of the place it was moved to.
  static const struct { const char *run, *left; } kGone[] = {
      {"pages[0].delete()", "bc"}, {"pages[1].delete()", "ac"}, {"pages[2].delete()", "ab"},
      {"pages[0].delete(); pages[1].delete()", "c"}, {"pages[2].delete(); pages[1].delete()", "a"},
      {"for (const p of pages) p.delete()", ""}, {"for (const p of pages) p.delete(); add('n')", "n"},
      {"pages[1].delete(); add('n')", "acn"}, {"pages[1].index(0); pages[1].delete()", "bforac"},
      {"pages[0].delete(); tv.delete()", nullptr}, {"pages[1].delete(); box.clean()", nullptr},
      {"pages[1].delete(); lv.screen().clean()", nullptr},
  };
  Finger finger;
  for (auto &f : kFrom) {
    for (auto &g : kGone) {
      const std::string name = std::string("tabs: ") + f.on + " " + f.event + " by " + f.gesture + ", " + g.run;
      lv_obj_t *tv = make_tabs(name, finger, 3, 0);
      const bool in_child = strcmp(f.on, "inside") == 0;
      if (in_child) jsvm_repl_line("globalThis.inside = lv.button(pages[0], { w: '100%', h: '100%' })");
      jsvm_repl_line((std::string("globalThis.ran = 0; ") + f.on + ".on('" + f.event +
                      "', () => { if (ran++) return; const before = heard; " + g.run +
                      "; globalThis.during = heard - before; })").c_str());
      lv_obj_t *page = lv_obj_get_child(lv_tabview_get_content(tv), 0);
      if (const Gesture *known = gesture(f.gesture)) known->make(finger, tv);
      else finger.tap_middle(page, f.gesture[0] == 'h' ? 600 : 50);
      draw_a_frame();
      host_tick(600);
      check_js((name + ", ran to its end and raised nothing").c_str(), "during", "0");
      if (!g.left) {
        check((name + ", the tabview went").c_str(), !still_there(tv));
      } else {
        const std::string now = tabs_on(tv);
        std::string names;
        for (char c : now) if (c >= 'a' && c <= 'z') names += c;
        check((name + ", left: " + now).c_str(), names == g.left);
        check((name + ", one is shown").c_str(), now.empty() || one_is_shown(now));
      }
      jsvm_stop();
      host_settle();
    }
  }
}

// The other ways for a page to go, after one was deleted by itself.
void a_tabview_that_lost_a_tab_goes_like_any_other() {
  for (const char *run : {"tv.delete()", "box.clean()", "box.delete()", "lv.screen().clean()", ""}) {
    Finger finger;
    const std::string name = std::string("tabs: one deleted, then ") + (*run ? run : "a reload");
    lv_obj_t *tv = make_tabs(name, finger, 3, 2);
    jsvm_repl_line("pages[2].delete()");
    jsvm_repl_line(run);
    if (*run) {
      check((name + ", it went").c_str(), !still_there(tv));
      check_js((name + ", and its pages").c_str(),
               "pages.map(p => { try { p.index(); return 'alive'; } catch (e) { return 'gone'; } }).join()", "gone,gone,gone");
    }
    jsvm_stop();
    host_settle();
    check_eq((name + ", nothing left").c_str(), lv_obj_get_child_count(lv_screen_active()), 0);
  }
}

// The runtime against LVGL: tabs that go and come, by key.
void the_component_runtime_keeps_tabs_and_pages_together() {
  Finger finger;
  const std::string ui = read_file(UI_RUNTIME_PATH);
  check("tabs: in JSX, script evaluates", run_script((ui + R"JS(
    const at = names => UI.h("tabview", { w: 300, h: 150, bar: 40, onChange: () => { heard++; } },
      [...names].map(n => UI.h("tab", { key: n, name: n }, UI.h("label", { text: n }))));
    globalThis.heard = 0;
    globalThis.tree = UI.render(at("abc"));
    globalThis.to = names => tree.update(at(names));
  )JS").c_str()));
  auto now = [] { return tabs_on(on_screen(&lv_tabview_class)); };
  finger.tap_middle(lv_tabview_get_tab_button(on_screen(&lv_tabview_class), 2), 50);
  static const struct { const char *names, *want; } kSteps[] = {
      {"ac", "a [c]*"}, {"acd", "a [c]* d"}, {"ad", "a [d]*"}, {"a", "[a]*"}, {"", ""}, {"xy", "[x]* y"},
      {"yx", "[y]* x"}, {"zyx", "[z]* y x"}, {"zx", "[z]* x"},
  };
  for (auto &s : kSteps) {
    jsvm_repl_line((std::string("to('") + s.names + "')").c_str());
    check((std::string("tabs: in JSX, '") + s.names + "': " + now()).c_str(), now() == s.want);
  }
  check_js("tabs: in JSX, only the tap is heard", "heard", "1");
  jsvm_stop();
  host_settle();
}

// ---- which tab is shown -----------------------------------------------------------

// What a script does to a tabview that is on tab `active` of a, b and c, from rest or
// while the pages are on their way there, with the screen laid out between the steps, or
// drawn, or neither.
void the_tab_shown_stays_whatever_else_a_script_does() {
  static const char *const kSteps[] = {
      "tv.set({ w: 90 })|tv.set({ w: 300 })", "tv.set({ w: 300 })|tv.set({ w: 290 })|tv.set({ w: 120 })", "tv.set({ h: 60 })",
      "tv.set({ w: 0 })|tv.set({ w: 300 })", "tv.set({ w: 0, h: 0 })|tv.set({ h: 150 })|tv.set({ w: 200 })",
      "tv.set({ w: '100%' })|box.set({ w: 90 })|box.set({ w: '100%' })", "tv.set({ w: '100%' })|box.set({ w: 0 })|box.set({ w: 310 })",
      "tv.set({ hidden: true })|tv.set({ hidden: false })", "box.set({ hidden: true })|box.set({ hidden: false })",
      "tv.set({ hidden: true })|tv.set({ w: 100 })|tv.set({ hidden: false })",
      "tv.set({ hidden: true })|tv.set({ w: 0 })|tv.set({ w: 310 })|tv.set({ hidden: false })",
      "box.set({ hidden: true })|box.set({ pad: 30 })|tv.set({ w: '80%' })|box.set({ hidden: false })",
      "tv.set({ font: 28 })|tv.set({ font: 14 })", "tv.set({ pad: 20 })|tv.set({ pad: 0 })", "tv.set({ pad: 200 })|tv.set({ pad: 3 })",
      "tv.set({ border: 10 })", "tv.set({ bar: 0 })|tv.set({ bar: 70 })", "tv.set({ align: 'center' })",
      "box.set({ flex: 'row', pad: 9 })", "tv.set({ clickable: false })|tv.set({ scroll: false })",
      "lv.button(pages[0], { w: 900, h: 900 })", "pages[2].clean()", "ta.value('x')|tv.set({ w: 90 })|ta.value('y')|tv.set({ w: 300 })|ta.value('z')",
  };
  Finger finger;
  for (const char *steps : kSteps) {
    for (int active = 0; active < 3; active++) {
      for (const char *between : {"", " laid out", " drawn"}) {
        for (bool moving : {false, true}) {
          const std::string name = std::string("tab stays: ") + kTabNames[active] + ", " + steps + between + (moving ? ", on the move" : "");
          lv_obj_t *tv = make_tabs(name, finger, 3, 0);
          jsvm_repl_line("globalThis.ta = lv.textarea(lv.screen(), { y: 200, h: 20 })");
          for (int i = 0; i < active; i++) {
            lv_obj_t *content = lv_tabview_get_content(tv);
            Finger::at = {200, (content->coords.y1 + content->coords.y2) / 2};
            Finger::down = true;
            host_tick(40);
            for (int n = 0; n < 4; n++) { Finger::at.x -= 20; host_tick(20); }
            Finger::down = false;
            host_tick(i == active - 1 && moving ? 40 : 600);
          }
          check_js((name + ", the swipes are heard").c_str(), "heard + ' ' + tv.value()",
                   (std::to_string(active) + " " + std::to_string(active)).c_str());
          if (!moving) check_at_rest(name + ", after the swipes", tv);
          std::string rest = steps;
          while (!rest.empty()) {
            const size_t at = rest.find('|');
            jsvm_repl_line(rest.substr(0, at).c_str());
            rest = at == std::string::npos ? "" : rest.substr(at + 1);
            if (between[0] && between[1] == 'l') jsvm_repl_line("tv.bounds(); lv.screen().bounds()");
            if (between[0] && between[1] == 'd') draw_a_frame();
          }
          std::string want;
          for (int i = 0; i < 3; i++) want += (i ? " " : "") + (i == active ? std::string("[") + kTabNames[i] + "]*" : kTabNames[i]);
          // A page with nothing in it has no name of its own to compare.
          if (strstr(steps, "clean()")) lv_label_set_text(lv_label_create(lv_obj_get_child(lv_tabview_get_content(tv), 2)), "c");
          if (!moving) check((name + ": " + tabs_on(tv)).c_str(), tabs_on(tv) == want);
          host_tick(600);
          check((name + ", later: " + tabs_on(tv)).c_str(), tabs_on(tv) == want);
          check_at_rest(name, tv);
          check_js((name + ", nothing more is heard").c_str(), "heard + ' ' + tv.value()",
                   (std::to_string(active) + " " + std::to_string(active)).c_str());
          jsvm_stop();
          host_settle();
        }
      }
    }
  }
}

// The one time LVGL does work out a tab is when a finger lets go of the pages, which can be
// after a script has left them no width.
void a_tabview_that_shrinks_under_a_swipe_ends_on_a_tab() {
  Finger finger;
  for (const char *shrink : {"tv.set({ w: 0 })", "tv.set({ w: 0 }).bounds()", "box.set({ w: 0 }); tv.set({ w: '100%' }).bounds()",
                             "tv.set({ pad: 200 }).bounds()", "tv.set({ w: 60 }).bounds()", "tv.set({ hidden: true })"}) {
    const std::string name = std::string("tab stays: under a swipe, ") + shrink;
    lv_obj_t *tv = make_tabs(name, finger, 3, 1);
    Finger::at = {200, 100};
    Finger::down = true;
    host_tick(40);
    for (int n = 0; n < 4; n++) { Finger::at.x -= 15; host_tick(20); }
    check((name + ", the pages follow").c_str(), lv_obj_get_scroll_x(lv_tabview_get_content(tv)) != 300);
    jsvm_repl_line(shrink);
    Finger::at.x -= 5;
    host_tick(20);
    Finger::down = false;
    host_tick(600);
    jsvm_repl_line("box.set({ w: '100%' }); tv.set({ w: 300, pad: 0, hidden: false })");
    draw_a_frame();
    check((name + ", one is shown: " + tabs_on(tv)).c_str(), one_is_shown(tabs_on(tv)));
    jsvm_stop();
    host_settle();
  }
}

void a_tabviews_value_is_its_tab() {
  Finger finger;
  static const struct { const char *run, *want; int tab; } kCases[] = {
      {"tv.value(2)", "a b [c]*", 2}, {"tv.set({ value: 2 })", "a b [c]*", 2}, {"tv.value(0)", "[a]* b c", 0},
      {"tv.value(9)", "a b [c]*", 2}, {"tv.value(-3)", "[a]* b c", 0}, {"tv.value(2.9)", "a b [c]*", 2},
      {"tv.value('2')", "a b [c]*", 2}, {"tv.value('none')", "[a]* b c", 0}, {"tv.value(null)", "[a]* b c", 0},
      {"tv.value(2147483647)", "a b [c]*", 2}, {"tv.value(-2147483648)", "[a]* b c", 0},
      {"tv.set({ value: null })", "a [b]* c", 1}, {"tv.set({ value: undefined, bar: 30 })", "a [b]* c", 1},
      {"tv.set({ value: 2, w: 200, pad: 5 })", "a b [c]*", 2}, {"tv.set({ hidden: true }).value(2).set({ hidden: false })", "a b [c]*", 2},
      {"tv.set({ w: 0 }).value(2).set({ w: 300 })", "a b [c]*", 2}, {"tv.set({ w: 0 }).bounds(); tv.value(2).set({ w: 300 })", "a b [c]*", 2},
      {"tv.value(2); pages[0].delete()", "b [c]*", 1}, {"pages[2].delete(); tv.value(2)", "a [b]*", 1},
  };
  for (auto &c : kCases) {
    const std::string name = std::string("tab value: ") + c.run;
    lv_obj_t *tv = make_tabs(name, finger, 3, 1);
    jsvm_repl_line(c.run);
    check_js((name + ", at once").c_str(), "tv.value() + ' ' + heard", (std::to_string(c.tab) + " 0").c_str());
    draw_a_frame();
    check((name + ": " + tabs_on(tv)).c_str(), tabs_on(tv) == c.want);
    check_at_rest(name, tv);
    check_js((name + ", later").c_str(), "tv.value() + ' ' + heard", (std::to_string(c.tab) + " 0").c_str());
    // Which a person can go on from.
    finger.tap_middle(lv_tabview_get_tab_button(tv, c.tab ? 0 : 1), 50);
    check_js((name + ", then a tap").c_str(), "tv.value() + ' ' + heard", c.tab ? "0 1" : "1 1");
    jsvm_stop();
    host_settle();
  }

  // The value it has already leaves the pages under a finger alone.
  lv_obj_t *tv = make_tabs("tab value: under a swipe", finger, 3, 1);
  lv_obj_t *content = lv_tabview_get_content(tv);
  Finger::at = {200, 100};
  Finger::down = true;
  host_tick(40);
  for (int n = 0; n < 4; n++) { Finger::at.x -= 15; host_tick(20); }
  const int32_t scrolled = lv_obj_get_scroll_x(content);
  jsvm_repl_line("tv.value(1).set({ value: 1 })");
  check("tab value: the pages are on the move", scrolled != 300);
  check_eq("tab value: and the value there is does not take them back", lv_obj_get_scroll_x(content), scrolled);
  Finger::down = false;
  host_tick(600);
  check_js("tab value: so the swipe goes on", "tv.value() + ' ' + heard", "2 1");
  jsvm_stop();
  host_settle();
}

// A tabview is made before its tabs, so a value past the last one is remembered.
void a_value_waits_for_its_tab() {
  static const struct { const char *run, *want; } kCases[] = {
      {"tabs({ value: 1 }, 'abc')", "a [b]* c"}, {"tabs({ value: 2 }, 'abc')", "a b [c]*"}, {"tabs({ value: 0 }, 'abc')", "[a]* b c"},
      {"tabs({ value: 2 }, 'ab')", "a [b]*"}, {"tabs({ value: 2 }, 'ab'); add('c'); add('d')", "a b [c]* d"},
      {"tabs({}, 'ab').value(3); add('c'); add('d'); add('e')", "a b c [d]* e"}, {"tabs({ value: -1 }, 'ab')", "[a]* b"},
      {"tabs({ value: 2147483647 }, 'ab')", "a [b]*"},
      // Another value takes its place, and so does a tab that goes.
      {"tabs({ value: 3 }, 'ab').value(0); add('c'); add('d')", "[a]* b c d"},
      {"tabs({ value: 3 }, 'ab').value(1); add('c'); add('d')", "a [b]* c d"},
      {"tabs({ value: 3 }, 'abc'); pages[0].delete(); add('d'); add('e')", "b [c]* d e"},
      {"tabs({ value: 3 }, 'ab').set({ value: null }); add('c'); add('d')", "a b c [d]*"},
      {"tabs({ value: 1, w: 0 }, 'ab'); tv.set({ w: 200 })", "a [b]*"}, {"tabs({ value: 1, hidden: true }, 'ab'); tv.set({ hidden: false })", "a [b]*"},
  };
  const char *setup = R"JS(
    globalThis.pages = [];
    globalThis.heard = 0;
    globalThis.add = name => { const page = tv.addTab(name); lv.label(page, { text: name }); pages.push(page); };
    globalThis.tabs = (props, names) => {
      globalThis.tv = lv.tabview(lv.screen(), { w: 300, h: 150, bar: 40, ...props });
      tv.on("change", () => { heard++; });
      for (const n of names) add(n);
      return tv;
    };
  )JS";
  for (auto &c : kCases) {
    const std::string name = std::string("tab value: ") + c.run;
    run_script(setup);
    jsvm_repl_line(c.run);
    lv_obj_t *tv = on_screen(&lv_tabview_class);
    check((name + ": " + tabs_on(tv)).c_str(), tabs_on(tv) == c.want);
    draw_a_frame();
    check((name + ", later: " + tabs_on(tv)).c_str(), tabs_on(tv) == c.want);
    check_js((name + ", raises nothing").c_str(), "heard", "0");
    jsvm_stop();
    host_settle();
  }

  run_script(setup);
  jsvm_repl_line("tabs({ value: 5 }, 'abc')");
  Finger finger;
  lv_obj_t *tv = on_screen(&lv_tabview_class);
  finger.tap_middle(lv_tabview_get_tab_button(tv, 0), 50);
  for (const char *n : {"d", "e", "f"}) jsvm_repl_line((std::string("add('") + n + "')").c_str());
  check(("tab value: nor does it outlast a person's pick: " + tabs_on(tv)).c_str(), tabs_on(tv) == "[a]* b c d e f");
  jsvm_stop();
  host_settle();
}

// To QuickJS a template literal is a call of String.prototype.concat(), which an app can
// replace, and to Node it is not. So only here and on the board can it show that the runtime
// gives that nothing but the app's own object. The name calls .update() as it is converted.
void a_tabs_name_goes_to_no_builtin() {
  check("tab name: script evaluates", run_script((read_file(UI_RUNTIME_PATH) + R"JS(
    globalThis.given = [];
    globalThis.calls = 0;
    const name = { toString() { if (!calls++) tree.update(UI.h("label", { text: "inner" })); return "a"; } };
    const concat = String.prototype.concat;
    const tree = UI.render(null);
    const tabs = name => UI.h("tabview", null, UI.h("tab", { name }, UI.h("label", { text: "Symbol(s)" })));
    String.prototype.concat = function (...parts) {
      for (const part of parts) if (Object(part) === part) given.push(part === name);
      return concat.apply(this, parts);
    };
    globalThis.replaced = `${{ toString: () => "x" }}` + given.splice(0).length;
    tree.update(tabs(name));
    String.prototype.concat = concat;
    globalThis.show = () => tree.update(tabs(Symbol("s")));
  )JS").c_str()));
  check_js("tab name: a template literal is that call", "replaced", "x1");
  check_js("tab name: it was converted", "calls > 0", "true");
  check_js("tab name: nothing but the app's own object was passed on", "given.every(own => own)", "true");
  check("tab name: and what it rendered stays", on_screen(&lv_label_class) && !on_screen(&lv_tabview_class));
  jsvm_repl_line("show()");
  const std::string tabs = on_screen(&lv_tabview_class) ? tabs_on(on_screen(&lv_tabview_class)) : "none";
  check(("tab name: a Symbol is as String() writes it: " + tabs).c_str(), tabs == "[Symbol(s)]*");
  jsvm_stop();
  host_settle();
}

// The prop names a tab by its place, and is right once the tabs of the same render are
// there, whatever came and went before that one.
void a_controlled_tabview_is_on_its_prop() {
  Finger finger;
  check("tab prop: script evaluates", run_script((read_file(UI_RUNTIME_PATH) + R"JS(
    const at = (names, value, more) => UI.h("tabview", { w: 300, h: 150, bar: 40, value, onChange: e => { heard.push(e.value); }, ...more },
      [...names].map(n => UI.h("tab", { key: n, name: n }, UI.h("label", { text: n }))));
    globalThis.heard = [];
    globalThis.tree = UI.render(at("abc", 2));
    globalThis.to = (...args) => tree.update(at(...args));
  )JS").c_str()));
  auto now = [] { return tabs_on(on_screen(&lv_tabview_class)); };
  check(("tab prop: mounted: " + now()).c_str(), now() == "a b [c]*");
  static const struct { const char *run, *want; } kSteps[] = {
      {"to('abc', 1)", "a [b]* c"}, {"to('abcd', 3)", "a b c [d]*"}, {"to('bcd', 2)", "b c [d]*"},
      {"to('cd', 0)", "[c]* d"}, {"to('cde', 0)", "[c]* d e"}, {"to('de', 0)", "[d]* e"}, {"to('de', 1)", "d [e]*"},
      {"to('d', 1)", "[d]*"}, {"to('de', 1)", "d [e]*"}, {"to('defg', 9)", "d e f [g]*"}, {"to('defgh', 9)", "d e f g [h]*"},
      {"to('xy', 1)", "x [y]*"}, {"to('yx', 1)", "y [x]*"}, {"to('yx', 1, { w: 90 })", "y [x]*"}, {"to('yx', 1, { w: 250 })", "y [x]*"},
      {"to('yx', 1, { hidden: true })", "y [x]*"}, {"to('yx', 0, { hidden: true })", "[y]* x"}, {"to('yx', 0)", "[y]* x"},
  };
  for (auto &s : kSteps) {
    jsvm_repl_line(s.run);
    draw_a_frame();
    if (strstr(s.run, "hidden")) continue;
    check((std::string("tab prop: ") + s.run + ": " + now()).c_str(), now() == s.want);
  }
  check_js("tab prop: no render is heard", "heard.length", "0");
  finger.tap_middle(lv_tabview_get_tab_button(on_screen(&lv_tabview_class), 1), 50);
  check_js("tab prop: a tap is, once, with the tab it was on", "heard.join()", "1");
  check(("tab prop: and does not go there: " + now()).c_str(), now() == "[y]* x");
  lv_obj_t *pages = lv_tabview_get_content(on_screen(&lv_tabview_class));
  Finger::at = {200, (pages->coords.y1 + pages->coords.y2) / 2};
  Finger::down = true;
  host_tick(40);
  for (int n = 0; n < 6; n++) { Finger::at.x -= 20; host_tick(20); }
  Finger::down = false;
  host_tick(600);
  check_js("tab prop: so is a swipe", "heard.join()", "1,1");
  check(("tab prop: which goes back as well: " + now()).c_str(), now() == "[y]* x");
  jsvm_stop();
  host_settle();

  check("tab default: script evaluates", run_script((read_file(UI_RUNTIME_PATH) + R"JS(
    const at = names => UI.h("tabview", { w: 300, h: 150, bar: 40, defaultValue: 1 }, [...names].map(n => UI.h("tab", { key: n, name: n }, UI.h("label", { text: n }))));
    globalThis.tree = UI.render(at("abc"));
    globalThis.to = names => tree.update(at(names));
  )JS").c_str()));
  check(("tab default: mounted: " + now()).c_str(), now() == "a [b]* c");
  finger.tap_middle(lv_tabview_get_tab_button(on_screen(&lv_tabview_class), 2), 50);
  jsvm_repl_line("to('abcd')");
  check(("tab default: a person's pick stays: " + now()).c_str(), now() == "a b [c]* d");
  jsvm_stop();
  host_settle();
}

// `clickable` changed by a render, and gone from one, while a finger is on the widget. A
// controlled input is on its prop from then on.
void a_prop_of_the_runtime_ends_a_press() {
  const struct { const char *tag, *props, *busy; } cases[] = {
      {"slider", "{ w: 200, h: 30, value: v }", "{ clickable: false }"},
      {"slider", "{ w: 200, h: 30, value: v }", "{ hidden: true }"},
      {"arc", "{ w: 120, h: 120, value: v }", "{ clickable: false }"},
      {"arc", "{ w: 120, h: 120, value: v }", "{ knob: false }"},
      // It takes touches only while it is given the prop, and loses that.
      {"label", "{ w: 200, h: 80, text: 'x', ...(!busy && { clickable: true }) }", "{}"},
  };
  for (auto &c : cases) {
    const std::string name = std::string("press ends: jsx, ") + c.tag + " with " + c.busy;
    run_script("");
    jsvm_repl_line((read_file(UI_RUNTIME_PATH) + R"JS(
      globalThis.heard = [];
      UI.render(UI.h(function App() {
        const [v, set] = UI.useState(30), [busy, setBusy] = UI.useState(false);
        globalThis.v = v;
        globalThis.off = () => setBusy(true);
        const on = {};
        for (const e of ["Press", "Pressing", "LongPress", "Release", "Click"]) on["on" + e] = () => heard.push(e);
        on.onChange = e => { heard.push("Change"); set(e.value); };
        return UI.h(")JS" + c.tag + "\", { ...on, ..." + c.props + ", ...(busy && " + c.busy + R"JS(),
                                       ref: w => { if (w) globalThis.w = w; } });
      }));
    )JS").c_str());
    host_settle();
    draw_a_frame();
    lv_obj_t *w = nth_child({0});
    Finger finger;
    const bool arc = strcmp(c.tag, "arc") == 0;
    Finger::at = {(w->coords.x1 + w->coords.x2) / 2, arc ? w->coords.y1 + 6 : (w->coords.y1 + w->coords.y2) / 2};
    Finger::down = true;
    host_tick(50);
    for (int i = 0; i < 3; i++) { Finger::at.x += 5; host_tick(40); }
    check_js((name + ", it was heard").c_str(), "heard.length > 3", "true");
    jsvm_repl_line("off()");
    host_settle();
    jsvm_repl_line("heard.length = 0; globalThis.kept = v");
    for (int i = 0; i < 3; i++) { Finger::at.x += 5; host_tick(200); }
    check_js((name + ", nothing more is").c_str(), "heard.join()", "");
    lift();
    check_js((name + ", but the lift").c_str(), "heard.join()", "Release");
    if (strcmp(c.tag, "label") != 0)
      check_js((name + ", and it shows its prop").c_str(), "v !== 30 && v === kept && w.value() === v", "true");
    jsvm_stop();
    host_settle();
  }
}

// "longpress" as docs/binding-api.md has it under "Holding a widget": once per press,
// 400 ms after it, give or take a read of the touch panel, with the click after all.
void a_long_press_comes_once_after_400_ms() {
  check("longpress: script evaluates", run_script(R"JS(
    globalThis.said = [];
    const w = lv.button(lv.screen(), { w: 100, h: 60 });
    let from = 0;
    w.on("press", () => { from = sys.uptime(); said = []; });
    w.on("longpress", () => { const ms = sys.uptime() - from; said.push(ms >= 400 && ms < 440 ? "longpress" : ms); });
    w.on("release", () => said.push("release"));
    w.on("click", () => said.push("click"));
  )JS"));
  lv_obj_t *w = lv_obj_get_child(lv_screen_active(), 0);
  Finger finger;
  finger.tap_middle(w, 390);
  check_js("longpress: none before its time", "said.join(' ')", "release click");
  finger.tap_middle(w, 480);
  check_js("longpress: then one", "said.join(' ')", "longpress release click");
  finger.tap_middle(w, 3000);
  check_js("longpress: and no more, however long it is held", "said.join(' ')", "longpress release click");
}

}  // namespace

int main() {
  host_lvgl_begin();

  timer_stopping_itself_is_safe();
  stopping_one_timer_leaves_others();
  one_shot_timers();
  timers_started_again();
  a_one_shot_lets_go_of_its_callback();
  handles_their_callbacks_refer_to_are_collected();
  a_running_timer_survives_the_collector();
  one_shots_at_a_reload();
  stale_handle_throws_rather_than_corrupting();
  stale_handle_read_also_throws();
  event_trampoline_runs_the_handler();
  a_handler_may_clean_its_own_screen();
  a_handler_whose_widget_is_unreferenced_by_script();
  screen_and_child_handlers_both_release();
  deleting_a_widget_releases_all_its_handlers();
  timers_left_running_at_teardown_are_released();
  stopping_a_timer_twice_is_a_no_op();
  a_key_goes_to_the_targeted_textarea();
  target_refuses_anything_but_a_textarea();
  deleting_the_targeted_textarea_detaches_it();
  a_ready_handler_may_delete_the_field();
  a_ready_handler_may_set_the_text_and_delete_the_field();
  deleting_the_keyboard_first_is_safe();
  two_keyboards_on_one_textarea_both_let_go();
  a_former_target_has_no_hold_on_the_keyboard();
  a_targeted_keyboard_survives_reload();
  handlers_may_delete_what_lvgl_is_typing_with();
  a_handler_may_add_a_handler_and_delete_its_widget();
  a_nested_handler_may_delete_the_widget();
  handlers_run_in_order_and_new_ones_wait();
  a_script_never_changes_a_live_event_list();
  every_maker_is_in_the_table();
  clean_is_refused_where_the_children_are_the_widget();
  a_script_widget_goes_only_where_it_is_safe();
  moving_a_tab_page_swaps_the_tabs_pages();
  a_position_out_of_range_moves_nothing();
  an_open_dropdown_may_be_changed_or_deleted();
  a_refresh_leaves_an_open_list_where_the_user_scrolled_it();
  a_dropdown_handler_may_set_the_options();
  a_change_handler_may_delete_the_dropdown();
  an_open_dropdown_survives_the_component_runtime();
  a_rollers_options_may_change_while_it_moves();
  what_a_widget_shows_may_be_replaced();
  any_handler_may_delete_its_own_widget();
  a_kind_made_without_clickable_hears_nothing();
  raised_again_events_are_heard_as_lvgl_raised_them();
  a_dropdown_raises_cancel_only_when_its_list_closes();
  nothing_a_script_does_raises_change();
  setting_a_fields_text_is_silent_and_typing_is_not();
  a_field_is_held_to_its_max_length();
  what_a_person_does_raises_change();
  typing_raises_one_change_a_key();
  only_an_arc_with_a_knob_can_be_dragged();
  a_drag_ends_when_the_knob_goes();
  a_press_ends_when_the_widget_stops_taking_them();
  a_disabled_widget_hears_nothing();
  a_disabled_field_is_not_typed_into();
  a_disabled_widget_stands_in_the_way();
  a_touch_goes_through_a_box();
  a_box_that_scrolls_is_dragged_when_it_is_clickable();
  a_disabled_widget_is_not_scrolled();
  a_scroll_ends_with_its_press();
  a_scroll_of_the_screen_ends_with_its_script();
  only_the_press_ends();
  a_prop_of_the_runtime_ends_a_press();
  every_press_has_one_release();
  no_release_comes_inside_a_call();
  a_scrolled_textarea_may_be_deleted();
  a_release_goes_to_what_was_pressed();
  an_ended_press_has_a_release_like_any_other();
  a_long_press_comes_once_after_400_ms();
  a_press_passed_on_is_the_childs();
  a_controlled_input_shows_its_prop();
  typing_in_the_middle_of_a_controlled_field();
  a_declined_drag_is_never_drawn();
  a_deleted_tab_page_takes_its_button_along();
  a_tab_page_may_go_while_the_pages_move();
  a_handler_may_delete_a_tab_page();
  a_tabview_that_lost_a_tab_goes_like_any_other();
  the_component_runtime_keeps_tabs_and_pages_together();
  the_tab_shown_stays_whatever_else_a_script_does();
  a_tabview_that_shrinks_under_a_swipe_ends_on_a_tab();
  a_tabviews_value_is_its_tab();
  a_value_waits_for_its_tab();
  a_tabs_name_goes_to_no_builtin();
  a_controlled_tabview_is_on_its_prop();

  const int rc = report("test_ownership");
  host_lvgl_end();
  return rc;
}
