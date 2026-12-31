// test_exit.cpp — sys.onExit(): what a script gets to do as it is left.
//
// The supervisor (jsvm_app.cpp) is not compiled here. Every way it has of leaving a
// script comes down to jsvm_stop() at the end of a pass of loop(), or to jsvm_start()
// with a script still up, so those two are what the cases go through, and leave_for()
// is the part of jsvm_app_service() that collects a launch.

#include "host_test.h"

#include <fstream>
#include <sstream>

#include <lvgl.h>

#include "jsvm_internal.h"

using namespace host_test;

namespace {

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

const char kAt[] = "const at = what => console.log('at=' + what);\n";

bool run(const std::string &body) { return run_script((kAt + body).c_str()); }

const char kCutShort[] = "[js] the exit handlers had 2000 ms and were not done: something may not be saved\n";

// Runs `body`, leaves it, and compares what was printed. Whatever a handler did, nothing
// of the script may be left: no widget, no LVGL timer, no memory, no launch to come, and
// no line from it later.
void leaves(const std::string &name, const std::string &body, const std::string &want, bool cut_short = false) {
  // What the first script leaves for good, LVGL's and the engine's, is not a leak.
  run("");
  jsvm_stop();
  host_settle();
  const size_t base = host_heap_live_bytes(), blocks = host_heap_live_blocks();
  int timers = 0;
  for (lv_timer_t *t = lv_timer_get_next(nullptr); t; t = lv_timer_get_next(t)) timers++;

  const size_t mark = host_serial_mark();
  check((name + ": evaluates").c_str(), run(body));
  jsvm_stop();
  check_trail(name, mark, want);
  check((name + (cut_short ? ": is cut short" : ": is not cut short")).c_str(),
        host_serial_contains_since(mark, kCutShort) == cut_short);
  check((name + ": no launch is left").c_str(), jsvm_take_pending_launch() == nullptr);
  check_eq((name + ": no widget is left").c_str(), lv_obj_get_child_count(lv_screen_active()), 0);
  int timers_left = 0;
  for (lv_timer_t *t = lv_timer_get_next(nullptr); t; t = lv_timer_get_next(t)) timers_left++;
  check_eq((name + ": no timer is left").c_str(), timers_left, timers);
  check_eq((name + ": no memory is left").c_str(), host_heap_live_bytes(), base);
  check_eq((name + ": no block is left").c_str(), host_heap_live_blocks(), blocks);

  const size_t after = host_serial_mark();
  host_tick(200);
  jsvm_stop();
  check_trail(name + ": nothing of it runs later", after, "");
}

void the_order_and_the_count() {
  leaves("the newest goes first, each once, with nothing", R"JS(
    const said = name => function (...args) { at(name + args.length + (this === undefined || this === globalThis)); return 7; };
    sys.onExit(said("a"));
    sys.onExit(said("b"));
    sys.onExit(said("c"));
  )JS", "c0true,b0true,a0true");
  leaves("one that is given twice runs twice", R"JS(
    const f = () => at("f");
    sys.onExit(f);
    sys.onExit(f);
  )JS", "f,f");
  leaves("there need not be any", "at('up');", "up");
}

void taking_one_back() {
  leaves("the function onExit() returns takes its handler back", R"JS(
    const offs = ["a", "b", "c", "d"].map(n => sys.onExit(() => at(n)));
    at(offs[1]() === undefined);
    offs[3]();
    offs[3]();
  )JS", "true,c,a");
  leaves("and only that one of two that are the same", R"JS(
    const f = () => at("f");
    const first = sys.onExit(f);
    sys.onExit(f);
    first();
    first();
  )JS", "f");
  leaves("a handler can take back one that has yet to run", R"JS(
    const off = sys.onExit(() => at("never"));
    sys.onExit(() => { at("b"); off(); });
  )JS", "b");
  leaves("and itself, and one that has run, which does nothing", R"JS(
    sys.onExit(() => at("a"));
    const mine = sys.onExit(() => { at("b"); theirs(); mine(); });
    const theirs = sys.onExit(() => at("c"));
  )JS", "c,b,a");
  leaves("one that only its own handler refers to goes with it", R"JS(
    for (let i = 0; i < 50; i++) { const off = sys.onExit(() => off()); if (i % 2) off(); }
    at("made");
  )JS", "made");
}

void what_a_handler_may_do() {
  leaves("a handler finds everything as it was", R"JS(
    const l = lv.label(lv.screen(), { text: "here" });
    const s = lv.slider(lv.screen(), { range: [0, 100], value: 40 });
    sys.onExit(() => at(l.index() + " " + s.value() + " " + fs.available()));
  )JS", "0 40 true");
  leaves("what it makes goes with the rest", R"JS(
    const once = lv.timer(50, () => at("once fired"), { once: true });
    once.stop();
    sys.onExit(() => {
      const b = lv.button(lv.screen(), { text: "late" });
      b.on("click", () => {});
      lv.screen().on("click", () => {}).set({ bg: "#123456" });
      lv.timer(10, () => at("timer fired"));
      lv.timer(10, () => at("one-shot fired"), { once: true });
      once.restart();
      lv.screen().clean();
      lv.label(lv.screen(), { text: "later still" });
      at("made");
    });
  )JS", "made");
  leaves("a promise is not waited for", R"JS(
    sys.onExit(async () => { at("before"); await null; at("after"); });
    sys.onExit(() => new Promise(done => { at("made"); done(); }).then(() => at("then")));
  )JS", "made,before");
  leaves("one that a handler adds runs next", R"JS(
    sys.onExit(() => at("a"));
    sys.onExit(() => { at("b"); sys.onExit(() => at("added")); });
  )JS", "b,added,a");
}

void a_handler_that_throws() {
  const size_t mark = host_serial_mark();
  leaves("the others run after one that throws", R"JS(
    sys.onExit(() => at("a"));
    sys.onExit(() => { throw new Error("no room on the card"); });
    sys.onExit(() => { throw null; });
    sys.onExit(() => at("d"));
  )JS", "d,a");
  check("and it is reported", host_serial_contains_since(mark, "[js] ERROR: Error: no room on the card\n"));
}

// Where the script goes is settled by then. A request that stayed would send the board
// away from the next script as soon as that was up.
void a_handler_that_launches() {
  const size_t mark = host_serial_mark();
  leaves("a launch from a handler does nothing", R"JS(
    sys.onExit(() => {
      at(sys.launch("/elsewhere.js"));
      try { sys.launch("/" + "x".repeat(200)); } catch (e) { at(e.name); }
    });
  )JS", "undefined,RangeError");
  check("and says so", host_serial_contains_since(
      mark, "[js] sys.launch(\"/elsewhere.js\") does nothing: the script is being left already\n"));
  run("sys.launch('/next.js');");
  const char *next = jsvm_take_pending_launch();
  check("the next script can launch again", next && strcmp(next, "/next.js") == 0);
  jsvm_stop();
}

// The clock moves by itself here, 100 ms each time the layer asks what time it is.
void a_handler_that_never_returns() {
  const size_t start = host_serial_mark();
  const std::string first = "sys.onExit(() => at('never'));\n";
  struct { const char *name, *body, *want; } const kCases[] = {
      {"a loop", "sys.onExit(() => { at('in'); while (true) {} });", "in"},
      {"a loop that catches everything",
       "sys.onExit(() => { at('in'); while (true) { try { while (true) {} } catch (e) { at('caught'); } finally { at('finally'); } } });", "in"},
      {"a call that never ends", "const f = () => { for (;;) g(); }, g = () => {}; sys.onExit(() => { at('in'); f(); });", "in"},
      {"a loop in an async function", "sys.onExit(async () => { at('in'); while (true) {} });", "in"},
      {"loops inside promises", "sys.onExit(() => { at('in'); while (true) new Promise(() => { while (true) {} }); });", "in"},
      {"loops inside promises, in a loop that catches",
       "sys.onExit(() => { at('in'); while (true) { try { new Promise(() => { while (true) {} }); } catch (e) {} } });", "in"},
      {"a regular expression", "sys.onExit(() => { at('in'); /^(a+)+$/.test('a'.repeat(60) + 'b'); at('out'); });", "in"},
      {"an error that cannot be printed",
       "sys.onExit(() => { at('in'); throw { toString() { while (true) {} }, get stack() { while (true) {} } }; });", "in"},
      {"a handler that adds itself again",
       "let n = 0; const again = () => { n++; sys.uptime(); sys.onExit(again); }; sys.onExit(again); at('in');", "in"},
      {"one that is slow in a single call", "sys.onExit(() => { for (let i = 0; i < 30; i++) sys.uptime(); at('done'); });", "done"},
  };
  for (const auto &c : kCases) {
    host_clock_run(0);
    const int64_t before = jsvm_uptime_ms();
    host_clock_run(100);
    leaves(c.name, first + c.body, c.want, true);
    host_clock_run(0);
    // Two seconds for the handlers, and what else reads the clock meanwhile: the 30
    // readings of the last case, one for each call into a script, and the 200 ms leaves()
    // lets pass at the end.
    check((std::string(c.name) + ": takes about as long as it may").c_str(),
          jsvm_uptime_ms() - before >= 2000 && jsvm_uptime_ms() - before < 4500);
  }
  check("where a handler was when it was stopped is reported",
        host_serial_contains_since(start, "[js] ERROR: InternalError: interrupted\n    at <anonymous> (<test>:3:"));
  host_clock_run(100);
  leaves("the next script has the whole time again",
         "sys.onExit(() => at('a')); sys.onExit(() => { for (let i = 0; i < 10; i++) sys.uptime(); at('b'); });", "b,a");
  host_clock_run(0);
}

void a_script_that_does_not_evaluate() {
  run("");
  jsvm_stop();
  host_settle();
  const size_t base = host_heap_live_bytes(), mark = host_serial_mark();
  check("a script that throws is a failure", !run(R"JS(
    let settings = {};
    sys.onExit(() => at("defaults written"));
    settings = JSON.parse("{");
  )JS"));
  jsvm_stop();
  check_trail("its handlers do not run", mark, "");
  check_eq("and leave nothing", host_heap_live_bytes(), base);
}

// ---- the ways out -----------------------------------------------------------

// The end of jsvm_app_service().
bool leave_for(const char *next) {
  const char *asked = jsvm_take_pending_launch();
  if (!asked || strcmp(asked, "/next.js") != 0) return false;
  return run(next);
}

const char kReads[] = "at('next reads ' + fs.read('/state'));";

// sys.launch() only asks. The script goes on to the end of what it was doing, a handler
// or a timer or a job, and what it did there is saved too.
void every_place_a_script_can_launch_from() {
  struct { const char *name, *body; } const kFrom[] = {
      {"the top level", "go();"},
      {"a timer", "lv.timer(20, go);"},
      {"a one-shot", "lv.timer(20, go, { once: true });"},
      {"a promise", "Promise.resolve().then(go);"},
      {"an event handler", "globalThis.button = lv.button(lv.screen()).on('click', go);"},
      {"an event handler that deletes its widget", "const b = lv.button(lv.screen()).on('click', () => { b.delete(); go(); });"},
  };
  for (const auto &from : kFrom) {
    const std::string name = std::string("launched from ") + from.name;
    g_sd.host_clear();
    const size_t mark = host_serial_mark();
    check((name + ": evaluates").c_str(), run(std::string(R"JS(
      let state = "old";
      sys.onExit(() => { at("leaving"); fs.write("/state", state); });
      const go = () => { sys.launch("/next.js"); at("asked"); state = "new"; };
    )JS") + from.body));
    if (lv_obj_get_child_count(lv_screen_active()))
      lv_obj_send_event(lv_obj_get_child(lv_screen_active(), 0), LV_EVENT_CLICKED, nullptr);
    // Once: a repeating timer would ask again.
    if (!host_serial_contains_since(mark, "at=asked")) host_tick(20);
    check_trail(name + ": the handler waits", mark, "asked");
    check((name + ": and goes").c_str(), leave_for(kReads));
    check_trail(name, mark, "asked,leaving,next reads new");
    jsvm_stop();
    host_settle();
  }
}

// A reload, a push, the corner button and a long-press of BOOT stop the script without
// its having asked, between two passes. jsvm_start() on its own does too.
void a_script_that_did_not_ask() {
  for (const bool stopped : {true, false}) {
    const std::string name = stopped ? "stopped" : "replaced";
    g_sd.host_clear();
    const size_t mark = host_serial_mark();
    check((name + ": evaluates").c_str(), run(R"JS(
      let level = 0;
      const save = lv.timer(600, () => { at("timer"); fs.write("/state", String(level)); }, { once: true });
      lv.timer(100, () => { if (level < 3) { level++; save.restart(); } });
      sys.onExit(() => fs.write("/state", String(level)));
    )JS"));
    host_tick(400);
    if (stopped) jsvm_stop();
    check((name + ": the next one evaluates").c_str(), run(kReads));
    check_trail(name + ": what the timer had yet to save is saved", mark, "next reads 3");
    jsvm_stop();
    host_settle();
  }
}

// ---- the component runtime --------------------------------------------------

std::string with_runtime(const std::string &body) {
  std::ifstream in(UI_RUNTIME_PATH);
  std::stringstream text;
  text << in.rdbuf();
  return text.str() + body;
}

void trees_are_unmounted() {
  leaves("the cleanups of every tree run, with its widgets there", with_runtime(R"JS(
    const Part = ({ name }) => {
      const w = useRef(null);
      useEffect(() => () => at(name + " " + w.current.index()), []);
      useInterval(() => at("tick"), 50);
      return h("label", { ref: w, text: name });
    };
    const pane = lv.obj(lv.screen()), side = lv.obj(lv.screen());
    render(h("obj", null, h(Part, { name: "a" }), h(Part, { name: "b" })), pane);
    render(h(Part, { name: "c" }), side);
  )JS"), "a 0,b 1,c 0");
  leaves("the app's own handlers run before them, whenever they were added", with_runtime(R"JS(
    const w = { current: null };
    sys.onExit(() => at("before " + (w.current !== null)));
    const App = () => {
      useEffect(() => sys.onExit(() => at("in an effect")), []);
      useEffect(() => () => at("cleanup"), []);
      return h("label", { ref: w });
    };
    const pane = lv.obj(lv.screen());
    render(h(App), pane);
    sys.onExit(() => at("after " + (w.current !== null)));
  )JS"), "after true,in an effect,before true,cleanup");
  leaves("a cleanup may throw, write state, render and update", with_runtime(R"JS(
    const panes = [0, 1, 2].map(() => lv.obj(lv.screen()));
    let handle, set;
    const Other = () => { const [n, setN] = useState(0); set = setN; useEffect(() => () => at("other " + n), []); return h("label", null, "x"); };
    const App = () => {
      useEffect(() => () => { throw new Error("no"); }, []);
      useEffect(() => () => { set(1); handle.update(h(App)); render(h(Other), panes[2]); at("cleanup"); }, []);
      return h("label", null, "x");
    };
    handle = render(h(App), panes[0]);
    render(h(Other), panes[1]);
  )JS"), "cleanup,other 0");
  host_clock_run(100);
  leaves("a cleanup that never returns is stopped", with_runtime(R"JS(
    const App = ({ f }) => { useEffect(() => f, []); return h("label", null, "x"); };
    render([h(App, { f: () => { at("in"); while (true) {} } }), h(App, { f: () => at("never") })], lv.obj(lv.screen()));
  )JS"), "in", true);
  host_clock_run(0);
}

}  // namespace

int main() {
  jsvm_set_filesystem(&g_sd, nullptr);
  host_lvgl_begin();

  the_order_and_the_count();
  taking_one_back();
  what_a_handler_may_do();
  a_handler_that_throws();
  a_handler_that_launches();
  a_handler_that_never_returns();
  a_script_that_does_not_evaluate();
  every_place_a_script_can_launch_from();
  a_script_that_did_not_ask();
  trees_are_unmounted();

  host_lvgl_end();
  return report("test_exit");
}
