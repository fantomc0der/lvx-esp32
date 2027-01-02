// test_wifi.cpp — the arguments of fetch() and wifi.save(), when the time is asked for, and
// what every function of every module but `lv` makes of what it is given.
//
// The first two keep state outside the VM, in g_fetch_* and in storage, and converting what
// they are given can run script that reaches the same state. The radio and the HTTP
// client are stubs, so nothing here says anything about a network.

#include "host_test.h"

#include <fstream>
#include <sstream>

#include "jsvm_internal.h"

#include "stubs/Preferences.h"
#include "stubs/WiFi.h"
#include "stubs/esp_sntp.h"

using namespace host_test;

namespace {

void check_text(const std::string &name, const std::string &got, const std::string &want) {
  if (got == want) ok(name.c_str());
  else bad(name.c_str(), "wanted \"" + want + "\", got \"" + got + "\"");
}

void finish() {
  jsvm_stop();
  host_settle();
}

// Runs the worker, then the timer that collects its result, then the promise jobs.
void deliver() {
  host_run_tasks();
  host_tick(100);
}

void a_fetch_answers() {
  const size_t base = host_heap_live_bytes();
  const size_t mark = host_serial_mark();
  check("fetch: script evaluates", run_script(R"JS(
    wifi.save("net", "secret");
    fetch("http://a/").then(r => console.log("got=" + r.status + " " + r.body + " " + Object.keys(r)));
  )JS"));
  check_eq("fetch: one worker is started", g_host_tasks.size(), 1);
  deliver();
  check_printed("fetch: the promise settles", mark, "got", "200 http://a/ status,ok,body");
  finish();
  check_eq("fetch: nothing is leaked", host_heap_live_bytes(), base);
}

// A request that fails rejects the promise, and serial has it if the script does not handle it.
void a_fetch_that_fails() {
  const char kSaid[] = "[js] ERROR: a promise was rejected and nothing handled it: Error: request failed\n";
  const struct { const char *name, *then; bool said; } rows[] = {
    {"with no .catch()", "", true},
    {"with only a .then()", ".then(() => {})", true},
    {"with a .catch()", ".catch(e => console.log('why=' + e.message))", false},
  };
  for (const auto &row : rows) {
    const std::string name = std::string("fetch that fails, ") + row.name;
    const size_t base = host_heap_live_bytes();
    const size_t mark = host_serial_mark();
    check((name + ": evaluates").c_str(), run_script((std::string("wifi.save('net', 'secret'); fetch('http://down/')") + row.then + ";").c_str()));
    deliver();
    check_eq((name + (row.said ? ": is said" : ": is not said")).c_str(), host_serial_contains_since(mark, kSaid), row.said);
    if (!row.said) check_printed((name + ": reaches it").c_str(), mark, "why", "request failed");
    finish();
    check_eq((name + ": leaks nothing").c_str(), host_heap_live_bytes(), base);
  }
}

// The inner call is the one in flight by the time the outer one can start, so the
// outer one is refused the way any second fetch() is.
void a_fetch_from_the_url_of_another() {
  const size_t base = host_heap_live_bytes();
  const size_t mark = host_serial_mark();
  check("fetch: nested script evaluates", run_script(R"JS(
    const url = { toString() {
      fetch("http://inner/").then(r => console.log("inner=" + r.body));
      return "http://outer/";
    } };
    try { fetch(url); console.log("outer=started"); } catch (e) { console.log("outer=" + e.message); }
  )JS"));
  check_printed("fetch: the outer call is refused", mark, "outer", "a fetch is already in flight");
  check_eq("fetch: only the inner worker is started", g_host_tasks.size(), 1);
  deliver();
  check_printed("fetch: the inner one gets its answer", mark, "inner", "http://inner/");
  finish();
  check_eq("fetch: the nested call leaks nothing", host_heap_live_bytes(), base);
}

void a_url_that_throws_or_disconnects() {
  const size_t mark = host_serial_mark();
  check("fetch: hostile-url script evaluates", run_script(R"JS(
    const why = url => { try { fetch(url); return "started"; } catch (e) { return e.message; } };
    console.log("threw=" + why({ toString() { throw new Error("hostile"); } }));
    console.log("offline=" + why({ toString() { wifi.forget(); return "http://a/"; } }));
    wifi.save("net", "secret");
    console.log("after=" + why("http://b/"));
  )JS"));
  check_printed("fetch: what the url throws is passed on", mark, "threw", "hostile");
  check_printed("fetch: a url that disconnects is refused", mark, "offline", "not connected to wifi");
  check_printed("fetch: and the next one starts", mark, "after", "started");
  check_eq("fetch: with the only worker", g_host_tasks.size(), 1);
  deliver();
  finish();
}

// Nothing is left to hear either answer. The module lets go of what it holds, and the
// request goes on alone until its worker is done, as one that was under way does.
void an_exit_handler_that_uses_the_radio() {
  const size_t base = host_heap_live_bytes();
  const size_t mark = host_serial_mark();
  check("exit: radio script evaluates", run_script(R"JS(
    wifi.save("net", "secret");
    sys.onExit(() => {
      fetch("http://late/").then(() => console.log("heard=fetch"));
      wifi.scan(() => console.log("heard=scan"));
      console.log("asked=both");
    });
  )JS"));
  finish();
  check_printed("exit: a handler can start a fetch and a scan", mark, "asked", "both");
  check_eq("exit: the request is under way", g_host_tasks.size(), 1);
  deliver();
  check("exit: and nobody hears of either", !host_serial_contains_since(mark, "heard="));
  // Its answer was thrown away by its own worker.
  check("exit: the next script evaluates", run_script("fetch('http://next/').then(r => console.log('next=' + r.body));"));
  deliver();
  deliver();
  check_printed("exit: and gets its own answer", mark, "next", "http://next/");
  finish();
  check_eq("exit: nothing of them is leaked", host_heap_live_bytes(), base);
}

// The answer can be there before the script goes, or be on its way, or come long after. None
// of its memory may be left for the next script to do without.
void an_answer_that_nobody_collects() {
  const struct { const char *name; void (*leave)(); } rows[] = {
    {"there already", [] { host_run_tasks(); finish(); }},
    {"on its way", [] { host_before_send = finish; host_run_tasks(); }},
    {"handed over while teardown looks for it", [] { host_after_empty_receive = host_run_tasks; finish(); }},
    {"still to come", [] { finish(); host_run_tasks(); }},
  };
  for (const auto &row : rows) {
    const std::string name = std::string("abandoned: an answer that is ") + row.name;
    const size_t base = host_heap_live_bytes();
    check((name + ", script evaluates").c_str(),
          run_script("wifi.save('net', 'secret'); fetch('http://' + 'x'.repeat(400) + '/').then(() => console.log('heard=it'));"));
    const size_t mark = host_serial_mark();
    row.leave();
    check((name + ", is heard by nobody").c_str(), !host_serial_contains_since(mark, "heard="));
    check((name + ", ends with the script").c_str(), !jsvm_running());
    check_eq((name + ", leaves no memory taken").c_str(), host_heap_live_bytes(), base);
    check((name + ", next script evaluates").c_str(), run_script("fetch('http://next/').then(r => console.log('next=' + r.body));"));
    deliver();
    check_printed((name + ", and the next fetch has its own").c_str(), mark, "next", "http://next/");
    finish();
  }
}

// Should an answer be left in the queue for all that, the next script does not get it for
// its own, and it is gone once that one has looked or has been left in its turn.
void an_answer_that_was_left_behind() {
  for (const bool waits : {true, false}) {
    const std::string name = waits ? "left behind: the next script waits: " : "left behind: the next script goes too: ";
    const size_t base = host_heap_live_bytes();
    check((name + "script evaluates").c_str(), run_script("wifi.save('net', 'secret'); fetch('http://old/');"));
    host_run_tasks();
    std::deque<std::vector<uint8_t>> kept;
    kept.swap(g_host_queue->items);
    check_eq((name + "there is an answer").c_str(), kept.size(), 1);
    finish();
    kept.swap(g_host_queue->items);
    const size_t mark = host_serial_mark();
    check((name + "next script evaluates").c_str(), run_script("fetch('http://next/').then(r => console.log('next=' + r.body));"));
    host_run_tasks();
    if (waits) {
      host_tick(200);
      check_printed((name + "it gets its own answer").c_str(), mark, "next", "http://next/");
    }
    finish();
    check_eq((name + "no memory is taken").c_str(), host_heap_live_bytes(), base);
  }
}

// Both hand script their answer from a timer of their own, and script can already run
// while they make it.
void an_answer_that_hangs() {
  struct { const char *name, *body, *want; } const kCases[] = {
      {"a scan's callback", "wifi.scan(() => { console.log('hung=yes'); while (true) {} });", "yes"},
      {"a setter that sees the answer to a fetch",
       "Object.defineProperty(Object.prototype, 'status', { set() { console.log('hung=yes'); while (true) {} } });\n"
       "fetch('http://a/').then(() => console.log('hung=settled'));", "yes"},
      {"a setter that sees the networks of a scan",
       "Object.defineProperty(Object.prototype, 'rssi', { set() { console.log('hung=yes'); while (true) {} } });\n"
       "wifi.scan(() => console.log('hung=settled'));", "yes"},
      {"what a fetch is followed by", "fetch('http://a/').then(() => { console.log('hung=yes'); while (true) {} });", "yes"},
  };
  for (const auto &c : kCases) {
    const std::string name = std::string("hangs: ") + c.name;
    const size_t base = host_heap_live_bytes();
    const size_t mark = host_serial_mark();
    check((name + ": evaluates").c_str(), run_script((std::string("wifi.save('net', 'secret');\n") + c.body).c_str()));
    host_run_tasks();
    host_clock_run(100);
    host_tick(600);
    host_clock_run(0);
    check_printed(name.c_str(), mark, "hung", c.want);
    check((name + ": ends the script").c_str(), jsvm_script_ended());
    host_tick(600);
    check((name + ": and nothing more is heard").c_str(), !host_serial_contains_since(mark, "hung=settled"));
    finish();
    check_eq((name + ": nothing is leaked").c_str(), host_heap_live_bytes(), base);
  }

  // Both are under way when the script is ended for something else, and arrive before the
  // host has replaced it.
  const size_t mark = host_serial_mark();
  check("answers to a script that was ended: evaluates", run_script(R"JS(
    wifi.save('net', 'secret');
    for (const key of ['rssi', 'status'])
      Object.defineProperty(Object.prototype, key, { set() { console.log('heard=' + key); } });
    wifi.scan(() => console.log('heard=scan'));
    fetch('http://a/').then(() => console.log('heard=fetch'));
    lv.timer(10, () => { while (true) {} });
  )JS"));
  host_clock_run(100);
  host_tick(30);
  host_clock_run(0);
  check("answers to a script that was ended: it is", jsvm_script_ended());
  host_run_tasks();
  host_tick(600);
  check("answers to a script that was ended: it hears of none", !host_serial_contains_since(mark, "heard="));
  finish();
}

const char kEnded[] = "[js] ERROR: the script did not return for 5000 ms and was ended\n";

// The engine looks at the clock after 10,000 calls and turns, which is far too late here.
void a_loop_of_calls_is_ended_in_time() {
  for (const char *call : {"wifi.save('net', 'secret')", "wifi.forget()", "wifi.connect()", "wifi.status()",
                           "wifi.scan(() => {})"}) {
    const std::string name = std::string("loop: ") + call;
    const size_t base = host_heap_live_bytes();
    const size_t mark = host_serial_mark();
    check((name + ": evaluates").c_str(),
          run_script((std::string("lv.timer(20, () => { while (true) { sys.uptime(); ") + call + "; } });").c_str()));
    const int64_t before = jsvm_uptime_ms();
    host_clock_run(100);
    host_tick(40);
    host_clock_run(0);
    const int64_t took = jsvm_uptime_ms() - before;
    check((name + ": is ended").c_str(), jsvm_script_ended() && host_serial_contains_since(mark, kEnded));
    if (took >= 5000 && took < 7500) ok((name + ": after its time and no later").c_str());
    else bad((name + ": after its time and no later").c_str(), std::to_string(took) + " ms");
    finish();
    check_eq((name + ": nothing is leaked").c_str(), host_heap_live_bytes(), base);
  }
}

// Everything the layer gives a script, as [name, function, this]. What is not one of the
// engine's own globals is the firmware's.
const char kEverything[] = R"JS(
const all = [], of = (name, o, self) => {
  for (const k of Object.getOwnPropertyNames(o)) if (typeof o[k] === "function") all.push([name + "." + k, o[k], self]);
};
const globals = Object.getOwnPropertyNames(globalThis);
for (const k of globals.slice(Math.min(...["console", "lv", "sys", "fs"].map(n => globals.indexOf(n))))) {
  if (typeof globalThis[k] === "function") all.push([k, globalThis[k]]);
  else of(k, globalThis[k]);
}
const widget = lv.screen(), timer = lv.timer(1e6, () => {});
of("widget", Object.getPrototypeOf(widget), widget);
of("timer", Object.getPrototypeOf(timer), timer);
all.push(["sys.onExit()", sys.onExit(() => {})]);
// One of these gets each function past what it refuses.
const given = [[], [widget], ["/x", "/x"], [() => {}], [10, () => {}], ["click", () => {}], [1]];
)JS";

constexpr size_t kGiven = 7;

// Calls one of them when the time is up: whether it says so rather than do anything. The
// allocator hooks cannot say so, only the function itself.
bool asks(size_t fn, size_t given) {
  run_script((std::string(kEverything) + "globalThis.probe = [all[" + std::to_string(fn) + "][1], all[" +
              std::to_string(fn) + "][2], ...given[" + std::to_string(given) + "]];").c_str());
  std::string why;
  {
    JSValue error;
    {
      JsvmScriptCall call;
      JSValue global = JS_GetGlobalObject(jsvm_ctx), probe = JS_GetPropertyStr(jsvm_ctx, global, "probe"), v[4];
      for (uint32_t i = 0; i < 4; i++) v[i] = JS_GetPropertyUint32(jsvm_ctx, probe, i);
      const int argc = JS_IsUndefined(v[2]) ? 0 : JS_IsUndefined(v[3]) ? 1 : 2;
      host_clock_advance(6000);
      JS_FreeValue(jsvm_ctx, JS_Call(jsvm_ctx, v[0], v[1], argc, v + 2));
      error = JS_GetException(jsvm_ctx);
      for (JSValue one : v) JS_FreeValue(jsvm_ctx, one);
      JS_FreeValue(jsvm_ctx, probe);
      JS_FreeValue(jsvm_ctx, global);
    }
    JsvmScriptCall call;
    if (const char *text = JS_ToCString(jsvm_ctx, error)) {
      why = text;
      JS_FreeCString(jsvm_ctx, text);
    }
    JS_FreeValue(jsvm_ctx, error);
  }
  finish();
  return why == "InternalError: interrupted";
}

// How often the sources of the layer have `what` in them.
int in_the_sources(const std::string &what) {
  int n = 0;
  for (const char *file : {"jsvm_core.cpp", "bindings_lv.cpp", "bindings_sys.cpp", "bindings_fs.cpp", "bindings_wifi.cpp"}) {
    std::ifstream in(std::string(BINDINGS_PATH) + "/" + file);
    std::stringstream text;
    text << in.rdbuf();
    const std::string source = text.str();
    for (size_t at = source.find(what); at != std::string::npos; at = source.find(what, at + 1)) n++;
  }
  return n;
}

// A function that can take long asks for the time before it begins. Which can is not for a
// test to know, so each that does not ask has its reason here.
void every_function_asks_or_is_fast() {
  static fs::FS sd;
  jsvm_set_filesystem(&sd, nullptr);
  struct { const char *name, *why; bool seen; } fast[] = {
      {"sys.uptime", "reads a counter", false},
      {"sys.time", "reads the clock", false},
      {"sys.utcOffset", "works it out from its arguments", false},
      {"sys.fps", "reads a number that the board keeps", false},
      {"sys.onExit", "puts one entry at the head of a list", false},
      {"sys.pinned", "reads flash once, and RAM from then on", false},
      {"fs.available", "reads two pointers", false},
      {"lv.screen", "makes a handle", false},
      {"lv.size", "makes an object of two numbers", false},
      {"timer.stop", "takes one timer off its lists", false},
  };

  const size_t mark = host_serial_mark();
  run_script((std::string(kEverything) + "console.log('names=' + all.map(a => a[0]).join(' ') + ' .');\n").c_str());
  finish();
  const std::string got = host_serial_since(mark);
  std::istringstream names(got.substr(got.find("names=") + strlen("names=")));
  int made_by_name = 0;
  std::string name;
  for (size_t i = 0; names >> name && name != "."; i++) {
    if (name.rfind("lv.", 0) != 0 || in_the_sources("JS_SetPropertyStr(ctx, lv, \"" + name.substr(3) + "\"")) made_by_name++;
    bool asked = false;
    for (size_t given = 0; given < kGiven && !asked; given++) asked = asks(i, given);
    const char *why = nullptr;
    for (auto &f : fast)
      if (name == f.name) why = f.why, f.seen = true;
    if (asked && why) bad((name + ": asks for the time").c_str(), std::string("so it needs no reason not to: ") + why);
    else check((name + (why ? std::string(": does not ask for the time, since it ") + why : ": asks for the time")).c_str(), asked || why);
  }
  for (const auto &f : fast) check((std::string(f.name) + ": is there").c_str(), f.seen);
  // Or a function on the handle of a new kind, or one that another gives back, is not in kEverything.
  check_eq("every function in the sources was tried", made_by_name,
           in_the_sources("JS_NewCFunction(") + in_the_sources("JS_NewCFunctionData("));
  jsvm_set_filesystem(nullptr, nullptr);
}

// The next scan is under way, and its answer due, before the callback has returned.
void a_scan_after_every_scan() {
  check("scans: evaluates", run_script(R"JS(
    globalThis.scans = 0;
    const again = () => { if (++scans < 200) wifi.scan(again); for (let i = 0; i < 4; i++) sys.uptime(); };
    wifi.scan(again);
  )JS"));
  host_clock_run(100);
  for (int i = 0; i < 10; i++) {
    host_clock_advance(300);
    host_settle();
  }
  host_clock_run(0);
  const size_t mark = host_serial_mark();
  jsvm_repl_line("console.log('scans=' + scans)");
  check_printed("scans: LVGL hears of one a pass", mark, "scans", "10");
  finish();
}

// test_reentrancy does this for the other modules. A function added to this one has
// to be named here, which is the moment to give it a case if it converts anything.
void every_function_is_known() {
  expect_output("wifi: every function has a case or converts nothing", R"JS(
    const COVERED = ["save"], CONVERTS_NOTHING = ["status", "scan", "connect", "forget"];
    const names = Object.getOwnPropertyNames(wifi);
    console.log("missed=" + names.filter(n => !COVERED.includes(n) && !CONVERTS_NOTHING.includes(n)));
  )JS", "missed=");
  // The engine makes its own globals first, so the firmware's are the ones from there on.
  expect_output("wifi: fetch is the only global function", R"JS(
    const all = Object.getOwnPropertyNames(globalThis);
    const first = Math.min(...["console", "lv", "sys", "fs", "wifi", "fetch"].map(n => all.indexOf(n)));
    console.log("globals=" + all.slice(first).sort());
  )JS", "globals=console,fetch,fs,lv,sys,wifi");
}

// What each function of `fs`, `sys`, `wifi` and `console`, and fetch(), converts and in which
// order, what it refuses and with which message, what it returns and what has changed then.
// tools/test-lv-mock.mjs runs this on the fakes too. It is run with storage and without, and
// says whether it made a good many calls, and the first that did not go as its row has it.
//
// It is one script and in this suite because only here are all of them compiled in, so that it
// can fail for any function that no row calls.
//
// Not in it is what only one of the two can show, or what a test has to bring about. A card
// that is full, broken or pulled, flash without a card and a battery that cannot be read are in
// test_modules, as are the values of sys.time(), sys.timezone() and sys.utcOffset(). The time
// limits are in every_function_asks_or_is_fast(). A radio that is refused is in
// forgetting_a_network_that_failed(). A worker that has not finished when the next app calls
// fetch() is for the board. What a console prints is kPrinted, since no script can read it.
const char *kModules = R"JS(
const OWN = new Error("thrown by a step"), storage = fs.available();
let log = [], act = () => {}, calls = 0, wrong;
const tried = [];   // the calls, as they are written
// For a row: an argument that says when it is converted, does something then and comes to v,
// a function to give, and one that throws.
const arg = (name, v = "v", does = () => {}) => ({ [Symbol.toPrimitive]() { log.push(name); act(log.length); does(); return v; } });
const hear = () => {}, raise = () => { throw OWN; };

// ---- what is there before a call and after it
const look = dir => fs.list(dir).flatMap(name => fs.isDir(dir + name) ? [dir + name + "/", ...look(dir + name + "/")] : [dir + name + "=" + fs.read(dir + name)]);
const wipe = dir => { for (const name of fs.list(dir)) { if (fs.isDir(dir + name)) wipe(dir + name + "/"); fs.remove(dir + name); } };
function state() {
  const { connected, ssid, ip, rssi, saved, error, attempts } = wifi.status();
  return [...storage ? [...look("/"), ...look("flash:/")] : [], "level=" + sys.backlight(), "zone=" + sys.timezone(), "pin=" + sys.pinned(),
          "net=" + [connected, ssid, ip !== "", rssi < 0, saved, error, attempts]];
}
function reset() {
  if (storage) {
    wipe("/");
    wipe("flash:/");
    for (const dir of ["/d", "/e"]) fs.mkdir(dir);
    for (const [path, text] of [["/d/f", "text"], ["/d/empty", ""], ["flash:/f", "flash"]]) fs.write(path, text);
  }
  sys.backlight(50);
  sys.timezone(null);
  sys.unpin();
  wifi.save("net", "secret");
}
const NET = "-net=true,net,true,true,true,,0 +net=", OFFLINE = NET + "false,,false,false,false,,0";

// ---- a call
function outcome(f) {
  let r;
  try { r = f(fs, sys, wifi, fetch, console, arg, hear, raise); } catch (e) {
    return e === OWN ? "own" : /symbol/i.test(e.message) ? "no Symbol" : e.name + ": " + e.message;
  }
  if (typeof r === "string") return JSON.stringify(r);
  if (typeof r === "function") return "a function";
  if (Array.isArray(r)) return "[" + r.sort() + "]";
  return Object(r) === r ? Object.keys(r).join() : String(r);
}
function check(what, f, want, does = () => {}) {
  reset();
  const before = state();
  [log, act] = [[], does];
  const end = outcome(f);
  act = () => {};
  const after = state(), steps = log.join(" ");
  const changes = [...before.filter(s => !after.includes(s)).map(s => "-" + s), ...after.filter(s => !before.includes(s)).map(s => "+" + s)];
  calls++;
  const got = [steps, end, changes.join(" ")].join(" | ");
  if (got !== want.join(" | ")) wrong ??= what + ": " + got + ", not " + want.join(" | ");
}
// A row: the call as it is written, the steps, what comes of it and what it changes.
function once(code, steps, end, changes = "") {
  tried.push(code);
  const f = new Function("fs", "sys", "wifi", "fetch", "console", "arg", "hear", "raise", "return " + code);
  check(code, f, [steps, end, changes]);
  return f;
}
// The same, and with each step throwing, which changes nothing.
function row(code, steps, end, changes) {
  const f = once(code, steps, end, changes), all = steps.split(" ").filter(Boolean);
  all.forEach((step, i) => check(code + " throws at " + step, f, [all.slice(0, i + 1).join(" "), "own", ""], n => { if (n > i) throw OWN; }));
}

// ---- fs: what is refused before anything is looked at, for each place that takes a path
const WRITE = "write(path, text) needs a path and a text";
const NEEDS = { "fs.read()": "read(path) needs a path", "fs.size()": "size(path) needs a path", "fs.exists()": "exists(path) needs a path",
                "fs.remove()": "remove(path) needs a path", "fs.mkdir()": "mkdir(path) needs a path", "fs.list()": "list(dir) needs a path",
                "fs.isDir()": "isDir(path) needs a path", "fs.write()": WRITE, "fs.write(arg('path', '/n'))": WRITE,
                "fs.append()": "append" + WRITE.slice(5), "fs.append(arg('path', '/n'))": "append" + WRITE.slice(5),
                "fs.rename()": "rename(from, to) needs two paths", "fs.rename(arg('from', '/d/f'))": "rename(from, to) needs two paths" };
for (const code in NEEDS) row(code, "", "TypeError: " + NEEDS[code]);
const NOT_ABSOLUTE = 'TypeError: path must be absolute, e.g. "/apps/clock.js"', NO_STORAGE = "TypeError: no filesystem mounted for that path";
const CUT = "TypeError: path has a control character in it, and the filesystem would end it there", LONG = "TypeError: path is too long, and the filesystem would cut it";
const UPLOAD = "TypeError: names ending in .upload-new and .upload-over are the firmware's, which removes such files when it starts";
// With P for the path: what it gives when nothing is there, the step before P and the one after
// it, and whether something is to be put at P.
for (const [call, nothing, before, after, puts] of [
  ["fs.read(P)", "null", "", ""], ["fs.size(P)", "null", "", ""], ["fs.exists(P)", "false", "", ""], ["fs.remove(P)", "false", "", ""],
  ["fs.list(P)", "null", "", ""], ["fs.isDir(P)", "false", "", ""], ["fs.mkdir(P)", "false", "", "", true],
  ["fs.write(P, arg('text', 't'))", "false", "", "text", true], ["fs.append(P, arg('text', 't'))", "false", "", "text", true],
  ["fs.rename(P, arg('to', '/n'))", "false", "", "to"], ["fs.rename(arg('from', '/d/f'), P)", "false", "from", "", true],
]) {
  const at = path => call.replace("P", path), steps = (...all) => all.filter(Boolean).join(" ");
  const refused = storage ? NOT_ABSOLUTE : NO_STORAGE;
  if (!storage && before) {   // so the first path is refused already
    for (const path of ["'/n'", "Symbol('/n')", "arg('path', '/n')"]) row(at(path), before, NO_STORAGE);
    continue;
  }
  for (const path of ["undefined", "null", "5", "5n", "true", "({})", "''", "'d/f'", "' /d/f'", "'flash:'", "'flash:d/f'", "'FLASH:/f'", "'\\\\d'", "'d\\tf'", "'\\0/d/f'"])
    row(at(path), before, refused);
  row(at("arg('path', 'd/f')"), steps(before, "path"), refused);
  row(at("Symbol('/d/f')"), before, "no Symbol");
  if (!storage) {
    row(at("arg('path', '/d/f')"), "path", NO_STORAGE);
    for (const path of ["'flash:/x.upload-new'", "'/d/f\\tx'", "'/' + 'x/'.repeat(512)"]) row(at(path), "", NO_STORAGE);
    continue;
  }
  for (const path of ["'/none/f'", "'/d/f/x'", "'/d/f/'  + 'x'", "'/a*b'", "'/a*b/f'", "'/a:b'", "'/a?b'", "'/a\"b'", "'/a<b'", "'/a>b'", "'/a|b'", "'/a\\x7fb'",
                      "'/\\x7fb'", "'/d/\\x7f'", "'/a\\ud800b'", "'/d/.'", "'/d/../n'", "'/...'",
                      // A name has at most 255 units of UTF-16, and a dot at its end is one of them.
                      "'/' + 'x'.repeat(256)", "'/' + 'x'.repeat(255) + '.'", "'/' + '\\u00e9'.repeat(256)", "'/' + '\\u{1f600}'.repeat(128)",
                      // And a path at most 1024 bytes.
                      "'/' + 'x/'.repeat(511) + 'x'", "'flash:/' + 'x/'.repeat(511) + 'x'"])
    row(at(path), steps(before, after), nothing);
  for (const path of ["'/x.upload-new'", "'/x.UPLOAD-over/. '", "'flash:/x.upload-new'"])
    row(at(path), puts ? before : steps(before, after), puts ? UPLOAD : nothing);
  for (const path of ["'/d/f\\tx'", "'/d/f\\n'", "'/d/f\\x01x'", "'/d/f\\x1fx'", "'/d/f\\0x'", "'/d/f\\0'", "'/\\tx'", "'/\\0'", "'/d/\\t'", "'/d\\t/f'", "'flash:/f\\tx'", "'/x\\t.upload-new'"])
    row(at(path), before, CUT);
  row(at("arg('path', '/d/f\\tx')"), steps(before, "path"), CUT);
  for (const path of ["'/' + 'x/'.repeat(512)", "'flash:/' + 'x/'.repeat(512)", "'/' + '\\u00e9/'.repeat(341) + 'x'"]) row(at(path), before, LONG);
  if (!puts) for (const path of ["'/none'", "'/toString'", "'flash:/d'"]) row(at(path), steps(before, after), nothing);
}
row("fs.available(arg('more'))", "", "" + storage);

if (storage) {
  // ---- fs: what it comes to
  for (const args of [
    ["fs.read(arg('path', '/d/f'))", "path", '"text"'],
    ["fs.read('/d/f', arg('more'))", "", '"text"'],
    ["fs.read(['/d/f'])", "", '"text"'],
    ["fs.read('/d/empty')", "", '""'],
    ["fs.read('/d')", "", "null"],
    ["fs.read('/')", "", "null"],
    ["fs.read('flash:/f')", "", '"flash"'],
    ["fs.size(arg('path', '/d/f'))", "path", "4"],
    ["fs.size('/d/empty')", "", "0"],
    ["fs.size('/d')", "", "null"],
    ["fs.exists(arg('path', '/d/f'))", "path", "true"],
    ["fs.exists('/d')", "", "true"],
    ["fs.exists('/')", "", "true"],
    ["fs.exists('flash:/')", "", "true"],
    ["fs.remove(arg('path', '/d/f'))", "path", "true", "-/d/f=text"],
    ["fs.remove('/e')", "", "true", "-/e/"],
    ["fs.remove('/d')", "", "false"],
    ["fs.list(arg('path', '/d'))", "path", "[empty,f]"],
    ["fs.list('/')", "", "[d,e]"],
    ["fs.list('flash:/')", "", "[f]"],
    ["fs.list('/e')", "", "[]"],
    ["fs.list('/d/f')", "", "null"],
    ["fs.isDir(arg('path', '/d'))", "path", "true"],
    ["fs.isDir('/')", "", "true"],
    ["fs.isDir('/d/f')", "", "false"],
    ["fs.mkdir(arg('path', '/n'))", "path", "true", "+/n/"],
    ["fs.mkdir('/toString')", "", "true", "+/toString/"],
    ["fs.mkdir('/d')", "", "true"],
    ["fs.mkdir('/')", "", "true"],
    ["fs.mkdir('/d/f')", "", "false"],
    ["fs.write(arg('path', '/n'), arg('text', 't'))", "path text", "true", "+/n=t"],
    ["fs.write(arg('path', '/d/f'), arg('text', 't'), arg('more'))", "path text", "true", "-/d/f=text +/d/f=t"],
    ["fs.write('flash:/n', '')", "", "true", "+flash:/n="],
    ["fs.write('/d', 't')", "", "false"],
    ["fs.write('/', 't')", "", "false"],
    ["fs.write('/toString', undefined)", "", "true", "+/toString=undefined"],
    ["fs.write('/n', null)", "", "true", "+/n=null"],
    ["fs.write('/n', 5n)", "", "true", "+/n=5"],
    ["fs.write('/n', {})", "", "true", "+/n=[object Object]"],
    ["fs.write('/n', [1, [2]])", "", "true", "+/n=1,2"],
    ["fs.write('/n', 'a\\0b')", "", "true", "+/n=a\0b"],
    ["fs.write('/n', 'a\\ud800b')", "", "true", "+/n=a\ud800b"],
    ["fs.write(arg('path', '/n'), Symbol('t'))", "path", "no Symbol"],
    ["fs.append(arg('path', '/d/f'), arg('text', '+'))", "path text", "true", "-/d/f=text +/d/f=text+"],
    ["fs.append('/n', undefined)", "", "true", "+/n=undefined"],
    ["fs.append('/d/f', 'a\\0b')", "", "true", "-/d/f=text +/d/f=texta\0b"],
    ["fs.append('/toString', '')", "", "true", "+/toString="],
    ["fs.append('/d', 't')", "", "false"],
    ["fs.append(arg('path', '/n'), Symbol('t'))", "path", "no Symbol"],
    ["fs.rename(arg('from', '/d/f'), arg('to', '/n'))", "from to", "true", "-/d/f=text +/n=text"],
    ["fs.rename('/d/f', '/e/f', arg('more'))", "", "true", "-/d/f=text +/e/f=text"],
    ["fs.rename('flash:/f', 'flash:/n')", "", "true", "-flash:/f=flash +flash:/n=flash"],
    ["fs.rename('/d/f', '/d/f')", "", "true"],
    ["fs.rename('/d/f', '/d/empty')", "", "false"],
    ["fs.rename('/d/f', '/e')", "", "false"],
    ["fs.rename('/d/f', '/')", "", "false"],
    ["fs.rename('/e', '/n')", "", "false"],
    ["fs.rename('/d/f', 'flash:/n')", "", "false"],
    ["fs.rename('flash:/f', '/n')", "", "false"],
    // How FAT takes a name.
    ["fs.read('//d\\\\F. ')", "", '"text"'],
    ["fs.size('FLASH:/f'.toLowerCase())", "", "5"],
    ["fs.exists('/D/F')", "", "true"],
    ["fs.list('/D//')", "", "[empty,f]"],
    ["fs.isDir('/d. ')", "", "true"],
    ["fs.remove('/D/F')", "", "true", "-/d/f=text"],
    ["fs.mkdir('/D/N. /')", "", "true", "+/d/N/"],
    ["fs.mkdir('/D')", "", "true"],
    ["fs.write('/D/F', 't')", "", "true", "-/d/f=text +/d/f=t"],
    ["fs.write('/D\\\\N', 't')", "", "true", "+/d/N=t"],
    ["fs.write('/' + 'x'.repeat(255), 't')", "", "true", "+/" + "x".repeat(255) + "=t"],
    // A card lists these three under a short name, "EEEEEE~2", because of their more than 255 bytes.
    ["fs.write('/' + '\\u00e9'.repeat(128), 't')", "", "true", "+/" + "\u00e9".repeat(128) + "=t"],
    ["fs.write('/' + '\\u00e9'.repeat(255), 't')", "", "true", "+/" + "\u00e9".repeat(255) + "=t"],
    ["fs.mkdir('/' + '\\u{1f600}'.repeat(127) + 'x')", "", "true", "+/" + "\u{1f600}".repeat(127) + "x/"],
    ["(fs.write('/d/\\u00e9', 't'), fs.read('/d/\\u00c9'))", "", '"t"', "+/d/\u00e9=t"],
    ["(fs.write('/\\u0436', 't'), fs.append('/\\u0416.', 't'))", "", "true", "+/\u0436=tt"],
    ["(fs.write('/\\u00ff', 't'), fs.exists('/\\u0178'))", "", "true", "+/\u00ff=t"],
    ["(fs.write('/\\u00df', 't'), fs.exists('/\\u1e9e'))", "", "false", "+/\u00df=t"],
    ["(fs.write('/\\u0149', 't'), fs.exists('/\\u02bcn'))", "", "false", "+/\u0149=t"],
    ["(fs.write('/k', 't'), fs.exists('/\\u212a'))", "", "false", "+/k=t"],
    ["(fs.write('/s', 't'), fs.exists('/\\u017f'))", "", "false", "+/s=t"],
    ["fs.append('/d//f.', 't')", "", "true", "-/d/f=text +/d/f=textt"],
    ["fs.rename('/D/F', '/E/N.')", "", "true", "-/d/f=text +/e/N=text"],
    ["fs.rename('/d/f', '/D/F')", "", "true", "-/d/f=text +/d/F=text"],
    ["fs.rename('/d/f', '/E')", "", "false"],
  ]) row(...args);
  // Two names with one short name, which FatFs finds a file by as well. The one that is there
  // stays what it is, whatever is asked of the other.
  const TAKEN = "TypeError: another file or folder there has the same short name, and the filesystem cannot hold both";
  const pairs = all => all.flatMap(([a, b]) => [[a, b], [b, a]]);
  for (const [a, b] of pairs([
    ["cafe.txt", "caf\u00e9.txt"], ["u", "\u00fa"], ["\u00f9", "\u00fa"], ["uber.js", "\u00fcber.js"], ["i", "\u0131"], ["c", "\u00e7"], ["o", "\u00f8"], ["y", "\u00fd"],
    ["x.e", "x.\u00e9"], ["cafeabcd.txt", "caf\u00e9abcd.txt"], ["Cafe", "CAF\u00c9"], ["a-b_c~1", "\u00e1-b_c~1"],
  ])) {
    const made = "fs.write('/" + a + "', 't')", B = "'/" + b + "'", file = "+/" + a + "=t";
    row("(" + made + ", [fs.exists(" + B + "), fs.read(" + B + "), fs.size(" + B + "), fs.list(" + B + "), fs.isDir(" + B + "), fs.remove(" + B + "), fs.rename(" + B + ", '/n')].join())", "", '"false,,,,false,false,false"', file);
    for (const call of ["fs.write(" + B + ", 'n')", "fs.append(" + B + ", 'n')", "fs.mkdir(" + B + ")", "fs.rename('/d/f', " + B + ")", "fs.rename('/none', " + B + ")", "fs.rename('flash:/f', " + B + ")", "fs.rename('/" + a + "/', " + B + ")"])
      row("(" + made + ", " + call + ")", "", TAKEN, file);
    row("(" + made + ", [fs.write(" + B + " + '/', 'n'), fs.rename('/d/f', " + B + " + '/')].join())", "", '"false,false"', file);
    row("(" + made + ", fs.rename('/" + a + "', " + B + "))", "", "true", "+/" + b + "=t");
    const folder = "fs.mkdir('/" + a + "'), fs.write('/" + a + "/f', 't')", files = "+/" + a + "/ +/" + a + "/f=t", below = "'/" + b + "/f'";
    row("(" + folder + ", [fs.exists(" + B + "), fs.isDir(" + B + " + '/'), fs.list(" + B + "), fs.read(" + below + "), fs.write(" + below + ", 'n'), fs.write('/" + b + "/n', 'n'), fs.mkdir('/" + b + "/n'), fs.rename('/d/f', '/" + b + "/n'), fs.remove(" + below + ")].join())",
        "", '"false,false,,,false,false,false,false,false"', files);
    for (const call of ["fs.write(" + B + ", 'n')", "fs.mkdir(" + B + ")", "fs.mkdir(" + B + " + '/')", "fs.rename('/" + a + "', " + B + ")"]) row("(" + folder + ", " + call + ")", "", TAKEN, files);
  }
  // And two that are two: a letter that keeps its accent or is in no short name, and names that
  // lose something else by it, which are looked for by the long name only.
  for (const [a, b] of pairs([
    ["n", "\u00f1"], ["ae", "\u00e6"], ["s", "\u00df"], ["ss", "\u00df"], ["s", "\u0161"], ["zhuk.txt", "\u0436\u0443\u043a.txt"], ["abc", "\u03b1\u03b2\u03b3"], ["cafe-list.txt", "caf\u00e9-list.txt"], ["cafeabcde.txt", "caf\u00e9abcde.txt"],
    ["e.html", "\u00e9.html"], ["ca fe", "ca f\u00e9"], ["ca+e", "ca+\u00e9"], ["e.b.c", "\u00e9.b.c"], [".e", ".\u00e9"], ["a.b", "a.b.c"], ["ab", "a.b"], ["e\u20ac", "\u00e9\u20ac"],
  ])) row("[fs.write('/" + a + "', 't'), fs.write('/" + b + "', 'n'), fs.read('/" + a + "'), fs.remove('/" + b + "')].join()", "", '"true,true,t,true"', "+/" + a + "=t");
  row("[fs.write('/u', 't'), fs.write('flash:/\\u00fa', 'n'), fs.write('/d/\\u00fa', 'n'), fs.remove('/u')].join()", "", '"true,true,true,true"', "+/d/\u00fa=n +flash:/\u00fa=n");

  // A slash at the end: a folder, or nothing. Each after a listing of that folder, since the
  // board's stat() takes what that was the last to see for a file with this path.
  for (const end of ["/", "//", "\\\\", "/\\\\/"]) for (const [call, folder, file] of [
    ["fs.exists(P)", "true", "false"], ["fs.isDir(P)", "true", "false"], ["fs.list(P)", "[empty,f]", "null"], ["fs.mkdir(P)", "true", "false"], ["fs.read(P)", "null", "null"], ["fs.size(P)", "null", "null"],
    ["fs.remove(P)", "false", "false"], ["fs.write(P, 't')", "false", "false"], ["fs.append(P, 't')", "false", "false"], ["fs.rename(P, '/n')", "false", "false"], ["fs.rename('flash:/f', 'flash:/n' + '" + end + "')", "false", "false"],
  ]) {
    row("(fs.list('/d'), " + call.replace("P", "'/d" + end + "'") + ")", "", folder);
    row("(fs.list('/d'), " + call.replace("P", "'/d/f" + end + "'") + ")", "", file);
  }
  row("fs.remove('/e/')", "", "true", "-/e/");
  row("fs.mkdir('/e/n/')", "", "true", "+/e/n/");
  for (const call of ["fs.write('/d/n/', 't')", "fs.append('/d/n/', 't')", "fs.rename('/d/f', '/d/n/')", "fs.exists('/d/n/')", "fs.write('//', 't')"]) row(call, "", "false");
  for (const root of ["/", "//", "flash:/", "flash://"]) row("[fs.isDir('" + root + "'), fs.exists('" + root + "'), fs.mkdir('" + root + "'), fs.list('" + root + "').length > 0].join()", "", '"true,true,true,true"');
  // What a look at a folder left behind is not taken for what is there.
  row("(fs.write('/a.txt', 't'), fs.read('/a.txt'), fs.remove('/a.txt'), fs.exists('/a.txt'))", "", "false");

  // A conversion can change what the call is about, which is looked up only after the last.
  for (const args of [
    ["fs.read(arg('path', '/d/f', () => fs.write('/d/f', 'new')))", "path", '"new"', "-/d/f=text +/d/f=new"],
    ["fs.size(arg('path', '/d/f', () => fs.remove('/d/f')))", "path", "null", "-/d/f=text"],
    ["fs.exists(arg('path', '/n', () => fs.mkdir('/n')))", "path", "true", "+/n/"],
    ["fs.isDir(arg('path', '/e', () => fs.remove('/e')))", "path", "false", "-/e/"],
    ["fs.list(arg('path', '/e', () => fs.write('/e/n', '')))", "path", "[n]", "+/e/n="],
    ["fs.remove(arg('path', '/d/f', () => fs.remove('/d/f')))", "path", "false", "-/d/f=text"],
    ["fs.mkdir(arg('path', '/e/n', () => fs.remove('/e')))", "path", "false", "-/e/"],
    ["fs.write('/e/n', arg('text', 't', () => fs.remove('/e')))", "text", "false", "-/e/"],
    ["fs.write('/D/F', arg('text', 't', () => fs.remove('/d/f')))", "text", "true", "-/d/f=text +/d/F=t"],
    ["fs.append('/d/f', arg('text', '+', () => fs.write('/d/f', 'new')))", "text", "true", "-/d/f=text +/d/f=new+"],
    ["fs.rename('/d/f', arg('to', '/n', () => fs.write('/n', 'new')))", "to", "false", "+/n=new"],
    ["fs.rename('/n', arg('to', '/e/n', () => fs.write('/n', 'new')))", "to", "true", "+/e/n=new"],
  ]) once(...args);

  // A file can be one byte too large, which is taken away again before anyone looks.
  const most = 256 * 1024;
  for (const [n, end] of [[0, "262144"], [1, "RangeError: file larger than the 262144 byte read limit"]])
    check("fs.read() of " + (most + n) + " bytes", () => {
      fs.write("/n", "x".repeat(most + n));
      try { return fs.read("/n").length; } finally { fs.remove("/n"); }
    }, ["", end, ""]);

  // ---- sys
  for (const name of ["fps", "uptime", "battery", "time"]) row("typeof sys." + name + "(arg('more'))", "", '"number"');
  row("sys.heap(arg('more'))", "", "internal,psram,internalLargest,psramLargest,internalMin,psramMin");
  row("sys.gc(arg('more'))", "", "bytes,objects,blocks");
  row("sys.info(arg('more'))", "", "model,rev,cores,mhz,flashMB,psramMB,lvgl,quickjs,lvglFree,commit,built");
  row("sys.backlight()", "", "50");
  for (const [level, now] of [["0", 0], ["100", 100], ["62.7", 62], ["-5", 0], ["999", 100], ["Infinity", 100], ["20, arg('more')", 20]])
    row("sys.backlight(" + level + ")", "", "undefined", "-level=50 +level=" + now);
  for (const level of ["undefined", "null", "true", "({})", "5n", "Symbol('5')", "new Number(5)", "arg('v', 5)"])
    row("sys.backlight(" + level + ")", "", "TypeError: backlight(pct) needs a number");
  row("sys.backlight('80')", "", "TypeError: backlight(pct) needs a number, so convert the string first");
  row("sys.backlight(NaN)", "", "TypeError: backlight(pct) needs a number, not NaN");
  row("sys.timezone()", "", "null");
  row("sys.timezone('CET-1', arg('more'))", "", "true", "-zone=null +zone=CET-1");
  row("sys.timezone(null)", "", "true");
  row("(sys.timezone('CET-1'), sys.timezone())", "", '"CET-1"', "-zone=null +zone=CET-1");
  row("(sys.timezone('CET-1'), sys.timezone(null))", "", "true");
  row("sys.utcOffset('CET-1', 0, arg('more'))", "", "60");
  row("sys.utcOffset(null, 0)", "", "0");
  const zones = [["sys.timezone(Z)", "timezone(tz)"], ["sys.utcOffset(Z, 0)", "utcOffset(tz, ms)"], ["sys.utcOffset(Z)", "utcOffset(tz, ms)"]];
  for (const [call, name] of zones) {
    for (const zone of ["undefined", "0", "true", "({})", "new String('CET-1')", "Symbol('CET-1')", "arg('tz', 'CET-1')"])
      row(call.replace("Z", zone), "", "TypeError: " + name + " needs a string, or null for UTC");
    for (const zone of ["''", "'Europe/Berlin'", "'CET-1\\0'", "'CET-25'"])
      row(call.replace("Z", zone), "", "TypeError: " + name + ' needs a POSIX time zone, e.g. "CET-1CEST,M3.5.0,M10.5.0/3"');
  }
  row("sys.utcOffset()", "", "TypeError: utcOffset(tz, ms) needs a string, or null for UTC");
  for (const ms of ["", ", undefined", ", null", ", '0'", ", 0n", ", NaN", ", 1e99", ", Symbol('0')", ", arg('ms', 0)"])
    row("sys.utcOffset('CET-1'" + ms + ")", "", "TypeError: utcOffset(tz, ms) needs a time in milliseconds since 1970");
  row("sys.launch()", "", "TypeError: launch(name) needs a script path");
  row("sys.launch(Symbol('/a'))", "", "no Symbol");
  for (const path of ["'a'", "undefined", "'x'.repeat(127)", "'/a\\x7f'"]) row("sys.launch(" + path + ")", "", "undefined");
  for (const path of ["'/a\\tb'", "'a\\n'", "'/a\\x1f'", "'/a\\0' + 'x'.repeat(128)"]) row("sys.launch(" + path + ")", "", CUT);
  row("sys.launch(arg('path', '/a\\tb'))", "path", CUT);
  for (const path of ["'x'.repeat(128)", "'\\u00e9'.repeat(64)"]) row("sys.launch(" + path + ")", "", "RangeError: launch(name) takes a path of at most 127 bytes, and this one has 128");
  row("sys.launch(arg('path', '/last.js'), arg('more'))", "path", "undefined");
  row("sys.pin()", "", "TypeError: pin(path) needs a script path");
  row("sys.pin(Symbol('/a'))", "", "no Symbol");
  row("sys.pin(arg('path', '/a'), arg('more'))", "path", "true", "-pin=null +pin=/a");
  row("sys.pin(arg('path', 'a'))", "path", NOT_ABSOLUTE);
  for (const path of ["undefined", "''", "'flash:'", "'flash:a'", "'FLASH:/a'", "'x'.repeat(128)", "'a\\t'", "'\\0/a'"]) row("sys.pin(" + path + ")", "", NOT_ABSOLUTE);
  for (const path of ["flash:/a", "/a.upload-new", "/" + "x".repeat(126)]) row("sys.pin('" + path + "')", "", "true", "-pin=null +pin=" + path);
  for (const path of ["'/a\\tb'", "'/a\\n'", "'flash:/a\\x1f'", "'/a\\0' + 'x'.repeat(128)"]) row("sys.pin(" + path + ")", "", CUT);
  once("(sys.pin('/a'), sys.pin(arg('path', '/b\\0')))", "path", CUT, "-pin=null +pin=/a");
  for (const path of ["'x'.repeat(127)", "'\\u00e9'.repeat(64)"]) row("(sys.pin('/a'), sys.pin('/' + " + path + "))", "", "false", "-pin=null +pin=/a");
  row("sys.pinned(arg('more'))", "", "null");
  row("sys.unpin(arg('more'))", "", "true");
  row("(sys.pin('/a'), sys.unpin())", "", "true");
  row("sys.onExit(hear, arg('more'))", "", "a function");
  row("sys.onExit(hear)(arg('more'))", "", "undefined");
  for (const fn of ["", "undefined", "null", "'f'", "({})", "arg('fn')"]) row("sys.onExit(" + fn + ")", "", "TypeError: onExit(fn) needs a function");

  // ---- wifi, and a fetch() that is refused
  row("wifi.status(arg('more'))", "", "connected,ssid,ip,rssi,saved,error,attempts");
  row("wifi.save()", "", "TypeError: save(ssid, password) needs an ssid");
  row("wifi.save(arg('ssid', 'other'), arg('password'), arg('more'))", "ssid password", "true", NET + "true,other,true,true,true,,0");
  for (const [args, ssid] of [["'a', undefined", "a"], ["undefined", "undefined"], ["5, null", "5"], ["'a\\0b', 'c\\0d'", "a"]])
    row("wifi.save(" + args + ")", "", "true", NET + "true," + ssid + ",true,true,true,,0");
  row("wifi.save('')", "", "true", NET + "false,,false,false,true,,0");
  row("(wifi.save(''), wifi.connect())", "", "false", NET + "false,,false,false,true,,0");
  row("wifi.save(Symbol('a'), arg('password'))", "", "no Symbol");
  row("wifi.save(arg('ssid', 'a'), Symbol('b'))", "ssid", "no Symbol");
  once("wifi.save('a', arg('password', 'b', () => wifi.save('inner')))", "password", "true", NET + "true,a,true,true,true,,0");
  row("wifi.connect(arg('more'))", "", "true");
  // The lengths are in bytes, of each text as it was given, and the ssid's is looked at first.
  const other = name => NET + "true," + name + ",true,true,true,,0";
  const LONG_SSID = "TypeError: save(ssid, password) takes an ssid of at most 32 bytes, and this one has ";
  const LONG_PASSWORD = "TypeError: save(ssid, password) takes a password of at most 64 bytes, and this one has ";
  row("wifi.save('x'.repeat(32), 'y'.repeat(64))", "", "true", other("x".repeat(32)));
  row("wifi.save('\u00e9'.repeat(16), '\u00e9'.repeat(32))", "", "true", other("\u00e9".repeat(16)));
  for (const [ssid, bytes] of [["'x'.repeat(33)", 33], ["'x'.repeat(31) + '\u00e9'", 33], ["'a\\0' + 'x'.repeat(40)", 42]])
    for (const password of ["", ", 'y'", ", 'y'.repeat(65)"]) row("wifi.save(" + ssid + password + ")", "", LONG_SSID + bytes);
  for (const [password, bytes] of [["'y'.repeat(65)", 65], ["'y'.repeat(63) + '\u00e9'", 65], ["'b\\0' + 'y'.repeat(70)", 72]])
    row("wifi.save('a', " + password + ")", "", LONG_PASSWORD + bytes);
  row("wifi.save(arg('ssid', 'x'.repeat(33)), arg('password'))", "ssid password", LONG_SSID + 33);
  row("wifi.forget(arg('more'))", "", "true", OFFLINE);
  row("(wifi.forget(), wifi.connect())", "", "false", OFFLINE);
  for (const fn of ["", "undefined", "null", "'f'", "({})", "arg('fn')"]) row("wifi.scan(" + fn + ")", "", "TypeError: scan(fn) needs a function");
  row("fetch()", "", "TypeError: fetch(url) needs a url");
  row("fetch(Symbol('http://a/'))", "", "no Symbol");
  once("fetch(arg('url', 'http://a/', raise))", "url", "own");
  once("(wifi.forget(), fetch(arg('url', 'http://a/', raise)))", "url", "own", OFFLINE);
  once("(wifi.forget(), fetch(arg('url', 'http://a/')))", "url", "InternalError: not connected to wifi", OFFLINE);
  for (const url of ["'http://a/\\tb'", "'http://a/\\r\\nHost: b'", "'http://a/\\n'", "'http://a\\x01/'", "'http://a/\\x1f'", "'http://a/\\0b'", "'http://a/\\0' + 'x'.repeat(600)", "'\\0'"]) {
    once("fetch(arg('url', " + url + "))", "url", "TypeError: fetch(url) takes no url with a control character in it");
    once("(wifi.forget(), fetch(" + url + "))", "", "TypeError: fetch(url) takes no url with a control character in it", OFFLINE);
  }
  // The length is in bytes, and comes before the network.
  for (const [url, bytes] of [["'x'.repeat(512)", 512], ["'x'.repeat(510) + '\u00e9'", 512], ["'x'.repeat(1e6)", 1e6]]) {
    once("fetch(arg('url', " + url + "))", "url", "TypeError: fetch(url) takes a url of at most 511 bytes, and this one has " + bytes);
    once("(wifi.forget(), fetch(" + url + "))", "", "TypeError: fetch(url) takes a url of at most 511 bytes, and this one has " + bytes, OFFLINE);
  }
  once("fetch(arg('url', 'http://a/', () => wifi.forget()))", "url", "InternalError: not connected to wifi", OFFLINE);

  // ---- console, which hands on nothing that is thrown
  for (const name of ["log", "error"]) {
    once("console." + name + "()", "", "undefined");
    once("console." + name + "(arg('a'), arg('b', 1, raise), Symbol('c'), arg('d'))", "a b d", "undefined");
  }

  // A function that was added has to be given its rows.
  for (const [name, all] of Object.entries({ fs, sys, wifi, console }))
    for (const k of Object.getOwnPropertyNames(all))
      if (typeof all[k] === "function" && !tried.some(code => code.includes(name + "." + k + "("))) wrong ??= "no row calls " + name + "." + k + "()";
}

// ---- what is answered later
const why = url => fetch(url).then(() => "an answer", e => [e instanceof Error, e.name, ...Object.entries(e).flat()].join());
const LATER = {
  "a scan": [async () => {
    let first, second, third, none, heard = 0;
    const found = await new Promise(done => { first = wifi.scan(done, arg("more")); second = wifi.scan(() => heard++); none = outcome(() => wifi.scan()); });
    await new Promise(done => wifi.scan(() => { third = wifi.scan(done); }));
    const { ssid, rssi, open } = found[0];
    return [first, second, none, third, heard, Object.keys(found[0]), typeof ssid, rssi < 0, typeof open].join();
  }, "true,false,TypeError: scan(fn) needs a function,true,0,ssid,rssi,open,string,true,boolean"],
  "a fetch": [async () => {
    const p = fetch(arg("url", "http://a/b"), arg("more")), again = outcome(() => fetch(arg("second", "http://b/", () => wifi.forget())));
    const { status, ok, body, ...more } = await p;
    return [log, p instanceof Promise, again, status, ok, body, Object.keys(more)].join();
  }, "url,second,true,InternalError: a fetch is already in flight,200,true,http://a/b,"],
  "its url, which starts another": [async () => {
    let inner;
    const outer = outcome(() => fetch(arg("url", "http://outer/", () => { inner = fetch("http://inner/"); })));
    return outer + " " + (await inner).body;
  }, "InternalError: a fetch is already in flight http://inner/"],
  "a fetch after a fetch": [async () => (await fetch("http://a/").then(() => fetch("http://b/"))).body, "http://b/"],
  "a url with a delete in it": [async () => (await fetch("http://a/\x7f")).body, "http://a/\x7f"],
  // The statuses on both sides of what is ok, and of what is no answer.
  ...Object.fromEntries([[199, false], [200, true], [299, true], [300, false], [1, false]].map(([status, ok]) =>
    ["an answer of " + status, [() => fetch("http://status/" + status).then(r => [r.status, r.ok, r.body].join(), e => e.message), status + "," + ok + ",http://status/" + status]])),
  ...Object.fromEntries([0, -1, -11].map(status =>
    ["an answer of " + status, [() => why("http://status/" + status), "true,Error,message,request failed,status," + status]])),
  "a fetch of what is no url": [() => why("ftp://a/"), "true,Error,message,bad url,status,-1000"],
  "a fetch of a large answer": [() => why("http://large/"), "true,Error,message,response too large,status,-1001"],
  "a url that just fits, and one that does not before it and while it is fetched": [async () => {
    const long = "http://a/".padEnd(511, "x"), refused = () => outcome(() => fetch(long + "x")).slice(0, 9);
    const first = refused(), p = fetch(long), second = refused();
    return [first, second, (await p).body === long].join();
  }, "TypeError,TypeError,true"],
};
(async () => {
  for (const [what, [f, want]] of storage ? Object.entries(LATER) : []) {
    reset();
    log = [];
    let got;
    try { got = await f(); } catch (e) { got = e.name + ": " + e.message; }
    if (got !== want) wrong ??= what + ": " + got + ", not " + want;
  }
  reset();
  console.log("modules=" + (calls > (storage ? 700 : 200)) + " " + (wrong ?? "all as it says"));
})();
)JS";

// What a console prints for a call. tools/test-lv-mock.mjs reads these too.
const struct { const char *call, *line; } kPrinted[] = {
    {"console.log()", ""},
    {"console.log('a', 1, true, undefined, null, [1, [2]], 5n)", "a 1 true undefined null 1,2 5"},
    {"console.error('a', '', 'b')", "a  b"},
    {"console.log('a\\0b', 'c')", "a c"},
    {"console.log('a', Symbol('s'), Symbol(), Symbol.iterator, Symbol('b\\0c'))", "a Symbol(s) Symbol() Symbol(Symbol.iterator) Symbol(b)"},
    {"console.log({ toString() { throw new Error('no'); } }, 'b')", "(unprintable) b"},
    {"console.error('a', Object.create(null), { toString: null, valueOf: null }, 'b')", "a (unprintable) (unprintable) b"},
    {"console.log([Symbol('s')], { toString: () => 'mine' })", "(unprintable) mine"},
    {"let n = 0; const o = { toString: () => 'o' + n++ }; console.log(o, o, n)", "o0 o1 0"},
};

void every_call_is_taken_as_its_row_says() {
  static fs::FS sd, flash;
  for (const bool storage : {true, false}) {
    const std::string name = storage ? "modules: " : "modules, without storage: ";
    jsvm_set_filesystem(storage ? &sd : nullptr, storage ? &flash : nullptr);
    const size_t base = host_heap_live_bytes();
    const size_t mark = host_serial_mark();
    check((name + "the script evaluates").c_str(), run_script(kModules));
    for (int i = 0; i < 100 && !host_serial_contains_since(mark, "modules="); i++) deliver();
    check_printed((name + "what a call converts, refuses, returns and changes is what its row has").c_str(), mark, "modules", "true all as it says");
    finish();
    check_eq((name + "nothing is leaked").c_str(), host_heap_live_bytes(), base);
    const char *next = jsvm_take_pending_launch();
    check_eq((name + "the last launch() counts").c_str(), std::string(next ? next : "") == (storage ? "/last.js" : ""), true);
  }
  jsvm_set_filesystem(nullptr, nullptr);
  for (const auto &p : kPrinted) {
    const size_t mark = host_serial_mark();
    check((std::string("console: ") + p.call + " evaluates").c_str(), run_script((std::string("console.log('<'); ") + p.call + "; console.log('>');").c_str()));
    check((std::string("console: what ") + p.call + " prints").c_str(),
          host_serial_contains_since(mark, (std::string("<\n") + p.line + "\n>\n").c_str()));
    check((std::string("console: ") + p.call + " leaves no exception").c_str(), !JS_HasException(jsvm_ctx));
    finish();
  }
}

// A toString() that prints does so ahead of the line it is for, and not in the middle of it.
void a_console_that_prints_for_a_console() {
  const size_t mark = host_serial_mark();
  run_script("console.log('a', { toString() { console.log('inner'); return 'b'; } });");
  check("console: a line comes in one piece", host_serial_contains_since(mark, "inner\na b\n"));
  jsvm_repl_line("Symbol('s')");
  check("line: a Symbol is an answer", host_serial_contains_since(mark, "[repl] Symbol(s)\n"));
  jsvm_repl_line("({ toString() { throw new Error('no'); } })");
  check("line: one with no text is said to have none", host_serial_contains_since(mark, "[repl] (unprintable)\n"));
  check("line: and leaves no exception", !JS_HasException(jsvm_ctx));
  finish();
}

// Filling an object runs the setters that a script has put on Object.prototype. What the first
// of them throws has to come out of the call, or reach the one that waits for an answer, and
// none may run after it: with that exception pending, the calls a setter makes end with it, and
// a try around one would take it away from the call it belongs to.
//
// In each script, every key in turn is the one that throws, and every setter fills an object
// itself and catches what comes of that. `ran` is a string, because a push() would run them too.
const char kSetters[] = R"JS(
  let ran = "", wrong, inside = false;
  const put = (on, keys, first) => { for (const key of keys) Object.defineProperty(on.prototype, key, { configurable: true, set() {
    if (inside) return;
    ran += key + " ";
    if (key === first) throw new Error("mine");
    inside = true;
    try { sys.heap(); lv.size(); } catch {}
    inside = false;
  } }); };
  const take = (on, keys) => { for (const key of keys) delete on.prototype[key]; };
  const check = (first, said, want) => {
    const got = said + " after " + ran;
    if (got !== want) wrong ??= first + ": " + got + ", not " + want;
    ran = "";
  };
  const upTo = (keys, first) => keys.slice(0, keys.indexOf(first) + 1).map(key => key + " ").join("");
)JS";

void a_setter_that_throws_where_an_object_is_filled() {
  static fs::FS sd;
  for (const char *path : {"/f", "/g", "/h"}) sd.open(path, FILE_WRITE).write(reinterpret_cast<const uint8_t *>("x"), 1);
  jsvm_set_filesystem(&sd, nullptr);
  const struct { const char *call, *on; int keys; } rows[] = {
    {"lv.size()", "Object", 2}, {"w.bounds()", "Object", 4}, {"sys.heap()", "Object", 6}, {"sys.gc()", "Object", 3},
    {"sys.info()", "Object", 11}, {"wifi.status()", "Object", 7}, {"fs.list('/')", "Array", 3},
  };
  for (const auto &row : rows) {
    const std::string name = std::string("filling: ") + row.call;
    const size_t base = host_heap_live_bytes();
    const size_t mark = host_serial_mark();
    run_script((std::string(kSetters) + "const w = lv.obj(lv.screen()), on = " + row.on + ", call = () => " + row.call + R"JS(;
      const keys = Object.keys(call());
      for (const first of keys) {
        let said = "returned";
        put(on, keys, first);
        try { call(); } catch (e) { said = e.message; }
        take(on, keys);
        check(first, said, "mine after " + upTo(keys, first));
      }
      console.log("keys=" + keys.length);
      console.log("wrong=" + (wrong ?? "nothing"));
    )JS").c_str());
    check_printed((name + " has each key throw").c_str(), mark, "keys", std::to_string(row.keys).c_str());
    check_printed((name + " ends with what a setter throws, and runs no other").c_str(), mark, "wrong", "nothing");
    check((name + " leaves no exception").c_str(), !JS_HasException(jsvm_ctx));
    finish();
    check_eq((name + " leaks nothing").c_str(), host_heap_live_bytes(), base);
  }
  jsvm_set_filesystem(nullptr, nullptr);

  const size_t base = host_heap_live_bytes();
  size_t mark = host_serial_mark();
  WiFi.host_networks = 2;
  run_script((std::string(kSetters) + R"JS(
    wifi.save("net", "secret");
    (async () => {
      const net = ["ssid", "rssi", "open"];
      for (const first of [...net, "0"]) {
        put(Object, net, first);
        put(Array, ["0"], first);
        const nets = await new Promise(done => wifi.scan(done));
        take(Object, net);
        take(Array, ["0"]);
        check("a scan, " + first, String(nets), "null after " + upTo([...net, "0"], first));
      }
      for (const [url, keys] of [["http://a/", ["status", "ok", "body"]], ["http://status/0", ["status"]]]) {
        for (const first of keys) {
          put(Object, keys, first);
          const said = await fetch(url).then(() => "an answer", e => e.message);
          take(Object, keys);
          check(url + ", " + first, said, "mine after " + upTo(keys, first));
        }
      }
      console.log("wrong=" + (wrong ?? "nothing"));
    })();
  )JS").c_str());
  for (int i = 0; i < 100 && !host_serial_contains_since(mark, "wrong="); i++) deliver();
  WiFi.host_networks = 1;
  check_printed("filling: a scan has no answer then, a fetch is rejected with it, and no other setter runs", mark, "wrong", "nothing");
  check("filling: and the scan says why", host_serial_contains_since(mark, "[js] ERROR: Error: mine\n"));
  check("filling: no exception is left of either", !JS_HasException(jsvm_ctx));
  finish();
  check_eq("filling: the answers leak nothing", host_heap_live_bytes(), base);
}

// The object that is to be filled is the first thing that the engine allocates in such a call.
// For a list, each of its allocations fails in turn, those for the names and for the room they
// take among them. For an object that is left out, because the engine cannot be relied on when it
// has no memory for another property: it collects then, in the middle of changing the object.
void no_memory_where_an_object_is_filled() {
  static fs::FS sd;
  for (const char *path : {"/f", "/g", "/h"}) sd.open(path, FILE_WRITE).write(reinterpret_cast<const uint8_t *>("x"), 1);
  jsvm_set_filesystem(&sd, nullptr);
  const size_t base = host_heap_live_bytes();
  for (const char *call : {"lv.size()", "w.bounds()", "sys.heap()", "sys.gc()", "sys.info()", "wifi.status()", "fs.list('/')"}) {
    const std::string name = std::string("filling without memory: ") + call;
    check((name + " evaluates").c_str(), run_script((std::string("const w = lv.obj(lv.screen()); globalThis.call = () => ") + call + ";").c_str()));
    JSValue fn;
    {
      JsvmScriptCall script;
      JSValue global = JS_GetGlobalObject(jsvm_ctx);
      fn = JS_GetPropertyStr(jsvm_ctx, global, "call");
      JS_FreeValue(jsvm_ctx, global);
    }
    // What comes of the call when `count` allocations fail after the first n.
    const auto outcome = [&](size_t n, size_t count) -> std::string {
      JsvmScriptCall script;
      host_heap_refuse(n, count);
      JSValue v = JS_Call(jsvm_ctx, fn, JS_UNDEFINED, 0, nullptr);
      host_heap_refuse(0, 0);
      const bool threw = JS_IsException(v);
      JS_FreeValue(jsvm_ctx, v);
      if (threw != JS_HasException(jsvm_ctx)) return threw ? "no exception" : "a value with an exception pending";
      if (!threw) return "a value";
      JSValue e = JS_GetException(jsvm_ctx);
      JsvmText text;
      const std::string said = text.read(jsvm_ctx, e) ? text.c_str() : "no text";
      JS_FreeValue(jsvm_ctx, e);
      return said;
    };
    const size_t before = host_heap_allocations();
    check_text(name + " gives a value with all of it", outcome(0, 0), "a value");
    const size_t all = host_heap_allocations() - before;
    const bool is_list = name.find("fs.list") != std::string::npos;
    size_t failed = 0;
    for (size_t n = 0; n < (is_list ? all : 1); n++) failed += outcome(n, 1) == "InternalError: out of memory";
    check_eq((name + " ends with the error of what fails").c_str(), failed, is_list ? all : 1);
    JS_FreeValue(jsvm_ctx, fn);
    finish();
    check_eq((name + " leaks nothing").c_str(), host_heap_live_bytes(), base);
  }
  jsvm_set_filesystem(nullptr, nullptr);
}

// What failed before is no news once the network is forgotten, and nothing is tried again.
void forgetting_a_network_that_failed() {
  const char kSay[] = "{ const s = wifi.status(); console.log('at=' + [s.error, s.attempts > 0, s.saved]); }";
  const auto says = [&](const char *name, const char *want) {
    const size_t mark = host_serial_mark();
    jsvm_repl_line(kSay);
    check_printed(name, mark, "at", want);
  };
  run_script("wifi.save('net', 'wrong');");
  WiFi.host_refuse(WIFI_REASON_AUTH_FAIL);
  host_tick(9000);
  says("forget: a password that is refused is counted", "wrong password,true,true");
  jsvm_repl_line("wifi.forget()");
  says("forget: then there is no error and no attempt", ",false,false");
  host_tick(90000);
  says("forget: nor later", ",false,false");
  WiFi.host_refuse(0);
  finish();
}

String stored(const char *key) {
  Preferences p;
  p.begin("jsvm-wifi", true);
  return p.getString(key, "(none)");
}

void saving_is_all_or_nothing() {
  const size_t mark = host_serial_mark();
  check("wifi: save script evaluates", run_script(R"JS(
    wifi.save("home", "right");
    const hostile = { toString() { throw new Error("hostile"); } };
    const why = (...args) => { try { return wifi.save(...args); } catch (e) { return e.message; } };
    console.log("password=" + why("other", hostile));
    console.log("ssid=" + why(hostile, "wrong"));
  )JS"));
  check_printed("wifi: a password that throws is passed on", mark, "password", "hostile");
  check_printed("wifi: so is an ssid", mark, "ssid", "hostile");
  check("wifi: the saved ssid stays", strcmp(stored("ssid").c_str(), "home") == 0);
  check("wifi: with its password", strcmp(stored("pass").c_str(), "right") == 0);
  jsvm_repl_line("wifi.save('open')");
  check("wifi: a network without one is saved", strcmp(stored("ssid").c_str(), "open") == 0);
  check("wifi: with an empty password", stored("pass").isEmpty());
  jsvm_repl_line("wifi.save('open', undefined)");
  check("wifi: which undefined is too", stored("pass").isEmpty());
  finish();
}

// NVS that is full, that cannot be opened, or that fails between the two texts. Whatever was
// saved and joined stays, and that is what both calls and the serial port say.
void storage_that_fails() {
  const size_t start = host_serial_mark();
  check("storage: script evaluates", run_script("wifi.save('home', 'right'); const now = () => { const s = wifi.status(); return [s.connected, s.ssid, s.saved]; };"));
  check("storage: a network is saved", host_serial_contains_since(start, "[wifi] saved, connecting to home\n"));
  const struct { const char *name; void (*fail)(); bool clears_too; } kinds[] = {
    {"nothing can be stored", [] { Preferences::host_refuse(true); }, true},
    {"it cannot be opened", [] { Preferences::host_refuse_open(true); }, true},
    {"the first text fails", [] { Preferences::host_refuse_one(0); }, false},
    {"the second text fails", [] { Preferences::host_refuse_one(1); }, false},
  };
  const auto works = [] { Preferences::host_refuse(false); Preferences::host_refuse_open(false); Preferences::host_refuse_one(-1); };
  const auto is_home = [](const std::string &name) {
    check_text(name + ": the ssid stays", stored("ssid").c_str(), "home");
    check_text(name + ": with its password", stored("pass").c_str(), "right");
  };
  for (const auto &kind : kinds) {
    const std::string name = std::string("storage: ") + kind.name;
    kind.fail();
    const size_t mark = host_serial_mark();
    jsvm_repl_line("console.log('save=' + [wifi.save('other', 'secret'), now()])");
    check_printed((name + ": save() is false, and the board stays on its network").c_str(), mark, "save", "false,true,home,true");
    check((name + ": which is said").c_str(), host_serial_contains_since(mark, "[wifi] save FAILED: NVS could not store the network\n"));
    check((name + ": and nothing of another").c_str(), !host_serial_contains_since(mark, "connecting to"));
    is_home(name);
    if (kind.clears_too) {
      jsvm_repl_line("console.log('empty=' + wifi.save('', ''))");
      check_printed((name + ": nor are two empty texts stored, which is what an absent one reads as").c_str(), mark, "empty", "false");
      jsvm_repl_line("console.log('forget=' + [wifi.forget(), now()])");
      check_printed((name + ": forget() is false, and the board stays there too").c_str(), mark, "forget", "false,true,home,true");
      check((name + ": which is said as well").c_str(), host_serial_contains_since(mark, "[wifi] forget FAILED: NVS could not clear the network\n"));
      check((name + ": and not that it is cleared").c_str(), !host_serial_contains_since(mark, "credentials cleared"));
      is_home(name + ", forget()");
    }
    works();
  }

  Preferences::host_refuse(true);
  size_t mark = host_serial_mark();
  jsvm_repl_line("console.log('same=' + wifi.save('home', 'right'))");
  check_printed("storage: what NVS has already needs no storing", mark, "same", "true");
  works();

  mark = host_serial_mark();
  jsvm_repl_line("console.log('open=' + [wifi.save('open', ''), wifi.save('open'), now()])");
  check_printed("storage: an empty password is stored", mark, "open", "true,true,true,open,true");
  check("storage: as one", stored("pass").isEmpty());
  jsvm_repl_line("console.log('forget=' + [wifi.forget(), now()])");
  check_printed("storage: and it can be forgotten", mark, "forget", "true,false,,false");
  check("storage: which is said", host_serial_contains_since(mark, "[wifi] credentials cleared\n"));
  check_text("storage: then there is none", stored("ssid").c_str(), "(none)");
  finish();
}

// Runs first, while the board has been on no network. A second is how often the module looks
// at the connection.
void the_time_comes_with_the_network() {
  constexpr int64_t kNow = 1798000000000;
  const char kRead[] = "console.log('time=' + [sys.time(), new Date().getUTCFullYear()])";
  const auto reads = [&](const char *name, const char *want) {
    const size_t mark = host_serial_mark();
    jsvm_repl_line(kRead);
    check_printed(name, mark, "time", want);
  };

  check("time: script evaluates", run_script(""));
  host_tick(5000);
  check("time: nobody is asked without a network", !host_sntp.asking && !host_sntp_answer(kNow));
  reads("time: and it is not known", ",1970");

  jsvm_repl_line("wifi.save('net', 'secret')");
  host_tick(1000);
  check("time: a board that joins one asks", host_sntp.asking);
  check("time: the default server", host_sntp.server == kJsvmDefaultTimeServer);
  reads("time: which has yet to answer", ",1970");
  check("time: the answer comes", host_sntp_answer(kNow));
  reads("time: and a running script has it, from Date too", "1798000000000,2026");
  host_tick(60000);
  check_eq("time: the asking is started once", host_sntp.started, 1);
  reads("time: and the clock goes on", "1798000060000,2026");

  jsvm_repl_line("wifi.forget()");
  host_tick(1000);
  check("time: a board that leaves the network stops asking", !host_sntp.asking);
  reads("time: and still knows it", "1798000061000,2026");
  finish();
  check("time: the next script evaluates", run_script(""));
  reads("time: and knows it from the start", "1798000061000,2026");
  jsvm_repl_line("wifi.save('net', 'secret')");
  host_tick(1000);
  check_eq("time: a board that joins again asks again", host_sntp.started, 2);

  // As a host does that has no supervisor.
  jsvm_set_time_server("10.0.0.1");
  host_tick(1000);
  check("time: another server is asked from the next look on", host_sntp.asking && host_sntp.server == "10.0.0.1");
  for (const char *none : {static_cast<const char *>(nullptr), ""}) {
    jsvm_set_time_server("10.0.0.1");
    host_tick(1000);
    jsvm_set_time_server(none);
    check("time: with none, the asking stops", !host_sntp.asking);
    host_tick(5000);
    check("time: and does not start", !host_sntp.asking);
  }
  finish();
}

// What configTime() of the Arduino core does.
void sketch_asks(const char *server) {
  if (esp_sntp_enabled()) esp_sntp_stop();
  esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
  esp_sntp_setservername(0, server);
  esp_sntp_init();
}

void a_sketch_that_asks_itself_is_left_alone() {
  const auto asks = [](const char *server) { return host_sntp.asking && host_sntp.server == server; };
  jsvm_set_time_server(nullptr);
  host_sntp = HostSntp();
  sketch_asks("sketch.lan");
  jsvm_set_time_server("10.0.0.1");
  check("time: script evaluates beside a sketch that asks", run_script("wifi.save('net', 'secret');"));
  host_tick(3000);
  check("time: a sketch that asks itself goes on", asks("sketch.lan"));
  check_eq("time: and is the only one that does", host_sntp.started, 1);
  jsvm_repl_line("wifi.forget()");
  host_tick(1000);
  check("time: also without the network", asks("sketch.lan"));
  jsvm_set_time_server("10.0.0.2");
  check("time: and with another server set", asks("sketch.lan"));

  jsvm_repl_line("wifi.save('net', 'secret')");
  esp_sntp_stop();
  host_tick(1000);
  check("time: once it stops, the layer asks", asks("10.0.0.2"));
  sketch_asks("late.lan");
  jsvm_repl_line("wifi.forget()");
  host_tick(1000);
  check("time: a sketch that takes over is not stopped with the network", asks("late.lan"));
  jsvm_repl_line("wifi.save('net', 'secret')");
  host_tick(1000);
  check("time: nor set up again with it", asks("late.lan"));
  esp_sntp_stop();
  finish();
}

// Last, because the supervisor stays.
void the_board_sketch_chooses_the_server() {
  JsvmAppConfig cfg;
  check("time: a sketch that says nothing gets the default", strcmp(cfg.time_server, kJsvmDefaultTimeServer) == 0);
  cfg.time_server = "ntp.lan";
  jsvm_app_begin(cfg);
  host_tick(1000);
  check("time: the one a sketch names is asked", host_sntp.asking && host_sntp.server == "ntp.lan");
  finish();
}

}  // namespace

int main() {
  host_lvgl_begin();

  the_time_comes_with_the_network();
  a_fetch_answers();
  a_fetch_that_fails();
  a_fetch_from_the_url_of_another();
  a_url_that_throws_or_disconnects();
  saving_is_all_or_nothing();
  storage_that_fails();
  an_exit_handler_that_uses_the_radio();
  an_answer_that_nobody_collects();
  an_answer_that_was_left_behind();
  an_answer_that_hangs();
  a_scan_after_every_scan();
  a_loop_of_calls_is_ended_in_time();
  every_function_asks_or_is_fast();
  every_function_is_known();
  every_call_is_taken_as_its_row_says();
  a_console_that_prints_for_a_console();
  a_setter_that_throws_where_an_object_is_filled();
  no_memory_where_an_object_is_filled();
  forgetting_a_network_that_failed();
  a_sketch_that_asks_itself_is_left_alone();
  the_board_sketch_chooses_the_server();

  host_lvgl_end();
  return report("test_wifi");
}
