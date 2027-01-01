// test_reentrancy.cpp — script that runs while a binding converts its arguments.
//
// A getter on a props object, the toString() or valueOf() of a value, and the
// Error.prepareStackTrace() of a conversion that fails all run in the middle of a
// binding's own work, and may delete the widget it is working on.
//
// The cases are generated in JavaScript: every key a widget reads, found by handing
// it a Proxy, so that a prop added later is covered without touching this file, in
// every form that runs script, with everything that script can do. ASan is what
// notices a binding still using the widget. The rest is checked by the script.

#include "host_test.h"

#include "jsvm_internal.h"
#include "stubs/FS.h"

using namespace host_test;

namespace {

fs::FS g_sd;

const char *kMatrix = R"JS(
const NEXT = "/next.js";
let box, w, acted, act;

// What the script run by a conversion does, once. `end` is how the call must then
// come out for a call on w.
const ACTIONS = [
  { name: "deletes the widget", run: () => w.delete(), end: "gone", needsWidget: true },
  { name: "deletes the parent", run: () => box.delete(), end: "gone" },
  { name: "cleans the parent", run: () => box.clean(), end: "gone", needsWidget: true },
  { name: "cleans the screen", run: () => lv.screen().clean(), end: "gone" },
  { name: "launches an app", run: () => { sys.launch(NEXT); }, end: "ok", launches: true },
  { name: "collects garbage", run: () => { litter(); sys.gc(); }, end: "ok" },
  { name: "throws", run: () => { throw new Error("hostile"); }, end: "threw" },
];
// Something for a collection to find: cycles, one of them through a timer's handle.
const litter = () => {
  for (let i = 0; i < 5; i++) { const o = {}; o.o = [o]; }
  const t = lv.timer(50, () => t);
  t.stop();
};
const hit = () => { if (!acted) { acted = true; act.run(); } };

// An object whose conversion to a string or a number runs hit().
const hostile = v => ({ toString() { hit(); return String(v); }, valueOf() { hit(); return v; } });

// Runs one call and says how it came out.
function outcome(call) {
  try { call(); return "ok"; } catch (e) {
    if (!(e instanceof Error)) return "threw " + String(e);
    return { "widget has been deleted": "gone", "hostile": "threw" }[e.message] || "failed";
  }
}

const VALUES = {
  align: "center", text: "x", bg: "#112233", color: "#112233", borderColor: "#112233",
  seriesColor: "#112233", font: 16, range: [0, 50], angles: [0, 90], divs: [2, 3],
  flex: "row", flexAlign: ["center", "end"], options: ["a", "b"], placeholder: "p",
  duration: 500, sweep: 90, w: 40, h: 40, textAlign: "center", longMode: "clip",
};
const valueOfKey = key => (key in VALUES ? VALUES[key] : 1);

// The props whose value is looked at but never converted, being a flag, a colour or
// a list, and the kinds of widget whose value is a number or text.
const AS_IT_IS = ["bg", "color", "borderColor", "seriesColor", "indicatorColor", "knobColor", "scroll", "hidden",
                  "clickable", "disabled", "trackColor", "knob", "infinite", "password", "oneLine", "flexAlign", "range", "angles",
                  "divs", "options", "fixedDigits"];
const VALUED = ["slider", "bar", "arc", "roller", "dropdown", "tabview", "textarea"];
const isConverted = (kind, key) => (key === "value" ? VALUED.includes(kind) : !AS_IT_IS.includes(key));

// Every way of putting script behind one key: [form, props(), whether it runs].
function forms(kind, key) {
  const v = valueOfKey(key), runs = isConverted(kind, key);
  const out = [
    ["getter", () => ({ get [key]() { hit(); return v; } }), true],
    ["conversion", () => ({ [key]: hostile(v) }), runs],
  ];
  if (runs) out.push(["failed conversion", () => ({ [key]: Symbol("no") }), "fails"]);
  if (Array.isArray(v)) {
    out.push(["getter of the first item", () => ({ [key]: { get 0() { hit(); return v[0]; }, 1: v[1], length: 2 } }), true]);
    out.push(["getter of the second item", () => ({ [key]: { 0: v[0], get 1() { hit(); return v[1]; }, length: 2 } }), true]);
    const itemRuns = key !== "flexAlign";   // which only looks at strings
    out.push(["conversion of the first item", () => ({ [key]: [hostile(v[0]), v[1]] }), itemRuns]);
    out.push(["conversion of the second item", () => ({ [key]: [v[0], hostile(v[1])] }), itemRuns]);
  }
  if (key === "options") {
    out.push(["getter of the length", () => ({ [key]: { 0: "a", get length() { hit(); return 1; } } }), true]);
    out.push(["conversion of the length", () => ({ [key]: { 0: "a", length: hostile(1) } }), true]);
  }
  return out;
}

const cases = [];
const build = kind => {
  lv.screen().clean();
  box = lv.obj(lv.screen(), { w: 200, h: 150 });
  w = kind && lv[kind](box, { w: 50, h: 50 });
  if (kind === "tabview") for (const name of ["a", "b"]) w.addTab(name);   // for a value of 1
};
// Everything a method can change. inspect() is the C++ below.
const state = () => JSON.stringify([w.bounds(), w.value(), inspect(w)]);

// `runs` is false for a value that must not be converted, and "fails" for one that
// cannot be, where the script runs from Error.prepareStackTrace().
function add(name, runs, action, prepare, call, verify) {
  cases.push({ name: `${name}, ${action.name}`, launches: runs && action.launches, run() {
    prepare();
    act = action;
    acted = false;
    if (runs === "fails") Error.prepareStackTrace = () => { hit(); return ""; };
    const came = outcome(call);
    Error.prepareStackTrace = undefined;
    if (acted !== !!runs) return `the script ${acted ? "ran" : "did not run"}`;
    const want = !runs ? "ok" : runs === "fails" ? "failed" : action.end;
    if (came !== want && !(runs === "fails" && came === "threw")) return `came out as ${came}, not ${want}`;
    return verify(came) || "";
  } });
}

function keysRead(give) {
  const seen = new Set();
  give(new Proxy({}, { get(t, k) { seen.add(k); } }));
  return [...seen];
}

const KINDS = ["obj", "button", "label", "slider", "switch", "arc", "list", "chart", "tabview",
               "textarea", "keyboard", "bar", "checkbox", "roller", "dropdown", "spinner", "led", "box"];
build("obj");
const COMMON = keysRead(p => w.set(p));
let keyCount = 0;

for (const kind of KINDS) {
  build(kind);
  const setKeys = keysRead(p => w.set(p));
  const makeKeys = keysRead(p => lv[kind](box, p));
  for (const key of makeKeys) {
    // What every widget reads in the same way is tried on one of them.
    if (kind !== "obj" && COMMON.includes(key) && !["value", "text", "range", "color"].includes(key)) continue;
    keyCount++;
    // A second prop, to see whether the rest of the object was applied.
    const mark = key === "h" ? { w: 71 } : { h: 71 };
    const marked = props => Object.defineProperties(props, Object.getOwnPropertyDescriptors(mark));

    for (const [form, props, runs] of forms(kind, key)) {
      for (const action of ACTIONS) {
        let before;
        if (setKeys.includes(key)) {
          add(`${kind}.set, ${form} of ${key}`, runs, action, () => { build(kind); before = state(); },
              () => w.set(marked(props())), came => {
            if (came === "ok") return state() === before && "the other prop was not applied";
            if (action.end !== "gone") return state() !== before && "the widget changed";
          });
        }
        if (action.needsWidget) continue;
        let made;
        add(`lv.${kind}, ${form} of ${key}`, runs, action, () => { build(null); made = null; },
            () => { made = lv[kind](box, marked(props())); }, came => {
          if (came === "ok") return made.index() !== 0 && "the widget is not in its parent";
          if (action.end !== "gone") return lv.label(box, {}).index() !== 0 && "a widget was left behind";
        });
      }
    }
  }
}

// The methods that convert an argument: [kind, name, call, a good value, whether the
// widget shows that the call was done].
let clicks;
const METHODS = [
  ...VALUED.map(kind => [kind, "value", v => w.value(v), 1, () => String(w.value()) === "1"]),
  ["obj", "on", v => w.on(v, () => clicks++), "click", () => { clicks = 0; click(w); return clicks === 1; }],
  ["list", "add", v => w.add(v), "row", () => inspect(w).lastText === "row"],
  ["tabview", "addTab", v => w.addTab(v), "tab", () => inspect(w).lastText === "tab"],
  ["chart", "push", v => w.push(v), 7, () => inspect(w).points === "7"],
  ["obj", "index", v => w.index(v), 1, () => w.index() === 1],
];
for (const [kind, name, call, good, done] of METHODS) {
  for (const [form, value, runs] of [["conversion", () => hostile(good), true],
                                     ["failed conversion", () => Symbol("no"), "fails"]]) {
    for (const action of ACTIONS) {
      let before;
      add(`${kind}.${name}, ${form}`, runs, action,
          () => { build(kind); lv.obj(box, {}); before = state(); },   // the second is for index() to pass
          () => call(value()), came => {
        if (came === "ok") return (state() === before || !done()) && "the call was not done";
        if (action.end !== "gone") return state() !== before && "the widget changed";
      });
    }
  }
}

// What holds no widget has only to finish, or to pass on what was thrown.
let t;
const FUNCTIONS = [
  ["lv.timer", v => { t = lv.timer(v, () => {}); t.stop(); }, 50],
  ["lv.timer, the options", v => { t = lv.timer(50, () => {}, { get once() { return v.valueOf(); } }); t.stop(); }, true],
  ["lv.textWidth, the text", v => lv.textWidth(v), "11:11"],
  ["lv.textWidth, the font", v => lv.textWidth("11:11", { font: v }), 20],
  ["sys.launch", v => sys.launch(v), NEXT],
  ["sys.pin", v => sys.pin(v), "/a.js"],
  ["fs.read", v => fs.read(v), "/a"],
  ["fs.exists", v => fs.exists(v), "/a"],
  ["fs.remove", v => fs.remove(v), "/a"],
  ["fs.mkdir", v => fs.mkdir(v), "/d"],
  ["fs.list", v => fs.list(v), "/"],
  ["fs.isDir", v => fs.isDir(v), "/a"],
  ["fs.write, the path", v => fs.write(v, "text"), "/a"],
  ["fs.write, the text", v => fs.write("/a", v), "text"],
  ["fs.append, the text", v => fs.append("/a", v), "text"],
  ["fs.size", v => fs.size(v), "/a"],
  ["fs.rename, the first path", v => fs.rename(v, "/b"), "/a"],
  ["fs.rename, the second path", v => fs.rename("/a", v), "/b"],
];
for (const [name, call, good] of FUNCTIONS) {
  for (const action of ACTIONS) {
    const plain = { ...action, end: action.end === "gone" ? "ok" : action.end };
    add(name, true, plain, () => build("obj"), () => call(hostile(good)), () => "");
    cases[cases.length - 1].launches = name === "sys.launch" ? action.end !== "threw" : action.launches;
  }
}

// A binding added later has to be put in one of the lists here, or named as one that
// converts nothing.
const CONVERTS_NOTHING = {
  widget: ["clean", "delete", "bounds", "target", "open", "close", "isOpen"],
  lv: ["screen", "size", "symbol", ...KINDS],
  sys: ["heap", "gc", "battery", "uptime", "time", "timezone", "utcOffset", "fps", "backlight", "info",
        "onExit", "unpin", "pinned"],
  fs: ["available"],
  timer: ["stop", "restart"],
};
build("obj");
const covered = {
  widget: [...METHODS.map(m => m[1]), "set"],
  timer: [],
  ...Object.fromEntries(["lv", "sys", "fs"].map(module =>
    [module, FUNCTIONS.map(f => f[0].split(/[.,]/)).filter(f => f[0] === module).map(f => f[1])])),
};
const surface = { widget: Object.getPrototypeOf(w), lv, sys, fs,
                  timer: Object.getPrototypeOf(lv.timer(20, () => {}, { once: true })) };
const missed = Object.keys(surface).flatMap(module => Object.getOwnPropertyNames(surface[module])
  .filter(name => !covered[module].includes(name) && !CONVERTS_NOTHING[module].includes(name))
  .map(name => module + "." + name));

globalThis.step = i => {
  const c = cases[i];
  console.log(`case=${c.name}`);
  const problem = c.run();
  console.log(`launches=${!!c.launches && !problem.startsWith("the script")}`);
  console.log(`problem=${problem}`);
};
console.log(`keys=${keyCount}`);
console.log(`cases=${cases.length}`);
console.log(`missed=${missed}`);
)JS";

// ---- what a script cannot see of a widget -----------------------------------

// The text of the last label anywhere in obj, and how many widgets there are.
void walk(lv_obj_t *obj, int *count, std::string *last) {
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
    lv_obj_t *child = lv_obj_get_child(obj, i);
    ++*count;
    if (lv_obj_check_type(child, &lv_label_class)) *last = lv_label_get_text(child);
    walk(child, count, last);
  }
}

JSValue js_inspect(JSContext *ctx, JSValueConst, int, JSValueConst *argv) {
  lv_obj_t *obj = jsvm_arg_widget(ctx, argv[0]);
  if (!obj) return JS_EXCEPTION;
  int inside = 0;
  std::string last, points;
  walk(obj, &inside, &last);
  if (lv_obj_check_type(obj, &lv_chart_class)) {
    const int32_t *y = lv_chart_get_series_y_array(obj, lv_chart_get_series_next(obj, nullptr));
    for (uint32_t i = 0; i < lv_chart_get_point_count(obj); i++)
      if (y[i] != LV_CHART_POINT_NONE) points += (points.empty() ? "" : ",") + std::to_string(y[i]);
  }
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "index", JS_NewInt32(ctx, lv_obj_get_index(obj)));
  JS_SetPropertyStr(ctx, o, "handlers", JS_NewInt32(ctx, lv_obj_get_event_count(obj)));
  JS_SetPropertyStr(ctx, o, "inside", JS_NewInt32(ctx, inside));
  JS_SetPropertyStr(ctx, o, "lastText", JS_NewString(ctx, last.c_str()));
  JS_SetPropertyStr(ctx, o, "points", JS_NewString(ctx, points.c_str()));
  return o;
}

JSValue js_click(JSContext *ctx, JSValueConst, int, JSValueConst *argv) {
  lv_obj_t *obj = jsvm_arg_widget(ctx, argv[0]);
  if (!obj) return JS_EXCEPTION;
  lv_obj_send_event(obj, LV_EVENT_CLICKED, nullptr);
  return JS_UNDEFINED;
}

std::string printed_since(size_t mark, const char *key) {
  const std::string got = host_serial_since(mark);
  const std::string want = std::string(key) + "=";
  const size_t at = got.find(want);
  if (at == std::string::npos) return "(not printed)";
  const size_t from = at + want.size();
  return got.substr(from, got.find('\n', from) - from);
}

void run_case(int i) {
  const size_t mark = host_serial_mark();
  jsvm_repl_line(("step(" + std::to_string(i) + ")").c_str());
  // Draws what is left, so a widget half set up would show.
  host_settle();
  const char *launch = jsvm_take_pending_launch();
  const std::string name = "reentrancy: " + printed_since(mark, "case");
  const std::string problem = printed_since(mark, "problem");
  if (!problem.empty()) bad(name.c_str(), problem);
  else if ((launch ? "true" : "false") != printed_since(mark, "launches")) bad(name.c_str(), "wrong launch request");
  else ok(name.c_str());
}

void the_matrix() {
  const size_t base = host_heap_live_bytes();
  const size_t mark = host_serial_mark();
  run_script("");
  JSValue global = JS_GetGlobalObject(jsvm_ctx);
  JS_SetPropertyStr(jsvm_ctx, global, "inspect", JS_NewCFunction(jsvm_ctx, js_inspect, "inspect", 1));
  JS_SetPropertyStr(jsvm_ctx, global, "click", JS_NewCFunction(jsvm_ctx, js_click, "click", 1));
  JS_FreeValue(jsvm_ctx, global);
  jsvm_repl_line(kMatrix);
  const int count = atoi(printed_since(mark, "cases").c_str());
  // Every prop once, and those that differ by kind on each kind.
  check("reentrancy: the props were found", atoi(printed_since(mark, "keys").c_str()) > 100);
  check_printed("reentrancy: every binding has a case", mark, "missed", "");
  for (int i = 0; i < count; i++) run_case(i);
  jsvm_stop();
  host_settle();
  check_eq("reentrancy: the matrix leaks nothing", host_heap_live_bytes(), base);
}

// ---- the cases that are not about a widget that goes ------------------------

// An item is converted once. Measuring the list with one conversion and filling it
// with another would overflow for a toString() that answers differently.
void options_that_change_their_mind() {
  expect_output("reentrancy: an option that grows is converted once", R"JS(
    let calls = 0;
    const item = { toString() { return ++calls === 1 ? "a" : "b".repeat(5000); } };
    const d = lv.dropdown(lv.screen(), { options: [item, "z"], value: 1 });
    console.log("got=" + calls + " " + d.value());
  )JS", "got=1 1");
  expect_output("reentrancy: a list whose length changes meanwhile", R"JS(
    const list = ["a", { toString() { list.length = 0; return "b"; } }, "c"];
    const d = lv.roller(lv.screen(), { options: list, value: 2 });
    console.log("got=" + d.value());
  )JS", "got=2");
  expect_output("reentrancy: a long list", R"JS(
    const d = lv.dropdown(lv.screen(), { options: Array.from({ length: 300 }, (_, i) => "option " + i), value: 299 });
    console.log("got=" + d.value());
  )JS", "got=299");
}

// The same binding on the same widget, from inside itself. The inner call finishes
// first, so the outer one's props are what the widget ends up with.
void a_set_inside_a_set() {
  expect_output("reentrancy: .set() from its own getter", R"JS(
    const s = lv.slider(lv.screen(), { range: [0, 100] });
    let inner;
    s.set({ get pad() { s.set({ value: 10 }); inner = s.value(); return 0; }, value: 20 });
    console.log("got=" + inner + " " + s.value());
  )JS", "got=10 20");
  // The first inner call ends before the second begins, and the outer one has read a part by then.
  expect_output("reentrancy: several calls inside one, and inside those", R"JS(
    const a = lv.label(lv.screen()), b = lv.label(lv.screen());
    const bounds = w => [w.bounds().x, w.bounds().y, w.bounds().w, w.bounds().h].join();
    let made;
    const inner = { w: 11, get h() { b.set({ x: 1, y: 2 }); made = lv.label(lv.screen(), { w: 5, h: 6, x: 7, y: 8 }); return 12; } };
    a.set({ w: 21, get h() { b.set(inner); return 22; }, get x() { b.set({ h: 13 }); return 23; }, y: 24 });
    console.log("got=" + [bounds(a), bounds(b), bounds(made)].join(" "));
  )JS", "got=23,24,21,22 1,2,11,13 7,8,5,6");
  expect_output("reentrancy: .set() that never stops recursing throws", R"JS(
    const o = lv.obj(lv.screen(), { w: 50, h: 50 });
    const props = { h: 60, get pad() { o.set(props); return 0; } };
    let threw = false;
    try { o.set(props); } catch (e) { threw = e instanceof RangeError || /stack/i.test(e.message); }
    const lived = o.set({ w: 80 }) === o;
    console.log("got=" + threw + " " + lived);
  )JS", "got=true true");
}

// A conversion that stops another timer, and two that throw, which make none.
void a_timer_period_that_runs_script() {
  const size_t mark = host_serial_mark();
  check("reentrancy: timer script evaluates", run_script(R"JS(
    let first = 0, second = 0, never = 0;
    const t = lv.timer(20, () => first++);
    lv.timer({ valueOf() { t.stop(); return 20; } }, () => second++);
    try { lv.timer({ valueOf() { throw 1; } }, () => never++); } catch (e) {}
    try { lv.timer(20, () => never++, { get once() { throw 1; } }); } catch (e) {}
    globalThis.report = () => console.log("got=" + first + " " + (second > 0) + " " + never);
  )JS"));
  host_tick(100);
  jsvm_repl_line("report()");
  check_printed("reentrancy: only the timer that was made runs", mark, "got", "0 true 0");
  jsvm_stop();
  host_settle();
}

// Anything that is not a function is refused without being asked what it is, and a Proxy
// of one is a function, whose trap runs at the exit and not before.
void an_exit_handler_that_is_not_plain() {
  const size_t base = host_heap_live_bytes();
  const size_t mark = host_serial_mark();
  check("reentrancy: exit script evaluates", run_script(R"JS(
    let ran = "";
    const hostile = { toString() { ran += "toString "; return ""; }, valueOf() { ran += "valueOf "; return 1; },
                      get [Symbol.toPrimitive]() { ran += "toPrimitive "; } };
    const why = (...args) => { try { sys.onExit(...args); return "taken"; } catch (e) { return e.name + ": " + e.message; } };
    console.log("hostile=" + why(hostile));
    console.log("others=" + [[], [undefined], [null], ["f"], [{ call() {} }]].filter(a => why(...a) === "TypeError: onExit(fn) needs a function").length);
    console.log("proxy=" + why(new Proxy(() => {}, { apply: () => console.log("trap=ran"), get() { ran += "get "; } })));
    console.log("ran=" + ran);
  )JS"));
  check_printed("reentrancy: an object is no exit handler", mark, "hostile", "TypeError: onExit(fn) needs a function");
  check_printed("reentrancy: nor is anything else", mark, "others", "5");
  check_printed("reentrancy: a Proxy of a function is one", mark, "proxy", "taken");
  check_printed("reentrancy: and none of them was asked anything", mark, "ran", "");
  check("reentrancy: the trap waits for the exit", !host_serial_contains_since(mark, "trap="));
  jsvm_stop();
  check_printed("reentrancy: and runs then", mark, "trap", "ran");
  host_settle();
  check_eq("reentrancy: exit handlers leak nothing", host_heap_live_bytes(), base);
}

// sys.gc() where script runs because the layer called it. The layer then goes on to use
// what it holds, some of which only it still refers to: the function and the handle of a
// timer nobody kept, a handler of a widget that is gone, an exit handler off the list.
void a_collection_from_a_callback() {
  const size_t base = host_heap_live_bytes();
  const size_t mark = host_serial_mark();
  check("reentrancy: gc script evaluates", run_script(R"JS(
    const said = [];
    const collect = (what, held) => { for (let i = 0; i < 50; i++) { const o = {}; o.o = o; } sys.gc(); said.push(what + held.n); };
    const make = what => { const held = { n: 1, self: null }; held.self = held; return () => collect(what, held); };
    lv.timer(20, make("once"), { once: true });
    lv.timer(20, make("again"));
    { const f = make("stopped"), t = lv.timer(20, () => { t.stop(); f(); }); }
    { const f = make("restarted"); let n = 0; const t = lv.timer(20, () => { f(); if (!n++) t.restart(); }, { once: true }); }
    const b = lv.button(lv.screen(), { text: "b" });
    const first = make("first"), last = make("last");
    b.on("click", w => { w.delete(); first(); });
    b.on("click", last);
    lv.screen().on("click", make("screen"));
    Promise.resolve().then(make("job"));
    [2, 1].sort((x, y) => { sys.gc(); return x - y; });
    JSON.parse("[1,[2]]", (k, v) => { sys.gc(); return v; });
    sys.onExit(() => console.log("exit=" + said));
    sys.onExit(make("leaving"));
    globalThis.report = () => console.log("got=" + said.splice(0).sort());
  )JS"));
  host_tick(25);
  lv_obj_send_event(lv_obj_get_child(lv_screen_active(), 0), LV_EVENT_CLICKED, nullptr);
  lv_obj_send_event(lv_screen_active(), LV_EVENT_CLICKED, nullptr);
  jsvm_repl_line("report()");
  check_printed("reentrancy: a collection in a callback", mark, "got", "again1,first1,job1,once1,restarted1,screen1,stopped1");
  host_tick(20);
  jsvm_repl_line("report()");
  check_printed("reentrancy: and what was to go on goes on", mark, "got", "again1,restarted1");
  jsvm_stop();
  check_printed("reentrancy: a collection in an exit handler", mark, "exit", "leaving1");
  host_settle();
  check_eq("reentrancy: collections leak nothing", host_heap_live_bytes(), base);
}

// The path is converted before the text is, and the file opened after both.
void a_file_removed_while_it_is_written() {
  expect_output("reentrancy: fs.write whose text removes the file", R"JS(
    fs.write("/f", "old");
    const wrote = fs.write("/f", { toString() { fs.remove("/f"); return "new"; } });
    console.log("got=" + wrote + " " + fs.read("/f"));
  )JS", "got=true new");
}

// The class that holds converted text for a binding lets go of it when read again.
void text_read_twice() {
  const size_t base = host_heap_live_bytes();
  run_script("");
  {
    JSValue one = JS_NewString(jsvm_ctx, "one"), two = JS_NewString(jsvm_ctx, "two");
    JsvmText text;
    check("reentrancy: text is read", text.read(jsvm_ctx, one) && text.read(jsvm_ctx, two));
    check("reentrancy: text read again is the second", strcmp(text.c_str(), "two") == 0);
    JSValue symbol = JS_NewSymbol(jsvm_ctx, "no", false);
    check("reentrancy: text that cannot be read is none", !text.read(jsvm_ctx, symbol) && !text.c_str());
    JS_FreeValue(jsvm_ctx, JS_GetException(jsvm_ctx));
    JS_FreeValue(jsvm_ctx, symbol);
    JS_FreeValue(jsvm_ctx, one);
    JS_FreeValue(jsvm_ctx, two);
  }
  jsvm_stop();
  host_settle();
  check_eq("reentrancy: text read again leaks nothing", host_heap_live_bytes(), base);
}

// Making an object for a script runs a setter that script put on Object.prototype.
void a_setter_on_the_prototype() {
  expect_output("reentrancy: .bounds() whose result deletes the widget", R"JS(
    const o = lv.obj(lv.screen(), { w: 50, h: 50 });
    let ran = false;
    Object.defineProperty(Object.prototype, "x", { configurable: true, set() { if (!ran) { ran = true; o.delete(); } } });
    const b = o.bounds();
    delete Object.prototype.x;
    console.log("got=" + ran + " " + (b.w > 0));
  )JS", "got=true true");
}

}  // namespace

int main() {
  jsvm_set_filesystem(&g_sd, nullptr);
  host_lvgl_begin();

  the_matrix();
  options_that_change_their_mind();
  a_set_inside_a_set();
  a_timer_period_that_runs_script();
  an_exit_handler_that_is_not_plain();
  a_collection_from_a_callback();
  a_file_removed_while_it_is_written();
  a_setter_on_the_prototype();
  text_read_twice();

  host_lvgl_end();
  return report("test_reentrancy");
}
