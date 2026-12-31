// test_memory.cpp — what sys.heap() and sys.gc() say, and which build a board runs.
//
// The build is here because this suite is stamped: it defines the two functions that
// flash.ps1's build_stamp.cpp does, so it also shows that they are linked in place of the
// weak ones in jsvm_core.cpp. test_modules is the suite without them.

#include "host_test.h"

#include <fstream>
#include <sstream>

using namespace host_test;

const char *jsvm_build_commit() { return "abc1234-dirty"; }
const char *jsvm_build_time() { return "2026-12-30T21:06:05Z"; }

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
  the_recipe_in_the_docs();

  const int rc = report("test_memory");
  host_lvgl_end();
  return rc;
}
