// test_props.cpp — apply_props and the string→enum tables.
//
// These are the near-pure parts of bindings_lv.cpp, and the cheapest thing on
// the board to get wrong without noticing: a misspelled colour or alignment
// silently falls back to a default, so the UI is subtly wrong rather than
// broken, and nobody reads a stack trace about it.
//
// Everything here asserts through the script, using the same getters a script
// has, so a test says what a user of the binding would observe.

#include <algorithm>
#include <vector>

#include "host_test.h"
#include "lvgl.h"
#include <src/core/lv_obj_draw_private.h>
#include <src/core/lv_obj_private.h>
#include <src/widgets/arc/lv_arc_private.h>
#include <src/widgets/chart/lv_chart_private.h>
#include <src/widgets/dropdown/lv_dropdown_private.h>

using namespace host_test;

// The linker sends the binding layer's calls of lv_arc_set_rotation() here, because LVGL turns
// the angle round one turn at a time and keeps nothing of how far it had to.
static int32_t g_rotation_asked;
extern "C" void __real_lv_arc_set_rotation(lv_obj_t *obj, int32_t rotation);
extern "C" void __wrap_lv_arc_set_rotation(lv_obj_t *obj, int32_t rotation) {
  g_rotation_asked = rotation;
  __real_lv_arc_set_rotation(obj, rotation);
}

namespace {

// ---- the ordering rule ------------------------------------------------------

// The rule bindings_lv.cpp calls out explicitly: apply_props sets `value` near
// the top, before `options` exists, and LVGL clamps a selection against an empty
// list to zero. So `value` is applied a second time after the options are set.
// Without that, `{options, value}` in one call always lands on item 0.
void options_and_value_in_one_call() {
  expect_output("props: dropdown {options, value} selects the right item",
                R"JS(
                  const d = lv.dropdown(lv.screen(), { options: ["a","b","c","d"], value: 2 });
                  console.log('sel=' + d.value());
                )JS",
                "sel=2");

  expect_output("props: roller {options, value} selects the right item",
                R"JS(
                  const r = lv.roller(lv.screen(), { options: ["one","two","three"], value: 1 });
                  console.log('sel=' + r.value());
                )JS",
                "sel=1");

  // The same in two calls has always worked; worth pinning so a refactor that
  // "simplifies" the double-apply cannot break only the one-call form.
  expect_output("props: options then value in separate calls also works",
                R"JS(
                  const d = lv.dropdown(lv.screen(), { options: ["a","b","c","d"] });
                  d.set({ value: 3 });
                  console.log('sel=' + d.value());
                )JS",
                "sel=3");

  // Value beyond the end of the list: LVGL clamps, and the point is that it
  // clamps to the last real option rather than to zero.
  expect_output("props: an out-of-range value clamps to the last option",
                R"JS(
                  const d = lv.dropdown(lv.screen(), { options: ["a","b"], value: 9 });
                  console.log('sel=' + d.value());
                )JS",
                "sel=1");

  // Something with no length is no list and changes nothing. An empty list is one.
  expect_output("props: options that are no list are ignored, an empty list is not",
                R"JS(
                  const seen = [];
                  for (const tag of ["dropdown", "roller"]) {
                    const w = lv[tag](lv.screen(), { options: ["a","b","c"], value: 2 });
                    seen.push(w.set({ options: {} }).set({ options: 5 }).value(), w.set({ options: [] }).value());
                  }
                  console.log('kept=' + seen);
                )JS",
                "kept=2,0,2,0");

  // An empty choice is still one, wherever it stands, or the ones after it move up.
  expect_output("props: empty options keep their places",
                R"JS(
                  const seen = [];
                  for (const tag of ["dropdown", "roller"])
                    for (const options of [["", "a", "b"], ["", "", "b"], ["a", "", "b"], ["a", "b", ""]])
                      seen.push(lv[tag](lv.screen(), { options, value: 2 }).value(), lv[tag](lv.screen(), { options, value: 9 }).value());
                  console.log('places=' + seen.join(""));
                )JS",
                "places=2222222222222222");
}

// Any truthy value turns these on, not only a number other than zero.
void on_off_values_are_booleans() {
  expect_output("props: a switch, a checkbox and an led take a truthy value",
                R"JS(
                  const seen = [];
                  for (const tag of ["switch", "checkbox", "led"]) {
                    const w = lv[tag](lv.screen(), { value: "yes" });
                    seen.push(w.value(), w.value("").value(), w.set({ value: true }).value(), w.value(0).value(), w.value({}).value());
                  }
                  console.log('on=' + seen.map(Number).join(""));
                )JS",
                "on=101011010110101");
}

// ---- colours ----------------------------------------------------------------

uint32_t rgb_of(lv_color_t c) { return lv_color_to_u32(c) & 0xffffff; }

void colour_parsing() {
  // A hex string with and without the leading '#', and a plain number, are all
  // accepted forms. The binding has no style getter, so they are read back through
  // LVGL. Anything else is ignored, and an object is not converted.
  check("props: colour script evaluates", run_script(R"JS(
    const scr = lv.screen();
    for (const bg of ["#ff8800", "ff8800", 0xff8800]) lv.obj(scr, { bg });
    lv.obj(scr, { bg: "#ff8800" }).set({ bg: true }).set({ bg: { toString: () => "#112233" } });
    lv.chart(scr, { seriesColor: "#ff8800" });
    lv.chart(scr, {});
  )JS"));
  lv_obj_t *scr = lv_screen_active();
  for (int32_t i = 0; i < 4; i++)
    check_eq("props: a colour reaches the style", rgb_of(lv_obj_get_style_bg_color(lv_obj_get_child(scr, i), LV_PART_MAIN)),
             0xff8800);
  const uint32_t line[] = {0xff8800, rgb_of(lv_palette_main(LV_PALETTE_CYAN))};
  for (int32_t i = 0; i < 2; i++) {
    lv_obj_t *chart = lv_obj_get_child(scr, 4 + i);
    check_eq("props: a chart's line has its colour, or cyan",
             rgb_of(lv_chart_get_series_color(chart, lv_chart_get_series_next(chart, nullptr))), line[i]);
  }
  jsvm_stop();
  host_settle();

  // A malformed colour must not throw either. strtoul stops at the first bad
  // character, so this documents that the parse degrades instead of failing.
  expect_output("props: a malformed colour does not throw",
                R"JS(
                  const o = lv.obj(lv.screen(), { w: 10, h: 10, bg: "#zzz" });
                  console.log('badcolour=' + (o.index() >= 0));
                )JS",
                "badcolour=true");
}

// A component that has no props to give passes undefined or null.
void props_may_be_missing() {
  expect_output("props: every maker and .set() take something that is no object",
                R"JS(
                  const tags = Object.keys(lv).filter(k => !["screen", "size", "textWidth", "timer", "symbol"].includes(k));
                  let made = 0;
                  for (const tag of tags)
                    for (const none of [undefined, null, 5, "text"])
                      made += lv[tag](lv.screen(), none).set(none).index() >= 0;
                  console.log('made=' + tags.length + ' ' + made);
                )JS",
                "made=18 72");
}

// ---- sizes ------------------------------------------------------------------

void size_parsing() {
  // Percentages resolve against the parent's content area, which is the whole
  // reason a script can lay out for any panel. The display is created at the
  // board's real 320x172, so these numbers are the panel's numbers.
  // .bounds() reports the content area, so it is inset from the widget's own
  // width by padding and border. The assertion is therefore a relationship
  // rather than an exact number, but it must be the *ratio* and not merely
  // "narrower": dropping the LV_PCT() wrapper would resolve "50%" as 50 raw
  // pixels, which is still positive and still narrower than the parent. Half of
  // the parent's content width is a number only a real percentage produces.
  expect_output("props: a percentage width resolves against the parent",
                R"JS(
                  const box = lv.obj(lv.screen(), { w: "100%", h: 100, pad: 0, border: 0 });
                  const half = lv.obj(box, { w: "50%", h: 10, pad: 0, border: 0 });
                  const bb = box.bounds(), hb = half.bounds();
                  console.log('halfw=' + (hb.w > 0 && hb.w === Math.floor(bb.w / 2)));
                )JS",
                "halfw=true");

  // An exact number is available once padding is zeroed: the content area of a
  // 120px-wide box with no padding and no border is 120px.
  expect_output("props: a pixel width is taken literally",
                R"JS(
                  const box = lv.obj(lv.screen(), { w: 120, h: 40, pad: 0, border: 0 });
                  console.log('w=' + box.bounds().w);
                )JS",
                "w=120");

  // "content" shrink-wraps to the children, which is the third accepted form
  // and the one a script uses for a label-sized box.
  expect_output("props: a content-sized box is narrower than the screen",
                R"JS(
                  const box = lv.obj(lv.screen(), { w: "content", h: "content", pad: 0 });
                  lv.label(box, { text: "hi" });
                  console.log('content=' + (box.bounds().w > 0 && box.bounds().w < lv.size().w));
                )JS",
                "content=true");
}

// ---- text -------------------------------------------------------------------

// A textarea is the only widget whose text comes back through .value(), so it
// is what a round-trip can actually be asserted on. A label's text is
// write-only through this surface — there is no getter — which is why these
// cases use a textarea rather than the label they would more obviously use.
void text_round_trips() {
  expect_output("props: a textarea's text reads back",
                R"JS(
                  const t = lv.textarea(lv.screen(), { value: "hello panel" });
                  console.log('t=' + t.value());
                )JS",
                "t=hello panel");

  // Unicode matters: scripts are UTF-8, and the upload path has mangled it
  // before. This is the cheapest place to notice a byte-level regression.
  expect_output("props: non-ASCII text survives the round trip",
                R"JS(
                  const t = lv.textarea(lv.screen(), { value: "° 42µ ±3" });
                  console.log('t=' + t.value());
                )JS",
                "t=° 42µ ±3");

  expect_output("props: an empty string is not treated as absent",
                R"JS(
                  const t = lv.textarea(lv.screen(), { value: "start" });
                  t.value("");
                  console.log('len=' + t.value().length);
                )JS",
                "len=0");

  // A label still has to accept text without throwing, even though nothing
  // reads it back. Asserting the widget survives is all this surface allows.
  expect_output("props: a label accepts text",
                R"JS(
                  const l = lv.label(lv.screen(), { text: "written, not readable" });
                  console.log('label=' + (l.index() >= 0));
                )JS",
                "label=true");
}

// ---- text a script cannot read back -----------------------------------------

lv_obj_t *on_screen(int index) { return lv_obj_get_child(lv_screen_active(), index); }

void check_text(const char *name, const char *got, const char *want) {
  if (strcmp(got, want) == 0) ok(name);
  else bad(name, std::string("got \"") + got + "\", want \"" + want + "\"");
}

// A script can write a label's text and not read it, so LVGL is asked instead.
void set_text_reaches_the_label() {
  check("props: the text script runs", run_script(R"JS(
    const list = lv.list(lv.screen(), { w: 200, h: 100 });
    globalThis.row = list.add("before");
    globalThis.blank = list.add("");
    globalThis.button = lv.button(lv.screen(), { text: "before" });
    globalThis.checkbox = lv.checkbox(lv.screen(), { text: "before" });
    globalThis.label = lv.label(lv.screen(), { text: "before" });
  )JS"));
  lv_obj_t *list = on_screen(0), *button = on_screen(1);
  lv_obj_t *row = lv_obj_get_child(list, 0), *blank = lv_obj_get_child(list, 1);
  lv_obj_t *caption = lv_obj_get_child(row, 0);
  check_text("props: a row starts with the text it was added with",
             lv_list_get_button_text(list, row), "before");
  lv_obj_update_layout(row);
  lv_area_t was, is;
  lv_obj_get_coords(caption, &was);

  jsvm_repl_line("for (const w of [row, blank, button, checkbox, label]) w.set({ text: 'after' })");
  host_settle();

  check_text("props: .set({text}) changes a list row", lv_list_get_button_text(list, row), "after");
  check_text("props: and a row added with no text", lv_list_get_button_text(list, blank), "after");
  check_eq("props: in the label the list gave it, not a second one", lv_obj_get_child_count(row), 1);
  lv_obj_update_layout(row);
  lv_obj_get_coords(caption, &is);
  check("props: which stays where the list put it", is.x1 == was.x1 && is.y1 == was.y1);

  check_eq("props: a button keeps one label too", lv_obj_get_child_count(button), 1);
  check_text("props: .set({text}) changes a button",
             lv_label_get_text(lv_obj_get_child(button, 0)), "after");
  check_text("props: .set({text}) changes a checkbox", lv_checkbox_get_text(on_screen(2)), "after");
  check_text("props: .set({text}) changes a label", lv_label_get_text(on_screen(3)), "after");
  jsvm_stop();
  host_settle();
}

// The measurement app/selftest.js makes on the board, where LVGL cannot be
// asked: a second line of text makes a row taller.
void a_row_grows_with_its_text() {
  expect_output("props: a second line of text makes a row taller",
                R"JS(
                  const row = lv.list(lv.screen(), { w: 200, h: 100 }).add("one");
                  const h = row.bounds().h;
                  row.set({ text: "one\ntwo" });
                  console.log('taller=' + (row.bounds().h > h));
                )JS",
                "taller=true");
}

// ---- ranges and values ------------------------------------------------------

void ranges_clamp() {
  // The range must start above the default maximum of 100, or this case cannot
  // fail for the reason it is named. lv_bar_set_range() clamps the current value
  // into the new range, so with any range inside 0..100 both orders agree: apply
  // value first and it survives set_range() untouched. Starting the range at 100
  // separates them, because value-first clamps 150 to the default max of 100 and
  // set_range() then keeps it at the bottom of the new range.
  expect_output("props: a slider range is applied before its value",
                R"JS(
                  const s = lv.slider(lv.screen(), { range: [100, 200], value: 150 });
                  console.log('v=' + s.value());
                )JS",
                "v=150");

  // A value outside the range must clamp to the range, not wrap or pass through.
  expect_output("props: a value above the range clamps to its top",
                R"JS(
                  const s = lv.slider(lv.screen(), { range: [0, 50], value: 999 });
                  console.log('v=' + s.value());
                )JS",
                "v=50");

  // Same shape as the slider case above, and for the same reason: a range inside
  // 0..100 would agree under either order.
  expect_output("props: a bar takes a range too",
                R"JS(
                  const b = lv.bar(lv.screen(), { range: [400, 410], value: 407 });
                  console.log('v=' + b.value());
                )JS",
                "v=407");

  // The second end comes nearer the first, whichever way round the two are.
  // tools/test-lv-mock.mjs reads these rows and tries them on the mock.
  static const struct { const char *range, *value; int32_t held; } kWide[] = {
      {"[0, 4000000]", "9e6", 4000000},           {"[0, 4000001]", "9e6", 4000000},
      {"[0, 2147483647]", "2147483647", 4000000}, {"[-2147483648, 2147483647]", "2147483647", -2143483648},
      {"[-3e6, 3e6]", "3e6", 1000000},            {"[-2000000, 2000000]", "3e6", 2000000},
      {"[1790000000, 1790086400]", "0", 1790000000}, {"[2147483000, 2147483647]", "0", 2147483000},
      {"[2147483647, -2147483648]", "-2147483648", 2143483647}, {"[2147483647, -2147483648]", "2147483647", 2147483647},
      // An end past 32 bits is the nearest number in them, and what is no number is 0.
      {"[0, 3e9]", "2147483647", 4000000}, {"[0, 3e9]", "-1", 0}, {"[-3e9, 0]", "0", -2143483648},
      {"[-3e9, 0]", "-2147483648", -2147483648}, {"[3e9, 4e9]", "0", 2147483647}, {"[0, Infinity]", "9e6", 4000000},
      {"[0, -Infinity]", "-9e6", -4000000}, {"[NaN, 10]", "-5", 0}, {"[5]", "-5", 0}, {"[null, 10]", "-5", 0},
      {"[1.9, 10.9]", "-5", 1}, {"[1.9, 10.9]", "50", 10}, {"[-1.9, 10]", "-5", -1}, {"['5', '10']", "0", 5},
  };
  for (const char *tag : {"slider", "bar", "arc"}) {
    for (const auto &c : kWide) {
      const std::string script = std::string("console.log('v=' + lv.") + tag + "(lv.screen(), { range: " + c.range +
                                 ", value: " + c.value + " }).value())";
      expect_output(("props: " + script).c_str(), script.c_str(), ("v=" + std::to_string(c.held)).c_str());
    }
  }
  expect_output("props: an end of a range that cannot be a number throws",
                R"JS(
                  const s = lv.slider(lv.screen(), { range: [5, 10], value: 7 });
                  let threw = 0;
                  for (const range of [[Symbol(), 1], [1, 5n]]) try { s.set({ range }); } catch (e) { threw++; }
                  console.log('threw=' + threw + ' ' + s.value());
                )JS",
                "threw=2 7");
  // The other props that take a pair read it the same way.
  run_script("lv.chart(lv.screen(), { divs: [3e9, 4] })");
  check_eq("props: a pair for something else", reinterpret_cast<lv_chart_t *>(on_screen(0))->hdiv_cnt, 2147483647u);
  jsvm_stop();
  host_settle();
}

// The first end is where a widget starts and the second where it ends, whichever is larger.
void a_range_may_go_down() {
  for (const char *tag : {"slider", "bar", "arc"}) {
    const std::string script = std::string("const w = lv.") + tag + R"JS((lv.screen(), { range: [10, 0] });
      const seen = [w.value()];
      for (const v of [7, 20, -1, 10, 0, 3]) seen.push(w.value(v).value(), w.set({ value: v }).value());
      seen.push(w.set({ range: [0, 10] }).value(), w.set({ range: [8, 5] }).value(), w.set({ range: [10, 0] }).value());
      console.log('down=' + seen);)JS";
    expect_output((std::string("range: down, on lv.") + tag).c_str(), script.c_str(),
                  "down=0,7,7,10,10,0,0,10,10,0,0,3,3,3,5,5");
  }
  // The angles an arc is filled between, of 100 degrees from 0. As in a slider and a bar, it
  // is filled from the smaller end. LVGL takes -1 for a value it need not draw.
  static const struct { const char *js; int32_t from, to; } kFilled[] = {
      {"{ range: [0, 10], value: 3 }", 0, 30},     {"{ range: [10, 0], value: 3 }", 70, 100},
      {"{ range: [10, 0], value: 10 }", 0, 100},   {"{ range: [10, 0], value: 0 }", 100, 100},
      {"{ range: [10, 0] }", 100, 100},
      {"{ range: [10, 0], value: 3 }).set({ range: [0, 10] }", 0, 30},
      {"{ range: [0, 10], value: 3 }).set({ range: [10, 0] }", 70, 100},
      {"{ range: [0, 100], value: 3 }).set({ range: [10, 0] }", 70, 100},
      {"{ range: [-10, 10], value: -1 }).set({ range: [10, -10] }", 55, 100},
      {"{ range: [10, -10], value: -1 }).set({ range: [-10, 10] }", 0, 45},
  };
  for (const auto &c : kFilled) {
    const std::string js = std::string("lv.arc(lv.screen(), { angles: [0, 100] }).set(") + c.js + ")";
    run_script(js.c_str());
    lv_obj_t *arc = on_screen(0);
    const std::string got = std::to_string(static_cast<int32_t>(lv_arc_get_angle_start(arc))) + " to " +
                            std::to_string(static_cast<int32_t>(lv_arc_get_angle_end(arc)));
    check_text(("range: filled, " + js).c_str(), got.c_str(), (std::to_string(c.from) + " to " + std::to_string(c.to)).c_str());
    jsvm_stop();
    host_settle();
  }
}

// A number past 32 bits is the nearest in them wherever a value is one, so it comes to the
// same end of what the widget can hold as one that is only a little outside.
// tools/test-lv-mock.mjs reads this table and tries it on the mock.
const struct { const char *widget, *given; int32_t reads; } kPast32[] = {
    {"lv.slider(s, { range: [5, 50], value: 20 })", "3e9", 50},
    {"lv.slider(s, { range: [5, 50], value: 20 })", "-3e9", 5},
    {"lv.slider(s, { range: [5, 50], value: 20 })", "2 ** 32 + 7", 50},
    {"lv.slider(s, { range: [5, 50], value: 20 })", "Infinity", 50},
    {"lv.slider(s, { range: [5, 50], value: 20 })", "-Infinity", 5},
    {"lv.slider(s, { range: [5, 50], value: 20 })", "NaN", 5},
    {"lv.slider(s, { range: [5, 50], value: 20 })", "7.9", 7},
    {"lv.slider(s, { range: [5, 50], value: 20 })", "'9'", 9},
    {"lv.slider(s, { range: [50, 5], value: 20 })", "3e9", 50},
    {"lv.slider(s, { range: [-50, 50], value: 20 })", "-7.9", -7},
    {"lv.bar(s, { range: [5, 50], value: 20 })", "3e9", 50},
    {"lv.bar(s, { range: [5, 50], value: 20 })", "-3e9", 5},
    {"lv.arc(s, { range: [5, 50], value: 20 })", "3e9", 50},
    {"lv.arc(s, { range: [5, 50], value: 20 })", "-3e9", 5},
    {"lv.arc(s, { range: [2147483000, 2147483647] })", "Infinity", 2147483647},
    {"lv.roller(s, { options: ['a', 'b', 'c'], value: 1 })", "3e9", 2},
    {"lv.roller(s, { options: ['a', 'b', 'c'], value: 1, infinite: true })", "2 ** 32", 2},
    {"lv.roller(s, { options: ['a', 'b', 'c'], value: 1 })", "-(2 ** 32) + 1", 0},
    {"lv.dropdown(s, { options: ['a', 'b', 'c'], value: 1 })", "3e9", 2},
    {"lv.dropdown(s, { options: ['a', 'b', 'c'], value: 1 })", "-(2 ** 32) + 1", 0},
    {"(t => { for (const n of 'abc') t.addTab(n); return t; })(lv.tabview(s, { value: 1 }))", "3e9", 2},
    {"(t => { for (const n of 'abc') t.addTab(n); return t; })(lv.tabview(s, { value: 1 }))", "-(2 ** 32) + 1", 0},
};

void a_value_past_32_bits_is_the_nearest_in_them() {
  for (const auto &c : kPast32) {
    for (const char *how : {".set({ value: V })", ".value(V)"}) {
      std::string call = std::string(c.widget) + how;
      call.replace(call.rfind('V'), 1, c.given);
      expect_output(("props: " + call).c_str(), ("const s = lv.screen(); console.log('v=' + " + call + ".value())").c_str(),
                    ("v=" + std::to_string(c.reads)).c_str());
    }
  }
  expect_output("props: a tabview made with one, before its tabs", R"JS(
                  const t = lv.tabview(lv.screen(), { value: 3e9 });
                  for (const n of 'abc') t.addTab(n);
                  console.log('v=' + t.value());
                )JS",
                "v=2");
  expect_output("props: a value that cannot be a number throws", R"JS(
                  const w = lv.slider(lv.screen(), { value: 7 }), c = lv.chart(lv.screen(), {});
                  let threw = 0;
                  for (const v of [Symbol(), 5n])
                    for (const f of [() => w.value(v), () => w.set({ value: v }), () => c.push(v), () => c.set({ points: v })])
                      try { f(); } catch (e) { threw++; }
                  console.log('threw=' + threw + ' ' + w.value());
                )JS",
                "threw=8 7");
  static const struct { const char *given; int32_t lit; } kLamps[] = {
      {"3e9", 255}, {"2 ** 32", 255}, {"Infinity", 255}, {"256", 255}, {"-3e9", 0}, {"-(2 ** 32) + 9", 0}, {"NaN", 0}, {"9.9", 9}};
  for (const auto &c : kLamps) {
    run_script((std::string("lv.led(lv.screen(), { brightness: ") + c.given + " })").c_str());
    check_eq((std::string("props: an LED's brightness of ") + c.given).c_str(), lv_led_get_brightness(on_screen(0)), c.lit);
    jsvm_stop();
    host_settle();
  }
}

// What each has without a `value` is 0, held to the range it is given then or later.
void a_value_that_is_not_given_is_0_or_the_nearest_to_it() {
  static const struct { const char *range; int32_t reads; } kRanges[] = {
      {"[0, 100]", 0}, {"[0, 50]", 0}, {"[20, 60]", 20}, {"[-10, 10]", 0}, {"[-60, -20]", -20}, {"[100, 0]", 0},
      {"[60, 20]", 20}, {"[-20, -60]", -20}, {"[-40000, 0]", 0}, {"[-40000, -100]", -100}, {"[0, 4000000]", 0}};
  for (const char *tag : {"slider", "bar", "arc"}) {
    const std::string make = std::string("lv.") + tag + "(lv.screen()";
    expect_output(("no value: " + make + ")").c_str(), ("console.log('v=' + " + make + ").value())").c_str(), "v=0");
    for (const auto &c : kRanges)
      for (const std::string &js : {make + ", { range: " + c.range + " })", make + ").set({ range: " + c.range + " })"})
        expect_output(("no value: " + js).c_str(), ("console.log('v=' + " + js + ".value())").c_str(),
                      ("v=" + std::to_string(c.reads)).c_str());
  }
}

// ---- unknown props and bad values ------------------------------------------

// What the layer asks a props object for, how often and in what order, which decides whose
// getter, toString() or valueOf() runs first. tools/test-lv-mock.mjs runs this script on the
// fake lv too. It says how many calls it made and the first that did not go as READ has it.
const char *kReadOrder = R"JS(
// The kinds, "" being all, and what is read for them: a prop, an entry of it, and a name with
// () where it is converted. `new chart` is what only the maker reads.
const READ = [
  ["", "w w() h h() align align() x x() y y() text text()"],
  ["", "bg color"],
  ["", "font font() fixedDigits"],
  ["", "range range.0 range.0() range.1 range.1()"],
  ["", "value"],
  ["slider bar arc roller dropdown tabview textarea", "value()"],
  ["", "pad pad() radius radius()"],
  ["", "scroll hidden"],
  ["", "flex flex() flexAlign flexAlign.0 flexAlign.1"],
  ["", "border border() borderColor"],
  ["", "clickable"],
  ["", "textAlign textAlign() gap gap() opacity opacity()"],
  ["label", "longMode longMode()"],
  ["button row slider switch arc checkbox roller dropdown textarea", "disabled"],
  ["arc", "rotation rotation() angles angles.0 angles.0() angles.1 angles.1() knob"],
  ["arc spinner", "arcWidth arcWidth() trackColor"],
  ["slider bar arc spinner switch", "indicatorColor"],
  ["slider arc switch", "knobColor"],
  ["chart", "points points() divs divs.0 divs.0() divs.1 divs.1()"],
  ["tabview", "bar bar()"],
  ["roller dropdown", "options options.length options.length() options.0 options.0()"],
  ["roller", "infinite visibleRows visibleRows()"],
  ["led", "brightness brightness()"],
  ["spinner", "duration duration() sweep sweep()"],
  ["textarea", "placeholder placeholder() password oneLine maxLength maxLength()"],
  ["new chart", "seriesColor"],
];
const stepsOf = who => READ.filter(([kinds]) => !kinds || kinds === who || kinds.split(" ").includes(who) && !kinds.startsWith("new "))
  .flatMap(([, steps]) => steps.split(" "));

let log, act, length, calls = 0, wrong;
const step = name => { log.push(name); act(log.length); };
// Something that can be read and converted as any prop: each entry is another, and it is 1. A
// question other than what a prop is, such as which there are, is a step that READ has not.
const spy = (name, target = {}) => new Proxy(target, new Proxy({ get(_, k) {
  if (k === Symbol.toPrimitive) return () => { step(name + "()"); return 1; };
  const entry = name ? name + "." + k : k;
  step(entry);
  return k === "length" && !length ? undefined : spy(entry);
} }, { get(traps, trap) { if (trap !== "get") step(trap); return traps[trap]; } }));
// An object with the props themselves, written from the last that is read to the first.
const written = steps => {
  const props = { get notAProp() { step("notAProp"); } };
  for (const key of steps.filter(s => !/[.(]/.test(s)).reverse())
    Object.defineProperty(props, key, { enumerable: true, get() { step(key); return spy(key); } });
  return props;
};

const s = lv.screen(), OWN = new Error("thrown by a step");
let box, w;
const make = (kind, props) => kind === "row" ? lv.list(box).add("a") : kind === "tab" ? lv.tabview(box).addTab("a") : lv[kind](box, props);

function attempt(what, steps, call, props, want, does = () => {}) {
  s.clean();
  box = lv.obj(s);
  w = make(what.split(" ").pop());
  [log, act] = [[], does];
  let end = "done";
  try { call(props); } catch (e) { end = e === OWN ? "threw" : e.message; }
  calls++;
  const got = end + ": " + log.join(" ");
  if (got !== want) wrong ??= what + " " + got + ", not " + want;
}

const KINDS = Object.keys(lv).filter(name => !["screen", "size", "textWidth", "timer", "symbol"].includes(name));
for (const kind of [...KINDS, "row", "tab"]) for (const making of KINDS.includes(kind) ? [false, true] : [false]) {
  const what = (making ? "new " : "") + kind;
  const steps = stepsOf(kind).concat(making ? READ.filter(([kinds]) => kinds === what).flatMap(([, more]) => more.split(" ")) : []);
  const call = making ? props => lv[kind](box, props) : props => w.set(props);
  const upTo = n => steps.slice(0, n).join(" ");
  length = true;
  attempt(what, steps, call, spy(""), "done: " + upTo());
  attempt(what, steps, call, written(steps), "done: " + upTo());
  steps.forEach((_, i) => {
    attempt(what, steps, call, written(steps), "threw: " + upTo(i + 1), n => { if (n > i) throw OWN; });
    // Each from there on takes the widget down, or what the new one is for. The second finds it gone.
    attempt(what, steps, call, written(steps), "widget has been deleted: " + upTo(i + 2), n => { if (n > i) (making ? box : w).delete(); });
  });
  length = false;
  attempt(what, steps, call, spy(""), "done: " + steps.filter(step => !/^options\.(0|length\()/.test(step)).join(" "));
}
s.clean();
console.log("got=" + (calls > 2000) + " " + (wrong ?? "all as it says"));
)JS";

void props_are_read_in_one_order() {
  expect_output("the props are read once each, in the order that the table has", kReadOrder, "got=true all as it says");
}

// What each function of `lv` and each method of a widget converts and in which order, what it
// refuses and with which message, and what it returns. tools/test-lv-mock.mjs runs this on the
// fake lv too. It says whether it made a good many calls, and the first that did not go as
// its row has it.
const char *kArguments = R"JS(
const s = lv.screen(), OWN = new Error("thrown by a step"), hear = () => {};
let log = [], act = () => {}, calls = 0, wrong;
const tried = new Set();   // the calls, as they are written
const step = name => { log.push(name); act(log.length); };
// An argument that says when it is converted, and comes to v.
const arg = (name, v = 1) => ({ [Symbol.toPrimitive]() { step(name); return v; } });
// An object that says when one of these is read, and holds what the function returns.
const reads = props => {
  const out = {};
  for (const k of Object.keys(props)) Object.defineProperty(out, k, { enumerable: true, get() { step(k); return props[k](); } });
  return out;
};
const text = () => reads({ text: () => arg("text()", "t") });

const KINDS = Object.keys(lv).filter(name => !["screen", "size", "textWidth", "timer", "symbol"].includes(name));
const make = kind => kind === "screen" ? s : kind === "row" ? lv.list(s).add("a") : kind === "tab" ? lv.tabview(s).addTab("a") : lv[kind](s);

// What comes of a call on w: what it returns, or what it throws. The engine words its own errors.
function outcome(call, w, other) {
  let r;
  try { r = call(w, other); } catch (e) {
    return e === OWN ? "own" : /symbol/i.test(e.message) ? "no Symbol" : /bigint/i.test(e.message) ? "no BigInt" : e.name + ": " + e.message;
  }
  if (r === undefined) return "undefined";
  if (r === w) return "itself";
  if (Object(r) !== r) return typeof r === "number" ? "a number" : "" + r;
  if (r.set) return "a widget";
  if (r.stop) return "a timer" + r.restart() + r.stop();
  return Object.keys(r).join();
}

function check(what, want, call, kind, does = () => {}) {
  tried.add("" + call);
  s.clean();
  const w = kind && make(kind), other = lv.obj(s);
  [log, act] = [[], n => does(n, w || other)];
  const end = outcome(call, w, other);
  act = () => {};
  const got = (log.join(" ") + " | " + end).trim();
  calls++;
  if (got !== want) wrong ??= what + ": " + got + ", not " + want;
}

const DELETED = "TypeError: widget has been deleted", NO_WIDGET = "TypeError: LvWidget object expected";
// What `want` has before its "|", which are the steps, and what comes after them.
const split = want => { const at = want.indexOf("|"); return [want.slice(0, at).trim().split(" ").filter(Boolean), want.slice(at + 2)]; };
const joined = (steps, end) => (steps.join(" ") + " | " + end).trim();

// A row, and with it every step that throws. In `first` is what the call looks up before it
// converts anything ("widget"), or refuses before it looks the widget up ("name"). The rest
// converts first, so that a widget which goes meanwhile is found gone. `kind` is "" for a
// function of lv, where that is the parent if the row says so ("parent").
function row(what, kind, want, call, first = "") {
  const [steps, end] = split(want);
  check(what, want, call, kind);
  steps.forEach((_, i) => check(what + " throws at " + steps[i], joined(steps.slice(0, i + 1), "own"), call, kind, n => { if (n > i) throw OWN; }));
  if (!kind && first !== "parent") return;
  const gone = first === "name" ? end : DELETED;
  steps.forEach((_, i) => check(what + " deletes at " + steps[i], joined(steps, gone), call, kind, (n, w) => { if (n === i + 1) w.delete(); }));
  if (kind) check(what + " on a deleted one", joined(first === "widget" ? [] : steps, gone), w => { w.delete(); return call(w); }, kind);
}

// ---- .set(), and the props of a maker
const NOT_PROPS = { null: null, undefined, 5: 5, '"text"': "text", true: true, "a Symbol": Symbol("s"), "a BigInt": 5n };
const OBJECTS = { "a function": hear, "an array": [1], "an object": {} };
row("set()", "label", "| itself", w => w.set(), "widget");
row("set(props)", "label", "text text() | itself", w => w.set(text()), "widget");
row("set(props, more)", "label", "| itself", w => w.set({}, text()), "widget");
// Every object inherits this, and a number too, if it is asked.
Object.defineProperty(Object.prototype, "borderColor", { configurable: true, get() { log.push("borderColor"); } });
for (const [what, props] of Object.entries({ ...NOT_PROPS, ...OBJECTS })) {
  const read = what in OBJECTS ? "borderColor " : "";
  check("set(" + what + ")", read + "| itself", w => w.set(props), "obj");
  check("lv.obj(s, " + what + ")", read + "| a widget", () => lv.obj(s, props));
}
delete Object.prototype.borderColor;
const PARTS = ["roller", "tabview", "textarea"];
for (const kind of KINDS) {
  const maker = "lv." + kind, made = (...args) => lv[kind](...args);
  row(maker + "()", "", "| TypeError: widget(parent, props?) needs a parent", () => made());
  row(maker + "(parent)", "", "| a widget", (_, parent) => made(parent));
  row(maker + "(parent, props)", "", "text text() | a widget", (_, parent) => made(parent, text()), "parent");
  for (const none of [undefined, null, 5, "s", {}, s.set, lv.timer(1000, hear, { once: true })])
    row(maker + "(no widget, props)", "", "text text() | " + NO_WIDGET, () => made(none, text()));
  check(maker + "(deleted, props)", "text text() | " + DELETED, (_, parent) => { parent.delete(); return made(parent, text()); });
  for (const parts of PARTS)
    row(maker + "(" + parts + ", props)", "", "text text() | TypeError: an lv." + parts + " cannot have other widgets inside it",
        () => made(lv[parts](s), text()));
}

// ---- names that every object inherits
const NAMES = Object.getOwnPropertyNames(Object.prototype);
for (const name of NAMES) {
  const props = Object.defineProperty({}, name, { enumerable: true, value: 1 });
  for (const kind of KINDS) {
    check(kind + " with a prop " + name, "| a widget", () => lv[kind](s, props));
    check(kind + " set with a prop " + name, "| itself", w => w.set(props), kind);
  }
  for (const key of ["align", "flex", "textAlign", "longMode", "flexAlign", "bg", "color", "font", "gap", "opacity", "w", "value", "options"])
    for (const kind of ["label", "roller"]) check(kind + " with a " + key + " of " + name, "| itself", w => w.set({ [key]: name }), kind);
  row("on(" + name + ", fn)", "label", "| " + UNKNOWN(), w => w.on(name, hear), "name");
}

// ---- .on()
function UNKNOWN() { return "TypeError: unknown event (click/change/press/pressing/longpress/release/ready/cancel)"; }
row("on(event, fn)", "label", "name | itself", w => w.on(arg("name", "click"), hear));
row("on(unknown event, fn)", "label", "name | " + UNKNOWN(), w => w.on(arg("name", "tap"), hear), "name");
for (const name of [undefined, null, 1, "", "Click"]) row("on(" + name + ", fn)", "label", "| " + UNKNOWN(), w => w.on(name, hear), "name");
check("on(Symbol, fn)", "| no Symbol", w => w.on(Symbol("click"), hear), "label");
const needsFn = "| TypeError: on(event, fn) needs a function";
row("on()", "label", needsFn, w => w.on(), "name");
row("on(event)", "label", needsFn, w => w.on(arg("name", "click")), "name");
for (const fn of [undefined, null, "f", {}]) row("on(event, " + fn + ")", "label", needsFn, w => w.on(arg("name", "click"), fn), "name");

// ---- .value()
const VALUES = { slider: "a number", bar: "a number", arc: "a number", roller: "a number", dropdown: "a number", tabview: "a number", textarea: "",
                 switch: "false", checkbox: "false", led: "true" };
for (const kind of [...KINDS, "screen", "row", "tab"]) {
  const converts = ["a number", ""].includes(VALUES[kind]);
  const first = kind === "screen" ? null : "widget";
  const each = kind === "screen" ? (what, k, want, call) => check(what, want, call, k) : row;
  each(kind + ".value()", kind, ("| " + (VALUES[kind] ?? "undefined")).trim(), w => w.value(), first);
  each(kind + ".value(v)", kind, (converts ? "v " : "") + "| itself", w => w.value(arg("v")), first);
  check(kind + ".value(undefined)", "| itself", w => w.value(undefined), kind);
  check(kind + ".value(Symbol)", converts ? "| no Symbol" : "| itself", w => w.value(Symbol("s")), kind);
}

// ---- the methods of one kind: what each converts, and what it returns
for (const [name, its, steps, returns, call] of [
  ["add", "list", "v", "a widget", w => w.add(arg("v"))],
  ["add", "list", "", "a widget", w => w.add()],
  ["add", "list", "", "a widget", w => w.add(undefined, arg("more"))],
  ["addTab", "tabview", "v", "a widget", w => w.addTab(arg("v"))],
  ["addTab", "tabview", "", "a widget", w => w.addTab(undefined)],
  ["addTab", "tabview", "", "a widget", w => w.addTab(null)],
  ["addTab", "tabview", "", "TypeError: addTab(name) needs a name", w => w.addTab()],
  ["push", "chart", "v", "itself", w => w.push(arg("v"))],
  ["push", "chart", "", "itself", w => w.push()],
  ["push", "chart", "", "itself", w => w.push(null)],
  ["push", "chart", "", "itself", w => w.push(undefined)],
  ["target", "keyboard", "", "itself", w => w.target(null)],
  ["target", "keyboard", "", "TypeError: target() needs an lv.textarea, or null to detach", w => w.target()],
  ["target", "keyboard", "", NO_WIDGET, w => w.target(undefined)],
  ["target", "keyboard", "", NO_WIDGET, w => w.target(arg("v"))],
  ["open", "dropdown", "", "itself", w => w.open(arg("v"))],
  ["isOpen", "dropdown", "", "false", w => w.isOpen(arg("v"))],
  ["close", "dropdown", "", "itself", w => w.close(arg("v"))],
]) {
  row(its + "." + name, its, steps + (steps && " ") + "| " + returns, call);
  for (const kind of [...KINDS, "row", "tab"]) if (kind !== its)
    row(kind + "." + name, kind, steps + (steps && " ") + "| TypeError: " + name + "() only works on lv." + its + " widgets", call);
}
for (const [name, its] of [["add", "list"], ["addTab", "tabview"], ["push", "chart"]])
  check(its + "." + name + "(Symbol)", "| no Symbol", w => w[name](Symbol("s")), its);
check("target(textarea)", "| itself", w => w.target(lv.textarea(s)), "keyboard");
check("target(label)", "| TypeError: target() needs an lv.textarea, or null to detach", w => w.target(lv.label(s)), "keyboard");
check("target(deleted)", "| " + DELETED, w => { const t = lv.textarea(s); t.delete(); return w.target(t); }, "keyboard");

// ---- the methods of every kind
for (const kind of [...KINDS, "row", "tab"]) {
  row(kind + ".index()", kind, "| a number", w => w.index());
  row(kind + ".index(n)", kind, "n | itself", w => w.index(arg("n", 0)));
  row(kind + ".index(undefined)", kind, "| itself", w => w.index(undefined));
  row(kind + ".bounds()", kind, "| x,y,w,h", w => w.bounds(arg("v")));
  row(kind + ".clean()", kind, PARTS.includes(kind) ? "| TypeError: clean() would delete the parts this widget is made of" : "| itself",
      w => w.clean(arg("v")));
  row(kind + ".delete()", kind, "| undefined", w => w.delete(arg("v")));
}
for (const [what, call, want] of [["index(Symbol)", w => w.index(Symbol("s")), "no Symbol"], ["index(5n)", w => w.index(5n), "no BigInt"],
                                  ["set({ x: 5n })", w => w.set({ x: 5n }), "no BigInt"], ["set({ pad: 5n })", w => w.set({ pad: 5n }), "no BigInt"]])
  check(what, "| " + want, call, "obj");
check("push(5n)", "| no BigInt", w => w.push(5n), "chart");

// ---- the screen, whose handle is another on each call
check("screen.delete()", "| TypeError: the screen cannot be deleted (use .clean())", w => w.delete(), "screen");
for (const [what, call] of Object.entries({ set: w => w.set({}), on: w => w.on("click", hear), index: w => w.index(0), clean: w => w.clean() }))
  check("screen." + what + "()", "| itself", call, "screen");
check("screen.index()", "| a number", w => w.index(), "screen");

// ---- lv.timer(), lv.textWidth() and the rest
const needsTimerFn = "| TypeError: timer(ms, fn) needs a function", timerOptions = "| TypeError: timer(ms, fn, options) needs an object, as in { once: true }";
row("timer()", "", needsTimerFn, () => lv.timer());
row("timer(ms)", "", needsTimerFn, () => lv.timer(arg("ms")));
row("timer(ms, text)", "", needsTimerFn, () => lv.timer(arg("ms"), "f"));
row("timer(ms, fn)", "", "ms | a timerundefinedundefined", () => lv.timer(arg("ms"), hear));
row("timer(ms, fn, undefined)", "", "ms | a timerundefinedundefined", () => lv.timer(arg("ms"), hear, undefined));
row("timer(ms, fn, options)", "", "ms once | a timerundefinedundefined", () => lv.timer(arg("ms"), hear, reads({ once: () => arg("once()") })));
row("timer(ms, fn, function)", "", "ms | a timerundefinedundefined", () => lv.timer(arg("ms"), hear, hear));
row("timer(Symbol, fn, 5)", "", "| no Symbol", () => lv.timer(Symbol("s"), hear, 5));
const needsProps = "| TypeError: textWidth(text, props) needs an object, as in { font: 28 }";
row("textWidth()", "", "| TypeError: textWidth(text, props) needs a text", () => lv.textWidth());
row("textWidth(text)", "", "text | a number", () => lv.textWidth(arg("text")));
row("textWidth(text, undefined)", "", "text | a number", () => lv.textWidth(arg("text"), undefined));
row("textWidth(text, props)", "", "text font font() fixedDigits | a number",
    () => lv.textWidth(arg("text"), reads({ fixedDigits: () => arg("fixedDigits()"), font: () => arg("font()", 28), pad: () => 1 })));
row("textWidth(text, null props)", "", "text font fixedDigits | a number", () => lv.textWidth(arg("text"), reads({ fixedDigits: () => null, font: () => null })));
row("textWidth(text, function)", "", "text | a number", () => lv.textWidth(arg("text"), hear));
check("textWidth(text, Symbol font)", "| no Symbol", () => lv.textWidth("a", { font: Symbol("s"), get fixedDigits() { step("fixedDigits"); } }));
check("textWidth(Symbol, 5)", "| no Symbol", () => lv.textWidth(Symbol("s"), 5));
for (const props of Object.values(NOT_PROPS)) if (props !== undefined) {
  row("timer(ms, fn, " + typeof props + ")", "", "ms " + timerOptions, () => lv.timer(arg("ms"), hear, props));
  row("textWidth(text, " + typeof props + ")", "", "text " + needsProps, () => lv.textWidth(arg("text"), props));
}
check("size()", "| w,h", () => lv.size());
check("screen()", "| a widget", () => lv.screen());

// ---- what some of them come to
const wide = (...args) => lv.textWidth("a wide text", ...args);
const same = {
  "a font is a whole number": () => wide({ font: 28.9 }) === wide({ font: 28 }) && wide({ font: 28 }) !== wide({ font: 14 }),
  "in 32 bits": () => wide({ font: 2 ** 32 + 40 }) === wide({ font: 40 }) && wide({ font: "40" }) === wide({ font: 40 }),
  "the screen's font": () => {
    s.set({ font: 28 }).set({ font: 99 });
    const is = [wide(), wide({}), wide({ font: 99 }), wide({ font: "toString" }), wide({ font: null })].every(n => n === wide({ font: 28 }));
    s.set({ font: 14 });
    return is && wide() === wide({ font: 14 });
  },
  "a NUL ends a text": () => lv.textWidth("ab\0cd") === lv.textWidth("ab") && lv.textarea(s, { value: "ab\0cd" }).value() === "ab" &&
    lv.textarea(s).value("\0cd").value() === "",
  "and the name of an event": () => { const b = lv.button(s); return b.on("click\0x", hear) === b; },
  "a list of options in one text too": () => lv.roller(s, { options: "a\nb\0\nc", value: 2 }).value() === 1,
  "and each of several": () => lv.roller(s, { options: ["b", "a\0x"], value: 1 }).set({ options: ["a", "b"] }).value() === 0,
  "add() and addTab() take the last place": () => {
    const list = lv.list(s), tabs = lv.tabview(s);
    return [list.add(), list.add("b"), tabs.addTab(null), tabs.addTab(5)].map(w => w.index()).join() === "0,1,0,1";
  },
};
for (const [what, is] of Object.entries(same)) {
  s.clean();
  try { if (!is()) wrong ??= what + ": it does not"; } catch (e) { wrong ??= what + ": " + e.message; }
}
// The board has the methods in a prototype, and the fake on each widget.
for (const name of [...Object.getOwnPropertyNames(Object.getPrototypeOf(lv.obj(s))), ...Object.keys(lv.obj(s))])
  if (!Object.prototype[name] && typeof s[name] === "function" && ![...tried].some(call => call.includes("." + name + "("))) wrong ??= "no row calls " + name + "()";
s.clean();
console.log("arguments=" + (calls > 2000) + " " + (wrong ?? "all as it says"));
)JS";

void arguments_are_taken_as_the_rows_say() {
  expect_output("what a call converts, refuses and returns is what its row has", kArguments, "arguments=true all as it says");

  // A name that is there is a name, whatever it is. No script can read it back.
  check("addTab: pages are made", run_script("const t = lv.tabview(lv.screen()); for (const n of [undefined, null, 5, '', 'a\\0b']) t.addTab(n);"));
  std::string names;
  lv_obj_t *tabs = on_screen(0);
  for (uint32_t i = 0; i < lv_tabview_get_tab_count(tabs); i++)
    names += std::string(lv_label_get_text(lv_obj_get_child(lv_tabview_get_tab_button(tabs, i), 0))) + "|";
  check_text("addTab: what each is called", names.c_str(), "undefined|null|5||a|");
  jsvm_stop();
  host_settle();

  // Nor can one read the text of a row.
  check("add: rows are made", run_script("const l = lv.list(lv.screen()); for (const t of [undefined, null, 5, '', 'a\\0b']) l.add(t);"));
  std::string rows;
  lv_obj_t *list = on_screen(0);
  for (uint32_t i = 0; i < lv_obj_get_child_count(list); i++)
    rows += std::string(lv_list_get_button_text(list, lv_obj_get_child(list, i))) + "|";
  check_text("add: what each says", rows.c_str(), "undefined|null|5||a|");
  jsvm_stop();
  host_settle();
}

// The binding surface is curated, so a script naming something that does not
// exist is a typo. It must be ignored rather than throwing: a script is loaded
// at runtime and one bad prop should not take the whole app down.
void unknown_props_are_ignored() {
  expect_output("props: an unknown prop is ignored, not fatal",
                R"JS(
                  const t = lv.textarea(lv.screen(), { value: "ok", nonsenseProp: 42, alsoNot: "x" });
                  console.log('t=' + t.value());
                )JS",
                "t=ok");

  expect_output("props: a nonsense alignment falls back rather than throwing",
                R"JS(
                  const t = lv.textarea(lv.screen(), { value: "ok", align: "not-an-alignment" });
                  console.log('t=' + t.value());
                )JS",
                "t=ok");

  expect_output("props: a nonsense font falls back rather than throwing",
                R"JS(
                  const t = lv.textarea(lv.screen(), { value: "ok", font: 999 });
                  console.log('t=' + t.value());
                )JS",
                "t=ok");

  // An unknown *event* name is the deliberate exception to that leniency: a
  // handler that silently never fires is far harder to diagnose than a throw at
  // registration, so .on() validates and the message lists the valid names.
  expect_output("props: an unknown event name throws, unlike an unknown prop",
                R"JS(
                  const b = lv.button(lv.screen(), { text: "x" });
                  let msg = "";
                  try { b.on("not-an-event", () => {}); } catch (e) { msg = e.message; }
                  console.log('evt=' + (msg.indexOf("unknown event") === 0));
                )JS",
                "evt=true");
}

// ---- alignment and flex tables ---------------------------------------------

void alignment_names_are_accepted() {
  // Position, not absence of a throw. PropReader::word() walks kAligns and does nothing
  // on no match — the case above proves that — so a
  // try/catch here could never fire, and a name deleted or misspelled in the C
  // table would leave a "does it throw" assertion reporting PASS. Verified: two
  // names mangled in kAligns, suite still green.
  //
  // Instead each name is applied to an identical child and its bounds recorded.
  // Requiring all nine to be pairwise distinct catches a dropped or misspelled
  // entry, because an unrecognised name leaves the child where an unaligned one
  // sits and so collides with whichever real name lands there. The box is much
  // larger than the child so the nine anchors cannot coincide for want of room.
  //
  // Distinctness alone would not catch a *permuted* table: swapping two codes
  // leaves nine distinct positions and the count still reads 9. So the geometry
  // is asserted alongside it, which pins the mapping rather than the cardinality
  // — every top-* above every bottom-*, every *-left left of every *-right, and
  // center strictly inside both.
  expect_output("props: every alignment name puts the widget somewhere different",
                R"JS(
                  const box = lv.obj(lv.screen(), { w: 300, h: 150, pad: 0, border: 0 });
                  const names = ["center","top-left","top-mid","top-right",
                                 "bottom-left","bottom-mid","bottom-right",
                                 "left-mid","right-mid"];
                  const at = {}, seen = new Set();
                  for (const a of names) {
                    const r = lv.obj(box, { w: 20, h: 20, align: a }).bounds();
                    at[a] = r;
                    seen.add(r.x + ',' + r.y);
                  }
                  const hi = (ns, k) => Math.max(...ns.map(n => at[n][k]));
                  const lo = (ns, k) => Math.min(...ns.map(n => at[n][k]));
                  const tops = ["top-left","top-mid","top-right"];
                  const bots = ["bottom-left","bottom-mid","bottom-right"];
                  const lefts = ["top-left","bottom-left","left-mid"];
                  const rights = ["top-right","bottom-right","right-mid"];
                  const ordered = hi(tops,'y') < lo(bots,'y')
                               && hi(lefts,'x') < lo(rights,'x')
                               && at['center'].y > hi(tops,'y') && at['center'].y < lo(bots,'y')
                               && at['center'].x > hi(lefts,'x') && at['center'].x < lo(rights,'x');
                  console.log('aligns=' + seen.size + '/' + ordered);
                )JS",
                "aligns=9/true");

  // LV_ALIGN_TOP_LEFT puts a child exactly where an unaligned child already sits, so of the
  // names above "top-left" is the one whose loss the places do not show. It does when the
  // widget was somewhere else before.
  expect_output("props: top-left takes a widget back to where one with no align is",
                R"JS(
                  const box = lv.obj(lv.screen(), { w: 300, h: 150, pad: 0, border: 0 });
                  const at = w => { const { x, y } = w.bounds(); return x + ',' + y; };
                  const none = at(lv.obj(box, { w: 20, h: 20 })), b = lv.obj(box, { w: 20, h: 20, align: "center" });
                  const center = at(b);
                  b.set({ align: "top-left" });
                  console.log('topleft=' + (at(b) === none && center !== none));
                )JS",
                "topleft=true");

  // Flex flow is observable the same way: row lays children out along x and
  // column along y, so the first two children's coordinates say which flow the
  // table actually applied. An unrecognised name means no flow is set, and the
  // children stack at the origin like the column case — hence asserting row
  // separately from column rather than only that neither threw.
  expect_output("props: row flows along x and column along y",
                R"JS(
                  const scr = lv.screen();
                  const r = lv.obj(scr, { w: 200, h: 60, pad: 0, border: 0, flex: "row" });
                  const r1 = lv.obj(r, { w: 20, h: 20 }), r2 = lv.obj(r, { w: 20, h: 20 });
                  const c = lv.obj(scr, { w: 60, h: 200, pad: 0, border: 0, flex: "column" });
                  const c1 = lv.obj(c, { w: 20, h: 20 }), c2 = lv.obj(c, { w: 20, h: 20 });
                  const rb1 = r1.bounds(), rb2 = r2.bounds();
                  const cb1 = c1.bounds(), cb2 = c2.bounds();
                  const rowOk = rb2.x > rb1.x && rb2.y === rb1.y;
                  const colOk = cb2.y > cb1.y && cb2.x === cb1.x;
                  console.log('flows=' + (rowOk && colOk));
                )JS",
                "flows=true");

  // row-wrap and column-wrap differ from their unwrapped forms only once the
  // children overflow, so each gets its own case: enough children to force a
  // second line, then assert where they actually went. Without both, one of the
  // two wrap entries in kFlexFlows would be unasserted — a misspelling falls back
  // to no flow at all, which read_props does not report.
  //
  // "Something wrapped" is not enough to tell the two apart, which is the
  // permutation gap the review named: six 30px children in a 100px box produce a
  // 3x2 grid either way, so both flows put *some* child below the first and some
  // child right of it. Measured, the discriminator is the second child —
  // row-wrap gives 15:15 53:15 15:53 …, column-wrap gives 15:15 15:53 53:15 …,
  // so a row fills across before wrapping down and a column the reverse. Each
  // case asserts the grid formed *and* which way the fill ran, so swapping the
  // two codes fails both.
  expect_output("props: row-wrap fills across, then wraps onto a second line",
                R"JS(
                  const box = lv.obj(lv.screen(), { w: 100, h: 100, pad: 0, border: 0,
                                                    flex: "row-wrap" });
                  const kids = [];
                  for (let i = 0; i < 6; i++) kids.push(lv.obj(box, { w: 30, h: 30 }));
                  const b = kids.map(k => k.bounds());
                  const grid = b.some(r => r.x === b[0].x && r.y > b[0].y);
                  const across = b[1].y === b[0].y && b[1].x > b[0].x;
                  console.log('wrapped=' + (grid && across));
                )JS",
                "wrapped=true");

  // The mirror, for the fourth entry. Same grid, filled the other way: the second
  // child goes below the first and the wrap starts a new column to the right. An
  // unrecognised name leaves every child at the origin, which fails both halves.
  expect_output("props: column-wrap fills downward, then wraps into a second column",
                R"JS(
                  const box = lv.obj(lv.screen(), { w: 100, h: 100, pad: 0, border: 0,
                                                    flex: "column-wrap" });
                  const kids = [];
                  for (let i = 0; i < 6; i++) kids.push(lv.obj(box, { w: 30, h: 30 }));
                  const b = kids.map(k => k.bounds());
                  const grid = b.some(r => r.y === b[0].y && r.x > b[0].x);
                  const downward = b[1].x === b[0].x && b[1].y > b[0].y;
                  console.log('colwrapped=' + (grid && downward));
                )JS",
                "colwrapped=true");

  // kFlexAligns, the third and last string→enum table of the props, and the
  // one the review noted as unasserted. The box is deliberately *wider* than its
  // children need, and that free space is the mechanism: a main-axis placement
  // decides how to distribute what is left over, so END starts at `free`, CENTER
  // at free/2, BETWEEN spreads the gap to free/(n-1), AROUND to free/n/2 and
  // EVENLY to free/(n+1). Measured, the three x positions per name are:
  // start 15,53,91 / end 109,147,185 / center 62,100,138 / between 15,100,185 /
  // around 30,99,168 / evenly 38,99,160. Six distinct triples.
  //
  // "start" is the value a FlexAlign holds before the table is consulted,
  // so it is the one name a misspelling is indistinguishable from — the
  // same limit top-left has, and stated for the same reason.
  //
  // As with kAligns, distinctness alone would not see a permuted table, so the
  // ordering is pinned too, and it has to be a *total* order over the five
  // placements that move the first child: start < around < evenly < center < end.
  // Three links were not enough — with only start < center < end and
  // around < evenly, swapping center's and evenly's codes satisfied every clause
  // and still gave six distinct triples. `between` is pinned separately, as the
  // only name that puts the first child where `start` does and the last where
  // `end` does.
  expect_output("props: every flexAlign name distributes children differently",
                R"JS(
                  const names = ["start","end","center","between","around","evenly"];
                  const at = {}, seen = new Set();
                  for (const a of names) {
                    const box = lv.obj(lv.screen(), { w: 200, h: 40, pad: 0, border: 0,
                                                      flex: "row", flexAlign: a });
                    const k = [lv.obj(box, { w: 30, h: 20 }), lv.obj(box, { w: 30, h: 20 }),
                               lv.obj(box, { w: 30, h: 20 })];
                    at[a] = k.map(x => x.bounds().x);
                    seen.add(at[a].join(','));
                  }
                  const x0 = n => at[n][0], xl = n => at[n][2];
                  const pinned = x0("start") < x0("center") && x0("center") < x0("end")
                              && x0("between") === x0("start") && xl("between") === xl("end")
                              && x0("around") < x0("evenly") && x0("evenly") < x0("center");
                  console.log('flexaligns=' + seen.size + '/' + pinned);
                )JS",
                "flexaligns=6/true");

  // flexAlign takes two shapes, and the case above only ever passes a string, so
  // only the JS_IsString(v) half of PropReader::flex_align() runs.
  // The array form is the one every shipped app uses (app/apps/tasks.js) and the
  // one docs/binding-api.md documents, and it is the half reaching
  // JS_GetPropertyUint32 — a JSValue refcount pair inside a two-shape prop is
  // exactly what this suite is for.
  //
  // apply_props passes flex_align.v.cross to both the cross and the track argument, and
  // those are different things in LVGL: cross_place positions an item inside its
  // own track, track_place positions the tracks inside the container. A track's
  // cross size is its widest child, so a single-child track leaves cross_place
  // nothing to move, and an earlier version of this case measured track_place
  // while claiming both — stubbing the track argument to START failed it and
  // stubbing the cross argument did not. Two children of different widths
  // separate them: the narrow child's right edge against the wide child's is
  // inside the track wherever the track itself ended up, so this observes
  // cross_place and not track_place. Measured, the stubs now fail the other way
  // round. track_place is consequently unasserted, which is the honest state:
  // asserting it would need a second track, and a column whose tracks wrap.
  expect_output("props: flexAlign accepts the [main, cross] array form",
                R"JS(
                  const mk = (cross) => {
                    const box = lv.obj(lv.screen(), { w: 200, h: 120, pad: 0, border: 0,
                                                      flex: "column",
                                                      flexAlign: ["start", cross] });
                    const wide = lv.obj(box, { w: 120, h: 20 });
                    const narrow = lv.obj(box, { w: 30, h: 20 });
                    const w = wide.bounds(), n = narrow.bounds();
                    return { flush: n.x + n.w === w.x + w.w, left: n.x === w.x };
                  };
                  console.log('cross=' + (mk("end").flush && mk("start").left));
                )JS",
                "cross=true");
}

// ---- an LED's value and brightness ------------------------------------------

// What LVGL paints a widget with the next time it draws it.
struct Painted { uint32_t fill = 0; bool glow = false; };

void painted_cb(lv_event_t *e) {
  Painted *out = static_cast<Painted *>(lv_event_get_user_data(e));
  lv_draw_task_t *task = lv_event_get_draw_task(e);
  if (lv_draw_fill_dsc_t *fill = lv_draw_task_get_fill_dsc(task)) out->fill = rgb_of(fill->color);
  if (lv_draw_task_get_box_shadow_dsc(task)) out->glow = true;
}

Painted paint(lv_obj_t *obj) {
  Painted out;
  lv_obj_add_flag(obj, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
  lv_obj_add_event_cb(obj, painted_cb, LV_EVENT_DRAW_TASK_ADDED, &out);
  lv_obj_invalidate(obj);
  lv_refr_now(nullptr);
  lv_obj_remove_event_cb_with_user_data(obj, painted_cb, &out);
  return out;
}

// `value` is whether the lamp is lit and `brightness` how bright it is while it is.
// A script reads back only the first, so LVGL is asked for the other.
void an_led_keeps_value_and_brightness_apart() {
  // Every way to give both, over a lamp that starts out as neither.
  const size_t mark = host_serial_mark();
  check("props: the led matrix script runs", run_script(R"JS(
    const start = on => lv.led(lv.screen(), { value: !on, brightness: 33 });
    const ways = [
      (value, brightness) => lv.led(lv.screen(), { value, brightness }),
      (value, brightness) => lv.led(lv.screen(), { brightness, value }),
      (value, brightness) => start(value).set({ value, brightness }),
      (value, brightness) => start(value).set({ brightness, value }),
      (value, brightness) => start(value).set({ value }).set({ brightness }),
      (value, brightness) => start(value).set({ brightness }).set({ value }),
      (value, brightness) => start(value).value(value).set({ brightness }),
      (value, brightness) => start(value).set({ brightness }).value(value),
    ];
    const read = [];
    for (const value of [true, false])
      for (const brightness of [0, 1, 79, 80, 81, 120, 254, 255])
        for (const way of ways) read.push(way(value, brightness).value() === value);
    console.log('ledreads=' + read.length + ' ' + read.every(Boolean));
  )JS"));
  check_printed("props: an led reads back the value it was given", mark, "ledreads", "128 true");
  const int levels[] = {0, 1, 79, 80, 81, 120, 254, 255};
  int index = 0, wrong = 0;
  for (const bool on : {true, false})
    for (const int level : levels)
      for (int way = 0; way < 8; way++) {
        const int got = lv_led_get_brightness(on_screen(index++));
        if (got == (on ? level : 0)) continue;
        wrong++;
        printf("led: value %d, brightness %d, way %d is lit at %d\n", on, level, way, got);
      }
  check_eq("props: an led is lit at its brightness when on, and at 0 when off", wrong, 0);
  jsvm_stop();
  host_settle();

  const struct { const char *name, *js; bool on; int lit; } cases[] = {
      {"props: a new led is on at full brightness", "lv.led(s)", true, 255},
      {"props: brightness alone leaves a new led on", "lv.led(s, { brightness: 120 })", true, 120},
      {"props: an led turned off and on by .value() keeps its brightness",
       "lv.led(s, { brightness: 120 }).value(false).value(true)", true, 120},
      {"props: an led turned off and on by .set() keeps its brightness",
       "lv.led(s, { brightness: 120 }).set({ value: false }).set({ value: true })", true, 120},
      {"props: turning on an led that is on keeps its brightness",
       "lv.led(s, { value: true, brightness: 120 }).value(true)", true, 120},
      {"props: brightness does not turn an led on", "lv.led(s, { value: false }).set({ brightness: 200 })", false, 0},
      {"props: brightness set while off is there once on",
       "lv.led(s, { value: false }).set({ brightness: 200 }).value(true)", true, 200},
      {"props: an led turned on at brightness 0 is on, and dark", "lv.led(s, { value: true, brightness: 0 })", true, 0},
      {"props: brightness over 255 is 255", "lv.led(s, { brightness: 300 })", true, 255},
      {"props: brightness under 0 is 0", "lv.led(s, { brightness: -5 })", true, 0},
      {"props: brightness out of range does not turn an led on", "lv.led(s, { value: false, brightness: 300 })", false, 0},
      {"props: a null brightness leaves an led's as it was",
       "lv.led(s, { brightness: 120 }).set({ brightness: null, color: '#ff0000' })", true, 120},
  };
  for (auto &c : cases) {
    const size_t from = host_serial_mark();
    run_script((std::string("const s = lv.screen(); console.log('ledon=' + ") + c.js + ".value());").c_str());
    check_printed(c.name, from, "ledon", c.on ? "true" : "false");
    check_eq(c.name, lv_obj_get_child_count(lv_screen_active()) ? lv_led_get_brightness(on_screen(0)) : -1, c.lit);
    jsvm_stop();
    host_settle();
  }

  check("props: the led colour script runs", run_script(R"JS(
    for (const value of [true, false]) lv.led(lv.screen(), { value, color: "#00ff00", w: 40, h: 40, x: value ? 20 : 120, y: 50 });
  )JS"));
  const Painted on = paint(on_screen(0)), off = paint(on_screen(1));
  check_eq("props: an led that is on is drawn in its colour", on.fill, 0x00ff00);
  check("props: and glows", on.glow);
  check_eq("props: an led that is off is drawn black", off.fill, 0x000000);
  check("props: and does not glow", !off.glow);
  jsvm_stop();
  host_settle();
}

// ---- an arc's knob ----------------------------------------------------------

// What the panel shows, kept from one flush to the next as the panel does. So a change
// that LVGL was not told to redraw leaves the old pixels here too.
constexpr int kPanelW = 320, kPanelH = 172;
using Panel = std::vector<uint16_t>;
Panel g_panel(kPanelW * kPanelH);

void flush_to_panel(lv_display_t *disp, const lv_area_t *a, uint8_t *px) {
  const uint16_t *from = reinterpret_cast<const uint16_t *>(px);
  const int32_t w = lv_area_get_width(a);
  for (int32_t y = a->y1; y <= a->y2; y++, from += w)
    std::copy(from, from + w, g_panel.begin() + y * kPanelW + a->x1);
  lv_display_flush_ready(disp);
}

struct ArcLook {
  Panel panel;
  int32_t value, min, max, rotation, start, end, ext;
  uint32_t styles;
};

ArcLook look_at(lv_obj_t *arc) {
  lv_refr_now(nullptr);
  return {g_panel, lv_arc_get_value(arc), lv_arc_get_min_value(arc), lv_arc_get_max_value(arc),
          lv_arc_get_rotation(arc), static_cast<int32_t>(lv_arc_get_bg_angle_start(arc)),
          static_cast<int32_t>(lv_arc_get_bg_angle_end(arc)), lv_obj_get_ext_draw_size(arc), arc->style_cnt};
}

bool same_look(const ArcLook &a, const ArcLook &b) {
  return a.panel == b.panel && a.value == b.value && a.min == b.min && a.max == b.max && a.rotation == b.rotation &&
         a.start == b.start && a.end == b.end && a.ext == b.ext;
}

// The rest of what a script can say about an arc.
const char *const kArcProps =
    "{ range: [0, 50], value: 20, rotation: 30, angles: [90, 330], color: '#ff0000', bg: '#203040', pad: 9, "
    "radius: 3, border: 2, borderColor: '#00ff00' }";

// An arc that was only ever one way, with `props` given or not. The one without a knob
// is made with LVGL's own calls: it has no style on that part at all.
ArcLook plain_arc(bool knob, bool props) {
  run_script((std::string("lv.arc(lv.screen(), { w: 120, h: 120, align: 'center' }).set(") +
              (props ? kArcProps : "{}") + ")").c_str());
  lv_obj_t *arc = on_screen(0);
  if (!knob)
    lv_obj_remove_style(arc, nullptr, static_cast<lv_style_selector_t>(LV_PART_KNOB) |
                                          static_cast<lv_style_selector_t>(LV_STATE_ANY));
  lv_obj_invalidate(lv_screen_active());
  const ArcLook out = look_at(arc);
  jsvm_stop();
  host_settle();
  return out;
}

// Every way to set the knob up to three times, after making the arc with one, without
// one and without saying, with the other props given at each point along the way.
void an_arc_takes_its_knob_off_and_puts_it_back() {
  lv_display_t *disp = lv_display_get_default();
  lv_display_set_flush_cb(disp, flush_to_panel);
  const ArcLook want[2][2] = {{plain_arc(false, false), plain_arc(false, true)},
                              {plain_arc(true, false), plain_arc(true, true)}};
  check("knob: it can be seen", want[0][0].panel != want[1][0].panel && want[0][1].panel != want[1][1].panel);

  int cases = 0, looks = 0, touch = 0, residue = 0;
  for (const char *first : {"", "knob: true", "knob: false"})
    for (int length = 0; length <= 3; length++)
      for (int bits = 0; bits < (1 << length); bits++)
        for (int at = -1; at <= length; at++) {  // -1 is never
          bool knob = strcmp(first, "knob: false") != 0;
          std::string name = std::string("{ ") + first + " }";
          run_script((std::string("globalThis.a = lv.arc(lv.screen(), { w: 120, h: 120, align: 'center', ") + first +
                      " }); globalThis.others = " + kArcProps + ";" + (at == 0 ? "a.set(others)" : "")).c_str());
          lv_obj_t *arc = on_screen(0);
          lv_refr_now(nullptr);
          for (int i = 0; i < length; i++) {
            knob = bits >> i & 1;
            name += knob ? " true" : " false";
            jsvm_repl_line(knob ? "a.set({ knob: true })" : "a.set({ knob: false })");
            if (at == i + 1) jsvm_repl_line("a.set(others)");
            lv_refr_now(nullptr);
          }
          const ArcLook got = look_at(arc), &plain = want[knob][at >= 0];
          cases++;
          if (!same_look(got, plain)) { looks++; printf("knob: %s, others at %d: looks wrong\n", name.c_str(), at); }
          if (knob && got.styles != plain.styles) residue++;
          if (lv_obj_has_flag(arc, LV_OBJ_FLAG_CLICKABLE) != knob) touch++;
          jsvm_stop();
          host_settle();
        }
  check_eq("knob: every sequence was tried", cases, 3 * (1 * 2 + 2 * 3 + 4 * 4 + 8 * 5));
  check_eq("knob: an arc looks as if it had always been the way it was last set", looks, 0);
  check_eq("knob: and can be touched when it has one", touch, 0);
  check_eq("knob: and putting it back leaves no style behind", residue, 0);
}

// An arc made without a value is drawn as one with the value that it reads as.
void an_arc_without_a_value_is_drawn_empty() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  const auto look = [](const std::string &props) {
    run_script(("lv.arc(lv.screen(), { w: 120, h: 120, " + props + " })").c_str());
    lv_obj_invalidate(lv_screen_active());
    const ArcLook out = look_at(on_screen(0));
    jsvm_stop();
    host_settle();
    return out;
  };
  for (const char *props : {"", "angles: [0, 360]", "angles: [180, 0], rotation: 20", "knob: false", "range: [0, 10]",
                            "range: [20, 60]", "range: [100, 0]", "range: [-10, 10]"}) {
    const ArcLook got = look(props);
    check((std::string("no value: an arc with { ") + props + " } looks like one given it").c_str(),
          same_look(got, look(std::string(props) + (*props ? ", " : "") + "value: " + std::to_string(got.value))));
  }
  check("no value: another can be seen", !(look("").panel == look("value: 50").panel));
}

// Whole turns are taken off an angle that is more than one away from the circle, before
// LVGL takes off its own one. So an angle that only ever grows goes on pointing round.
void an_arcs_angles_are_within_a_turn_or_two() {
  static const struct { const char *angles; int32_t start, end; } kTurns[] = {
      {"[0, 360]", 0, 360},     {"[0, 361]", 0, 1},       {"[0, 720]", 0, 360},        {"[0, 721]", 0, 1},
      {"[0, 1080]", 0, 360},    {"[0, 1170]", 0, 90},     {"[1000, 1090]", 280, 10},   {"[725, 800]", 5, 80},
      {"[-90, 90]", -90, 90},   {"[-360, 0]", -360, 0},   {"[-361, 0]", -1, 0},        {"[-1000, -900]", -280, -180},
      {"[0, 3e9]", 0, 127},     {"[0, Infinity]", 0, 127}, {"[-Infinity, 0]", -128, 0}, {"[NaN, 90]", 0, 90},
  };
  for (const auto &c : kTurns) {
    run_script((std::string("lv.arc(lv.screen(), { w: 120, h: 120, value: 50, angles: ") + c.angles + " })").c_str());
    lv_obj_t *arc = on_screen(0);
    const std::string got = std::to_string(static_cast<int32_t>(lv_arc_get_bg_angle_start(arc))) + " to " +
                            std::to_string(static_cast<int32_t>(lv_arc_get_bg_angle_end(arc)));
    check_text((std::string("angles: ") + c.angles).c_str(), got.c_str(),
               (std::to_string(c.start) + " to " + std::to_string(c.end)).c_str());
    jsvm_stop();
    host_settle();
  }
}

// So are they off a `rotation`, which LVGL brings to 0 to 359 by one turn at a time.
void an_arcs_rotation_is_within_a_turn_or_two() {
  static const struct { const char *given; int32_t turned; } kRotations[] = {
      {"2147483647", 127}, {"-2147483648", 232}, {"3e9", 224}, {"Infinity", 0}, {"NaN", 0}, {"-90.9", 270}};
  const auto near = [] { return g_rotation_asked >= -360 && g_rotation_asked <= 720; };
  for (const auto &c : kRotations) {
    run_script((std::string("lv.arc(lv.screen(), { rotation: ") + c.given + " })").c_str());
    check_eq((std::string("rotation: ") + c.given).c_str(), lv_arc_get_rotation(on_screen(0)), c.turned);
    check((std::string("rotation: ") + c.given + ", in a few steps").c_str(), near());
    jsvm_stop();
    host_settle();
  }
  run_script("globalThis.a = lv.arc(lv.screen())");
  std::string wrong;
  for (int32_t n = -1100; n <= 1100; n++) {
    jsvm_repl_line(("a.set({ rotation: " + std::to_string(n) + " })").c_str());
    if (lv_arc_get_rotation(on_screen(0)) != (n % 360 + 360) % 360 || !near()) wrong += " " + std::to_string(n);
  }
  check_text("rotation: every one from -1100 to 1100 points the way it says", wrong.c_str(), "");
  jsvm_stop();
  host_settle();
}

// -32768 is what LVGL has for an arc that was given no value. One that really has it is drawn
// like an arc with the same steps, each on a range one higher, in which no number is special.
// N(n) is n in the first and n + 1 in the second.
void an_arc_is_drawn_at_lvgls_mark_for_no_value() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  static const struct { const char *made, *then; int32_t from, to; } kSteps[] = {
      {"range: [N(-32768), N(-32668)], value: N(-32768)", "", 0, 0},
      {"range: [N(-32768), N(-32668)], value: N(-32718)", "a.value(N(-32768))", 0, 0},
      {"range: [N(-32768), N(-32668)], value: N(-32718)", "a.set({ value: N(-32768) })", 0, 0},
      {"range: [N(-32768), N(-32668)], value: N(-32768)", "a.value(N(-32718))", 0, 50},
      {"range: [N(-32768), N(-32668)], value: N(-32768)", "a.value(N(-32767))", 0, 1},
      // In the middle of a range, and at its larger end, which is the nearest to 0.
      {"range: [N(-32818), N(-32718)], value: N(-32768)", "", 0, 50},
      {"range: [N(-32868), N(-32768)]", "", 0, 100},
      {"range: [N(-32668), N(-32768)], value: N(-32768)", "", 100, 100},
      {"range: [N(-32718), N(-32818)], value: N(-32768)", "", 50, 100},
      // What else moves the ring and the knob while it stays.
      {"range: [N(-32768), N(-32668)], value: N(-32768)", "a.set({ range: [N(-32818), N(-32718)] })", 0, 50},
      {"range: [N(-32818), N(-32718)], value: N(-32768)", "a.set({ range: [N(-32718), N(-32818)] })", 50, 100},
      {"range: [N(-32718), N(-32818)], value: N(-32768)", "a.set({ range: [N(-32818), N(-32718)] })", 0, 50},
      {"range: [N(-32818), N(-32718)], value: N(-32768)", "a.set({ angles: [100, 300] })", 100, 200},
      {"range: [N(-32818), N(-32718)], value: N(-32768)", "a.set({ angles: [100, 300], rotation: 30 })", 100, 200},
      {"range: [N(-32768), N(-32768)]", "", 0, 0},
  };
  for (const auto &c : kSteps) {
    const std::string name = std::string("no value: { ") + c.made + " } " + c.then;
    ArcLook looks[2];
    for (const bool higher : {false, true}) {
      run_script((std::string("globalThis.N = n => n + ") + (higher ? "1" : "0") + "; globalThis.a = lv.arc(lv.screen(), " +
                  "{ w: 120, h: 120, angles: [0, 100], " + c.made + " })").c_str());
      lv_obj_t *arc = on_screen(0);
      lv_refr_now(nullptr);
      jsvm_repl_line(c.then);
      looks[higher] = look_at(arc);
      const lv_arc_t *a = reinterpret_cast<lv_arc_t *>(arc);
      const std::string at = name + (higher ? ", one higher" : "");
      check_text((at + ", is filled").c_str(),
                 (std::to_string(static_cast<int32_t>(a->indic_angle_start)) + " to " +
                  std::to_string(static_cast<int32_t>(a->indic_angle_end))).c_str(),
                 (std::to_string(c.from) + " to " + std::to_string(c.to)).c_str());
      lv_obj_invalidate(lv_screen_active());
      check((at + ", and all of that is drawn").c_str(), look_at(arc).panel == looks[higher].panel);
      jsvm_stop();
      host_settle();
    }
    check((name + ", looks the same").c_str(), looks[0].panel == looks[1].panel);
    check_eq((name + ", reads").c_str(), looks[0].value, looks[1].value - 1);
    check((name + ", in its own range").c_str(), looks[0].min == looks[1].min - 1 && looks[0].max == looks[1].max - 1);
  }
}

// An arc can be touched when it has a knob and `clickable` is not false, whichever was
// said first, in one call or in several.
void an_arcs_knob_and_clickable_are_separate() {
  const char *const steps[] = {
      "{ knob: true }", "{ knob: false }", "{ clickable: true }", "{ clickable: false }",
      "{ knob: true, clickable: true }", "{ clickable: false, knob: true }",
      "{ knob: false, clickable: true }", "{ clickable: false, knob: false }",
      "{ knob: null, clickable: undefined }", "{ value: 3 }",
  };
  int wrong = 0;
  for (const char *a : steps)
    for (const char *b : steps)
      for (const char *c : steps) {
        run_script((std::string("lv.arc(lv.screen(), ") + a + ").set(" + b + ").set(" + c + ")").c_str());
        bool knob = true, clickable = true;
        for (const char *step : {a, b, c}) {
          if (strstr(step, "knob: true")) knob = true;
          if (strstr(step, "knob: false")) knob = false;
          if (strstr(step, "clickable: true")) clickable = true;
          if (strstr(step, "clickable: false")) clickable = false;
        }
        lv_obj_t *arc = on_screen(0);
        if (lv_obj_has_flag(arc, LV_OBJ_FLAG_CLICKABLE) != (knob && clickable) ||
            (lv_obj_get_style_opa(arc, LV_PART_KNOB) == LV_OPA_COVER) != knob) {
          wrong++;
          printf("knob: wrong after %s, %s, %s\n", a, b, c);
        }
        jsvm_stop();
        host_settle();
      }
  check_eq("knob: an arc can be touched when it has a knob and is clickable", wrong, 0);
}

// ---- the colors of a widget's parts -----------------------------------------

constexpr lv_style_selector_t kFilled = LV_PART_INDICATOR,
                              kFilledOn = static_cast<lv_style_selector_t>(LV_PART_INDICATOR) |
                                          static_cast<lv_style_selector_t>(LV_STATE_CHECKED);

int pixels_of(uint32_t rgb) {
  const uint16_t want = lv_color_to_u16(lv_color_hex(rgb));
  return static_cast<int>(std::count(g_panel.begin(), g_panel.end(), want));
}

// Each part of each kind is drawn in the color it is given, and nothing else is.
void a_part_is_drawn_in_its_color() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  static const struct { const char *make, *key; } kParts[] = {
      {"lv.slider(s, { x: 40, y: 40, w: 200, h: 20, value: 50 })", "indicatorColor"},
      {"lv.slider(s, { x: 40, y: 40, w: 200, h: 20, value: 50 })", "knobColor"},
      {"lv.bar(s, { x: 40, y: 40, w: 200, h: 20, value: 50 })", "indicatorColor"},
      {"lv.arc(s, { x: 40, y: 20, w: 130, h: 130, value: 50 })", "indicatorColor"},
      {"lv.arc(s, { x: 40, y: 20, w: 130, h: 130, value: 50 })", "knobColor"},
      {"lv.arc(s, { x: 40, y: 20, w: 130, h: 130, value: 50 })", "trackColor"},
      {"lv.spinner(s, { x: 40, y: 20, w: 130, h: 130 })", "indicatorColor"},
      {"lv.spinner(s, { x: 40, y: 20, w: 130, h: 130 })", "trackColor"},
      {"lv.box(s, { x: 40, y: 20, w: 130, h: 130 })", "bg"},
      {"lv.switch(s, { x: 40, y: 40, w: 100, h: 50, value: true })", "indicatorColor"},
      {"lv.switch(s, { x: 40, y: 40, w: 100, h: 50, value: true })", "knobColor"},
  };
  for (const auto &c : kParts) {
    const std::string name = std::string("parts: ") + c.key + " of " + c.make;
    run_script((std::string("const s = lv.screen(); globalThis.w = ") + c.make).c_str());
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(nullptr);
    const Panel plain = g_panel;
    check_eq((name + ", the theme does not have this color").c_str(), pixels_of(0xff8800), 0);
    const auto set = [&](const char *color) {
      jsvm_repl_line((std::string("w.set({ ") + c.key + ": " + color + " })").c_str());
      lv_refr_now(nullptr);
    };
    for (const char *color : {"'#ff8800'", "'ff8800'", "0xff8800"}) {
      set(color);
      check((name + ", " + color).c_str(), pixels_of(0xff8800) > 200);
      const lv_part_t its = strcmp(c.key, "indicatorColor") == 0 ? LV_PART_INDICATOR
                            : strcmp(c.key, "knobColor") == 0    ? LV_PART_KNOB : LV_PART_MAIN;
      for (const lv_part_t part : {LV_PART_MAIN, LV_PART_INDICATOR, LV_PART_KNOB})
        check_eq((name + ", which part has it").c_str(),
                 rgb_of(lv_obj_get_style_bg_color(on_screen(0), part)) == 0xff8800 ||
                     rgb_of(lv_obj_get_style_arc_color(on_screen(0), part)) == 0xff8800, part == its);
      set("'theme'");
      check((name + ", and the theme's again").c_str(), g_panel == plain);
    }
    set("'#ff8800'");
    const Panel colored = g_panel;
    for (const char *none : {"null", "undefined", "false", "{}", "{ toString: () => 'theme' }"}) set(none);
    check((name + ", and what is no color leaves it").c_str(), g_panel == colored);
    jsvm_stop();
    host_settle();
  }
}

// LVGL colors a switch that is turned on little by little, from the color it had to the one
// it is to have when that is done. One that a script sets in the meantime is there at once.
void a_switch_that_is_turning_on_takes_a_color() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  run_script("globalThis.w = lv.switch(lv.screen(), { w: 100, h: 50 })");
  lv_obj_t *w = on_screen(0);
  lv_refr_now(nullptr);
  const uint32_t off = rgb_of(lv_obj_get_style_bg_color(w, LV_PART_MAIN));
  jsvm_repl_line("w.set({ value: true })");
  host_tick(400);
  const uint32_t blue = rgb_of(lv_obj_get_style_bg_color(w, LV_PART_INDICATOR));
  jsvm_repl_line("w.set({ value: false })");
  host_tick(400);
  check("parts: a switch that is on has another color than one that is off", blue != off);

  jsvm_repl_line("w.set({ indicatorColor: '#ff8800' }).set({ value: true })");
  check("parts: a switch that is turned on starts out in another color",
        rgb_of(lv_obj_get_style_bg_color(w, LV_PART_INDICATOR)) != 0xff8800);
  jsvm_repl_line("w.set({ indicatorColor: 'theme' })");
  check_eq("parts: and one given back to the theme does not go on to its last color",
           rgb_of(lv_obj_get_style_bg_color(w, LV_PART_INDICATOR)), blue);
  host_tick(400);
  check_eq("parts: nor is it there in the end", rgb_of(lv_obj_get_style_bg_color(w, LV_PART_INDICATOR)), blue);
  jsvm_stop();
  host_settle();
}

// A color that is taken back leaves the widget no style of its own, however often. And one
// that was never given one gets none from it.
void a_part_given_back_to_the_theme_has_no_style_left() {
  run_script("const s = lv.screen(), all = v => ({ indicatorColor: v, knobColor: v, trackColor: v, arcWidth: v, bg: v, gap: v,"
             "  opacity: v, textAlign: v === 'theme' ? v : 'right' }); lv.arc(s).set(all('theme')); lv.arc(s);"
             "const w = lv.arc(s); for (const c of ['red', 'theme', 1, 2, 'theme', 'theme']) w.set(all(c));");
  check_eq("parts: the theme's word alone makes no style", on_screen(0)->style_cnt, on_screen(1)->style_cnt);
  lv_style_value_t v;
  for (const lv_style_selector_t part : {LV_PART_MAIN, LV_PART_INDICATOR, LV_PART_KNOB})
    for (const lv_style_prop_t prop : {LV_STYLE_ARC_COLOR, LV_STYLE_ARC_WIDTH, LV_STYLE_BG_COLOR, LV_STYLE_BG_OPA,
                                       LV_STYLE_PAD_ROW, LV_STYLE_PAD_COLUMN, LV_STYLE_OPA, LV_STYLE_TEXT_ALIGN})
      check("parts: and after others it leaves none", lv_obj_get_local_style_prop(on_screen(2), prop, &v, part) != LV_STYLE_RES_FOUND);
  jsvm_stop();
  host_settle();
}

// "none" is the opacity and nothing else, so that whatever shows a background again shows the
// theme's. No prop does that to a background alone, so it is set here.
void a_background_of_none_has_no_color() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  for (const char *make : {"lv.obj(s, { w: 100, h: 60 })", "lv.button(s, { w: 100, h: 60 })", "lv.textarea(s, { w: 100, h: 60 })"}) {
    Panel plain;
    for (const char *then : {"", ".set({ bg: 'none' })", ".set({ bg: '#ff8800' }).set({ bg: 'none' })", ".set({ bg: 'none' }).set({ bg: 'none' })"}) {
      const std::string name = std::string("bg none: ") + make + then;
      run_script((std::string("const s = lv.screen(); ") + make + then).c_str());
      lv_obj_t *w = on_screen(0);
      lv_style_value_t v;
      if (*then) {
        check((name + ", no color of its own").c_str(),
              lv_obj_get_local_style_prop(w, LV_STYLE_BG_COLOR, &v, LV_PART_MAIN) != LV_STYLE_RES_FOUND);
        check((name + ", is transparent").c_str(),
              lv_obj_get_local_style_prop(w, LV_STYLE_BG_OPA, &v, LV_PART_MAIN) == LV_STYLE_RES_FOUND && v.num == LV_OPA_TRANSP);
        lv_refr_now(nullptr);
        check((name + ", looks different").c_str(), g_panel != plain);
      }
      lv_obj_set_style_bg_opa(w, LV_OPA_COVER, LV_PART_MAIN);
      lv_refr_now(nullptr);
      if (!*then) plain = g_panel;
      check((name + ", and with an opacity it looks as the theme has it").c_str(), g_panel == plain);
      jsvm_stop();
      host_settle();
    }
  }
}

// How wide the line of an arc or a spinner is for what a script gives. tools/test-lv-mock.mjs
// tries the same rows on the mock.
void an_arcs_width_is_held_to_what_can_be_drawn() {
  static const struct { const char *given; int32_t held; } kRings[] = {
      {"0", 0}, {"1", 1}, {"20", 20}, {"99", 99}, {"100", 100}, {"101", 100}, {"-1", 0}, {"-2147483648", 0},
      {"2147483647", 100}, {"3e9", 100}, {"-3e9", 0}, {"2 ** 32", 100}, {"Infinity", 100}, {"NaN", 0},
      {"7.9", 7}, {"'8'", 8}, {"false", 0}, {"'thick'", 0}, {"({ valueOf: () => 9 })", 9},
  };
  for (const auto &c : kRings)
    for (const char *how : {"lv.arc(lv.screen(), { arcWidth: P })", "lv.arc(lv.screen(), { arcWidth: 8 }).set({ arcWidth: P })",
                            "lv.spinner(lv.screen(), { arcWidth: P })"}) {
      std::string script = how;
      script.replace(script.find("P }"), 1, c.given);
      check(("props: evaluates: " + script).c_str(), run_script(script.c_str()));
      check_eq(("props: " + script + ", the ring").c_str(), lv_obj_get_style_arc_width(on_screen(0), LV_PART_MAIN), c.held);
      check_eq(("props: " + script + ", the filled part").c_str(), lv_obj_get_style_arc_width(on_screen(0), LV_PART_INDICATOR), c.held);
      jsvm_stop();
      host_settle();
    }
}

// ---- a look for any widget ----------------------------------------------------

// What a script gives, and what LVGL has then: pixels, and an opacity of its own, from 0 to
// 255, or -1 for one that is ignored. tools/test-lv-mock.mjs tries the same rows on the mock.
struct Held { const char *given; int32_t held; };
const Held kGaps[] = {
    {"0", 0}, {"1", 1}, {"20", 20}, {"999", 999}, {"1000", 1000}, {"1001", 1000}, {"-1", 0}, {"-2147483648", 0},
    {"3e9", 1000}, {"2 ** 32", 1000}, {"Infinity", 1000}, {"NaN", 0}, {"7.9", 7}, {"'8'", 8}, {"false", 0},
};
const Held kBorders[] = {
    {"0", 0}, {"1", 1}, {"20", 20}, {"999", 999}, {"1000", 1000}, {"1001", 1000}, {"-1", 0}, {"-50", 0},
    {"2 ** 28", 1000}, {"2 ** 30", 1000}, {"2147483647", 1000}, {"-2147483648", 0}, {"3e9", 1000}, {"2 ** 32", 1000},
    {"-3e9", 0}, {"Infinity", 1000}, {"NaN", 0}, {"7.9", 7}, {"'8'", 8}, {"false", 0},
};
const Held kPads[] = {
    {"0", 0}, {"1", 1}, {"20", 20}, {"999", 999}, {"1000", 1000}, {"1001", 1000}, {"-1", -1}, {"-20", -20},
    {"-1000", -1000}, {"-1001", -1000}, {"2 ** 30", 1000}, {"2147483647", 1000}, {"-2147483648", -1000}, {"3e9", 1000},
    {"2 ** 32", 1000}, {"-3e9", -1000}, {"-Infinity", -1000}, {"NaN", 0}, {"7.9", 7}, {"'8'", 8}, {"false", 0},
};
// The other end is held where LVGL draws, and not at the prop.
const Held kRadii[] = {
    {"0", 0}, {"1", 1}, {"921", 921}, {"922", 922}, {"32767", 32767}, {"2147483647", 2147483647}, {"3e9", 2147483647},
    {"2 ** 32", 2147483647}, {"-1", 0}, {"-2147483648", 0}, {"-3e9", 0}, {"NaN", 0}, {"7.9", 7}, {"'8'", 8}, {"false", 0},
};
const Held kOpacities[] = {
    {"0", 0}, {"1", 255}, {"0.5", 128}, {"0.2", 51}, {"-0.1", 0}, {"-Infinity", 0}, {"1.01", 255}, {"128", 255},
    {"Infinity", 255}, {"'0.5'", 128}, {"true", 255}, {"false", 0}, {"''", 0}, {"({ valueOf: () => 0.2 })", 51},
    {"NaN", -1}, {"'half'", -1}, {"({})", -1},
};

void gap_and_opacity_are_held_to_what_can_be_drawn() {
  auto own = [](lv_obj_t *w, lv_style_prop_t prop) {
    lv_style_value_t v;
    return lv_obj_get_local_style_prop(w, prop, &v, LV_PART_MAIN) == LV_STYLE_RES_FOUND ? v.num : -1;
  };
  auto each = [&](const char *key, const char *given, auto &&look) {
    for (const char *before : {"", "0.4", "'theme'"}) {
      const std::string set = std::string("({ ") + key + ": " + (*before ? before : given) + " })";
      std::string script = "lv.box(lv.screen(), " + set + ")";
      if (*before) script += std::string(".set({ ") + key + ": " + given + " })";
      check(("look: evaluates: " + script).c_str(), run_script(script.c_str()));
      look("look: " + script, on_screen(0), strcmp(before, "0.4") == 0);
      jsvm_stop();
      host_settle();
    }
  };
  for (auto &c : kGaps)
    each("gap", c.given, [&](const std::string &name, lv_obj_t *w, bool) {
      check_eq((name + ", between lines").c_str(), own(w, LV_STYLE_PAD_ROW), c.held);
      check_eq((name + ", between columns").c_str(), own(w, LV_STYLE_PAD_COLUMN), c.held);
    });
  for (auto &c : kOpacities)
    each("opacity", c.given, [&](const std::string &name, lv_obj_t *w, bool had) {
      check_eq(name.c_str(), own(w, LV_STYLE_OPA), c.held < 0 && had ? 102 : c.held);
    });
}

// For every kind, since LVGL adds them up in the same way for each. A roller's height is made of
// its border too, in 32 bits, where a size in percent or less than nothing could come out.
void edges_and_corners_are_held_to_what_can_be_drawn() {
  struct Side { const char *name; lv_style_prop_t prop; };
  const Side border[] = {{"width", LV_STYLE_BORDER_WIDTH}};
  const Side radius[] = {{"corners", LV_STYLE_RADIUS}};
  const Side pad[] = {{"top", LV_STYLE_PAD_TOP}, {"bottom", LV_STYLE_PAD_BOTTOM}, {"left", LV_STYLE_PAD_LEFT}, {"right", LV_STYLE_PAD_RIGHT}};
  const auto each = [](const char *key, const Held &c, const Side *sides, size_t count) {
    for (const char *make : {"lv.box(lv.screen(), P)", "lv.box(lv.screen(), { K: 4 }).set(P)", "lv.textarea(lv.screen(), P)", "lv.roller(lv.screen(), P)"}) {
      std::string script = make;
      script.replace(script.find("P)"), 1, std::string("{ ") + key + ": " + c.given + " }");
      if (const size_t at = script.find("K:"); at != std::string::npos) script.replace(at, 1, key);
      check(("edges: evaluates: " + script).c_str(), run_script(script.c_str()));
      for (size_t i = 0; i < count; i++)
        check_eq(("edges: " + script + ", " + sides[i].name).c_str(), lv_obj_get_style_prop(on_screen(0), LV_PART_MAIN, sides[i].prop).num, c.held);
      jsvm_stop();
      host_settle();
    }
  };
  for (auto &c : kBorders) each("border", c, border, std::size(border));
  for (auto &c : kPads) each("pad", c, pad, std::size(pad));
  for (auto &c : kRadii) each("radius", c, radius, std::size(radius));

  for (auto &c : kBorders) {
    for (const char *how : {"lv.roller(lv.screen(), { border: P, visibleRows: 2 })", "lv.roller(lv.screen(), { font: 40 }).set({ visibleRows: 2, border: P })"}) {
      std::string script = how;
      script.replace(script.find("P"), 1, c.given);
      run_script(script.c_str());
      lv_obj_t *r = on_screen(0);
      lv_obj_update_layout(r);
      const int32_t row = lv_font_get_line_height(lv_obj_get_style_text_font(r, LV_PART_MAIN)) +
                          lv_obj_get_style_text_line_space(r, LV_PART_MAIN);
      check_eq(("edges: " + script + ", its height").c_str(), lv_obj_get_height(r), 2 * row + 2 * c.held);
      jsvm_stop();
      host_settle();
    }
  }
}

// Children of a flex layout stand that far apart, along it and from one line to the next.
void a_gap_is_between_children() {
  static const struct { const char *props; int32_t dx, dy; } kGrids[] = {
      {"flex: 'row', gap: 7", 27, 0}, {"flex: 'column', gap: 7", 0, 17}, {"flex: 'row', gap: 0", 20, 0},
      {"flex: 'row'", 20, 0}, {"flex: 'row-wrap', w: 30, gap: 7", 0, 17}, {"gap: 7", 0, 0},
  };
  for (auto &g : kGrids) {
    run_script((std::string("const b = lv.box(lv.screen(), { ") + g.props + " }); for (let i = 0; i < 2; i++) lv.box(b, { w: 20, h: 10 });").c_str());
    lv_obj_t *box = on_screen(0), *a = lv_obj_get_child(box, 0), *b = lv_obj_get_child(box, 1);
    lv_obj_update_layout(box);
    check_eq((std::string("gap: ") + g.props + ", across").c_str(), b->coords.x1 - a->coords.x1, g.dx);
    check_eq((std::string("gap: ") + g.props + ", down").c_str(), b->coords.y1 - a->coords.y1, g.dy);
    jsvm_stop();
    host_settle();
  }
}

// An opacity goes for what is in the widget as well, and two of them are multiplied. None of
// them makes LVGL draw to a layer first, which takes more memory than there may be.
void an_opacity_goes_for_what_is_inside() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  auto red = [](const char *outer, const char *inner) {
    run_script((std::string("lv.screen().set({ bg: 0 }); const b = lv.box(lv.screen(), { w: 90, h: 90, bg: 0, opacity: ") + outer +
                " }); lv.box(b, { w: 80, h: 80, bg: '#ff0000', opacity: " + inner + " })").c_str());
    for (lv_obj_t *w : {on_screen(0), lv_obj_get_child(on_screen(0), 0)})
      check_eq("opacity: no layer is made for it", lv_obj_get_layer_type(w), LV_LAYER_TYPE_NONE);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(nullptr);
    const int level = g_panel[40 * kPanelW + 40] >> 11;  // of 31
    jsvm_stop();
    host_settle();
    return level;
  };
  check_eq("opacity: 1 is all of the color", red("1", "1"), 31);
  check_eq("opacity: 0 is none of it", red("1", "0"), 0);
  check_eq("opacity: nor is one that is around it", red("0", "1"), 0);
  const int half = red("1", "0.5"), around = red("0.5", "1"), both = red("0.5", "0.5");
  check("opacity: 0.5 is half of it", half >= 15 && half <= 16);
  check_eq("opacity: wherever it is given", around, half);
  check("opacity: and two of those are a quarter", both >= 7 && both <= 8);
}

// Where the ink of a label starts and ends, in the columns of the panel.
std::pair<int, int> ink(const char *script) {
  run_script(script);
  lv_obj_invalidate(lv_screen_active());
  lv_refr_now(nullptr);
  int from = kPanelW, to = -1;
  for (int y = 0; y < kPanelH; y++)
    for (int x = 0; x < kPanelW; x++)
      if (g_panel[y * kPanelW + x] != 0) from = std::min(from, x), to = std::max(to, x);
  jsvm_stop();
  host_settle();
  return {from, to};
}

void text_is_aligned_inside_a_label() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  auto at = [](const std::string &label, const char *box = "") {
    return ink(("lv.screen().set({ bg: 0 }); const b = lv.box(lv.screen(), { w: 300, h: 90, color: '#ffffff', " + std::string(box) +
                " }); lv.label(b, { text: 'HH', " + label + " })").c_str());
  };
  const auto left = at("w: 200"), center = at("w: 200, textAlign: 'center'"), right = at("w: 200, textAlign: 'right'");
  const int wide = left.second - left.first;
  check("textAlign: starts on the left", left.first < 3 && wide > 10);
  check("textAlign: 'center' is in the middle", abs(center.first + center.second - 199) <= 2);
  check("textAlign: 'right' ends on the right", right.second > 196 && right.second < 200);
  check("textAlign: 'left' is where it starts", at("w: 200, textAlign: 'left'") == left);
  check("textAlign: a name that is none is ignored", at("w: 200, textAlign: 'middle'") == left);
  check("textAlign: what is in a widget has it from there", at("w: 200", "textAlign: 'right'") == right);
  check("textAlign: unless it has one of its own", at("w: 200, textAlign: 'left'", "textAlign: 'right'") == left);
  check("textAlign: a label with no w has no room to move in", at("textAlign: 'right'") == left);
}

// What a label does with a text that does not fit its `w`. An `h` of one line is what "dots"
// needs, since it wraps the text and cuts it at the height.
void a_label_does_what_its_long_mode_says() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  const char *const kText = "text: 'one two three four five six', w: 60";
  auto tall = [&](const std::string &props) {
    run_script((std::string("lv.label(lv.screen(), { ") + kText + props + " })").c_str());
    lv_obj_t *w = on_screen(0);
    lv_obj_update_layout(w);
    const int32_t h = lv_obj_get_height(w);
    const std::string shown = lv_label_get_text(w);
    jsvm_stop();
    host_settle();
    return std::to_string(h) + (shown.find("...") == std::string::npos ? "" : " dots");
  };
  check("longMode: wraps until told otherwise", tall("") == tall(", longMode: 'wrap'") && atoi(tall("").c_str()) >= 48);
  check_text("longMode: 'clip' is one line", tall(", longMode: 'clip'").c_str(), "16");
  check_text("longMode: 'scroll' is one line", tall(", longMode: 'scroll'").c_str(), "16");
  check_text("longMode: 'circular' is one line", tall(", longMode: 'circular'").c_str(), "16");
  check_text("longMode: 'dots' with an h ends in dots", tall(", h: 16, longMode: 'dots'").c_str(), "16 dots");
  check_text("longMode: 'dots' without one wraps", tall(", longMode: 'dots'").c_str(), tall("").c_str());
  check_text("longMode: a name that is none is ignored", tall(", longMode: 'none'").c_str(), tall("").c_str());

  static const struct { const char *name; lv_label_long_mode_t mode; } kModes[] = {
      {"wrap", LV_LABEL_LONG_MODE_WRAP}, {"dots", LV_LABEL_LONG_MODE_DOTS}, {"scroll", LV_LABEL_LONG_MODE_SCROLL},
      {"circular", LV_LABEL_LONG_MODE_SCROLL_CIRCULAR}, {"clip", LV_LABEL_LONG_MODE_CLIP},
  };
  for (auto &m : kModes) {
    run_script((std::string("lv.label(lv.screen(), { ") + kText + ", longMode: '" + m.name + "' })").c_str());
    check_eq((std::string("longMode: '") + m.name + "' is LVGL's mode of that name").c_str(), lv_label_get_long_mode(on_screen(0)), m.mode);
    jsvm_stop();
    host_settle();
  }

  // A new text is cut in its turn, and one that fits is shown whole.
  run_script((std::string("globalThis.w = lv.label(lv.screen(), { ") + kText + ", h: 16, longMode: 'dots' })").c_str());
  lv_obj_t *w = on_screen(0);
  lv_refr_now(nullptr);
  jsvm_repl_line("w.set({ text: 'six' })");
  lv_refr_now(nullptr);
  check_text("longMode: a text that fits has no dots", lv_label_get_text(w), "six");
  jsvm_repl_line("w.set({ text: 'seven eight nine ten' })");
  lv_refr_now(nullptr);
  check("longMode: the next that does not has them", strstr(lv_label_get_text(w), "...") != nullptr);
  jsvm_repl_line("w.set({ longMode: 'wrap' })");
  lv_refr_now(nullptr);
  check_text("longMode: and all of it is back once it wraps", lv_label_get_text(w), "seven eight nine ten");
  jsvm_stop();
  host_settle();

  // Those two move, for as long as the text is too wide.
  for (const char *mode : {"scroll", "circular"})
    for (const bool wide : {true, false}) {
      run_script((std::string("lv.label(lv.screen(), { text: 'one two three four', w: ") + (wide ? "60" : "250") + ", longMode: '" +
                  mode + "' })").c_str());
      lv_refr_now(nullptr);
      const Panel first = g_panel;
      bool moved = false;
      for (int i = 0; i < 20; i++) {
        host_tick(100);
        lv_refr_now(nullptr);
        moved = moved || g_panel != first;
      }
      check((std::string("longMode: '") + mode + (wide ? "' moves a text that is too wide" : "' leaves one that fits")).c_str(), moved == wide);
      jsvm_stop();
      host_settle();
    }
}

// lv.box(): there for its children, and nothing of its own to see.
void a_box_is_plain() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  const auto draw = [](const char *js) {
    run_script(js);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(nullptr);
    const Panel seen = g_panel;
    jsvm_stop();
    host_settle();
    return seen;
  };
  const Panel bare = draw("lv.label(lv.screen(), { text: 'x' })");
  check("box: a label in one is drawn as without", draw("lv.label(lv.box(lv.screen()), { text: 'x' })") == bare);
  check("box: and nothing around it, however large",
        draw("lv.label(lv.box(lv.screen(), { w: 200, h: 100 }), { text: 'x' })") == bare);
  check("box: unlike an obj", draw("lv.label(lv.obj(lv.screen()), { text: 'x' })") != bare);
  const auto orange = [](const Panel &p) { return std::count(p.begin(), p.end(), lv_color_to_u16(lv_color_hex(0xff8800))); };
  check_eq("box: a border has the color it is given",
           orange(draw("lv.box(lv.screen(), { w: 50, h: 50, border: 2, borderColor: '#ff8800' })")), 50 * 50 - 46 * 46);
  check_eq("box: and a background, all over it",
           orange(draw("lv.box(lv.screen(), { w: 50, h: 50, bg: '#ff8800' })")), 50 * 50);
  check("box: bg \"theme\" is none, as it was made",
        draw("lv.label(lv.box(lv.screen(), { w: 200, h: 100, bg: 1 }).set({ bg: 'theme' }), { text: 'x' })") == bare);
  check("box: bg \"none\" is none too",
        draw("lv.label(lv.box(lv.screen(), { w: 200, h: 100, bg: 1 }).set({ bg: 'none' }), { text: 'x' })") == bare);

  run_script("lv.label(lv.box(lv.screen(), { pad: 5 }), { text: 'Hello' }); lv.label(lv.screen(), { text: 'Hello' })");
  lv_obj_update_layout(on_screen(0));
  check_eq("box: as wide as what is in it", lv_obj_get_width(on_screen(0)), lv_obj_get_width(on_screen(1)) + 10);
  check_eq("box: and as high", lv_obj_get_height(on_screen(0)), lv_obj_get_height(on_screen(1)) + 10);
  jsvm_stop();
  host_settle();
}

// The numbers that docs/binding-api.md gives for a card, and for the gap of some kinds.
void a_card_is_as_the_docs_say() {
  static const struct { const char *tag; int32_t pad, border, gap; } kLooks[] = {
      {"obj", 13, 2, 8}, {"box", 0, 0, 0}, {"list", 13, 2, 0}, {"button", 13, 0, 4},
  };
  for (auto &l : kLooks) {
    run_script((std::string("lv.") + l.tag + "(lv.screen())").c_str());
    lv_obj_t *w = on_screen(0);
    check_eq((std::string("card: the padding of ") + l.tag).c_str(), lv_obj_get_style_pad_left(w, LV_PART_MAIN), l.pad);
    check_eq((std::string("card: the border of ") + l.tag).c_str(), lv_obj_get_style_border_width(w, LV_PART_MAIN), l.border);
    check_eq((std::string("card: the gap between rows of ") + l.tag).c_str(), lv_obj_get_style_pad_row(w, LV_PART_MAIN), l.gap);
    check_eq((std::string("card: and between columns of ") + l.tag).c_str(), lv_obj_get_style_pad_column(w, LV_PART_MAIN), l.gap);
    jsvm_stop();
    host_settle();
  }
}

// The five props that an obj takes to look like a box, which a box does without.
void an_obj_can_be_made_as_plain() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  Panel seen[2];
  int i = 0;
  for (const char *make : {"lv.box(s, { w: 100, h: 60 })", "lv.obj(s, { w: 100, h: 60, bg: 'none', border: 0, pad: 0, radius: 0, scroll: false })"}) {
    run_script((std::string("const s = lv.screen(); s.set({ bg: '#123456' }); lv.label(") + make + ", { text: 'x' })").c_str());
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(nullptr);
    seen[i++] = g_panel;
    jsvm_stop();
    host_settle();
  }
  check("box: an obj with bg \"none\" and no border shows what is behind it as well", seen[0] == seen[1]);
}

// There is nothing behind the screen but the display's own color.
void a_screen_with_no_background_is_white() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  run_script("");
  lv_obj_invalidate(lv_screen_active());
  lv_refr_now(nullptr);
  const uint16_t dark = g_panel[0];
  jsvm_stop();
  host_settle();
  check("screen: the theme's is not white", dark != 0xffff);
  for (const char *props : {"{ bg: 'none' }", "{ opacity: 0 }"}) {
    run_script((std::string("lv.screen().set(") + props + ")").c_str());
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(nullptr);
    check_eq((std::string("screen: with ") + props + " it is white").c_str(), g_panel[0], 0xffff);
    jsvm_stop();
    host_settle();
    run_script("");
    lv_refr_now(nullptr);
    check_eq((std::string("screen: and the next script has the theme's, after ") + props).c_str(), g_panel[0], dark);
    jsvm_stop();
    host_settle();
  }
}

// A disabled widget is drawn halfway to one gray, 0x616161, on each kind that can be. The
// green box in it does not show in a roller and a textarea, so that one check is empty there.
void a_disabled_widget_is_grayer() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  static const char *const kGray[] = {
      "lv.button(s, P)", "lv.list(s, { w: 200, h: 100 }).add('row').set(P)", "lv.slider(s, P)", "lv.switch(s, P)",
      "lv.arc(s, P)", "lv.checkbox(s, P)", "lv.roller(s, P)", "lv.dropdown(s, P)", "lv.textarea(s, P)",
  };
  for (const char *make : kGray) {
    std::string js = make;
    js.replace(js.find("P)"), 1, "{ x: 60, y: 20, w: 120, h: 100, radius: 0, border: 0, bg: '#ff0000' }");
    run_script(("const s = lv.screen(); s.set({ bg: 0 }); globalThis.w = " + js + "; lv.box(w, { w: 12, h: 12, bg: '#00ff00' })").c_str());
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(nullptr);
    const int red = pixels_of(0xff0000), green = pixels_of(0x00ff00);
    check((std::string("disabled: there is something to see of ") + make).c_str(), red > 200);
    jsvm_repl_line("w.set({ disabled: true })");
    host_tick(400);
    lv_refr_now(nullptr);
    check_eq((std::string("disabled: all of it is grayer, ") + make).c_str(), pixels_of(0xb03030), red);
    check_eq((std::string("disabled: and none as it was, ") + make).c_str(), pixels_of(0xff0000), 0);
    check_eq((std::string("disabled: with what is in it, ") + make).c_str(), pixels_of(0x30b030), green);
    jsvm_stop();
    host_settle();
  }
}

// A script goes on setting what a person cannot change.
void a_disabled_widget_is_the_scripts_to_set() {
  static const struct { const char *make, *value; } kSet[] = {
      {"lv.slider(s, { value: 3, disabled: true })", "40"}, {"lv.arc(s, { value: 3, disabled: true })", "40"},
      {"lv.switch(s, { disabled: true })", "true"}, {"lv.checkbox(s, { disabled: true })", "true"},
      {"lv.roller(s, { options: ['a', 'b'], disabled: true })", "1"},
      {"lv.dropdown(s, { options: ['a', 'b'], disabled: true })", "1"},
      {"lv.textarea(s, { value: 'a', disabled: true })", "'b'"},
  };
  for (auto &c : kSet)
    expect_output((std::string("disabled: ") + c.make + " takes a value").c_str(),
                  (std::string("const s = lv.screen(); console.log('took=' + (") + c.make + ".value(" + c.value + ").value() === " +
                   c.value + "))").c_str(), "took=true");
  // On the kinds that are not a person's to operate it does nothing.
  for (auto &m : std::initializer_list<const char *>{"obj", "box", "label", "list", "chart", "tabview", "keyboard", "bar", "spinner", "led"}) {
    run_script((std::string("lv.") + m + "(lv.screen(), { disabled: true })").c_str());
    check((std::string("disabled: does nothing on ") + m).c_str(), !lv_obj_has_state(on_screen(0), LV_STATE_DISABLED));
    jsvm_stop();
    host_settle();
  }
}

// ---- props that go both ways ------------------------------------------------

// Every kind a script can hold, and what LVGL makes it with. This is the table in
// docs/binding-api.md, MADE_WITHOUT in app/lib/ui.js and in tools/lv-mock.mjs.
// `flex` is MADE_FLEX in both. tools/test-check-js-api.mjs reads these rows as text, to
// compare them with the mock's and to see that no maker is missing.
struct Made { const char *tag, *make; bool clickable, scroll; const char *flex = "none"; };
const Made kMade[] = {
    {"obj", "lv.obj(s, P)", true, true},           {"button", "lv.button(s, P)", true, false},
    {"label", "lv.label(s, P)", false, true},      {"slider", "lv.slider(s, P)", true, false},
    {"switch", "lv.switch(s, P)", true, false},    {"arc", "lv.arc(s, P)", true, false},
    {"list", "lv.list(s, P)", true, true, "column"},         {"chart", "lv.chart(s, P)", true, true},
    {"tabview", "lv.tabview(s, P)", true, true, "column"},   {"textarea", "lv.textarea(s, P)", true, true},
    {"keyboard", "lv.keyboard(s, P)", true, true}, {"bar", "lv.bar(s, P)", true, false},
    {"checkbox", "lv.checkbox(s, P)", true, false}, {"roller", "lv.roller(s, P)", true, false},
    {"dropdown", "lv.dropdown(s, P)", true, true}, {"spinner", "lv.spinner(s, P)", false, false},
    {"led", "lv.led(s, P)", true, true},           {"box", "lv.box(s, P)", false, false},
    {"row", "lv.list(s, { w: 200, h: 100 }).add('row').set(P)", true, false, "row"},
    {"tab", "lv.tabview(s, { w: 200, h: 120 }).addTab('tab').set(P)", true, true},
};

// The one that m made at w: itself, or the row or tab in it.
lv_obj_t *made_at(const Made &m, lv_obj_t *w) {
  if (strcmp(m.tag, "row") == 0) return lv_obj_get_child(w, 0);
  if (strcmp(m.tag, "tab") == 0) return lv_obj_get_child(lv_tabview_get_content(w), 0);
  return w;
}

lv_obj_t *made(const Made &m) { return made_at(m, on_screen(0)); }

void make_one(const Made &m, const std::string &props) {
  std::string js = m.make;
  js.replace(js.find("P)"), 1, props);
  run_script(("const s = lv.screen(); globalThis.w = " + js + ";" +
              "try { for (const text of ['a', 'b']) lv.label(w, { text }); } catch {}").c_str());
}

// The `flex` that a widget lays its children out by.
const char *flex_of(lv_obj_t *w) {
  if (lv_obj_get_style_layout(w, LV_PART_MAIN) != LV_LAYOUT_FLEX) return "none";
  switch (lv_obj_get_style_flex_flow(w, LV_PART_MAIN)) {
    case LV_FLEX_FLOW_ROW: return "row";
    case LV_FLEX_FLOW_COLUMN: return "column";
    case LV_FLEX_FLOW_ROW_WRAP: return "row-wrap";
    case LV_FLEX_FLOW_COLUMN_WRAP: return "column-wrap";
    default: return "another";
  }
}

// How it places them once it does: along the flow, across it, and the tracks.
std::string placed_by(lv_obj_t *w) {
  return std::to_string(lv_obj_get_style_flex_main_place(w, LV_PART_MAIN)) + " " +
         std::to_string(lv_obj_get_style_flex_cross_place(w, LV_PART_MAIN)) + " " +
         std::to_string(lv_obj_get_style_flex_track_place(w, LV_PART_MAIN));
}

void every_maker_starts_as_the_table_says() {
  for (auto &m : kMade) {
    make_one(m, "{}");
    lv_obj_t *w = made(m);
    check_eq((std::string("made: ") + m.tag + ", clickable").c_str(), lv_obj_has_flag(w, LV_OBJ_FLAG_CLICKABLE), m.clickable);
    check_eq((std::string("made: ") + m.tag + ", scroll").c_str(), lv_obj_has_flag(w, LV_OBJ_FLAG_SCROLLABLE), m.scroll);
    check((std::string("made: ") + m.tag + ", shown").c_str(), !lv_obj_has_flag(w, LV_OBJ_FLAG_HIDDEN));
    check_text((std::string("made: ") + m.tag + ", flex").c_str(), flex_of(w), m.flex);
    static_assert(LV_FLEX_ALIGN_START == 0, "what \"start\" is below");
    check_text((std::string("made: ") + m.tag + ", flexAlign").c_str(), placed_by(w).c_str(), "0 0 0");
    jsvm_stop();
    host_settle();
  }
}

// How large each is with no `w` and no `h`, on the board's screen. `of_w` and `of_h` say
// which part of its parent that is, "rest" for what a tab bar leaves, null for a size that
// no parent changes. kSized[] is the same with props given. Both are the table under
// "Default sizes" in docs/binding-api.md, which tools/test-check-js-api.mjs compares with
// these rows as text.
struct Size { const char *tag; int32_t w, h; const char *of_w = nullptr, *of_h = nullptr; };
const Size kSizes[] = {
    {"obj", 130, 130},
    {"button", 26, 16},
    {"label", 29, 16},
    {"slider", 260, 13},
    {"switch", 52, 30},
    {"arc", 130, 130},
    {"list", 195, 260},
    {"chart", 320, 260, "100%"},
    {"tabview", 320, 172, "100%", "100%"},
    {"textarea", 260, 130},
    {"keyboard", 320, 86, "100%", "50%"},
    {"bar", 260, 13},
    {"checkbox", 105, 20},
    {"roller", 94, 130},
    {"dropdown", 130, 36},
    {"spinner", 130, 130},
    {"led", 26, 26},
    {"box", 0, 0},
    {"row", 165, 33, "100%"},
    {"tab", 320, 107, "100%", "rest"},
};

struct Sized { const char *tag, *props; int32_t w, h; };
const Sized kSized[] = {
    {"button", "text: 'OK'", 48, 32},
    {"button", "text: 'Start'", 61, 32},
    {"label", "text: 'Hello'", 37, 16},
    {"label", "text: 'a\\nb'", 10, 32},
    {"label", "text: 'Hello', font: 28", 74, 30},
    {"box", "pad: 8", 16, 16},
    {"textarea", "oneLine: true", 260, 36},
    {"textarea", "oneLine: true, font: 28", 260, 50},
    {"checkbox", "text: 'Wi-Fi'", 66, 20},
    {"checkbox", "text: 'Sound'", 76, 20},
    {"roller", "options: ['Monday', 'Tuesday']", 90, 130},
    {"roller", "options: ['Monday', 'Tuesday'], visibleRows: 3", 90, 100},
    {"dropdown", "options: ['a long option that goes on and on']", 130, 36},
    {"dropdown", "font: 28", 130, 50},
    {"row", "text: 'a\\nb'", 165, 49},
};

// The widget of that kind in `parent`, which is `s` to the script, once it is laid out.
// A row and a tab are in a list and a tabview that have no size of their own either.
lv_obj_t *laid_out(const Made &m, const std::string &props, bool in_obj = false, const char *then = "") {
  const std::string tag = m.tag;
  const std::string make = tag == "row" ? "lv.list(s).add('row')" : tag == "tab" ? "lv.tabview(s).addTab('tab')"
                                                                                : "lv." + tag + "(s)";
  check(("sizes: " + tag + " is made").c_str(),
        run_script((std::string("const s = ") + (in_obj ? "lv.obj(lv.screen())" : "lv.screen()") + ", w = " + make +
                    ".set({ " + props + " });" + then).c_str()));
  lv_obj_t *w = made_at(m, in_obj ? lv_obj_get_child(on_screen(0), 0) : on_screen(0));
  lv_obj_update_layout(w);
  return w;
}

// What `of` says of what the parent has inside. The bar is the tabview's first child.
int32_t part_of(const char *of, int32_t inside, lv_obj_t *w) {
  if (strcmp(of, "rest") != 0) return inside * atoi(of) / 100;
  lv_obj_t *tabview = lv_obj_get_parent(lv_obj_get_parent(w));
  return lv_obj_get_height(tabview) - lv_obj_get_height(lv_obj_get_child(tabview, 0));
}

void every_maker_has_the_size_the_table_says() {
  for (auto &m : kMade) {
    const std::string name = std::string("sizes: ") + m.tag;
    const Size *size = nullptr;
    for (auto &s : kSizes) if (strcmp(s.tag, m.tag) == 0) size = &s;
    check((name + " has a row in kSizes[]").c_str(), size != nullptr);
    if (!size) continue;
    for (bool in_obj : {false, true}) {
      lv_obj_t *w = laid_out(m, "", in_obj), *parent = lv_obj_get_parent(w);
      const std::string where = name + (in_obj ? " in an obj" : " on the screen");
      const int32_t width = lv_obj_get_width(w), height = lv_obj_get_height(w);
      if (!in_obj || !size->of_w) check_eq((where + ", width").c_str(), width, size->w);
      if (!in_obj || !size->of_h) check_eq((where + ", height").c_str(), height, size->h);
      if (size->of_w)
        check_eq((where + ", part of the width").c_str(), width, part_of(size->of_w, lv_obj_get_content_width(parent), w));
      if (size->of_h)
        check_eq((where + ", part of the height").c_str(), height, part_of(size->of_h, lv_obj_get_content_height(parent), w));
      jsvm_stop();
      host_settle();
    }
    for (auto &s : kSized) {
      if (strcmp(s.tag, m.tag) != 0) continue;
      lv_obj_t *w = laid_out(m, s.props);
      check_eq((name + " { " + s.props + " }, width").c_str(), lv_obj_get_width(w), s.w);
      check_eq((name + " { " + s.props + " }, height").c_str(), lv_obj_get_height(w), s.h);
      jsvm_stop();
      host_settle();
    }
  }
}

// The rest of what the docs say beside that table.
void what_a_size_follows() {
  auto size = [](const char *tag, const char *props, const char *then = "") {
    for (auto &m : kMade) {
      if (strcmp(m.tag, tag) != 0) continue;
      lv_obj_t *w = laid_out(m, props, false, then);
      const std::string got = std::to_string(lv_obj_get_width(w)) + " x " + std::to_string(lv_obj_get_height(w));
      jsvm_stop();
      host_settle();
      return got;
    }
    return std::string("no such kind");
  };
  auto same = [&](const char *name, const char *tag, const char *props, const char *then = "") {
    check_text((std::string("sizes: ") + name).c_str(), size(tag, props, then).c_str(), size(tag, "").c_str());
  };
  check_eq("sizes: an obj has 100 pixels inside", lv_obj_get_content_width(laid_out(kMade[0], "")), 100);
  jsvm_stop();
  host_settle();
  const char *const kLong = "lv.label(w, { text: 'x'.repeat(99) });";
  same("an obj does not follow what is in it", "obj", "", kLong);
  same("nor a list its rows", "list", "", "for (let i = 0; i < 20; i++) w.add('a row');");
  same("nor a textarea its text", "textarea", "value: 'one\\ntwo\\n'.repeat(9) + 'x'.repeat(99)");
  same("nor a row a caption on one line", "row", "text: 'x'.repeat(99)");
  check_text("sizes: a button follows the widgets in it",
             size("button", "", "lv.label(w, { text: 'Start' });").c_str(), size("button", "text: 'Start'").c_str());
  check_text("sizes: a roller's height does not follow how many options there are",
             size("roller", "options: ['a']").c_str(), size("roller", "options: Array(20).fill('a')").c_str());

  const auto label = [&](const char *props) {
    int w = 0, h = 0;
    sscanf(size("label", props).c_str(), "%d x %d", &w, &h);
    return std::make_pair(w, h);
  };
  const auto one = label("text: 'a word '.repeat(20)"), wrapped = label("text: 'a word '.repeat(20), w: 100");
  check("sizes: a label stays on one line, past the edge of the screen",
        one.first > lv_display_get_horizontal_resolution(nullptr) && one.second == 16);
  check("sizes: and wraps at the w it is given", wrapped.first == 100 && wrapped.second > 16);
}

// ---- digits of one width, and how wide a text is -----------------------------

// Every size a script can pick, and what a label with this text measures in it.
const char *const kDigits = R"JS(
  const s = lv.screen(), sizes = [14, 16, 20, 28, 40];
  const wide = (text, props) => {
    const l = lv.label(s, { text, ...props }), w = l.bounds().w;
    l.delete();
    return w;
  };
  const wrong = [], want = (is, what) => { if (!is) wrong.push(what); };
)JS";

void digits_can_have_one_width() {
  expect_output("digits: a time is as wide as any other, in every font", (std::string(kDigits) + R"JS(
    for (const font of sizes) {
      const props = { font, fixedDigits: true }, zero = wide("0", props);
      for (let d = 0; d < 10; d++) {
        want(wide(`${d}`, props) === zero, `${font}: ${d}`);
        // Next to each character of a time and of a readout, on either side.
        for (const [text, as] of [[`${d}${d}:${d}${d}`, "00:00"], [`-${d}.${d} V`, "-0.0 V"], [`T${d}7%`, "T07%"], [`${d}/${d},${d}+${d}`, "0/0,0+0"]])
          want(wide(text, props) === wide(as, props), `${font}: ${text}`);
      }
      want(zero === Math.max(...[..."0123456789"].map(d => wide(d, { font }))), `${font}: the widest digit's`);
      want(wide("11:11", { font }) < wide("00:00", { font }), `${font}: differs without`);
      for (const c of ":.-, %") want(wide(c, props) === wide(c, { font }), `${font}: ${c}`);
      want(wide("Wave AVATAR To", props) === wide("Wave AVATAR To", { font }), `${font}: letters`);
    }
    console.log("digits=" + (wrong.join("; ") || "one width"));
  )JS").c_str(), "digits=one width");

  // What is drawn: every digit of 40 pixels in the middle of its room.
  check("digits: labels are made", run_script("lv.label(lv.screen(), { font: 40 }); lv.label(lv.screen(), { font: 40, fixedDigits: true });"));
  const lv_font_t *plain = lv_obj_get_style_text_font(on_screen(0), LV_PART_MAIN), *fixed = lv_obj_get_style_text_font(on_screen(1), LV_PART_MAIN);
  for (uint32_t digit = '0'; digit <= '9'; digit++) {
    lv_font_glyph_dsc_t was, is;
    lv_font_get_glyph_dsc(plain, &was, digit, 0);
    lv_font_get_glyph_dsc(fixed, &is, digit, '.');  // which a 7 is kerned to
    const std::string name = std::string("digits: ") + static_cast<char>(digit);
    check_eq((name + " is moved by half of what it is given").c_str(), is.ofs_x - was.ofs_x, (is.adv_w - was.adv_w) / 2);
    // These fonts have no static bitmaps, so the raw one is asked for, which needs no buffer.
    is.req_raw_bitmap = was.req_raw_bitmap = 1;
    const void *picture = is.resolved_font->get_glyph_bitmap(&is, nullptr);
    check((name + " has the same picture").c_str(), is.gid.index == was.gid.index && is.box_w == was.box_w &&
          picture != nullptr && picture == was.resolved_font->get_glyph_bitmap(&was, nullptr));
  }
  check("digits: and lines as high", plain->line_height == fixed->line_height && plain->base_line == fixed->base_line);
  jsvm_stop();
  host_settle();
}

// The prop goes with the font a widget has, its own or not, and with what is in it.
void fixed_digits_go_with_the_font() {
  expect_output("digits: with a font given before, after or by what the widget is in", (std::string(kDigits) + R"JS(
    const wideIn = (props, make, then) => {
      const box = lv.box(s, props), l = make(box);
      then?.(box, l);
      const w = l.bounds().w;
      box.delete();
      return w;
    };
    const label = props => box => lv.label(box, { text: "11:11", ...props });
    const fix = { fixedDigits: true }, plain = { fixedDigits: false };
    const w = Object.fromEntries(sizes.map(font => [font, { plain: wide("11:11", { font }), fixed: wide("00:00", { font }) }]));
    const rows = [
      ["on its own, in the screen's font", wide("11:11", fix), w[14].fixed],
      ["then a font", wideIn({}, label(fix), (b, l) => l.set({ font: 28 })), w[28].fixed],
      ["a font, then the prop", wideIn({}, label({ font: 28 }), (b, l) => l.set(fix)), w[28].fixed],
      ["another font", wideIn({}, label({ font: 28, ...fix }), (b, l) => l.set({ font: 40 })), w[40].fixed],
      ["a font there is not", wideIn({}, label({ font: 28, ...fix }), (b, l) => l.set({ font: 99 })), w[28].fixed],
      ["off again", wideIn({}, label({ font: 28, ...fix }), (b, l) => l.set(plain)), w[28].plain],
      ["off, without a font", wideIn({ font: 20 }, label(fix), (b, l) => l.set(plain)), w[20].plain],
      ["and then the box's font", wideIn({ font: 20 }, label(fix), (b, l) => { l.set(plain); b.set({ font: 40 }); }), w[40].plain],
      ["over the box's font", wideIn({ font: 20 }, label(fix)), w[20].fixed],
      ["which changes", wideIn({ font: 20 }, label(fix), b => b.set({ font: 40 })), w[40].fixed],
      ["two boxes further out", wideIn({ font: 20 }, b => lv.label(lv.box(b, fix), { text: "11:11", ...fix }), b => b.set({ font: 28 })), w[28].fixed],
      ["and off in the one between", wideIn({ font: 20 }, b => { const mid = lv.box(b, fix); mid.label = lv.label(mid, { text: "11:11" }); mid.set(plain); return mid.label; }), w[20].plain],
      ["one with a font keeps it", wideIn({ font: 20 }, label({ font: 16, ...fix }), b => b.set({ font: 40 })), w[16].fixed],
      ["and one with a font and not the prop", wideIn({ font: 20 }, label({ font: 16 }), b => b.set({ font: 40, ...fix })), w[16].plain],
      ["given to the box", wideIn({ font: 20, ...fix }, label({})), w[20].fixed],
      ["which a false in it does not end", wideIn({ font: 20, ...fix }, label(plain)), w[20].fixed],
      ["and a false in the box does", wideIn({ font: 20, ...fix }, label({}), b => b.set(plain)), w[20].plain],
    ];
    for (const [name, is, as] of rows) want(is === as, `${name}: ${is}, not ${as}`);

    const caption = make => make("11:11") === make("00:00");
    want(caption(text => lv.button(s, { text, font: 28, ...fix }).bounds().w), "a button's caption");
    want(!caption(text => lv.button(s, { text, font: 28 }).bounds().w), "a button's caption without");
    want(caption(text => lv.checkbox(s, { text, ...fix }).bounds().w), "a checkbox's");
    console.log("digits=" + (wrong.join("; ") || "with the font"));
  )JS").c_str(), "digits=with the font");

  // A row's caption is as wide as the row, so this looks at the font it is drawn in.
  check("digits: a row is made", run_script("lv.list(lv.screen()).add('11').set({ fixedDigits: true });"));
  const lv_font_t *font = lv_obj_get_style_text_font(lv_obj_get_child(lv_obj_get_child(on_screen(0), 0), 0), LV_PART_MAIN);
  check_eq("digits: in a row's caption", lv_font_get_glyph_width(font, '1', '1'), lv_font_get_glyph_width(font, '0', 0));
  jsvm_stop();
  host_settle();

  // One font for all that have it, however deep: they are made for good.
  check("digits: a label is made in two boxes", run_script("const p = { fixedDigits: true }; lv.label(lv.box(lv.box(lv.screen(), p), p), p);"));
  lv_obj_t *outer = on_screen(0), *label = lv_obj_get_child(lv_obj_get_child(outer, 0), 0);
  check("digits: all three share a font", lv_obj_get_style_text_font(label, LV_PART_MAIN) == lv_obj_get_style_text_font(outer, LV_PART_MAIN));
  jsvm_stop();
  host_settle();
}

void a_text_can_be_measured() {
  expect_output("textWidth: is what a label measures", (std::string(kDigits) + R"JS(
    const texts = ["", "11:11", "AVATAR To 17.5 %", "one\ntwo and three\nx", "one\r\ntwo", "one\rtwo and three", "\n", " a ", "21\u00b0 " + lv.symbol.wifi, "\u00e9", "x".repeat(300), "7\t7"];
    for (const text of texts)
      for (const props of [{}, { font: 14 }, { font: 40 }, { fixedDigits: true }, { font: 28, fixedDigits: true }, { font: 99 }, { font: null, fixedDigits: null }]) {
        const is = lv.textWidth(text, props), as = wide(text, props);
        want(is === as, `${JSON.stringify(text)} ${JSON.stringify(props)}: ${is}, not ${as}`);
      }
    want(lv.textWidth("ab") === wide("ab", {}) && lv.textWidth("ab", undefined) === wide("ab", {}), "without props");
    want(lv.textWidth(1234) === wide("1234", {}), "a number");
    s.set({ font: 20 });
    want(lv.textWidth("ab") === wide("ab", { font: 20 }), "the screen's font");
    s.set({ font: 14 });
    const says = fn => { try { return `${fn()}`; } catch (e) { return `${e.name}: ${e.message}`; } };
    want(says(() => lv.textWidth()) === "TypeError: textWidth(text, props) needs a text", "no text");
    for (const props of [40, null, "28", true])
      want(says(() => lv.textWidth("a", props)) === "TypeError: textWidth(text, props) needs an object, as in { font: 28 }", `${props}`);
    want(says(() => lv.textWidth("a", { get font() { throw new Error("no"); } })) === "Error: no", "a getter");
    want(says(() => lv.textWidth("a", { font: Symbol("x") })).startsWith("TypeError"), "a symbol for a font");
    want(says(() => lv.textWidth(Symbol("x"))).startsWith("TypeError"), "a symbol for a text");
    console.log("text=" + (wrong.join("; ") || "as a label"));
  )JS").c_str(), "text=as a label");
}

// ---- a list row with columns ------------------------------------------------

const char *const kLog = R"JS(
  const s = lv.screen(), list = lv.list(s, { w: 300, h: 160 });
  const cells = (row, ...texts) => [["20%", "left"], ["45%", "left"], ["35%", "right"]].map(([w, textAlign], i) =>
    lv.label(row, { w, textAlign, text: texts[i], fixedDigits: true }));
  const at = ws => ws.map(w => w.bounds()).map(b => `${b.x}+${b.w}`).join(" ");
  const got = {};
)JS";

void a_row_can_have_columns() {
  expect_output("row: its columns are in line with those of the next", (std::string(kLog) + R"JS(
    const a = cells(list.add().set({ gap: 0 }), "#1", "focus", "5:00"), b = cells(list.add().set({ gap: 0 }), "#118", "long break", "25:00");
    const row = list.add("x"), inside = row.bounds();
    const [first, , last] = a.map(w => w.bounds());
    // Whole pixels of a part of the row, so the last can end a pixel or two short.
    const short = inside.x + inside.w - last.x - last.w;
    console.log("columns=" + [at(a) === at(b), first.x === inside.x, short >= 0 && short < 3, a[0].bounds().y < b[0].bounds().y]);
  )JS").c_str(), "columns=true,true,true,true");

  expect_output("row: without a text it has no label, and with one that is empty it has", R"JS(
    const list = lv.list(lv.screen()), bare = list.add(), empty = list.add(""), said = list.add("x");
    const next = row => lv.label(row, { text: "y" }).index();
    const tall = [bare, empty, said].map(row => row.bounds().h);
    console.log("labels=" + [next(bare), next(empty), next(said), tall]);
  )JS", "labels=0,1,1,0,16,16");

  // The last row's label was made by .set() and not by LVGL. All are cut where the row ends.
  check("row: rows are made", run_script(R"JS(
    const list = lv.list(lv.screen(), { w: 200 }), long = "x".repeat(99);
    list.add(long);
    list.add().set({ text: long });
    list.add("was").clean().set({ text: long });
  )JS"));
  lv_obj_t *list = on_screen(0);
  lv_obj_update_layout(list);
  for (int32_t i = 0; i < 3; i++) {
    lv_obj_t *caption = lv_obj_get_child(lv_obj_get_child(list, i), 0);
    const std::string name = "row: the caption of row " + std::to_string(i);
    check_eq((name + " runs round").c_str(), lv_label_get_long_mode(caption), LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    check_eq((name + " has the row's width").c_str(), lv_obj_get_width(caption), lv_obj_get_content_width(lv_obj_get_parent(caption)));
  }
  jsvm_stop();
  host_settle();
}

std::string read_file(const char *path) {
  std::string out;
  if (FILE *f = fopen(path, "rb")) {
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) out.append(buf, n);
    fclose(f);
  }
  return out;
}

// The nth example under a heading of the binding reference.
std::string doc_example(const char *heading, int nth = 0) {
  const std::string text = read_file(BINDING_API_PATH);
  size_t at = text.find(std::string("\n") + heading + "\n");
  for (int i = 0; i <= nth && at != std::string::npos; i++) at = text.find("```js\n", at + 1);
  if (at == std::string::npos) return "throw new Error('no such example')";
  return text.substr(at + 6, text.find("\n```", at) - at - 6);
}

void the_examples_in_the_docs_stand_still_and_line_up() {
  expect_output("docs: the clock never moves", (doc_example("### A number that changes") + R"JS(
    const places = new Set();
    for (let s = 0; s <= 25 * 60; s++) places.add(JSON.stringify(clock.set({ text: show(s) }).bounds()));
    const still = places.size;
    clock.set({ fixedDigits: false });
    places.clear();
    for (let s = 0; s <= 60; s++) places.add(clock.set({ text: show(s) }).bounds().x);
    console.log("places=" + still + (places.size > 5 ? ", and many without" : ", and " + places.size));
  )JS").c_str(), "places=1, and many without");
  expect_output("docs: the width of a column", (doc_example("#### How wide a text is") +
    "console.log('width=' + (numbers === lv.label(lv.screen(), { font: 20, fixedDigits: true, text: '11:47' }).bounds().w));").c_str(), "width=true");

  check("docs: the rows with columns run", run_script(doc_example("### A row with columns").c_str()));
  lv_obj_t *list = on_screen(0);
  lv_obj_update_layout(list);
  check_eq("docs: three rows", static_cast<int>(lv_obj_get_child_count(list)), 3);
  for (int32_t row = 0; row < 3; row++) {
    lv_obj_t *button = lv_obj_get_child(list, row);
    lv_area_t inside;
    lv_obj_get_content_coords(button, &inside);
    const std::string name = "docs: row " + std::to_string(row);
    check_eq((name + " has its height").c_str(), lv_obj_get_height(button), lv_obj_get_height(lv_obj_get_child(list, 0)));
    for (int32_t i = 0; i < 3; i++) {
      lv_obj_t *cell = lv_obj_get_child(button, i), *first = lv_obj_get_child(lv_obj_get_child(list, 0), i);
      const std::string column = name + " column " + std::to_string(i);
      check_eq((column + " starts where the first row's does").c_str(), cell->coords.x1, first->coords.x1);
      check_eq((column + " ends there too").c_str(), cell->coords.x2, first->coords.x2);
      check((column + " is inside the row").c_str(), cell->coords.x1 >= inside.x1 && cell->coords.x2 <= inside.x2);
    }
    check((name + " reaches the edge").c_str(), inside.x2 - lv_obj_get_child(button, 2)->coords.x2 < 3);
  }
  jsvm_stop();
  host_settle();
}

struct Look {
  Panel panel;
  lv_obj_flag_t flags;
  int32_t w, h;
  bool operator==(const Look &o) const { return panel == o.panel && flags == o.flags && w == o.w && h == o.h; }
};

Look see(const Made &m) {
  lv_refr_now(nullptr);
  lv_obj_t *w = made(m);
  if (lv_obj_has_flag(w, LV_OBJ_FLAG_HIDDEN)) return {g_panel, w->flags, 0, 0};  // LVGL does not lay it out
  return {g_panel, w->flags, lv_obj_get_width(w), lv_obj_get_height(w)};
}

// A prop, the kind that has it (null for all), and the values to go between. `made` is
// the one that a widget never given the prop has, or null where that is not one for all.
struct TwoWay { const char *key, *only, *values[3], *made; };
const TwoWay kTwoWay[] = {
    {"scroll", nullptr, {"true", "false"}, nullptr},
    {"clickable", nullptr, {"true", "false"}, nullptr},
    {"hidden", nullptr, {"false", "true"}, "false"},
    {"flex", "obj", {"'none'", "'row'", "'column-wrap'"}, "'none'"},
    {"flex", "button", {"'none'", "'row'"}, "'none'"},
    {"flex", "list", {"'column'", "'none'", "'row'"}, "'column'"},
    {"oneLine", "textarea", {"false", "true"}, "false"},
    {"password", "textarea", {"false", "true"}, "false"},
    {"infinite", "roller", {"false", "true"}, "false"},
    {"indicatorColor", "slider", {"'theme'", "'#ff8800'", "'#00ff00'"}, "'theme'"},
    {"indicatorColor", "bar", {"'theme'", "'#ff8800'", "'#00ff00'"}, "'theme'"},
    {"indicatorColor", "arc", {"'theme'", "'#ff8800'", "'#00ff00'"}, "'theme'"},
    {"indicatorColor", "switch", {"'theme'", "'#ff8800'", "'#00ff00'"}, "'theme'"},
    {"knobColor", "slider", {"'theme'", "'#ff8800'", "'#00ff00'"}, "'theme'"},
    {"knobColor", "arc", {"'theme'", "'#ff8800'", "'#00ff00'"}, "'theme'"},
    {"knobColor", "switch", {"'theme'", "'#ff8800'", "'#00ff00'"}, "'theme'"},
    {"arcWidth", "arc", {"'theme'", "3", "25"}, "'theme'"},
    {"indicatorColor", "spinner", {"'theme'", "'#ff8800'", "'#00ff00'"}, "'theme'"},
    {"arcWidth", "spinner", {"'theme'", "3", "25"}, "'theme'"},
    {"trackColor", "arc", {"'theme'", "'#ff8800'", "'#00ff00'"}, "'theme'"},
    {"trackColor", "spinner", {"'theme'", "'#ff8800'", "'#00ff00'"}, "'theme'"},
    {"bg", "obj", {"'theme'", "'#ff8800'", "'none'"}, "'theme'"},
    {"bg", "box", {"'theme'", "'#ff8800'", "'none'"}, "'theme'"},
    {"bg", "button", {"'theme'", "'#ff8800'", "'none'"}, "'theme'"},
    {"bg", "slider", {"'theme'", "'#ff8800'", "'none'"}, "'theme'"},
    {"bg", "switch", {"'theme'", "'#ff8800'", "'none'"}, "'theme'"},
    {"bg", "textarea", {"'theme'", "'#ff8800'", "'none'"}, "'theme'"},
    {"opacity", nullptr, {"'theme'", "0.5", "0"}, "'theme'"},
    {"gap", "box", {"'theme'", "20", "7"}, "'theme'"},
    {"gap", "list", {"'theme'", "20", "7"}, "'theme'"},
    {"textAlign", "label", {"'theme'", "'right'", "'center'"}, "'theme'"},
    {"textAlign", "textarea", {"'theme'", "'right'", "'center'"}, "'theme'"},
    {"longMode", "label", {"'wrap'", "'dots'", "'clip'"}, "'wrap'"},
    {"fixedDigits", "label", {"false", "true"}, "false"},
    {"fixedDigits", "textarea", {"false", "true"}, "false"},
    {"disabled", "button", {"false", "true"}, "false"},
    {"disabled", "row", {"false", "true"}, "false"},
    {"disabled", "slider", {"false", "true"}, "false"},
    {"disabled", "switch", {"false", "true"}, "false"},
    {"disabled", "arc", {"false", "true"}, "false"},
    {"disabled", "checkbox", {"false", "true"}, "false"},
    {"disabled", "roller", {"false", "true"}, "false"},
    {"disabled", "dropdown", {"false", "true"}, "false"},
    {"disabled", "textarea", {"false", "true"}, "false"},
};

// The rest of what a script can say, `h` and `flexAlign` included, which LVGL ties to
// props above. The one that is tried is not among them.
std::string others_than(const char *key) {
  std::string all = "{ w: 150, h: 90, align: 'center', pad: 6, radius: 3, border: 2, borderColor: '#00ff00', "
                    "color: '#ff0000', font: 20, flexAlign: ['end', 'center']";
  if (strcmp(key, "bg") != 0) all += ", bg: '#203040'";
  return all + " }";
}

// Any two values one after the other, from a maker given one or not, with the other
// props given at each point along the way, come to what the last one alone does.
void a_prop_can_be_set_and_set_back() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  for (auto &p : kTwoWay)
    for (auto &m : kMade) {
      if (p.only && strcmp(p.only, m.tag) != 0) continue;
      const std::string name = std::string("two ways: ") + p.key + " on " + m.tag;
      const std::string others = others_than(p.key);
      const std::string start = strcmp(m.tag, "textarea") == 0 ? "text: 'x', value: 'one two three 11', "
                                // Too long for its line, and with a line that has room to move in.
                                : strcmp(m.tag, "label") == 0 ? "text: '11 two three four five', w: 100, h: 20, "
                                : strcmp(m.tag, "box") == 0 ? "w: 100, h: 40, flex: 'row', "
                                : strcmp(m.tag, "roller") == 0 ? "options: ['a', 'b', 'c'], value: 1, "
                                // Taller than the screen without, which then shows a scroll bar of its own.
                                : strcmp(m.tag, "list") == 0 ? "h: 100, "
                                : strcmp(m.tag, "switch") == 0 ? "value: true, "  // which fills it
                                : strcmp(m.tag, "slider") == 0 || strcmp(m.tag, "bar") == 0 || strcmp(m.tag, "arc") == 0
                                    ? "value: 40, " : "";
      const size_t n = p.values[2] ? 3 : 2;
      auto given = [&](int v) {
        return "{ " + start + (v < 0 ? "" : std::string(p.key) + ": " + p.values[v]) + " }";
      };
      auto only = [&](int v) { return std::string("{ ") + p.key + ": " + p.values[v] + " }"; };
      auto then = [&](const std::string &props) { jsvm_repl_line(("w.set(" + props + ")").c_str()); };
      // The theme takes a moment over the look of a button that is disabled later.
      auto settle = [&] { if (strcmp(p.key, "disabled") == 0) host_tick(400); };

      Look want[3][2];
      for (size_t v = 0; v < n; v++)
        for (bool with : {false, true}) {
          make_one(m, given(v));
          if (with) then(others);
          settle();
          want[v][with] = see(m);
          jsvm_stop();
          host_settle();
        }
      check((name + ", the values differ").c_str(), !(want[0][0] == want[1][0]));
      const char *def = p.made ? p.made : strcmp(p.key, "scroll") == 0 ? (m.scroll ? "true" : "false")
                                                                      : (m.clickable ? "true" : "false");
      make_one(m, given(-1));
      settle();
      const Look plain = see(m);
      jsvm_stop();
      host_settle();
      for (size_t v = 0; v < n; v++)
        if (strcmp(p.values[v], def) == 0) check((name + ", what it is made with").c_str(), want[v][0] == plain);

      int wrong = 0;
      for (int first = -1; first < static_cast<int>(n); first++)
        for (size_t a = 0; a < n; a++)
          for (size_t b = 0; b < n; b++)
            for (int at = -1; at <= 2; at++) {  // -1 is never
              make_one(m, given(first));
              if (at == 0) then(others);
              lv_refr_now(nullptr);
              then(only(a));
              if (at == 1) then(others);
              lv_refr_now(nullptr);
              then(only(b));
              if (at == 2) then(others);
              settle();
              if (!(see(m) == want[b][at >= 0])) {
                if (!wrong++)
                  printf("%s: first %d, then %s, %s, others at %d\n", name.c_str(), first, p.values[a], p.values[b], at);
              }
              jsvm_stop();
              host_settle();
            }
      check_eq((name + ", the last one is what counts").c_str(), wrong, 0);
    }
}

// ---- x, y and align ----------------------------------------------------------

// What a script gives of a widget's place, null being nothing.
struct Place { const char *x, *y, *align; };

std::string place_props(const Place &p) {
  std::string out = "{ w: 60, h: 40";
  if (p.x) out += std::string(", x: ") + p.x;
  if (p.y) out += std::string(", y: ") + p.y;
  if (p.align) out += std::string(", align: ") + p.align;
  return out + " }";
}

// Whether the binding takes it for a value.
bool counts(const char *value) { return value && strcmp(value, "null") != 0 && strcmp(value, "'nowhere'") != 0; }

// A widget that is made with some of x, y and align and then given some of them stands where
// a new one does that is given the last of each.
void a_place_keeps_what_is_not_given() {
  std::vector<Place> starts, sets = {{"null", "null", "null"}};
  const char *const none = nullptr;
  for (const char *x : {none, "5"})
    for (const char *y : {none, "20"})
      for (const char *align : {none, "'bottom-right'"}) starts.push_back({x, y, align});
  for (const char *x : {none, "9", "0"})
    for (const char *y : {none, "-30", "0"})
      for (const char *align : {none, "'center'", "'nowhere'"}) sets.push_back({x, y, align});

  auto last = [](const char *before, const char *given) { return counts(given) ? given : before; };
  for (auto &m : kMade) {
    auto make = [&](const std::string &props) {
      std::string js = m.make;
      return js.replace(js.find("P)"), 1, props);
    };
    int wrong = 0;
    for (auto &a : starts)
      for (auto &b : sets) {
        const Place want = {last(a.x, b.x), last(a.y, b.y), last(a.align, b.align)};
        run_script(("const s = lv.obj(lv.screen(), { w: 300, h: 160, pad: 0, border: 0 }); " + make(place_props(a)) +
                    ".set(" + place_props(b) + "); " + make(place_props(want)) + ";").c_str());
        lv_obj_t *box = on_screen(0);
        lv_obj_update_layout(box);
        lv_obj_t *w = made_at(m, lv_obj_get_child(box, 0)), *fresh = made_at(m, lv_obj_get_child(box, 1));
        const int32_t x = lv_obj_get_style_x(w, LV_PART_MAIN), y = lv_obj_get_style_y(w, LV_PART_MAIN);
        const bool right = w != fresh && x == (want.x ? atoi(want.x) : 0) && y == (want.y ? atoi(want.y) : 0) &&
                           lv_obj_get_style_align(w, LV_PART_MAIN) == lv_obj_get_style_align(fresh, LV_PART_MAIN) &&
                           lv_obj_get_x(w) == lv_obj_get_x(fresh) && lv_obj_get_y(w) == lv_obj_get_y(fresh);
        if (!right && !wrong++)
          printf("place: %s made with %s, then %s, is at %d, %d\n", m.tag, place_props(a).c_str(),
                 place_props(b).c_str(), static_cast<int>(x), static_cast<int>(y));
        jsvm_stop();
        host_settle();
      }
    check_eq((std::string("place: ") + m.tag + " keeps what it is not given").c_str(), wrong, 0);
  }
}

// The line decides while `oneLine` is on, and the `h` a script gave when it is off.
void one_line_and_h_are_separate() {
  auto tall = [](const char *js) {
    run_script((std::string("lv.textarea(lv.screen(), { w: 100 })") + js).c_str());
    lv_obj_t *ta = on_screen(0);
    lv_obj_update_layout(ta);
    const int32_t h = lv_obj_get_height(ta);
    jsvm_stop();
    host_settle();
    return h;
  };
  const int32_t line = tall(".set({ oneLine: true })");
  check("one line: is shorter than a field", line < tall("") && line > 0);
  check_eq("one line: whatever its h", tall(".set({ h: 90, oneLine: true })"), line);
  check_eq("one line: or one that comes later", tall(".set({ oneLine: true }).set({ h: 90 })"), line);
  for (const char *h : {"90", "0", "'50%'", "'content'"}) {
    const std::string set = std::string(".set({ h: ") + h + " })";
    check_eq((std::string("one line: turned off, it has its h of ") + h).c_str(),
             tall((".set({ oneLine: true })" + set + ".set({ oneLine: false })").c_str()), tall(set.c_str()));
  }
}

// Mounts one of m's tags through the runtime, for `root.update(tree(props))` to change.
void mount_one(const std::string &ui, const Made &m, const std::string &props) {
  run_script("");
  jsvm_repl_line((ui + "const under = { row: 'list', tab: 'tabview' }['" + m.tag + R"JS('];
    const tree = props => {
      const it = UI.h(')JS" + m.tag + R"JS(', { name: "n", ...props });
      return under ? UI.h(under, { w: 200, h: 120 }, it) : it;
    };
    globalThis.root = UI.render(tree()JS" + props + R"JS());
    console.log('resets=' + Object.keys(RESET));
  )JS").c_str());
  host_settle();
}

void update_one(const std::string &props) {
  jsvm_repl_line(("root.update(tree(" + props + "))").c_str());
  host_settle();
}

// What the props in kResets come to on a widget, as LVGL has it.
std::string state_of(lv_obj_t *w) {
  auto numbers = [](const char *name, std::vector<int32_t> all) {
    std::string text = std::string(", ") + name;
    for (int32_t n : all) text += " " + std::to_string(n);
    return text;
  };
  std::string out = "flags " + std::to_string(w->flags) + ", scroll directions " + std::to_string(lv_obj_get_scroll_dir(w)) + ", flex " + flex_of(w) + " " + placed_by(w);
  // LVGL puts a widget with no align where it puts one at the top left, and a script has no
  // name for having none. Where it stands is there too, to show that the two come to the same.
  const lv_align_t align = lv_obj_get_style_align(w, LV_PART_MAIN);
  lv_obj_update_layout(w);
  out += numbers("x, y, align and place", {lv_obj_get_style_x(w, LV_PART_MAIN), lv_obj_get_style_y(w, LV_PART_MAIN),
                                           align == LV_ALIGN_DEFAULT ? LV_ALIGN_TOP_LEFT : align, lv_obj_get_x(w), lv_obj_get_y(w)});
  if (lv_obj_has_class(w, &lv_bar_class))  // a slider too
    out += numbers("range", {lv_bar_get_min_value(w), lv_bar_get_max_value(w)});
  if (lv_obj_check_type(w, &lv_arc_class))
    out += numbers("range, mode, rotation and angles",
                   {lv_arc_get_min_value(w), lv_arc_get_max_value(w), lv_arc_get_mode(w), lv_arc_get_rotation(w),
                    static_cast<int32_t>(lv_arc_get_bg_angle_start(w)), static_cast<int32_t>(lv_arc_get_bg_angle_end(w))});
  if (lv_obj_check_type(w, &lv_chart_class)) {
    const lv_chart_t *chart = reinterpret_cast<const lv_chart_t *>(w);
    out += numbers("range, points and divs",
                   {chart->ymin[0], chart->ymax[0], static_cast<int32_t>(lv_chart_get_point_count(w)),
                    static_cast<int32_t>(chart->hdiv_cnt), static_cast<int32_t>(chart->vdiv_cnt)});
  }
  if (lv_obj_check_type(w, &lv_spinner_class))
    out += numbers("duration and sweep", {static_cast<int32_t>(lv_spinner_get_anim_duration(w)),
                                          static_cast<int32_t>(lv_spinner_get_arc_sweep(w))});
  // A color in the theme is not a script's to know, so it is whether there is one over it.
  const auto over = [&](lv_style_selector_t part, lv_style_prop_t prop) {
    lv_style_value_t v;
    const bool own = lv_obj_get_local_style_prop(w, prop, &v, part) == LV_STYLE_RES_FOUND;
    return own ? static_cast<int32_t>(rgb_of(v.color)) : -1;
  };
  out += numbers("colors of its parts", {over(kFilled, LV_STYLE_BG_COLOR), over(kFilledOn, LV_STYLE_BG_COLOR),
                                         over(kFilled, LV_STYLE_ARC_COLOR), over(LV_PART_KNOB, LV_STYLE_BG_COLOR),
                                         over(LV_PART_MAIN, LV_STYLE_ARC_COLOR), over(LV_PART_MAIN, LV_STYLE_BG_COLOR)});
  const auto own = [&](lv_style_prop_t prop) {
    lv_style_value_t v;
    return lv_obj_get_local_style_prop(w, prop, &v, LV_PART_MAIN) == LV_STYLE_RES_FOUND ? v.num : -1;
  };
  out += numbers("a background, opacity, gaps, text align and state",
                 {own(LV_STYLE_BG_OPA), own(LV_STYLE_OPA), own(LV_STYLE_PAD_ROW), own(LV_STYLE_PAD_COLUMN),
                  own(LV_STYLE_TEXT_ALIGN), lv_obj_has_state(w, LV_STATE_DISABLED)});
  const lv_font_t *font = lv_obj_get_style_text_font(w, LV_PART_MAIN);
  lv_style_value_t v;
  out += numbers("a font of its own, and its digits",
                 {lv_obj_get_local_style_prop(w, LV_STYLE_TEXT_FONT, &v, LV_PART_MAIN) == LV_STYLE_RES_FOUND,
                  lv_font_get_glyph_width(font, '0', 0), lv_font_get_glyph_width(font, '1', 0)});
  if (lv_obj_check_type(w, &lv_label_class)) out += numbers("long mode", {lv_label_get_long_mode(w)});
  if (lv_obj_has_class(w, &lv_arc_class))  // a spinner too
    out += numbers("width", {lv_obj_get_style_arc_width(w, LV_PART_MAIN), lv_obj_get_style_arc_width(w, LV_PART_INDICATOR)});
  if (lv_obj_check_type(w, &lv_led_class)) out += numbers("brightness", {lv_led_get_brightness(w)});
  if (lv_obj_check_type(w, &lv_textarea_class))
    out += ", password " + std::to_string(lv_textarea_get_password_mode(w)) + ", one line " +
           std::to_string(lv_textarea_get_one_line(w)) + ", at most " + std::to_string(lv_textarea_get_max_length(w));
  // An infinite one repeats its options.
  if (lv_obj_check_type(w, &lv_roller_class)) out += ", options " + std::to_string(strlen(lv_roller_get_options(w)));
  return out;
}

// Every prop in RESET in app/lib/ui.js, in its order, the kind that has it (null for
// all, and a row for each of several), and values to go away from.
struct Reset { const char *key, *only, *values[3]; };
const Reset kResets[] = {
    {"hidden", nullptr, {"true", "false"}},      {"scroll", nullptr, {"true", "false"}},
    {"clickable", nullptr, {"true", "false"}},   {"knob", "arc", {"true", "false"}},
    {"flex", nullptr, {"'none'", "'row'", "'column-wrap'"}},
    {"flexAlign", nullptr, {"'center'", "['end', 'center']", "'start'"}},
    {"password", "textarea", {"true", "false"}}, {"oneLine", "textarea", {"true", "false"}},
    {"infinite", "roller", {"true", "false"}},   {"maxLength", "textarea", {"2", "0"}},
    {"brightness", "led", {"120", "0", "255"}},
    {"range", "slider", {"[5, 9]", "[-10, 200]", "[100, 0]"}}, {"range", "arc", {"[5, 9]", "[-10, 200]", "[100, 0]"}},
    {"range", "bar", {"[5, 9]", "[-10, 200]", "[100, 0]"}},    {"range", "chart", {"[5, 9]", "[-10, 200]", "[100, 0]"}},
    {"rotation", "arc", {"90", "-30"}},          {"angles", "arc", {"[0, 270]", "[90, 91]"}},
    {"points", "chart", {"4", "50"}},            {"divs", "chart", {"[0, 0]", "[4, 6]"}},
    {"duration", "spinner", {"300", "5000"}},    {"sweep", "spinner", {"60", "300"}},
    {"x", nullptr, {"9", "-30"}},                {"y", nullptr, {"9", "-30"}},
    {"align", nullptr, {"'center'", "'bottom-right'", "'top-left'"}},
    {"indicatorColor", "slider", {"'#ff8800'", "0x00ff00"}}, {"indicatorColor", "bar", {"'#ff8800'", "0x00ff00"}},
    {"indicatorColor", "arc", {"'#ff8800'", "0x00ff00"}},    {"indicatorColor", "switch", {"'#ff8800'", "0x00ff00"}},
    {"indicatorColor", "spinner", {"'#ff8800'", "0x00ff00"}},
    {"knobColor", "slider", {"'#ff8800'", "0x00ff00"}},      {"knobColor", "arc", {"'#ff8800'", "0x00ff00"}},
    {"knobColor", "switch", {"'#ff8800'", "0x00ff00"}},
    {"arcWidth", "arc", {"3", "0", "25"}},                   {"arcWidth", "spinner", {"3", "0", "25"}},
    {"trackColor", "arc", {"'#ff8800'", "0x00ff00"}},        {"trackColor", "spinner", {"'#ff8800'", "0x00ff00"}},
    {"bg", nullptr, {"'#ff8800'", "0x00ff00", "'none'"}},    {"opacity", nullptr, {"0.5", "0", "1"}},
    {"gap", nullptr, {"20", "0"}},                           {"textAlign", nullptr, {"'center'", "'left'"}},
    {"longMode", "label", {"'dots'", "'clip'", "'scroll'"}},
    {"disabled", "button", {"true", "false"}},   {"disabled", "row", {"true", "false"}},
    {"disabled", "slider", {"true", "false"}},   {"disabled", "switch", {"true", "false"}},
    {"disabled", "arc", {"true", "false"}},      {"disabled", "checkbox", {"true", "false"}},
    {"disabled", "roller", {"true", "false"}},   {"disabled", "dropdown", {"true", "false"}},
    {"disabled", "textarea", {"true", "false"}},    {"fixedDigits", nullptr, {"true", "false"}},
};

// What the runtime puts back when a prop goes from one render to the next, on every tag
// and in every way for a prop not to be there.
void the_runtime_puts_back_what_a_widget_was_made_with() {
  const std::string ui = read_file(UI_RUNTIME_PATH);
  std::string keys;
  const char *last = "";
  for (auto &p : kResets) {
    if (strcmp(p.key, last) != 0) keys += (keys.empty() ? "" : ",") + std::string(p.key);
    last = p.key;
  }
  const size_t mark = host_serial_mark();
  mount_one(ui, kMade[0], "{}");
  check_printed("reset: every prop the runtime puts back is tried", mark, "resets", keys.c_str());
  jsvm_stop();
  host_settle();

  for (auto &m : kMade)
    for (auto &p : kResets) {
      if (p.only && strcmp(p.only, m.tag) != 0) continue;
      const std::string name = std::string("reset: ") + p.key + " on " + m.tag;
      const std::string key = p.key;
      mount_one(ui, m, "{}");
      lv_obj_t *w = made(m);
      const std::string plain = state_of(w);
      bool differs = false;
      for (const char *value : p.values) {
        if (!value) continue;
        std::vector<std::string> ways = {"{}", "{ " + key + ": null }", "{ " + key + ": undefined }"};
        // No word or pair, nor one of the numbers that go back to the theme's.
        const bool themed = key == "arcWidth" || key == "opacity" || key == "gap";
        if (themed || *value == '\'' || *value == '[') ways.push_back("{ " + key + ": false }");
        for (const std::string &gone : ways) {
          update_one("{ " + key + ": " + value + " }");
          differs |= state_of(w) != plain;
          update_one(gone);
          check((name + ", " + value + ", then " + gone + ", is the same widget").c_str(), made(m) == w);
          check_text((name + ", " + value + ", then " + gone).c_str(), state_of(w).c_str(), plain.c_str());
        }
      }
      check((name + ", a value makes a difference").c_str(), differs);
      jsvm_stop();
      host_settle();
    }
}

// diffProps() sends only what changed, so the rest of the place is the binding's to keep. An
// x or a y that goes is 0 again, and an align that goes is the top left, whatever goes along.
void a_render_that_changes_one_part_of_a_place_keeps_the_rest() {
  const std::string ui = read_file(UI_RUNTIME_PATH);
  mount_one(ui, kMade[0], "{ x: 5, y: 20 }");
  lv_obj_t *w = on_screen(0);
  static const struct { const char *props; int32_t x, y; lv_align_t align; } kSteps[] = {
      {"{ x: 9, y: 20 }", 9, 20, LV_ALIGN_DEFAULT},
      {"{ x: 9, y: 3 }", 9, 3, LV_ALIGN_DEFAULT},
      {"{ x: 9, y: 3, align: 'center' }", 9, 3, LV_ALIGN_CENTER},
      {"{ x: 7, y: 3, align: 'center' }", 7, 3, LV_ALIGN_CENTER},
      {"{ x: 7, y: 0, align: 'center' }", 7, 0, LV_ALIGN_CENTER},
      {"{ x: 7, y: 0, align: 'top-mid' }", 7, 0, LV_ALIGN_TOP_MID},
      {"{ x: 7, y: 5, align: 'top-mid' }", 7, 5, LV_ALIGN_TOP_MID},
      {"{ y: 5, align: 'top-mid' }", 0, 5, LV_ALIGN_TOP_MID},
      {"{ x: 4, align: 'center' }", 4, 0, LV_ALIGN_CENTER},
      {"{ x: 4, y: 6 }", 4, 6, LV_ALIGN_TOP_LEFT},
      {"{ x: 4, y: 6, align: 'bottom-right' }", 4, 6, LV_ALIGN_BOTTOM_RIGHT},
      {"{ x: 4, y: 6, align: 'nowhere' }", 4, 6, LV_ALIGN_BOTTOM_RIGHT},
      {"{}", 0, 0, LV_ALIGN_TOP_LEFT},
  };
  for (auto &s : kSteps) {
    update_one(s.props);
    const std::string name = std::string("place: a render with ") + s.props;
    check((name + ", is the same widget").c_str(), on_screen(0) == w);
    check_eq((name + ", x").c_str(), lv_obj_get_style_x(w, LV_PART_MAIN), s.x);
    check_eq((name + ", y").c_str(), lv_obj_get_style_y(w, LV_PART_MAIN), s.y);
    check_eq((name + ", align").c_str(), lv_obj_get_style_align(w, LV_PART_MAIN), s.align);
  }
  jsvm_stop();
  host_settle();
}

// A row goes from a text to columns and back, and its columns stay in line and in order.
void the_runtime_gives_a_row_its_columns() {
  const std::string ui = read_file(UI_RUNTIME_PATH);
  run_script("");
  const size_t mark = host_serial_mark();
  jsvm_repl_line((ui + R"JS(
    {
    const h = UI.h, held = {};
    const cell = (id, i, text) => h("label", { w: ["20%", "45%", "35%"][i], textAlign: i === 2 ? "right" : "left", text, ref: w => { if (w) held[id + i] = w; } });
    const row = ([id, ...texts]) => h("row", { key: id, gap: 0, ref: w => { if (w) held[id] = w; } },
      texts.length === 1 ? texts[0] : texts.map((text, i) => cell(id, i, text)));
    const tree = rows => h("list", { w: 300, h: 160 }, rows.map(row));
    globalThis.at = id => [0, 1, 2].map(i => held[id + i].bounds()).map(b => b.x + "+" + b.w).join(" ");
    globalThis.held = held;
    globalThis.root = UI.render(tree([["a", "1", "x", "5:00"], ["b", "22", "long one", "25:00"], ["c", "just text"], ["d", null]]));
    globalThis.go = rows => root.update(tree(rows));
    }
  )JS").c_str());
  const auto says = [&](const char *name, const char *js, const char *want) {
    const size_t from = host_serial_mark();
    jsvm_repl_line((std::string("console.log('says=' + (") + js + "))").c_str());
    host_settle();
    check((std::string("row in the runtime: ") + name).c_str(), host_serial_contains_since(from, (std::string("says=") + want + "\n").c_str()));
  };
  says("the columns are in line", "at('a') === at('b')", "true");
  says("a row with nothing in it is as high as one with a text", "held.d.bounds().h === held.c.bounds().h && held.d.bounds().h > 0", "true");
  says("a text gives way to columns", "(go([['a', '1', 'x', '5:00'], ['b', '22', 'long one', '25:00'], ['c', '3', 'y', '1:00'], ['d', '4', 'z', '2:00']]), "
       "[at('c') === at('a'), at('d') === at('a'), held.c0.index()])", "true,true,0");
  says("the text of a column changes", "(go([['a', '100', 'longer', '15:00'], ['b', '22', 'long one', '25:00']]), at('a') === at('b'))", "true");
  says("rows change places", "(globalThis.was = [held.a, held.a0], go([['b', '22', 'long one', '25:00'], ['n', '3', 'new', '0:01'], ['a', '100', 'longer', '15:00']]), "
       "[held.a.index(), held.b.index(), held.n.index(), held.a === was[0] && held.a0 === was[1], at('n') === at('a'), "
       "[0, 1, 2].map(i => held['a' + i].index()).join('')])", "2,0,1,true,true,012");
  says("columns give way to a text", "(go([['a', 'text again']]), held.a === was[0] && lv.label(held.a).index())", "1");
  jsvm_stop();
  host_settle();
  check("row in the runtime: nothing was reported", !host_serial_contains_since(mark, "ERROR"));
}

// A `flexAlign` without a `flex` lays out as on a new widget, whatever `flex` there was.
void the_runtime_lays_out_by_flex_align_alone() {
  const std::string ui = read_file(UI_RUNTIME_PATH);
  const std::string alone = "{ flexAlign: 'center' }";
  for (auto &m : kMade) {
    mount_one(ui, m, alone);
    const std::string want = flex_of(made(m));
    jsvm_stop();
    host_settle();
    check_text((std::string("flexAlign alone: ") + m.tag).c_str(), want.c_str(), strcmp(m.flex, "none") == 0 ? "row" : m.flex);
    for (const char *flex : {"none", "row", "column-wrap"})
      for (const char *between : {"", "{}", "{ flex: null, flexAlign: null }"}) {
        mount_one(ui, m, std::string("{ flex: '") + flex + "', flexAlign: 'end' }");
        if (*between) update_one(between);
        update_one(alone);
        check_text((std::string("flexAlign alone: ") + m.tag + ", from " + flex + " " + between).c_str(),
                   flex_of(made(m)), want.c_str());
        jsvm_stop();
        host_settle();
      }
  }
}

// And a `flex` whose `flexAlign` went lays out as on a new widget too.
void the_runtime_lays_out_by_flex_alone() {
  const std::string ui = read_file(UI_RUNTIME_PATH);
  for (auto &m : kMade)
    for (const std::string flex : {"'none'", "'row'", "'column-wrap'"}) {
      const std::string alone = "{ flex: " + flex + " }";
      mount_one(ui, m, alone);
      const std::string want = state_of(made(m));
      update_one("{ flex: " + flex + ", flexAlign: ['end', 'center'] }");
      check((std::string("flex alone: ") + m.tag + ", " + flex + ", a flexAlign makes a difference").c_str(),
            state_of(made(m)) != want);
      update_one(alone);
      check_text((std::string("flex alone: ") + m.tag + ", " + flex).c_str(), state_of(made(m)).c_str(), want.c_str());
      jsvm_stop();
      host_settle();
    }
}

// ---- the widget-kind guard --------------------------------------------------

// A method called on the wrong kind of widget throws a TypeError from the C
// guard. tools/check-js-api.mjs catches this statically for committed scripts;
// this checks the runtime half that backs it up.
void wrong_kind_method_throws() {
  // addTab() guards on lv_tabview_class, so calling it on a plain label must
  // throw rather than reinterpreting the object.
  expect_output("props: a widget method on the wrong kind throws",
                R"JS(
                  const l = lv.label(lv.screen(), { text: "not a tabview" });
                  let threw = false;
                  // check-js-api: wrong kind on purpose
                  try { l.addTab("nope"); } catch (e) { threw = true; }
                  console.log('wrongkind=' + threw);
                )JS",
                "wrongkind=true");

  // And the guard must not be over-eager: the same method on the right kind
  // has to work, or the test above would pass for the wrong reason.
  expect_output("props: the same method on the right kind works",
                R"JS(
                  const tv = lv.tabview(lv.screen(), { w: "100%", h: "100%" });
                  const tab = tv.addTab("one");
                  console.log('rightkind=' + (tab.index() >= 0));
                )JS",
                "rightkind=true");
}

// PARENT_MADE_CLASS in tools/widget-props.mjs: what a list and a tabview make.
void rows_and_pages_are_of_the_known_classes() {
  run_script("lv.list(lv.screen()).add('row'); lv.tabview(lv.screen()).addTab('tab')");
  lv_obj_t *row = lv_obj_get_child(on_screen(0), 0), *page = lv_obj_get_child(lv_tabview_get_content(on_screen(1)), 0);
  check("props: a row is a list_button", lv_obj_check_type(row, &lv_list_button_class));
  check("props: a page is an obj", lv_obj_check_type(page, &lv_obj_class));
  jsvm_stop();
  host_settle();
}

// The pairs of makers where one's class derives from the other's. DERIVED in
// tools/widget-methods.mjs is this same list, for reading lv_obj_has_class()
// tests out of bindings_lv.cpp.
void derived_makers_are_the_known_ones() {
  const struct { const char *tag; const lv_obj_class_t *cls; } makers[] = {
      {"obj", &lv_obj_class}, {"button", &lv_button_class}, {"label", &lv_label_class},
      {"slider", &lv_slider_class}, {"switch", &lv_switch_class}, {"arc", &lv_arc_class},
      {"list", &lv_list_class}, {"chart", &lv_chart_class}, {"tabview", &lv_tabview_class},
      {"textarea", &lv_textarea_class}, {"keyboard", &lv_keyboard_class}, {"bar", &lv_bar_class},
      {"checkbox", &lv_checkbox_class}, {"roller", &lv_roller_class},
      {"dropdown", &lv_dropdown_class}, {"spinner", &lv_spinner_class}, {"led", &lv_led_class},
      {"box", &lv_obj_class}};
  // In a box, because a dropdown puts its list on the screen as well.
  std::string src = "const box = lv.obj(lv.screen());\n", pairs;
  for (auto &m : makers) src += std::string("lv.") + m.tag + "(box);\n";
  check("props: every maker runs", run_script(src.c_str()));
  int index = 0;
  for (auto &m : makers) {
    lv_obj_t *w = lv_obj_get_child(on_screen(0), index++);
    if (!lv_obj_check_type(w, m.cls)) pairs += std::string("(") + m.tag + " is not its own class) ";
    for (auto &base : makers) {
      if (base.cls == m.cls || base.cls == &lv_obj_class) continue;
      if (lv_obj_has_class(w, base.cls)) pairs += std::string(m.tag) + "<" + base.tag + " ";
    }
  }
  check_text("props: only slider and spinner derive from another maker's class",
             pairs.c_str(), "slider<bar spinner<arc ");
  jsvm_stop();
  host_settle();
}

// ---- what a picker has selected after its options change ----------------------

using Rows = std::vector<std::string>;

std::string joined(const Rows &rows) {
  std::string out;
  for (size_t i = 0; i < rows.size(); i++) out += (i ? "\n" : "") + rows[i];
  return out;
}

// The contract in docs/binding-api.md, worked out from lists instead of LVGL's string.
int32_t row_expected(const Rows &old, int32_t selected, const Rows &now, const int32_t *value) {
  const int32_t last = now.empty() ? 0 : static_cast<int32_t>(now.size()) - 1;
  if (value) return *value < 0 ? 0 : *value > last ? last : *value;
  if (!old.empty()) {
    if (selected <= last && !now.empty() && now[selected] == old[selected]) return selected;
    const auto at = std::find(now.begin(), now.end(), old[selected]);
    if (at != now.end()) return static_cast<int32_t>(at - now.begin());
  }
  return selected > last ? last : selected;
}

// The options LVGL has, once each, and whether they go round.
std::string options_of(lv_obj_t *w, bool *infinite) {
  *infinite = false;
  if (lv_obj_check_type(w, &lv_dropdown_class)) return lv_dropdown_get_options(w);
  std::string text = lv_roller_get_options(w);
  size_t end = 0;
  for (uint32_t i = 0; i < lv_roller_get_option_count(w); i++) {
    end = text.find('\n', i ? end + 1 : 0);
    if (end == std::string::npos) return text;
  }
  *infinite = true;
  return text.substr(0, end);
}

// The option in the middle of a roller, or in the button of a dropdown, by its row.
int32_t row_shown(lv_obj_t *w) {
  if (lv_obj_check_type(w, &lv_dropdown_class)) return lv_dropdown_get_selected(w);
  lv_obj_update_layout(w);
  lv_area_t frame, text;
  lv_obj_get_coords(w, &frame);
  lv_obj_get_coords(lv_obj_get_child(w, 0), &text);
  const int32_t h = lv_font_get_line_height(lv_obj_get_style_text_font(w, LV_PART_MAIN)) +
                    lv_obj_get_style_text_line_space(w, LV_PART_MAIN);
  const int32_t middle = ((frame.y1 + frame.y2) / 2 - text.y1) / h;
  return middle % static_cast<int32_t>(lv_roller_get_option_count(w));
}

const Rows kOldRows = {"a", "b", "c", "d", "e"};

// One change to a picker, `set` being the props a script gives it. `now` is null when
// they hold no options.
void picker_case(const char *kind, bool infinite, bool open, const Rows &old, int32_t selected,
                 const std::string &set, const Rows *now, bool infinite_after, const int32_t *value) {
  const std::string name = std::string("pickers: ") + kind + (infinite ? ", infinite" : "") + (open ? ", open" : "") +
                           ", row " + std::to_string(selected) + " of " + std::to_string(old.size()) + ", " + set;
  std::string src = "globalThis.heard = ''; globalThis.w = lv." + std::string(kind) + "(lv.screen(), { options: [";
  for (auto &o : old) src += "'" + o + "',";
  src += "], value: " + std::to_string(selected) + (infinite ? ", infinite: true" : "") + " });\n";
  src += "for (const e of ['change', 'ready', 'cancel']) w.on(e, () => { heard += e; });";
  if (!run_script(src.c_str())) return bad(name.c_str(), "script did not evaluate");
  lv_obj_t *w = lv_obj_get_child(lv_screen_active(), 0);
  if (open) {
    lv_dropdown_open(w);
    jsvm_repl_line("heard = ''");
  }

  const size_t mark = host_serial_mark();
  jsvm_repl_line(("w.set(" + set + "); console.log('now=' + w.value() + heard)").c_str());
  const Rows &rows = now ? *now : old;
  const int32_t want = row_expected(old, selected, rows, value);
  check_printed(name.c_str(), mark, "now", std::to_string(want).c_str());
  check_eq((name + ", as shown").c_str(), row_shown(w), want);
  bool goes_round;
  check((name + ", the options").c_str(), options_of(w, &goes_round) == joined(rows));
  check((name + ", the mode").c_str(), goes_round == infinite_after);
  if (!strcmp(kind, "dropdown")) {
    char shown[32];
    lv_dropdown_get_selected_str(w, shown, sizeof(shown));
    check((name + ", the button's text").c_str(), (rows.empty() ? "" : rows[want]) == shown);
    check((name + ", still open or not").c_str(), lv_dropdown_is_open(w) == open);
    if (open)
      check((name + ", the list's text").c_str(),
            joined(rows) == lv_label_get_text(lv_obj_get_child(lv_dropdown_get_list(w), 0)));
  }
  jsvm_stop();
  host_settle();
}

void a_picker_keeps_what_is_selected() {
  const Rows lists[] = {
      kOldRows,
      {"a", "b", "c", "d", "e", "f"},            // one added at the end
      {"a", "b"},                                // cut short
      {"v", "w", "a", "b", "c", "d", "e"},       // every one further down
      {"e", "d", "c", "b", "a"},                 // the middle one where it was
      {"c", "a"},                                // some gone, some moved up
      {"v", "w", "x", "y", "z"},                 // all gone, as many rows
      {"x", "y"},                                // all gone, fewer
      {"v", "w", "x", "y", "z", "s", "t"},       // all gone, more
      {"aa", "bb", "cc", "dd", "ee", "c ", "e"}, // longer ones that start alike
      {"a", "a", "c", "c", "e", "e"},            // twice, the first where it was
      {"e", "c", "c", "a", "e"},                 // twice, the second where it was
      {"x", "c", "y", "c", "e", "a", "a"},       // twice, neither where it was
      {"", "c", ""},
      {"only"},
      {},
  };
  const struct { const char *js; int32_t n; } values[] = {{"", 0}, {", value: 0", 0}, {", value: 1", 1}, {", value: 9", 9}, {", value: -3", -3}};
  struct Kind { const char *tag; bool infinite, open; };
  for (const Kind &k : {Kind{"dropdown", false, false}, Kind{"dropdown", false, true}, Kind{"roller", false, false},
                        Kind{"roller", true, false}}) {
    const bool roller = !strcmp(k.tag, "roller");
    for (int32_t selected : {0, 2, 4}) {
      for (auto &v : values) {
        const int32_t *value = *v.js ? &v.n : nullptr;
        for (const char *mode : {"", ", infinite: true", ", infinite: false"}) {
          if (*mode && !roller) continue;
          const bool after = *mode ? !strcmp(mode, ", infinite: true") : k.infinite;
          for (auto &now : lists) {
            std::string set = "{ options: [";
            for (auto &o : now) set += "'" + o + "',";
            picker_case(k.tag, k.infinite, k.open, kOldRows, selected, set + "]" + v.js + mode + " }", &now, after, value);
          }
          if (*mode || *v.js)
            picker_case(k.tag, k.infinite, k.open, kOldRows, selected, std::string("{ hidden: false") + v.js + mode + " }",
                        nullptr, after, value);
        }
      }
    }
    // Nobody picked the one empty row of an empty list, so it is not looked for.
    const Rows blank_later = {"a", "", "b"};
    picker_case(k.tag, k.infinite, k.open, {}, 0, "{ options: ['a', '', 'b'] }", &blank_later, k.infinite, nullptr);
    // But an empty row of a list that has others is one like any other, the last included.
    const Rows blank_moved = {"x", "y", ""};
    picker_case(k.tag, k.infinite, k.open, {"a", "", "b"}, 1, "{ options: ['x', 'y', ''] }", &blank_moved, k.infinite, nullptr);
    picker_case(k.tag, k.infinite, k.open, {"a", ""}, 1, "{ options: ['x', 'y', ''] }", &blank_moved, k.infinite, nullptr);
  }
}

// LVGL makes a picker with "Option 1" and so on in it, which nobody picked either.
void a_new_picker_starts_on_the_first_option() {
  expect_output("pickers: a new one does not look for LVGL's placeholder",
                R"JS(
                  const seen = [];
                  for (const tag of ["dropdown", "roller"]) {
                    const options = ["none", "Option 1"];
                    seen.push(lv[tag](lv.screen(), { options }).value(), lv[tag](lv.screen(), { options, value: 1 }).value());
                  }
                  console.log('new=' + seen);
                )JS",
                "new=0,1,0,1");
}

// A mode is kept from before there are options, and through more than one change.
void a_rollers_mode_is_remembered() {
  check("pickers: mode script evaluates", run_script(R"JS(
    globalThis.r = lv.roller(lv.screen(), { infinite: true });
    r.set({ options: ["a", "b", "c"], value: 1 }).set({ options: ["b", "c"] }).set({ options: ["z", "y", "b"] });
  )JS"));
  lv_obj_t *r = on_screen(0);
  bool infinite;
  check_text("pickers: the last options are in", options_of(r, &infinite).c_str(), "z\ny\nb");
  check("pickers: and still go round", infinite);
  check_eq("pickers: on the option that was selected at first", lv_roller_get_selected(r), 2);
  jsvm_repl_line("r.set({ infinite: null })");
  options_of(r, &infinite);
  check("pickers: a mode of null is none given", infinite);
  const int32_t tall = lv_obj_get_style_height(r, LV_PART_MAIN);
  jsvm_repl_line("r.set({ visibleRows: 1 })");
  check("pickers: visibleRows works alone", lv_obj_get_style_height(r, LV_PART_MAIN) < tall);
  const int32_t row = lv_obj_get_style_height(r, LV_PART_MAIN);
  jsvm_repl_line("r.set({ options: ['p', 'q', 'r'] }).set({ infinite: false })");
  check_eq("pickers: and lasts through new options and a new mode", lv_obj_get_style_height(r, LV_PART_MAIN), row);
  jsvm_stop();
  host_settle();

  // LVGL takes a row past the end of an infinite one for a row further round it.
  expect_output("pickers: a value past the end is the last option, infinite or not",
                R"JS(
                  const seen = [];
                  for (const infinite of [false, true]) {
                    const r = lv.roller(lv.screen(), { options: ["a", "b", "c", "d"], infinite });
                    for (const n of [4, 9, 99, -1]) seen.push(r.value(n).value(), r.set({ value: n }).value());
                  }
                  console.log('held=' + seen.join(""));
                )JS",
                "held=3333330033333300");
}

// ---- lv.symbol --------------------------------------------------------------

// Every name in lv.symbol has to be a glyph in every font a script can select,
// or the label shows a box. The script prints each symbol's code point and the
// fonts are asked directly, since a script can only measure a width.
void every_symbol_is_in_every_font() {
  const size_t mark = host_serial_mark();
  check("props: the lv.symbol script runs", run_script(R"JS(
    for (const [name, s] of Object.entries(lv.symbol))
      console.log('symbol ' + name + ' ' + [...s].length + ' ' + s.codePointAt(0));
  )JS"));
  const std::string out = host_serial_since(mark);
  jsvm_stop();
  host_settle();

  const lv_font_t *fonts[] = {&lv_font_montserrat_14, &lv_font_montserrat_16, &lv_font_montserrat_20,
                              &lv_font_montserrat_28, &lv_font_montserrat_40};
  int count = 0;
  bool all_drawn = true;
  for (size_t at = out.find("symbol "); at != std::string::npos; at = out.find("symbol ", at + 1)) {
    char name[32];
    unsigned length = 0, code = 0;
    if (sscanf(out.c_str() + at, "symbol %31s %u %u", name, &length, &code) != 3) continue;
    count++;
    for (const lv_font_t *font : fonts) {
      lv_font_glyph_dsc_t glyph;
      if (length == 1 && lv_font_get_glyph_dsc(font, &glyph, code, 0) && !glyph.is_placeholder) continue;
      all_drawn = false;
      printf("lv.symbol.%s (U+%04X) is not in the font %d px high\n", name, code, (int)font->line_height);
    }
  }
  check_eq("props: lv.symbol has LVGL's 61 symbols", count, 61);
  check("props: every symbol is a glyph in every selectable font", all_drawn);

  lv_font_glyph_dsc_t missing;
  check("props: and a tick from outside the fonts is not",
        !lv_font_get_glyph_dsc(&lv_font_montserrat_14, &missing, 0x2713, 0));
}

}  // namespace

void a_charts_points_are_held_to_what_fits() {
  static const struct { const char *given; uint32_t held; } kCases[] = {
      {"-2147483648", 1}, {"-1", 1}, {"0", 1}, {"1", 1}, {"2", 2}, {"400", 400}, {"1023", 1023}, {"1024", 1024},
      {"1025", 1024}, {"1e6", 1024}, {"2 ** 30", 1024}, {"2147483647", 1024},
      {"3e9", 1024}, {"2 ** 32", 1024}, {"Infinity", 1024}, {"-3e9", 1}, {"-(2 ** 32) + 9", 1}, {"NaN", 1},
  };
  for (const auto &c : kCases) {
    for (const char *how : {"lv.chart(lv.screen(), { points: P })", "lv.chart(lv.screen(), { points: 8 }).set({ points: P })"}) {
      std::string script = how;
      script.replace(script.find("P }"), 1, c.given);
      check(("props: evaluates: " + script).c_str(), run_script(script.c_str()));
      check_eq(("props: " + script).c_str(), lv_chart_get_point_count(on_screen(0)), c.held);
      jsvm_stop();
      host_settle();
    }
  }
}

// What a chart draws from left to right, '_' for a point with no value.
std::string drawn_points(lv_obj_t *chart) {
  lv_chart_series_t *ser = lv_chart_get_series_next(chart, nullptr);
  const uint32_t n = lv_chart_get_point_count(chart), start = lv_chart_get_x_start_point(chart, ser);
  const int32_t *y = lv_chart_get_series_y_array(chart, ser);
  std::string out;
  for (uint32_t i = 0; i < n; i++) {
    const int32_t v = y[(start + i) % n];
    out += (i ? " " : "") + (v == LV_CHART_POINT_NONE ? std::string("_") : std::to_string(v));
  }
  return out;
}

// One that is given another number of points draws what it would if it had always had
// them, but for the values that had already scrolled off, and goes on like that. The number
// of values decides where in LVGL's ring the newest is, so every number up to twice round
// is tried.
void a_chart_given_other_points_keeps_its_newest_values() {
  static const struct { int from, to; } kChanges[] = {{1, 2}, {1, 5}, {4, 5}, {4, 6}, {4, 8}, {4, 9}, {4, 4},
                                                      {4, 3}, {4, 2}, {4, 1}, {2, 1}, {8, 2}, {8, 5}};
  for (const auto &g : kChanges) {
    for (int pushed = 0; pushed <= 2 * g.from; pushed++) {
      for (int after : {0, 1, 3}) {
        const std::string name = "props: a chart of " + std::to_string(g.from) + " points given " + std::to_string(g.to) +
                                 " after " + std::to_string(pushed) + " values, and " + std::to_string(after) + " more";
        run_script(("const c = lv.chart(lv.screen(), { points: " + std::to_string(g.from) + " });"
                    "for (let i = 1; i <= " + std::to_string(pushed) + "; i++) c.push(i);"
                    "c.set({ points: " + std::to_string(g.to) + " });"
                    "for (let i = 1; i <= " + std::to_string(after) + "; i++) c.push(100 + i);").c_str());
        std::vector<std::string> want(g.to, "_");
        for (int i = std::max(1, pushed - g.from + 1); i <= pushed; i++) want.push_back(std::to_string(i));
        for (int i = 1; i <= after; i++) want.push_back(std::to_string(100 + i));
        std::string line;
        for (size_t i = want.size() - g.to; i < want.size(); i++) line += (line.empty() ? "" : " ") + want[i];
        const std::string got = drawn_points(on_screen(0));
        if (got == line) ok(name.c_str());
        else bad(name.c_str(), "got " + got + ", want " + line);
        jsvm_stop();
        host_settle();
      }
    }
  }
}

// The largest number in 32 bits is LVGL's mark for a point with no value.
// tools/test-lv-mock.mjs reads this table and tries it on the mock.
const struct { const char *given, *drawn; } kPushed[] = {
    {"3e9", "2147483646"}, {"2 ** 32", "2147483646"}, {"Infinity", "2147483646"}, {"2147483646", "2147483646"},
    {"2147483647", "_"}, {"-3e9", "-2147483648"}, {"-(2 ** 32) + 9", "-2147483648"}, {"-Infinity", "-2147483648"},
    {"NaN", "0"}, {"7.9", "7"}, {"-7.9", "-7"}, {"'9'", "9"}, {"", "0"},
};

void a_pushed_value_past_32_bits_is_the_nearest_in_them() {
  for (const auto &c : kPushed) {
    run_script((std::string("lv.chart(lv.screen(), { points: 1 }).push(") + c.given + ")").c_str());
    check_text((std::string("chart: push(") + c.given + ")").c_str(), drawn_points(on_screen(0)).c_str(), c.drawn);
    jsvm_stop();
    host_settle();
  }
}

// How many rows of a roller show for what a script gives. The height is LVGL's, in 32 bits and
// without a look at the result, which is a size in percent for 16777219 rows and less than
// nothing for 2147483647. tools/test-lv-mock.mjs tries the same rows on the mock.
void a_rollers_rows_are_held_to_what_makes_a_height() {
  static const struct { const char *given; int32_t rows; } kRows[] = {
      {"-2147483648", 1}, {"-3", 1}, {"0", 1}, {"1", 1}, {"2", 2}, {"5", 5}, {"999", 999}, {"1000", 1000}, {"1001", 1000},
      {"16777219", 1000}, {"2147483647", 1000}, {"3e9", 1000}, {"2 ** 32", 1000}, {"Infinity", 1000},
      {"-3e9", 1}, {"-(2 ** 32) + 3", 1}, {"-Infinity", 1}, {"NaN", 1}, {"2.9", 2}, {"'3'", 3},
  };
  for (const auto &c : kRows)
    for (const char *how : {"lv.roller(lv.screen(), { visibleRows: P })", "lv.roller(lv.screen(), { visibleRows: 4 }).set({ visibleRows: P })",
                            "lv.roller(lv.screen(), { font: 40, visibleRows: P })"}) {
      std::string script = how;
      script.replace(script.find("P }"), 1, c.given);
      check(("pickers: evaluates: " + script).c_str(), run_script(script.c_str()));
      lv_obj_t *r = on_screen(0);
      const int32_t row = lv_font_get_line_height(lv_obj_get_style_text_font(r, LV_PART_MAIN)) +
                          lv_obj_get_style_text_line_space(r, LV_PART_MAIN);
      lv_obj_update_layout(r);
      check_eq(("pickers: " + script + ", its height").c_str(), lv_obj_get_height(r),
               c.rows * row + 2 * lv_obj_get_style_border_width(r, LV_PART_MAIN));
      jsvm_stop();
      host_settle();
    }
}

// The buffer that a wide chart is drawn from has room for as many points as the prop
// allows, and needs a series. No binding makes a chart that has more, or none. What LVGL is
// given for the draw is seen as it begins, since the layer puts everything back at its end.
void a_wide_chart_that_no_binding_makes_can_be_drawn() {
  const char *const kWideChart = "lv.chart(lv.screen(), { w: 300, h: 160, range: [-2147483648, 2147483647], points: 1024 })";
  static struct { const int32_t *values; int32_t top; } seen;
  const auto draw = [](lv_obj_t *chart) {
    seen = {};
    lv_obj_add_event_cb(chart, [](lv_event_t *e) {
      lv_obj_t *obj = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
      lv_chart_series_t *ser = lv_chart_get_series_next(obj, nullptr);
      seen = {ser ? lv_chart_get_series_y_array(obj, ser) : nullptr, reinterpret_cast<lv_chart_t *>(obj)->ymax[0]};
    }, static_cast<lv_event_code_t>(LV_EVENT_DRAW_MAIN | LV_EVENT_PREPROCESS), nullptr);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(nullptr);
  };
  run_script(kWideChart);
  lv_obj_t *chart = on_screen(0);
  draw(chart);
  check("wide chart: LVGL is given pixels for the values of any that a script makes",
        seen.values && seen.values != lv_chart_get_series_y_array(chart, lv_chart_get_series_next(chart, nullptr)) &&
            seen.top == lv_obj_get_content_height(chart));
  jsvm_stop();
  host_settle();

  run_script(kWideChart);
  chart = on_screen(0);
  lv_chart_series_t *ser = lv_chart_get_series_next(chart, nullptr);
  lv_chart_set_point_count(chart, 5000);
  const int32_t *const values = lv_chart_get_series_y_array(chart, ser);
  draw(chart);
  check("wide chart: 5000 points are left to LVGL", seen.values == values && seen.top == INT32_MAX);
  jsvm_stop();
  host_settle();

  run_script(kWideChart);
  chart = on_screen(0);
  lv_chart_remove_series(chart, lv_chart_get_series_next(chart, nullptr));
  lv_obj_set_user_data(chart, nullptr);
  draw(chart);
  check("wide chart: so is one without a series", !seen.values && seen.top == INT32_MAX);
  jsvm_stop();
  host_settle();
}

// What a chart with these props and values shows. The values are given in units of `unit`, a
// null for one that is empty, and are repeated until there is one for every point.
Panel chart_look(const std::string &range, int64_t unit, const std::string &props) {
  const std::string script = "const unit = " + std::to_string(unit) + ", c = lv.chart(lv.screen(), { pad: 0, border: 0, range: " +
                             range + ".map(n => n * unit), " + props + R"JS( });
    for (let i = 0; i < POINTS; i++) {
      const v = [0, 400, 1600, 900, -50, 1700, 1250, null, 1, 1599, 800][i % 11];
      c.push(v === null ? 2147483647 : v * unit);
    })JS";
  const std::string points = props.substr(props.find("points: ") + 8);
  run_script(("const POINTS = " + std::to_string(atoi(points.c_str())) + ";" + script).c_str());
  lv_obj_t *chart = on_screen(0);
  const lv_chart_t *c = reinterpret_cast<lv_chart_t *>(chart);
  const std::string name = "wide chart: " + range + " times " + std::to_string(unit) + ", " + props;
  const std::string values = drawn_points(chart);
  const int32_t *const where = lv_chart_get_series_y_array(chart, lv_chart_get_series_next(chart, nullptr));
  const int32_t min = c->ymin[0], max = c->ymax[0];
  lv_obj_invalidate(lv_screen_active());
  lv_refr_now(nullptr);
  check((name + ", is as it was once it is drawn").c_str(),
        drawn_points(chart) == values && c->ymin[0] == min && c->ymax[0] == max && min != max &&
            lv_chart_get_series_y_array(chart, lv_chart_get_series_next(chart, nullptr)) == where);
  jsvm_stop();
  host_settle();
  return g_panel;
}

// The picture depends on where the values are in the range, and not on how large they are.
void a_charts_line_is_in_place_however_wide_its_range() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  for (const char *range : {"[0, 1600]", "[1600, 0]", "[-100, 2000]", "[-2000, 1700]"})
    for (const char *props : {"w: 300, h: 160, points: 11", "w: 300, h: 160, points: 400", "w: 200, h: 7, points: 11",
                              "w: 300, h: 2000, y: -900, points: 11"}) {
      const Panel plain = chart_look(range, 1, props);
      for (int64_t unit : {10000, 100000, 1000000})
        check((std::string("wide chart: ") + range + " times " + std::to_string(unit) + ", " + props + ", looks the same").c_str(),
              chart_look(range, unit, props) == plain);
    }
  // A value as far outside the range as there is, on a chart so tall that only its top shows.
  const auto tall = [](const char *value) {
    run_script((std::string("lv.chart(lv.screen(), { w: 300, h: 100000, pad: 0, border: 0, points: 2, "
                            "range: [-2147483648, -2147460000] }).push(") + value + ").push(" + value + ")").c_str());
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(nullptr);
    jsvm_stop();
    host_settle();
    return g_panel;
  };
  check("wide chart: a value far above the range is at the top", tall("2147483646") == tall("-2147460000"));
  check("wide chart: which can be seen", tall("-2147460000") != tall("-2147483648"));
  check("wide chart: another value can be seen",
        chart_look("[0, 1600]", 1, "w: 300, h: 160, points: 11") != chart_look("[0, 1610]", 1, "w: 300, h: 160, points: 11"));
}

// ---- a dropdown's list ------------------------------------------------------

// What "A dropdown's list" in docs/binding-api.md says of the list. LVGL
// makes it, as a child of the screen, and places it each time it opens. What a script may
// do to a dropdown whose list is open is in test_ownership.cpp.

namespace {

lv_point_t g_finger_at;
bool g_finger_down = false;

void put_down(int32_t x, int32_t y) {
  g_finger_at = {x, y};
  g_finger_down = true;
  host_tick(50);
}

void slide(int32_t dx, int32_t dy) {
  for (int i = 0; i < 8; i++) {
    g_finger_at.x += dx;
    g_finger_at.y += dy;
    host_tick(20);
  }
}

void lift() {
  g_finger_down = false;
  host_tick(50);
}

void tap(int32_t x, int32_t y) {
  put_down(x, y);
  lift();
}

void tap(lv_obj_t *w) {
  lv_obj_update_layout(w);
  tap((w->coords.x1 + w->coords.x2) / 2, (w->coords.y1 + w->coords.y2) / 2);
}

lv_obj_t *nth_dropdown(lv_obj_t *in, int &n) {
  for (uint32_t i = 0; i < lv_obj_get_child_count(in); i++) {
    lv_obj_t *c = lv_obj_get_child(in, static_cast<int32_t>(i));
    if (lv_obj_check_type(c, &lv_dropdown_class) && n-- == 0) return c;
    if (lv_obj_t *deeper = nth_dropdown(c, n)) return deeper;
  }
  return nullptr;
}

lv_obj_t *dropdown(int n = 0) { return nth_dropdown(lv_screen_active(), n); }
lv_obj_t *list_of(lv_obj_t *dd) { return lv_dropdown_get_list(dd); }
lv_obj_t *rows_of(lv_obj_t *dd) { return lv_obj_get_child(list_of(dd), 0); }

int32_t row_height(lv_obj_t *dd) {
  return lv_font_get_line_height(lv_obj_get_style_text_font(rows_of(dd), LV_PART_MAIN)) +
         lv_obj_get_style_text_line_space(rows_of(dd), LV_PART_MAIN);
}

// The middle of the text of a row, wherever the list is scrolled to.
int32_t middle_of_row(lv_obj_t *dd, int32_t row) { return rows_of(dd)->coords.y1 + row * row_height(dd) + 8; }

// How many rows have their text inside the border of the list, from one end to the other.
int32_t rows_in_view(lv_obj_t *dd) {
  const lv_area_t &list = list_of(dd)->coords;
  int32_t n = 0;
  for (uint32_t i = 0; i < lv_dropdown_get_option_count(dd); i++) {
    const int32_t top = rows_of(dd)->coords.y1 + static_cast<int32_t>(i) * row_height(dd);
    n += top >= list.y1 + 2 && top + row_height(dd) - 16 <= list.y2 - 1;
  }
  return n;
}

std::string area_of(lv_obj_t *w) {
  const lv_area_t &a = w->coords;
  return std::to_string(a.x1) + "," + std::to_string(a.y1) + " " + std::to_string(lv_area_get_width(&a)) + "x" +
         std::to_string(lv_area_get_height(&a));
}

// `s` is the screen, `O(n)` n short options, and `hear(w, name)` notes what w raises.
void start_dropdown(const std::string &script) {
  check(("list: " + script + ", evaluates").c_str(), run_script((R"JS(
    const s = lv.screen(), O = n => Array.from({ length: n }, (_, i) => "o" + i);
    globalThis.heard = [];
    const hear = (w, name = "") => {
      for (const e of ["press", "ready", "change", "cancel", "release", "click"]) w.on(e, () => heard.push(name + e + (w.value() ?? "")));
      return w;
    };
  )JS" + script).c_str()));
  lv_obj_update_layout(lv_screen_active());
}

void end_dropdown() {
  lift();
  jsvm_stop();
  host_settle();
}

void check_says(const std::string &name, const char *expr, const char *want) {
  const size_t mark = host_serial_mark();
  jsvm_repl_line((std::string("console.log('says=' + (") + expr + "))").c_str());
  check_printed(("list: " + name).c_str(), mark, "says", want);
}

void check_heard(const std::string &name, const char *want) { check_says(name, "heard.splice(0)", want); }

void check_list_at(const std::string &name, const char *want) {
  check_text(("list: " + name).c_str(), area_of(list_of(dropdown())).c_str(), want);
}

struct ListPlace { const char *props, *at; int32_t rows; };

void check_places(const std::string &screen, const ListPlace *places, size_t count) {
  // By a finger, and by the script that has just made it, which LVGL has not laid out yet.
  for (size_t n = 0; n < 2 * count; n++) {
    const size_t i = n / 2;
    const std::string name = screen + ", { " + places[i].props + " }" + (n % 2 ? ", opened by the script" : "");
    start_dropdown(std::string("lv.dropdown(s, { ") + places[i].props + " })" + (n % 2 ? ".open()" : ""));
    if (n % 2 == 0) tap(dropdown());
    check(("list: " + name + ", is open").c_str(), lv_dropdown_is_open(dropdown()));
    check_list_at(name + ", is at", places[i].at);
    check_eq(("list: " + name + ", rows in view").c_str(), rows_in_view(dropdown()), places[i].rows);
    end_dropdown();
  }
}

// The dropdown is 36 high, and n options in full are 32n + 14.
void a_dropdowns_list_opens_where_there_is_room() {
  static const ListPlace kWideScreen[] = {
      {"options: O(1)", "0,36 130x46", 1},
      {"options: O(3)", "0,36 130x110", 3},
      {"options: O(4)", "0,36 130x136", 4},
      {"options: O(30)", "0,36 130x136", 4},
      // Below if all of it fits, or else on the side with more room, and no higher than that.
      {"options: O(2), y: 56", "0,92 130x78", 2},
      {"options: O(3), y: 56", "0,92 130x80", 2},
      {"options: O(3), y: 68", "0,104 130x68", 2},
      {"options: O(3), y: 70", "0,1 130x69", 2},
      {"options: O(1), y: 80", "0,116 130x46", 1},
      {"options: O(2), y: 80", "0,2 130x78", 2},
      {"options: O(30), align: 'center'", "95,104 130x68", 2},
      {"options: O(3), align: 'bottom-mid'", "95,26 130x110", 3},
      {"options: O(30), align: 'bottom-mid'", "95,1 130x135", 4},
      // As wide as the dropdown or its longest option, from the dropdown's left edge.
      {"options: O(2), w: 60", "0,36 60x78", 2},
      {"options: O(2), w: '100%'", "0,36 320x78", 2},
      {"options: ['a longer one'], w: 60", "0,36 122x46", 1},
      // No farther right than the screen, or than its padding, and no wider.
      {"options: ['short', 'a little longer here'], align: 'top-right'", "155,36 165x78", 2},
      {"options: ['x'.repeat(60)], align: 'top-right'", "0,36 320x46", 1},
      {"options: ['a little longer here'], w: 60, x: s.set({ pad: 10 }) && 240", "145,46 165x46", 1},
      {"options: ['x'.repeat(60)], x: s.set({ pad: 10 }) && 20", "10,46 300x46", 1},
      // Where the last row of pixels would be off the screen it is over the dropdown's.
      {"options: O(2), y: 57", "0,93 130x78", 2},
      {"options: O(2), y: 58", "0,94 130x78", 2},
      {"options: O(2), y: 59", "0,94 130x78", 2},
      {"options: O(2), y: 60", "0,96 130x76", 2},
      // Its rows are the same with a dropdown in another font.
      {"options: O(3), font: 28", "0,50 130x110", 3},
  };
  check_places("on 320x172", kWideScreen, std::size(kWideScreen));

  // The other way up, which no board here has.
  static const ListPlace kTall[] = {
      {"options: O(7)", "0,36 130x238", 7},
      {"options: O(30)", "0,36 130x260", 8},  // the most the theme allows
      {"options: O(30), align: 'center'", "21,178 130x142", 4},
      {"options: O(30), align: 'bottom-mid'", "21,24 130x260", 8},
  };
  lv_display_t *disp = lv_display_get_default();
  lv_display_set_flush_cb(disp, [](lv_display_t *d, const lv_area_t *, uint8_t *) { lv_display_flush_ready(d); });
  lv_display_set_resolution(disp, kPanelH, kPanelW);
  check_places("on 172x320", kTall, std::size(kTall));
  lv_display_set_resolution(disp, kPanelW, kPanelH);
  lv_display_set_flush_cb(disp, flush_to_panel);
}

// The selected row is at the top, or as near to it as the end of the list lets it be.
void a_dropdowns_list_shows_the_selected_row_and_scrolls() {
  static const struct { int32_t selected, scroll; } kScrolled[] = {{0, 0}, {1, 32}, {20, 640}, {29, 838}};
  for (const auto &r : kScrolled) {
    start_dropdown("lv.dropdown(s, { options: O(30), value: " + std::to_string(r.selected) + " })");
    tap(dropdown());
    check_eq(("list: opened with row " + std::to_string(r.selected) + ", scrolled by").c_str(),
             lv_obj_get_scroll_y(list_of(dropdown())), r.scroll);
    end_dropdown();
  }

  start_dropdown("hear(lv.dropdown(s, { options: O(30) }))");
  tap(dropdown());
  jsvm_repl_line("heard = []");
  put_down(60, 150);
  slide(0, -10);
  lift();
  host_tick(800);
  check("list: a drag scrolls it", lv_obj_get_scroll_y(list_of(dropdown())) > 32);
  check("list: and leaves it open", lv_dropdown_is_open(dropdown()));
  check_heard("and is not heard", "");
  end_dropdown();
}

void a_dropdowns_list_is_on_the_screen() {
  // Not cut off by a parent that is smaller, nor moved when that is scrolled.
  start_dropdown(R"JS(
    const p = lv.obj(s, { w: 200, h: 60, pad: 0, border: 0 });
    globalThis.d = hear(lv.dropdown(p, { y: 300, options: O(3) }));
    globalThis.after = lv.label(p, { y: 600 });
  )JS");
  lv_obj_t *box = on_screen(0);
  lv_obj_scroll_to_y(box, 290, LV_ANIM_OFF);
  check("list: its parent is the screen", lv_obj_get_parent(list_of(dropdown())) == lv_screen_active());
  check_says("the box it is in has no more children for it", "[d.index(), after.index()]", "0,1");
  tap(dropdown());
  check_list_at("under a dropdown in a box that is scrolled", "0,46 130x110");
  lv_obj_scroll_to_y(box, 270, LV_ANIM_OFF);
  host_tick(50);
  check_eq("list: the box is scrolled on, and the dropdown with it", dropdown()->coords.y1, 30);
  check_list_at("but not the list", "0,46 130x110");
  jsvm_repl_line("d.set({ options: O(2) })");
  check_list_at("until it is given other options", "0,66 130x78");
  jsvm_repl_line("d.set({ x: 50 })");
  host_tick(50);
  check_list_at("and it stays when the dropdown is moved", "0,66 130x78");
  jsvm_repl_line("heard = []");
  put_down(180, 50);
  slide(0, -4);
  check("list: a finger that scrolls the box closes it", !lv_dropdown_is_open(dropdown()));
  check_heard("which is heard", "cancel0");
  end_dropdown();

  // On the screen itself the two move together.
  start_dropdown("lv.dropdown(s, { y: 30, options: O(2) }); lv.obj(s, { y: 600 })");
  tap(dropdown());
  lv_obj_scroll_to_y(lv_screen_active(), 20, LV_ANIM_OFF);
  host_tick(50);
  check_eq("list: the screen is scrolled, and the dropdown with it", dropdown()->coords.y1, 10);
  check_list_at("and so is the list", "0,46 130x78");
  end_dropdown();

  // It is one more child of the screen, right after a dropdown there, and last once opened.
  start_dropdown("globalThis.d = lv.dropdown(s, {}); globalThis.a = lv.label(s, {}); globalThis.b = lv.obj(s, { x: 200 });");
  check_says("counted before the widgets made after it", "[d, a, b].map(w => w.index())", "0,2,3");
  tap(dropdown());
  check_says("and after them once it has been open", "[d, a, b].map(w => w.index())", "0,1,2");
  end_dropdown();

  start_dropdown("const p = lv.obj(s, {}); lv.dropdown(p, {}); globalThis.a = lv.label(s, {});");
  check_says("counted for one in a box too", "a.index()", "2");
  end_dropdown();

  start_dropdown("globalThis.p = lv.obj(s, { h: 60 }); lv.dropdown(p, { options: O(3) });");
  tap(dropdown());
  check_eq("list: the screen has the box and the list", lv_obj_get_child_count(lv_screen_active()), 2);
  jsvm_repl_line("p.clean()");
  check_eq("list: which goes when the box is emptied", lv_obj_get_child_count(lv_screen_active()), 1);
  end_dropdown();
}

void a_dropdowns_list_is_over_what_was_there() {
  start_dropdown(R"JS(
    hear(lv.dropdown(s, { align: "top-right", options: O(4) }));
    hear(lv.button(s, { align: "top-right", y: 60, w: 130, h: 40 }), "early ");
  )JS");
  tap(dropdown());
  jsvm_repl_line("heard = []");
  tap(200, 80);
  check_heard("a button under it does not get the touch", "cancel1,change1");
  tap(dropdown());
  jsvm_repl_line("heard = []; hear(lv.button(s, { align: 'top-right', y: 60, w: 130, h: 40 }), 'late ')");
  host_tick(50);
  tap(200, 80);
  check_heard("but one made while it is open does", "late press,cancel1,late release,late click");

  // The firmware's corner button is in LVGL's top layer, 34 wide and 3 from the edges.
  static int home;
  home = 0;
  lv_obj_t *corner = lv_button_create(lv_layer_top());
  lv_obj_set_size(corner, 34, 34);
  lv_obj_align(corner, LV_ALIGN_BOTTOM_RIGHT, -3, -3);
  lv_obj_add_event_cb(corner, [](lv_event_t *) { home++; }, LV_EVENT_CLICKED, nullptr);
  tap(dropdown());
  jsvm_repl_line("heard = []");
  tap(300, middle_of_row(dropdown(), 3));
  check_eq("list: nor does it cover the corner button", home, 1);
  check_heard("which closes it", "cancel1");
  lv_obj_delete(corner);
  end_dropdown();
}

// The list without its corners, where what is behind it shows, and how round they are.
std::vector<uint16_t> list_look(lv_obj_t *dd) {
  host_tick(300);  // the theme fades some changes in
  lv_obj_invalidate(lv_screen_active());
  lv_refr_now(nullptr);
  const lv_area_t &a = list_of(dd)->coords;
  std::vector<uint16_t> out = {static_cast<uint16_t>(lv_obj_get_style_radius(list_of(dd), LV_PART_MAIN))};
  for (int32_t y = a.y1; y <= a.y2; y++)
    for (int32_t x = a.x1; x <= a.x2; x++)
      if ((y >= a.y1 + 8 && y <= a.y2 - 8) || (x >= a.x1 + 8 && x <= a.x2 - 8)) out.push_back(g_panel[y * kPanelW + x]);
  return out;
}

void a_dropdowns_list_has_a_look_of_its_own() {
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  const auto look = [](const std::string &before, const std::string &during = "") {
    start_dropdown("globalThis.p = lv.obj(s, { w: '100%', h: '100%', pad: 0, border: 0 });"
                   "globalThis.d = lv.dropdown(p, { options: O(3), value: 1 }); globalThis.s = s;" + before);
    tap(dropdown());
    jsvm_repl_line(during.c_str());
    const auto out = list_look(dropdown());
    end_dropdown();
    return out;
  };
  const auto plain = look("");
  for (const char *props : {"font: 28", "color: '#ff0000'", "bg: '#00ff00'", "radius: 0", "border: 5",
                            "borderColor: '#ff00ff'", "pad: 2", "text: 'x'", "scroll: false", "flex: 'row'"})
    for (const char *who : {"d", "p"}) {
      const std::string set = std::string(who) + ".set({ " + props + " })";
      check(("list: looks the same after " + set).c_str(), look(set) == plain);
      check(("list: and while it is open, after " + set).c_str(), look("", set) == plain);
    }
  for (const char *props : {"color: '#ff0000'", "bg: '#00ff00'"})
    check((std::string("list: looks the same on a screen with ") + props).c_str(),
          look(std::string("s.set({ ") + props + " })") == plain);
  check("list: a row that is selected can be told from the others", look("d.value(0)") != plain);
  start_dropdown("lv.dropdown(s, {})");
  check_eq("list: dark gray", rgb_of(lv_obj_get_style_bg_color(list_of(dropdown()), LV_PART_MAIN)), 0x282b30);
  check_eq("list: with light text", rgb_of(lv_obj_get_style_text_color(rows_of(dropdown()), LV_PART_MAIN)), 0xfafafa);
  end_dropdown();

  static const struct { int32_t font, row; } kFonts[] = {{14, 32}, {16, 34}, {20, 38}, {28, 46}, {40, 60}};
  for (const auto &f : kFonts) {
    const std::string name = "list: with the screen in font " + std::to_string(f.font);
    start_dropdown("s.set({ font: " + std::to_string(f.font) + " }); lv.dropdown(s, { options: O(30), font: 14 })");
    tap(dropdown());
    check_eq((name + ", a row is as high as").c_str(), row_height(dropdown()), f.row);
    check_eq((name + ", and the dropdown keeps its own").c_str(), lv_obj_get_height(dropdown()), 36);
    tap(20, middle_of_row(dropdown(), 1));
    check_eq((name + ", a tap picks the row it is on").c_str(), lv_dropdown_get_selected(dropdown()), 1);
    end_dropdown();
  }
}

void what_a_dropdown_raises_and_reads() {
  start_dropdown(R"JS(
    globalThis.d = hear(lv.dropdown(s, { options: O(3), value: 1 }));
    hear(lv.dropdown(s, { x: 180, options: O(3) }), "2nd ");
    hear(lv.button(s, { x: 200, y: 130, w: 60, h: 40 }), "button ");
  )JS");
  const auto open = [] {
    tap(dropdown());
    check("list: is open", lv_dropdown_is_open(dropdown()));
    jsvm_repl_line("heard = []");
  };
  put_down(60, 18);
  host_tick(600);
  check("list: does not open while the finger is down", !lv_dropdown_is_open(dropdown()));
  lift();
  check_heard("opens as it lifts", "press1,ready1,release1,click1");
  put_down(60, middle_of_row(dropdown(), 2));
  check_heard("a finger on a row is not heard", "");
  check_eq("list: nor is that row the value yet", lv_dropdown_get_selected(dropdown()), 1);
  check_says("which a script reads as well", "d.value()", "1");
  lift();
  check_heard("until it lifts", "cancel2,change2");
  open();
  tap(60, middle_of_row(dropdown(), 2));
  check_heard("the selected row again", "cancel2,change2");
  open();
  put_down(60, 18);
  check_heard("a finger on the dropdown", "press2");
  lift();
  check_heard("closes it as it lifts", "cancel2,release2,click2");
  open();
  put_down(230, 150);
  check("list: a finger elsewhere closes it as it comes down", !lv_dropdown_is_open(dropdown()));
  lift();
  check_heard("and the button there is pressed all the same", "button press,cancel2,button release,button click");
  open();
  tap(300, 100);
  check_heard("a touch on the empty screen", "cancel2");
  open();
  tap(dropdown(1));
  check_heard("a second dropdown", "2nd press0,cancel2,2nd ready0,2nd release0,2nd click0");
  check("list: only the second is open", !lv_dropdown_is_open(dropdown()) && lv_dropdown_is_open(dropdown(1)));
  end_dropdown();

  start_dropdown(R"JS(
    hear(lv.dropdown(s, { options: ["a"] }));
    lv.keyboard(s, {}).on("press", () => heard.push("key"));
  )JS");
  open();
  tap(200, 150);
  check_heard("a touch on a keyboard", "key");
  check("list: leaves it open", lv_dropdown_is_open(dropdown()));
  end_dropdown();
}

// It has no room to scroll in, so nothing takes the finger off the row.
void a_finger_that_slides_on_a_short_list_picks_where_it_lifts() {
  // From the first row of a list that is at 43 to 152 below a dropdown, or at 20 to 129 above
  // one, to where the finger lifts. A row of -1 is none.
  static const struct { const char *name, *place; int32_t x, y, row; } kSlides[] = {
      {"two rows down", "y: 7", 60, 120, 2},
      {"off its side", "y: 7", 260, 60, 0},
      {"to its first row of pixels", "y: 7", 60, 43, 0},
      {"to its last row of pixels", "y: 7", 60, 152, 2},
      {"a pixel above it", "y: 7", 60, 42, -1},
      {"a pixel below it", "y: 7", 60, 153, -1},
      {"back onto the dropdown", "y: 7", 60, 25, -1},
      {"to the top of the screen", "y: 7", 60, 0, -1},
      {"to the bottom of the screen", "y: 7", 60, 171, -1},
      {"off its side and above it", "y: 7", 260, 10, -1},
      {"to its first row of pixels", "y: 130", 60, 20, 0},
      {"to its last row of pixels", "y: 130", 60, 129, 2},
      {"back onto the dropdown", "y: 130", 60, 140, -1},
      {"to the top of the screen", "y: 130", 60, 0, -1}};
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  for (const auto &c : kSlides) {
    const std::string name = std::string("list: { ") + c.place + " }, a finger that slid " + c.name;
    start_dropdown(std::string("globalThis.d = hear(lv.dropdown(s, { options: O(3), value: 1, ") + c.place + " }))");
    tap(dropdown());
    jsvm_repl_line("heard = []");
    host_tick(300);
    const std::vector<uint16_t> untouched = g_panel;
    put_down(60, middle_of_row(dropdown(), 0));
    const auto marked = [] { return reinterpret_cast<lv_dropdown_t *>(dropdown())->pr_opt_id; };
    check_eq((name + ", has marked").c_str(), marked(), 0);
    g_finger_at = {c.x, c.y};
    host_tick(50);
    lift();
    check_eq((name + ", picks").c_str(), lv_dropdown_get_selected(dropdown()), c.row < 0 ? 1 : c.row);
    check_heard(name.substr(6) + ", is heard", c.row < 0 ? "" : c.row ? "cancel2,change2" : "cancel0,change0");
    check_eq((name + ", leaves it open").c_str(), lv_dropdown_is_open(dropdown()), c.row < 0);
    check((name + ", leaves no row marked").c_str(), marked() == 0xFFFF && !lv_obj_has_state(list_of(dropdown()), LV_STATE_PRESSED));
    if (c.row < 0) {
      host_tick(300);
      check((name + ", nor shows one").c_str(), g_panel == untouched);
      tap(60, middle_of_row(dropdown(), 2));
      check_heard(name.substr(6) + ", and a tap picks", "cancel2,change2");
    }
    end_dropdown();
  }

  // A page that scrolls takes the finger, and the list with it.
  start_dropdown("hear(lv.dropdown(s, { options: O(2) })); lv.obj(s, { y: 600 })");
  tap(dropdown());
  jsvm_repl_line("heard = []");
  put_down(60, 100);
  slide(0, -8);
  check("list: on a screen that scrolls, it scrolls that", lv_obj_get_scroll_y(lv_screen_active()) > 32);
  lift();
  check_heard("and picks nothing", "");
  check("list: and stays open", lv_dropdown_is_open(dropdown()));
  end_dropdown();
}

// An option wider than the screen is read by scrolling the list, which leaves the screen be.
void a_long_option_scrolls_the_list_and_not_the_screen() {
  start_dropdown("globalThis.d = hear(lv.dropdown(s, { align: 'top-right', options: ['a', 'x'.repeat(60)] }))");
  tap(dropdown());
  jsvm_repl_line("heard = []");
  const auto scrolled = [] { return lv_obj_get_scroll_x(list_of(dropdown())); };
  const auto drag_left = [] {
    put_down(300, 60);
    slide(-12, 0);
    lift();
    host_tick(800);
  };
  drag_left();
  check("list: a drag brings the rest of a long option into view", scrolled() > 32);
  drag_left();
  drag_left();
  check_eq("list: up to its end", lv_obj_get_scroll_right(list_of(dropdown())), 0);
  check_eq("list: and the screen stays where it is", lv_obj_get_scroll_x(lv_screen_active()), 0);
  check_heard("and is not heard", "");
  jsvm_repl_line("d.set({ options: ['a', 'y'.repeat(60)] })");
  host_tick(50);
  check("list: it stays there with other options as long", scrolled() > 32);
  jsvm_repl_line("d.set({ options: ['a', 'b'] })");
  host_tick(50);
  check_eq("list: but not with short ones", scrolled(), 0);
  jsvm_repl_line("d.set({ options: ['a', 'x'.repeat(60)] })");
  host_tick(50);
  drag_left();
  tap(100, middle_of_row(dropdown(), 1));
  check_heard("a row picked while it is scrolled", "cancel1,change1");
  tap(dropdown());
  check_eq("list: opened again, it starts with the beginning of its options", scrolled(), 0);
  check_list_at("and is as wide as it was", "0,36 320x78");
  end_dropdown();
}

// Padding of the screen counts as past the end of what it shows, and a list reaches into it.
void a_list_that_closes_leaves_the_screen_as_it_was() {
  static const struct { const char *name, *js; } kWays[] = {
      {"a row is picked", nullptr}, {"it is disabled", "d.set({ disabled: true })"}, {"it is deleted", "d.delete()"},
      {"a script closes it", "d.close()"}, {"it is hidden", "d.set({ hidden: true })"}};
  for (const auto &c : kWays) {
    start_dropdown("s.set({ pad: 10 }); globalThis.d = lv.dropdown(s, { y: 10, options: O(3) })");
    tap(dropdown());
    put_down(60, 130);
    slide(0, -8);
    lift();
    host_tick(500);
    const std::string name = std::string("list: in the padding, ") + c.name;
    check((name + ", after it was dragged").c_str(), lv_obj_get_scroll_y(lv_screen_active()) > 0);
    if (c.js) jsvm_repl_line(c.js);
    else tap(60, middle_of_row(dropdown(), 1));
    host_tick(50);
    check_eq((name + ", and the screen is back").c_str(), lv_obj_get_scroll_y(lv_screen_active()), 0);
    end_dropdown();
  }

  // One that a person has scrolled stays there.
  start_dropdown("lv.dropdown(s, { y: 100, options: O(2) }); lv.obj(s, { y: 600 })");
  lv_obj_scroll_to_y(lv_screen_active(), 60, LV_ANIM_OFF);
  tap(dropdown());
  tap(60, middle_of_row(dropdown(), 1));
  host_tick(50);
  check_eq("list: a screen with more below stays where it is scrolled", lv_obj_get_scroll_y(lv_screen_active()), 60);
  end_dropdown();
}

// A list that is on the screen while its dropdown is not could still be picked from.
void a_dropdown_out_of_sight_has_no_list() {
  // `now` is whether the list has closed when the call returns, or only after the pass.
  static const struct { const char *name, *js; bool now; } kWays[] = {
      {"the dropdown hidden", "d.set({ hidden: true })", true},
      {"its page hidden", "p.set({ hidden: true })", true},
      {"the tabview hidden", "t.set({ hidden: true })", true},
      {"the dropdown hidden and shown again", "d.set({ hidden: true }).set({ hidden: false })", true},
      {"another tab shown", "t.value(1)", true},
      {"another tab shown by .set()", "t.set({ value: 2 })", true},
      {"a tab that was waited for", "t.value(3); t.addTab('d')", true},
      {"its page moved to another tab", "p.index(2)", true},
      {"the dropdown moved out of its page", "d.set({ x: 400 })", false},
      {"the dropdown pushed out by what is moved above it", "p.set({ flex: 'column' }); lv.obj(p, { h: 400 }).index(0)", true},
      {"the dropdown pushed out by what grows above it", "p.set({ flex: 'column' }); globalThis.o = lv.obj(p, { h: 10 }).index(0); o.set({ h: 400 })", false},
      {"its page cut to nothing", "t.set({ h: 30 })", false},
  };
  for (const auto &c : kWays) {
    for (const bool by_script : {false, true}) {
      start_dropdown(R"JS(
        globalThis.t = lv.tabview(s, { bar: 30 });
        globalThis.p = t.addTab("a");
        for (const n of ["b", "c"]) t.addTab(n);
        globalThis.d = hear(lv.dropdown(p, { options: O(3) }));
      )JS");
      if (by_script) jsvm_repl_line("d.open()");
      else tap(dropdown());
      host_tick(50);
      const std::string name = std::string(c.name) + (by_script ? ", opened by the script" : "");
      const int32_t x = list_of(dropdown())->coords.x1 + 20, y = middle_of_row(dropdown(), 1);
      check(("list: open, before " + name).c_str(), lv_obj_is_visible(list_of(dropdown())));
      jsvm_repl_line("heard = []");
      jsvm_repl_line(c.js);
      check_says(name + ", is closed " + (c.now ? "at once" : "after the pass"), "d.isOpen()", c.now ? "false" : "true");
      host_settle();
      check_says(name + ", is closed", "d.isOpen()", "false");
      check(("list: " + name + ", is off the screen").c_str(), !lv_obj_is_visible(list_of(dropdown())));
      host_tick(300);
      tap(x, y);
      check_says(name + ", and there is nothing to pick from or to hear", "[d.value(), heard.filter(e => /ready|cancel|change/.test(e))]", "0,");
      end_dropdown();
    }
  }

  // A tab that goes leaves the tabview on its own page or on another.
  for (const bool own : {false, true}) {
    start_dropdown(R"JS(
      globalThis.t = lv.tabview(s, { bar: 30 });
      globalThis.a = t.addTab("a");
      globalThis.p = t.addTab("b");
      globalThis.d = lv.dropdown(p, { options: O(3) });
      t.value(1);
      d.open();
    )JS");
    check_says("open on the second tab", "d.isOpen()", "true");
    jsvm_repl_line(own ? "p.index(0); d.open(); globalThis.was = d.isOpen(); t.value(0); d.open(); a.delete()" : "a.delete()");
    check_says(own ? "and after another tab has gone" : "and when the first has gone", "[d.isOpen(), t.value()]", "true,0");
    end_dropdown();
  }

  start_dropdown("globalThis.d = lv.dropdown(s, { options: O(3) }).open(); s.set({ hidden: true }); globalThis.was = d.isOpen(); d.open()");
  check_says("open still, since the screen cannot be hidden", "[was, d.isOpen()]", "true,true");
  end_dropdown();

  // On the screen itself, which a person scrolls to see the rest of a list, the two move together.
  for (const bool moved : {false, true}) {
    start_dropdown("globalThis.d = lv.dropdown(s, { y: 20, options: O(3) }).open(); lv.obj(s, { y: 600 })");
    host_tick(50);
    lv_obj_scroll_to_y(lv_screen_active(), 70, LV_ANIM_OFF);
    host_tick(50);
    check_says("open when the screen is scrolled past the dropdown", "d.isOpen()", "true");
    check_list_at("and the list with it", "0,-14 130x110");
    if (moved) jsvm_repl_line("d.set({ y: 300 })");
    host_tick(50);
    check_says("and only closed when that is moved", "d.isOpen()", moved ? "false" : "true");
    jsvm_repl_line("d.close().set({ y: 20 }).open()");
    check_says("but not opened there", "d.isOpen()", "false");
    end_dropdown();
  }

  // New options fit the list again, which is no new opening: it stays where the screen took it.
  for (const char *js : {"d.set({ options: O(4) })", "d.set({ options: O(3) })", "d.set({ bg: 'ff0000' })"}) {
    start_dropdown("globalThis.d = lv.dropdown(s, { y: 20, options: O(3) }).open(); lv.obj(s, { y: 600 })");
    host_tick(50);
    lv_obj_scroll_to_y(lv_screen_active(), 70, LV_ANIM_OFF);
    host_tick(50);
    jsvm_repl_line(js);
    host_tick(50);
    check_says(std::string("open on a screen scrolled past the dropdown, after ") + js, "d.isOpen()", "true");
    end_dropdown();
  }

  start_dropdown("globalThis.d = lv.dropdown(s, { y: 300, options: O(3) }); lv.obj(s, { y: 600 })");
  lv_obj_scroll_to_y(lv_screen_active(), 290, LV_ANIM_OFF);
  tap(dropdown());
  host_tick(50);
  check_says("open on a screen that was scrolled before", "d.isOpen()", "true");
  jsvm_repl_line("d.set({ y: 0 })");
  host_tick(50);
  check_says("and closed when the dropdown is moved up out of view", "d.isOpen()", "false");
  end_dropdown();

  // What leaves some of the dropdown in view leaves the list too.
  for (const char *js : {"d.set({ y: -20 })", "d.set({ x: 250 })", "d.set({ hidden: false })", "d.set({ clickable: false })",
                         "lv.obj(lv.screen(), { w: '100%', h: '100%' })", "t.value(0)", "t.addTab('d')", "lv.label(p, { hidden: true })"}) {
    start_dropdown(R"JS(
      globalThis.t = lv.tabview(s, { bar: 30 });
      globalThis.p = t.addTab("a").set({ pad: 0 });
      t.addTab("b");
      globalThis.d = hear(lv.dropdown(p, { options: O(3) })).open();
    )JS");
    host_tick(50);
    jsvm_repl_line(js);
    host_tick(300);
    check_says(std::string("still open after ") + js, "[d.isOpen(), heard]", "true,");
    end_dropdown();
  }
}

// What a script's .open() and .close() do, and that a list which it has opened is a person's
// to use like any other.
void a_script_opens_and_closes_a_list() {
  const char *const kTwo = R"JS(
    globalThis.d = hear(lv.dropdown(s, { options: O(30), value: 20 }));
    globalThis.e = hear(lv.dropdown(s, { x: 180, options: O(3) }), "2nd ");
    globalThis.b = hear(lv.button(s, { x: 200, y: 130, w: 60, h: 40 }), "button ");
  )JS";
  const auto start = [&](const char *more) {
    start_dropdown(std::string(kTwo) + more);
    host_tick(50);
  };
  start("globalThis.said = [d.isOpen(), d.open() === d, d.isOpen(), d.close() === d, d.isOpen(), d.close() === d, d.isOpen()];");
  check_says("open and closed in one go", "said", "false,true,true,true,false,true,false");
  check_heard("none of which is heard", "");
  check("list: and it is off the screen", !lv_obj_is_visible(list_of(dropdown())));

  const auto scrolled = [] { return lv_obj_get_scroll_y(list_of(dropdown())); };
  jsvm_repl_line("d.open()");
  check_eq("list: it opens with the selected row at its top", scrolled(), 640);
  lv_obj_scroll_to_y(list_of(dropdown()), 100, LV_ANIM_OFF);
  jsvm_repl_line("d.open()");
  check_eq("list: and when it is open already it stays where it is scrolled", scrolled(), 100);
  tap(60, middle_of_row(dropdown(), 4));
  check_heard("a person picks a row of it", "cancel4,change4");
  jsvm_repl_line("d.open()");
  host_tick(50);
  tap(300, 100);
  check_heard("or touches the screen beside it", "cancel4");
  check("list: which closes it", !lv_dropdown_is_open(dropdown()));
  jsvm_repl_line("d.open()");
  host_tick(50);
  tap(230, 150);
  check_heard("or a button", "button press,cancel4,button release,button click");
  jsvm_repl_line("d.open()");
  tap(dropdown());
  check_heard("or the dropdown", "press4,cancel4,release4,click4");
  jsvm_repl_line("d.open()");
  tap(dropdown(1));
  check_heard("or another one", "2nd press0,cancel4,2nd ready0,2nd release0,2nd click0");
  jsvm_repl_line("d.open()");
  check("list: there is one open at a time", lv_dropdown_is_open(dropdown()) && !lv_dropdown_is_open(dropdown(1)));
  check_heard("and the other closes unheard", "");
  host_tick(50);
  tap(300, 100);
  check_heard("nor is the one that opened heard until a touch closes it", "cancel4");
  jsvm_repl_line("e.open(); d.open()");
  host_tick(50);
  jsvm_repl_line("d.close()");
  tap(300, 100);
  check_heard("and not at all if the script does", "");
  end_dropdown();

  // The focus goes from what had it to the dropdown.
  start("globalThis.field = lv.textarea(s, { x: 180, y: 50, w: 100, h: 40 });");
  lv_obj_t *field = on_screen(-1);
  tap(230, 70);
  check("list: a field that was tapped has the focus", lv_obj_has_state(field, LV_STATE_FOCUSED));
  jsvm_repl_line("d.open()");
  host_tick(50);
  check("list: and loses it to a dropdown that is opened", !lv_obj_has_state(field, LV_STATE_FOCUSED));
  end_dropdown();

  // Where a person could not open it, nor does a script. It opens as soon as they could.
  static const struct { const char *name, *off, *on; } kNot[] = {
      {"disabled", "d.set({ disabled: true })", "d.set({ disabled: false })"},
      {"hidden", "d.set({ hidden: true })", "d.set({ hidden: false })"},
      {"in something hidden", "p.set({ hidden: true })", "p.set({ hidden: false })"},
      {"on another tab", "t.value(1)", "t.value(0)"},
      {"out of view", "d.set({ y: 500 })", "d.set({ y: 0 })"},
      {"of no size", "d.set({ w: 0, h: 0, pad: 0, border: 0 })", "d.set({ w: 50, h: 20 })"},
  };
  for (const auto &c : kNot) {
    start_dropdown(std::string(R"JS(
      globalThis.t = lv.tabview(s, { bar: 30 });
      globalThis.p = t.addTab("a");
      t.addTab("b");
      globalThis.d = hear(lv.dropdown(p, { options: O(3) }));
    )JS") + c.off + "; d.open(); globalThis.was = d.isOpen(); " + c.on + "; globalThis.then = d.isOpen(); d.open();");
    check_says(std::string("a dropdown ") + c.name + " does not open", "[was, then, d.isOpen(), heard]", "false,false,true,");
    end_dropdown();
  }

  start_dropdown("globalThis.d = lv.dropdown(s, { options: [] }).open(); globalThis.l = lv.label(s);");
  check_says("one with no options has one empty row", "d.isOpen()", "true");
  check_list_at("like one that is tapped", "0,36 130x46");
  check_says("nor is it for any other kind",
             "['open', 'close', 'isOpen'].map(m => { try { l[m](); return 'ok'; } catch (e) { return e.name + ' ' + e.message; } }).join('/')",
             "TypeError open() only works on lv.dropdown widgets/TypeError close() only works on lv.dropdown widgets/"
             "TypeError isOpen() only works on lv.dropdown widgets");
  jsvm_repl_line("d.open().delete()");
  host_tick(50);
  check_says("a deleted one throws", "(() => { try { d.isOpen(); } catch (e) { return e.message; } })()", "widget has been deleted");
  end_dropdown();
}

// From every handler and from a timer, with the finger that got it there still down or just up.
void a_list_is_opened_and_closed_under_a_finger() {
  const auto start = [](const std::string &more) {
    start_dropdown(R"JS(
      globalThis.d = hear(lv.dropdown(s, { options: O(30), value: 2 }));
      globalThis.b = lv.button(s, { x: 200, y: 130, w: 60, h: 40 });
      globalThis.e = lv.dropdown(s, { x: 180, options: O(3) });
      const once = (w, event, fn) => { let ran = false; w.on(event, () => { if (!ran) { ran = true; fn(); } }); };
      const soon = fn => lv.timer(100, fn, { once: true });
    )JS" + more);
    host_tick(20);
  };
  // `heard` of the dropdown from one tap of 600 ms, and whether its list is open after that.
  static const struct { const char *name, *js; bool open_before, on_button; const char *heard; bool open; } kTaps[] = {
      {"opened by its own press", "once(d, 'press', () => d.open())", false, false, "press2,release2", true},
      {"opened by its own long press", "once(d, 'longpress', () => d.open())", false, false, "press2,release2", true},
      {"opened by a timer under the finger", "soon(() => d.open())", false, false, "press2,release2", true},
      {"opened by its own click", "once(d, 'click', () => d.close().open())", false, false, "press2,ready2,release2,click2", true},
      {"closed by its own ready", "once(d, 'ready', () => d.close())", false, false, "press2,ready2,release2,click2", false},
      {"closed by its own release", "once(d, 'release', () => d.close())", false, false, "press2,ready2,release2,click2", false},
      {"closed by its own press", "once(d, 'press', () => d.close())", true, false, "press2,release2", false},
      {"closed by a timer under the finger", "soon(() => d.close())", true, false, "press2,release2", false},
      {"opened again by its own cancel", "once(d, 'cancel', () => d.open())", true, false, "press2,cancel2,release2,click2", true},
      {"opened by a button's press", "once(b, 'press', () => d.open())", false, true, "", true},
      {"opened by a button's long press", "once(b, 'longpress', () => d.open())", false, true, "", true},
      {"opened by a button's release", "once(b, 'release', () => d.open())", false, true, "", true},
      {"opened by a button's click", "once(b, 'click', () => d.open())", false, true, "", true},
      {"opened again when a touch closes it", "once(d, 'cancel', () => d.open())", true, true, "cancel2", true},
  };
  for (const auto &c : kTaps) {
    start(c.js);
    if (c.open_before) jsvm_repl_line("d.open()");
    host_tick(20);
    if (c.on_button) put_down(230, 150);
    else put_down(60, 18);
    host_tick(600);
    lift();
    const std::string name = std::string(c.name);
    check_heard(name, c.heard);
    check(("list: " + name + ", then " + (c.open ? "open" : "closed")).c_str(), lv_dropdown_is_open(dropdown()) == c.open);
    host_tick(500);
    if (c.open) {
      tap(300, 100);
      check_heard(name + ", and a touch beside it closes it", "cancel2");
      check(("list: " + name + ", which it does").c_str(), !lv_dropdown_is_open(dropdown()));
    }
    tap(dropdown());
    check_heard(name + ", and a tap is heard as ever", "press2,ready2,release2,click2");
    end_dropdown();
  }

  // The same from a button, on a dropdown that was the last thing the finger was on: LVGL takes
  // the focus from that after a "press", which would close the list that the handler has opened.
  for (const bool by_script : {false, true}) {
    for (const char *event : {"press", "longpress", "release", "click"}) {
      start(std::string("once(b, '") + event + "', () => d.open())");
      if (by_script) jsvm_repl_line("d.open()");
      else tap(dropdown());
      host_tick(50);
      tap(60, middle_of_row(dropdown(), 4));
      const std::string name = std::string("opened by a button's ") + event + " after a pick from a list that " + (by_script ? "a script" : "a person") + " opened";
      check_says(name + ", which was one", "[d.value(), d.isOpen()]", "4,false");
      jsvm_repl_line("heard = []");
      put_down(230, 150);
      host_tick(600);
      lift();
      check_heard(name, "");
      check(("list: " + name + ", then open").c_str(), lv_dropdown_is_open(dropdown()));
      host_tick(500);
      tap(300, 100);
      check_heard(name + ", and a touch beside it closes it", "cancel4");
      end_dropdown();
    }
  }

  // A finger on a row.
  for (const char *js : {"d.close()", "d.close().open()", "e.open()", "d.set({ hidden: true })"}) {
    start("d.open()");
    put_down(60, middle_of_row(dropdown(), 3));
    jsvm_repl_line((std::string("soon(() => ") + js + ")").c_str());
    host_tick(200);
    lift();
    check_says(std::string("a finger on a row picks nothing after ") + js, "[d.value(), heard]", "2,");
    check_says(std::string("and the list is as it was left by ") + js, "d.isOpen()", strstr(js, "d.close().open()") ? "true" : "false");
    end_dropdown();
  }

  // A row that is picked closes the list first, and its "change" comes whatever that does.
  for (const char *event : {"cancel", "change"}) {
    start(std::string("once(d, '") + event + "', () => d.open()); d.open()");
    tap(60, middle_of_row(dropdown(), 3));
    check_heard(std::string("a pick whose ") + event + " opens the list again", "cancel3,change3");
    check("list: and it is open", lv_dropdown_is_open(dropdown()));
    tap(60, middle_of_row(dropdown(), 4));
    check_heard("for the next pick", "cancel4,change4");
    end_dropdown();
  }

  // The first one comes back while a finger is on its way to open the second.
  start("once(d, 'cancel', () => d.open()); d.open(); hear(e, '2nd ')");
  host_tick(20);
  tap(dropdown(1));
  check_heard("a second dropdown is tapped, and the first opened again meanwhile", "2nd press0,cancel2,2nd ready0,2nd release0,2nd click0");
  check("list: the second is open alone", !lv_dropdown_is_open(dropdown()) && lv_dropdown_is_open(dropdown(1)));
  tap(20, 150);
  check_heard("until a touch", "2nd cancel0");
  end_dropdown();

  // One that a finger has thrown would scroll on in the list that is opened next.
  start("d.open()");
  put_down(60, 150);
  slide(0, -8);
  lift();
  const int32_t thrown = lv_obj_get_scroll_y(list_of(dropdown()));
  host_tick(20);
  check("list: it was thrown", lv_obj_get_scroll_y(list_of(dropdown())) != thrown);
  jsvm_repl_line("d.close().open()");
  host_tick(600);
  check_eq("list: a thrown one that is opened again is at the selected row", lv_obj_get_scroll_y(list_of(dropdown())), 64);
  end_dropdown();

  // The dropdown takes the focus from what the finger is on, which goes on with it all the same.
  int32_t rows[2];
  for (const bool opens : {false, true}) {
    start("globalThis.r = lv.roller(s, { x: 200, y: 40, options: O(20), value: 5 })");
    lv_obj_t *roller = on_screen(-1);
    put_down(roller->coords.x1 + 20, (roller->coords.y1 + roller->coords.y2) / 2);
    slide(0, -6);
    if (opens) jsvm_repl_line("d.open()");
    slide(0, -2);
    host_tick(300);
    lift();
    host_tick(800);
    rows[opens] = lv_roller_get_selected(roller);
    if (!opens) end_dropdown();
  }
  check("list: a finger turns a roller", rows[0] > 6);
  check_eq("list: and as far while a list opens", rows[1], rows[0]);
  end_dropdown();
}

// The runtime puts its widgets in the order of the tree with .index(), among which the list is.
void a_render_leaves_an_open_list_on_top() {
  start_dropdown("");
  jsvm_repl_line((read_file(UI_RUNTIME_PATH) + R"JS(
    globalThis.tree = more => UI.h(UI.Fragment, null,
      more && UI.h("label", { key: "l", y: 140 }),
      UI.h("dropdown", { key: "d", options: ["a", "b", "c"], onChange: e => heard.push(e.value) }),
      more && UI.h("obj", { key: "o", w: 200, h: 100 }),
      UI.h("dropdown", { key: "e", x: 200 }));
    globalThis.root = UI.render(tree(false));
  )JS").c_str());
  tap(dropdown());
  jsvm_repl_line("root.update(tree(true))");
  host_tick(50);
  check("list: a render that adds widgets leaves it open", lv_dropdown_is_open(dropdown()));
  check("list: the widgets are in the order of the tree",
        lv_obj_check_type(on_screen(0), &lv_label_class) && on_screen(1) == dropdown() &&
            lv_obj_check_type(on_screen(2), &lv_obj_class) && on_screen(3) == dropdown(1));
  check("list: and it is over them", on_screen(-1) == list_of(dropdown()));
  tap(60, middle_of_row(dropdown(), 1));
  check_heard("so a row of it can be picked", "1");
  end_dropdown();
}

void a_dropdowns_list_is_as_the_docs_say() {
  lv_indev_t *finger = lv_indev_create();
  lv_indev_set_type(finger, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(finger, [](lv_indev_t *, lv_indev_data_t *d) {
    d->point = g_finger_at;
    d->state = g_finger_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
  });
  a_dropdowns_list_opens_where_there_is_room();
  a_dropdowns_list_shows_the_selected_row_and_scrolls();
  a_dropdowns_list_is_on_the_screen();
  a_dropdowns_list_is_over_what_was_there();
  a_dropdowns_list_has_a_look_of_its_own();
  what_a_dropdown_raises_and_reads();
  a_finger_that_slides_on_a_short_list_picks_where_it_lifts();
  a_long_option_scrolls_the_list_and_not_the_screen();
  a_list_that_closes_leaves_the_screen_as_it_was();
  a_dropdown_out_of_sight_has_no_list();
  a_script_opens_and_closes_a_list();
  a_list_is_opened_and_closed_under_a_finger();
  a_render_leaves_an_open_list_on_top();
  lv_indev_delete(finger);
}

}  // namespace

int main() {
  host_lvgl_begin();

  options_and_value_in_one_call();
  on_off_values_are_booleans();
  colour_parsing();
  props_may_be_missing();
  size_parsing();
  text_round_trips();
  set_text_reaches_the_label();
  a_row_grows_with_its_text();
  ranges_clamp();
  a_range_may_go_down();
  a_value_past_32_bits_is_the_nearest_in_them();
  a_value_that_is_not_given_is_0_or_the_nearest_to_it();
  props_are_read_in_one_order();
  arguments_are_taken_as_the_rows_say();
  unknown_props_are_ignored();
  alignment_names_are_accepted();
  an_led_keeps_value_and_brightness_apart();
  an_arc_takes_its_knob_off_and_puts_it_back();
  an_arc_without_a_value_is_drawn_empty();
  an_arcs_angles_are_within_a_turn_or_two();
  an_arcs_rotation_is_within_a_turn_or_two();
  an_arc_is_drawn_at_lvgls_mark_for_no_value();
  an_arcs_knob_and_clickable_are_separate();
  a_part_is_drawn_in_its_color();
  a_switch_that_is_turning_on_takes_a_color();
  a_part_given_back_to_the_theme_has_no_style_left();
  a_background_of_none_has_no_color();
  an_arcs_width_is_held_to_what_can_be_drawn();
  gap_and_opacity_are_held_to_what_can_be_drawn();
  edges_and_corners_are_held_to_what_can_be_drawn();
  a_gap_is_between_children();
  an_opacity_goes_for_what_is_inside();
  text_is_aligned_inside_a_label();
  digits_can_have_one_width();
  fixed_digits_go_with_the_font();
  a_text_can_be_measured();
  a_row_can_have_columns();
  the_examples_in_the_docs_stand_still_and_line_up();
  the_runtime_gives_a_row_its_columns();
  a_label_does_what_its_long_mode_says();
  a_box_is_plain();
  a_card_is_as_the_docs_say();
  an_obj_can_be_made_as_plain();
  a_screen_with_no_background_is_white();
  a_disabled_widget_is_grayer();
  a_disabled_widget_is_the_scripts_to_set();
  every_maker_starts_as_the_table_says();
  every_maker_has_the_size_the_table_says();
  what_a_size_follows();
  a_prop_can_be_set_and_set_back();
  a_place_keeps_what_is_not_given();
  a_render_that_changes_one_part_of_a_place_keeps_the_rest();
  one_line_and_h_are_separate();
  the_runtime_puts_back_what_a_widget_was_made_with();
  the_runtime_lays_out_by_flex_align_alone();
  the_runtime_lays_out_by_flex_alone();
  wrong_kind_method_throws();
  derived_makers_are_the_known_ones();
  rows_and_pages_are_of_the_known_classes();
  a_picker_keeps_what_is_selected();
  a_new_picker_starts_on_the_first_option();
  a_rollers_mode_is_remembered();
  a_rollers_rows_are_held_to_what_makes_a_height();
  every_symbol_is_in_every_font();
  a_charts_points_are_held_to_what_fits();
  a_chart_given_other_points_keeps_its_newest_values();
  a_pushed_value_past_32_bits_is_the_nearest_in_them();
  a_wide_chart_that_no_binding_makes_can_be_drawn();
  a_charts_line_is_in_place_however_wide_its_range();
  a_dropdowns_list_is_as_the_docs_say();

  const int rc = report("test_props");
  host_lvgl_end();
  return rc;
}
