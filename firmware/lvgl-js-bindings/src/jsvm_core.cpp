// jsvm_core.cpp — the VM: QuickJS lifecycle, JSValue ownership, teardown order.
//
// This file owns the invariants that make the library memory-safe. The binding
// modules own vocabulary; this owns correctness.
//
//   * Every JSValue stored on the C side is JS_DupValue'd at store time and
//     freed exactly once, at a well-defined release point.
//   * Event bindings are released on their widget's LV_EVENT_DELETE, so deleting
//     a widget can never leave a callback pointing at freed JS.
//   * LVGL gets one callback per widget, however many handlers a script adds. A
//     handler may add another and then delete the widget, and LVGL cannot take an
//     lv_obj_add_event_cb() from a widget's own handler followed by that.
//   * A trampoline holds its own reference to everything it passes into JS for
//     the duration of the call: JS_Call only borrows, and a callback is allowed
//     to destroy the binding that invoked it (clean away its own widget). Never
//     hand a stored JSValue straight to JS_Call. A timer's is the exception: its
//     binding cannot go while its callback runs, even if that stops the timer.
//   * The exit handlers are the last of a script to run. jsvm_stop() calls them before
//     it takes anything down, and nothing after them calls into JS.
//   * Script runs only inside a JsvmScriptCall, which bounds how long. One that is still
//     running then is ended, and nothing of it runs any more but its exit handlers.
//   * A timer is made with jsvm_lv_timer_create() and deleted with jsvm_lv_timer_delete(),
//     so that LVGL gets round to the display whatever script does in a callback.
//   * Every widget with bindings also sits in a global intrusive list;
//     jsvm_stop() walks whatever LV_EVENT_DELETE didn't reach (the screen object,
//     which lv_obj_clean() does not delete) before freeing the context.
//   * Widget wrappers hold a bare lv_obj_t* and no finalizer: LVGL owns the
//     widget tree, so a wrapper is a weak reference. jsvm_arg_widget()
//     validates every handle, so one left stale by a .clean() raises a JS
//     TypeError instead of writing into freed memory.
//   * That check holds until script runs again, and converting a script's value
//     can run script. So a binding converts everything it was given first, and
//     calls jsvm_arg_widget() after that.
//
// Reasoning and the teardown-order rationale: docs/runtime-architecture.md.

#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <iterator>

#include "jsvm_internal.h"
#include <lvgl_private.h>  // whether a press is still in progress, and how layers are allocated

// ---------------------------------------------------------------- VM state

static JSRuntime *g_rt = nullptr;
JSContext *jsvm_ctx = nullptr;
JSClassID jsvm_widget_class = 0;
static JSClassID g_timer_class = 0;

// Scripts get the task's stack less this. The engine checks the stack when it makes a
// call, and what the last call that passes goes on to do is not checked: LVGL building
// a widget, a filesystem, the engine making the Error. The most any binding was seen
// to take there on the board is 5.5 KB, by fetch(). An interrupt saves its registers on
// this stack too.
static const size_t kStackReserve = 10 * 1024;

// Less than this and no script worth the name would run.
static const size_t kMinScriptStack = 8 * 1024;

// What the running script got.
static size_t g_script_stack = 0;

// Gives the engine its share of the stack of the task it is called from, whatever size
// the sketch made that. The engine counts from the top, which it takes to be here.
// Returns that share, or 0 for a task with too little.
static size_t set_stack_limit() {
  const size_t left = static_cast<const uint8_t *>(__builtin_frame_address(0)) -
                      reinterpret_cast<const uint8_t *>(pxTaskGetStackStart(nullptr));
  if (left < kStackReserve + kMinScriptStack) {
    Serial.printf("[js] the task has %u bytes of stack left and a script needs %u: "
                  "SET_LOOP_TASK_STACK_SIZE(kJsvmTaskStackBytes) in the sketch\n",
                  (unsigned)left, (unsigned)(kStackReserve + kMinScriptStack));
    return 0;
  }
  JS_UpdateStackTop(g_rt);
  g_script_stack = left - kStackReserve;
  JS_SetMaxStackSize(g_rt, g_script_stack);
  return g_script_stack;
}

// JS heap in PSRAM. usable_size must report 0: QuickJS treats it as writable
// capacity, and with IDF heap poisoning heap_caps_get_allocated_size() counts
// the tail canary in it — reporting real sizes corrupts the heap (proven on
// hardware, see docs/engine-notes.md).
//
// That 0 also hides every string and buffer over 512 bytes from the engine, which counts
// what it has allocated to decide when to collect. So the hooks look at how much PSRAM is
// left, and ask for a collection once half of what the last one left free is used up.
//
// They ask by taking the threshold down, and the engine then collects when it next makes
// an object, as it always does. A hook must never collect itself, or try again after that:
// it is called while the engine is in the middle of changing what a collection goes over.
//
// After each collection the engine sets the threshold to one and a half times what is
// left. Two that leave the same set the same, so once a hook has seen a threshold it makes
// it odd. The engine's own never is, because it counts in steps of 8 bytes.
static size_t g_most_free = 0;  // since the last collection

// Before an allocation, because one can take most of what a collection left.
static void note_free() {
  if (!g_rt) return;  // still being made
  const size_t threshold = JS_GetGCThreshold(g_rt);
  const size_t free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  if (threshold % 2 == 0) {
    JS_SetGCThreshold(g_rt, threshold + 1);
    g_most_free = free;
  } else if (free > g_most_free) {
    g_most_free = free;
  }
}

// Whether one failed since the outermost call into script began, or jsvm_start(), with nobody
// told yet.
static bool g_alloc_failed = false;

// Whether a collection may be asked for. Not while the VM is set up, which leaves no garbage:
// the engine makes the error for an allocation that fails while the shape of an object that it
// is adding a property to is off its lists, and a collection then goes through a null pointer.
static bool g_may_collect = false;

// After it. One that failed asks as well, for whoever tries again: the error that the
// engine makes of it is an object.
static void *ask_if_low(void *p) {
  if (!p) g_alloc_failed = true;
  if (g_may_collect && (!p || heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < g_most_free / 2)) JS_SetGCThreshold(g_rt, 0);
  return p;
}

void jsvm_collect() {
  JS_RunGC(g_rt);
  // The engine leaves the threshold alone here, so make it one that no hook has seen.
  JS_SetGCThreshold(g_rt, JS_GetGCThreshold(g_rt) & ~static_cast<size_t>(1));
}

static void end_if_late();

template <typename Allocate>
static void *watched(Allocate allocate) {
  end_if_late();
  note_free();
  return ask_if_low(allocate());
}

static void *qjs_calloc(void *, size_t n, size_t sz) {
  return watched([&] { return heap_caps_calloc(n, sz, MALLOC_CAP_SPIRAM); });
}
static void *qjs_malloc(void *, size_t sz) {
  return watched([&] { return heap_caps_malloc(sz, MALLOC_CAP_SPIRAM); });
}
static void qjs_free(void *, void *p) { heap_caps_free(p); }
static void *qjs_realloc(void *, void *p, size_t sz) {
  return watched([&] { return heap_caps_realloc(p, sz, MALLOC_CAP_SPIRAM); });
}
static size_t qjs_usable_size(const void *) { return 0; }
static const JSMallocFunctions kMallocFns = {qjs_calloc, qjs_malloc, qjs_free, qjs_realloc, qjs_usable_size};

// ---------------------------------------------------------------- the watchdog

// Script that hangs is ended below. A native function that never comes back cannot be, be it
// the engine's, LVGL's or one of this layer, and it takes the whole board with it. So while
// there is a script, the chip's task watchdog restarts the board once nothing here has fed it
// for kJsvmHangMs, and the record says which script that was.
//
// It is fed between two pieces of work, each of which comes to an end by itself: once a pass,
// before and after each call into script, and after each piece of a call that is made of many,
// such as a block of a long file or a line on a serial port that nobody reads. Never in a
// loop that waits for something, which could be the hang.
static esp_task_wdt_user_handle_t g_watchdog = nullptr;  // null while there is no script

// A call into script has kJsvmCallBudgetMs, and a native function that it begins at the very
// end comes on top. The longest stretch that was seen of LVGL's is 9 s (docs/runtime-architecture.md).
static_assert(kJsvmHangMs >= 4 * kJsvmCallBudgetMs, "kJsvmHangMs");

void jsvm_feed_watchdog() {
  if (g_watchdog) esp_task_wdt_reset_user(g_watchdog);
}

// Not the task itself, so that a sketch can have that watched as well with enableLoopWDT().
// The name is what a panic prints for the one that did not answer.
static void watch_for_a_hang(const char *script) {
  // There is one timeout for everything that is watched, so the idle tasks get this one too.
  static bool set = false;
  if (!set) {
    esp_task_wdt_config_t cfg = {};
    cfg.timeout_ms = kJsvmHangMs;
    cfg.trigger_panic = true;
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
    cfg.idle_core_mask |= 1 << 0;
#endif
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
    cfg.idle_core_mask |= 1 << 1;
#endif
    set = esp_task_wdt_reconfigure(&cfg) == ESP_OK;
  }
  if (!set || esp_task_wdt_add_user(script, &g_watchdog) != ESP_OK) {
    g_watchdog = nullptr;
    Serial.println("[js] no task watchdog: a native function that hangs will stop the board for good");
  }
}

static void stop_watching() {
  if (g_watchdog) esp_task_wdt_delete_user(g_watchdog);
  g_watchdog = nullptr;
}

// ---------------------------------------------------------------- how long script may run

// The one task that runs script also draws, reads the touch panel and the serial port,
// and looks at the way back to the launcher. So nothing the script does may keep it.

static int g_call_depth = 0;          // JsvmScriptCalls on the stack
static int64_t g_deadline = 0;        // of the outermost one
static TickType_t g_began = 0;        // the same time for native functions, in ticks
static TickType_t g_native_ticks = 0;
static bool g_overdue = false;        // it was still running then
static bool g_script_ended = false;   // the script was, and is not to run again
static void (*g_watch)() = nullptr;

static void drop_launch();

void jsvm_set_watch(void (*fn)()) { g_watch = fn; }

bool jsvm_script_ended() { return g_script_ended; }

bool jsvm_in_script_call() { return g_call_depth > 0; }

// `native_ms` is the time after which no native function is begun any more.
static void begin_time(int64_t ms, uint32_t native_ms) {
  jsvm_feed_watchdog();
  g_overdue = false;
  g_alloc_failed = false;
  g_deadline = jsvm_uptime_ms() + ms;
  g_began = xTaskGetTickCount();
  g_native_ticks = pdMS_TO_TICKS(native_ms);
}

// The error that the engine makes of this cannot be caught by script. The engine itself
// can, though: a Promise takes what its executor throws for a rejection, and a loop that
// makes such promises would go on for ever. So no function can be called from here on, for
// want of stack.
static void end_time() {
  g_overdue = true;
  JS_SetMaxStackSize(g_rt, 1);
}

// The engine asks this after every 10,000 calls and loop turns of a script, or steps of a
// regular expression, and ends what is running on a true answer.
static int is_overdue(JSRuntime *, void *) {
  if (g_call_depth == 0) {
    Serial.println("[js] BUG: script was started outside of a JsvmScriptCall, where it has no time. Stopped");
    return 1;
  }
  if (g_watch) g_watch();
  if (jsvm_uptime_ms() < g_deadline) return 0;
  end_time();
  return 1;
}

// A script that spends its time in native functions gets to those 10,000 far too late: 10,000
// times fs.read() is minutes. So the functions that can take long ask jsvm_in_time() before
// they begin, and the allocator hooks look as well, which is where the engine's own come by:
// JSON.parse() of a long text, or a sort. The tick count is the cheaper clock to read, and a
// hook is called often.
static bool native_late() {
  return g_call_depth > 0 && xTaskGetTickCount() - g_began >= g_native_ticks;
}

// A hook cannot throw. With no stack left the script's next call does.
static void end_if_late() {
  if (native_late()) end_time();
}

bool jsvm_in_time(JSContext *ctx) {
  if (!native_late()) return true;
  end_time();
  JS_ThrowInternalError(ctx, "interrupted");
  JSValue error = JS_GetException(ctx);
  JS_SetUncatchableError(ctx, error);
  JS_Throw(ctx, error);
  return false;
}

JsvmScriptCall::JsvmScriptCall(bool ends_script) : ends_script_(ends_script) {
  if (g_call_depth++ == 0) begin_time(kJsvmCallBudgetMs, kJsvmCallBudgetMs);
  allowed_ = !g_script_ended && !g_overdue;
}

JsvmScriptCall::~JsvmScriptCall() {
  if (--g_call_depth > 0) return;
  jsvm_feed_watchdog();
  // A promise keeps the error to itself, and what waited for it never goes on.
  if (g_alloc_failed) {
    Serial.println("[js] the script ran out of memory, and a promise or a catch has the error");
  }
  if (!g_overdue) return;
  g_overdue = false;
  JS_SetMaxStackSize(g_rt, g_script_stack);
  if (!ends_script_) {
    Serial.printf("[js] ERROR: the line did not return for %u ms and was stopped\n", (unsigned)kJsvmCallBudgetMs);
    return;
  }
  g_script_ended = true;
  Serial.printf("[js] ERROR: the script did not return for %u ms and was ended\n", (unsigned)kJsvmCallBudgetMs);
  drop_launch();
}

// ---------------------------------------------------------------- diagnostics

// A value as text for a person to read, as String() makes it: a Symbol has one too. Null with
// an exception pending if it has none. The caller frees it with JS_FreeCString().
static const char *words_of(JSContext *ctx, JSValueConst v) {
  if (!JS_IsSymbol(v)) return JS_ToCString(ctx, v);
  const JSAtom atom = JS_ValueToAtom(ctx, v);
  const char *name = JS_AtomToCString(ctx, atom);
  JS_FreeAtom(ctx, atom);
  if (!name) return nullptr;
  static const char kFormat[] = "Symbol(%s)";
  const size_t room = strlen(name) + sizeof(kFormat);
  char *buf = static_cast<char *>(js_malloc(ctx, room));
  if (buf) snprintf(buf, room, kFormat, name);
  JS_FreeCString(ctx, name);
  if (!buf) return nullptr;
  JSValue text = JS_NewString(ctx, buf);
  js_free(ctx, buf);
  const char *words = JS_ToCString(ctx, text);
  JS_FreeValue(ctx, text);
  return words;
}

static const char kNoWords[] = "(unprintable)";

static void drop_exception(JSContext *ctx) { JS_FreeValue(ctx, JS_GetException(ctx)); }

// An error that is thrown when the time of its call is up, or nearly, has this long to be put
// into words: its text can be a function of the script's, and takes memory from the allocator
// that looks at the time. One whose text goes on for ever keeps the board for no longer.
static const int64_t kErrorTextMs = 250;

// Frees `error`. `rejected` is for one that a promise has, and not a call that threw. Its text
// has the time of the call that says it, together with the others, and no more.
static void report_error(JSValue error, bool rejected) {
  jsvm_feed_watchdog();
  // The functions of the script's that this can call need their stack.
  JS_SetMaxStackSize(g_rt, g_script_stack);
  const int64_t deadline = g_deadline;
  const TickType_t native_ticks = g_native_ticks;
  if (!rejected) {
    const TickType_t so_far = xTaskGetTickCount() - g_began;
    g_deadline = std::max(g_deadline, jsvm_uptime_ms() + kErrorTextMs);
    g_native_ticks = std::max<TickType_t>(g_native_ticks, so_far + pdMS_TO_TICKS(kErrorTextMs));
  }
  const char *msg = words_of(jsvm_ctx, error);
  if (!msg) drop_exception(jsvm_ctx);
  Serial.printf(rejected ? "[js] ERROR: a promise was rejected and nothing handled it: %s\n" : "[js] ERROR: %s\n",
                msg ? msg : kNoWords);
  // Any other error is not what says that the memory ran out.
  if (msg && strstr(msg, "out of memory")) g_alloc_failed = false;
  JS_FreeCString(jsvm_ctx, msg);

  // A thrown null or undefined carries no stack, so the line above is the whole
  // message. Usually that is a script's own `throw null` or a promise rejected
  // with no argument, but it is also how a failure deep enough that the engine
  // could not allocate the Error object to describe it comes out. The heap
  // reading is what tells those apart.
  if (JS_IsNull(error) || JS_IsUndefined(error)) {
    Serial.printf("[js]   (no Error object — a bare throw, or an allocation failure; %u bytes free, largest block %u)\n",
                  heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                  heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
  }
  if (JS_IsObject(error)) {
    JSValue stack = JS_GetPropertyStr(jsvm_ctx, error, "stack");
    if (JS_IsString(stack)) {
      const char *s = JS_ToCString(jsvm_ctx, stack);
      if (s && *s) Serial.printf("%s", s);
      JS_FreeCString(jsvm_ctx, s);
    }
    JS_FreeValue(jsvm_ctx, stack);
    if (JS_HasException(jsvm_ctx)) drop_exception(jsvm_ctx);  // of the getter, or for want of memory
  }
  JS_FreeValue(jsvm_ctx, error);
  // What is left of the call, or of the exit handlers, has the time it had.
  g_deadline = deadline;
  g_native_ticks = native_ticks;
  if (g_overdue) JS_SetMaxStackSize(g_rt, 1);
}

void jsvm_report_exception() { report_error(JS_GetException(jsvm_ctx), false); }

void jsvm_call_reporting(JSValue fn, int argc, JSValueConst *argv) {
  JsvmScriptCall call;
  if (!call.allowed()) return;
  JSValue r = JS_Call(jsvm_ctx, fn, JS_UNDEFINED, argc, argv);
  if (JS_IsException(r)) jsvm_report_exception();
  JS_FreeValue(jsvm_ctx, r);
}

// ---------------------------------------------------------------- rejected promises

// A throw in an async function goes into its promise, and if nothing handles that promise,
// nobody hears of it. The engine tells its host when a promise is rejected with no handler,
// and once more if one comes after all, which is often only a few jobs later. So these are
// kept until the jobs of the pass are through, and said then. A handler that comes in a
// later pass is too late, and the line is not taken back.
//
// The promise is what is kept, since its handler is what one is known by. Only so many are:
// a script can reject thousands in one call, and each can hold an error and its stack.
static const int kRejectionsKept = 32;
static JSValue g_rejected[kRejectionsKept];  // duped, the oldest first
static int g_rejected_count = 0;
static int g_rejected_due = 0;        // how many of them, from the front, are being said now
static uint32_t g_rejected_more = 0;  // how many there was no room for

// How many are said with their reason, each time.
static const int kRejectionsSaid = 5;

// The promise is the caller's to free.
static JSValue rejection_take(int i) {
  const JSValue promise = g_rejected[i];
  g_rejected_count--;
  if (i < g_rejected_due) g_rejected_due--;
  memmove(&g_rejected[i], &g_rejected[i + 1], (g_rejected_count - i) * sizeof(g_rejected[0]));
  return promise;
}

// The engine is in the middle of settling the promise or of adding its handler, so nothing
// here runs script.
static void note_rejection(JSContext *ctx, JSValueConst promise, JSValueConst, bool is_handled, void *) {
  if (!is_handled) {
    if (g_rejected_count < kRejectionsKept) g_rejected[g_rejected_count++] = JS_DupValue(ctx, promise);
    else g_rejected_more++;
    return;
  }
  for (int i = 0; i < g_rejected_count; i++) {
    if (JS_VALUE_GET_PTR(g_rejected[i]) != JS_VALUE_GET_PTR(promise)) continue;
    JS_FreeValue(ctx, rejection_take(i));
    return;
  }
  // One that there was no room for, or one of an earlier pass. Which of the two cannot be
  // told, so beside one of those the count can come out too low.
  if (g_rejected_more > 0) g_rejected_more--;
}

// Inside a JsvmScriptCall, or what stands for one. What the text of one rejects is left for
// the next time, when its jobs have run.
static void say_rejections() {
  uint32_t unlisted = g_rejected_more;
  g_rejected_more = 0;
  g_rejected_due = g_rejected_count;
  for (int said = 0; g_rejected_due > 0 && said < kRejectionsSaid && !g_overdue; said++) {
    JSValue promise = rejection_take(0);
    report_error(JS_PromiseResult(jsvm_ctx, promise), true);
    JS_FreeValue(jsvm_ctx, promise);
  }
  for (; g_rejected_due > 0; unlisted++) JS_FreeValue(jsvm_ctx, rejection_take(0));
  if (unlisted) {
    Serial.printf("[js] rejected promises that nothing handled and that are not listed: %u\n", (unsigned)unlisted);
  }
}

// Those of a script that was ended wait for run_exit_handlers(), which has time of its own.
static void report_rejections() {
  if (g_rejected_count == 0 && g_rejected_more == 0) return;
  JsvmScriptCall call;
  if (call.allowed()) say_rejections();
}

static void drop_rejections() {
  while (g_rejected_count > 0) JS_FreeValue(jsvm_ctx, rejection_take(0));
  g_rejected_more = 0;
}

// ---------------------------------------------------------------- LVGL's memory

// LVGL keeps every widget, style and text in a heap of its own, and draws with what is
// left of it. An allocation that fails there comes back as no error: LVGL runs
// LV_ASSERT_HANDLER, or goes on with a null pointer. So a script is stopped before that,
// while there is still room to draw.
//
// The first LV_MEM_SIZE bytes are LVGL's own, in internal RAM. LV_MEM_POOL_EXPAND_SIZE
// more come from PSRAM, if a board's lv_conf.h gives a size there. LVGL takes the smallest
// free block that is large enough, so PSRAM is used once internal RAM has none.

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_BUILTIN

// All of it, or 0 before the first script.
static size_t g_lvgl_heap = 0;

static size_t lvgl_heap_size() {
  lv_mem_monitor_t mon;
  lv_mem_monitor(&mon);
  return mon.total_size;
}

static void grow_lvgl_heap() {
  g_lvgl_heap = lvgl_heap_size();
#if LV_MEM_POOL_EXPAND_SIZE > 0
  if (g_lvgl_heap > LV_MEM_SIZE) return;  // an earlier script's start did
  void *pool = heap_caps_malloc(LV_MEM_POOL_EXPAND_SIZE, MALLOC_CAP_SPIRAM);
  if (pool) lv_mem_add_pool(pool, LV_MEM_POOL_EXPAND_SIZE);
  else Serial.printf("[js] no PSRAM for LVGL's heap, which stays at %u bytes\n", (unsigned)g_lvgl_heap);
  g_lvgl_heap = lvgl_heap_size();
#endif
}

bool jsvm_lvgl_room(JSContext *ctx, JsvmLvglUse use, size_t bytes) {
  // LVGL's own count of what is taken, since lv_mem_monitor() goes round every block there
  // is, and a script that makes a thousand widgets would have it do so a thousand times.
  const size_t used = LV_GLOBAL_DEFAULT()->tlsf_state.cur_used;
  const size_t kept = g_lvgl_heap / (use == JsvmLvglUse::kMake ? 2 : 4);
  if (used + kept + bytes <= g_lvgl_heap) {
    // A long text needs its bytes in one piece, and so does what LVGL draws a shadow or a
    // rounded corner with. LVGL keeps a few things from one script to the next, and those can
    // lie anywhere.
    if (void *block = lv_malloc(g_lvgl_heap / 8 + bytes)) {
      lv_free(block);
      return true;
    }
  }
  lv_mem_monitor_t mon;
  lv_mem_monitor(&mon);
  JS_ThrowRangeError(ctx, "out of memory for widgets: %u of LVGL's %u bytes are left, which it needs to draw",
                     (unsigned)mon.free_size, (unsigned)g_lvgl_heap);
  return false;
}

#else  // an allocator of the board's own choosing, whose limits are its own

static void grow_lvgl_heap() {}
bool jsvm_lvgl_room(JSContext *, JsvmLvglUse, size_t) { return true; }

#endif

// LVGL goes down into a widget's children by calling itself, to lay them out and to draw them.
// A plain container in another takes some 600 bytes of the task's stack a level, and what is at
// the bottom has to be drawn on what is left.
static const size_t kStackPerLevel = 768;

bool jsvm_nesting_ok(JSContext *ctx, lv_obj_t *parent, size_t levels) {
  const size_t most = g_script_stack / kStackPerLevel;
  for (lv_obj_t *at = parent; at; at = lv_obj_get_parent(at)) levels++;
  if (levels <= most) return true;
  JS_ThrowRangeError(ctx, "too many widgets inside one another: %u is the most", (unsigned)most);
  return false;
}

// What runs, kept in memory that a restart leaves alone, so that the board can tell after a
// crash whose it was. That memory holds anything at all after the power was off, and what
// another build put there after a flash, so a record counts only if its sum is right.
enum : uint32_t { kNothingRuns = 0, kRuns = 0x4A535231, kLvglFailed = 0x4A534C31 };
struct RunRecord {
  uint32_t state;
  char script[128];
  uint32_t sum;
};
RTC_NOINIT_ATTR static RunRecord g_record;

static char g_script_name[sizeof(g_record.script)];

static uint32_t sum_of(const RunRecord &r) {
  uint32_t h = 2166136261u;  // FNV-1a
  for (const char *p = reinterpret_cast<const char *>(&r); p != reinterpret_cast<const char *>(&r.sum); p++) {
    h = (h ^ static_cast<uint8_t>(*p)) * 16777619u;
  }
  return h;
}

static void record(uint32_t state) {
  g_record.state = state;
  memcpy(g_record.script, g_script_name, sizeof(g_record.script));
  g_record.sum = sum_of(g_record);
}

static void script_is_gone() {
  g_script_name[0] = '\0';
  record(kNothingRuns);
  stop_watching();
}

extern "C" void jsvm_lvgl_failed(void) {
  // Nothing in LVGL can be used from here on: it may be in the middle of anything.
  record(kLvglFailed);
  Serial.printf("\n[js] LVGL failed while %s ran, most often for want of memory. Restarting\n",
                g_script_name[0] ? g_script_name : "no script");
  Serial.flush();
  esp_restart();
}

// A drop of the supply is not among them: a weak battery causes that under any script.
static const char *crash_of(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_PANIC: return "the board crashed (panic)";
    case ESP_RST_INT_WDT: return "the board crashed (interrupt watchdog)";
    case ESP_RST_TASK_WDT: return "the board crashed (task watchdog)";
    case ESP_RST_WDT: return "the board crashed (watchdog)";
    case ESP_RST_CPU_LOCKUP: return "the board crashed (CPU lockup)";
    default: return nullptr;
  }
}

const char *jsvm_failed_script(const char **how) {
  static char script[sizeof(g_record.script)];
  const esp_reset_reason_t reason = esp_reset_reason();
  const bool whole = g_record.sum == sum_of(g_record) && g_record.state != kNothingRuns;
  const bool lvgl = g_record.state == kLvglFailed && reason == ESP_RST_SW;
  *how = !whole ? nullptr : lvgl ? "LVGL failed" : crash_of(reason);
  memcpy(script, g_record.script, sizeof(script));
  record(kNothingRuns);  // the boot itself can crash
  return *how && script[0] ? script : nullptr;
}

// For a layer that it has no memory for, LVGL raises no assert: it tries again for ever.
static lv_draw_buf_malloc_cb_t g_draw_buf_malloc = nullptr;

static void *draw_buf_malloc(size_t bytes, lv_color_format_t cf) {
  void *buf = g_draw_buf_malloc(bytes, cf);
  if (!buf) jsvm_lvgl_failed();
  return buf;
}

static void watch_draw_buffers() {
  lv_draw_buf_handlers_t *handlers = lv_draw_buf_get_handlers();
  if (handlers->buf_malloc_cb == draw_buf_malloc) return;
  g_draw_buf_malloc = handlers->buf_malloc_cb;
  handlers->buf_malloc_cb = draw_buf_malloc;
}

// ---------------------------------------------------------------- app switching

// A script cannot tear down the context it is running in, so a launch request
// is parked here and collected by the host from outside the VM.
static char g_pending_launch[kJsvmMaxAppPath + 1];

// The exit handlers are running. What comes next is settled by then, and a request
// left in g_pending_launch would be the next script's.
static bool g_leaving = false;

bool jsvm_request_launch(const char *name) {
  if (strlen(name) >= sizeof(g_pending_launch)) return false;
  if (g_leaving) {
    Serial.printf("[js] sys.launch(\"%s\") does nothing: the script is being left already\n", name);
    return true;
  }
  strcpy(g_pending_launch, name);
  return true;
}

// A script that was ended, or never got going, does not say where to go next.
static void drop_launch() {
  if (g_pending_launch[0] == '\0') return;
  Serial.printf("[js] its sys.launch(\"%s\") is dropped\n", g_pending_launch);
  g_pending_launch[0] = '\0';
}

const char *jsvm_take_pending_launch() {
  if (g_pending_launch[0] == '\0') return nullptr;
  // Hand back a stable copy: the host is about to call jsvm_start(), which
  // reaches jsvm_stop() and would otherwise be reading a buffer we just wiped.
  static char taken[sizeof(g_pending_launch)];
  memcpy(taken, g_pending_launch, sizeof(taken));
  g_pending_launch[0] = '\0';
  return taken;
}

// ---------------------------------------------------------------- console

// A value that has no text, or whose toString() throws, is not what stops an app that only
// wanted to say something, so its error goes no further. The one exception is the error that
// ends the script.
//
// All are converted before anything is printed, because a toString() can print lines of its
// own, and one that the script is ended in would leave half a line.
static JSValue js_console_log(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  // A script that has run out of memory can still say so.
  const char *few[8] = {};
  const char **words = few;
  if (argc > static_cast<int>(std::size(few))) {
    words = static_cast<const char **>(js_mallocz(ctx, argc * sizeof(*words)));
    if (!words) return JS_EXCEPTION;
  }
  bool ended = false;
  for (int i = 0; i < argc && !ended; i++) {
    words[i] = words_of(ctx, argv[i]);
    if (words[i]) continue;
    ended = g_overdue;
    if (!ended) drop_exception(ctx);
  }
  for (int i = 0; i < argc; i++) {
    jsvm_feed_watchdog();
    if (!ended) {
      if (i) Serial.print(' ');
      Serial.print(words[i] ? words[i] : kNoWords);
    }
    JS_FreeCString(ctx, words[i]);
  }
  if (words != few) js_free(ctx, words);
  if (ended) {
    // With the stack taken away it can be one that script could catch.
    JSValue error = JS_GetException(ctx);
    JS_SetUncatchableError(ctx, error);
    return JS_Throw(ctx, error);
  }
  Serial.println();
  return JS_UNDEFINED;
}

// ---------------------------------------------------------------- widget handles

JSValue jsvm_wrap_widget(JSContext *ctx, lv_obj_t *obj) {
  JSValue w = JS_NewObjectClass(ctx, jsvm_widget_class);
  JS_SetOpaque(w, obj);
  lv_obj_add_flag(obj, kJsvmScriptFlag);
  return w;
}

// Writing through a stale handle used to silently succeed and corrupt the heap
// (verified on hardware), the worst failure mode available, so validate on
// every use. lv_obj_is_valid() only compares pointers while walking the screen
// tree and never dereferences the candidate, making it safe on an
// already-freed pointer, and cheap at the object counts a small UI holds.
//
// The class is for the caller who has converted arguments for it since. A widget
// made in the meantime can stand at the address of the one that was deleted.
lv_obj_t *jsvm_arg_widget(JSContext *ctx, JSValueConst v, const lv_obj_class_t *cls) {
  lv_obj_t *obj = static_cast<lv_obj_t *>(JS_GetOpaque2(ctx, v, jsvm_widget_class));
  if (obj == nullptr) return nullptr;  // JS_GetOpaque2 already threw
  if (!lv_obj_is_valid(obj) || (cls && lv_obj_get_class(obj) != cls)) {
    JS_ThrowTypeError(ctx, "widget has been deleted");
    return nullptr;
  }
  return jsvm_in_time(ctx) ? obj : nullptr;
}

const lv_obj_class_t *jsvm_arg_class(JSContext *ctx, JSValueConst v) {
  const lv_obj_t *obj = jsvm_arg_widget(ctx, v);
  return obj ? lv_obj_get_class(obj) : nullptr;
}

// ---------------------------------------------------------------- event bindings

struct EventBinding {
  JSValue fn;      // duped
  JSValue widget;  // duped wrapper, passed as the callback's argument
  lv_event_code_t code;
  EventBinding *next;
};

// One widget's handlers, in the order they were added, behind the single LVGL
// callback registered for it.
//
// lv_event_send() copies the header of the widget's callback array before it calls
// anything, and frees the array through that copy if the widget was deleted
// meanwhile. An lv_obj_add_event_cb() on the widget in between can reallocate the
// array and leave the copy dangling, so .on() must not reach LVGL's array once the
// widget can be mid-dispatch: it appends here instead.
struct EventHub {
  lv_obj_t *obj;
  EventBinding *first, *last;
  int running;   // trampoline calls on the stack for this widget
  bool deleted;  // the widget went during one of them, which then frees the hub
  EventHub *prev, *next;
};
static EventHub *g_hubs = nullptr;  // doubly-linked registry

// The widget that has heard a "press" and not yet its "release", and the finger that
// made it. One is enough: LVGL has a finger on one widget at a time, a board has one touch
// panel, and virtual_touch.cpp takes its own finger away before a person's presses.
static EventHub *g_pressed = nullptr;
static lv_indev_t *g_pressed_by = nullptr;
// Where that finger was last. LVGL may have a new touch on the device, or the device may
// be gone, by the time the "release" is raised.
static lv_point_t g_pressed_at;

static void hub_release(EventHub *hub) {
  if (g_pressed == hub) g_pressed = nullptr;
  if (hub->prev) hub->prev->next = hub->next; else g_hubs = hub->next;
  if (hub->next) hub->next->prev = hub->prev;
  while (EventBinding *b = hub->first) {
    hub->first = b->next;
    JS_FreeValue(jsvm_ctx, b->fn);
    JS_FreeValue(jsvm_ctx, b->widget);
    free(b);
  }
  hub->deleted = true;
  if (hub->running == 0) free(hub);
}

static void call_handler(const EventBinding *b, const lv_point_t *at) {
  // A handler may destroy the very widget it is attached to (any ancestor's
  // .clean(), including lv.screen().clean()), which fires LV_EVENT_DELETE and
  // frees this binding mid-call. Hold both values ourselves for the duration.
  JSValue fn = JS_DupValue(jsvm_ctx, b->fn);
  JSValue widget = JS_DupValue(jsvm_ctx, b->widget);

  // While an input device is dispatching, the handler gets the current touch
  // point: fn(widget, x, y), and a "release" always gets one. Anything else raised
  // outside that gets fn(widget). It is
  // where the finger is, which need not be on this widget: a textarea's "change"
  // comes with the place of the key that typed, and a slider's while the finger
  // has wandered off it.
  if (at) {
    JSValue args[3] = {widget, JS_NewInt32(jsvm_ctx, at->x), JS_NewInt32(jsvm_ctx, at->y)};
    jsvm_call_reporting(fn, 3, args);
    JS_FreeValue(jsvm_ctx, args[1]);
    JS_FreeValue(jsvm_ctx, args[2]);
  } else {
    jsvm_call_reporting(fn, 1, &widget);
  }

  JS_FreeValue(jsvm_ctx, fn);
  JS_FreeValue(jsvm_ctx, widget);
}

// A handler added by one of these waits for the next event. The bindings are freed only
// with the widget, so `b` is good until the hub says otherwise.
static void run_handlers(EventHub *hub, lv_event_code_t code, const lv_point_t *at) {
  const EventBinding *const last = hub->last;
  hub->running++;
  for (const EventBinding *b = hub->first; b; b = b->next) {
    if (b->code == code) call_handler(b, at);
    if (hub->deleted || b == last) break;
  }
  if (--hub->running == 0 && hub->deleted) free(hub);
}

// A script hears one "release" for each "press", when that finger lifts. LVGL sends
// LV_EVENT_RELEASED to whatever widget the finger is on by then, which is the pressed one
// unless a script ended the press or the finger slid off the screen object onto a widget.
// Then LVGL tells the pressed one nothing at that moment, and this does.
static void end_heard_press() {
  EventHub *hub = g_pressed;
  const lv_point_t at = g_pressed_at;
  g_pressed = nullptr;
  run_handlers(hub, LV_EVENT_RELEASED, &at);
}

static void follow_heard_press() {
  if (!g_pressed) return;
  lv_indev_t *in = lv_indev_get_next(nullptr);
  while (in && in != g_pressed_by) in = lv_indev_get_next(in);
  if (in) lv_indev_get_point(in, &g_pressed_at);
  if (!in || in->state == LV_INDEV_STATE_RELEASED) end_heard_press();
}

static void event_trampoline(lv_event_t *e) {
  EventHub *hub = static_cast<EventHub *>(lv_event_get_user_data(e));
  const lv_event_code_t code = lv_event_get_code(e);
  if (code == LV_EVENT_DELETE) {
    hub_release(hub);
    return;
  }
  lv_point_t pt;
  const lv_indev_t *const active = lv_indev_active();
  if (active) lv_indev_get_point(active, &pt);
  // An event of a child that LVGL passes on to this widget is no press on this one.
  const bool own = lv_event_get_target(e) == lv_event_get_current_target(e);
  if (code == LV_EVENT_RELEASED) {
    if (hub == g_pressed) {
      if (active) g_pressed_at = pt;
      end_heard_press();
      return;
    }
    if (own) return;
  }
  // The finger can be down again before jsvm_pump() has seen it up, if a script kept
  // LVGL waiting.
  if (code == LV_EVENT_PRESSED && own && g_pressed) end_heard_press();
  // LVGL raises a widget's "change" while it handles either of these, and a handler for
  // that, or for the "release" above, may have ended the press (end_press() in
  // bindings_lv.cpp), this event with it. One that deleted the widget, and `hub` with it,
  // did as well: LVGL then waits for the finger to lift.
  if (code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) {
    const lv_indev_t *in = lv_event_get_indev(e);
    if (in && in->wait_until_release) return;
  }
  if (code == LV_EVENT_PRESSED && own) {
    g_pressed = hub;
    g_pressed_by = lv_event_get_indev(e);
    if (active) g_pressed_at = pt;
  }
  run_handlers(hub, code, active ? &pt : nullptr);
}

static EventHub *find_hub(lv_obj_t *obj) {
  for (uint32_t i = 0; i < lv_obj_get_event_count(obj); i++) {
    lv_event_dsc_t *dsc = lv_obj_get_event_dsc(obj, i);
    if (lv_event_dsc_get_cb(dsc) == event_trampoline)
      return static_cast<EventHub *>(lv_event_dsc_get_user_data(dsc));
  }
  return nullptr;
}

bool jsvm_prepare_events(lv_obj_t *obj) {
  if (find_hub(obj)) return true;
  EventHub *hub = static_cast<EventHub *>(calloc(1, sizeof(EventHub)));
  if (!hub) return false;
  hub->obj = obj;
  hub->next = g_hubs;
  if (g_hubs) g_hubs->prev = hub;
  g_hubs = hub;
  lv_obj_add_event_cb(obj, event_trampoline, LV_EVENT_ALL, hub);
  return true;
}

bool jsvm_bind_event(JSContext *ctx, lv_obj_t *obj, lv_event_code_t code,
                     JSValueConst fn, JSValueConst widget) {
  if (!jsvm_prepare_events(obj)) return false;
  EventBinding *b = static_cast<EventBinding *>(malloc(sizeof(EventBinding)));
  if (!b) return false;
  b->fn = JS_DupValue(ctx, fn);
  b->widget = JS_DupValue(ctx, widget);
  b->code = code;
  b->next = nullptr;

  EventHub *hub = find_hub(obj);
  if (hub->last) hub->last->next = b; else hub->first = b;
  hub->last = b;
  return true;
}

// ---------------------------------------------------------------- timer bindings

// lv_timer_handler() goes round its timers from the newest to the oldest, and starts over
// after a callback that created or deleted one. The display and the touch panel have the
// oldest timers there are. So script that makes a timer in each call, and is slower than the
// timers it makes, would keep LVGL from ever getting that far. Hence no change that the layer
// makes to the list counts as one while LVGL goes round it, and each timer is called at most
// once in a pass.

// LVGL has worked out the next timer to look at before it calls one, and puts a new one at
// the head, behind it. So going on is safe, and the new timer waits for the next pass.
lv_timer_t *jsvm_lv_timer_create(lv_timer_cb_t cb, uint32_t ms, void *user_data) {
  bool &created = LV_GLOBAL_DEFAULT()->timer_state.timer_created;
  const bool was = created;
  lv_timer_t *t = lv_timer_create(cb, ms, user_data);
  created = was;
  return t;
}

// Deleted while LVGL goes round, which may be about to look at them: paused until the pass is
// over, and linked through their user_data.
static lv_timer_t *g_over = nullptr;

void jsvm_lv_timer_delete(lv_timer_t *t) {
  if (!LV_GLOBAL_DEFAULT()->timer_state.already_running) {
    lv_timer_delete(t);
    return;
  }
  lv_timer_pause(t);
  lv_timer_set_user_data(t, g_over);
  g_over = t;
}

static void delete_timers_over() {
  while (lv_timer_t *t = g_over) {
    g_over = static_cast<lv_timer_t *>(lv_timer_get_user_data(t));
    lv_timer_delete(t);
  }
}

// What a timer handle holds, freed by the handle's finalizer. While its LVGL timer
// exists the C side holds a reference to the handle, so a script need not keep one.
// Once that timer is gone the script's own references decide, and a handle it still
// has can be started again.
struct TimerBinding {
  JSValue fn;     // duped
  JSValue self;   // the handle: a reference is held only while `t` is set
  lv_timer_t *t;  // null once stopped, or fired for the only time
  int32_t ms;
  bool once;
  bool calling;   // fn is running
  bool again;     // while it is: whether the timer goes on afterwards
  uint32_t round; // the one it was last called in, or started in
  TimerBinding *prev, *next;
};
static TimerBinding *g_timers = nullptr;  // those with an LVGL timer

static void timer_trampoline(lv_timer_t *t);

// Many timers that are due at once, or always, could still take a pass of any length. So
// between two looks at the display their callbacks have kTimerShareMs together, plus what
// the last one to begin takes. The rest stay due. Those come first in the next pass: no timer
// is called again before each that was due had its turn, which makes a round.
static const uint32_t kTimerShareMs = 100;
static uint32_t g_round = 0;
static bool g_left_waiting = false;    // a timer has yet to have its turn in this round
static bool g_share_began = false;     // a callback was called in this pass
static uint32_t g_share_since = 0;

static bool has_turn(TimerBinding *b) {
  if (b->round == g_round) return false;
  if (!g_share_began) {
    g_share_began = true;
    g_share_since = millis();
  } else if (millis() - g_share_since >= kTimerShareMs) {
    g_left_waiting = true;
    return false;
  }
  b->round = g_round;
  return true;
}

// Between two passes, after the last of the script that runs there: in jsvm_pump(), or where
// a script starts or ends. What it started by then can have a turn in the next pass.
static void end_timer_pass() {
  delete_timers_over();
  if (!g_left_waiting) g_round++;
  g_left_waiting = g_share_began = false;
}

static void timer_start(TimerBinding *b) {
  JS_DupValue(jsvm_ctx, b->self);
  b->t = jsvm_lv_timer_create(timer_trampoline, b->ms, b);
  b->round = g_round;
  b->prev = nullptr;
  b->next = g_timers;
  if (g_timers) g_timers->prev = b;
  g_timers = b;
}

// May free b, with the last reference to its handle.
static void timer_end(TimerBinding *b) {
  if (b->prev) b->prev->next = b->next; else g_timers = b->next;
  if (b->next) b->next->prev = b->prev;
  jsvm_lv_timer_delete(b->t);
  b->t = nullptr;
  JS_FreeValue(jsvm_ctx, b->self);
}

static void timer_trampoline(lv_timer_t *t) {
  TimerBinding *b = static_cast<TimerBinding *>(lv_timer_get_user_data(t));
  if (!has_turn(b)) {
    lv_timer_ready(t);
    return;
  }
  // The callback may stop its own timer, or start it again. JS_Call only *borrows*
  // func_obj, so the closure must outlive the call (verified: LoadProhibited panic).
  // It does because the timer is ended here, afterwards, and never by the callback.
  // LVGL's repeat count is not used: how soon LVGL deletes a timer that has run out
  // depends on whether another was deleted in the same pass.
  b->calling = true;
  b->again = !b->once;
  jsvm_call_reporting(b->fn, 0, nullptr);
  b->calling = false;
  if (!b->again) timer_end(b);
}

static JSValue js_timer_stop(JSContext *ctx, JSValueConst this_val, int, JSValueConst *) {
  TimerBinding *b = static_cast<TimerBinding *>(JS_GetOpaque(this_val, g_timer_class));
  if (b && b->calling) b->again = false;
  else if (b && b->t) timer_end(b);
  return JS_UNDEFINED;
}

static JSValue js_timer_restart(JSContext *ctx, JSValueConst this_val, int, JSValueConst *) {
  TimerBinding *b = static_cast<TimerBinding *>(JS_GetOpaque(this_val, g_timer_class));
  if (!b) return JS_UNDEFINED;
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  b->again = true;
  if (b->t) {
    lv_timer_reset(b->t);
    return JS_UNDEFINED;
  }
  if (!jsvm_lvgl_room(ctx, JsvmLvglUse::kChange)) return JS_EXCEPTION;
  timer_start(b);
  return JS_UNDEFINED;
}

JSValue jsvm_create_timer(JSContext *ctx, int32_t ms, bool once, JSValueConst fn) {
  if (!jsvm_in_time(ctx) || !jsvm_lvgl_room(ctx, JsvmLvglUse::kMake)) return JS_EXCEPTION;
  JSValue self = JS_NewObjectClass(ctx, g_timer_class);
  if (JS_IsException(self)) return self;
  // From the engine's heap, which is what decides when it collects handles that only
  // their own callbacks refer to.
  TimerBinding *b = static_cast<TimerBinding *>(js_mallocz(ctx, sizeof(TimerBinding)));
  if (!b) {
    JS_FreeValue(ctx, self);
    return JS_EXCEPTION;
  }
  b->fn = JS_DupValue(ctx, fn);
  b->self = self;
  b->ms = ms < 10 ? 10 : ms;  // floor: one that is always due would never let loop() sleep
  b->once = once;
  JS_SetOpaque(self, b);
  timer_start(b);
  return self;
}

static void timer_finalizer(JSRuntime *rt, JSValueConst self) {
  TimerBinding *b = static_cast<TimerBinding *>(JS_GetOpaque(self, g_timer_class));
  if (!b) return;
  JS_FreeValueRT(rt, b->fn);
  js_free_rt(rt, b);
}

// Lets the engine see a callback that refers to its own handle, and collect the two.
static void timer_mark(JSRuntime *rt, JSValueConst self, JS_MarkFunc *mark) {
  TimerBinding *b = static_cast<TimerBinding *>(JS_GetOpaque(self, g_timer_class));
  if (b) JS_MarkValue(rt, b->fn, mark);
}

// ---------------------------------------------------------------- exit handlers

// A script is always left between two passes of loop(), with none of it running, so
// what it has registered here can be called like anything else, while all it made is
// still there. Then comes the rest of jsvm_stop(), and nothing of the script runs again.
struct ExitHandler {
  JSValue fn;  // duped
  int64_t id;  // what the function that removes it goes by
  ExitHandler *next;
};
static ExitHandler *g_exits = nullptr;  // the newest first, which is the order they run in
static int64_t g_last_exit_id = 0;

// How long all of a script's handlers get together, on top of the time of a call that was
// ended just before.
static const int64_t kExitBudgetMs = 2000;

// Takes the handler `at` points at off the list. Its function is the caller's to free.
static JSValue exit_take(ExitHandler **at) {
  ExitHandler *h = *at;
  const JSValue fn = h->fn;
  *at = h->next;
  js_free(jsvm_ctx, h);
  return fn;
}

static void drop_exit_handlers() {
  while (g_exits) JS_FreeValue(jsvm_ctx, exit_take(&g_exits));
}

static JSValue js_exit_remove(JSContext *ctx, JSValueConst, int, JSValueConst *, int, JSValueConst *data) {
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  int64_t id = 0;
  JS_ToInt64(ctx, &id, data[0]);
  for (ExitHandler **at = &g_exits; *at; at = &(*at)->next) {
    if ((*at)->id != id) continue;
    JS_FreeValue(ctx, exit_take(at));
    break;
  }
  return JS_UNDEFINED;
}

JSValue jsvm_on_exit(JSContext *ctx, JSValueConst fn) {
  JSValue id = JS_NewInt64(ctx, ++g_last_exit_id);
  JSValue remove = JS_NewCFunctionData(ctx, js_exit_remove, 0, 0, 1, &id);
  if (JS_IsException(remove)) return remove;
  ExitHandler *h = static_cast<ExitHandler *>(js_malloc(ctx, sizeof(ExitHandler)));
  if (!h) {
    JS_FreeValue(ctx, remove);
    return JS_EXCEPTION;
  }
  h->fn = JS_DupValue(ctx, fn);
  h->id = g_last_exit_id;
  h->next = g_exits;
  g_exits = h;
  return remove;
}

// Each is off the list before it is called, so that none runs twice. One that a handler
// adds is the newest and runs next, in what is left of the time.
//
// No job of this script will run after them, so a promise that is rejected by then stays as
// it is, and is said here, with the last of the time.
static void run_exit_handlers() {
  g_leaving = true;
  g_call_depth++;
  // A handler that saves in several files on a slow card may finish, and one that goes on
  // for ever in native functions may not.
  begin_time(kExitBudgetMs, kJsvmCallBudgetMs);
  while (g_exits && jsvm_uptime_ms() < g_deadline) {
    JSValue fn = exit_take(&g_exits);
    JSValue r = JS_Call(jsvm_ctx, fn, JS_UNDEFINED, 0, nullptr);
    if (JS_IsException(r)) jsvm_report_exception();
    JS_FreeValue(jsvm_ctx, r);
    JS_FreeValue(jsvm_ctx, fn);
  }
  const bool cut_short = g_exits || g_overdue;
  say_rejections();
  g_call_depth--;
  if (cut_short) {
    Serial.printf("[js] the exit handlers had %u ms and were not done: something may not be saved\n",
                  (unsigned)kExitBudgetMs);
  }
  // The text of a rejection can have added more of both.
  drop_exit_handlers();
  drop_rejections();
  g_leaving = false;
}

// ---------------------------------------------------------------- setup / teardown

static const JSClassDef kWidgetClassDef = { "LvWidget", nullptr, nullptr, nullptr, nullptr };
static const JSClassDef kTimerClassDef = { "LvTimer", timer_finalizer, timer_mark, nullptr, nullptr };

static void install_core_globals(JSContext *ctx) {
  JSValue global = JS_GetGlobalObject(ctx);

  // Timer prototype: the class is core's, since core owns the binding it wraps.
  JSValue tproto = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, tproto, "stop", JS_NewCFunction(ctx, js_timer_stop, "stop", 0));
  JS_SetPropertyStr(ctx, tproto, "restart", JS_NewCFunction(ctx, js_timer_restart, "restart", 0));
  JS_SetClassProto(ctx, g_timer_class, tproto);

  // console is core, not part of the optional sys module: a script that cannot
  // print has no way to report anything.
  JSValue console = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, console, "log", JS_NewCFunction(ctx, js_console_log, "log", 1));
  JS_SetPropertyStr(ctx, console, "error", JS_NewCFunction(ctx, js_console_log, "error", 1));
  JS_SetPropertyStr(ctx, global, "console", console);

  JS_FreeValue(ctx, global);
}

bool jsvm_running() { return jsvm_ctx != nullptr; }

static uint8_t g_backlight = kJsvmDefaultBacklight;

void jsvm_set_backlight(uint8_t percent) {
  g_backlight = percent > 100 ? 100 : percent;
  jsvm_host_backlight(g_backlight);
}

uint8_t jsvm_backlight() { return g_backlight; }

void jsvm_print_build() {
  const char *commit = jsvm_build_commit(), *time = jsvm_build_time();
  Serial.printf("[app] firmware %s, built %s, LVGL %d.%d.%d, QuickJS %s\n", commit ? commit : "unknown",
                time ? time : "unknown", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH,
                JS_GetVersion());
}

// The last of a script, or of a start that gets no further, with as much as there is of them.
static void free_vm() {
  if (jsvm_ctx) JS_FreeContext(jsvm_ctx);
  if (g_rt) JS_FreeRuntime(g_rt);
  jsvm_ctx = nullptr;
  g_rt = nullptr;
  g_may_collect = false;
  // Class IDs come from a per-runtime counter; zero them so the next runtime
  // allocates fresh ones instead of reusing another runtime's numbering.
  jsvm_widget_class = 0;
  g_timer_class = 0;
  script_is_gone();
}

// For a start that gets no further than this. Returns false.
static bool no_vm() {
  free_vm();
  return false;
}

bool jsvm_start(const char *src, size_t len, const char *filename) {
  if (g_rt) jsvm_stop();

  grow_lvgl_heap();
  watch_draw_buffers();
  strncpy(g_script_name, filename, sizeof(g_script_name) - 1);
  record(kRuns);
  watch_for_a_hang(g_script_name);

  // Report the pool the VM draws from, since that is what decides whether
  // startup can succeed at all. A bare "failed" here is very hard to act on.
  const uint32_t heap_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  g_alloc_failed = false;
  g_may_collect = false;

  g_rt = JS_NewRuntime2(&kMallocFns, nullptr);
  if (!g_rt) {
    Serial.printf("[js] runtime creation failed (%u bytes free, largest block %u)\n",
                  heap_before, heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    return no_vm();
  }
  const size_t stack = set_stack_limit();
  if (stack == 0) return no_vm();
  JS_SetInterruptHandler(g_rt, is_overdue, nullptr);
  JS_SetHostPromiseRejectionTracker(g_rt, note_rejection, nullptr);
  jsvm_ctx = JS_NewContext(g_rt);
  if (!jsvm_ctx) {
    Serial.printf("[js] context creation failed (%u bytes free at start, %u now, largest block %u)\n",
                  heap_before, heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                  heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    return no_vm();
  }

  JS_NewClassID(g_rt, &jsvm_widget_class);
  JS_NewClassID(g_rt, &g_timer_class);
  // The modules set the prototypes of both, which writes past the engine's table if that has
  // no room for them. It is the first class that the engine makes room for, by half of what it
  // had, and it refuses either only for want of memory.
  if (JS_NewClass(g_rt, jsvm_widget_class, &kWidgetClassDef) == 0) {
    JS_NewClass(g_rt, g_timer_class, &kTimerClassDef);
    // Composition root: the one place that names the modules.
    install_core_globals(jsvm_ctx);
    js_install_lv(jsvm_ctx);
#if JSVM_WITH_SYS
    js_install_sys(jsvm_ctx);
#endif
#if JSVM_WITH_FS
    js_install_fs(jsvm_ctx);
#endif
#if JSVM_WITH_WIFI
    js_install_wifi(jsvm_ctx);
#endif
  }
  // None of them looks whether it got its memory, and the engine has allocations that fail
  // with no error, those of the context among them. The hooks see each, and a script that
  // finds something missing would fail in ways that nobody could explain.
  if (g_alloc_failed) {
    Serial.printf("[js] setting up the VM failed (%u bytes free at start, %u now, largest block %u)\n",
                  heap_before, heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                  heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    return no_vm();
  }
  g_may_collect = true;

  // What the VM cost to stand up, and what a script has left to work with. The
  // second number is the one that decides whether a given script can evaluate,
  // since source text, bytecode and the resulting object graph all coexist.
  Serial.printf("[js] vm ready: %u bytes to start, %u free for scripts, %u of stack\n",
                heap_before - heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)stack);

  const uint32_t t0 = millis();
  bool ok;
  {
    JsvmScriptCall call;
    JSValue r = JS_Eval(jsvm_ctx, src, len, filename, JS_EVAL_TYPE_GLOBAL);
    ok = !JS_IsException(r);
    if (!ok) jsvm_report_exception();
    JS_FreeValue(jsvm_ctx, r);
  }
  // The engine can have caught the error that ended it.
  if (g_script_ended) ok = false;
  if (!ok) {
    drop_launch();
    // It never got going, so there is nothing of a person's to save, and a handler could
    // write defaults over a file that the script threw before it had read.
    drop_exit_handlers();
  }
  end_timer_pass();
  Serial.printf("[js] %s: eval %s in %lu ms\n", filename, ok ? "ok" : "FAILED",
                (unsigned long)(millis() - t0));
  return ok;
}

void jsvm_repl_line(const char *src) {
  if (!jsvm_ctx || g_script_ended) {
    Serial.println("[repl] no VM running");
    return;
  }
  JsvmScriptCall call(false);
  JSValue r = JS_Eval(jsvm_ctx, src, strlen(src), "<repl>", JS_EVAL_TYPE_GLOBAL);
  if (JS_IsException(r)) {
    jsvm_report_exception();
  } else {
    const char *s = words_of(jsvm_ctx, r);
    if (!s) drop_exception(jsvm_ctx);
    Serial.printf("[repl] %s\n", s ? s : kNoWords);
    JS_FreeCString(jsvm_ctx, s);
  }
  JS_FreeValue(jsvm_ctx, r);
}

// All of them have one JsvmScriptCall together. The queue is run until it is empty, and
// nothing is drawn before, so what counts is how long the board waits for all and not how
// short each job is. Stopping early to draw would show what a component has half rendered.
static void run_jobs() {
  if (!JS_IsJobPending(g_rt)) return;
  JsvmScriptCall call;
  if (!call.allowed()) return;
  JSContext *jctx;
  int r = 0;
  // Jobs that each make the next one can all be too short for the engine to ask.
  while (!g_overdue && (r = JS_ExecutePendingJob(g_rt, &jctx)) > 0) {
    if (jsvm_uptime_ms() >= g_deadline && JS_IsJobPending(g_rt)) end_time();
  }
  if (r < 0) jsvm_report_exception();
}

void jsvm_pump() {
  if (!g_rt) return;
  jsvm_feed_watchdog();
  follow_heard_press();
  run_jobs();
  report_rejections();
  jsvm_follow_open_list();  // after the last of the script that could have hidden it
  end_timer_pass();
}

void jsvm_stop() {
  if (!g_rt) return;

  // The last script to run, so it goes before anything it could use, and all it leaves
  // behind goes in what follows.
  run_exit_handlers();

  // Order matters. Anything that can re-enter the VM dies first, so no callback
  // can fire into a half-dismantled world: module state holding callbacks, then
  // JS-driven lv_timers.
#if JSVM_WITH_WIFI
  js_teardown_wifi();
#endif
  js_teardown_lv();
  while (g_timers) timer_end(g_timers);
  end_timer_pass();

  // Deleting the widget tree fires LV_EVENT_DELETE, releasing per-widget
  // bindings while the context is still alive.
  lv_obj_t *screen = lv_screen_active();
  lv_obj_clean(screen);

  // The screen object itself survives that, and lv.screen().set(...) writes
  // local styles and flags straight onto it — a background colour, padding, a
  // disabled scroll. Left in place they would show through the next app
  // wherever it does not set the same thing. Strip them back to what a freshly
  // created screen has: theme styles, and the flags lv_obj's constructor gives
  // a parentless object. A touch has left it focused and hovered as well.
  lv_obj_remove_state(screen, LV_STATE_ANY);
  lv_obj_remove_style_all(screen);
  lv_theme_apply(screen);
  lv_obj_add_flag(screen, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));

  // Whatever remains was bound to the screen object itself, which
  // lv_obj_clean() does not delete. Detach and release it explicitly.
  while (g_hubs) {
    lv_obj_remove_event_cb_with_user_data(g_hubs->obj, event_trampoline, g_hubs);
    hub_release(g_hubs);
  }

  // A finger that is down now belongs to this script. The next one would hear how a press
  // goes on and ends that it never heard begin, since LVGL keeps the finger on the screen
  // object. Only now, when nothing that LVGL raises for it can reach the script.
  for (lv_indev_t *in = lv_indev_get_next(nullptr); in; in = lv_indev_get_next(in)) {
    jsvm_end_press(in);
    // One that has lifted may have thrown the screen object, which LVGL goes on scrolling.
    if (lv_obj_t *thrown = lv_indev_get_scroll_obj(in)) lv_indev_reset(in, thrown);
  }

  g_script_ended = false;
  free_vm();
}
