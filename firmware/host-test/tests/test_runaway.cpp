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
      {"a regular expression", "/^(a+)+$/.test('a'.repeat(60) + 'b');"},
      {"a getter among the props", "lv.label(lv.screen(), { get text() { while (true) {} } });"},
      {"a value that is converted", "lv.screen().set({ x: { valueOf() { while (true) {} } } });"},
      {"text that is logged", "while (true) console.log({ toString() { while (true) {} } });"},
      {"an error that cannot be printed",
       "throw { toString() { while (true) {} }, get stack() { while (true) {} } };"},
  };
  struct { const char *name, *body; bool at_start; } const kPlaces[] = {
      {"the top level", "hang();", true},
      {"a click", "lv.button(lv.screen()).on('click', hang).on('click', () => at('second handler'));", false},
      {"a timer", "lv.timer(20, hang);", false},
      {"a one-shot", "lv.timer(20, hang, { once: true });", false},
      {"a promise", "lv.timer(20, () => { Promise.resolve().then(hang); }, { once: true });", false},
  };
  for (const auto &place : kPlaces) {
    for (const auto &loop : kLoops) {
      // These return, and hang the queue. The top level is through by then, so that is an
      // app that got going.
      const bool queue = strstr(loop.body, "next") || strstr(loop.body, "await");
      const std::string name = std::string(loop.name) + ", from " + place.name;
      // A promise keeps what is thrown to itself, so nobody asks for the text of that.
      if (strstr(loop.body, "throw") && strcmp(place.name, "a promise") == 0) continue;
      ends(name, std::string(R"JS(
        sys.onExit(() => at("left"));
        const hang = () => { at("in"); sys.launch("/elsewhere.js"); )JS") + loop.body + " };\n" + place.body,
           queue && strcmp(place.name, "a click") == 0 ? "in,second handler" : "in", place.at_start && !queue);
    }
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
    b.on("click", () => { spend(); at("inner"); });
  )JS", "inner");
}

void the_others_of_the_same_pass() {
  ends("timers that were due with it", R"JS(
    sys.onExit(() => at("left"));
    for (let i = 0; i < 3; i++) lv.timer(20, () => { at("in"); while (true) {} });
  )JS", "in");
}

// Slow is not stuck. A call that comes back by itself is not held against the script,
// however late, since there is nothing to end any more.
void what_is_not_ended() {
  struct { const char *name, *body, *want; } const kCases[] = {
      {"two slow timers have their own time", "for (const n of [1, 2]) lv.timer(20, () => { spend(30); at(n); }, { once: true });", "2,1"},
      {"so do an event, a timer and a promise",
       "lv.button(lv.screen()).on('click', () => { spend(30); at('click'); });\n"
       "lv.timer(20, () => { spend(30); at('timer'); Promise.resolve().then(() => { spend(30); at('job'); }); }, { once: true });",
       "click,timer,job"},
      {"a call that is late, but over", "lv.timer(20, () => { spend(80); at('done'); }, { once: true });", "done"},
      {"a last job that is late, but over",
       "lv.timer(20, () => { Promise.resolve().then(() => { spend(80); at('done'); }); }, { once: true });", "done"},
      {"the top level too", "spend(80); at('done');", "done"},
  };
  for (const auto &c : kCases) {
    settled_heap();
    const size_t mark = host_serial_mark();
    host_clock_run(100);
    check((std::string(c.name) + ": evaluates").c_str(),
          jsvm_start((std::string(kAt) + "const spend = n => { while (n--) sys.uptime(); };\n" + c.body).c_str(), "<test>"));
    click_the_first();
    host_tick(40);
    host_clock_run(0);
    check_trail(c.name, mark, c.want);
    check((std::string(c.name) + ": is not ended").c_str(), !jsvm_script_ended() && !times(mark, "ERROR"));
    jsvm_stop();
  }
  ends("but a job that leaves another waiting is late",
       "sys.onExit(() => at('left'));\n"
       "const spend = n => { while (n--) sys.uptime(); };\n"
       "lv.timer(20, () => { Promise.resolve().then(() => { spend(50); at('one'); }).then(() => at('two')); }, { once: true });",
       "one");
}

// The line is a person's, who is there to see what became of it.
void a_line_over_serial() {
  settled_heap();
  const size_t mark = host_serial_mark();
  check("line: the script evaluates", run_script((std::string(kAt) + "lv.timer(20, () => at('tick'), { once: true });").c_str()));
  host_clock_run(100);
  jsvm_repl_line("at('in'); while (true) {}");
  jsvm_repl_line("new Promise(() => { while (true) {} }); 7");
  host_clock_run(0);
  check_eq("line: each is stopped", times(mark, kStopped), 2);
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

int g_watched = 0;

void the_watch() {
  settled_heap();
  jsvm_set_watch([] { g_watched++; });
  run_script("for (let i = 0; i < 100000; i++);");
  check("watch: it is called while script runs", g_watched >= 9);
  const int before = g_watched;
  host_tick(100);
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
  where_it_was_is_reported();
  one_inside_another();
  the_others_of_the_same_pass();
  what_is_not_ended();
  a_line_over_serial();
  an_exit_handler_that_hangs_as_well();
  the_watch();
  a_launch_by_a_script_that_throws();
  a_component_that_hangs();

  host_lvgl_end();
  return report("test_runaway");
}
