// test_wifi.cpp — the arguments of fetch() and wifi.save(), and when the time is asked for.
//
// The first two keep state outside the VM, in g_fetch_* and in storage, and converting what
// they are given can run script that reaches the same state. The radio and the HTTP
// client are stubs, so nothing here says anything about a network.

#include "host_test.h"

#include "stubs/Preferences.h"
#include "stubs/WiFi.h"
#include "stubs/esp_sntp.h"

using namespace host_test;

namespace {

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
  // Its answer is thrown away by whoever fetches next.
  check("exit: the next script evaluates", run_script("fetch('http://next/').then(r => console.log('next=' + r.body));"));
  deliver();
  deliver();
  check_printed("exit: and gets its own answer", mark, "next", "http://next/");
  finish();
  check_eq("exit: nothing of them is leaked", host_heap_live_bytes(), base);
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
  a_fetch_from_the_url_of_another();
  a_url_that_throws_or_disconnects();
  saving_is_all_or_nothing();
  an_exit_handler_that_uses_the_radio();
  an_answer_that_hangs();
  a_scan_after_every_scan();
  every_function_is_known();
  a_sketch_that_asks_itself_is_left_alone();
  the_board_sketch_chooses_the_server();

  host_lvgl_end();
  return report("test_wifi");
}
