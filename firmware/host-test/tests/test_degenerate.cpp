// test_degenerate.cpp — widgets with no size, no range, and nothing in them.
//
// LVGL divides by sizes and ranges in many places, and most of them ask first whether
// that is zero. An integer division by zero resets the board, and one prop from a script
// is enough to get there. So every kind of widget is put into every state here that
// leaves it nothing to divide by, in each way that a script can, and is then laid out,
// drawn, touched and deleted. UBSan ends the suite at the first division by zero, and
// ASan where a size that is negative makes LVGL write past a buffer. The case that was
// running is the last RUN line.

#include <lvgl.h>
#include <lvgl_private.h>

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
    {"slider", "", "range: [3e9, 4e9], value: 0, w: 6, h: 4"},
    {"arc", "", "angles: [90, 90]"}, {"arc", "", "angles: [0, 360]"}, {"arc", "", "angles: [0, 0], range: [5, 5]"},
    {"arc", "", "w: 21, h: 21, pad: 10"}, {"arc", "", "w: 22, h: 22, pad: 10"},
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
    {"roller", "", "options: []"}, {"roller", "", "options: [], infinite: true, w: 0"}, {"roller", "", "h: 0, visibleRows: 1"},
    {"dropdown", "", "options: []"}, {"dropdown", "", "options: [], w: 0, h: 0"},
    {"spinner", "", "duration: 0"}, {"spinner", "", "sweep: 0"}, {"spinner", "", "duration: 0, sweep: 0, w: 0, h: 0"},
    {"spinner", "", "sweep: 360"},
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
    const tag = ")JS" + k.tag + R"JS(";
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
  std::string problem = js_value("(() => { try { w.bounds(); w.value(w.value()); w.set({ pad: 0 }); w.set({ " + std::string(s.props) +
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
  const std::string missed = js_value("Object.keys(lv).filter(n => typeof lv[n] === 'function' && !['screen', 'size', 'timer', " +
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
  lv_indev_delete(g_finger);
  const int rc = report("test_degenerate");
  host_lvgl_end();
  return rc;
}
