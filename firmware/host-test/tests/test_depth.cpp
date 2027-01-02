// test_depth.cpp — the JavaScript stack: how it is measured out, how deep a component
// tree gets on it, and what is left when it runs out.
//
// The host's frames are not the board's. They are 64-bit, and their size depends on the
// compiler. So nothing here is in bytes: a stack is measured in calls, the number of times
// that a function can call itself on it. What ties that to the board are the numbers above
// fits() below, which were measured there.
//
// It is two suites. test_depth is built with AddressSanitizer as the others are, and looks
// at what happens where the stack ends. test_depth_levels is the same file with an engine
// and a layer without any sanitizer, and looks at how deep a tree gets. ASan gives every
// local of every function inlined into a C function room of its own with a gap around it,
// which made a frame of 300 bytes one of 3.8 KB, and then C looks as deep as it is not.

#include <lvgl.h>
#include <quickjs.h>

#include <algorithm>
#include <string>

#include "freertos/task.h"
#include "host_test.h"
#include "jsvm_internal.h"

using namespace host_test;

namespace {

// Which of the two suites this is comes from the build, because each compiler has its own way
// to say whether ASan is on, and the wrong half would pass with numbers that mean nothing.
#ifdef DEPTH_LEVELS
constexpr bool kLevels = true;
#else
constexpr bool kLevels = false;
#endif
#if defined(__SANITIZE_ADDRESS__)
constexpr bool kSanitized = true;
#elif defined(__has_feature)
constexpr bool kSanitized = __has_feature(address_sanitizer);
#else
constexpr bool kSanitized = false;
#endif
static_assert(kLevels != kSanitized, "test_depth_levels is the one without a sanitizer, and test_depth the one with ASan");

constexpr size_t kReserve = 10 * 1024;  // jsvm_core.cpp's kStackReserve
constexpr size_t kPlenty = 4 * 1024 * 1024;

JSRuntime *rt() { return JS_GetRuntime(jsvm_ctx); }

std::string read_file(const char *path) {
  std::string out;
  if (FILE *f = fopen(path, "rb")) {
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) out.append(buf, n);
    fclose(f);
  }
  return out;
}

// Evaluates src and returns it as a number, or -1 if it threw.
int eval(const std::string &src) {
  JsvmScriptCall call;
  JSValue r = JS_Eval(jsvm_ctx, src.c_str(), src.size(), "<depth>", JS_EVAL_TYPE_GLOBAL);
  int32_t n = -1;
  if (JS_IsException(r)) JS_FreeValue(jsvm_ctx, JS_GetException(jsvm_ctx));
  else JS_ToInt32(jsvm_ctx, &n, r);
  JS_FreeValue(jsvm_ctx, r);
  return n;
}

// Calls a global function with no arguments. Returns whether it came back without
// throwing. Unlike eval(), it needs no stack for the parser.
bool call_global(const char *name) {
  JsvmScriptCall call;
  JSValue global = JS_GetGlobalObject(jsvm_ctx), fn = JS_GetPropertyStr(jsvm_ctx, global, name);
  JSValue r = JS_Call(jsvm_ctx, fn, JS_UNDEFINED, 0, nullptr);
  const bool ok = !JS_IsException(r);
  if (!ok) JS_FreeValue(jsvm_ctx, JS_GetException(jsvm_ctx));
  JS_FreeValue(jsvm_ctx, r);
  JS_FreeValue(jsvm_ctx, fn);
  JS_FreeValue(jsvm_ctx, global);
  return ok;
}

// Gives scripts `bytes` below the caller, whatever jsvm_start() gave them.
__attribute__((always_inline)) inline void limit(size_t bytes) {
  JS_UpdateStackTop(rt());
  JS_SetMaxStackSize(rt(), bytes);
}

// How many bytes a call takes of a function that only calls itself, and has these variables.
size_t bytes_per_call(const std::string &variables = "") {
  const std::string calls = "(() => { let n = 0; const f = () => { " + variables +
                            " n++; return f() + 1; }; try { f(); } catch {} return n; })()";
  constexpr size_t kBytes = 1024 * 1024;
  limit(kBytes);
  const int few = eval(calls);
  limit(2 * kBytes);
  return kBytes / (eval(calls) - few);
}

// ---------------------------------------------------------------- the limit

const uint8_t *g_deepest;
JSValue js_deep(JSContext *, JSValueConst, int, JSValueConst *) {
  const uint8_t *here = static_cast<uint8_t *>(__builtin_frame_address(0));
  g_deepest = std::min(g_deepest, here);
  return JS_UNDEFINED;
}

// Starts a VM and recurses until it is stopped. Returns how far above the bottom of the
// task's stack C code was called.
size_t closest_call() {
  if (!run_script("")) return 0;
  JSValue global = JS_GetGlobalObject(jsvm_ctx);
  JS_SetPropertyStr(jsvm_ctx, global, "deep", JS_NewCFunction(jsvm_ctx, js_deep, "deep", 0));
  JS_FreeValue(jsvm_ctx, global);
  g_deepest = static_cast<uint8_t *>(__builtin_frame_address(0));
  eval("const f = () => { deep(); return f() + 1; }; try { f(); } catch {} 0");
  jsvm_stop();
  return g_deepest - pxTaskGetStackStart(nullptr);
}

// The same from `down` further down the stack.
__attribute__((noinline)) size_t closest_call_from(size_t down) {
  volatile char *used = static_cast<volatile char *>(__builtin_alloca(down + 1));
  used[0] = 0;
  const size_t at = closest_call();
  used[down] = used[0];
  return at;
}

__attribute__((noinline)) size_t closest_call_from_further_down() {
  volatile char used[60 * 1024];
  used[0] = 0;
  const size_t at = closest_call();
  used[1] = used[0];
  return at;
}

void a_script_gets_the_task_s_stack_less_the_reserve() {
  run_script("");
  const size_t call = bytes_per_call();
  jsvm_stop();

  // Within a call, because the engine checks before it makes one and not in it.
  const auto stops_at_the_reserve = [&](const char *name, size_t at) {
    check((std::string(name) + ": the reserve is left alone").c_str(), at + call >= kReserve);
    check((std::string(name) + ": the rest is used").c_str(), at < kReserve + 2 * call);
  };
  for (const size_t kb : {128, 256, 512}) {
    host_set_task_stack(kb * 1024);
    stops_at_the_reserve(("a task with " + std::to_string(kb) + " KB").c_str(), closest_call());
  }
  host_set_task_stack(256 * 1024);
  stops_at_the_reserve("started from further down", closest_call_from_further_down());

  // Those would let the reserve be a few KB off. Starting from every position within a
  // call, the closest is where the engine's check is, less the frame of what it calls,
  // which is 752 bytes with GCC 13 and 15.
  size_t closest = SIZE_MAX;
  for (size_t down = 0; down < call; down += 64) closest = std::min(closest, closest_call_from(down));
  char name[96];
  snprintf(name, sizeof(name), "the reserve is what it says: %d bytes from it", (int)(closest - kReserve));
  check(name, closest + 1024 >= kReserve && closest <= kReserve);
}

void a_task_with_too_little_stack_is_refused() {
  const size_t base = host_heap_live_bytes();
  size_t mark = host_serial_mark();
  host_set_task_stack(17 * 1024);
  check("too little stack: does not start", !jsvm_start("console.log('ran')", "<test>"));
  check("too little stack: says what to do", host_serial_contains_since(mark, "SET_LOOP_TASK_STACK_SIZE(kJsvmTaskStackBytes)"));
  check("too little stack: runs nothing", !jsvm_running() && !host_serial_contains_since(mark, "ran\n"));
  check_eq("too little stack: leaves nothing", host_heap_live_bytes(), base);

  host_set_task_stack(kHostTaskStackBytes);
  mark = host_serial_mark();
  check("enough stack after that: starts", run_script("console.log('ran')"));
  check("enough stack after that: runs", host_serial_contains_since(mark, "ran\n"));
  jsvm_stop();
}

// ---------------------------------------------------------------- how deep

// Plain calls, those of `f = () => f() + 1`, that a script gets on the board with
// kJsvmTaskStackBytes: what app/depth-probe.js prints as "plain calls while the file is
// evaluated".
constexpr double kBoardCalls = 93;

// A frame of JavaScript is part C and part variables. The variables are twice as large here as
// on the board, and the C part is whatever the compiler makes of it: with GCC 15 twice as
// large too, with GCC 13 one and a half times. So a tree is measured in calls of a function
// that is made up as the runtime's are, which have about twelve variables more than `f`. What
// comes out for a tree differs by less than 2 % between the two, and by 8 % in plain calls. On the board a plain call is 384 bytes and a variable
// 8 of them, so that one of these is 1.25 plain calls, and it gets 76 of them where it gets
// 95 of the others.
const char *const kVariables = "var a, b, c, d, e, g, h, i, j, k, l, m;";
constexpr double kBoardCallBytes = 384, kBoardPlainCalls = (kBoardCallBytes + 12 * 8) / kBoardCallBytes;

// What a tree takes on the board for each call it takes here. It was measured there, with more
// and more plain calls under a mount and under the runtime's flush() until the tree of 30
// levels no longer fitted, which is accurate to about 0.1. In plain calls, as the script that
// tools/depth-slack.mjs writes prints them, and without this factor here:
//
//                                 board    GCC 15   GCC 13
//   components, label, mount      85.96    87.94    87.51
//   components, label, update     87.05    87.06    87.41
//   components, label, fill       88.17    88.17    88.51
//   mixed, label, mount           85.41    87.70    87.21
//   mixed, label, update          83.55    83.97    83.50
//   mixed, label, fill            84.69    85.16    84.61
//   widgets, label, mount         84.82    87.38    86.81
//   widgets, label, update        79.96    80.95    79.70
//   widgets, label, fill          81.20    82.06    80.80
//
// So it is between 2.9 % less than here and 0.5 % more, which is the factor. An update of
// "keyed" takes what its fill does. Otherwise the other things at the bottom are within 0.35 of
// the label, and fragments are as components.
//
// A mount here has JS_Eval() and the code it evaluates under it, which neither the board's
// column nor kBoardCalls counts: 2.3 plain calls with GCC 15 and 2.7 with GCC 13, by how many
// calls a function gets that is evaluated in the same way. Without those a mount would take up
// to 1.3 % more on the board than with GCC 13, which they more than make up for.
constexpr double kBoardFactor = 1.005;

// What has to be left for the tightest tree, in plain calls on the board, so that it is this
// that fails, and not the promise. 2 is a variable more in three functions that are on the
// stack once for each of the 30 levels, or two calls more at the bottom.
constexpr double kMargin = 2;

// The most that the layer's own functions may have on the stack while script runs for a prop
// that they convert, in the same calls: see what_the_layer_has_under_a_conversion(). It is 1.1
// with GCC 15 and 1.15 with GCC 13, and 1.65 and 1.85 with a Props on the stack.
constexpr double kMostOfTheLayer = 1.4;

// Mounts one of the probe's trees, with only `bytes` of stack for the operation asked
// about. Returns whether it fitted.
bool fits(const std::string &tree, const std::string &op, int depth, size_t bytes) {
  const std::string mount = "depthProbe.mount(" + tree + ", '" + op + "', " + std::to_string(depth) + ") ? 1 : 0";
  if (op == "mount") {
    limit(bytes);
    const bool ok = eval(mount) == 1;
    limit(kPlenty);
    return ok;
  }
  limit(kPlenty);
  if (eval(mount) != 1) return false;
  jsvm_pump();
  eval("depthProbe.step(); 0");
  limit(bytes);
  jsvm_pump();
  limit(kPlenty);
  return eval("depthProbe.ok() ? 1 : 0") == 1;
}

// The tightest tree of each kind has to fit at the depth the docs promise.
void every_tree_fits_at_the_promised_depth() {
  run_script("");
  limit(kPlenty);
  eval("globalThis.depthProbeOnly = true; 0");
  eval(read_file(DEPTH_PROBE_PATH) + "; 0");
  const double call = bytes_per_call(kVariables) / kBoardPlainCalls;  // a plain one on the board
  limit(kPlenty);
  const int promised = eval("depthProbe.promised"), trees = eval("depthProbe.shapes.length * depthProbe.bottoms.length");
  check("the probe is there", promised > 0 && trees > 0);

  struct { const char *op; double most; std::string tree; } tightest[] = {{"mount", 0, ""}, {"update", 0, ""}, {"fill", 0, ""}};
  for (int i = 0; i < trees; i++) {
    const std::string at = std::to_string(i);
    const std::string tree = "depthProbe.shapes[" + at + " / depthProbe.bottoms.length | 0], depthProbe.bottoms[" + at + " % depthProbe.bottoms.length]";
    for (auto &t : tightest) {
      const char *op = t.op;
      size_t lo = 0, hi = kPlenty;
      while (hi - lo > 64) {
        const size_t mid = (lo + hi) / 2;
        (fits(tree, op, promised, mid) ? hi : lo) = mid;
      }
      const size_t mark = host_serial_mark();
      eval("console.log([" + tree + "].join(' ')); 0");
      std::string name = host_serial_since(mark);
      name.pop_back();
      const double takes = hi / call * kBoardFactor;
      if (takes > t.most) t.most = takes, t.tree = name;
      char why[96];
      snprintf(why, sizeof(why), "%.2f plain calls on the board, of %.0f", takes, kBoardCalls);
      name += std::string(", ") + op + ", " + std::to_string(promised) + " deep: " + why;
      check(name.c_str(), takes <= kBoardCalls);
    }
  }
  for (const auto &t : tightest) {
    char name[160];
    snprintf(name, sizeof(name), "STACK LEFT %s: %.2f of %.0f plain calls, with %s, and no less than %.1f",
             t.op, kBoardCalls - t.most, kBoardCalls, t.tree.c_str(), kMargin);
    check(name, t.most > 0 && kBoardCalls - t.most >= kMargin);
  }
  jsvm_stop();
}

// How far down the stack script got when it was called from a conversion, in any maker and any
// .set(), beyond where the engine's own String() calls it for the same value: what the layer
// itself has there. The value is what guard() of the runtime sends, a proxy whose entries are
// proxies. A new prop should not show here, and a Props on the stack would.
void what_the_layer_has_under_a_conversion() {
  run_script("");
  const double call = bytes_per_call(kVariables) / kBoardPlainCalls;
  limit(kPlenty);
  JSValue global = JS_GetGlobalObject(jsvm_ctx);
  JS_SetPropertyStr(jsvm_ctx, global, "deep", JS_NewCFunction(jsvm_ctx, js_deep, "deep", 0));
  JS_FreeValue(jsvm_ctx, global);
  const int makers = eval(R"JS(
    globalThis.sent = new Proxy({}, { get: (_, k) => {
      deep();
      return k === Symbol.toPrimitive ? () => { deep(); return 1; } : k === "length" ? 1 : sent;
    } });
    globalThis.makers = Object.keys(lv).filter(name => {
      try { return name !== "screen" && typeof lv[name](lv.screen(), {}).set === "function"; } catch { return false; }
    });
    makers.length)JS");
  int threw = 0;
  const auto reach = [&](const std::string &what) {
    g_deepest = static_cast<uint8_t *>(__builtin_frame_address(0));
    if (eval("(() => { const w = lv.obj(lv.screen()); " + what + "; w.delete(); return 0; })()") != 0) threw++;
    return g_deepest;
  };
  const uint8_t *const engine = reach("String(sent)");
  ptrdiff_t most = 0;
  std::string where;
  for (int i = 0; i < makers; i++) {
    const std::string maker = "lv[makers[" + std::to_string(i) + "]](lv.screen()";
    for (const char *const ending : {", sent)", ").set(sent)"}) {
      const ptrdiff_t here = engine - reach(maker + ending);
      if (here <= most) continue;
      most = here;
      const size_t mark = host_serial_mark();
      eval("console.log(makers[" + std::to_string(i) + "]); 0");
      where = host_serial_since(mark);
      where.back() = '(';
      where += ending;
    }
  }
  check("a conversion: every maker was tried", makers >= 18 && threw == 0);
  char name[160];
  snprintf(name, sizeof(name), "STACK OF THE LAYER: %.2f plain calls under a conversion, %d bytes here, in %s, and no more than %.1f",
           most / call, (int)most, where.c_str(), kMostOfTheLayer);
  check(name, most > 0 && most / call <= kMostOfTheLayer);
  jsvm_stop();
}

// ---------------------------------------------------------------- when it runs out

// The widgets under obj, with the text of the labels, in order.
void dump(const lv_obj_t *obj, std::string &out) {
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
    const lv_obj_t *kid = lv_obj_get_child(obj, i);
    out += lv_obj_check_type(kid, &lv_label_class) ? lv_label_get_text(kid) : "(";
    if (!lv_obj_check_type(kid, &lv_label_class)) dump(kid, out), out += ")";
    out += " ";
  }
}
std::string dump() {
  std::string out;
  dump(lv_screen_active(), out);
  return out;
}

// A tree with something to clear up in every place: a function ref on every widget and
// an effect with a cleanup in every component. `refs` and `effects` are what has been
// set and not cleared. go(1) replaces what is at every level, go(2) grows the
// bottom, go(3) reorders and shrinks, go(4) takes it all away.
const char *const kTree = R"JS(
  globalThis.refs = 0;
  globalThis.effects = 0;
  globalThis.failed = 0;
  console.error = (...a) => { failed++; };
  const { h, render, useState, useEffect, Fragment } = UI;
  const ref = w => { refs += w ? 1 : -1; };
  const text = t => h("label", { key: t, ref: ref.bind(null), text: t });
  function Part({ t, children }) {
    useEffect(() => { effects++; return () => { effects--; }; }, []);
    return [text(t), h("obj", { key: "box", ref: ref.bind(null) }, children)];
  }
  function App() {
    const [step, set] = useState(first);
    globalThis.go = set;
    if (step === 4) return null;
    let t = step === 2 ? h(Part, { t: "grown" }, text("deeper")) : text("leaf" + step);
    for (let i = 0; i < 4; i++) {
      const row = [text("a" + i), h(Fragment, { key: "f" }, t), h(Part, { t: step === 1 ? "p" + i : "q" + i, key: step === 1 ? "x" : "y" }), text("b" + i)];
      if (step === 3) { row.reverse(); row.pop(); }
      t = h(Part, { t: "c" + i }, row);
    }
    return t;
  }
  function Other() { globalThis.other = useState(0)[1]; return null; }
  globalThis.mount = () => { try { globalThis.root = render([h(App), h(Other)]); return 1; } catch (e) { return 0; } };
  globalThis.write = () => go(1);
  globalThis.update = () => root.update([h(App), h(Other)]);
  globalThis.drop = () => root.unmount();
  globalThis.replace = () => { root = render([h(App), h(Other)]); };
  0
)JS";

// Whatever the stack runs out in the middle of, what is on the screen is what the
// runtime thinks is there: a mount that fails leaves nothing, and a render that fails
// leaves a tree that the next one can bring up to date.
void a_render_that_runs_out_of_stack_leaves_a_tree_to_go_on_from() {
  run_script("");
  limit(kPlenty);
  eval("globalThis.UI = (() => {" + read_file(UI_RUNTIME_PATH) + "\nreturn UI; })(); 0");
  const size_t call = bytes_per_call();
  limit(kPlenty);
  eval(std::string("globalThis.first = 0; 0"));
  eval(kTree);

  // What each step looks like when nothing goes wrong.
  std::string want[5];
  int refs[5], effects[5];
  for (int step = 0; step < 5; step++) {
    eval("first = " + std::to_string(step) + "; mount()");
    jsvm_pump();
    want[step] = dump();
    refs[step] = eval("refs");
    effects[step] = eval("effects");
    eval("root.unmount(); 0");
  }
  check("runs out: the tree has something in it", want[0].size() > 60 && refs[0] > 10 && effects[0] > 5);
  check("runs out: and nothing left over", eval("refs") == 0 && eval("effects") == 0 && dump().empty());

  int mounts_failed = 0, renders_failed[5] = {};
  std::string wrong;
  const auto expect = [&](int step, const std::string &when) {
    if (dump() != want[step] || eval("refs") != refs[step] || eval("effects") != effects[step])
      wrong = when + ": " + std::to_string(eval("refs")) + " refs, " + std::to_string(eval("effects")) + " effects, " + dump();
  };

  // Up to enough for all of the tree, in steps far smaller than a frame, so that the
  // stack ends at every call that is on the way. A script can call render() with next to
  // nothing left. flush() is only ever called from the bottom of the stack, so there it
  // starts from enough to run an effect.
  const size_t enough = call * 60, by = call / 24, flushes = call * 12;
  for (size_t bytes = call; bytes < enough && wrong.empty(); bytes += by) {
    const std::string with = std::to_string(bytes / call) + " calls' worth";
    eval("first = 0; 0");
    limit(bytes);
    const int mounted = eval("mount()");
    limit(kPlenty);
    if (mounted != 1) {
      mounts_failed++;
      if (!dump().empty() || eval("refs") != 0 || eval("effects") != 0)
        wrong = "mount with " + with + ": " + dump();
    } else {
      jsvm_pump();
      expect(0, "mount with " + with);
      eval("root.unmount(); 0");
    }

    for (int step = 1; step < 5 && bytes >= flushes && wrong.empty(); step++) {
      eval("first = 0; mount()");
      jsvm_pump();
      eval("failed = 0; go(" + std::to_string(step) + "); 0");
      limit(bytes);
      jsvm_pump();
      limit(kPlenty);
      const std::string when = "step " + std::to_string(step) + " with " + with;
      if (eval("failed") > 0) {
        renders_failed[step]++;
        eval("go(0); 0");
        jsvm_pump();
        expect(0, when + ", then back");
        eval("go(" + std::to_string(step) + "); 0");
        jsvm_pump();
      }
      expect(step, when);
      eval("root.unmount(); 0");
      if (wrong.empty() && (eval("refs") != 0 || eval("effects") != 0 || !dump().empty())) wrong = when + ", then unmounted";
    }
  }
  // A state write that throws can be made again, and does not keep later ones from
  // rendering, whether or not a flush was already on its way.
  int writes_failed[2] = {};
  for (int queued = 0; queued < 2; queued++) {
    for (size_t bytes = by; bytes < flushes && wrong.empty(); bytes += by) {
      eval("first = 0; mount()");
      jsvm_pump();
      if (queued) eval("other(n => n + 1); 0");
      limit(bytes);
      const bool written = call_global("write");
      limit(kPlenty);
      const std::string when = std::string("a write ") + (queued ? "after another's " : "") + "with " + std::to_string(bytes) + " bytes";
      if (!written) {
        writes_failed[queued]++;
        call_global("write");
      }
      jsvm_pump();
      expect(1, when + (written ? "" : ", then again"));
      eval("go(2); 0");
      jsvm_pump();
      if (wrong.empty()) expect(2, when + ", then another");
      eval("root.unmount(); 0");
    }
  }
  check("runs out: the writes did", writes_failed[0] > 20 && writes_failed[1] > 20);

  // Nor does an .update() that throws leave anything behind that later renders trip on.
  int updates_failed = 0;
  for (size_t bytes = by; bytes < enough && wrong.empty(); bytes += by) {
    eval("first = 0; mount()");
    jsvm_pump();
    limit(bytes);
    if (!call_global("update")) updates_failed++;
    limit(kPlenty);
    const std::string when = "an update with " + std::to_string(bytes) + " bytes";
    expect(0, when);
    call_global("write");
    jsvm_pump();
    if (wrong.empty()) expect(1, when + ", then a write");
    eval("root.unmount(); 0");
  }
  check("runs out: the updates did", updates_failed > 100);

  // An unmount that throws has taken nothing down, and can be made again.
  int unmounts_failed = 0;
  for (size_t bytes = by; bytes < call * 20 && wrong.empty(); bytes += by) {
    eval("first = 0; mount()");
    jsvm_pump();
    limit(bytes);
    const bool gone = call_global("drop");
    limit(kPlenty);
    const std::string when = "an unmount with " + std::to_string(bytes) + " bytes";
    if (!gone) {
      unmounts_failed++;
      expect(0, when);
      call_global("drop");
    }
    if (wrong.empty() && (eval("refs") != 0 || eval("effects") != 0 || !dump().empty())) wrong = when + ": " + dump();
  }
  check("runs out: the unmounts did", unmounts_failed > 20);

  // A render() in place of another tree has taken all of that one down or none of it.
  int kept = 0, emptied = 0;
  for (size_t bytes = by; bytes < enough && wrong.empty(); bytes += by) {
    eval("first = 0; mount()");
    jsvm_pump();
    limit(bytes);
    const bool replaced = call_global("replace");
    limit(kPlenty);
    const std::string when = "a second render() with " + std::to_string(bytes) + " bytes";
    if (!replaced) {
      const bool empty = dump().empty() && eval("refs") == 0 && eval("effects") == 0;
      (empty ? emptied : kept)++;
      if (!empty) expect(0, when);
      eval("mount()");
    }
    jsvm_pump();
    if (wrong.empty()) expect(0, when + (replaced ? "" : ", then again"));
    eval("root.unmount(); 0");
    if (wrong.empty() && (eval("refs") != 0 || eval("effects") != 0 || !dump().empty())) wrong = when + ", then unmounted";
  }
  check("runs out: the second renders did, before the old tree went and after", kept > 20 && emptied > 100);
  if (wrong.empty()) ok("runs out: at every point, the next render has it right");
  else bad("runs out: at every point, the next render has it right", wrong);
  check("runs out: the mounts did", mounts_failed > 100);
  for (int step = 1; step < 4; step++)  // taking it all away needs no more than an effect does
    check(("runs out: the renders of step " + std::to_string(step) + " did").c_str(), renders_failed[step] > 40);
  jsvm_stop();
}

}  // namespace

int main() {
  host_lvgl_begin();
  if (kLevels) {
    every_tree_fits_at_the_promised_depth();
    what_the_layer_has_under_a_conversion();
  } else {
    a_script_gets_the_task_s_stack_less_the_reserve();
    a_task_with_too_little_stack_is_refused();
    a_render_that_runs_out_of_stack_leaves_a_tree_to_go_on_from();
  }
  host_lvgl_end();
  return report(kLevels ? "test_depth_levels" : "test_depth");
}
