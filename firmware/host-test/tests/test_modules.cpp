// test_modules.cpp — the sys and fs modules.
//
// Both are compiled into the host target, and until this suite existed neither
// had a single assertion over it: the stubs behind them were exercised only
// incidentally, by whatever the other suites happened to touch. Compiling code
// with no tests over it is the weaker half of "covered", so this closes it.
//
// It also gives the stub setters a caller. host_set_fps()/host_set_battery() and
// the Preferences store exist so that a script's view of the device can be
// arranged from the test, and an unused setter is a setter that has never been
// shown to work.

#include "host_test.h"

#include <cerrno>
#include <cmath>
#include <fstream>
#include <sstream>

#include "stubs/FS.h"
#include "stubs/Preferences.h"
#include "fat_path.h"
#include "write_file.h"

using namespace host_test;

namespace {

// The two filesystems the fs bindings operate on. Registered once; the
// card-then-flash fallback and the "flash:" prefix are what make two necessary.
fs::FS g_sd;
fs::FS g_flash;

// ---- sys, and the host hooks behind it -------------------------------------

void sys_reports_what_the_hooks_say() {
  host_set_fps(42);
  expect_output("sys: fps() reports what the host hook returns",
                "console.log('fps=' + sys.fps());", "fps=42");

  host_set_battery(3.87f);
  expect_output("sys: battery() reports the host hook's voltage",
                "console.log('batt=' + (sys.battery() > 3.8 && sys.battery() < 3.9));",
                "batt=true");

  // NAN is how a host says "no reading available" (the ADC2/WiFi conflict on the
  // real board), and it has to surface to scripts as null rather than as NaN.
  host_set_battery(NAN);
  expect_output("sys: an unavailable battery reads back as null",
                "console.log('battnull=' + (sys.battery() === null));", "battnull=true");
  host_set_battery(4.05f);
}

void sys_backlight_clamps_and_reaches_the_host() {
  host_hooks_reset();

  // Clamping is documented as the binding's job, so the hook should only ever
  // see 0..100 however the script misbehaves. Each bound is checked on its own
  // rather than after a sequence, so the assertion cannot pass because some
  // later call happened to leave the right value behind.
  if (!run_script("sys.backlight(50);")) {
    bad("sys: backlight script evaluates", "evaluation threw");
  } else {
    ok("sys: backlight script evaluates");
    check_eq("sys: an in-range value passes through", (int)host_backlight(), 50);
    check_eq("sys: backlight reached the host once", host_backlight_call_count(), 1);
  }
  jsvm_stop();
  host_settle();

  // Each clamp case starts from a resting value that is NOT the bound it expects,
  // and counts the calls, so it cannot pass on a leftover value or on a script that
  // threw before reaching sys.backlight(). host_hooks_reset() rests at 100, which is
  // one of the bounds under test, so the upper case is seeded away from it first.
  host_hooks_reset();
  if (!run_script("sys.backlight(10); sys.backlight(999);")) {
    bad("sys: upper-clamp script evaluates", "evaluation threw");
  } else {
    ok("sys: upper-clamp script evaluates");
    check_eq("sys: both calls reached the host", host_backlight_call_count(), 2);
    check_eq("sys: a value above 100 clamps to 100", (int)host_backlight(), 100);
  }
  jsvm_stop();
  host_settle();

  host_hooks_reset();
  if (!run_script("sys.backlight(-40);")) {
    bad("sys: lower-clamp script evaluates", "evaluation threw");
  } else {
    ok("sys: lower-clamp script evaluates");
    check_eq("sys: the call reached the host", host_backlight_call_count(), 1);
    check_eq("sys: a negative value clamps to 0", (int)host_backlight(), 0);
  }
  jsvm_stop();
  host_settle();
}

// Runs first, while no level has been set in this process.
void sys_backlight_reads_the_default_before_any_is_set() {
  host_hooks_reset();
  expect_output("sys: backlight() before any level is set reads the default",
                "console.log('bl=' + sys.backlight());",
                ("bl=" + std::to_string(kJsvmDefaultBacklight)).c_str());
  check_eq("sys: reading the level does not set one", host_backlight_call_count(), 0);
}

// What is read is what the panel was given, not what was asked for, so writing
// back what was read changes nothing.
void sys_backlight_reads_the_level_in_force() {
  host_hooks_reset();
  expect_output("sys: backlight() reads the level in force",
                R"JS(
                  const seen = [30, 0, 62.7, -5, 999].map(v => {
                    const set = sys.backlight(v);
                    const reads = sys.backlight();
                    sys.backlight(reads);
                    return set === undefined && sys.backlight() === reads ? reads : "bad";
                  });
                  console.log('bl=' + seen);
                )JS",
                "bl=30,0,62,0,100");
  check_eq("sys: only the ten writes reached the host", host_backlight_call_count(), 10);

  // The level is the panel's and not the script's: what puts it back between
  // apps is the supervisor, through this same function.
  expect_output("sys: the level outlives the script", "console.log('bl=' + sys.backlight());", "bl=100");
  host_hooks_reset();
  jsvm_set_backlight(45);
  check_eq("sys: a level the host sets reaches the hook", (int)host_backlight(), 45);
  expect_output("sys: a script reads the level the host set", "console.log('bl=' + sys.backlight());", "bl=45");
  jsvm_set_backlight(200);
  check_eq("sys: a level over 100 from the host is 100", (int)host_backlight(), 100);
  check_eq("sys: and reads as 100", (int)jsvm_backlight(), 100);
}

// An argument that is not a number throws, and the hook is never reached, so the
// panel cannot have moved.
void sys_backlight_refuses_what_is_not_a_number() {
  // JS conversion sends null, false and "" to 0 without complaint, and null and
  // the booleans never even reach ToNumber. The config-file shape is the one
  // worth naming, since JSON has no undefined and a missing brightness arrives
  // as null. 0 cannot be the sentinel for any of it, because 0 is a level a
  // script may legitimately ask for, so the type is checked before conversion.
  const char *not_numbers[] = {
      "sys.backlight(undefined)",
      "sys.backlight(null)",
      "sys.backlight(true)",
      "sys.backlight(false)",
      "sys.backlight(NaN)",
      R"(sys.backlight(""))",
      R"(sys.backlight("80"))",
      R"(sys.backlight("bright"))",
      R"(sys.backlight({ valueOf() { return 50; } }))",
      // The two that are colloquially numbers and are not ones by tag: a boxed
      // Number is an object, and a BigInt has its own tag. Both are the kind of
      // rejection that reads as a firmware bug rather than a caller bug.
      "sys.backlight(new Number(80))",
      "sys.backlight(80n)",
  };
  for (const char *call : not_numbers) {
    jsvm_set_backlight(64);
    host_hooks_reset();
    const std::string src = std::string("let threw = false;\ntry { ") + call +
                            "; } catch (e) { threw = e instanceof TypeError; }\n"
                            "console.log('blconv=' + threw);";
    const std::string name = std::string("sys: ") + call + " throws";
    expect_output(name.c_str(), src.c_str(), "blconv=true");
    check_eq((name + ", never reaching the host").c_str(),
             host_backlight_call_count(), 0);
    check_eq((name + ", leaving the level alone").c_str(), (int)host_backlight(), 100);
    check_eq((name + ", and it still reads the same").c_str(), (int)jsvm_backlight(), 64);
  }

  // The string hint is the only part of the message a caller acts on, and it is
  // the case most likely to read as a bug in the firmware rather than in the
  // call, so it is asserted rather than left riding on `instanceof TypeError`
  // like the rows above. Without this, inverting the ternary that produces it
  // leaves every other assertion green.
  host_hooks_reset();
  expect_output("sys: rejecting a string says to convert it",
                R"JS(
                  try { sys.backlight("80"); }
                  catch (e) { console.log('blmsg=' + /convert the string first/.test(e.message)); }
                )JS",
                "blmsg=true");
  // And the hint belongs only to that case, which is the half an inverted
  // ternary would still satisfy.
  host_hooks_reset();
  expect_output("sys: rejecting a non-string does not mention strings",
                R"JS(
                  try { sys.backlight(null); }
                  catch (e) { console.log('blmsg2=' + /convert the string/.test(e.message)); }
                )JS",
                "blmsg2=false");

  // The other edge, so the rejection cannot have widened into a legal call. Each
  // row is seeded with a level that is NOT the one it expects and then counts two
  // calls, which is what the clamp cases above do and for the same reason: the
  // Infinity row expects 100, and 100 is both the resting value and whatever an
  // out-of-range cast might land on if someone deleted the clamp. Seeding is what
  // keeps that row failing for its own reason rather than by luck.
  struct { const char *call; int want; } converts[] = {
      {"sys.backlight(Infinity)", 100},
      {"sys.backlight(-Infinity)", 0},
      {"sys.backlight(1e300)", 100},
      {"sys.backlight(62.7)", 62},
      {"sys.backlight(0)", 0},
      {"sys.backlight(100)", 100},
  };
  for (const auto &c : converts) {
    host_hooks_reset();
    // 37 is not any row's expectation, and not the resting value either.
    const std::string src = std::string("sys.backlight(37); ") + c.call + ";";
    const std::string name = std::string("sys: ") + c.call + " reaches the host";
    if (!run_script(src.c_str())) {
      bad(name.c_str(), "evaluation threw");
    } else {
      check_eq((name + ", after the seed").c_str(), host_backlight_call_count(), 2);
      check_eq((name + " as " + std::to_string(c.want)).c_str(), (int)host_backlight(),
               c.want);
    }
    jsvm_stop();
    host_settle();
  }
}

void sys_info_and_heap_have_the_documented_shape() {
  expect_output("sys: info() reports the fields scripts read",
                R"JS(
                  const i = sys.info();
                  console.log('info=' + [i.model, i.cores, i.mhz, i.lvgl]
                    .every(v => v !== undefined && v !== null));
                )JS",
                "info=true");

  // Only test_memory is built as flash.ps1 does it. This is a build by other means.
  expect_output("sys: info() says null for a build that nobody stamped",
                "const { commit, built } = sys.info(); console.log('built=' + [commit === null, built === null]);",
                "built=true,true");
  const size_t mark = host_serial_mark();
  jsvm_print_build();
  const std::string line = host_serial_since(mark);
  check("sys: and the boot log says unknown",
        line.rfind("[app] firmware unknown, built unknown, LVGL 9.", 0) == 0 && line.find(", QuickJS 0.") != std::string::npos);

  // {internal, psram}, the two pools a script might reason about. On the host
  // both come from the same synthetic counter, so this asserts the shape only —
  // the numbers mean nothing here, which docs/host-test.md says outright.
  expect_output("sys: heap() reports both pools",
                R"JS(
                  const h = sys.heap();
                  console.log('heap=' + (h.internal > 0 && h.psram > 0));
                )JS",
                "heap=true");

  // uptime() reads a clock the harness controls, so this is the one
  // place the virtual clock is observable from a script. It needs two reads with
  // a tick between them: nothing else in this suite advances the clock, so a
  // single read could only ever assert 0 >= 0, which is true however broken
  // uptime() is.
  if (!run_script("globalThis.t0 = sys.uptime();")) {
    bad("sys: uptime script evaluates", "evaluation threw");
  } else {
    ok("sys: uptime script evaluates");
    host_tick(500);
    const size_t mark = host_serial_mark();
    jsvm_repl_line("console.log('elapsed=' + (sys.uptime() - globalThis.t0))");
    // Exactly the time that was stepped, since the clock is virtual and nothing
    // else moves it. An approximate check here would tolerate uptime() returning
    // a constant offset or the wrong unit.
    check_printed("sys: uptime() advances by exactly the time stepped", mark, "elapsed",
                  "500");
  }
  jsvm_stop();
  host_settle();
}

// A board that has been up for 49.7 days, which is where a 32-bit count of
// milliseconds returns to zero. LVGL's tick is such a count and does wrap here.
//
// The clock starts 999 us into a millisecond, so a uptime() that divided without
// truncating would show as a fraction.
void time_keeps_going_past_32_bits() {
  constexpr int64_t kWrapMs = int64_t{1} << 32;
  host_clock_set_us((kWrapMs - 250) * 1000 + 999);

  if (!run_script(R"JS(
        globalThis.t0 = sys.uptime();
        globalThis.endAt = t0 + 400;
        globalThis.at = [];
        lv.timer(100, () => at.push(sys.uptime() - t0));
      )JS")) {
    bad("time: the script evaluates", "evaluation threw");
    jsvm_stop();
    return;
  }
  size_t mark = host_serial_mark();
  jsvm_repl_line("console.log('before=' + t0)");
  check_printed("sys: uptime() is a whole number just short of 2^32", mark, "before",
                "4294967046");

  host_tick(500);
  check("time: millis() has wrapped", millis() == 250);

  mark = host_serial_mark();
  jsvm_repl_line("console.log('after=' + sys.uptime())");
  check_printed("sys: uptime() counts on past 2^32", mark, "after", "4294967546");

  mark = host_serial_mark();
  jsvm_repl_line("console.log('left=' + (endAt - sys.uptime()))");
  check_printed("sys: a deadline set before the wrap has passed after it", mark, "left",
                "-100");

  mark = host_serial_mark();
  jsvm_repl_line("console.log('at=' + at)");
  check_printed("lv.timer: a running timer keeps its period across the wrap", mark, "at",
                "100,200,300,400,500");
  jsvm_stop();
  host_settle();
}

// A period is a 32-bit count too. Each of these used as one must wait, or get the
// 10 ms floor, and never come out as whatever its low 32 bits say.
void timer_periods_are_clamped() {
  if (!run_script(R"JS(
        globalThis.n = { days30: 0, wrap: 0, inf: 0, max: 0, neg: 0, nan: 0, frac: 0 };
        lv.timer(30 * 86400000, () => n.days30++);
        lv.timer(2 ** 32 + 20, () => n.wrap++);
        lv.timer(Infinity, () => n.inf++);
        lv.timer(2 ** 31 - 1, () => n.max++);
        lv.timer(-(2 ** 32) + 50, () => n.neg++);
        lv.timer(NaN, () => n.nan++);
        lv.timer(20.9, () => n.frac++);
      )JS")) {
    bad("lv.timer: the periods script evaluates", "evaluation threw");
    jsvm_stop();
    return;
  }
  host_tick(100);
  size_t mark = host_serial_mark();
  jsvm_repl_line("console.log('fired=' + Object.values(n))");
  check_printed("lv.timer: long periods wait, and the rest get what they ask for or the floor",
                mark, "fired", "0,0,0,0,10,10,5");

  // Short of the longest period by a millisecond, then onto it.
  host_clock_advance(INT32_MAX - 101);
  host_settle();
  mark = host_serial_mark();
  jsvm_repl_line("console.log('early=' + [n.days30, n.wrap, n.inf, n.max])");
  check_printed("lv.timer: a period over the limit is not cut short", mark, "early", "0,0,0,0");
  host_clock_advance(1);
  host_settle();
  mark = host_serial_mark();
  jsvm_repl_line("console.log('due=' + [n.days30, n.wrap, n.inf, n.max])");
  check_printed("lv.timer: and is held to 2^31 - 1 ms", mark, "due", "1,1,1,1");
  jsvm_stop();
  host_settle();
}

// The pin, and the one thing a host test has to be careful about here.
//
// bindings_sys.cpp caches the pin in a file-static (g_pinned, guarded by
// g_pinned_loaded) that nothing in the library resets, because on a device the
// process only starts once. So after any call to sys.pin(), every later
// sys.pinned() in this process is answered from that cache rather than from
// storage — a stop/start cycle does not clear it, and a test written as
// "pin, restart, read it back" would pass with storage entirely disconnected.
// Verified by gutting Preferences::putString: all four assertions still passed.
//
// The way to observe a real read is to seed the store before anything has
// populated the cache, which is what a device that already had a pin in NVS
// looks like at boot. That path is asserted first, and deliberately before
// anything calls sys.pin().
void sys_pin_reads_and_writes_storage() {
  Preferences::host_clear();

  // Seeded before the first read of any kind, so this can only come from the
  // store. This is the assertion that proves reading works.
  Preferences::host_seed("jsvm-app", "pinned", "/apps/preseeded.js");
  expect_output("sys: a pin already in storage is read at first use",
                "console.log('pin=' + sys.pinned());", "pin=/apps/preseeded.js");

  // And the write half, checked against the store directly rather than through
  // sys.pinned(), which the cache would answer.
  expect_output("sys: pin() reports the path it was given",
                R"JS(
                  sys.pin("/apps/weather.js");
                  console.log('pin=' + sys.pinned());
                )JS",
                "pin=/apps/weather.js");

  char buf[128] = {0};
  Preferences p;
  if (p.begin("jsvm-app", true)) {
    p.getString("pinned", buf, sizeof(buf));
    p.end();
  }
  check("sys: pin() wrote the path through to storage",
        std::string(buf) == "/apps/weather.js");

  expect_output("sys: unpin() clears the pin",
                R"JS(
                  sys.unpin();
                  console.log('pin=' + sys.pinned());
                )JS",
                "pin=null");

  // unpin() must remove the key, not just blank the cache, or the next boot
  // would come up pinned again.
  char after[128] = {0};
  Preferences p2;
  size_t got = 1;
  if (p2.begin("jsvm-app", true)) {
    got = p2.getString("pinned", after, sizeof(after));
    p2.end();
  }
  check_eq("sys: unpin() removed the key from storage", (int)got, 0);

  Preferences::host_clear();
}

// ---- fs ---------------------------------------------------------------------

void fs_round_trips_a_file() {
  g_sd.host_clear();
  jsvm_set_filesystem(&g_sd, &g_flash);

  expect_output("fs: a written file reads back",
                R"JS(
                  fs.write("/note.txt", "hello");
                  console.log('read=' + fs.read("/note.txt"));
                )JS",
                "read=hello");

  expect_output("fs: append extends rather than replaces",
                R"JS(
                  fs.write("/a.txt", "one");
                  fs.append("/a.txt", "two");
                  console.log('read=' + fs.read("/a.txt"));
                )JS",
                "read=onetwo");

  expect_output("fs: exists() and remove() agree",
                R"JS(
                  fs.write("/gone.txt", "x");
                  const before = fs.exists("/gone.txt");
                  fs.remove("/gone.txt");
                  console.log('ex=' + before + ',' + fs.exists("/gone.txt"));
                )JS",
                "ex=true,false");

  expect_output("fs: reading a missing file returns null rather than throwing",
                "console.log('missing=' + fs.read('/nope.txt'));", "missing=null");

  // Sorted before comparing, deliberately. The in-memory stub happens to return
  // entries in sorted order, but a real FAT directory does not promise any
  // particular order, so asserting the stub's would be testing the stub rather
  // than the binding — and would pass here while telling a reader something
  // untrue about the device.
  expect_output("fs: list() names what was written",
                R"JS(
                  fs.mkdir("/d");
                  fs.write("/d/one.txt", "1");
                  fs.write("/d/two.txt", "2");
                  const names = fs.list("/d").sort().join(",");
                  console.log('list=' + names);
                )JS",
                "list=one.txt,two.txt");
}

// The "flash:" prefix is what lets one path space address two filesystems, and
// getting it wrong means an app writes to the card and reads from flash.
void fs_flash_prefix_targets_the_other_filesystem() {
  g_sd.host_clear();
  g_flash.host_clear();
  jsvm_set_filesystem(&g_sd, &g_flash);

  expect_output("fs: a flash: path does not appear on the card",
                R"JS(
                  fs.write("flash:/only-flash.txt", "F");
                  console.log('split=' + fs.exists("flash:/only-flash.txt")
                                       + ',' + fs.exists("/only-flash.txt"));
                )JS",
                "split=true,false");

  expect_output("fs: the same name can hold different data on each filesystem",
                R"JS(
                  fs.write("/both.txt", "card");
                  fs.write("flash:/both.txt", "flash");
                  console.log('both=' + fs.read("/both.txt") + ',' + fs.read("flash:/both.txt"));
                )JS",
                "both=card,flash");
}

// A null filesystem must throw rather than fail silently — that is the
// documented contract, and silence here would look like an empty card.
void fs_without_a_filesystem_throws() {
  jsvm_set_filesystem(nullptr, nullptr);

  expect_output("fs: calls against no filesystem throw",
                R"JS(
                  let threw = false;
                  try { fs.write("/x.txt", "x"); } catch (e) { threw = true; }
                  console.log('nofs=' + threw);
                )JS",
                "nofs=true");

  expect_output("fs: available() reports false with no filesystem",
                "console.log('avail=' + fs.available());", "avail=false");

  jsvm_set_filesystem(&g_sd, &g_flash);
}

// What a write says when the filesystem runs full under it, or cannot finish the file.
void fs_write_says_when_a_text_is_not_stored() {
  g_sd.host_clear();
  jsvm_set_filesystem(&g_sd, &g_flash);
  expect_output("fs: a long text is stored whole, though the filesystem takes it in parts",
                R"JS(
                  const text = Array.from({ length: 3000 }, (_, i) => i).join();
                  const said = [fs.write("/long", text), fs.append("/long", text)];
                  console.log('long=' + said + ',' + (fs.read("/long") === text + text));
                )JS",
                "long=true,true,true");

  g_sd.host_clear();
  g_sd.host_set_capacity(10);
  expect_output("fs: a write says false for what does not fit, and true for what just does",
                R"JS(
                  const log = [];
                  for (const text of ["0123456789", "0123456789a", ""]) log.push(fs.write("/f", text), fs.read("/f"));
                  console.log('full=' + log);
                )JS",
                "full=true,0123456789,false,0123456789,true,");
  expect_output("fs: and so does an append, which leaves what was there",
                R"JS(
                  fs.write("/f", "01234567");
                  const log = [];
                  for (const text of ["89", "a", ""]) log.push(fs.append("/f", text), fs.read("/f"));
                  console.log('full=' + log);
                )JS",
                "full=true,0123456789,false,0123456789,true,0123456789");
  expect_output("fs: an append that fits in part leaves that part behind what was there",
                "console.log('part=' + [fs.write('/f', '012345678'), fs.append('/f', 'ab'), fs.read('/f')]);",
                "part=true,false,012345678a");
  expect_output("fs: a full filesystem still replaces a file with one as long",
                "console.log('again=' + fs.write('/f', '9876543210') + fs.read('/f'));", "again=true9876543210");

  g_sd.host_clear();
  for (const char *call : {"write", "append"}) {
    g_sd.host_fail_close();
    const std::string script = std::string("console.log('close=' + [fs.") + call + "('/f', 'x'), fs." + call + "('/f', 'x')]);";
    expect_output((std::string("fs: ") + call + "() says false when the file cannot be closed").c_str(), script.c_str(),
                  "close=false,true");
  }
  g_sd.host_unmount();
  expect_output("fs: write() says false for a filesystem that is not mounted any more",
                "console.log('unmounted=' + fs.write('/f', 'x'));", "unmounted=false");
  g_sd.host_clear();
}

// ---- fs.write() over a file that is there ------------------------------------

// Puts one text over another and lets the power go after each change. Says what is in the
// file then, one letter each: the old text, the new one, the new one with spaces up to the
// length of the old one, empty, or something else. A "!" is a write that said the opposite
// of what the file shows.
std::string left_by_cuts(fs::FS &fs, const char *path, const std::string &old, const std::string &text) {
  const auto call = [&](const std::string &s) {
    size_t mark = host_serial_mark();
    std::string code = "const a = [";
    for (const char c : s) code += std::to_string(int{c}) + ",";
    code += std::string("]; let t = ''; for (const c of a) t += String.fromCharCode(c); console.log('said=' + fs.write('") + path + "', t));";
    if (!run_script(code.c_str())) bad("fs: a write in place evaluates", path);
    jsvm_stop();
    host_settle();
    return host_serial_since(mark).find("said=true") != std::string::npos;
  };
  const char *name = strchr(path, '/');  // what is behind "flash:"
  std::string all;
  for (size_t changes = 0;; changes++) {
    fs.host_clear();
    if (!call(old)) bad("fs: the old text is written", path);
    fs.host_cut_after(changes);
    const bool said = call(text);
    const bool spare = fs.host_cut_after(SIZE_MAX) > 0;
    File f = fs.open(name);
    std::string now(f.size(), 0);
    f.read(reinterpret_cast<uint8_t *>(&now[0]), now.size());
    std::string padded = text;
    if (padded.size() < old.size()) padded.resize(old.size(), ' ');
    all += now == text ? 'n' : now == old ? 'o' : now == padded ? 's' : now.empty() ? 'e' : '?';
    if (said != (now == text)) all += '!';
    if (fs.host_open_files()) all += "(left open)";
    // With a change to spare it was done before the power went.
    if (spare || changes > 9) return all;
  }
}

void check_left(const std::string &name, const std::string &got, const std::string &want) {
  if (got == want) ok(name.c_str());
  else bad(name.c_str(), "wanted \"" + want + "\", got \"" + got + "\"");
}

void fs_write_over_a_file() {
  jsvm_set_filesystem(&g_sd, &g_flash);
  const auto text = [](size_t n, char first) {
    std::string s;
    for (size_t i = 0; i < n; i++) s += static_cast<char>('a' + (first + i * 7) % 26);
    return s;
  };
  // On the card a sector has 512 bytes, in flash 4096. Emptying a file and filling it again is
  // two changes here, writing over it is one, and cutting it to a smaller size one more.
  struct Case { const char *what; bool flash; size_t old, now; const char *left; };
  const Case kCases[] = {
      {"as long", false, 100, 100, "onn"},
      {"shorter", false, 100, 40, "osnn"},
      {"one byte shorter", false, 100, 99, "osnn"},
      {"longer", false, 40, 100, "onn"},
      {"over an empty one", false, 0, 40, "onn"},
      {"with nothing", false, 40, 0, "onn"},
      {"both a sector", false, 512, 512, "onn"},
      {"from a sector to one byte", false, 512, 1, "osnn"},
      {"over more than a sector", false, 513, 100, "oenn"},
      {"with more than a sector", false, 100, 513, "oenn"},
      {"both more than a sector", false, 513, 513, "oenn"},
      {"both a sector", true, 4096, 4096, "onn"},
      {"from a sector to one byte", true, 4096, 1, "osnn"},
      {"over more than a sector", true, 4097, 100, "oenn"},
      {"with more than a sector", true, 100, 4097, "oe?nn"},  // two pieces, the first there
  };
  for (const Case &c : kCases) {
    const std::string name = std::string("fs: a write ") + (c.flash ? "in flash, " : "on the card, ") + c.what;
    // Two texts that differ in every byte.
    check_left(name, left_by_cuts(c.flash ? g_flash : g_sd, c.flash ? "flash:/f" : "/f", text(c.old, 0), text(c.now, 1)), c.left);
  }
  // Without a card a path with no prefix is one in flash.
  jsvm_set_filesystem(nullptr, &g_flash);
  check_left("fs: a write in flash without a card", left_by_cuts(g_flash, "/f", text(4096, 0), text(4096, 1)), "onn");
  jsvm_set_filesystem(&g_sd, &g_flash);

  check_left("fs: a text that is there is not written again", left_by_cuts(g_sd, "/f", "the same", "the same"), "nn");
  check_left("fs: one that only starts the same is", left_by_cuts(g_sd, "/f", "the same", "the sam"), "osnn");
  check_left("fs: and one that goes on", left_by_cuts(g_sd, "/f", "the same", "the same."), "onn");

  g_sd.host_clear();
  for (const bool stat : {true, false}) {
    const std::string name = stat ? "fs: a file whose size cannot be had" : "fs: a file that cannot be read";
    expect_output(name.c_str(), "console.log('there=' + fs.write('/f', 'abcdef'));", "there=true");
    if (stat) g_sd.host_fail_stat(); else g_sd.host_cut_read(3);
    g_sd.host_cut_after(1);
    expect_output((name + " is emptied first, and a write that gets no further says so").c_str(),
                  "console.log('unread=' + fs.write('/f', 'abcxyz') + fs.size('/f'));", "unread=false0");
    g_sd.host_cut_after(SIZE_MAX);
    g_sd.host_cut_read(SIZE_MAX);
    check_eq((name + " is closed").c_str(), static_cast<int>(g_sd.host_open_files()), 0);
  }

  g_sd.host_clear();
  expect_output("fs: a file to write over", "console.log('there=' + fs.write('/f', 'one'));", "there=true");
  g_sd.host_fail_close();
  expect_output("fs: a write in place says false when the file cannot be closed",
                "console.log('close=' + [fs.write('/f', 'two'), fs.write('/f', 'six'), fs.read('/f')]);", "close=false,true,six");
  g_sd.host_set_capacity(5);
  expect_output("fs: and when only a part of the text fits",
                "console.log('part=' + [fs.write('/f', '123456'), fs.write('/f', '54321'), fs.read('/f')]);", "part=false,true,54321");
  g_sd.host_clear();
  g_flash.host_clear();

  // This file is compiled without the size that wear levelling has, as a port can be.
  check_eq("fs: a sector of flash whose size is not known is taken for the smallest", static_cast<int>(kJsvmFlashSector), 512);
}

// The example under "A file that is replaced as a whole" in the docs, on what fs.write() does
// with more than a sector: each way that a save can fail, and what the next start reads then.
void the_file_in_the_docs_that_is_replaced_as_a_whole() {
  std::ifstream file(BINDING_API_PATH);
  std::stringstream doc;
  doc << file.rdbuf();
  const std::string text = doc.str();
  const size_t heading = text.find("\n### A file that is replaced as a whole\n");
  const size_t from = heading == std::string::npos ? heading : text.find("```js\n", heading);
  const size_t to = from == std::string::npos ? from : text.find("\n```", from);
  if (to == std::string::npos) return bad("whole: it is in the docs", "no js block under the heading");
  const std::string code = text.substr(from + 6, to - from - 6) +
                           "\nconst old = 'o'.repeat(600), next = 'n'.repeat(700);"
                           "const name = t => t === null ? 'none' : t === old ? 'old' : t === next ? 'new' : t === '' ? 'empty' : 'part';"
                           "const all = () => name(fs.read('/f')) + '/' + name(fs.read('/f.new'));";
  jsvm_set_filesystem(&g_sd, &g_flash);
  const auto run = [&](const std::string &js) {
    const size_t mark = host_serial_mark();
    if (!run_script((code + js).c_str())) bad("whole: it evaluates", js);
    jsvm_stop();
    host_settle();
    const std::string got = host_serial_since(mark);
    const size_t at = got.find("is=");
    return at == std::string::npos ? got : got.substr(at + 3, got.find('\n', at) - at - 3);
  };
  const auto lay = [&](bool there) {
    g_sd.host_clear();
    if (there) run("fs.write('/f', old);");
  };
  const std::string save = "console.log('is=' + replaceFile('/f', next) + ' ' + all());";
  const std::string plain = "console.log('is=' + fs.write('/f', next) + ' ' + all());";
  const std::string begin = "console.log('is=' + name(readWhole('/f')) + ' ' + all());";

  // The power goes after every number of changes.
  const char *const kLeft[] = {"old/none", "old/empty", "old/new", "none/new", "new/none", "new/none"};
  const char *const kRead[] = {"old old/none", "old old/none", "old old/none", "new new/none", "new new/none", "new new/none"};
  for (size_t changes = 0; changes < 6; changes++) {
    const std::string name = "whole: the power goes after " + std::to_string(changes) + " changes, ";
    lay(true);
    g_sd.host_cut_after(changes);
    check_left(name + "the save", run(save), std::string(changes >= 4 ? "true " : "false ") + kLeft[changes]);
    g_sd.host_cut_after(SIZE_MAX);
    check_left(name + "the next start", run(begin), kRead[changes]);
  }

  // A card with room for a part of the new text beside the old one, and what a plain
  // fs.write() makes of one without room for more.
  lay(true);
  g_sd.host_set_capacity(1000);
  check_left("whole: a full card", run(save), "false old/none");
  check_left("whole: a full card, the next start", run(begin), "old old/none");
  g_sd.host_set_capacity(650);
  check_left("whole: a plain write on a full card", run(plain), "false part/none");
  lay(true);
  g_sd.host_cut_after(1);
  check_left("whole: a plain write that gets no further than emptying the file", run(plain), "false empty/none");
  lay(true);
  g_sd.host_refuse_open();
  check("whole: a plain write that cannot open the file says so", run(plain).rfind("false", 0) == 0);
  g_sd.host_refuse_open(false);
  check_left("whole: and leaves it", run("console.log('is=' + all());"), "old/none");
  lay(true);
  g_sd.host_fail_close();
  check_left("whole: a save that cannot close it", run(save), "false old/none");
  lay(true);
  g_sd.host_fail_remove();
  check_left("whole: an old file that does not go", run(save), "false old/new");
  lay(true);
  g_sd.host_fail_rename();
  check_left("whole: a rename that fails", run(save), "false none/new");
  check_left("whole: and the save after it", run(save), "true new/none");
  lay(false);
  check_left("whole: the first save", run(save), "true new/none");
  g_sd.host_clear();
}

// Half of a text is a text too, and an app would go on with it as if it were all.
void fs_read_that_comes_up_short() {
  g_sd.host_clear();
  jsvm_set_filesystem(&g_sd, &g_flash);
  expect_output("fs: a file to read", "console.log('there=' + fs.write('/f', '[1,2]\\n[3,4]'));", "there=true");
  for (const size_t bytes : {0, 5, 10}) {
    g_sd.host_cut_read(bytes);
    expect_output(("fs: read() is null when only " + std::to_string(bytes) + " of 11 bytes come").c_str(),
                  "console.log('short=' + [fs.read('/f') === null, fs.size('/f'), fs.read('/f') === '[1,2]\\n[3,4]']);", "short=true,11,true");
  }
  g_sd.host_clear();
}

// What an app that finds no text has to know before it writes one of its own.
void fs_exists_of_a_file_that_cannot_be_opened() {
  g_sd.host_clear();
  g_flash.host_clear();
  jsvm_set_filesystem(&g_sd, &g_flash);
  const char kAsk[] = "console.log('there=' + ['/f', '/d', '/', '/none', '/none/f'].map(p => fs.exists(p)));";
  expect_output("fs: a file and a folder", "fs.mkdir('/d'); console.log('made=' + fs.write('/f', 'x'));", "made=true");
  expect_output("fs: exists() is true for both, and for the root", kAsk, "there=true,true,true,false,false");
  g_sd.host_refuse_open();
  expect_output("fs: a file that cannot be opened gives no text and no size, and takes none",
                "console.log('shut=' + [fs.read('/f'), fs.size('/f'), fs.write('/f', 'y'), fs.append('/f', 'y'), fs.rename('/f', '/g')].map(String));",
                "shut=null,null,false,false,false");
  expect_output("fs: and exists() says the same as ever", kAsk, "there=true,true,true,false,false");
  g_sd.host_refuse_open(false);
  expect_output("fs: nothing came of it", "console.log('kept=' + fs.read('/f'));", "kept=x");

  const struct { int error; const char *what, *want; } kErrors[] = {
      {EIO, "an error of the card", "error=true"},
      {ENODEV, "a card that is not ready", "error=true"},
      {EINVAL, "a name that no file can have", "error=false"},
      {ENOENT, "a name that is not there", "error=false"},
  };
  for (const auto &row : kErrors) {
    g_sd.host_fail_lookup(row.error);
    expect_output((std::string("fs: exists() after ") + row.what).c_str(), "console.log('error=' + fs.exists('/none'));", row.want);
    check((std::string("fs: exists() did meet ") + row.what).c_str(), !g_sd.host_lookup_will_fail());
  }
  g_sd.host_unmount();
  expect_output("fs: exists() cannot say no for a filesystem that is not mounted any more",
                "console.log('unmounted=' + fs.exists('/none'));", "unmounted=true");
  g_sd.host_clear();
}

// What kModules in test_wifi.cpp cannot show on the fakes: the short name that is made for a
// long one, a card that a PC has written to, errors, and what is read for the answer.
void fs_names_that_fatfs_takes_for_another() {
  const auto lay = [] {
    g_sd.host_clear();
    g_flash.host_clear();
    jsvm_set_filesystem(&g_sd, &g_flash);
  };
  lay();
  const char kTry[] = R"JS(
    const ask = p => [fs.exists(p), fs.read(p), fs.size(p), fs.remove(p), ...[() => fs.write(p, "n"), () => fs.append(p, "n"), () => fs.mkdir(p), () => fs.rename("/other", p)].map(f => {
      try { return f(); } catch (e) { return e.name === "TypeError" && /same short name/.test(e.message); }
    })].join();
  )JS";
  const std::string made = std::string(kTry) + "fs.write('/other', 'o');\n", refused = "false,,,false,true,true,true,true";
  expect_output("fs: the short name of a long one leads nowhere, and is taken",
                (made + "fs.write('/cafe-list.txt', '1'); fs.write('/cafe-lisbon.txt', '2'); fs.write('/a.b.c', '3'); fs.write('/\\u0436\\u0443\\u043a.txt', '4');\n"
                 "console.log('short=' + ['/CAFE-L~1.TXT', '/cafe-l~2.txt', '/ab~1.c', '/___~1.txt'].map(ask).join(' '));").c_str(),
                ("short=" + refused + " " + refused + " " + refused + " " + refused).c_str());
  expect_output("fs: and the long ones have what they had",
                "console.log('long=' + ['/cafe-list.txt', '/cafe-lisbon.txt', '/a.b.c', '/\\u0436\\u0443\\u043a.txt', '/other'].map(p => fs.read(p)));", "long=1,2,3,4,o");

  // A PC keeps the accent in the short name, so it can write both. FatFs takes the first that
  // fits, and that is the other one for the name with the accent.
  lay();
  expect_output("fs: a card with both, before the other is there", "console.log('pc=' + fs.write('/cafe.txt', 'plain'));", "pc=true");
  g_sd.host_written_by_a_pc("/caf\u00e9.txt", "CAF\x90    TXT", "accent");
  check("fs: FatFs gives the first of the two for the second", g_sd.open("/caf\u00e9.txt").size() == 5);
  expect_output("fs: the second of them leads nowhere, and is taken",
                (made + "console.log('second=' + ask('/caf\\u00e9.txt'));").c_str(), ("second=" + refused).c_str());
  expect_output("fs: and the first is as it was", "console.log('first=' + fs.read('/cafe.txt'));", "first=plain");

  // With an error on the way nobody knows, so nothing is done and nothing is denied.
  lay();
  expect_output("fs: a file before the errors", "fs.mkdir('/d'); console.log('before=' + fs.write('/d/f', 'x'));", "before=true");
  for (const bool opens : {false, true}) {
    for (const char *call : {"fs.exists('/d/f') === true", "fs.exists('/none') === true", "fs.read('/d/f') === null", "fs.size('/d/f') === null", "fs.list('/d') === null", "fs.isDir('/d') === false",
                             "fs.write('/d/f', 'new') === false", "fs.append('/d/f', 'new') === false", "fs.remove('/d/f') === false", "fs.mkdir('/n') === false",
                             "fs.rename('/d/f', '/d/long name') === false", "fs.rename('/d/f', '/n') === false"}) {
      const auto fail = [&](int error) { opens ? g_sd.host_fail_readdir(error) : g_sd.host_fail_opendir(error); };
      fail(EIO);
      expect_output((std::string("fs: an error of ") + (opens ? "readdir" : "opendir") + ", and " + call).c_str(), (std::string("console.log('io=' + (") + call + "));").c_str(), "io=true");
      fail(0);
    }
  }
  g_sd.host_fail_opendir(EIO);
  expect_output("fs: a name that is no short one needs no folder", "console.log('long=' + fs.write('/a long name', 'x'));", "long=true");
  g_sd.host_fail_opendir(0);
  expect_output("fs: and the file is as it was", "console.log('after=' + [fs.read('/d/f'), fs.list('/d')]);", "after=x,f");

  // A folder is read for a name that has the form of a short one, and for no other.
  const struct { const char *path; int folders; } kRead[] = {
      {"/a", 1}, {"/tasks.js", 1}, {"/abcdefgh.abc", 1}, {"/abcdefghi.abc", 0}, {"/abcdefghi", 0}, {"/abcdefgh.abcd", 0}, {"/tasks.json", 0}, {"/a.b.c", 0}, {"/.a", 0}, {"/.abc.a", 0}, {"/ a", 0}, {"/a b", 0},
      {"/a.b c", 0}, {"/a.. ", 1}, {"/a+b", 0}, {"/a,b", 0}, {"/a;b", 0}, {"/a=b", 0}, {"/a[b", 0}, {"/a]b", 0}, {"/a~1", 1}, {"/!#$%&'()", 1}, {"/!#$%&'()-", 0}, {"/)-@^_`{}", 1}, {"/)-@^_`{}~", 0},
      {"/a*b", 0}, {"/a:b", 0}, {"/a?b", 0}, {"/a\"b", 0}, {"/a<b", 0}, {"/a>b", 0}, {"/a|b", 0}, {"/a\x7f", 0}, {"/.", 0}, {"/..", 0}, {"/", 0}, {"//", 0},
      {"/\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9.\u00e9\u00e9\u00e9", 1}, {"/\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9\u00e9", 0}, {"/\u00ff", 1}, {"/\u0178", 0}, {"/\u0436", 0}, {"/a\u20ac", 0}, {"/\u00f1", 1}, {"/\U0001f600", 0},
      {"/d/f", 2}, {"/d/f.html", 1}, {"/d//f/", 2}, {"/d\\f", 2}, {"/a long name/f", 0}, {"/d/d/f", 2},
  };
  for (const auto &row : kRead) {
    const size_t before = g_sd.host_dirs_read();
    jsvm_follow_path(g_sd, row.path, false);
    check_eq((std::string("fs: folders read for ") + row.path).c_str(), static_cast<int>(g_sd.host_dirs_read() - before), row.folders);
  }
  g_sd.host_clear();
}

void check_text(const std::string &name, const std::string &got, const std::string &want) {
  if (got == want) ok(name.c_str());
  else bad(name.c_str(), "\"" + got + "\", not \"" + want + "\"");
}

// A PC gives a file a short name of its own: with the accent, or with a number. So what it wrote
// is not in the way of the name without the accent, unless FatFs comes to it by that.
void fs_on_a_card_that_a_pc_wrote_to() {
  struct Entry { const char *path, *brief, *text; time_t at; };
  const char A[] = "/caf\u00e9.txt", P[] = "/cafe.txt", OEM[] = "CAF\x90    TXT", NUMBER[] = "CAFE~1  TXT", OWN[] = "CAFE    TXT";
  const struct {
    const char *name;
    std::vector<Entry> there;  // in the order of the card
    const char *asked, *tells, *puts;  // what exists(), read(), size() and isDir() say of it, and write()
  } kCards[] = {
      {"an accent alone", {{A, OEM, "accent", 7}}, P, "false,,,false", "true"},
      {"an accent alone, with a number", {{A, NUMBER, "accent", 7}}, P, "false,,,false", "true"},
      {"an accent alone, by its name", {{A, OEM, "accent", 7}}, A, "true,accent,6,false", "true"},
      {"an accent alone, for another accent", {{A, OEM, "accent", 7}}, "/caf\u00e8.txt", "false,,,false", "true"},
      {"an accent alone, by its number", {{A, NUMBER, "accent", 7}}, "/cafe~1.txt", "false,,,false", "taken"},
      {"the accent first", {{A, OEM, "accent", 7}, {P, OWN, "plain", 7}}, P, "true,plain,5,false", "true"},
      {"the accent first, by its name", {{A, OEM, "accent", 7}, {P, OWN, "plain", 7}}, A, "true,accent,6,false", "true"},
      {"the accent first, as large", {{A, OEM, "accent", 7}, {P, OWN, "simple", 9}}, P, "true,simple,6,false", "true"},
      // stat() says the same of both, so this one could be the other.
      {"the accent first, as large and as old", {{A, OEM, "accent", 7}, {P, OWN, "simple", 7}}, P, "false,,,false", "taken"},
      {"the plain one first", {{P, OWN, "plain", 7}, {A, OEM, "accent", 7}}, P, "true,plain,5,false", "true"},
      {"the plain one first, for the accent", {{P, OWN, "plain", 7}, {A, OEM, "accent", 7}}, A, "false,,,false", "taken"},
      // FatFs made the one with the accent, so the PC found its short name in use.
      {"the accent from a board", {{A, OWN, "accent", 7}, {P, NUMBER, "plain", 7}}, P, "false,,,false", "taken"},
      {"the accent from a board, by its name", {{A, OWN, "accent", 7}, {P, NUMBER, "plain", 7}}, A, "true,accent,6,false", "true"},
      {"two accents, one from a board", {{A, OEM, "accent", 7}, {"/caf\u00e8.txt", OWN, "grave", 7}}, P, "false,,,false", "taken"},
      {"two accents and the plain one", {{A, OEM, "accent", 7}, {"/caf\u00e8.txt", "CAF\x8a    TXT", "grave", 8}, {P, OWN, "plain", 9}}, P, "true,plain,5,false", "true"},
      {"another that got the short name", {{A, OEM, "accent", 7}, {"/long name.txt", OWN, "long", 7}}, P, "false,,,false", "taken"},
      {"a folder with the accent", {{"/caf\u00e9.txt/", OEM, "", 0}}, P, "false,,,false", "true"},
      {"a folder first, and a file", {{"/caf\u00e9.txt/", OEM, "", 0}, {P, OWN, "", 0}}, P, "true,,0,false", "true"},
      {"a file first, and a folder", {{A, OEM, "", 0}, {"/cafe.txt/", OWN, "", 0}}, P, "true,,,true", "false"},
      {"two folders, the accent first", {{"/caf\u00e9.txt/", OEM, "", 7}, {"/cafe.txt/", OWN, "", 9}}, P, "true,,,true", "false"},
      {"two folders, the plain one first", {{"/cafe.txt/", OWN, "", 7}, {"/caf\u00e9.txt/", OEM, "", 9}}, A, "false,,,false", "taken"},
  };
  const std::string js = R"JS(
    const tell = p => [fs.exists(p), fs.read(p), fs.size(p), fs.isDir(p)].join();
    const put = (f, p) => { try { return f(p, "new"); } catch (e) { return e.name === "TypeError" && /same short name/.test(e.message) ? "taken" : e; } };
  )JS";
  const auto lay = [&](const std::vector<Entry> &there) {
    g_sd.host_clear();
    jsvm_set_filesystem(&g_sd, &g_flash);
    std::vector<std::string> order;
    for (const Entry &e : there) {
      g_sd.host_written_by_a_pc(e.path, e.brief, e.text, e.at);
      order.push_back(e.path);
      if (order.back().back() == '/') order.back().pop_back();
    }
    g_sd.host_lists_first(order);
    return order;
  };
  for (const auto &card : kCards) {
    const std::string name = std::string("pc: ") + card.name, asked = card.asked, puts = card.puts;
    const std::vector<std::string> order = lay(card.there);
    check((name + ", in the order of the card").c_str(), g_sd.host_listed("/") == order);
    for (const char *call : {"fs.write", "fs.append", "(p => fs.rename('/other', p))"}) {
      lay(card.there);
      g_sd.open("/other", FILE_WRITE);
      // rename() replaces nothing, and takes a file that is there for one.
      const bool there = std::string(card.tells).rfind("true", 0) == 0;
      const std::string answer = there && strstr(call, "rename") ? "false" : puts;
      expect_output((name + ", " + call).c_str(), (js + "console.log('pc=' + tell('" + asked + "') + ' ' + put(" + call + ", '" + asked + "'));").c_str(),
                    ("pc=" + std::string(card.tells) + " " + answer).c_str());
      for (const Entry &e : card.there)
        if (e.path != asked && e.path[strlen(e.path) - 1] != '/') check_text((name + ", " + call + " leaves " + e.path).c_str(), g_sd.host_text(e.path), e.text);
      if (answer == "true") check((name + ", " + call + " is about what was named").c_str(), g_sd.host_text(asked) != "none" && (!strstr(call, "write") || g_sd.host_text(asked) == "new"));
    }
  }

  // The same for a folder on the way to a file.
  const std::string below = js + "console.log('below=' + [fs.mkdir('/caf\\u00e9'), fs.read('/cafe/f'), put(fs.write, '/cafe/f'), put(fs.mkdir, '/cafe')].join());";
  lay({{"/caf\u00e9/", "CAF\x90       ", "", 7}, {"/caf\u00e9/f", "F          ", "accent", 7}});
  expect_output("pc: nothing is below a folder that is not there, until it is made", below.c_str(), "below=true,,false,true");
  check_text("pc: and the other keeps its file", g_sd.host_text("/caf\u00e9/f"), "accent");
  lay({{"/caf\u00e9/", "CAF\x90       ", "", 7}, {"/caf\u00e9/f", "F          ", "accent", 7}, {"/cafe/", "CAFE       ", "", 9}, {"/cafe/f", "F          ", "plain", 9}});
  expect_output("pc: with both folders each has its own", below.c_str(), "below=true,plain,true,true");
  check_text("pc: and only one of them changes", g_sd.host_text("/caf\u00e9/f") + " " + g_sd.host_text("/cafe/f"), "accent new");
  lay({{"/caf\u00e9/", "CAFE       ", "", 7}, {"/caf\u00e9/f", "F          ", "accent", 7}, {"/cafe/", "CAFE~1     ", "", 9}, {"/cafe/f", "F          ", "plain", 9}});
  expect_output("pc: and nothing leads below one that FatFs takes for the other", below.c_str(), "below=true,,false,taken");
  check_text("pc: so that neither changes", g_sd.host_text("/caf\u00e9/f") + " " + g_sd.host_text("/cafe/f"), "accent plain");

  // The one that is made can come first on the card, and then FatFs finds it for the other too.
  lay({{A, OEM, "accent", 7}});
  g_sd.host_lists_first({P});
  expect_output("pc: a new one can hide the old one", (js + "console.log('hid=' + [put(fs.write, '/cafe.txt'), tell('/caf\\u00e9.txt'), put(fs.write, '/caf\\u00e9.txt'), fs.list('/').length, fs.remove('/cafe.txt'), tell('/caf\\u00e9.txt')].join(' '));").c_str(),
                "hid=true false,,,false taken 2 true true,accent,6,false");
  lay({{A, OEM, "accent", 7}});
  expect_output("pc: a file loses an accent", (js + "console.log('lost=' + [fs.rename('/caf\\u00e9.txt', '/cafe.txt'), fs.list('/'), fs.read('/cafe.txt')]);").c_str(), "lost=true,cafe.txt,accent");

  // An error on the way to either of the two that are compared, for each entry in front.
  const struct { const char *name; int nth; const char *puts; } kErrors[] = {
      {"to what is found", 1, "false"}, {"to the entry", 2, "taken"}, {"to what is found, again", 3, "false"}, {"to the second entry", 4, "taken"}};
  for (const auto &row : kErrors) {
    lay({{A, OEM, "accent", 7}, {"/caf\u00e8.txt", "CAF\x8a    TXT", "grave", 8}, {P, OWN, "plain", 9}});
    g_sd.host_fail_lookup(EIO, row.nth);
    expect_output((std::string("pc: an error on the way ") + row.name).c_str(), (js + "console.log('error=' + put(fs.write, '/cafe.txt'));").c_str(), ("error=" + std::string(row.puts)).c_str());
    check((std::string("pc: there was an error on the way ") + row.name).c_str(), !g_sd.host_lookup_will_fail());
    check_text((std::string("pc: an error on the way ") + row.name + " leaves all as it was").c_str(), g_sd.host_text(A) + " " + g_sd.host_text("/caf\u00e8.txt") + " " + g_sd.host_text(P), "accent grave plain");
  }

  // With the accent the path is a byte longer. One byte too long, and FatFs would look up what is
  // left of it, so it is not compared. The limit does not count the mount point.
  for (const size_t over : {0, 1}) {
    lay({{A, OEM, "accent", 7}});
    std::string deep;
    const size_t room = kJsvmMaxPath + over - strlen(A);
    while (deep.size() < room) {
      deep += "/" + std::string(std::min<size_t>(200, room - deep.size() - 1), 'd');
      g_sd.mkdir(deep.c_str());
    }
    g_sd.host_written_by_a_pc(deep + A, OWN, "accent", 7);
    g_sd.host_written_by_a_pc(deep + P, NUMBER, "plain", 7);
    g_sd.host_written_by_a_pc(deep + "/caf\u00e9.tx", "CAFE~2  TX ", "cut", 7);
    g_sd.host_lists_first({deep + A});
    check_eq("pc: an entry with the longest path, or one byte more", static_cast<int>((deep + A).size()), static_cast<int>(kJsvmMaxPath + over));
    if (over) {
      check("pc: one that cannot be compared is taken", jsvm_follow_path(g_sd, (deep + P).c_str(), false) == JsvmPath::kTaken);
    } else {
      check("pc: with the longest path it is the one that is found", jsvm_follow_path(g_sd, (deep + P).c_str(), false) == JsvmPath::kTaken);
      g_sd.host_written_by_a_pc(deep + A, OEM, "accent", 7);
      g_sd.host_written_by_a_pc(deep + P, OWN, "plain", 7);
      check("pc: or is compared with that, and told from it", jsvm_follow_path(g_sd, (deep + P).c_str(), false) == JsvmPath::kNamed);
    }
  }

  // Whoever asks can say that it takes too long.
  for (const int yes : {0, 1}) {
    int asked = 0;
    check_eq("pc: a path of two parts is followed as long as that is wanted", static_cast<int>(jsvm_follow_path(g_sd, "/none/f", false, [&] { return asked++ < yes; })), static_cast<int>(JsvmPath::kUnknown));
    check_eq("pc: and is asked about for each", asked, yes + 1);
  }
  g_sd.host_clear();
}

void fs_size_and_rename() {
  g_sd.host_clear();
  g_flash.host_clear();
  jsvm_set_filesystem(&g_sd, &g_flash);
  expect_output("fs: size() is in bytes, and null without a file",
                R"JS(
                  fs.mkdir("/d");
                  fs.write("/d/f", "\u00e9\u20ac");
                  fs.write("/d/empty", "");
                  console.log('size=' + ["/d/f", "/d/empty", "/d/none", "/d"].map(p => String(fs.size(p))));
                )JS",
                "size=5,0,null,null");
  expect_output("fs: rename() moves a file, and replaces none",
                R"JS(
                  const log = [fs.rename("/d/f", "/g"), fs.size("/d/f"), fs.size("/g")];
                  log.push(fs.rename("/g", "/d/empty"), fs.size("/g"), fs.size("/d/empty"));
                  log.push(fs.rename("/none", "/h"), fs.exists("/h"));
                  console.log('moved=' + log.map(String));
                )JS",
                "moved=true,null,5,false,5,0,false,false");
  expect_output("fs: rename() makes no directory, and puts nothing under a file",
                "console.log('under=' + [fs.rename('/g', '/no/g'), fs.exists('/no'), fs.rename('/g', '/d/empty/g'), fs.size('/g')]);",
                "under=false,false,false,5");
  expect_output("fs: remove() takes a directory only when it is empty",
                "fs.mkdir('/e'); fs.write('/e/f', 'x');"
                "console.log('removed=' + [fs.remove('/e'), fs.size('/e/f'), fs.remove('/e/f'), fs.remove('/e'), fs.isDir('/e')]);",
                "removed=false,1,true,true,false");
  expect_output("fs: rename() leaves a directory where it is",
                "console.log('dir=' + [fs.rename('/d', '/e'), fs.rename('/d', '/d/d'), fs.isDir('/e'), fs.size('/d/empty')]);",
                "dir=false,false,false,0");
  expect_output("fs: rename() goes to no other filesystem, and works within either",
                R"JS(
                  fs.write("flash:/a", "flash");
                  const log = [fs.rename("/g", "flash:/g"), fs.rename("flash:/a", "/a"), fs.rename("flash:/a", "flash:/b")];
                  console.log('across=' + log + [fs.exists("/g"), fs.exists("flash:/g"), fs.exists("/a"), fs.read("flash:/b")]);
                )JS",
                "across=false,false,truetrue,false,false,flash");
  expect_output("fs: size() and rename() throw for a path that is not absolute, and with one missing",
                R"JS(
                  const threw = f => { try { f(); } catch (e) { return e instanceof TypeError && e.message.split(" ")[2]; } };
                  console.log('threw=' + [() => fs.size("g"), () => fs.size(), () => fs.rename("g", "/h"),
                    () => fs.rename("/g", "h"), () => fs.rename("/g")].map(threw) + fs.exists("/g"));
                )JS",
                "threw=be,a,be,be,needstrue");
  expect_output("fs: nothing takes the name of an upload that is under way",
                R"JS(
                  const why = f => { try { return f(); } catch (e) { return e instanceof TypeError && e.message.includes("firmware's") ? "no" : e; } };
                  const names = ["/x.upload-new", "/x.upload-over", "/.upload-new", "flash:/x.Upload-Over", "/x.upload-new/", "/x.upload-new. .", "/x.upload-new\\"];
                  console.log('named=' + names.map(n => [why(() => fs.write(n, "")), why(() => fs.append(n, "")), why(() => fs.rename("/g", n)), why(() => fs.mkdir(n))].join("")));
                )JS",
                "named=nononono,nononono,nononono,nononono,nononono,nononono,nononono");
  expect_output("fs: and what only looks like one is a name like any other",
                R"JS(
                  const names = ["/upload-new", "/x.upload-new.js", "/x.upload-newer", "/x.upload"];
                  console.log('named=' + names.map(n => fs.write(n, "") && fs.remove(n)) + fs.write("/g2", "") + fs.rename("/g2", "/x_upload-over") + fs.remove("/x_upload-over"));
                )JS",
                "named=true,true,true,truetruetruetrue");
  expect_output("fs: rename() and size() keep nothing of the paths they were given",
                R"JS(
                  const calls = [() => fs.rename("/g" + "x".repeat(999), "h"), () => fs.rename("/no" + "x".repeat(999), "/h" + "x".repeat(999)),
                    () => fs.write("/" + "x".repeat(999) + ".upload-new", ""), () => fs.rename("/g", "/" + "x".repeat(999) + ".upload-new"),
                    () => fs.size("/no" + "x".repeat(999)), () => fs.exists("/no" + "x".repeat(999))];
                  const grew = calls.map(f => {
                    const some = n => { while (n--) try { f(); } catch (e) {} return sys.gc().blocks; };
                    return -some(50) + some(50);
                  });
                  console.log('grew=' + grew);
                )JS",
                "grew=0,0,0,0,0,0");
}

// ---- the clock --------------------------------------------------------------

void sys_time_is_null_until_the_clock_is_set() {
  const char kRead[] = "const t = sys.time(), d = Date.now(); console.log('time=' + [t, t === d, new Date().getUTCFullYear()]);";
  expect_output("time: a board that was just switched on does not know it", kRead, "time=,false,1970");
  host_clock_advance(30u * 24 * 3600 * 1000);
  expect_output("time: nor does one that has been on for a month", kRead, "time=,false,1970");
  host_wall_clock_set_ms(1767225599999);
  expect_output("time: a clock before 2026 is not the time", kRead, "time=,false,2025");
  host_wall_clock_set_ms(1767225600000);
  expect_output("time: one from there on is, and Date reads the same", kRead, "time=1767225600000,true,2026");

  host_wall_clock_set_ms(4102444800123);
  size_t mark = host_serial_mark();
  check("time: a script that keeps time evaluates", run_script("const from = [sys.time(), sys.uptime()];"));
  host_clock_advance(5000);
  jsvm_repl_line("console.log('went=' + [sys.time() - from[0], sys.uptime() - from[1], from[0]])");
  check_printed("time: it goes on, and is right past 32 bits of seconds", mark, "went", "5000,5000,4102444800123");
  host_wall_clock_set_ms(1798000000000);
  mark = host_serial_mark();
  jsvm_repl_line("console.log('set=' + [sys.time(), sys.uptime() - from[1]])");
  check_printed("time: setting it moves no uptime", mark, "set", "1798000000000,5000");
  jsvm_stop();
  host_settle();
}

// Every zone that sys.timezone() has to take or refuse. tools/test-lv-mock.mjs tries them on
// the mock.
const struct { const char *zone; bool valid; } kZones[] = {
    {"UTC0", true},
    {"CET-1CEST,M3.5.0,M10.5.0/3", true},
    {"EST5EDT,M3.2.0,M11.1.0", true},
    {"<+0545>-5:45", true},
    {"<+1030>-10:30<+11>-11,M10.1.0,M4.1.0", true},
    {"IST-2IDT,M3.4.4/26,M10.5.0", true},
    {"EET-2EEST,M3.4.4/50,M10.4.4/50", true},
    {"ABCDEFGHIJ+24:59:59", true},
    {"AAA0BBB,M1.1.0/0,M12.5.6/167:59:59", true},
    {"<-02>2<-01>,M3.5.0/-1,M10.5.0/0", true},
    {"AAA0BBB,M3.5.0/-167:59:59,M10.5.0/+3", true},
    {"CET-1CEST,M3.5.0/-0:30,M10.5.0", true},
    {"", false},
    {"UTC", false},
    {"Europe/Berlin", false},
    {"CET-1CEST", false},
    {"CE-1", false},
    {"ABCDEFGHIJK1", false},
    {"<+05-5", false},
    {"<+5>-5", false},
    {"<+05:45>-5:45", false},
    {"C1T-1", false},
    {"CET-25", false},
    {"CET--1", false},
    {"CET-0001", false},
    {"CET-1:60", false},
    {"CET-1:", false},
    {"CET-1:00:00:00", false},
    {"CET-1 ", false},
    {" CET-1", false},
    {"CET-1CE,M3.5.0,M10.5.0", false},
    {"CET-1CEST-25,M3.5.0,M10.5.0", false},
    {"CET-1CEST,M3.5.0", false},
    {"CET-1CEST,M3.5.0,M10.5.0,", false},
    {"CET-1CEST;M3.5.0,M10.5.0", false},
    {"CET-1CEST,J60,J300", false},
    {"CET-1CEST,M0.5.0,M10.5.0", false},
    {"CET-1CEST,M3.5.0,M13.5.0", false},
    {"CET-1CEST,M3.0.0,M10.5.0", false},
    {"CET-1CEST,M3.6.0,M10.5.0", false},
    {"CET-1CEST,M3.5.7,M10.5.0", false},
    {"CET-1CEST,M3-5.0,M10.5.0", false},
    {"CET-1CEST,M3.5-0,M10.5.0", false},
    {"CET-1CEST,M3.5.0/168,M10.5.0", false},
    {"CET-1CEST,M3.5.0/-168,M10.5.0", false},
    {"CET-1CEST,M3.5.0/--1,M10.5.0", false},
    {"CET-1CEST,M3.5.0/-,M10.5.0", false},
    {"CET-1CEST,M3.5.0/1:-30,M10.5.0", false},
    {"CET-1CEST,M3.5.0/,M10.5.0", false},
    {"AAAAAAAAAA-10:00:00BBBBBBBBBB-11:00:00,M10.1.0/02:00:00,M4.1.0/3", false},
};

// How many minutes a zone is ahead of UTC, from the moment in each row on. Each change has the
// second before it too. tools/test-lv-mock.mjs reads these as well.
const struct { const char *zone, *from; double minutes; } kOffsets[] = {
    {"UTC0", "2026-07-01T00:00:00Z", 0},
    {"IST-5:30", "2026-07-01T00:00:00Z", 330},
    {"<+0545>-5:45", "2026-07-01T00:00:00Z", 345},
    {"NST3:30NDT,M3.2.0,M11.1.0", "2026-01-01T00:00:00Z", -210},
    {"NST3:30NDT,M3.2.0,M11.1.0", "2026-07-01T00:00:00Z", -150},
    {"CET-1CEST,M3.5.0,M10.5.0/3", "2026-03-29T00:59:59Z", 60},
    {"CET-1CEST,M3.5.0,M10.5.0/3", "2026-03-29T01:00:00Z", 120},
    {"CET-1CEST,M3.5.0,M10.5.0/3", "2026-10-25T00:59:59Z", 120},
    {"CET-1CEST,M3.5.0,M10.5.0/3", "2026-10-25T01:00:00Z", 60},
    {"CET-1CEST,M3.5.0,M10.5.0/3", "2024-03-31T00:59:59Z", 60},
    {"CET-1CEST,M3.5.0,M10.5.0/3", "2024-03-31T01:00:00Z", 120},
    {"CET-1CEST,M3.5.0,M10.5.0/3", "2100-03-28T00:59:59Z", 60},
    {"CET-1CEST,M3.5.0,M10.5.0/3", "2100-03-28T01:00:00Z", 120},
    {"EST5EDT,M3.2.0,M11.1.0", "2026-03-08T06:59:59Z", -300},
    {"EST5EDT,M3.2.0,M11.1.0", "2026-03-08T07:00:00Z", -240},
    {"EST5EDT,M3.2.0,M11.1.0", "2026-11-01T05:59:59Z", -240},
    {"EST5EDT,M3.2.0,M11.1.0", "2026-11-01T06:00:00Z", -300},
    {"AEST-10AEDT,M10.1.0,M4.1.0/3", "2026-04-04T15:59:59Z", 660},
    {"AEST-10AEDT,M10.1.0,M4.1.0/3", "2026-04-04T16:00:00Z", 600},
    {"AEST-10AEDT,M10.1.0,M4.1.0/3", "2026-10-03T15:59:59Z", 600},
    {"AEST-10AEDT,M10.1.0,M4.1.0/3", "2026-10-03T16:00:00Z", 660},
    {"AEST-10AEDT,M10.1.0,M4.1.0/3", "2026-12-31T23:59:59Z", 660},
    {"AEST-10AEDT,M10.1.0,M4.1.0/3", "2027-01-01T00:00:00Z", 660},
    {"<+1030>-10:30<+11>-11,M10.1.0,M4.1.0", "2026-07-01T00:00:00Z", 630},
    {"<+1030>-10:30<+11>-11,M10.1.0,M4.1.0", "2026-01-01T00:00:00Z", 660},
    {"<-02>2<-01>,M3.5.0/-1,M10.5.0/0", "2026-03-29T00:59:59Z", -120},
    {"<-02>2<-01>,M3.5.0/-1,M10.5.0/0", "2026-03-29T01:00:00Z", -60},
    {"<-02>2<-01>,M3.5.0/-1,M10.5.0/0", "2026-10-25T00:59:59Z", -60},
    {"<-02>2<-01>,M3.5.0/-1,M10.5.0/0", "2026-10-25T01:00:00Z", -120},
    {"CET-1CEST,M3.5.0/-0:30,M10.5.0", "2026-03-28T22:29:59Z", 60},
    {"CET-1CEST,M3.5.0/-0:30,M10.5.0", "2026-03-28T22:30:00Z", 120},
    {"EET-2EEST,M3.4.4/50,M10.4.4/50", "2026-03-27T23:59:59Z", 120},
    {"EET-2EEST,M3.4.4/50,M10.4.4/50", "2026-03-28T00:00:00Z", 180},
    {"EET-2EEST,M3.4.4/50,M10.4.4/50", "2026-10-23T22:59:59Z", 180},
    {"EET-2EEST,M3.4.4/50,M10.4.4/50", "2026-10-23T23:00:00Z", 120},
};

std::string stored_zone() {
  Preferences p;
  p.begin("jsvm-app", true);
  return p.getString("timezone", "(none)").c_str();
}

void sys_timezone_is_read_before_the_first_script() {
  Preferences::host_clear();
  Preferences::host_seed("jsvm-app", "timezone", "EST5EDT,M3.2.0,M11.1.0");
  expect_output("timezone: the first script has the one in storage",
                "console.log('zone=' + [sys.timezone(), new Date(Date.UTC(2026, 6, 1, 12)).getHours()]);",
                "zone=EST5EDT,M3.2.0,M11.1.0,8");
  expect_output("timezone: null clears it, and local time is UTC",
                "console.log('zone=' + [sys.timezone(null), sys.timezone() === null, new Date(Date.UTC(2026, 6, 1, 12)).getHours()]);",
                "zone=true,true,12");
  check("timezone: and so it is in storage", stored_zone() == "(none)");
  // Said and not left out, because then it would be the zone of the machine this runs on.
  const char *tz = getenv("TZ");
  check("timezone: the C library is told that it is UTC", tz && strcmp(tz, "UTC0") == 0);
}

void sys_timezone_takes_what_the_c_library_can_read() {
  for (const auto &z : kZones) {
    const std::string name = std::string("timezone: \"") + z.zone + "\" is " + (z.valid ? "taken" : "refused");
    const std::string src = std::string("sys.timezone(null); let said; try { said = sys.timezone('") + z.zone +
                            "'); } catch (e) { said = e.name; } console.log('zone=' + said + ' ' + sys.timezone());";
    expect_output(name.c_str(), src.c_str(), z.valid ? (std::string("zone=true ") + z.zone).c_str() : "zone=TypeError null");
    check((name + ", in storage too").c_str(), stored_zone() == (z.valid ? z.zone : "(none)"));
  }
  expect_output("timezone: what is not a string is refused, and nothing is converted",
                R"JS(
                  sys.timezone("UTC0");
                  let ran = 0;
                  const bad = [undefined, 0, true, {}, { toString() { ran++; return "CET-1"; } }, Symbol("CET-1"), "CET-1\0"];
                  console.log('refused=' + [bad.every(v => { try { sys.timezone(v); } catch (e) { return e instanceof TypeError; } }),
                    ran, sys.timezone()]);
                )JS",
                "refused=true,0,UTC0");
  expect_output("timezone: it keeps nothing of what it was given",
                R"JS(
                  const calls = [() => sys.timezone("no" + "x".repeat(999)), () => { sys.timezone("CET-" + "1"); sys.timezone("EST" + "5"); }];
                  const grew = calls.map(f => {
                    const some = n => { while (n--) try { f(); } catch (e) {} return sys.gc().blocks; };
                    return -some(50) + some(50);
                  });
                  console.log('grew=' + grew);
                )JS",
                "grew=0,0");
}

void sys_timezone_is_what_date_goes_by() {
  expect_output("timezone: Date follows at once, summer time included",
                R"JS(
                  const at = [Date.UTC(2026, 0, 15, 12), Date.UTC(2026, 6, 15, 12)].map(t => new Date(t));
                  const hours = zone => { sys.timezone(zone); return at.map(d => d.getHours() + ":" + d.getMinutes()); };
                  console.log('hours=' + ["CET-1CEST,M3.5.0,M10.5.0/3", "EST5EDT,M3.2.0,M11.1.0", "<+0545>-5:45",
                    "AEST-10AEDT,M10.1.0,M4.1.0/3", null].flatMap(hours));
                )JS",
                "hours=13:0,14:0,7:0,8:0,17:45,17:45,23:0,22:0,12:0,12:0");
  expect_output("timezone: the next script has it too",
                "sys.timezone('CET-1'); console.log('zone=set');", "zone=set");
  expect_output("timezone: and Date with it",
                "console.log('zone=' + [sys.timezone(), new Date(0).getHours()]);", "zone=CET-1,1");
}

void sys_utc_offset_is_that_of_any_zone() {
  const std::string before = stored_zone();
  for (const auto &o : kOffsets) {
    const std::string name = std::string("utcOffset: ") + o.zone + " at " + o.from;
    const std::string at = std::string("const ms = Date.parse('") + o.from + "'); ";
    char want[48];
    snprintf(want, sizeof(want), "offset=%g,%s", o.minutes, before.c_str());
    expect_output(name.c_str(), (at + "console.log('offset=' + [sys.utcOffset('" + o.zone + "', ms), sys.timezone()]);").c_str(), want);
  }
  // Every hour of two years, and the last and first second of every year for 400 years.
  // The calendar repeats itself after those, which is what the years before 1970 are held to,
  // because the C library here takes the changes of 1970 for them.
  for (const auto &z : kZones) {
    if (!z.valid || !strcmp(z.zone, "ABCDEFGHIJ+24:59:59")) continue;  // Date has whole minutes only
    const std::string src = std::string("const zone = '") + z.zone + R"JS(', kept = sys.timezone();
      sys.timezone(zone);
      const wrong = [];
      const look = ms => { if (sys.utcOffset(zone, ms) !== -new Date(ms).getTimezoneOffset()) wrong.push(new Date(ms).toISOString()); };
      for (let ms = Date.UTC(2027, 0, 1); ms < Date.UTC(2029, 0, 1); ms += 3600000) look(ms);
      for (let year = 1971; year < 2371; year++) for (const ms of [Date.UTC(year, 0, 1) - 1000, Date.UTC(year, 0, 1)]) {
        look(ms);
        const days = 146097 * 86400000;
        if (sys.utcOffset(zone, ms) !== sys.utcOffset(zone, ms - days)) wrong.push("400 years before " + new Date(ms).toISOString());
      }
      sys.timezone(kept);
      console.log('wrong=' + wrong.length + ' ' + wrong.slice(0, 3));
    )JS";
    expect_output((std::string("utcOffset: ") + z.zone + " is what Date goes by").c_str(), src.c_str(), "wrong=0 ");
  }
  expect_output("utcOffset: what is no zone or no time is refused, and nothing is converted",
                R"JS(
                  let ran = 0;
                  const hostile = { toString() { ran++; return "CET-1"; }, valueOf() { ran++; return 0; } };
                  const zones = [undefined, 0, hostile, "", "CET-1\0", "Europe/Berlin", "CET-1CEST"];
                  const times = [undefined, null, "0", hostile, NaN, Infinity, -Infinity, 8.64e15 + 1, -8.64e15 - 1];
                  const refused = (...args) => { try { sys.utcOffset(...args); } catch (e) { return e instanceof TypeError; } };
                  console.log('refused=' + [zones.every(z => refused(z, 0)), times.every(t => refused("CET-1", t)),
                    refused(), refused("CET-1"), ran]);
                )JS",
                "refused=true,true,true,true,0");
  expect_output("utcOffset: null is UTC, seconds are a fraction, and the first and last moments of a Date have one",
                R"JS(
                  const zone = "CET-1CEST,M3.5.0,M10.5.0/3";
                  console.log('edges=' + [sys.utcOffset(null, 0), sys.utcOffset("AAA0:00:30", 0),
                    sys.utcOffset(zone, 8.64e15), sys.utcOffset(zone, -8.64e15)]);
                )JS",
                "edges=0,-0.5,120,120");
  expect_output("utcOffset: a time between two seconds is in the one before it, before 1970 too",
                R"JS(
                  const zone = "CET-1CEST,M3.5.0,M10.5.0/3", change = Date.UTC(2026, 2, 29, 1), old = Date.UTC(1969, 2, 30, 1);
                  console.log('edge=' + [change - 1, change - 0.5, change, old - 1, old, old - 86400000 * 365].map(ms => sys.utcOffset(zone, ms)));
                )JS",
                "edge=60,60,120,60,120,60");
}

void sys_timezone_says_when_it_is_not_stored() {
  Preferences::host_refuse(true);
  expect_output("timezone: one that is not stored is not in force either",
                "console.log('zone=' + [sys.timezone('EST5'), sys.timezone(null), sys.timezone(), new Date(0).getHours()]);",
                "zone=false,false,CET-1,1");
  expect_output("timezone: the one there is needs no storing",
                "console.log('zone=' + sys.timezone('CET-1'));", "zone=true");
  Preferences::host_refuse(false);
  expect_output("timezone: and it can still be cleared", "console.log('zone=' + sys.timezone(null));", "zone=true");
}

}  // namespace

int main() {
  host_lvgl_begin();

  sys_timezone_is_read_before_the_first_script();
  sys_time_is_null_until_the_clock_is_set();
  sys_timezone_takes_what_the_c_library_can_read();
  sys_timezone_is_what_date_goes_by();
  sys_utc_offset_is_that_of_any_zone();
  sys_timezone_says_when_it_is_not_stored();
  sys_backlight_reads_the_default_before_any_is_set();
  sys_reports_what_the_hooks_say();
  sys_backlight_clamps_and_reaches_the_host();
  sys_backlight_reads_the_level_in_force();
  sys_backlight_refuses_what_is_not_a_number();
  sys_info_and_heap_have_the_documented_shape();
  time_keeps_going_past_32_bits();
  timer_periods_are_clamped();
  sys_pin_reads_and_writes_storage();
  fs_round_trips_a_file();
  fs_flash_prefix_targets_the_other_filesystem();
  fs_without_a_filesystem_throws();
  fs_write_says_when_a_text_is_not_stored();
  fs_write_over_a_file();
  the_file_in_the_docs_that_is_replaced_as_a_whole();
  fs_read_that_comes_up_short();
  fs_exists_of_a_file_that_cannot_be_opened();
  fs_names_that_fatfs_takes_for_another();
  fs_on_a_card_that_a_pc_wrote_to();
  fs_size_and_rename();

  const int rc = report("test_modules");
  host_lvgl_end();
  return rc;
}
