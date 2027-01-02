// test_degenerate.cpp — widgets with no size, no range, and nothing in them.
//
// LVGL divides by sizes and ranges in many places, and most of them ask first whether
// that is zero. An integer division by zero resets the board, and one prop from a script
// is enough to get there. So every kind of widget is put into every state here that
// leaves it nothing to divide by, in each way that a script can, and is then laid out,
// drawn, touched and deleted. UBSan ends the suite at the first division by zero, and
// ASan where a size that is negative makes LVGL write past a buffer. The case that was
// running is the last RUN line.
//
// The last part is about an arc with plenty of room: what a finger does to it, and where
// it is drawn, as docs/binding-api.md describes them.

#include <lvgl.h>
#include <lvgl_private.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <vector>

#include "host_test.h"

using namespace host_test;

namespace {

// ---- a finger ---------------------------------------------------------------

lv_point_t g_at;
bool g_down;
lv_indev_t *g_finger;

void make_finger() {
  g_finger = lv_indev_create();
  lv_indev_set_type(g_finger, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(g_finger, [](lv_indev_t *, lv_indev_data_t *d) {
    d->point = g_at;
    d->state = g_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
  });
}

void put_down(int32_t x, int32_t y) {
  g_at = {x, y};
  g_down = true;
  host_tick(40);
}

void move_by(int32_t dx, int32_t dy) {
  for (int i = 0; i < 3; i++) {
    g_at.x += dx;
    g_at.y += dy;
    host_tick(35);
  }
}

void lift() {
  g_down = false;
  host_tick(40);
}

void draw_a_frame() {
  lv_obj_invalidate(lv_screen_active());
  lv_refr_now(nullptr);
}

std::string js_value(const std::string &expr) {
  const size_t mark = host_serial_mark();
  jsvm_repl_line(("console.log('js=' + (" + expr + "))").c_str());
  const std::string got = host_serial_since(mark);
  const size_t at = got.find("js=");
  return at == std::string::npos ? "(threw)" : got.substr(at + 3, got.find('\n', at) - at - 3);
}

void check_same(const std::string &name, const std::string &got, const std::string &want) {
  if (got == want) ok(name.c_str());
  else bad(name.c_str(), "got " + got + ", want " + want);
}

void check_js_is(const std::string &name, const char *expr, const char *want) { check_same(name, js_value(expr), want); }

// ---- the matrix -------------------------------------------------------------

// Each kind with the props it is made with, and goes back to at the end. `w` is what the
// props go on. A tabview shows its second tab, which it is to stay on until it is touched.
struct Kind { const char *tag, *make, *props; };
const Kind kKinds[] = {
    {"obj", "lv.obj(box, P)", "w: 200, h: 80"},
    {"button", "lv.button(box, P)", "w: 200, h: 80, text: 'b'"},
    {"label", "lv.label(box, P)", "w: 200, h: 80, text: 'some words to wrap', clickable: true"},
    {"slider", "lv.slider(box, P)", "w: 200, h: 30, range: [0, 100], value: 30"},
    {"slider, upright", "lv.slider(box, P)", "w: 30, h: 100, range: [0, 100], value: 30"},
    {"switch", "lv.switch(box, P)", "w: 100, h: 50"},
    {"arc", "lv.arc(box, P)", "w: 110, h: 110, range: [0, 100], angles: [135, 45], value: 30"},
    {"list", "lv.list(box, P)", "w: 200, h: 80"},
    {"chart", "lv.chart(box, P)", "w: 200, h: 80, range: [0, 100], points: 10, divs: [3, 5]"},
    {"tabview", "lv.tabview(box, P)", "w: 300, h: 110, bar: 30"},
    {"textarea", "lv.textarea(box, P)", "w: 200, h: 40, value: 'ab', maxLength: 0"},
    {"keyboard", "lv.keyboard(box, P)", "w: '100%', h: 110"},
    {"bar", "lv.bar(box, P)", "w: 200, h: 30, range: [0, 100], value: 30, clickable: true"},
    {"checkbox", "lv.checkbox(box, P)", "w: 150, h: 40, text: 'pick me'"},
    {"roller", "lv.roller(box, P)", "w: 100, options: ['a', 'b', 'c', 'd'], visibleRows: 3, value: 1"},
    {"dropdown", "lv.dropdown(box, P)", "w: 120, h: 40, options: ['a', 'b', 'c', 'd'], value: 1"},
    {"spinner", "lv.spinner(box, P)", "w: 80, h: 80, duration: 1000, sweep: 60, clickable: true"},
    {"led", "lv.led(box, P)", "w: 80, h: 80, clickable: true"},
    {"box", "lv.box(box, P)", "w: 200, h: 80, clickable: true"},
    {"list row", "lv.list(box, { w: 200, h: 100 }).add('row').set(P)", "w: 150, h: 40"},
    {"tab page", "lv.tabview(box, { w: 300, h: 110 }).addTab('tab').set(P)", "w: '100%', h: '100%'"},
};

// The props that take something away: from the box the widget is in, and from the widget
// itself. `only` is the tag it is for, or null for all.
struct State { const char *only, *box, *props; };
const State kStates[] = {
    {nullptr, "", "w: 0"}, {nullptr, "", "h: 0"}, {nullptr, "", "w: 0, h: 0"},
    {nullptr, "", "w: 1, h: 1"}, {nullptr, "", "w: -7, h: -7"},
    {nullptr, "", "w: '0%', h: '0%'"}, {nullptr, "", "w: 'content', h: 'content'"},
    // No room inside: exactly none, and less than that.
    {nullptr, "", "w: 60, h: 60, pad: 30, border: 0"}, {nullptr, "", "w: 60, h: 100, pad: 50, border: 0"},
    {nullptr, "", "w: 100, h: 60, pad: 30, border: 0"}, {nullptr, "", "w: 60, h: 60, pad: 31, border: 0"},
    // On one side alone, each way round.
    {nullptr, "", "w: 60, h: 160, pad: 30, border: 0"}, {nullptr, "", "w: 60, h: 160, pad: 40, border: 0"},
    {nullptr, "", "w: 160, h: 60, pad: 30, border: 0"}, {nullptr, "", "w: 160, h: 60, pad: 40, border: 0"},
    {nullptr, "", "w: 60, h: 60, pad: 200"}, {nullptr, "", "w: 60, h: 60, border: 40"},
    // Nothing about the widget itself says so.
    {nullptr, "w: 0", "w: '100%', h: '100%'"}, {nullptr, "h: 0", "w: '100%', h: '100%'"},
    {nullptr, "w: 0, h: 0", "w: '50%', h: '50%'"}, {nullptr, "pad: 200", "w: '100%', h: '100%'"},
    {nullptr, "w: 'content', h: 'content'", "w: '100%', h: '100%'"},
    {nullptr, "w: 0, flex: 'row', flexAlign: ['evenly', 'center']", "w: '100%', h: 40"},
    {nullptr, "hidden: true", "w: 0, h: 0"},
    {nullptr, "", "hidden: true, w: 0"},
    // Room between children that there are none of, or that do not fit.
    {nullptr, "", "flex: 'row', gap: 2147483647"}, {nullptr, "", "flex: 'column-wrap', gap: -2147483648, w: 0, h: 0"},
    {nullptr, "", "flex: 'row-wrap', gap: 1e9, w: 60, h: 'content'"},
    {nullptr, "", "opacity: 0"}, {nullptr, "", "opacity: 1e300, w: 0"}, {nullptr, "", "opacity: 0.01, bg: 'none'"},
    {nullptr, "", "textAlign: 'right', w: 1, h: 1"}, {nullptr, "", "disabled: true, w: 0, h: 0"},
    // Round corners larger than LVGL can cut: 922 is the first radius that it writes past its
    // buffer for. Not every one from there on is bad, so these are picked. The range
    // fills a bar, which LVGL otherwise draws in a buffer as large as the filled part.
    {nullptr, "", "w: 1844, h: 1844, range: [0, 1], radius: 32767, border: 0, bg: '#204060'"}, {nullptr, "", "w: 1844, h: 1844, range: [0, 1], radius: 922, border: 9"},
    {nullptr, "", "w: 1844, h: 1844, range: [0, 1]"}, {nullptr, "", "w: 3000, h: 3000, range: [0, 1], radius: 2147483647, border: 9, bg: '#204060'"},
    {nullptr, "w: 1844, h: 1844", "w: '100%', h: '100%', range: [0, 1], radius: 1000, bg: '#204060'"},
    {nullptr, "", "w: 'content', h: 'content', pad: 922, range: [0, 1], radius: 1000, bg: '#204060'"},
    {nullptr, "", "border: -922, radius: 4"}, {nullptr, "", "border: -1844"}, {nullptr, "", "pad: -922"},
    {nullptr, "", "radius: -2147483648, bg: '#204060', border: 3"},
    // Both sides of these are added up in 32 bits, and a border on a round corner is drawn line
    // by line: 2 ** 28 of them in one call.
    {nullptr, "", "border: 268435456"}, {nullptr, "", "border: 2147483647"}, {nullptr, "", "border: -2147483648"},
    {nullptr, "", "pad: 268435456"}, {nullptr, "", "pad: 2147483647"}, {nullptr, "", "pad: -2147483648"},
    {"bar", "", "w: 1844, h: 1844, value: 3"},
    // Each waits for the other: a size in percent, and a box as large as its content.
    {nullptr, "w: 'content', h: 'content'", "w: '50%', h: '50%', x: 10, y: 7"},
    {nullptr, "w: 'content', h: 'content', flex: 'row', gap: 5", "w: '50%', h: '100%', x: 3"},
    {nullptr, "w: 'content', h: 'content', flex: 'column', gap: 5", "w: '100%', h: '50%', y: 3"},
    {nullptr, "w: 'content', h: 'content', flex: 'row-wrap', flexAlign: ['center', 'end']", "w: '100%', h: '200%'"},
    {nullptr, "w: 'content', h: 'content', flex: 'column-wrap', flexAlign: ['end', 'center']", "w: '200%', h: '100%'"},
    {nullptr, "w: 'content', flex: 'row'", "w: '100%', h: 'content', flex: 'row', gap: 9"},
    {nullptr, "w: 'content', h: 'content', flex: 'column'", "w: 'content', h: 'content', flex: 'row', gap: 9"},
    {"tabview", "", "flex: 'row', w: 'content', h: 'content'"}, {"tabview", "", "flex: 'column', w: 'content', h: 'content'"},
    {"label", "", "longMode: 'dots', w: 1, h: 1"}, {"label", "", "longMode: 'dots', w: 0, h: 0"},
    {"label", "", "longMode: 'dots', h: 16, w: 40, text: ''"}, {"label", "", "longMode: 'dots', h: 16, w: 5, text: 'abcd'"},
    {"label", "", "longMode: 'scroll', w: 0, h: 0"}, {"label", "", "longMode: 'scroll', w: 1, pad: 9"},
    {"label", "", "longMode: 'circular', w: 0, h: 0"}, {"label", "", "longMode: 'circular', w: 1, h: 1, text: ''"},
    {"label", "", "longMode: 'clip', w: 0, h: 0"},

    {"tabview", "", "bar: 0"}, {"tabview", "", "bar: -5"}, {"tabview", "", "bar: 500"}, {"tabview", "", "bar: 0, w: 0, h: 0"},
    {"slider", "", "range: [5, 5]"}, {"slider", "", "range: [0, 0], w: 0"}, {"slider", "", "range: [10, 0]"},
    {"slider, upright", "", "range: [5, 5]"}, {"slider, upright", "", "range: [0, 0], h: 0, w: 0"},
    {"slider, upright", "", "range: [10, 0]"}, {"slider, upright", "", "pad: 50, border: 0"},
    {"bar", "", "range: [5, 5]"}, {"bar", "", "range: [0, 0], w: 0"}, {"bar", "", "range: [10, 0]"},
    {"arc", "", "range: [5, 5]"}, {"arc", "", "range: [0, 0], w: 0, h: 0"}, {"arc", "", "range: [10, 0]"},
    // LVGL multiplies the range by a length in pixels, or by an angle.
    {"slider", "", "range: [0, 2147483647], value: 2147483647, w: 536"},
    {"slider", "", "range: [-2147483648, 2147483647], value: 0"},
    {"slider", "", "range: [2147483647, -2147483648], value: 0"},
    {"slider", "", "range: [2147483646, 2147483647]"}, {"slider", "", "range: [-2147483647, -2147483648]"},
    {"slider, upright", "", "range: [0, 2147483647], value: 2147483647, h: 536"},
    {"slider, upright", "", "range: [-2147483648, 2147483647], value: 0"},
    {"bar", "", "range: [0, 2147483647], value: 2147483647, w: 536"},
    {"bar", "", "range: [-2147483648, 2147483647], value: 0"}, {"bar", "", "range: [2147483647, -2147483648], value: 0"},
    {"arc", "", "range: [0, 2147483647], value: 3999999, angles: [0, 360]"},
    {"arc", "", "range: [-2147483648, 2147483647], value: 0"}, {"arc", "", "range: [2147483647, -2147483648], value: 0"},
    {"arc", "", "range: [10, 0], value: 4"}, {"arc", "", "range: [3e9, 4e9], value: 0"},
    {"arc", "", "range: [-32768, 3967232], value: -32768"}, {"arc", "", "range: [-32768, -2147483648], value: 0"},
    {"slider", "", "range: [3e9, 4e9], value: 0, w: 6, h: 4"},
    {"arc", "", "angles: [90, 90]"}, {"arc", "", "angles: [0, 360]"}, {"arc", "", "angles: [0, 0], range: [5, 5]"},
    {"arc", "", "rotation: 2147483647"}, {"arc", "", "rotation: -2147483648, angles: [0, 360]"},
    {"arc", "", "angles: [0, Infinity]"}, {"arc", "", "angles: [-Infinity, 0]"}, {"arc", "", "angles: [3e9, -3e9], rotation: 90"},
    {"arc", "", "w: 21, h: 21, pad: 10"}, {"arc", "", "w: 22, h: 22, pad: 10"},
    // A line that is none, wider than the arc, or both.
    {"arc", "", "arcWidth: 0"}, {"arc", "", "arcWidth: -5"}, {"arc", "", "arcWidth: 1"}, {"arc", "", "arcWidth: 55"},
    {"arc", "", "arcWidth: 2147483647"}, {"arc", "", "arcWidth: -2147483648"}, {"arc", "", "arcWidth: Infinity, angles: [0, 360]"},
    {"arc", "", "arcWidth: 1e9, w: 22, h: 22, pad: 10"}, {"arc", "", "arcWidth: 1e9, w: 0, h: 0"},
    {"arc", "", "arcWidth: 0, w: 22, h: 22, pad: 10"}, {"arc", "", "arcWidth: 0, w: 0, h: 0"},
    {"arc", "", "arcWidth: 1e9, w: 3000, h: 3000"}, {"arc", "", "arcWidth: 1e9, w: 1842, h: 1842"}, {"arc", "", "arcWidth: 1e9, range: [5, 5], knob: false"},
    {"chart", "", "range: [5, 5]"}, {"chart", "", "range: [10, 0]"}, {"chart", "", "points: 0"}, {"chart", "", "points: 1"},
    {"chart", "", "points: 2"}, {"chart", "", "points: -1"}, {"chart", "", "points: 1, w: 0"},
    {"chart", "", "points: 2147483647"}, {"chart", "", "points: 2147483647, w: 60, h: 60, pad: 31"},
    {"chart", "", "points: 2, w: 60, h: 60, pad: 31"}, {"chart", "", "points: 400, w: 60, h: 60, pad: 31"},
    {"chart", "", "points: 400, w: 60, h: 60, pad: 30, border: 0"},
    // This one panics the board when it is only drawn.
    {"chart", "", "points: 5, w: 60, h: 60, pad: 31, border: 0"},
    {"chart", "", "divs: [0, 0]"}, {"chart", "", "divs: [1, 1]"}, {"chart", "", "divs: [-1, -1]"},
    {"chart", "", "divs: [2, 2], w: 0, h: 0"},
    {"chart", "", "range: [-2147483648, 2147483647]"}, {"chart", "", "range: [2147483647, -2147483648]"},
    {"chart", "", "range: [-2147483648, 2147483647], h: 100000"}, {"chart", "", "range: [-2147483648, 2147483647], w: 0, h: 0"},
    {"roller", "", "visibleRows: 0"}, {"roller", "", "visibleRows: -3"}, {"roller", "", "visibleRows: 200"},
    {"roller", "", "visibleRows: 2147483647"}, {"roller", "", "visibleRows: 16777219"}, {"roller", "", "visibleRows: 3e9, font: 40"},
    {"roller", "", "border: 268435456, visibleRows: 1"}, {"roller", "", "border: 1073741824, visibleRows: 1"},
    {"roller", "", "border: -50, visibleRows: 1"}, {"roller", "", "border: -1073741825, visibleRows: 2"},
    {"roller", "w: 'content', h: 'content', flex: 'column'", "visibleRows: 16777219, flex: 'none'"},
    {"roller", "", "options: []"}, {"roller", "", "options: [], infinite: true, w: 0"}, {"roller", "", "h: 0, visibleRows: 1"},
    {"dropdown", "", "options: []"}, {"dropdown", "", "options: [], w: 0, h: 0"},
    {"spinner", "", "duration: 0"}, {"spinner", "", "sweep: 0"}, {"spinner", "", "duration: 0, sweep: 0, w: 0, h: 0"},
    {"spinner", "", "sweep: 360"}, {"spinner", "", "arcWidth: 1e9, w: 0, h: 0"}, {"spinner", "", "arcWidth: 0"},
    {"spinner", "", "arcWidth: 1e9, w: 22, h: 22, pad: 10"}, {"spinner", "", "arcWidth: 1e9, w: 3000, h: 3000, sweep: 360"},
    {"textarea", "", "oneLine: true, w: 0"}, {"textarea", "", "maxLength: 1, password: true, w: 0, h: 0"},
    {"led", "", "brightness: 0, w: 0"},
};

// Touches all of it, just outside, and where its content starts. A widget of no size can
// still be touched if LVGL gives it room around that, as it does an arc and a slider.
void touch_all_over(lv_obj_t *w) {
  lv_obj_update_layout(w);
  const lv_area_t a = w->coords;
  const int32_t x = (a.x1 + a.x2) / 2, y = (a.y1 + a.y2) / 2;
  const int32_t inside = lv_obj_get_style_space_left(w, LV_PART_MAIN);
  const lv_point_t from[] = {{x, y}, {a.x1 + inside, y}, {a.x1, a.y1}, {a.x2 + 4, y}, {x, a.y2 + 4}};
  for (const lv_point_t &p : from) {
    put_down(LV_CLAMP(0, p.x, 319), LV_CLAMP(0, p.y, 171));
    move_by(12, 9);
    lift();
  }
}

void one_case(const Kind &k, const State &s, const char *when) {
  const std::string name = std::string("degenerate: ") + k.tag + " with " + s.props + (*s.box ? std::string(" in a box with ") + s.box : "") + ", " + when;
  printf("RUN  %s\n", name.c_str());
  fflush(stdout);
  const bool made = strcmp(when, "from the start") == 0, held = strcmp(when, "under a finger") == 0;
  const std::string base_box = "w: '100%', h: '100%', pad: 0, border: 0, hidden: false, flex: 'none'";
  std::string make = k.make;
  make.replace(make.find("P)"), 1, std::string("{ ") + k.props + (made ? std::string(", ") + s.props : "") + " }");
  if (!run_script((std::string(R"JS(
    globalThis.heard = 0;
    globalThis.box = lv.obj(lv.screen(), { )JS") + base_box + (made ? std::string(", ") + s.box : "") + R"JS( });
    globalThis.w = )JS" + make + R"JS(;
    globalThis.tag = ")JS" + k.tag + R"JS(";
    if (tag === "tabview") { for (const n of ["a", "b", "c"]) lv.label(w.addTab(n), { text: n }); w.value(1); }
    if (tag === "list") for (const n of ["a", "b", "c"]) w.add(n);
    if (tag === "chart") for (const n of [3, 60, 20]) w.push(n);
    if (["obj", "button", "tab page"].includes(tag)) lv.label(w, { text: "inside", w: "50%" });
  )JS").c_str())) return bad(name.c_str(), "script did not evaluate");
  lv_obj_t *w = lv_obj_get_child(lv_obj_get_child(lv_screen_active(), 0), 0);
  if (strcmp(k.tag, "list row") == 0) w = lv_obj_get_child(w, 0);
  if (strcmp(k.tag, "tab page") == 0) w = lv_obj_get_child(lv_tabview_get_content(w), 0);

  draw_a_frame();
  if (held) {
    lv_obj_update_layout(w);
    // On the ring of an arc, and the right half of anything else.
    put_down((w->coords.x1 + 3 * w->coords.x2) / 4, strcmp(k.tag, "arc") == 0 ? w->coords.y1 + 14 : (w->coords.y1 + w->coords.y2) / 2);
    move_by(5, 5);
  }
  if (!made) jsvm_repl_line((std::string("box.set({ ") + s.box + " }); w.set({ " + s.props + " })").c_str());
  if (held) {
    move_by(-6, 5);
    lift();
  }
  draw_a_frame();
  host_tick(400);
  // Everything a script can still ask of it.
  std::string problem = js_value("(() => { try { w.bounds(); w.value(w.value()); if (tag === 'dropdown') w.open().bounds(); w.set({ pad: 0 }); w.set({ " + std::string(s.props) +
                                 " }); return ''; } catch (e) { return e.message; } })()");
  if (!held && strcmp(k.tag, "tabview") == 0 && js_value("w.value()") != "1") problem += " the tab moved";
  touch_all_over(w);
  draw_a_frame();
  // What the layer takes from LVGL while there is no room is back afterwards.
  if (lv_indev_get_type(g_finger) != LV_INDEV_TYPE_POINTER) problem += " the finger is no pointer";
  if (strcmp(k.tag, "chart") == 0) {
    const lv_chart_t *chart = reinterpret_cast<lv_chart_t *>(w);
    if (chart->type != LV_CHART_TYPE_LINE) problem += " the chart has no line";
    if (!strstr(s.props, "divs") && (chart->hdiv_cnt != 3 || chart->vdiv_cnt != 5)) problem += " the chart has no grid";
  }

  jsvm_repl_line(("box.set({ " + base_box + " }); w.set({ pad: 4, border: 0, hidden: false, " + k.props + " })").c_str());
  draw_a_frame();
  host_tick(50);
  touch_all_over(w);
  draw_a_frame();
  if (!problem.empty()) bad(name.c_str(), problem);
  else ok(name.c_str());
  jsvm_repl_line("w.delete()");
  draw_a_frame();
  jsvm_stop();
  host_settle();
}

void every_kind_in_every_state() {
  std::string tags;
  for (auto &k : kKinds) tags += std::string("'") + k.tag + "',";
  run_script("");
  const std::string missed = js_value("Object.keys(lv).filter(n => typeof lv[n] === 'function' && !['screen', 'size', 'textWidth', 'timer', " +
                                      tags + "].includes(n)).join()");
  if (missed.empty()) ok("degenerate: every kind of widget is in the table");
  else bad("degenerate: every kind of widget is in the table", missed);
  jsvm_stop();
  host_settle();

  for (auto &k : kKinds)
    for (auto &s : kStates)
      for (const char *when : {"from the start", "later", "under a finger"})
        if (!s.only || strcmp(s.only, k.tag) == 0) one_case(k, s, when);
}

// ---- what a person notices --------------------------------------------------

// Nothing moves where there is nowhere to go, and a script hears the press all the same.
void a_press_with_no_room_is_still_heard() {
  static const struct { const char *name, *make; int32_t dx, dy; } kCases[] = {
      {"an upright slider that is all padding", "lv.slider(s, { x: 50, y: 20, w: 60, h: 100, pad: 50, value: 30 })", 0, -9},
      {"a slider that is all padding", "lv.slider(s, { x: 50, y: 20, w: 100, h: 60, pad: 50, value: 30 })", 9, 0},
      {"a slider with more padding than that", "lv.slider(s, { x: 50, y: 20, w: 100, h: 60, pad: 70, value: 30 })", 9, 0},
      {"an arc whose range is one number", "lv.arc(s, { x: 50, y: 20, w: 100, h: 100, range: [30, 30], value: 30 })", 9, 9},
      {"an arc that is all padding", "lv.arc(s, { x: 50, y: 20, w: 60, h: 60, pad: 30, value: 30 })", 9, 9},
  };
  for (auto &c : kCases) {
    const std::string name = std::string("no room: ") + c.name;
    run_script((std::string(R"JS(
      const s = lv.screen();
      globalThis.heard = {};
      globalThis.w = )JS") + c.make + R"JS(;
      for (const e of ["press", "pressing", "change", "release", "click"]) w.on(e, () => { heard[e] = 1; });
    )JS").c_str());
    lv_obj_t *w = lv_obj_get_child(lv_screen_active(), 0);
    lv_obj_update_layout(w);
    put_down((w->coords.x1 + w->coords.x2) / 2, w->coords.y1 + 8);
    move_by(c.dx, c.dy);
    lift();
    const std::string heard = js_value("Object.keys(heard).sort() + ' ' + w.value()");
    check_same(name, heard, "click,press,pressing,release 30");
    jsvm_stop();
    host_settle();
  }
}

// A drag stops the slider's parent from scrolling along with it, until the finger lifts.
void a_slider_that_loses_its_room_scrolls_its_parent_again() {
  for (const char *props : {"w: 30, h: 120", "w: 200, h: 30"}) {
    run_script((std::string("globalThis.w = lv.slider(lv.screen(), { x: 40, y: 20, value: 30, ") + props + " })").c_str());
    lv_obj_t *w = lv_obj_get_child(lv_screen_active(), 0);
    lv_obj_update_layout(w);
    const bool upright = lv_obj_get_height(w) > lv_obj_get_width(w);
    const lv_obj_flag_t chain = upright ? LV_OBJ_FLAG_SCROLL_CHAIN_HOR : LV_OBJ_FLAG_SCROLL_CHAIN_VER;
    const std::string name = std::string("no room: a drag of a slider, ") + props;
    put_down((w->coords.x1 + w->coords.x2) / 2, (w->coords.y1 + w->coords.y2) / 2);
    move_by(upright ? 0 : 10, upright ? 10 : 0);
    check((name + ", holds the parent").c_str(), !lv_obj_has_flag(w, chain));
    jsvm_repl_line("w.set({ pad: 100 })");
    lift();
    check((name + ", lets go of it with no room left").c_str(), lv_obj_has_flag(w, chain));
    jsvm_stop();
    host_settle();
  }
}

// The layer ends the press of a widget that a handler makes untouchable, which LVGL takes
// as one more look at where the finger is.
void a_press_with_no_room_can_be_ended() {
  for (const char *props : {"clickable: false", "hidden: true"}) {
    for (const char *event : {"press", "pressing"}) {
      const std::string name = std::string("no room: ") + props + " from " + event;
      run_script((std::string(R"JS(
        globalThis.w = lv.slider(lv.screen(), { x: 50, y: 20, w: 60, h: 100, pad: 50, value: 30 });
        w.on(")JS") + event + "\", () => { w.set({ " + props + " }); }); w.on(\"change\", () => { throw new Error('changed'); });").c_str());
      put_down(80, 60);
      move_by(0, 9);
      lift();
      check_js_is(name, "w.value()", "30");
      jsvm_stop();
      host_settle();
    }
  }
}

// Only the padding along the way the slider goes takes its room.
void a_thin_slider_still_slides() {
  for (const char *props : {"w: 20, h: 140", "w: 140, h: 20"}) {
    run_script((std::string("globalThis.w = lv.slider(lv.screen(), { x: 60, y: 10, pad: 10, value: 50, ") + props + " })").c_str());
    lv_obj_t *w = lv_obj_get_child(lv_screen_active(), 0);
    lv_obj_update_layout(w);
    const bool upright = lv_obj_get_height(w) > lv_obj_get_width(w);
    put_down((w->coords.x1 + w->coords.x2) / 2, (w->coords.y1 + w->coords.y2) / 2);
    move_by(upright ? 0 : 10, upright ? -10 : 0);
    lift();
    check_js_is(std::string("room: a slider, ") + props + ", pad: 10", "w.value() > 60", "true");
    jsvm_stop();
    host_settle();
  }
}

// At the widest range there is, a finger still puts the value where it is.
void a_wide_range_follows_the_finger() {
  static const struct { const char *make; int32_t dx, dy; } kCases[] = {
      {"lv.slider(s, { x: 10, y: 20, w: 300, h: 30, pad: 0, range: [0, 16777215], value: 0 })", 25, 0},
      {"lv.slider(s, { x: 10, y: 10, w: 30, h: 150, pad: 0, range: [0, 16777215], value: 0 })", 0, -12},
      {"lv.arc(s, { x: 10, y: 10, w: 150, h: 150, pad: 0, range: [0, 16777215], angles: [180, 360], value: 0 })", 12, 0},
  };
  for (auto &c : kCases) {
    run_script((std::string("const s = lv.screen(); globalThis.w = ") + c.make + ";").c_str());
    lv_obj_t *w = lv_obj_get_child(lv_screen_active(), 0);
    lv_obj_update_layout(w);
    const lv_area_t a = w->coords;
    // From the middle of a slider, and of the top of an arc, on by a quarter or less.
    put_down((a.x1 + a.x2) / 2, c.dy || lv_area_get_height(&a) < 100 ? (a.y1 + a.y2) / 2 : a.y1 + 8);
    move_by(c.dx, c.dy);
    host_tick(1000);  // an arc turns only so fast
    lift();
    const std::string at = js_value("w.value()");
    const long v = atol(at.c_str());
    if (v > 2400000 && v < 3200000) ok((std::string("wide range: ") + c.make).c_str());
    else bad((std::string("wide range: ") + c.make).c_str(), at);
    jsvm_stop();
    host_settle();
  }
}

// However short a slider is, a finger far off its end holds it at that end.
void a_short_slider_stays_at_its_end() {
  static const struct { const char *props; bool upright; int32_t way; const char *end; } kCases[] = {
      {"w: 3, h: 2, range: [2147483647, 2143483647]", false, -1, "2147483647"},
      {"w: 3, h: 2, range: [2143483647, 2147483647]", false, 1, "2147483647"},
      {"w: 3, h: 2, range: [2000000000, 2004000000]", false, 1, "2004000000"},
      {"w: 3, h: 2, range: [-2147483648, -2143483648]", false, -1, "-2147483648"},
      {"w: 3, h: 2, range: [-2147483648, -2143483648]", false, 1, "-2143483648"},
      {"w: 2, h: 3, range: [2143483647, 2147483647]", true, -1, "2147483647"},
      {"w: 2, h: 3, range: [-2147483648, -2143483648]", true, 1, "-2147483648"},
  };
  for (auto &c : kCases) {
    const std::string name = std::string("short slider: ") + c.props + (c.way < 0 ? ", back" : ", on");
    printf("RUN  %s\n", name.c_str());
    fflush(stdout);
    run_script((std::string("globalThis.w = lv.slider(lv.screen(), { x: 150, y: 80, pad: 0, ") + c.props +
                " }); globalThis.heard = []; w.value((" + std::string(c.props).substr(std::string(c.props).find('[')) +
                ").reduce((a, b) => a + b) / 2).on('change', () => heard.push(w.value()));").c_str());
    lv_obj_t *w = lv_obj_get_child(lv_screen_active(), 0);
    lv_obj_update_layout(w);
    put_down(w->coords.x1 + 1, w->coords.y1 + 1);
    move_by(c.upright ? 0 : 45 * c.way, c.upright ? 24 * c.way : 0);
    lift();
    check_same(name, js_value("w.value() + ' ' + heard.at(-1)"), std::string(c.end) + " " + c.end);
    jsvm_stop();
    host_settle();
  }
}

// What one slider's range is moved by while a finger is on it is not left for the next one.
void a_slider_with_no_room_keeps_its_range_after_another() {
  run_script(R"JS(
    globalThis.a = lv.slider(lv.screen(), { x: 20, y: 20, w: 200, h: 20, range: [1000, 2000], value: 1500 });
    globalThis.b = lv.slider(lv.screen(), { x: 20, y: 80, w: 100, h: 60, pad: 50, range: [10, 20], value: 13 });
  )JS");
  put_down(60, 30);
  move_by(5, 0);
  lift();
  put_down(70, 110);
  move_by(5, 0);
  lift();
  check_js_is("no room: a slider touched after one that starts at 1000", "a.value() < 1500 && [b.value(), b.value(0).value(), b.value(99).value()].join()",
              "13,10,20");
  jsvm_stop();
  host_settle();
}

// The same place on two widgets, one with the ends of its range the other way round.
void a_range_that_goes_down_follows_the_finger() {
  static const struct { const char *make; int32_t x, y; } kCases[] = {
      {"lv.slider(s, { x: 10, y: 20, w: 300, h: 30, pad: 0, range: R, value: 0 })", 85, 35},
      {"lv.arc(s, { x: 10, y: 10, w: 150, h: 150, pad: 0, range: R, angles: [180, 360], value: 0 })", 45, 28},
  };
  for (auto &c : kCases) {
    int at[2];
    for (const int down : {0, 1}) {
      std::string make = c.make;
      make.replace(make.find("R,"), 1, down ? "[1000, 0]" : "[0, 1000]");
      run_script(("const s = lv.screen(); globalThis.w = " + make + ";").c_str());
      put_down(c.x, c.y);
      move_by(4, 0);
      host_tick(1000);
      lift();
      at[down] = atoi(js_value("w.value()").c_str());
      jsvm_stop();
      host_settle();
    }
    const std::string name = std::string("range down: ") + c.make + " at " + std::to_string(at[0]) + " and " + std::to_string(at[1]);
    check(name.c_str(), at[0] > 200 && at[0] < 450 && LV_ABS(1000 - at[0] - at[1]) <= 4);  // a pixel is 3
  }
}

// One that is touched has not been drawn since the other was.
void charts_with_no_room_keep_their_own_grid() {
  run_script(R"JS(
    for (const [y, divs] of [[0, [3, 5]], [80, [7, 8]]]) lv.chart(lv.screen(), { x: 20, y, w: 60, h: 60, pad: 30, border: 0, divs });
  )JS");
  draw_a_frame();
  put_down(50, 30);
  lift();
  const auto grid = [](int at) {
    const lv_chart_t *c = reinterpret_cast<lv_chart_t *>(lv_obj_get_child(lv_screen_active(), at));
    return std::to_string(c->hdiv_cnt) + "," + std::to_string(c->vdiv_cnt);
  };
  check_same("no room: two charts, one of them touched", grid(0) + " " + grid(1), "3,5 7,8");
  jsvm_stop();
  host_settle();
}

// ---- an arc as a dial -------------------------------------------------------

// What "An arc as a dial" in docs/binding-api.md says a finger does to an arc and where
// the ring and the knob are drawn. Most of it is LVGL's doing and not the layer's.

void hold(int32_t x, int32_t y, uint32_t ms) {
  g_at = {x, y};
  g_down = true;
  host_tick(ms);
}

// The middle of every dial here.
constexpr int32_t kDialX = 160, kDialY = 86;

lv_obj_t *arc_in(lv_obj_t *obj) {
  if (lv_obj_check_type(obj, &lv_arc_class)) return obj;
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++)
    if (lv_obj_t *arc = arc_in(lv_obj_get_child(obj, static_cast<int32_t>(i)))) return arc;
  return nullptr;
}

// `around` is what the arc goes in, called `p` to the script. `heard` has each event once
// in a row, without "pressing".
lv_obj_t *make_dial(int32_t size, const std::string &props, const char *around = "const p = s;", const char *after = "") {
  const std::string script = std::string("const s = lv.screen(); s.set({ scroll: false }); globalThis.heard = [];") + around +
                             "globalThis.a = lv.arc(p, { w: " + std::to_string(size) + ", h: " + std::to_string(size) +
                             ", align: 'center', " + props + R"JS( });
    for (const e of ["press", "change", "click"]) a.on(e, () => { if (heard.at(-1) !== e) heard.push(e); });)JS" + after;
  check("dial: script evaluates", run_script(script.c_str()));
  lv_obj_t *arc = arc_in(lv_screen_active());
  lv_obj_update_layout(arc);
  return arc;
}

void end_dial() {
  jsvm_stop();
  host_settle();
}

void check_heard(const std::string &name, const char *want) { check_js_is(name, "heard.splice(0)", want); }

// Puts the finger at `angle` degrees, clockwise from the right, and `r` pixels out.
void finger_at(int32_t angle, int32_t r, uint32_t ms) {
  hold(kDialX + (r * lv_trigo_cos(angle) >> LV_TRIGO_SHIFT), kDialY + (r * lv_trigo_sin(angle) >> LV_TRIGO_SHIFT), ms);
}

// Leaves the finger there until LVGL has looked at it so many times, whenever that is.
void look_at(int32_t x, int32_t y, int times) {
  jsvm_repl_line("globalThis.looks = 0; a.on('pressing', () => looks++)");
  g_at = {x, y};
  g_down = true;
  while (js_value("looks < " + std::to_string(times)) == "true") host_tick(5);
}

// Straight left is 45 degrees of 270 from the start.
void a_dial_turns_from_anywhere_but_its_middle() {
  // `hole` is how far from the middle a finger still turns nothing.
  static const struct { int32_t size, hole; const char *width = "'theme'"; } kSizes[] = {
      {160, 51}, {130, 40}, {100, 26}, {80, 16}, {60, 6}, {50, 1}, {30, 1},
      {130, 49, "0"}, {130, 46, "4"}, {130, 25, "20"}, {130, 5, "30"}, {130, 3, "31"}, {130, 1, "32"}, {130, 1, "40"}, {130, 1, "100"}};
  for (const auto &c : kSizes) {
    const std::string size = std::to_string(c.size) + " wide with a line of " + c.width;
    const int32_t outside = c.size / 2 + 13;
    const struct { int32_t r; const char *where, *heard; int32_t value; } kTouches[] = {
        {c.hole, "the edge of the middle", "press,click", 0},
        {c.hole + 1, "just past the middle", "press,change,click", 17},
        {outside, "13 pixels outside", "press,change,click", 17},
        {outside + 1, "14 pixels outside", "", 0},
    };
    for (const auto &t : kTouches) {
      const std::string name = "dial: " + size + ", touched at " + t.where;
      lv_obj_t *arc = make_dial(c.size, std::string("value: 0, arcWidth: ") + c.width);
      finger_at(180, t.r, 800);
      lift();
      check_eq(name.c_str(), lv_arc_get_value(arc), t.value);
      check_heard(name + ", heard", t.heard);
      end_dial();
    }
  }

  // The corners of the box are no part of the ring, and turn it all the same.
  lv_obj_t *arc = make_dial(130, "value: 50");
  hold(arc->coords.x1 + 1, arc->coords.y1 + 1, 800);
  lift();
  check_eq("dial: a corner of the box turns it", lv_arc_get_value(arc), 33);
  end_dial();

  // One that starts in the middle turns it once it is out, and then from anywhere.
  arc = make_dial(130, "value: 0");
  hold(kDialX, kDialY, 100);
  hold(kDialX, kDialY - 59, 800);
  check_eq("dial: a finger that slides out of the middle turns it", lv_arc_get_value(arc), 50);
  hold(kDialX + 5, kDialY, 800);
  check_eq("dial: and goes on doing so back in there", lv_arc_get_value(arc), 83);
  hold(kDialX - 159, kDialY, 800);
  check_eq("dial: and off the widget", lv_arc_get_value(arc), 17);
  lift();
  end_dial();

  // A label in the middle lets the touch through. Of two buttons beside the box, the arc
  // takes the touch from the one that was made before it.
  arc = make_dial(130, "value: 0", R"JS(
    const p = s;
    const button = x => lv.button(s, { x, y: 70, w: 60, h: 30 }).on("press", () => heard.push("button"));
    button(230);
  )JS", "button(30); lv.label(a, { text: '50', font: 28, align: 'center' });");
  hold(kDialX, kDialY, 100);
  lift();
  check_heard("dial: a touch on a label in it", "press,click");
  hold(232, kDialY, 100);
  lift();
  check_heard("dial: a touch just outside, on a button made before it", "press,change,click");
  hold(88, kDialY, 100);
  lift();
  check_heard("dial: and on one made after it", "button");
  end_dial();
}

// It follows the finger at 720 degrees a second at most, and stays where it is when the
// finger lifts.
void a_dial_turns_towards_the_finger() {
  lv_obj_t *arc = make_dial(130, "value: 0", "const p = s;",
                            "globalThis.seen = []; a.on('change', () => seen.push(a.value())); a.on('pressing', () => seen.push('p'));");
  finger_at(0, 59, 100);
  lift();
  const int32_t tapped = lv_arc_get_value(arc);
  check("dial: a tap turns it part of the way", tapped >= 10 && tapped <= 27);  // 72 degrees of 270 are 26.7
  host_tick(500);
  check_eq("dial: and no further once the finger is up", lv_arc_get_value(arc), tapped);
  check_js_is("dial: a change comes before the pressing of the same moment, and none with the first",
              "[seen[0], seen[1] > 0, seen[2], seen.at(-1)]", "p,true,p,p");
  finger_at(0, 59, 600);
  check_eq("dial: a finger that is held still brings it all the way", lv_arc_get_value(arc), 83);
  jsvm_repl_line("a.value(10); heard.length = 0");
  check_eq("dial: a script may set it under the finger", lv_arc_get_value(arc), 10);
  host_tick(600);
  check_eq("dial: and the finger turns it back", lv_arc_get_value(arc), 83);
  check_heard("dial: which raises a change", "change");
  lift();
  end_dial();
}

// A drag moves nothing else, and so always ends in a click.
void a_dial_scrolls_nothing() {
  static const struct { const char *knob, *heard; bool scrolls; } kCases[] = {
      {"knob: true", "press,change,click", false}, {"knob: false", "", true}};
  for (const auto &c : kCases) {
    for (const int32_t from : {59, 0}) {
      const std::string name = std::string("dial: ") + c.knob + ", dragged from " + (from ? "the gap" : "the middle");
      lv_obj_t *arc = make_dial(130, std::string("value: 0, ") + c.knob,
                                "const p = lv.obj(s, { w: '100%', h: '100%', pad: 0, border: 0 }); lv.obj(p, { y: 400 });");
      lv_obj_t *page = lv_obj_get_parent(arc);
      hold(kDialX, kDialY + from, 60);
      hold(kDialX, kDialY - 30, 100);
      hold(kDialX, kDialY - 80, 500);
      check_eq((name + ", scrolls the page").c_str(), lv_obj_get_scroll_y(page) > 0, c.scrolls);
      lift();
      check_heard(name + ", heard", c.heard);
      end_dial();
      make_dial(130, std::string("value: 0, ") + c.knob, R"JS(
        globalThis.tabs = lv.tabview(s, { w: "100%", h: "100%", bar: 0 });
        const p = tabs.addTab("a").set({ pad: 0 });
        tabs.addTab("b");
      )JS");
      hold(kDialX, kDialY + from, 60);
      for (const int32_t x : {40, 80, 120, 155}) hold(kDialX - x, kDialY + from, 60);
      lift();
      host_tick(600);
      check_js_is(name + ", swipes the tabs", "tabs.value()", c.scrolls ? "1" : "0");
      end_dial();
    }
  }
}

// Where the finger is, in degrees clockwise from the right, and the value there.
void a_dials_values_go_clockwise() {
  static const struct { const char *props; int32_t angle, value; } kCases[] = {
      {"", 135, 0}, {"", 180, 17}, {"", 270, 50}, {"", 0, 83}, {"", 45, 100},
      {"range: [100, 0]", 135, 100}, {"range: [100, 0]", 180, 83}, {"range: [100, 0]", 45, 0},
      {"angles: [0, 180]", 0, 0}, {"angles: [0, 180]", 90, 50}, {"angles: [0, 180]", 180, 100},
      {"rotation: 90", 0, 50}, {"rotation: 90", 270, 17}, {"rotation: -270", 0, 50}, {"rotation: 450", 0, 50},
      {"angles: [0, 360], rotation: 270", 0, 25}, {"angles: [0, 360], rotation: 270", 90, 50},
      {"angles: [0, 360]", 90, 25},
      // Two angles that are the same, as these are once 360 is taken off the second.
      {"angles: [90, 90]", 270, 40}, {"angles: [90, 450]", 270, 40},
      // The gap, and the two ends, which reach about 16 pixels into it.
      {"", 90, 40}, {"", 65, 40}, {"", 55, 100}, {"", 115, 40}, {"", 125, 0},
  };
  for (const auto &c : kCases) {
    lv_obj_t *arc = make_dial(130, std::string("value: 40, ") + c.props);
    finger_at(c.angle, 59, 800);
    lift();
    const int32_t got = lv_arc_get_value(arc);
    const std::string name = std::string("dial: { ") + c.props + " } touched at " + std::to_string(c.angle) + " degrees";
    if (c.value == 40 ? got == 40 : LV_ABS(got - c.value) <= 1) ok(name.c_str());
    else bad(name.c_str(), "got " + std::to_string(got) + ", want " + std::to_string(c.value));
    end_dial();
  }
}

// The rings that a finger is dragged past the ends of. `from` is the angle at which the ring
// begins and `turn` how much of the circle it has, and `down` says that the values go down.
struct Ring { const char *props; int32_t from, turn; bool down; };
const Ring kRings[] = {
    {"range: [0, 100]", 135, 270, false},
    {"range: [100, 0]", 135, 270, true},
    {"angles: [0, 360], rotation: 270, range: [0, 100]", 270, 360, false},
    {"angles: [0, 360], rotation: 270, range: [100, 0]", 270, 360, true},
    {"angles: [0, 350], rotation: 270, range: [0, 100]", 270, 350, false},
    {"angles: [300, 200], range: [0, 100]", 300, 260, false},
    {"angles: [0, 360], rotation: 270, range: [0, 5]", 270, 360, false},
};

// Such a dial with its knob at one end, or `short_of` hundredths of the range short of it. From
// there `at(n)` puts the finger n degrees short of the end, or past it for less than 0.
struct EndOfDial {
  const Ring &ring;
  bool last;  // the end that the ring runs to clockwise, or the one it begins at
  lv_obj_t *arc;
  std::string name;

  EndOfDial(const Ring &r, bool l, int32_t short_of) : ring(r), last(l) {
    const bool most = last != r.down;
    const int32_t top = strstr(r.props, "5]") ? 5 : 100, by = short_of * top / 100;
    arc = make_dial(130, std::string(r.props) + ", value: " + std::to_string(most ? top - by : by), "const p = s;",
                    "globalThis.seen = [a.value()]; a.on('change', () => seen.push(a.value()));");
    name = std::string("dial: { ") + r.props + " }, " + (last ? "last" : "first") + " end";
  }
  void at(int32_t short_of, uint32_t ms = 16, int32_t r = 59) {
    finger_at(last ? ring.from + ring.turn - short_of : ring.from + short_of, r, ms);
  }
  // From 0 at this end to 100 at the other.
  int32_t away() const {
    const int32_t v = (lv_arc_get_value(arc) - lv_arc_get_min_value(arc)) * 100 / (lv_arc_get_max_value(arc) - lv_arc_get_min_value(arc));
    return last != ring.down ? 100 - v : v;
  }
  void check_at_end(const char *what) const { check_eq((name + ", " + what).c_str(), away(), 0); }
};

// A finger that is dragged on past an end leaves the dial there, however far it goes, and
// turns it again once it has come back over that end.
void a_dial_waits_at_the_end_it_was_dragged_past() {
  for (const Ring &ring : kRings) {
    for (const bool last : {false, true}) {
      EndOfDial d(ring, last, 20);
      int32_t at = ring.turn / 5, farthest = 0;
      const auto go_to = [&](int32_t to) {
        while (at != to) {
          at += to > at ? LV_MIN(5, to - at) : LV_MAX(-5, to - at);
          d.at(at);
        }
      };
      d.at(at, 100);
      go_to(-40);
      d.at(at, 200);
      d.check_at_end("is there when the finger is past it");
      for (const int32_t to : {-180, -330, -250, -700, -1100}) {
        go_to(to);
        d.at(at, 300);
        farthest = LV_MAX(farthest, d.away());
      }
      check_eq((d.name + ", stays there for three turns more").c_str(), farthest, 0);
      const char *order = (last != ring.down) ? "seen.every((v, i) => !i || v > seen[i - 1])" : "seen.every((v, i) => !i || v < seen[i - 1])";
      check_js_is(d.name + ", and went nowhere else", order, "true");
      // Back over the end is back, however often it went round.
      jsvm_repl_line("heard.length = 0");
      go_to(-1085);
      d.at(at, 200);
      d.check_at_end("is still there with the finger just short of coming back");
      go_to(-1080 + ring.turn / 2);
      d.at(at, 800);
      check((d.name + ", follows the finger once it is back").c_str(), LV_ABS(d.away() - 50) <= 10);
      check_heard(d.name + ", which is heard", "change");
      lift();
      end_dial();
    }
  }
}

// Where a press begins decides as little as it can: only a finger that takes hold of the
// knob counts as being at that end, on whichever side of it.
void a_dial_knows_which_end_a_finger_takes_hold_of() {
  for (const Ring &ring : kRings) {
    for (const bool last : {false, true}) {
      EndOfDial d(ring, last, 0);
      d.at(-5, 500);
      d.check_at_end("a finger a little past the knob leaves it there");
      check_js_is(d.name + ", and raises nothing", "seen.length", "1");
      for (int32_t at = -5; at <= ring.turn / 2; at += 5) d.at(at);
      d.at(ring.turn / 2, 800);
      check((d.name + ", and takes it back over the ring").c_str(), LV_ABS(d.away() - 50) <= 10);
      lift();
      end_dial();
    }
  }
  // Farther off it is a place like any other, for a knob at an end too.
  for (const bool last : {false, true}) {
    EndOfDial d(kRings[2], last, 0);
    d.at(-36, 800);
    check((d.name + ", a finger beyond the knob brings it there").c_str(), LV_ABS(d.away() - 90) <= 1);
    lift();
    end_dial();
    // One beside the end is as good as at it.
    EndOfDial near(kRings[2], last, 2);
    near.at(-4, 0);
    look_at(g_at.x, g_at.y, 1);
    check_eq((near.name + ", the first look turns nothing").c_str(), near.away(), 2);
    near.at(-4, 800);
    near.check_at_end("a finger that takes hold of a knob beside it brings it there");
    check_js_is(near.name + ", by way of nowhere else", "Math.max(...seen) - Math.min(...seen)", "2");
    lift();
    end_dial();
    // And with the knob elsewhere the ring has only one side there.
    EndOfDial mid(kRings[2], last, 40);
    mid.at(-3, 800);
    check((mid.name + ", a finger just beyond it is on that side").c_str(), mid.away() >= 97);
    lift();
    end_dial();
    // One that comes down in the gap has not come from the ring, and turns it from either side.
    for (const int32_t from : {-45, -10}) {
      EndOfDial gap(kRings[0], last, 40);
      for (int32_t at = from; at >= -135; at -= 5) gap.at(at);
      gap.at(-135, 800);
      check((gap.name + ", a finger from the gap turns it from the other side").c_str(), LV_ABS(gap.away() - 83) <= 1);
      // From there on it has been on the ring, so going back over that end is going past it.
      for (int32_t at = -135; at <= 45; at += 5) gap.at(at);
      gap.at(45, 200);
      check_eq((gap.name + ", and going back from there it waits").c_str(), gap.away(), 100);
      lift();
      end_dial();
    }
  }
}

// On a tiny one a finger is always close to the knob, and turns it all the same.
void a_tiny_dial_turns_to_the_finger() {
  for (const int32_t angle : {0, 90, 180}) {
    for (const char *value : {"0", "100"}) {
      lv_obj_t *arc = make_dial(20, std::string("arcWidth: 4, angles: [0, 360], rotation: 270, value: ") + value);
      finger_at(angle, 12, 800);
      check_eq((std::string("dial: 20 wide, from ") + value + ", touched at " + std::to_string(angle)).c_str(),
               LV_ABS(lv_arc_get_value(arc) - (angle + 90) * 100 / 360) <= 2, true);
      lift();
      end_dial();
    }
  }
}

// Across the middle is no way past an end.
void a_dial_follows_a_finger_through_the_middle() {
  for (const bool in_steps : {false, true}) {
    for (const bool held : {false, true}) {
      EndOfDial d(kRings[2], true, 20);
      const std::string name = d.name + (held ? ", past it" : ", not past it") + (in_steps ? ", through the middle in steps" : ", over the middle at once");
      d.at(60, 100);
      if (held) {
        for (int32_t at = 55; at >= -90; at -= 5) d.at(at);
        d.check_at_end("waits there");
      }
      // Along a line that has the middle 6 pixels to its side, where the ring begins.
      const int32_t dir = held ? 1 : -1;
      if (in_steps)
        for (int32_t x = 60; x >= -60; x -= 4) hold(kDialX + dir * x, kDialY - 6, 16);
      finger_at(held ? 150 : 0, 59, 800);
      check_eq(name.c_str(), lv_arc_get_value(d.arc), held ? 67 : 25);
      lift();
      end_dial();
    }
  }
}

// What may happen to a dial while its finger is past an end.
void a_dial_that_waits_may_be_changed() {
  const auto drag_past = [](EndOfDial &d) {
    d.at(54, 100);
    for (int32_t at = 50; at >= -90; at -= 5) d.at(at);
    d.at(-90, 100);
  };
  {
    EndOfDial d(kRings[0], true, 20);
    drag_past(d);
    jsvm_repl_line("a.value(10); seen.length = 0");
    check_eq("dial: a script may set one that waits", lv_arc_get_value(d.arc), 10);
    d.at(-90, 60);
    const int32_t on_its_way = lv_arc_get_value(d.arc);
    check("dial: and the finger turns it back no faster than ever", on_its_way > 10 && on_its_way < 40);
    d.at(-90, 600);
    d.check_at_end("which goes all the way");
    check_js_is("dial: with a change for each step", "seen.length > 5 && seen.at(-1)", "100");
    jsvm_repl_line("a.set({ range: [0, 5], value: 1 })");
    host_tick(600);
    d.check_at_end("however few there are");
    lift();
    end_dial();
  }
  {
    EndOfDial d(kRings[0], true, 20);
    drag_past(d);
    jsvm_repl_line("a.value(10); a.on('change', () => a.delete())");
    host_tick(300);
    check("dial: a handler may delete one that waits", arc_in(lv_screen_active()) == nullptr);
    lift();
    end_dial();
  }
  {
    EndOfDial d(kRings[0], true, 20);
    drag_past(d);
    jsvm_repl_line("a.set({ w: 0, h: 0, value: 50 })");
    host_tick(300);
    check_eq("dial: one without room is not turned", lv_arc_get_value(d.arc), 50);
    for (const char *props : {"{ w: 0, h: 0 }", "{ w: 130, h: 130, angles: [90, 90] }", "{ range: [7, 7], angles: [135, 45] }"}) {
      jsvm_repl_line((std::string("a.set(") + props + ")").c_str());
      host_tick(100);
      for (int32_t at = -90; at <= 90; at += 15) d.at(at);
      ok((std::string("dial: one that waits may be given ") + props).c_str());
    }
    lift();
    end_dial();
  }
  // The next press begins anew.
  EndOfDial d(kRings[2], true, 20);
  drag_past(d);
  lift();
  check_heard("dial: a drag past an end is one like any other", "press,change,click");
  d.at(-90, 800);
  check_eq("dial: and the next touch there brings it there", lv_arc_get_value(d.arc), 25);
  lift();
  end_dial();
}

// Every number of steps, at the soonest that LVGL looks. The time that a finger rests at an
// end is worth one step to it, and no more.
void a_dial_of_any_range_leaves_its_ends() {
  for (const char *angles : {"[135, 45]", "[0, 360]", "[180, 200]"}) {
    std::string stuck;
    for (int32_t last = 1; last <= 30; last++) {
      for (const int32_t from : {0, last}) {
        lv_obj_t *arc = make_dial(130, "range: [0, " + std::to_string(last) + "], angles: " + angles + ", value: " + std::to_string(from));
        const int32_t start = atoi(angles + 1), turn = strcmp(angles, "[0, 360]") == 0 ? 360 : strcmp(angles, "[180, 200]") == 0 ? 20 : 270;
        // To where the next value is, if that is more than the finger is out by.
        const int32_t step = LV_MIN((turn + last / 2) / last, 270);  // all the way round is where it was
        finger_at(from ? start + turn - step : start + step, 76, 16);
        for (int i = 0; i < 40; i++) host_tick(16);
        if (step >= 4 && LV_ABS(lv_arc_get_value(arc) - from) != 1) stuck += " " + std::to_string(last) + " from " + std::to_string(from);
        lift();
        end_dial();
      }
    }
    check_same(std::string("dial: angles: ") + angles + ", ranges that do not leave an end", stuck, "");
  }

  lv_obj_t *arc = make_dial(130, "range: [0, 5], value: 0", "const p = s;",
                            "globalThis.seen = []; a.on('change', () => seen.push(a.value()));");
  for (int32_t angle = 135; angle <= 405; angle += 3) finger_at(angle, 59, 16);
  check_eq("dial: [0, 5] is dragged from end to end", lv_arc_get_value(arc), 5);
  check_js_is("dial: one value at a time", "seen", "1,2,3,4,5");
  lift();
  end_dial();

  // Each step takes 38 ms, which is half of the way to the next value. LVGL looks every 20 here.
  arc = make_dial(130, "range: [0, 5], value: 0");
  finger_at(40, 59, 140);
  check("dial: [0, 5] takes its time for each step", lv_arc_get_value(arc) == 2 || lv_arc_get_value(arc) == 3);
  host_tick(160);
  check_eq("dial: and gets to the end", lv_arc_get_value(arc), 5);
  lift();
  end_dial();

  // The first step off an end can leave the arc without a range.
  arc = make_dial(130, "range: [0, 5], value: 0", "const p = s;", "a.on('change', () => a.set({ range: [0, 0] }));");
  finger_at(0, 59, 500);
  check_eq("dial: a handler may take its range away", lv_arc_get_value(arc), 0);
  lift();
  end_dial();

  // A finger that has rested at the end for long has no more to spend than one that has not.
  for (const char *range : {"[0, 5]", "[0, 100]"}) {
    int32_t after[2];
    for (const bool rested : {false, true}) {
      arc = make_dial(130, std::string("value: 0, range: ") + range);
      finger_at(135, 59, rested ? 3000 : 100);
      look_at(kDialX + 59, kDialY, 3);
      after[rested] = lv_arc_get_value(arc);
      lift();
      end_dial();
    }
    check_eq((std::string("dial: range: ") + range + ", a finger that rested at the end goes no faster").c_str(), after[1], after[0]);
  }

  // Whole degrees are all there is between two values.
  make_dial(130, "range: [0, 1000], value: 0", "const p = s;",
            "globalThis.got = new Set([0]); a.on('change', () => got.add(a.value()));");
  for (int32_t angle = 135; angle <= 405; angle++) finger_at(angle, 84, 60);
  lift();
  check_js_is("dial: 270 degrees have no more than 271 values", "got.size > 200 && got.size <= 271 && got.has(1000)", "true");
  end_dial();
}

// -32768 is what LVGL has for an arc that was given no value. A finger turns one that has it
// for a value as it does one whose range is 1000 higher, where no number is special: the value,
// the ring and the angle LVGL turns it on from are the same all the way.
void a_dial_turns_at_lvgls_mark_for_no_value() {
  struct Stop { int32_t angle; uint32_t ms; };
  // From the last to the next by 5 degrees at a time, and there for so long.
  static const struct { const char *name, *props; std::vector<Stop> path; } kPaths[] = {
      {"dragged to the end it is at, past it, and back", "range: [N(-32768), N(-32668)], value: N(-32748)",
       {{190, 100}, {135, 200}, {95, 200}, {270, 600}}},
      {"dragged past that end at once", "range: [N(-32768), N(-32668)], value: N(-32688)", {{345, 100}, {110, 400}}},
      {"taken hold of at that end", "range: [N(-32768), N(-32668)], value: N(-32768)", {{130, 300}, {270, 600}}},
      {"touched far from that end", "range: [N(-32768), N(-32668)], value: N(-32768)", {{270, 600}}},
      {"dragged to and fro, as the last of a range that goes down", "range: [N(-32668), N(-32768)], value: N(-32768)",
       {{405, 300}, {270, 600}, {405, 300}, {440, 300}}},
      {"dragged over it in the middle", "range: [N(-32771), N(-32765)], value: N(-32771)", {{135, 100}, {405, 600}, {135, 600}}},
      // More values than degrees: the first look brings it to the one that LVGL has for its angle.
      {"brought there by the first look", "range: [N(-32771), N(-31771)], value: N(-32767)", {{270, 100}}},
      {"held there in the middle", "range: [N(-32771), N(-32765)], value: N(-32771)", {{135, 100}, {270, 600}, {315, 600}}},
  };
  for (const auto &p : kPaths) {
    std::vector<std::string> ways[2];
    bool been[2] = {};
    for (const bool higher : {false, true}) {
      const std::string n = higher ? "const N = n => n + 1000;" : "const N = n => n;";
      lv_obj_t *arc = make_dial(130, p.props, (n + "const p = s;").c_str(),
                                "globalThis.seen = []; a.on('change', () => seen.push(a.value() - N(0)));");
      lv_timer_reset(lv_indev_get_read_timer(g_finger));  // or the two are looked at at other times
      const lv_arc_t *a = reinterpret_cast<lv_arc_t *>(arc);
      const auto look = [&] {
        const auto whole = [](lv_value_precise_t angle) { return std::to_string(static_cast<int32_t>(angle)); };
        ways[higher].push_back(std::to_string(a->value - (higher ? 1000 : 0)) + " " + whole(a->indic_angle_start) + "-" +
                               whole(a->indic_angle_end) + " " + whole(a->last_angle));
        if (a->value == INT16_MIN) been[higher] = true;
      };
      int32_t at = p.path.front().angle;
      for (const Stop &stop : p.path) {
        for (; at != stop.angle; at += LV_CLAMP(-5, stop.angle - at, 5)) finger_at(at, 59, 4), look();
        for (uint32_t ms = 0; ms <= stop.ms; ms += 4) finger_at(at, 59, 4), look();
      }
      lift();
      look();
      ways[higher].push_back(js_value("seen.join()"));
      end_dial();
    }
    const std::string name = std::string("dial: at LVGL's mark for no value, ") + p.name;
    check((name + ", is there").c_str(), been[0]);
    check((name + ", and what it is compared with never is").c_str(), !been[1]);
    size_t i = 0;
    while (i + 1 < ways[0].size() && ways[0][i] == ways[1][i]) i++;
    check_same(name + ", turns as any other", ways[0][i], ways[1][i]);
  }
}

constexpr int32_t kPanelW = 320, kPanelH = 172;
using Panel = std::vector<uint16_t>;
Panel g_panel(kPanelW * kPanelH);

// The smallest area that holds every pixel in which the panel differs from `without`.
lv_area_t drawn_over(const Panel &without) {
  lv_area_t a = {kPanelW, kPanelH, -1, -1};
  for (int32_t y = 0; y < kPanelH; y++)
    for (int32_t x = 0; x < kPanelW; x++)
      if (g_panel[y * kPanelW + x] != without[y * kPanelW + x])
        a = {LV_MIN(a.x1, x), LV_MIN(a.y1, y), LV_MAX(a.x2, x), LV_MAX(a.y2, y)};
  return a;
}

void check_area(const std::string &name, const lv_area_t &a, const lv_area_t &want) {
  const auto text = [](const lv_area_t &r) {
    return std::to_string(r.x1) + "," + std::to_string(r.y1) + " to " + std::to_string(r.x2) + "," + std::to_string(r.y2);
  };
  check_same(name, text(a), text(want));
}

void a_dials_ring_and_knob_are_as_large_as_the_docs_say() {
  lv_display_set_flush_cb(lv_display_get_default(), [](lv_display_t *disp, const lv_area_t *a, uint8_t *px) {
    const uint16_t *from = reinterpret_cast<const uint16_t *>(px);
    const int32_t w = lv_area_get_width(a);
    for (int32_t y = a->y1; y <= a->y2; y++, from += w) std::copy(from, from + w, g_panel.begin() + y * kPanelW + a->x1);
    lv_display_flush_ready(disp);
  });

  // The knob is at the top, where x is 160 and y is 21 for the edge of the arc of 130.
  static const struct { const char *name, *props, *around; int32_t size; lv_area_t ring, knob; int32_t width = 12; } kCases[] = {
      {"130", "angles: [0, 360], rotation: 270", "const p = s;", 130, {95, 21, 224, 150}, {149, 16, 171, 38}},
      {"60", "angles: [0, 360], rotation: 270", "const p = s;", 60, {130, 56, 189, 115}, {149, 51, 171, 73}},
      {"130, pad: 5", "angles: [0, 360], rotation: 270, pad: 5", "const p = s;", 130, {100, 26, 219, 145}, {149, 21, 171, 43}},
      {"130, in a box of its size", "angles: [0, 360], rotation: 270",
       "const p = lv.obj(s, { w: 130, h: 130, align: 'center', pad: 0, border: 0, radius: 0, bg: '#000000' });", 130,
       {95, 21, 224, 150}, {149, 21, 171, 38}},
      // The knob is 11 larger than the line is wide, or 10 for an odd one, and always reaches
      // as far past the outer edge.
      {"130, arcWidth: 0", "angles: [0, 360], rotation: 270, arcWidth: 0", "const p = s;", 130, {320, 172, -1, -1}, {155, 16, 165, 26}, 0},
      {"130, arcWidth: 4", "angles: [0, 360], rotation: 270, arcWidth: 4", "const p = s;", 130, {95, 21, 224, 150}, {153, 16, 167, 30}, 4},
      {"130, arcWidth: 7", "angles: [0, 360], rotation: 270, arcWidth: 7", "const p = s;", 130, {95, 21, 224, 150}, {152, 16, 168, 32}, 7},
      {"130, arcWidth: 20", "angles: [0, 360], rotation: 270, arcWidth: 20", "const p = s;", 130, {95, 21, 224, 150}, {145, 16, 175, 46}, 20},
      {"130, arcWidth: 30, pad: 5", "angles: [0, 360], rotation: 270, arcWidth: 30, pad: 5", "const p = s;", 130,
       {100, 26, 219, 145}, {140, 21, 180, 61}, 30},
  };
  for (const auto &c : kCases) {
    const std::string name = std::string("dial: drawn, ") + c.name;
    make_dial(c.size, std::string("knob: false, value: 0, ") + c.props, c.around);
    jsvm_repl_line("a.set({ hidden: true })");
    draw_a_frame();
    const Panel behind = g_panel;
    jsvm_repl_line("a.set({ hidden: false })");
    draw_a_frame();
    const Panel ring = g_panel;
    check_area(name + ", the ring", drawn_over(behind), c.ring);
    // Along the row through the middle: the line, the hole and the line again.
    const auto row = [&](int32_t x) { return g_panel[kDialY * kPanelW + x] != behind[kDialY * kPanelW + x]; };
    int32_t wide = 0, hole = 0;
    if (c.width) {
      while (row(c.ring.x1 + wide)) wide++;
      while (!row(c.ring.x1 + wide + hole)) hole++;
      check_eq((name + ", the hole").c_str(), hole, lv_area_get_width(&c.ring) - 2 * c.width);
    }
    check_eq((name + ", the ring's width").c_str(), wide, c.width);
    jsvm_repl_line("a.set({ knob: true })");
    draw_a_frame();
    check_area(name + ", the knob", drawn_over(ring), c.knob);
    end_dial();
  }

  // A line from half as wide as the ring on fills it.
  for (const char *width : {"64", "65", "100"}) {
    make_dial(130, std::string("knob: false, angles: [0, 360], arcWidth: ") + width);
    draw_a_frame();
    const uint16_t line = g_panel[(kDialY - 50) * kPanelW + kDialX];
    check_eq((std::string("dial: drawn, arcWidth: ") + width + ", has its middle filled").c_str(),
             g_panel[kDialY * kPanelW + kDialX] == line, strcmp(width, "64") != 0);
    end_dial();
  }

  // The ring goes to the top left of a box that is not square.
  run_script("");
  draw_a_frame();
  const Panel empty = g_panel;
  end_dial();
  run_script("lv.arc(lv.screen(), { x: 20, y: 20, w: 200, h: 130, knob: false, angles: [0, 360], value: 50 })");
  draw_a_frame();
  check_area("dial: drawn, 200 x 130", drawn_over(empty), {20, 20, 149, 149});
  end_dial();
}

// ---- round corners that are larger than LVGL can cut ----------------------------------

uint16_t pixel(int32_t x, int32_t y) { return g_panel[y * kPanelW + x]; }

// The largest that the layer lets through, and all below it, made by LVGL itself. ASan and
// UBSan say if one is not right.
void lvgl_can_cut_every_corner_that_is_left() {
  for (int32_t radius = 1; radius <= 921; radius++) {
    const lv_area_t area = {0, 0, 2 * radius - 1, 2 * radius - 1};
    lv_draw_sw_mask_radius_param_t mask;
    lv_draw_sw_mask_radius_init(&mask, &area, radius, false);
    lv_draw_sw_mask_free_param(&mask);
  }
  ok("corners: LVGL makes a mask for every radius up to 921");
}

void what_is_too_large_is_drawn_less_round_or_not_at_all() {
  const uint16_t red = lv_color_to_u16(lv_color_hex(0xff0000));
  // At `x`, `y` for a shape that has its corner at 0, 0. A round corner with the radius r
  // starts 0.293 r from there on the diagonal, so 269 for 921: past the panel's height of 172,
  // and what is larger is moved up and left by 200.
  static const struct { const char *name, *make; int32_t x, y; bool drawn; } kCases[] = {
      {"a fill of 1844 is cut at 921, outside", "lv.box(s, { x: -200, y: -200, w: 1844, h: 1844, radius: 922, bg: '#ff0000' })", 68, 68, false},
      {"a fill of 1844 is cut at 921, inside", "lv.box(s, { x: -200, y: -200, w: 1844, h: 1844, radius: 922, bg: '#ff0000' })", 71, 71, true},
      {"a fill of 3000 is cut at 921, outside", "lv.box(s, { x: -200, y: -200, w: 3000, h: 3000, radius: 9999, bg: '#ff0000' })", 68, 68, false},
      {"a fill of 3000 is cut at 921, inside", "lv.box(s, { x: -200, y: -200, w: 3000, h: 3000, radius: 9999, bg: '#ff0000' })", 71, 71, true},
      {"a border of 3000 is there", "lv.box(s, { x: -200, y: -200, w: 3000, h: 3000, radius: 9999, border: 9, borderColor: '#ff0000' })", 73, 73, true},
      {"and hollow", "lv.box(s, { x: -200, y: -200, w: 3000, h: 3000, radius: 9999, border: 9, borderColor: '#ff0000' })", 90, 90, false},
      {"a bar of 3000 is filled", "lv.bar(s, { x: -200, y: -200, w: 3000, h: 3000, value: 100, indicatorColor: '#ff0000' })", 100, 100, true},
      {"an arc of 1842 is drawn", "lv.arc(s, { x: -200, y: -200, w: 1842, h: 1842, pad: 0, angles: [0, 360], value: 100, indicatorColor: '#ff0000', arcWidth: 20, knob: false })", 77, 77, true},
      {"an arc of 1844 is not", "lv.arc(s, { x: -200, y: -200, w: 1844, h: 1844, pad: 0, angles: [0, 360], value: 100, indicatorColor: '#ff0000', arcWidth: 20, knob: false })", 77, 77, false},
      {"nor is it when it is no whole ring", "lv.arc(s, { x: -200, y: -200, w: 1844, h: 1844, pad: 0, value: 100, indicatorColor: '#ff0000', arcWidth: 20, knob: false })", 77, 77, false},
  };
  for (const auto &c : kCases) {
    // What comes after it has to be drawn, whether it was or not.
    run_script((std::string("const s = lv.screen(); s.set({ pad: 0, scroll: false, bg: '#000000' }); ") + c.make +
                "; lv.box(s, { x: 300, y: 2, w: 8, h: 8, bg: '#ff0000' });").c_str());
    draw_a_frame();
    check_eq((std::string("corners: ") + c.name).c_str(), pixel(c.x, c.y) == red, c.drawn);
    check((std::string("corners: what follows is drawn, ") + c.name).c_str(), pixel(304, 6) == red);
    jsvm_stop();
    host_settle();
  }
}

void a_border_below_zero_is_none() {
  for (const char *props : {"border: -1", "border: -12, radius: 4", "border: -12, radius: 99", "border: -922", "border: -2147483648"}) {
    run_script("const s = lv.screen(), w = lv.box(s, { x: 100, y: 60, w: 40, h: 40, bg: '#204060', borderColor: '#ff0000' });");
    jsvm_repl_line((std::string("w.set({ border: 0 }); w.set({ ") + (strstr(props, "radius") ? strstr(props, "radius") : "") + " })").c_str());
    draw_a_frame();
    const Panel without = g_panel;
    const std::string room = js_value("JSON.stringify(w.bounds())");
    jsvm_repl_line((std::string("w.set({ ") + props + " })").c_str());
    draw_a_frame();
    check((std::string("corners: nothing is drawn for ") + props).c_str(), g_panel == without);
    check_same(std::string("corners: and there is as much room inside for ") + props, js_value("JSON.stringify(w.bounds())"), room);
    jsvm_stop();
    host_settle();
  }
}

// LVGL would draw the middle of one higher than the widget, by the radius at either end.
void a_radius_below_zero_is_a_square_corner() {
  for (const char *make : {"lv.box(s, { x: 100, y: 60, w: 40, h: 40, bg: '#204060' })", "lv.box(s, { x: 100, y: 60, w: 40, h: 40, border: 4 })",
                           "lv.bar(s, { x: 100, y: 60, w: 40, h: 40, value: 60 })", "lv.led(s, { x: 100, y: 60, w: 40, h: 40 })"}) {
    run_script((std::string("const s = lv.screen(); s.set({ pad: 0, bg: '#000000' }); globalThis.w = ") + make + ".set({ radius: 0 });").c_str());
    draw_a_frame();
    const Panel square = g_panel;
    for (const char *radius : {"-1", "-12", "-2147483648"}) {
      jsvm_repl_line((std::string("w.set({ radius: ") + radius + " })").c_str());
      draw_a_frame();
      check((std::string("corners: square for a radius of ") + radius + ", " + make).c_str(), g_panel == square);
    }
    jsvm_stop();
    host_settle();
  }
}

// An LED glows a little outside of its own area, until its shadow would be too dear.
void a_large_led_has_no_shadow() {
  for (const int32_t size : {40, 172, 200, 230, 600}) {
    run_script("const s = lv.screen(); s.set({ pad: 0, scroll: false, bg: '#000000' });");
    draw_a_frame();
    const Panel behind = g_panel;
    jsvm_repl_line(("lv.led(s, { x: 20, y: " + std::to_string(86 - size / 2) + ", w: " + std::to_string(size) + ", h: " + std::to_string(size) + ", color: '#ff0000' })").c_str());
    draw_a_frame();
    check_eq(("corners: an LED of " + std::to_string(size) + " has a glow around it").c_str(), pixel(17, 86) != behind[86 * kPanelW + 17], size <= 200);
    check(("corners: and is drawn itself, " + std::to_string(size)).c_str(), pixel(20 + size / 4, 86) != behind[86 * kPanelW + 20 + size / 4]);
    jsvm_stop();
    host_settle();
  }
}

// The layer for the filled part of a bar holds only what can be seen of it. This suite has the
// memory for all of it, so each is drawn both ways and has to look the same.
void a_bar_looks_the_same_with_less_of_its_layer() {
  lv_draw_unit_t *unit = LV_GLOBAL_DEFAULT()->draw_info.unit_head;
  static void (*cuts)(lv_event_t *);
  cuts = unit->event_cb;
  static int32_t largest;
  const auto cuts_and_measures = [](lv_event_t *e) {
    cuts(e);
    if (lv_event_get_code(e) != LV_EVENT_CHILD_CREATED) return;
    largest = std::max(largest, lv_area_get_height(&static_cast<lv_layer_t *>(lv_event_get_param(e))->buf_area));
  };
  static const char *const kAround[] = {
      "const at = s;",
      "const at = lv.list(s, { x: 10, y: 10, w: 250, h: 140, radius: 40 });",  // draws its children in layers too
      "const at = lv.obj(s, { x: 30, y: 30, w: 200, h: 100, pad: 0, scroll: true });",
  };
  // Each has a filled part that is less round than the whole, somewhere on the panel or off it.
  static const char *const kBars[] = {
      "{ w: 600, h: 600, value: 20 }", "{ w: 600, h: 600, x: -60, y: -250, value: 30 }", "{ w: 1844, h: 1844, value: 3 }",
      "{ w: 3000, h: 3000, x: -100, y: -400, value: 20 }", "{ w: 172, h: 320, value: 30 }", "{ w: 172, h: 320, y: -170, value: 20 }",
      "{ w: 300, h: 160, value: 5 }", "{ w: 300, h: 160, x: -20, value: 15, radius: 60 }", "{ w: 200, h: 20, x: 30, y: 60, value: 3 }",
      "{ w: 600, h: 100, x: 340, value: 5 }", "{ w: 600, h: 100, x: -400, value: 5 }", "{ w: 100, h: 900, y: -100, value: 2 }",
      "{ w: 300, h: 160, pad: 10, value: 5 }", "{ w: 300, h: 160, opacity: 0.5, value: 5 }",
  };
  int layers = 0;
  for (const char *around : kAround) {
    for (const char *kind : {"bar", "slider"}) {
      for (const char *props : kBars) {
        run_script((std::string("const s = lv.screen(); s.set({ pad: 0, scroll: false, bg: '#000000' }); ") + around + " lv." + kind + "(at, " + props +
                    ").set({ indicatorColor: '#ff8000' }); lv.box(s, { x: 300, y: 2, w: 8, h: 8, bg: '#ff0000' });").c_str());
        unit->event_cb = nullptr;
        draw_a_frame();
        const Panel whole = g_panel;
        unit->event_cb = cuts_and_measures;
        std::fill(g_panel.begin(), g_panel.end(), 0);
        largest = 0;
        draw_a_frame();
        if (largest) layers++;
        const std::string name = std::string(kind) + " " + props + ", " + around;
        check(("cut: looks the same, " + name).c_str(), g_panel == whole);
        check(("cut: with no layer higher than what is drawn at a time, " + name).c_str(), largest <= kPanelH / 10 + 1);
        jsvm_stop();
        host_settle();
      }
    }
  }
  check("cut: most of them have one", layers > 40);
  unit->event_cb = cuts;
}

// ---- a part of a box that is as large as what is in it --------------------------------

// `make` leaves the widgets in an array, whose sizes are compared. LVGL alone never comes
// back from most of these, or overflows, which UBSan stops.
const struct { const char *name, *make, *want; } kShares[] = {
    {"in a row", "const b = lv.box(s, { flex: 'row', gap: 6 }); [b, lv.box(b, { w: 40, h: 10 }), lv.box(b, { w: '50%', h: 10 })]", "46x10 40x10 23x10"},
    {"in a column", "const b = lv.box(s, { flex: 'column', gap: 6 }); [b, lv.box(b, { w: 10, h: 40 }), lv.box(b, { w: 10, h: '50%' })]", "10x46 10x40 10x23"},
    {"across a row", "const b = lv.box(s, { flex: 'row' }); [b, lv.box(b, { w: 10, h: 40 }), lv.box(b, { w: 10, h: '100%' })]", "20x40 10x40 10x40"},
    {"across a column", "const b = lv.box(s, { flex: 'column' }); [b, lv.box(b, { w: 40, h: 10 }), lv.box(b, { w: '100%', h: 2 })]", "40x12 40x10 40x2"},
    {"twice as wide, at the end of a column", "const b = lv.box(s, { flex: 'column', flexAlign: ['start', 'end'] }); [b, lv.box(b, { w: 40, h: 10 }), lv.box(b, { w: '200%', h: 2 })]", "40x12 40x10 80x2"},
    {"twice as high, in the middle of a row", "const b = lv.box(s, { flex: 'row', flexAlign: ['start', 'center'] }); [b, lv.box(b, { w: 10, h: 40 }), lv.box(b, { w: 2, h: '200%' })]", "12x40 10x40 2x80"},
    {"with nothing else there", "const b = lv.box(s, { flex: 'row', gap: 6 }); [b, lv.box(b, { w: '50%', h: 10 }), lv.box(b, { w: '50%', h: 10 })]", "6x10 3x10 3x10"},
    {"with padding", "const b = lv.box(s, { flex: 'row', pad: 5, border: 1 }); [b, lv.box(b, { w: 40, h: 10 }), lv.box(b, { w: '100%', h: 10 })]", "40x10 40x10 40x10"},
    {"in a box without a layout", "const b = lv.box(s); [b, lv.box(b, { w: 40, h: 20 }), lv.box(b, { w: '50%', h: '50%' })]", "40x20 40x20 20x10"},
    {"with a place and nothing else there", "const b = lv.box(s); [b, lv.box(b, { w: '50%', h: '50%', x: 10, y: 7 })]", "0x0 0x0"},
    {"in rows that wrap", "const b = lv.box(s, { w: 50, flex: 'row-wrap', gap: 4 }); [b, lv.box(b, { w: 24, h: 10 }), lv.box(b, { w: 24, h: 12 }), lv.box(b, { w: 5, h: '50%' })]", "50x26 24x10 24x12 5x13"},
    {"in a row that does not wrap", "const b = lv.box(s, { w: 50, flex: 'row' }); [b, lv.box(b, { w: 30, h: 10 }), lv.box(b, { w: 30, h: 12 }), lv.box(b, { w: 5, h: '50%' })]", "50x12 30x10 30x12 5x6"},
    {"in rows that could wrap", "const b = lv.box(s, { flex: 'row-wrap' }); [b, lv.box(b, { w: 30, h: 10 }), lv.box(b, { w: 30, h: 12 }), lv.box(b, { w: 5, h: '50%' })]", "65x12 30x10 30x12 5x6"},
    {"in a list row that was wider", "const b = lv.list(s).add('row').set({ w: 200, h: 20, pad: 0, border: 0 }), c = lv.box(b, { w: 40, h: 10 }), d = lv.box(b, { w: '0%', h: 10 }); b.bounds(); b.set({ w: 'content', gap: 0 }); [b, c, d]", "40x20 40x10 0x10"},
    {"in columns that wrap", "const b = lv.box(s, { h: 50, flex: 'column-wrap', gap: 2 }); [b, lv.box(b, { w: 10, h: 30 }), lv.box(b, { w: 12, h: 30 }), lv.box(b, { w: '50%', h: 5 })]", "24x50 10x30 12x30 12x5"},
    {"one in another", "const b = lv.box(s, { flex: 'row' }), c = lv.box(b, { flex: 'column' }); [b, c, lv.box(c, { w: 30, h: 10 }), lv.box(c, { w: '100%', h: 4 }), lv.box(b, { w: '50%', h: '100%' })]", "30x14 30x14 30x10 30x4 15x14"},
    {"hidden", "const b = lv.box(s, { flex: 'row', gap: 6 }); [b, lv.box(b, { w: 40, h: 10 }), lv.box(b, { w: '50%', h: 10, hidden: true })]", "40x10 40x10 20x10"},
    {"given later", "const b = lv.box(s, { flex: 'row' }), c = lv.box(b, { w: 40, h: 10 }), d = lv.box(b, { w: 9, h: 10 }); b.bounds(); d.set({ w: '50%' }); [b, c, d]", "40x10 40x10 20x10"},
    {"taken back later", "const b = lv.box(s, { flex: 'row' }), c = lv.box(b, { w: 40, h: 10 }), d = lv.box(b, { w: '50%', h: 10 }); b.bounds(); d.set({ w: 9 }); [b, c, d]", "49x10 40x10 9x10"},
    {"when the box gives up its size", "const b = lv.box(s, { flex: 'row', w: 100 }), c = lv.box(b, { w: 40, h: 10 }), d = lv.box(b, { w: '50%', h: 10 }); b.bounds(); b.set({ w: 'content' }); [b, c, d]", "40x10 40x10 20x10"},
    {"when the box becomes a row", "const b = lv.box(s), c = lv.box(b, { w: 40, h: 10 }), d = lv.box(b, { w: '50%', h: 10 }); b.bounds(); b.set({ flex: 'row' }); [b, c, d]", "40x10 40x10 20x10"},
    {"taken back later, for no size at all", "const b = lv.box(s), c = lv.box(b, { w: '50%', h: '50%', x: 10, y: 7 }); b.bounds(); c.set({ w: 0, h: 0 }); [b, c]", "10x7 0x0"},
    {"in a box with a size", "const b = lv.box(s, { flex: 'row', w: 100 }); [b, lv.box(b, { w: '50%', h: 10 }), lv.box(b, { w: '25%', h: 10 })]", "100x10 50x10 25x10"},
    {"in columns that could wrap, of what is higher when it is narrower", "const b = lv.box(s, { flex: 'column-wrap' }), l = lv.label(b, { text: 'some words that wrap to lines' }), c = lv.checkbox(b); lv.tabview(b); lv.label(b); b.bounds(); c.set({ h: '99%' }); b.bounds(); l.set({ w: '50%', border: 1 }); [b, l]", "105x114 50x96"},
    {"in a field that has a place", "const b = lv.box(s), t = lv.textarea(b, { w: 40, h: 40, x: 10 }); b.bounds(); t.set({ w: '50%' }); [b, t]", "0x40 -20x20"},
    {"in a tabview with a place, which is in percent by itself", "const b = lv.box(s); [b, lv.tabview(b, { x: 10, y: 15 })]", "0x0 0x0"},
    {"in a field of a box", "const b = lv.box(s); [b, lv.textarea(b, { w: '50%', h: 40, x: 10 })]", "0x40 -20x20"},
};

void a_share_adds_nothing_to_a_box_as_large_as_its_content() {
  for (const auto &c : kShares) {
    printf("RUN  shares: %s\n", c.name);
    fflush(stdout);
    run_script("const s = lv.screen(); s.set({ pad: 0 });");
    jsvm_repl_line((std::string("globalThis.all = (() => { ") + std::string(c.make).insert(std::string(c.make).rfind("; [") + 2, "return ") + " })()").c_str());
    check_js_is(std::string("shares: ") + c.name, "all.map(w => w.bounds()).map(b => b.w + 'x' + b.h).join(' ')", c.want);
    draw_a_frame();
    jsvm_stop();
    host_settle();
  }
}

// The runtime sets the size of one widget and leaves the other alone.
void the_component_runtime_can_change_either_side() {
  std::ifstream file(UI_RUNTIME_PATH);
  const std::string ui{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  run_script((ui + R"JS(
    let part, whole;
    const tree = (w, share) => UI.h("box", { flex: "row", gap: 4, w, ref: b => { if (b) whole = b; } },
      UI.h("box", { w: 40, h: 10 }), UI.h("box", { w: share, h: 10, ref: b => { if (b) part = b; } }));
    globalThis.root = UI.render(tree(100, 20));
    globalThis.to = (w, share) => { root.update(tree(w, share)); return whole.bounds().w + " " + part.bounds().w; };
  )JS").c_str());
  check_js_is("shares: the runtime gives a part", "to(100, '50%')", "100 50");
  check_js_is("shares: the runtime takes the box's size", "to('content', '50%')", "44 22");
  check_js_is("shares: the runtime leaves the size out", "to(undefined, '100%')", "44 44");
  check_js_is("shares: the runtime takes the part back", "to(undefined, 20)", "64 20");
  check_js_is("shares: and gives both at once", "to('content', '25%')", "44 11");
  jsvm_stop();
  host_settle();
}

// LVGL calls its software renderer by another name when Arm-2D copies for it. A board without
// one has to be told, once, that nothing holds the radius there.
void the_renderer_is_found_by_its_name() {
  static const struct { const char *unit; bool found; } kUnits[] = {{"SW_ARM2D", true}, {"GPU", false}};
  for (const auto &u : kUnits) {
    const std::string name = std::string("corners: a draw unit called ") + u.unit;
    host_lvgl_end();
    host_lvgl_begin();
    lv_draw_unit_t *unit = LV_GLOBAL_DEFAULT()->draw_info.unit_head;
    check((name + " is the only one").c_str(), strcmp(unit->name, "SW") == 0 && !unit->next);
    unit->name = u.unit;
    const auto evaluate = unit->evaluate_cb;
    const size_t mark = host_serial_mark();
    for (int i = 0; i < 2; i++) {
      run_script("");
      jsvm_stop();
      host_settle();
    }
    check_eq((name + " is asked before it draws").c_str(), unit->evaluate_cb != evaluate, u.found);
    const std::string said = host_serial_since(mark), line = "no draw unit called SW";
    const size_t at = said.find(line);
    check_eq((name + " is reported").c_str(), at != std::string::npos, !u.found);
    check((name + " is reported no more than once").c_str(), at == std::string::npos || said.find(line, at + 1) == std::string::npos);
  }
}

}  // namespace

int main() {
  host_lvgl_begin();
  make_finger();
  every_kind_in_every_state();
  a_press_with_no_room_is_still_heard();
  a_slider_that_loses_its_room_scrolls_its_parent_again();
  a_press_with_no_room_can_be_ended();
  a_thin_slider_still_slides();
  a_wide_range_follows_the_finger();
  a_short_slider_stays_at_its_end();
  a_slider_with_no_room_keeps_its_range_after_another();
  a_range_that_goes_down_follows_the_finger();
  charts_with_no_room_keep_their_own_grid();
  a_dial_turns_from_anywhere_but_its_middle();
  a_dial_turns_towards_the_finger();
  a_dial_scrolls_nothing();
  a_dials_values_go_clockwise();
  a_dial_waits_at_the_end_it_was_dragged_past();
  a_dial_knows_which_end_a_finger_takes_hold_of();
  a_tiny_dial_turns_to_the_finger();
  a_dial_follows_a_finger_through_the_middle();
  a_dial_that_waits_may_be_changed();
  a_dial_of_any_range_leaves_its_ends();
  a_dial_turns_at_lvgls_mark_for_no_value();
  a_dials_ring_and_knob_are_as_large_as_the_docs_say();
  lvgl_can_cut_every_corner_that_is_left();
  what_is_too_large_is_drawn_less_round_or_not_at_all();
  a_border_below_zero_is_none();
  a_radius_below_zero_is_a_square_corner();
  a_large_led_has_no_shadow();
  a_bar_looks_the_same_with_less_of_its_layer();
  a_share_adds_nothing_to_a_box_as_large_as_its_content();
  the_component_runtime_can_change_either_side();
  lv_indev_delete(g_finger);
  the_renderer_is_found_by_its_name();
  const int rc = report("test_degenerate");
  host_lvgl_end();
  return rc;
}
