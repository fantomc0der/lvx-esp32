// test_memory.cpp — what sys.heap() and sys.gc() say, and which build a board runs.
//
// The build is here because this suite is stamped: CMakeLists.txt defines for it what
// flash.ps1's build_stamp.h does. test_modules is a suite without.

#include "host_test.h"

#include <fstream>
#include <sstream>

using namespace host_test;

namespace {

void a_stamped_build_says_so() {
  expect_output("build: sys.info() has the commit and the time",
                "const { commit, built } = sys.info(); console.log('built=' + [commit, built]);",
                "built=abc1234-dirty,2026-12-30T21:06:05Z");
  const size_t mark = host_serial_mark();
  jsvm_print_build();
  check("build: and so has the boot log",
        host_serial_since(mark).rfind("[app] firmware abc1234-dirty, built 2026-12-30T21:06:05Z, LVGL 9.", 0) == 0);
}

void each_heap_figure_is_its_own() {
  host_heap_set(MALLOC_CAP_INTERNAL, 101, 102, 103);
  host_heap_set(MALLOC_CAP_SPIRAM, 201, 202, 203);
  expect_output("heap: every figure is what its name says",
                "console.log('heap=' + JSON.stringify(sys.heap()));",
                "heap={\"internal\":101,\"psram\":201,\"internalLargest\":102,\"psramLargest\":202,"
                "\"internalMin\":103,\"psramMin\":203}");
  host_heap_unset();
}

// What each kind of thing that a script keeps adds, and that what it let go adds nothing.
void what_the_script_holds() {
  expect_output("gc: it returns three whole numbers", R"JS(
    const g = sys.gc();
    console.log("got=" + Object.keys(g) + " " + Object.values(g).every(n => Number.isInteger(n) && n > 100));
  )JS", "got=bytes,objects,blocks true");
  const char *const kGrew = R"JS(
    let kept, before;
    // Twice, because the first time leaves something for good: the engine makes most of
    // its own functions when they are first used, and sys.gc()'s result is held as well.
    const grew = make => {
      for (let i = 0; i < 2; i++) { kept = make(); kept = null; before = sys.gc(); }
      kept = make();
      const after = sys.gc();
      return { bytes: after.bytes - before.bytes, objects: after.objects - before.objects, blocks: after.blocks - before.blocks };
    };
  )JS";
  const auto says = [&](const char *name, const std::string &js, const char *want) {
    expect_output(name, (kGrew + js).c_str(), want);
  };
  says("gc: cycles that nobody can reach are gone", R"JS(
    const { bytes, objects, blocks } = grew(() => { for (let i = 0; i < 500; i++) { const o = {}; o.o = o; } });
    console.log("got=" + [bytes, objects, blocks]);
  )JS", "got=0,0,0");
  says("gc: and those somebody can reach are counted", R"JS(
    const { bytes, objects, blocks } = grew(() => Array.from({ length: 500 }, () => { const o = {}; o.o = o; return o; }));
    console.log("got=" + [bytes > 500 * 16, objects, blocks > 500]);
  )JS", "got=true,501,true");
  says("gc: bytes has a long text", R"JS(
    const { bytes, objects } = grew(() => "x".repeat(100000));
    console.log("got=" + [bytes > 100000 && bytes < 101000, objects]);
  )JS", "got=true,0");
  says("gc: blocks has what is in a Map, which the other two leave out", R"JS(
    const { bytes, objects, blocks } = grew(() => {
      const map = new Map();
      for (let i = 0; i < 200; i++) map.set(i, "x".repeat(300) + i);
      return map;
    });
    console.log("got=" + [bytes < 200 * 300, objects, blocks >= 400]);
  )JS", "got=true,1,true");
}

// Garbage in large pieces, which the engine does not count. The pool of the host build is
// 8 MB, as the board's PSRAM is.
void large_garbage_is_collected_in_time() {
  const std::string kPieces = R"JS(
    const text = "x".repeat(100 * 1024);
    // Copies: text + i would be a small object that refers to text.
    const copies = n => Array.from({ length: n }, () => ["", text].join("y"));
    // An object that only a collection frees, with so many times 100 KB.
    const ring = n => { const o = { texts: copies(n) }; o.o = o; return o; };
    const out = fn => { try { fn(); return "fits"; } catch (e) { return String(e); } };
  )JS";
  const auto says = [&](const char *name, const char *js, const char *want) {
    expect_output(name, (kPieces + js).c_str(), want);
  };
  says("large: 300 cycles of 100 KB each, one after another", R"JS(
    console.log("got=" + out(() => { for (let i = 0; i < 300; i++) ring(1); }));
  )JS", "got=fits");
  says("large: and in pieces of 3 MB", R"JS(
    console.log("got=" + out(() => { for (let i = 0; i < 20; i++) ring(30); }));
  )JS", "got=fits");
  says("large: and beside 5 MB that the script keeps", R"JS(
    const kept = ring(50);
    console.log("got=" + out(() => { for (let i = 0; i < 100; i++) ring(1); }) + kept.texts.length);
  )JS", "got=fits50");
  says("large: and in a text that grows", R"JS(
    console.log("got=" + out(() => {
      for (let i = 0; i < 40; i++) { const o = { s: "" }; o.o = o; const parts = []; for (let k = 0; k < 10; k++) parts.push(text); o.s = parts.join(""); }
    }));
  )JS", "got=fits");
  says("large: a script may try again what did not fit beside garbage", R"JS(
    const big = () => { text.repeat(50); };
    void ring(35);  // void, or it is what the script evaluates to, and held
    console.log("got=" + [out(big), out(big)]);
  )JS", "got=InternalError: out of memory,fits");

  says("large: and a buffer that did not fit", R"JS(
    const big = () => { new ArrayBuffer(50 * text.length); };
    void ring(35);
    console.log("got=" + [out(big), out(big)]);
  )JS", "got=InternalError: out of memory,fits");

  // A collection stops everything for a while, so there is none before half is used, and
  // the half is of what the last one left.
  const std::string kWatched = kPieces + R"JS(
    let watched;
    const watch = () => { watched = new WeakRef(ring(0)); };
    // One object, so that asking for a collection only now would be too late.
    const gone = () => { []; return watched.deref() === undefined; };
    const kept = [];
    watch();
  )JS";
  expect_output("large: nothing is collected before half of the memory is used", (kWatched + R"JS(
    kept.push(ring(35)); const early = gone();
    kept.push(ring(10));
    console.log("got=" + [early, gone()]);
  )JS").c_str(), "got=false,true");
  // Under ASan the engine also makes a small thing after a buffer, and the hook for that
  // sees how much is free. So what holds the one for calloc is the buffer that did not fit,
  // and test_memory_arenas.
  //
  // Each does it small first, so that the engine has the small things about it already and
  // asks for nothing but the large one.
  expect_output("large: a text that grew counts", (kWatched + R"JS(
    const join = (n, s) => { kept.push(Array(n).fill(s).join("")); };
    kept.push(ring(25)); join(17, "x".repeat(100)); gone(); join(17, text);
    console.log("got=" + gone());
  )JS").c_str(), "got=true");
  expect_output("large: and so does a buffer", (kWatched + R"JS(
    const buffer = n => { kept.push(new Uint8Array(n)); };
    buffer(1000); gone(); buffer(43 * text.length);
    console.log("got=" + gone());
  )JS").c_str(), "got=true");
  expect_output("large: and then not before half of the rest", (kWatched + R"JS(
    kept.push(ring(45)); gone();
    watch(); kept.push(ring(12)); const early = gone();
    kept.push(ring(8));
    console.log("got=" + [early, gone()]);
  )JS").c_str(), "got=false,true");
  expect_output("large: memory that comes free by itself counts again", (kWatched + R"JS(
    let texts = copies(55); gone();
    texts = null;
    watch(); kept.push(ring(35)); const early = gone();
    kept.push(ring(10));
    console.log("got=" + [early, gone()]);
  )JS").c_str(), "got=false,true");

  // Every collection has to be noticed, or the next is asked for by what an older one left,
  // and comes for nothing. Each round here is like the one before, so the engine's threshold
  // is the same after each. `spare` goes without a new object, which leaves only the array
  // for a second collection to come with.
  expect_output("large: a collection that ends like the last one is not followed by another", (kWatched + R"JS(
    const shapes = [{}, { texts: 0 }, ring(0)];  // or the engine makes them anew now and then
    let big, collected = 0, again = 0;
    for (let i = 0; i < 10; i++) {
      big = null; watch();
      let spare = ring(0);
      const ref = new WeakRef(spare);
      big = text.repeat(44); if (gone()) collected++;
      spare = null; [];
      if (ref.deref() === undefined) again++;
    }
    console.log("got=" + [collected, again]);
  )JS").c_str(), "got=10,0");
  expect_output("large: nor is one that small things brought about", (kWatched + R"JS(
    const litter = () => { for (let i = 0; i < 3000; i++) { const o = []; o.push(o); } };
    let big, more, early = 0;
    for (let i = 0; i < 10; i++) {
      big = more = null; big = "ab".repeat(2); litter();
      big = text.repeat(35); litter();
      watch(); more = text.repeat(8); if (gone()) early++;
    }
    kept.push(ring(16));
    console.log("got=" + [early, gone()]);
  )JS").c_str(), "got=0,true");
  expect_output("large: nor is one that the script asks for", (kWatched + R"JS(
    kept.push(ring(35)); sys.gc();
    watch(); kept.push(ring(10)); const early = gone();
    kept.push(ring(15));
    console.log("got=" + [early, gone()]);
  )JS").c_str(), "got=false,true");
}

// A promise takes the error for a rejection, and nobody hears of one that nothing catches.
void running_out_is_said() {
  const char kSaid[] = "[js] the script ran out of memory, and a promise or a catch has the error\n";
  struct { const char *name, *body; bool said; } const kCases[] = {
      // It can go on after an allocation has failed, with a collection at every step: a few bytes
      // decide that. The clock stands still here, so it takes a count to end it.
      {"out: a promise chain that keeps every step",
       "const kept = 'x'.repeat(7e6); let n = 4000; const next = () => n-- && Promise.resolve().then(next); next();", true},
      {"out: an async function", "(async () => { 'x'.repeat(1e7); })();", true},
      {"out: a script that catches it", "try { 'x'.repeat(1e7); } catch (e) {}", true},
      {"out: not beside the error itself", "lv.timer(10, () => 'x'.repeat(1e7), { once: true });", false},
      {"out: but beside another error", "lv.timer(10, () => { try { 'x'.repeat(1e7); } catch (e) {} null.other; }, { once: true });", true},
      {"out: nor for a script that has enough", "'x'.repeat(1e6);", false},
  };
  for (const auto &c : kCases) {
    const size_t mark = host_serial_mark();
    run_script(c.body);
    host_tick(20);
    jsvm_repl_line("'still here'");
    const std::string got = host_serial_since(mark);
    const size_t at = got.find(kSaid);
    check(c.name, (at != std::string::npos) == c.said && got.find(kSaid, at + 1) == std::string::npos &&
                  got.find("[repl] still here\n") != std::string::npos && !jsvm_script_ended());
    jsvm_stop();
    host_settle();
  }
}

// Memory is filled with smaller and smaller pieces until none fits, and there is still a line.
void a_full_memory_can_be_said() {
  expect_output("full: a script says so", R"JS(
    let kept = null, said = "nothing", failed = 0;
    for (let size = 1 << 20; size >= 1; size >>= 1) {
      try { while (true) { const o = { kept, size: new ArrayBuffer(size) }; kept = o; } } catch (e) { failed++; }
    }
    try { console.log("got=full", 1, true, null, undefined, "a", "b", "c"); said = "a line"; } catch (e) { said = "an error"; }
    kept = null;
    console.log("then=" + [said, failed]);
  )JS", "got=full 1 true null undefined a b c\nthen=a line,21");
  // More arguments than that take memory of their own.
  expect_output("full: a line of one more", "console.log('got=', 1, 2, 3, 4, 5, 6, 7, 8);", "got= 1 2 3 4 5 6 7 8");
  expect_output("full: a line of many arguments", "console.log('got=', ...Array(1000).fill('x'));", ("got=" + [] {
    std::string all;
    for (int i = 0; i < 1000; i++) all += " x";
    return all;
  }()).c_str());
}

// The props of a call that is made while another reads its own are kept in memory. Without it
// nothing is made and nothing changes, and the outer call goes on. That one takes no memory,
// or its getter would not be reached, also after calls that threw.
void a_call_inside_another_without_memory_for_its_props() {
  expect_output("full: a call inside another changes nothing", R"JS(
    const screen = lv.screen(), label = lv.label(screen, { text: "a", x: 3 }), props = { w: 40, y: 9 };
    // None of this takes memory by itself, so that it runs while there is none.
    let inSet = "not reached", inMaker = inSet;
    const sets = { get w() { try { label.set(props); inSet = "set"; } catch (e) { inSet = "threw"; } return 50; } };
    const makes = { get w() { try { lv.label(screen, props); inMaker = "made"; } catch (e) { inMaker = "threw"; } return 60; } };
    const throws = { get w() { throw 1; } };
    for (const call of [() => label.set(throws), () => lv.label(screen, throws)]) try { call(); } catch (e) {}
    const at = () => { const { x, y, w } = label.bounds(); return [x, y, w]; };
    let kept = null;
    for (let size = 1 << 20; size >= 1; size >>= 1) {
      try { while (true) { const o = { kept, size: new ArrayBuffer(size) }; kept = o; } } catch (e) {}
    }
    try { label.set(sets); } catch (e) {}
    try { lv.label(screen, makes); } catch (e) {}
    kept = null;
    sys.gc();
    // The outer call writes a w of its own over the inner one's, and no y.
    const full = [inSet, inMaker, at()];
    label.set(sets);
    const both = [inSet, at()];
    label.set(props);
    console.log("got=" + [full, both, at(), lv.label(screen).index()].join(" "));
  )JS", "got=threw,threw,3,0,50 set,3,9,50 3,9,40 2");
}

// The first read of a prop makes its name into an atom. Without memory for it the prop cannot be
// looked up, so the call is an error and not one that finds nothing, and the next finds it.
void a_prop_whose_name_has_no_memory() {
  expect_output("full: a prop that cannot be looked up is an error", R"JS(
    const label = lv.label(lv.screen()), props = { w: 40, longMode: "clip" };
    let said = "nothing", kept = null;
    for (let size = 1 << 20; size >= 1; size >>= 1) {
      try { while (true) { const o = { kept, size: new ArrayBuffer(size) }; kept = o; } } catch (e) {}
    }
    try { label.set(props); said = "set"; } catch (e) { said = "threw"; }
    kept = null;
    sys.gc();
    const before = label.bounds().w === 40;
    label.set(props);
    console.log("got=" + [said, before, label.bounds().w]);
  )JS", "got=threw,false,40");
}

// What reading the props asks the allocator for, which under ASan hears of every block that the
// engine takes. A name that is made into an atom for each read is a block or two for each, and
// so is any other waste of that sort. The script names no prop, so that it holds no atom of one.
//
// And how often it has the engine look for a name, which takes no memory while the atom of that
// name is held, but far longer than the property itself.
void reading_props_takes_no_memory() {
  const bool there = run_script(R"JS(
    const screen = lv.screen(), empty = {}, kinds = {};
    for (const kind in lv) if (!["screen", "size", "textWidth", "timer", "symbol"].includes(kind)) kinds[kind] = lv[kind](screen);
    kinds.row = kinds.list.add("a");
    const calls = {
      set: kind => kinds[kind].set(empty),
      bare: kind => lv[kind](screen),
      made: kind => lv[kind](screen, empty),
    };
    const go = (what, kind, times) => { for (let i = 0; i < times; i++) calls[what](kind); };
    for (const kind in kinds) { go("set", kind, 2); if (lv[kind]) { go("bare", kind, 2); go("made", kind, 2); } }
    sys.gc();
  )JS");
  check("props: a script with one widget of every kind", there);
  struct Asked { long blocks, names; };
  const auto asked_for = [](const std::string &what, const std::string &kind, int times) {
    const std::string line = "go('" + what + "', '" + kind + "', " + std::to_string(times) + ")";
    const size_t mark = host_serial_mark(), blocks = host_heap_allocations(), names = host_names_looked_for();
    jsvm_repl_line(line.c_str());
    const Asked asked = {static_cast<long>(host_heap_allocations() - blocks), static_cast<long>(host_names_looked_for() - names)};
    // One that throws does so the first time, and then asks for as much whatever `times` is.
    const std::string said = host_serial_since(mark);
    if (said != "[repl] undefined\n") bad(("props: " + line + " runs to its end").c_str(), said);
    return asked;
  };
  const auto no_more = [](const std::string &name, Asked more, Asked less) {
    check_eq((name + " no memory").c_str(), more.blocks - less.blocks, 0);
    check_eq((name + " no look for a name").c_str(), more.names - less.names, 0);
  };
  const size_t mark = host_serial_mark();
  jsvm_repl_line("Object.keys(kinds).join(' ') + ' .'");
  std::istringstream kinds(host_serial_since(mark).substr(strlen("[repl] ")));
  int seen = 0;
  for (std::string kind; kinds >> kind && kind != "."; seen++) {
    no_more("props: " + kind + ", a .set() of nothing takes", asked_for("set", kind, 9), asked_for("set", kind, 1));
    if (kind != "row")
      no_more("props: " + kind + ", a maker's take", asked_for("made", kind, 2), asked_for("bare", kind, 2));
  }
  check_eq("props: that was every kind, and a list's row", seen, 19);
  jsvm_stop();
  host_settle();
}

// The example under "Looking for a leak", on the engine and the timers it is written for.
void the_recipe_in_the_docs() {
  std::ifstream file(BINDING_API_PATH);
  std::stringstream doc;
  doc << file.rdbuf();
  const std::string text = doc.str();
  const size_t heading = text.find("\n### Looking for a leak\n");
  const size_t from = heading == std::string::npos ? heading : text.find("```js\n", heading);
  const size_t to = from == std::string::npos ? from : text.find("\n```", from);
  if (to == std::string::npos) return bad("recipe: it is in the docs", "no js block under the heading");
  const std::string recipe = text.substr(from + 6, to - from - 6);

  const struct { const char *name, *home, *want; } cases[] = {
    {"recipe: an app that leaves nothing", "box.clean();", "after 20 rounds: 0 bytes, 0 objects, 0 blocks\n"},
    {"recipe: garbage in cycles is not a leak", "box.clean(); const o = {}; o.o = o;",
     "after 20 rounds: 0 bytes, 0 objects, 0 blocks\n"},
    {"recipe: what stays after the first round is not one either", "box.clean(); if (!globalThis.once) globalThis.once = [{}, {}];",
     "after 20 rounds: 0 bytes, 0 objects, 0 blocks\n"},
    {"recipe: a list that grows by two objects a round is", "box.clean(); kept.push({}, {});", " bytes, 40 objects, "},
    {"recipe: a widget with a handler that nobody deletes is", "", " bytes, 40 objects, "},
  };
  for (const auto &c : cases) {
    const size_t mark = host_serial_mark();
    const std::string app = std::string("const box = lv.obj(lv.screen(), {}), kept = [];\n"
                                        "const showDetails = () => { lv.button(box, {}).on('click', () => {}); };\n"
                                        "const showHome = () => { ") + c.home + " };\n" + recipe;
    if (!run_script(app.c_str())) bad(c.name, "evaluation threw");
    host_tick(3000);
    jsvm_stop();
    host_settle();
    const std::string got = host_serial_since(mark);
    if (got.find(c.want) != std::string::npos) ok(c.name);
    else bad(c.name, got);
  }
}

}  // namespace

int main() {
  host_lvgl_begin();

  a_stamped_build_says_so();
  each_heap_figure_is_its_own();
  what_the_script_holds();
  large_garbage_is_collected_in_time();
  running_out_is_said();
  a_full_memory_can_be_said();
  a_call_inside_another_without_memory_for_its_props();
  a_prop_whose_name_has_no_memory();
  reading_props_takes_no_memory();
  the_recipe_in_the_docs();

  const int rc = report("test_memory");
  host_lvgl_end();
  return rc;
}
