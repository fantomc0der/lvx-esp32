// test_runaway.cpp — script that never returns, everywhere the layer calls into script.
//
// The clock moves by itself here, 100 ms each time something reads it, so 5 seconds are
// 50 looks of the engine at the clock. What the supervisor does afterwards is in test_app.

#include "host_test.h"

#include <fstream>
#include <sstream>

#include <lvgl.h>

#include "jsvm_internal.h"

using namespace host_test;

namespace {

const char kEnded[] = "[js] ERROR: the script did not return for 5000 ms and was ended\n";
const char kStopped[] = "[js] ERROR: the line did not return for 5000 ms and was stopped\n";

fs::FS g_sd;

// Everything printed since `mark` by lines "at=...", in order, with commas between.
std::string trail(size_t mark) {
  std::istringstream lines(host_serial_since(mark));
  std::string line, out;
  while (std::getline(lines, line))
    if (line.rfind("at=", 0) == 0) out += (out.empty() ? "" : ",") + line.substr(3);
  return out;
}

void check_trail(const std::string &name, size_t mark, const std::string &want) {
  const std::string got = trail(mark);
  if (got == want) ok(name.c_str());
  else bad(name.c_str(), "wanted " + want + ", got " + got);
}

int times(size_t mark, const std::string &what) {
  const std::string got = host_serial_since(mark);
  int n = 0;
  for (size_t at = got.find(what); at != std::string::npos; at = got.find(what, at + 1)) n++;
  return n;
}

const char kAt[] = "const at = what => console.log('at=' + what);\n";

// A script that sends an event from inside itself, which no binding does.
JSValue js_click(JSContext *ctx, JSValueConst, int, JSValueConst *argv) {
  lv_obj_t *obj = jsvm_arg_widget(ctx, argv[0]);
  if (!obj) return JS_EXCEPTION;
  lv_obj_send_event(obj, LV_EVENT_CLICKED, nullptr);
  return JS_UNDEFINED;
}

// Large enough that the engine has to go to the allocator for it.
const std::string kLongReason = "\u00e9" + std::string(200, 'x');

JSValue js_throw_late(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  JS_ThrowTypeError(ctx, "%s", kLongReason.c_str());
  host_clock_advance(6000);
  return JS_EXCEPTION;
}

void click_the_first() {
  if (lv_obj_get_child_count(lv_screen_active()))
    lv_obj_send_event(lv_obj_get_child(lv_screen_active(), 0), LV_EVENT_CLICKED, nullptr);
}

struct Heap {
  size_t bytes, blocks;
  bool operator==(const Heap &o) const { return bytes == o.bytes && blocks == o.blocks; }
};

// What the first script leaves for good, LVGL's and the engine's, is not a leak.
Heap settled_heap() {
  host_clock_run(0);
  run_script("");
  jsvm_stop();
  host_settle();
  return {host_heap_live_bytes(), host_heap_live_blocks()};
}

// Runs `body`, which makes hang() do its worst from one place, and sees to it that this
// ends the script: once, in time, for good, and with nothing left of it.
void ends(const std::string &name, const std::string &body, const std::string &want, bool at_start = false) {
  const Heap base = settled_heap();
  const size_t mark = host_serial_mark();
  const int64_t before = jsvm_uptime_ms();
  host_clock_run(100);
  const bool evaluated = jsvm_start((kAt + body).c_str(), "<test>");
  check((name + ": evaluates only if it hangs later").c_str(), evaluated != at_start);
  if (!at_start) {
    JSValue global = JS_GetGlobalObject(jsvm_ctx);
    JS_SetPropertyStr(jsvm_ctx, global, "click", JS_NewCFunction(jsvm_ctx, js_click, "click", 1));
    JS_FreeValue(jsvm_ctx, global);
    click_the_first();
    host_tick(40);
  }
  host_clock_run(0);
  const int64_t took = jsvm_uptime_ms() - before;
  check((name + ": is ended").c_str(), jsvm_script_ended());
  check_eq((name + ": which is said once").c_str(), times(mark, kEnded), 1);
  // What a turn of the loop reads of the clock beside the script is in there too.
  if (took >= 5000 && took < 7500) ok((name + ": after its time and no later").c_str());
  else bad((name + ": after its time and no later").c_str(), std::to_string(took) + " ms");
  check((name + ": asks for no launch").c_str(), jsvm_take_pending_launch() == nullptr);

  // The host may take its time.
  click_the_first();
  host_tick(200);
  jsvm_repl_line("at('line')");
  check_trail(name, mark, want);
  check((name + ": and takes no line").c_str(), host_serial_contains_since(mark, "[repl] no VM running\n"));

  const size_t leaving = host_serial_mark();
  jsvm_stop();
  check_trail(name + ": the exit handler runs unless it never got going", leaving, at_start ? "" : "left");
  check((name + ": is not ended any more once it is stopped").c_str(), !jsvm_script_ended());
  check((name + ": leaves nothing").c_str(), Heap{host_heap_live_bytes(), host_heap_live_blocks()} == base);

  const size_t next = host_serial_mark();
  check((name + ": the next script runs").c_str(),
        run_script("const f = n => n ? f(n - 1) : 0; f(30); Promise.resolve().then(() => console.log('at=next'));"));
  check_trail(name + ": with its stack, and its jobs", next, "next");
  jsvm_stop();
  host_settle();
}

// A loop that the engine asks about only after 10,000 turns, and the allocator hooks at each.
#define SLOW_CALLS "const text = JSON.stringify(Array(9).fill('x'.repeat(900))); while (true) { sys.uptime(); JSON.parse(text); }"

void every_loop_from_every_place() {
  struct { const char *name, *body; } const kLoops[] = {
      {"a loop", "while (true) {}"},
      {"a loop that catches everything",
       "while (true) { try { while (true) {} } catch (e) { at('caught'); } finally { at('finally'); } }"},
      {"a call that never ends", "for (;;) (() => {})();"},
      {"promises whose executors loop", "while (true) new Promise(() => { while (true) {} });"},
      {"one promise whose executor loops", "new Promise(() => { while (true) {} });"},
      {"promises that loop, in a loop that catches",
       "while (true) { try { new Promise(() => { while (true) {} }); } catch (e) {} }"},
      {"an async function", "(async () => { while (true) {} })();"},
      {"a promise chain", "const next = () => Promise.resolve().then(next); next();"},
      {"an async function that waits for nothing", "(async () => { while (true) await null; })();"},
      {"a promise chain that keeps every step", "const next = () => { sys.uptime(); return Promise.resolve().then(next); }; next();"},
      {"a promise chain of slow steps", "const next = () => { fs.exists('/x'); Promise.resolve().then(next); }; next();"},
      {"a loop that waits and reads", "(async () => { while (true) { await null; sys.uptime(); fs.size('/x'); } })();"},
      {"a loop of slow native calls", "while (true) { sys.uptime(); fs.read('/x'); }"},
      {"a loop of them that catches everything", "while (true) { try { sys.uptime(); fs.size('/x'); } catch (e) { at('caught'); } }"},
      {"a loop that changes a widget", "while (true) { sys.uptime(); lv.screen().set({ bg: '#000000' }); }"},
      {"a loop of slow calls of the engine's own", SLOW_CALLS},
      {"a regular expression", "/^(a+)+$/.test('a'.repeat(60) + 'b');"},
      {"a getter among the props", "lv.label(lv.screen(), { get text() { while (true) {} } });"},
      {"a value that is converted", "lv.screen().set({ x: { valueOf() { while (true) {} } } });"},
      {"text that is logged", "while (true) console.log({ toString() { while (true) {} } });"},
      {"text that is logged by slow calls of the engine's own, in a try",
       "try { console.log('half', { toString() { " SLOW_CALLS " } }); at('after'); } catch (e) { at('caught'); }"},
      {"an error that cannot be printed",
       "throw { toString() { while (true) {} }, get stack() { while (true) {} } };"},
      {"an error whose text loops over slow calls of the engine's own",
       "throw { toString() { " SLOW_CALLS " } };"},
      {"an error whose stack does",
       "throw { get stack() { " SLOW_CALLS " } };"},
      {"a loop, with an error for it whose text does",
       "Error.prototype.toString = () => { " SLOW_CALLS " }; while (true) {}"},
  };
  struct { const char *name, *body; bool at_start; } const kPlaces[] = {
      {"the top level", "hang();", true},
      {"a click", "lv.button(lv.screen()).on('click', hang).on('click', () => at('second handler'));", false},
      {"a timer", "lv.timer(20, hang);", false},
      {"a one-shot", "lv.timer(20, hang, { once: true });", false},
      {"a promise", "lv.timer(20, () => { Promise.resolve().then(hang); }, { once: true });", false},
      {"a rejection's text", "lv.timer(20, () => { Promise.reject({ toString: hang }); }, { once: true });", false},
  };
  for (const auto &place : kPlaces) {
    for (const auto &loop : kLoops) {
      // These return, and hang the queue. The top level is through by then, so that is an
      // app that got going.
      const bool queue = strstr(loop.body, "next") || strstr(loop.body, "await");
      const std::string name = std::string(loop.name) + ", from " + place.name;
      // A promise keeps what is thrown to itself, so nobody asks for the text of that.
      if (strstr(loop.body, "throw") && strstr(place.body, "Promise")) continue;
      ends(name, std::string(R"JS(
        sys.onExit(() => at("left"));
        const hang = () => { at("in"); sys.launch("/elsewhere.js"); )JS") + loop.body + " };\n" + place.body,
           queue && strcmp(place.name, "a click") == 0 ? "in,second handler" : "in", place.at_start && !queue);
    }
  }
}

// Each of these asks for the time, or a loop of it would go on for 10,000 turns. The engine
// frees a literal whoever still holds it, so only the path that was made shows one kept.
void every_slow_native_call() {
  g_sd.open("/x", FILE_WRITE).write(reinterpret_cast<const uint8_t *>("text"), 4);
  for (const char *call : {"fs.read('/x')", "fs.write('/y', 'x')", "fs.append('/y', 'x')", "fs.size('/x')", "fs.exists('/x')",
                           "fs.size(made)", "fs.rename('/no', '/z')", "fs.remove('/no')", "fs.mkdir('/d')", "fs.list('/')", "fs.isDir('/x')",
                           "sys.gc()", "sys.heap()", "sys.info()", "sys.timezone('UTC0')", "sys.pin('/x.js')", "sys.unpin()",
                           "console.log('')", "w.set({ x: 1 })", "w.bounds()", "lv.label(w, {}).delete()", "lv.textWidth(made)", "list.add().delete()"}) {
    ends(call, std::string("sys.onExit(() => at('left'));\nconst w = lv.obj(lv.screen()), list = lv.list(lv.screen()), made = '/' + 'x'.repeat(40);\nlv.timer(20, () => { at('in'); while (true) { sys.uptime(); ") +
                   call + "; } });", "in");
  }
  ends("what a binding throws then cannot be caught", R"JS(
    let caught = false;
    sys.onExit(() => at(caught ? "caught" : "left"));
    lv.timer(20, () => { at("in"); try { while (true) { sys.uptime(); fs.size("/x"); } } catch (e) { caught = true; } });
  )JS", "in");
}

// One call is enough in a large folder too, since it is read through for the name.
void a_folder_too_large_to_read() {
  const struct { int files; bool ended; } rows[] = {{200, false}, {400, true}};
  for (const auto &row : rows) {
    const std::string name = "a folder of " + std::to_string(row.files) + " files";
    g_sd.mkdir("/many");
    for (int i = 0; i < row.files; i++) g_sd.open(("/many/f" + std::to_string(i)).c_str(), FILE_WRITE).write(reinterpret_cast<const uint8_t *>("x"), 1);
    const size_t mark = host_serial_mark();
    check((name + ": evaluates").c_str(), run_script((std::string(kAt) + "sys.onExit(() => at('left'));\n"
          "lv.timer(20, () => { at('in'); try { fs.exists('/many/last'); } catch (e) { at('caught'); } at('out'); }, { once: true });").c_str()));
    const int64_t before = jsvm_uptime_ms();
    g_sd.host_readdir_takes(20000);
    host_tick(40);
    g_sd.host_readdir_takes(0);
    const int64_t took = jsvm_uptime_ms() - before;
    if (row.ended && (took < 5000 || took > 6000)) bad((name + ": in time").c_str(), std::to_string(took) + " ms");
    else ok((name + ": in time").c_str());
    check_eq((name + (row.ended ? ": is ended" : ": is read")).c_str(), jsvm_script_ended(), row.ended);
    check_trail(name, mark, row.ended ? "in" : "in,out");
    jsvm_stop();
    host_settle();
  }
  g_sd.host_clear();
}

// Nor does it take one large folder: each on the way is read for its name.
void a_path_too_deep_to_follow() {
  const struct { int folders; bool ended; } rows[] = {{200, false}, {400, true}};
  std::string deep;
  for (int i = 0; i < 400; i++) g_sd.mkdir((deep += "/a").c_str());
  for (const auto &row : rows) {
    const std::string name = "a path through " + std::to_string(row.folders) + " folders";
    const size_t mark = host_serial_mark();
    check((name + ": evaluates").c_str(), run_script((std::string(kAt) + "sys.onExit(() => at('left'));\n"
          "lv.timer(20, () => { at('in'); try { fs.exists('/a'.repeat(" + std::to_string(row.folders) + ")); } catch (e) { at('caught'); } at('out'); }, { once: true });").c_str()));
    const int64_t before = jsvm_uptime_ms();
    g_sd.host_readdir_takes(20000);
    host_tick(40);
    g_sd.host_readdir_takes(0);
    const int64_t took = jsvm_uptime_ms() - before;
    check((name + ": in time").c_str(), row.ended ? took >= 5000 && took < 5200 : took >= 4000 && took < 4200);
    check_eq((name + (row.ended ? ": is ended" : ": is followed")).c_str(), jsvm_script_ended(), row.ended);
    check_trail(name, mark, row.ended ? "in" : "in,out");
    jsvm_stop();
    host_settle();
  }
  g_sd.host_clear();
}

// A font that takes 10 us for each character, on a clock that no script reads.
bool slow_glyph_cb(const lv_font_t *font, lv_font_glyph_dsc_t *out, uint32_t letter, uint32_t next) {
  static int n = 0;
  if (++n % 100 == 0) host_clock_advance(1);
  const lv_font_t *plain = &lv_font_montserrat_14;
  return font->user_data == nullptr && plain->get_glyph_dsc(plain, out, letter, next);
}

// One call is enough for a text this long, so the time is asked for on the way through it.
void a_text_too_long_to_measure() {
  static lv_font_t slow = lv_font_montserrat_14;
  slow.get_glyph_dsc = slow_glyph_cb;
  slow.user_data = nullptr;
  const struct { int thousands; bool ended; } rows[] = {{400, false}, {600, true}};
  for (const auto &row : rows) {
    const std::string name = "a text of " + std::to_string(row.thousands) + ",000 characters";
    const Heap base = settled_heap();
    const size_t mark = host_serial_mark();
    check((name + ": evaluates").c_str(), run_script((std::string(kAt) + "const text = '1'.repeat(" + std::to_string(row.thousands) +
          "e3);\nsys.onExit(() => at('left'));\nlv.timer(20, () => { at('in'); try { lv.textWidth(text); } catch (e) { at('caught'); } at('out'); }, { once: true });").c_str()));
    lv_obj_set_style_text_font(lv_screen_active(), &slow, 0);
    const int64_t before = jsvm_uptime_ms();
    host_tick(40);
    const int64_t took = jsvm_uptime_ms() - before;
    check_eq((name + (row.ended ? ": is ended" : ": is measured")).c_str(), jsvm_script_ended(), row.ended);
    check_trail(name, mark, row.ended ? "in" : "in,out");
    if (row.ended && (took < 5000 || took > 5200)) bad((name + ": in time").c_str(), std::to_string(took) + " ms");
    else ok((name + ": in time").c_str());
    lv_obj_remove_local_style_prop(lv_screen_active(), LV_STYLE_TEXT_FONT, 0);
    jsvm_stop();
    host_settle();
    check((name + ": leaves nothing").c_str(), Heap{host_heap_live_bytes(), host_heap_live_blocks()} == base);
  }
}

void where_it_was_is_reported() {
  const size_t mark = host_serial_mark();
  ends("a named function", "sys.onExit(() => at('left'));\nconst spin = () => { while (true) {} };\nlv.timer(20, spin);", "");
  check("where it was is reported",
        host_serial_contains_since(mark, "[js] ERROR: InternalError: interrupted\n    at spin (<test>:3:"));
}

// Two calls that are one inside the other end together. What the outer one had left to do
// must not go on because the inner one was reported.
void one_inside_another() {
  const size_t mark = host_serial_mark();
  ends("a handler run from a handler", R"JS(
    sys.onExit(() => at("left"));
    const a = lv.button(lv.screen()), b = lv.button(lv.screen());
    a.on("click", () => { at("outer"); try { click(b); } catch (e) { at("caught"); } at("after"); });
    a.on("click", () => at("second of a"));
    b.on("click", () => { at("inner"); while (true) {} });
    b.on("click", () => at("second of b"));
  )JS", "outer,inner");
  check_eq("a handler run from a handler: each says so once, and the next in line is not tried", times(mark, "[js] ERROR: "), 3);
  ends("one time for both", R"JS(
    sys.onExit(() => at("left"));
    const spend = () => { for (let i = 0; i < 30; i++) sys.uptime(); };
    const a = lv.button(lv.screen()), b = lv.button(lv.screen());
    a.on("click", () => { spend(); click(b); while (true) {} });
    b.on("click", () => { at("inner"); spend(); });
  )JS", "inner");
}

void the_others_of_the_same_pass() {
  ends("timers that were due with it", R"JS(
    sys.onExit(() => at("left"));
    for (let i = 0; i < 3; i++) lv.timer(20, () => { at("in"); while (true) {} });
  )JS", "in");
}

// Slow is not stuck. A call that comes back by itself is not held against the script, however
// late, unless it begins something else that can take long. So these say `late` in a variable.
void what_is_not_ended() {
  struct { const char *name, *body, *want; } const kCases[] = {
      {"two slow timers have their own time", "for (const n of [1, 2]) lv.timer(20, () => { spend(30); at(n); }, { once: true });", "2,1"},
      {"so do an event, a timer and a promise",
       "lv.button(lv.screen()).on('click', () => { spend(30); at('click'); });\n"
       "lv.timer(20, () => { spend(30); at('timer'); Promise.resolve().then(() => { spend(30); at('job'); }); }, { once: true });",
       "click,timer,job"},
      {"a call that is late, but over", "lv.timer(20, () => { at('in'); spend(80); late = 1; }, { once: true });", "in,late"},
      {"a last job that is late, but over",
       "lv.timer(20, () => { Promise.resolve().then(() => { at('in'); spend(80); late = 1; }); }, { once: true });", "in,late"},
      {"the top level too", "at('in'); spend(80); late = 1;", "in,late"},
  };
  for (const auto &c : kCases) {
    settled_heap();
    const size_t mark = host_serial_mark();
    host_clock_run(100);
    check((std::string(c.name) + ": evaluates").c_str(),
          jsvm_start((std::string(kAt) + "var late = 0;\nconst spend = n => { while (n--) sys.uptime(); };\n" + c.body).c_str(), "<test>"));
    click_the_first();
    host_tick(40);
    host_clock_run(0);
    jsvm_repl_line("if (late) at('late')");
    check_trail(c.name, mark, c.want);
    check((std::string(c.name) + ": is not ended").c_str(), !jsvm_script_ended() && !times(mark, "ERROR"));
    jsvm_stop();
  }
  ends("but a job that leaves another waiting is late",
       "sys.onExit(() => at('left'));\n"
       "const spend = n => { while (n--) sys.uptime(); };\n"
       "lv.timer(20, () => { Promise.resolve().then(() => { at('one'); spend(50); }).then(() => at('two')); }, { once: true });",
       "one");
}

void add_throw_late() {
  JSValue global = JS_GetGlobalObject(jsvm_ctx);
  JS_SetPropertyStr(jsvm_ctx, global, "throwLate", JS_NewCFunction(jsvm_ctx, js_throw_late, "throwLate", 0));
  JS_SetPropertyStr(jsvm_ctx, global, "click", JS_NewCFunction(jsvm_ctx, js_click, "click", 1));
  JS_FreeValue(jsvm_ctx, global);
}

// An error that is thrown just before the time is up has its text and its place put into
// words after it, which takes memory from the allocator that looks at the time and can take
// script. It has a moment for that, and no more.
void an_error_that_is_reported_late() {
  const std::string place = "at throwLate (native)\n";
  const struct { const char *name, *text; std::string said; } rows[] = {
      {"an error that is reported late", "", "[js] ERROR: TypeError: " + kLongReason + "\n"},
      {"one whose text takes many turns of a loop",
       "Error.prototype.toString = function () { for (let i = 0; i < 30000; i++); return 'slow ' + this.message.length; };",
       "[js] ERROR: slow 201\n"},
      {"one whose text asks for the time in a native function",
       "Error.prototype.toString = () => 'size ' + fs.size('/none');", "[js] ERROR: size null\n"},
  };
  for (const auto &row : rows) {
    const std::string name = row.name;
    settled_heap();
    const size_t mark = host_serial_mark();
    run_script((std::string(kAt) + row.text).c_str());
    add_throw_late();
    jsvm_repl_line("lv.timer(20, () => throwLate(), { once: true }); 0");
    host_tick(40);
    check((name + ": has its text and its place").c_str(),
          host_serial_contains_since(mark, row.said.c_str()) && host_serial_contains_since(mark, place.c_str()));
    check((name + ": does not end the script").c_str(), !jsvm_script_ended() && !times(mark, kEnded));
    jsvm_stop();
  }

  for (const char *what : {"text", "stack"}) {
    const bool stack = strcmp(what, "stack") == 0;
    const std::string name = std::string("one that is late and whose ") + what + " never comes";
    settled_heap();
    const size_t mark = host_serial_mark();
    run_script((std::string(kAt) + "const spin = () => { while (true) { sys.uptime(); JSON.parse(text); } };\n"
                "const text = JSON.stringify(Array(9).fill('x'.repeat(900)));\n" +
                (stack ? "const late = { toString: () => 'text', get stack() { spin(); } };"
                       : "const late = { toString: spin };") +
                "lv.timer(20, () => { try { throwLate(); } catch (e) { throw late; } }, { once: true });").c_str());
    add_throw_late();
    const int64_t before = jsvm_uptime_ms();
    host_clock_run(10);
    host_tick(40);
    host_clock_run(0);
    const int64_t took = jsvm_uptime_ms() - before - 6000;
    check((name + ": ends the script").c_str(), jsvm_script_ended() && times(mark, kEnded) == 1);
    if (took >= 250 && took < 400) ok((name + ": after a quarter of a second").c_str());
    else bad((name + ": after a quarter of a second").c_str(), std::to_string(took) + " ms");
    jsvm_stop();
  }

  // That moment is for the words, and not for what the call, or the exit handlers, do next.
  settled_heap();
  size_t mark = host_serial_mark();
  run_script((std::string(kAt) + "const a = lv.button(lv.screen()), b = lv.button(lv.screen());\n"
              "a.on('click', () => { at('outer'); click(b); at('after'); });\n"
              "b.on('click', () => throwLate());").c_str());
  add_throw_late();
  click_the_first();
  check_trail("late inside another: what the outer call goes on with is late", mark, "outer");
  check("late inside another: and it is ended", jsvm_script_ended() && times(mark, kEnded) == 1);
  jsvm_stop();

  settled_heap();
  mark = host_serial_mark();
  run_script((std::string(kAt) + "sys.onExit(() => { throw new Error('the next'); });\nsys.onExit(() => throwLate());").c_str());
  add_throw_late();
  jsvm_stop();
  check("late in an exit handler: no other runs", !times(mark, "the next"));
  check("late in an exit handler: and that is said",
        host_serial_contains_since(mark, place.c_str()) && times(mark, "[js] the exit handlers had 2000 ms and were not done") == 1);
}

// The reasons of rejected promises share the time of one call, and the last of them gets no
// more than is left.
void a_rejection_that_is_reported_late() {
  settled_heap();
  const size_t mark = host_serial_mark();
  run_script("const text = JSON.stringify(Array(9).fill('x'.repeat(900)));\n"
             "lv.timer(20, () => {\n"
             "  Promise.reject({ toString() { for (let i = 0; i < 498; i++) sys.uptime(); return 'slow'; } });\n"
             "  Promise.reject({ toString() { while (true) { sys.uptime(); JSON.parse(text); } } });\n"
             "}, { once: true });");
  const int64_t before = jsvm_uptime_ms();
  host_clock_run(10);
  host_tick(40);
  host_clock_run(0);
  const int64_t took = jsvm_uptime_ms() - before;
  check("a late rejection: the one before it is said", times(mark, "nothing handled it: slow\n") == 1);
  check("a late rejection: ends the script", jsvm_script_ended());
  if (took >= 5000 && took < 5150) ok("a late rejection: when the time of the call is up");
  else bad("a late rejection: when the time of the call is up", std::to_string(took) + " ms");
  jsvm_stop();
}

// Nothing of a line is printed if its script was ended before all of it was there.
void a_log_that_is_ended() {
  settled_heap();
  size_t mark = host_serial_mark();
  const char kLog[] = "try { console.log('half', { toString() { while (true) {} } }); at('after'); } catch (e) { at('caught'); }";
  run_script((std::string(kAt) + "lv.timer(20, () => { " + kLog + " });").c_str());
  host_clock_run(100);
  host_tick(40);
  host_clock_run(0);
  check_trail("log: a text that never comes cannot be caught", mark, "");
  check("log: and leaves no half line", jsvm_script_ended() && !times(mark, "half"));
  check("log: where it was is reported", times(mark, "at toString (<test>:2:") == 1);
  jsvm_stop();

  // Here it runs out in the allocator, which takes the stack away: a script could catch that.
  ends("log: one that is ended by a hook", R"JS(
    let caught = false;
    sys.onExit(() => at(caught ? "caught" : "left"));
    lv.timer(20, () => { at("in"); try { console.log({ toString() { )JS" SLOW_CALLS R"JS( } }); } catch (e) { caught = true; } });
  )JS", "in");

  // The time of script is up here, and that of native functions is not.
  settled_heap();
  mark = host_serial_mark();
  run_script((std::string(kAt) + "sys.onExit(() => { " + kLog + " });").c_str());
  host_clock_run(100);
  jsvm_stop();
  host_clock_run(0);
  check_trail("log: nor in an exit handler", mark, "");
  check("log: which leaves no half line either", !times(mark, "half"));
}

// The line is a person's, who is there to see what became of it.
void a_line_over_serial() {
  settled_heap();
  const size_t mark = host_serial_mark();
  check("line: the script evaluates", run_script((std::string(kAt) + "lv.timer(20, () => at('tick'), { once: true });").c_str()));
  host_clock_run(100);
  jsvm_repl_line("at('in'); while (true) {}");
  jsvm_repl_line("new Promise(() => { while (true) {} }); 7");
  for (const char *line : {"({ toString() { " SLOW_CALLS " } })", "throw { toString() { " SLOW_CALLS " } }"}) {
    const int64_t before = jsvm_uptime_ms();
    jsvm_repl_line(line);
    const int64_t took = jsvm_uptime_ms() - before;
    if (took >= 5000 && took < 5500) ok("line: an answer whose text never comes is stopped in time");
    else bad("line: an answer whose text never comes is stopped in time", std::to_string(took) + " ms");
  }
  host_clock_run(0);
  check_eq("line: each is stopped", times(mark, kStopped), 4);
  check_eq("line: and answered", times(mark, "[repl] (unprintable)\n"), 1);
  check("line: the script is not ended", !jsvm_script_ended() && !times(mark, kEnded));
  jsvm_repl_line("(n => { const f = n => n ? f(n - 1) : 'deep'; return f(n); })(30)");
  check("line: the next one has its stack", host_serial_contains_since(mark, "[repl] deep\n"));
  host_tick(40);
  check_trail("line: and the script goes on", mark, "in,tick");
  jsvm_repl_line("lv.timer(20, () => { while (true) {} }); 0");
  host_clock_run(100);
  host_tick(40);
  host_clock_run(0);
  check("line: what it starts is the script's", jsvm_script_ended());
  jsvm_stop();
}

void an_exit_handler_that_hangs_as_well() {
  settled_heap();
  const size_t mark = host_serial_mark();
  const int64_t before = jsvm_uptime_ms();
  host_clock_run(100);
  run_script("const hang = () => { while (true) {} }; sys.onExit(hang); lv.timer(20, hang);");
  host_tick(40);
  jsvm_stop();
  host_clock_run(0);
  const int64_t took = jsvm_uptime_ms() - before;
  check("exit: the handler is stopped after its own two seconds",
        times(mark, "[js] the exit handlers had 2000 ms and were not done") == 1 && took >= 7000 && took < 8500);
}

// Its script has two seconds, but a save to a slow card that comes after them is let finish.
void an_exit_handler_with_slow_native_calls() {
  settled_heap();
  size_t mark = host_serial_mark();
  run_script((std::string(kAt) + "sys.onExit(() => at('never'));\n"
              "sys.onExit(() => { for (let i = 0; i < 35; i++) sys.uptime(); at(fs.write('/late', 'x')); });").c_str());
  host_clock_run(100);
  jsvm_stop();
  host_clock_run(0);
  check_trail("exit: a file is written after the two seconds, and then no other handler runs", mark, "true");

  settled_heap();
  mark = host_serial_mark();
  run_script("sys.onExit(() => { while (true) { sys.uptime(); fs.write('/late', 'x'); } });");
  const int64_t before = jsvm_uptime_ms();
  host_clock_run(100);
  jsvm_stop();
  host_clock_run(0);
  const int64_t took = jsvm_uptime_ms() - before;
  check("exit: one that writes for ever is stopped after five",
        times(mark, "[js] the exit handlers had 2000 ms and were not done") == 1 && took >= 5000 && took < 5500);
}

// The other suites fail if the layer does this anywhere. Here the test does.
void script_outside_of_a_call() {
  settled_heap();
  run_script("");
  const auto eval = [](const char *src) {
    JSValue r = JS_Eval(jsvm_ctx, src, strlen(src), "<outside>", JS_EVAL_TYPE_GLOBAL);
    const bool threw = JS_IsException(r);
    if (threw) JS_FreeValue(jsvm_ctx, JS_GetException(jsvm_ctx));
    JS_FreeValue(jsvm_ctx, r);
    return threw;
  };
  check("outside: a line of script runs", !eval("1"));
  check_eq("outside: and is counted", host_calls_outside(), 1);
  const size_t mark = host_serial_mark();
  check("outside: one that never returns is stopped", eval("while (true) {}"));
  check_eq("outside: and serial has why", times(mark, "[js] BUG: script was started outside of a JsvmScriptCall"), 1);
  check_eq("outside: that is counted too", host_calls_outside(), 1);

  JSValue o = JS_NewObject(jsvm_ctx);
  JS_SetPropertyStr(jsvm_ctx, o, "a", JS_NewInt32(jsvm_ctx, 1));
  JS_SetPropertyUint32(jsvm_ctx, o, 0, JS_NewInt32(jsvm_ctx, 1));
  JS_FreeValue(jsvm_ctx, JS_GetPropertyStr(jsvm_ctx, o, "a"));
  JS_FreeValue(jsvm_ctx, JS_GetPropertyUint32(jsvm_ctx, o, 0));
  JS_FreeCString(jsvm_ctx, JS_ToCString(jsvm_ctx, o));
  int32_t i;
  int64_t l;
  double d;
  JS_ToInt32(jsvm_ctx, &i, o);
  JS_ToInt64(jsvm_ctx, &l, o);
  JS_ToFloat64(jsvm_ctx, &d, o);
  JS_FreeValue(jsvm_ctx, o);
  JSContext *none;
  JS_ExecutePendingJob(JS_GetRuntime(jsvm_ctx), &none);
  JS_FreeValue(jsvm_ctx, JS_Call(jsvm_ctx, JS_UNDEFINED, JS_UNDEFINED, 0, nullptr));
  JS_FreeValue(jsvm_ctx, JS_GetException(jsvm_ctx));
  check_eq("outside: so is every other way into the engine", host_calls_outside(), 10);
  jsvm_stop();
}

int g_watched = 0;

void the_watch() {
  settled_heap();
  jsvm_set_watch([] { g_watched++; });
  run_script("for (let i = 0; i < 100000; i++);");
  check("watch: it is called while script runs", g_watched >= 9);
  const int before = g_watched;
  host_tick(100);  // in which no script runs
  check_eq("watch: and not otherwise", g_watched, before);
  jsvm_set_watch(nullptr);
  jsvm_repl_line("for (let i = 0; i < 100000; i++); 1");
  check_eq("watch: null ends it", g_watched, before);
  jsvm_stop();
}

void a_launch_by_a_script_that_throws() {
  settled_heap();
  const size_t mark = host_serial_mark();
  check("launch: the script fails", !run_script("sys.launch('/elsewhere.js'); throw new Error('no');"));
  check("launch: what it asked for is dropped", jsvm_take_pending_launch() == nullptr);
  check("launch: and that is said", host_serial_contains_since(mark, "[js] its sys.launch(\"/elsewhere.js\") is dropped\n"));
  jsvm_stop();
}

// ---- the component runtime --------------------------------------------------

std::string with_runtime(const std::string &body) {
  std::ifstream in(UI_RUNTIME_PATH);
  std::stringstream text;
  text << in.rdbuf();
  return text.str() + body;
}

void a_component_that_hangs() {
  struct { const char *name, *hangs; } const kWhere[] = {
      {"a click handler", "onClick: () => { at('in'); while (true) {} }"},
      {"a click handler that writes state first", "onClick: () => { at('in'); set(1); while (true) {} }"},
      {"a body, as it renders again", "onClick: () => { at('in'); setHang(true); }"},
  };
  for (const auto &w : kWhere) {
    ends(std::string("a component: ") + w.name, with_runtime(std::string(R"JS(
      const App = () => {
        const [n, set] = useState(0), [hang, setHang] = useState(false);
        useEffect(() => () => at("left"), []);
        if (hang) while (true) {}
        return h("button", { text: "x" + n, )JS") + w.hangs + R"JS( });
      };
      render(h(App));
    )JS"), "in");
  }
}

}  // namespace

int main() {
  jsvm_set_filesystem(&g_sd, nullptr);
  host_lvgl_begin();

  every_loop_from_every_place();
  every_slow_native_call();
  a_text_too_long_to_measure();
  a_folder_too_large_to_read();
  a_path_too_deep_to_follow();
  where_it_was_is_reported();
  one_inside_another();
  the_others_of_the_same_pass();
  what_is_not_ended();
  an_error_that_is_reported_late();
  a_rejection_that_is_reported_late();
  a_log_that_is_ended();
  a_line_over_serial();
  an_exit_handler_that_hangs_as_well();
  an_exit_handler_with_slow_native_calls();
  script_outside_of_a_call();
  the_watch();
  a_launch_by_a_script_that_throws();
  a_component_that_hangs();

  host_lvgl_end();
#ifndef SUITE
#define SUITE "test_runaway"
#endif
  return report(SUITE);
}
