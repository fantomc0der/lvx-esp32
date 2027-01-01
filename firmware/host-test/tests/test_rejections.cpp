// test_rejections.cpp — a promise that is rejected and that nothing handles.
//
// What is said of one, when, how often, and what becomes of the promises that are kept until
// then. A rejection that nothing handles is a mistake in the script, so one that is handled
// must never be said. The one that fetch() makes is in test_wifi.

#include "host_test.h"

#include <sstream>

#include <lvgl.h>

#include "jsvm_internal.h"

using namespace host_test;

namespace {

const char kSaid[] = "[js] ERROR: a promise was rejected and nothing handled it: ";
const char kUnlisted[] = "[js] rejected promises that nothing handled and that are not listed: ";

// What was said since `mark`: the reasons with "|" between, and "+n" for those not listed.
std::string said(size_t mark) {
  std::istringstream lines(host_serial_since(mark));
  std::string line, out;
  while (std::getline(lines, line)) {
    if (line.rfind(kSaid, 0) == 0) out += (out.empty() ? "" : "|") + line.substr(strlen(kSaid));
    if (line.rfind(kUnlisted, 0) == 0) out += "+" + line.substr(strlen(kUnlisted));
  }
  return out;
}

void check_said(const std::string &name, size_t mark, const std::string &want) {
  const std::string got = said(mark);
  if (got == want) ok(name.c_str());
  else bad(name.c_str(), "wanted \"" + want + "\", got \"" + got + "\"");
}

struct Heap {
  size_t bytes, blocks;
  bool operator==(const Heap &o) const { return bytes == o.bytes && blocks == o.blocks; }
};

// What the first script leaves for good, LVGL's and the engine's, is not a leak.
Heap settled_heap() {
  run_script("");
  jsvm_stop();
  host_settle();
  return {host_heap_live_bytes(), host_heap_live_blocks()};
}

void check_heap(const std::string &name, const Heap &base) {
  host_settle();
  check((name + ": leaves nothing").c_str(), Heap{host_heap_live_bytes(), host_heap_live_blocks()} == base);
}

const char kSetup[] = R"JS(
  const fail = async what => { throw new Error(what); };
  const late = ms => new Promise(go => lv.timer(ms, go, { once: true }));
  const button = lv.button(lv.screen());
)JS";

// Runs `body`, taps the button it may have a handler on, and lets 100 ms pass.
bool play(const std::string &body) {
  const bool evaluated = run_script((kSetup + body).c_str());
  if (!evaluated) return false;
  lv_obj_send_event(lv_obj_get_child(lv_screen_active(), 0), LV_EVENT_CLICKED, nullptr);
  host_tick(100);
  return true;
}

struct Case { const char *name, *body, *want; };

const Case kCases[] = {
    // ---- nobody handles it
    {"an async function called at the top level", "fail('top');", "Error: top"},
    {"called from a timer", "lv.timer(20, () => { fail('timer'); }, { once: true });", "Error: timer"},
    {"called from an event handler", "button.on('click', () => { fail('event'); });", "Error: event"},
    {"which is itself the event handler", "button.on('click', async () => { throw new Error('event'); });", "Error: event"},
    {"called from a .then()", "Promise.resolve().then(() => { fail('then'); });", "Error: then"},
    {"one that throws after an await", "(async () => { await late(20); throw new Error('later'); })();", "Error: later"},
    {"Promise.reject()", "Promise.reject(new Error('reject'));", "Error: reject"},
    {"a .then() with no handler for it, said once for the chain", "fail('chain').then(() => {}).then(() => {});", "Error: chain"},
    {"a .finally(), which handles nothing", "fail('finally').finally(() => {});", "Error: finally"},
    {"a .catch() that throws", "fail('first').catch(() => { throw new Error('second'); });", "Error: second"},
    {"Promise.all(), which rejects itself", "Promise.all([fail('a'), fail('b')]);", "Error: a"},
    {"two of them, in their order", "fail('a'); fail('b');", "Error: a|Error: b"},
    {"one of them handled", "const p = [fail('a'), fail('b'), fail('c')]; p[1].catch(() => {});", "Error: a|Error: c"},
    {"a subclass of Promise", "class P extends Promise {} P.reject(new Error('sub'));", "Error: sub"},

    // ---- somebody does
    {"handled at once", "fail('no').catch(() => {});", ""},
    {"handled by the second argument of .then()", "fail('no').then(null, () => {});", ""},
    {"awaited inside try", "(async () => { try { await fail('no'); } catch (e) {} })();", ""},
    {"awaited inside try, and rejected later", "(async () => { try { await late(20).then(() => fail('no')); } catch (e) {} })();", ""},
    {"handled further down the chain", "fail('no').then(() => {}).finally(() => {}).catch(() => {});", ""},
    {"handled a few jobs later", "(async () => { const p = fail('no'); for (let i = 0; i < 9; i++) await null; p.catch(() => {}); })();", ""},
    {"handled by a job of a job", "const p = fail('no'); Promise.resolve().then(() => Promise.resolve().then(() => p.catch(() => {})));", ""},
    {"rejected in one timer and handled in another of the same pass", "let p; lv.timer(20, () => { p.catch(() => {}); }, { once: true }); lv.timer(20, () => { p = fail('no'); }, { once: true });", ""},
    {"Promise.allSettled()", "Promise.allSettled([fail('no'), Promise.reject(1), 2]);", ""},
    {"Promise.any() with a winner", "Promise.any([fail('no'), 1]);", ""},
    {"Promise.race() with a loser that rejects", "Promise.race([1, fail('no'), late(20).then(() => fail('no'))]);", ""},

    // ---- too late
    {"handled by a timer, when it has been said, and not taken back", "const p = fail('late'); lv.timer(20, () => { p.catch(() => {}); }, { once: true });", "Error: late"},
    {"and rejected again further down", "const p = fail('late'); lv.timer(20, () => { p.then(() => {}); }, { once: true });", "Error: late|Error: late"},

    // ---- any value
    {"a string", "Promise.reject('text');", "text"},
    {"undefined", "Promise.reject();", "undefined"},
    {"null", "Promise.reject(null);", "null"},
    {"an object", "Promise.reject({ toString: () => 'mine' });", "mine"},
    {"a Symbol", "Promise.reject(Symbol('s')); Promise.reject(Symbol());", "Symbol(s)|Symbol()"},
    {"an object whose toString() throws", "Promise.reject({ toString() { throw new Error('no'); } }); fail('next');", "(unprintable)|Error: next"},
    {"one whose stack throws", "Promise.reject({ toString: () => 'mine', get stack() { throw 1; } }); fail('next');", "mine|Error: next"},
    {"one whose toString() throws, and whose stack makes a call that would pass that on", "Promise.reject({ toString() { throw 1; }, get stack() { sys.heap(); Promise.reject('asked'); } });", "(unprintable)|asked"},
    {"an object with no prototype", "Promise.reject(Object.create(null));", "(unprintable)"},
    {"a Proxy", "Promise.reject(new Proxy({}, { get: (o, k) => k === 'toString' ? () => 'trapped' : undefined }));", "trapped"},
    {"a Proxy that was revoked", "const r = Proxy.revocable({}, {}); r.revoke(); Promise.reject(r.proxy); fail('next');", "(unprintable)|Error: next"},
    {"one whose toString() deletes every widget", "Promise.reject({ toString() { lv.screen().clean(); return 'gone'; } }); lv.label(lv.screen());", "gone"},
    {"one whose toString() handles the last and makes another that a job handles", "const last = {}; Promise.reject({ toString() { last.p.catch(() => {}); const q = fail('no'); Promise.resolve().then(() => q.catch(() => {})); return 'a'; } }); fail('b'); last.p = fail('no');", "a|Error: b"},
    {"one whose toString() handles the next", "const late2 = {}; Promise.reject({ toString() { late2.p.catch(() => {}); return 'a'; } }); late2.p = fail('no'); fail('c');", "a|Error: c"},
    {"one whose toString() rejects another, which waits its turn", "let n = 0; const o = { toString() { if (n < 3) Promise.reject(o); return 'again ' + n++; } }; Promise.reject(o);", "again 0|again 1|again 2|again 3"},
    {"one made in there and handled by a job", "Promise.reject({ toString() { (async () => { const p = fail('no'); await null; p.catch(() => {}); })(); return 'a'; } });", "a"},
    {"a promise for a reason", "Promise.reject(Promise.resolve());", "[object Promise]"},

    // ---- many
    {"as many as are listed", "for (let i = 0; i < 5; i++) Promise.reject(i);", "0|1|2|3|4"},
    {"one more than that", "for (let i = 0; i < 6; i++) Promise.reject(i);", "0|1|2|3|4+1"},
    {"ten thousand", "for (let i = 0; i < 10000; i++) Promise.reject(i);", "0|1|2|3|4+9995"},
    {"ten thousand that are handled at once", "for (let i = 0; i < 10000; i++) Promise.reject(i).catch(() => {});", ""},
    {"three thousand that are handled together", "Promise.all(Array.from({ length: 3000 }, (_, i) => Promise.reject(i))).catch(() => {});", ""},
    {"two hundred that are handled a job later", "const all = Array.from({ length: 200 }, (_, i) => Promise.reject(i)); Promise.resolve().then(() => all.forEach(p => p.catch(() => {})));", ""},
    {"all but the last of two hundred", "const all = Array.from({ length: 200 }, (_, i) => Promise.reject(i)); Promise.resolve().then(() => all.slice(0, -1).forEach(p => p.catch(() => {})));", "+1"},
    {"each pass has its own", "for (const ms of [20, 40]) lv.timer(ms, () => { for (let i = 0; i < 6; i++) Promise.reject(ms + i); }, { once: true });", "20|21|22|23|24+1|40|41|42|43|44+1"},
};

void every_case() {
  for (const Case &c : kCases) {
    const Heap base = settled_heap();
    const size_t mark = host_serial_mark();
    check((std::string(c.name) + ": evaluates").c_str(), play(c.body));
    check_said(c.name, mark, c.want);
    jsvm_repl_line("fail === undefined");
    check((std::string(c.name) + ": and no exception is left").c_str(), !JS_HasException(jsvm_ctx));
    check((std::string(c.name) + ": and the script goes on").c_str(), host_serial_contains_since(mark, "[repl] false\n"));
    jsvm_stop();
    check_said(std::string(c.name) + ": and nothing more is said as it ends", mark, c.want);
    check_heap(c.name, base);
  }
}

// In the form that an error has which a callback throws: the text, and then where it was.
void it_has_the_place() {
  const size_t mark = host_serial_mark();
  run_script("const boom = async () => {\n  throw new Error('here');\n};\nboom();");
  check("the place is said", host_serial_contains_since(mark, (std::string(kSaid) + "Error: here\n    at boom (<test>:2:").c_str()));
  check("after the line about the evaluation",
        host_serial_since(mark).find("eval ok") < host_serial_since(mark).find(kSaid));
  jsvm_stop();
}

// The list would be drawn for a frame after its dropdown is out of sight.
void a_text_that_moves_a_dropdown_away() {
  run_script("");
  jsvm_repl_line("globalThis.dd = lv.dropdown(lv.screen(), { options: ['a', 'b'] }); dd.open(); 0");
  jsvm_pump();
  lv_obj_t *dd = lv_obj_get_child(lv_screen_active(), 0);
  check("moves a dropdown away: whose list is open", lv_dropdown_is_open(dd));
  jsvm_repl_line("Promise.reject({ toString() { dd.set({ x: 5000 }); return 'away'; } }); 0");
  jsvm_pump();
  check("moves a dropdown away: and closed in the same pass", !lv_dropdown_is_open(dd));
  jsvm_stop();
}

void a_line_over_serial() {
  run_script("");
  const size_t mark = host_serial_mark();
  jsvm_repl_line("Promise.reject(new Error('typed'))");
  check("line: its answer is the promise", host_serial_since(mark) == "[repl] [object Promise]\n");
  host_settle();
  check_said("line: and then what became of it", mark, "Error: typed");
  jsvm_repl_line("globalThis.p = Promise.reject(new Error('no')); 1");
  jsvm_repl_line("p.catch(() => {}); 2");
  host_settle();
  check_said("line: another line of the same pass can handle one", mark, "Error: typed");
  jsvm_stop();
}

// Whatever is left when a script goes is said then, since no job of it will run any more.
void as_the_script_ends() {
  const Case kEnds[] = {
      {"one that is waiting when the script is replaced", "", "Error: waiting"},
      {"one that an exit handler makes", "sys.onExit(() => { fail('exit'); });", "Error: waiting|Error: exit"},
      {"an exit handler that is async", "sys.onExit(async () => { throw new Error('exit'); });", "Error: waiting|Error: exit"},
      {"one that an exit handler handles", "sys.onExit(() => { waiting.catch(() => {}); });", ""},
      {"one that a job would have handled", "sys.onExit(async () => { const p = fail('exit'); await null; p.catch(() => {}); });", "Error: waiting|Error: exit"},
      {"many of them", "sys.onExit(() => { for (let i = 0; i < 99; i++) Promise.reject(i); });", "Error: waiting|0|1|2|3+95"},
      {"one that makes another as it is said", "sys.onExit(() => { Promise.reject({ toString() { Promise.reject(1); return 'o'; } }); });", "Error: waiting|o"},
      {"one that makes another and handles it as it is said", "sys.onExit(() => { Promise.reject({ toString() { Promise.reject(1).catch(() => {}); return 'o'; } }); fail('behind'); });", "Error: waiting|o|Error: behind"},
      {"one that makes a hundred as it is said", "sys.onExit(() => { Promise.reject({ toString() { for (let i = 0; i < 100; i++) Promise.reject(i); return 'o'; } }); });", "Error: waiting|o"},
      {"one that adds an exit handler as it is said", "sys.onExit(() => { Promise.reject({ toString() { sys.onExit(() => {}); return 'o'; } }); });", "Error: waiting|o"},
  };
  for (const Case &c : kEnds) {
    const Heap base = settled_heap();
    const size_t mark = host_serial_mark();
    check((std::string(c.name) + ": evaluates").c_str(), run_script((std::string(kSetup) + c.body).c_str()));
    jsvm_repl_line("globalThis.waiting = fail('waiting'); 0");
    jsvm_stop();
    check_said(c.name, mark, c.want);
    check((std::string(c.name) + ": is not cut short").c_str(), !host_serial_contains_since(mark, "the exit handlers had"));
    check_heap(c.name, base);
    const size_t after = host_serial_mark();
    run_script("");
    jsvm_stop();
    check_said(std::string(c.name) + ": the next script hears nothing of it", after, "");
  }
}

// The supervisor goes on to the next script, and no job of this one runs.
void an_evaluation_that_throws() {
  const Heap base = settled_heap();
  const size_t mark = host_serial_mark();
  check("throws: it fails", !jsvm_start("sys.onExit(() => Promise.reject(3)); Promise.reject(1); Promise.reject(2).catch(() => {}); throw new Error('no');", "<test>"));
  check_said("throws: what threw is said first", mark, "");
  jsvm_stop();
  check_said("throws: and then what it had rejected", mark, "1");
  check_heap("throws", base);
}

// The clock moves by itself here, 100 ms each time something reads it.
void what_hangs() {
  const char kHangs[] = "const hangs = { toString() { while (true) {} } };\n";
  const char kEnded[] = "[js] ERROR: the script did not return for 5000 ms and was ended\n";
  {
    const Heap base = settled_heap();
    const size_t mark = host_serial_mark();
    run_script((std::string(kHangs) + "lv.timer(20, () => { Promise.reject(hangs); Promise.reject(hangs); Promise.reject(1); }, { once: true });").c_str());
    const int64_t before = jsvm_uptime_ms();
    host_clock_run(100);
    host_tick(40);
    host_clock_run(0);
    const int64_t took = jsvm_uptime_ms() - before;
    check("hangs: the script is ended", jsvm_script_ended() && host_serial_contains_since(mark, kEnded));
    check("hangs: after one time for all of them", took >= 5000 && took < 7500);
    check_said("hangs: and the others are counted", mark, "(unprintable)+2");
    jsvm_stop();
    check_heap("hangs", base);
  }
  {
    const Heap base = settled_heap();
    const size_t mark = host_serial_mark();
    run_script((std::string(kHangs) + "sys.onExit(() => { Promise.reject(hangs); Promise.reject(hangs); });").c_str());
    const int64_t before = jsvm_uptime_ms();
    host_clock_run(100);
    jsvm_stop();
    host_clock_run(0);
    const int64_t took = jsvm_uptime_ms() - before;
    check("hangs as it ends: after the time of the exit handlers", took >= 2000 && took < 3500);
    check_said("hangs as it ends: and the other is counted", mark, "(unprintable)+1");
    check("hangs as it ends: the handlers were done", !host_serial_contains_since(mark, "the exit handlers had"));
    check_heap("hangs as it ends", base);
  }
  // The engine takes what ends the script for the promise's own error, so this is the only
  // word of where it was.
  for (const bool at_start : {true, false}) {
    const std::string name = at_start ? "a promise that hangs at the top level" : "a promise that hangs in a timer";
    const Heap base = settled_heap();
    const size_t mark = host_serial_mark();
    const std::string body = "const spin = () => { while (true) {} };\n";
    host_clock_run(100);
    jsvm_start((body + (at_start ? "new Promise(spin);" : "lv.timer(20, () => { new Promise(spin); });")).c_str(), "<test>");
    host_tick(40);
    host_clock_run(0);
    check((name + ": is ended").c_str(), host_serial_contains_since(mark, kEnded));
    check_said(name + ": of which that is said", mark, "");
    jsvm_stop();
    check_said(name + ": and where it was, as the script goes", mark, "InternalError: interrupted");
    check((name + ": with the place").c_str(), host_serial_contains_since(mark, "interrupted\n    at spin (<test>:1:"));
    check_heap(name, base);
  }
}

}  // namespace

int main() {
  host_lvgl_begin();

  every_case();
  it_has_the_place();
  a_text_that_moves_a_dropdown_away();
  a_line_over_serial();
  as_the_script_ends();
  an_evaluation_that_throws();
  what_hangs();

  host_lvgl_end();
  return report("test_rejections");
}
