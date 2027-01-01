// test_screen.cpp — the screen object, which is a widget and is in none.
//
// It is the one widget that every app has and that outlives each of them. LVGL's code for a
// widget often looks at what the widget is in, and a script can give the screen any prop and
// call any method on it. So all of them are tried here, with every kind of widget on it and
// with none, each followed by another script. That one is to have a screen like one that
// LVGL has just made, whatever the last script or a finger did to it.

#include <lvgl.h>

#include <string>

#include "src/core/lv_obj_event_private.h"
#include "src/core/lv_obj_private.h"
#include "src/core/lv_obj_style_private.h"

#include "../../boards/waveshare-s3-touch-147/board_pins.h"
#include "host_test.h"
#include "jsvm_internal.h"

using namespace host_test;

namespace {

lv_point_t g_at;
bool g_down;

void make_finger() {
  lv_indev_t *finger = lv_indev_create();
  lv_indev_set_type(finger, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(finger, [](lv_indev_t *, lv_indev_data_t *d) {
    d->point = g_at;
    d->state = g_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
  });
}

void put_down(int32_t x, int32_t y) {
  g_at = {x, y};
  g_down = true;
  host_tick(40);
}

void move_up(int32_t by) {
  for (int i = 0; i < 5; i++) {
    g_at.y -= by;
    host_tick(20);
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

// What was last drawn.
uint16_t g_panel[SCREEN_W * SCREEN_H];

void flush_to_panel(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
  const size_t w = lv_area_get_width(area);
  for (int32_t y = area->y1; y <= area->y2; y++, px += w * 2) memcpy(&g_panel[y * SCREEN_W + area->x1], px, w * 2);
  lv_display_flush_ready(disp);
}

uint16_t color_at(int32_t x, int32_t y) { return g_panel[y * SCREEN_W + x]; }

void stop() {
  jsvm_stop();
  host_settle();
}

// What a script gets for an expression, or the message of what it throws.
std::string js_value(const std::string &expr) {
  const size_t mark = host_serial_mark();
  jsvm_repl_line(("(() => { let v; try { v = " + expr + "; } catch (e) { v = e.message; } console.log('js=' + v); })()").c_str());
  const std::string got = host_serial_since(mark);
  const size_t at = got.find("js=");
  return at == std::string::npos ? "(nothing)" : got.substr(at + 3, got.find('\n', at) - at - 3);
}

void check_same(const std::string &name, const std::string &got, const std::string &want) {
  if (got == want) ok(name.c_str());
  else bad(name.c_str(), "got " + got + ", want " + want);
}

// All that LVGL keeps about a screen and that is not about what is on it. The layer's own
// mark for a widget that a script has had is the one thing left out.
std::string state_of(lv_obj_t *screen) {
  lv_obj_update_layout(screen);
  std::string out;
  const auto add = [&](const char *name, int64_t n) { out += std::string(out.empty() ? "" : ", ") + name + " " + std::to_string(n); };
  add("flags", screen->flags & ~kJsvmScriptFlag);
  add("state", screen->state);
  add("x1", screen->coords.x1);
  add("y1", screen->coords.y1);
  add("x2", screen->coords.x2);
  add("y2", screen->coords.y2);
  add("has user data", screen->user_data != nullptr);
  add("children", lv_obj_get_child_count(screen));
  add("handlers", lv_obj_get_event_count(screen));
  add("scroll x", lv_obj_get_scroll_x(screen));
  add("scroll y", lv_obj_get_scroll_y(screen));
  add("scrollbar", lv_obj_get_scrollbar_mode(screen));
  add("scroll dir", lv_obj_get_scroll_dir(screen));
  add("snap x", lv_obj_get_scroll_snap_x(screen));
  add("snap y", lv_obj_get_scroll_snap_y(screen));
  add("click area", screen->spec_attr ? screen->spec_attr->ext_click_pad : 0);
  add("draw area", screen->spec_attr ? screen->spec_attr->ext_draw_size : 0);
  add("glides", lv_anim_get(screen, nullptr) != nullptr);
  // The theme's are the same objects for every widget, and a script's are each its own.
  for (uint32_t i = 0; i < screen->style_cnt; i++) {
    const lv_obj_style_t &s = screen->styles[i];
    add(s.is_local ? "own style" : s.is_trans ? "style on its way" : "style", reinterpret_cast<intptr_t>(s.style));
    add("for", s.selector);
  }
  return out;
}

std::string g_new;  // state_of() a screen that LVGL has just made

void check_next_has_a_new_one(const std::string &after) {
  stop();
  run_script("");
  check_same("a new screen after " + after, state_of(lv_screen_active()), g_new);
  stop();
}

// Each prop that the board asks a props object for, with what to go between.
struct Row { const char *key, *values[6]; };
const Row kProps[] = {
    {"w", {"50", "0", "-7", "'50%'", "'content'", "'100%'"}},
    {"h", {"50", "0", "-7", "'50%'", "'content'", "'100%'"}},
    {"align", {"'center'", "'bottom-right'", "'top-left'"}},
    {"x", {"30", "-400", "0"}},
    {"y", {"30", "-400", "0"}},
    {"text", {"'a'", "''"}},
    {"bg", {"'#ff8800'", "'none'", "'theme'"}},
    {"color", {"'#ff8800'"}},
    {"font", {"40", "14"}},
    {"fixedDigits", {"true", "false"}},
    {"range", {"[0, 5]", "[5, 0]"}},
    {"value", {"3", "true", "'a'"}},
    {"pad", {"20", "1e9", "-1e9", "0"}},
    {"radius", {"40", "1e9", "-4"}},
    {"scroll", {"false", "true", "false"}},
    {"hidden", {"true", "false", "true"}},
    {"flex", {"'row'", "'column-wrap'", "'none'", "'row-wrap'", "'column'"}},
    {"flexAlign", {"'center'", "['between', 'end']"}},
    {"border", {"5", "1e9", "-4"}},
    {"borderColor", {"'#ff8800'"}},
    {"clickable", {"false", "true", "false"}},
    {"textAlign", {"'right'", "'theme'", "'center'"}},
    {"gap", {"40", "1e9", "'theme'", "7"}},
    {"opacity", {"0.5", "0", "'theme'", "0.9"}},
};

// Every method there is, and what the screen makes of it: null for one that returns a widget,
// which is the screen again.
struct Method { const char *name, *args, *want; };
const Method kMethods[] = {
    {"set", "{}", nullptr},
    {"on", "'click', () => {}", nullptr},
    {"on", "'change', () => {}", nullptr},
    {"value", "", "undefined"},
    {"value", "3", nullptr},
    {"add", "'a'", "add() only works on lv.list widgets"},
    {"addTab", "'a'", "addTab() only works on lv.tabview widgets"},
    {"push", "1", "push() only works on lv.chart widgets"},
    {"target", "null", "target() only works on lv.keyboard widgets"},
    {"open", "", "open() only works on lv.dropdown widgets"},
    {"close", "", "close() only works on lv.dropdown widgets"},
    {"isOpen", "", "isOpen() only works on lv.dropdown widgets"},
    {"clean", "", nullptr},
    {"delete", "", "the screen cannot be deleted (use .clean())"},
    {"index", "", "-1"},
    {"index", "0", nullptr},
    {"index", "-1", nullptr},
    {"index", "5", nullptr},
    {"bounds", "", "[object Object]"},
};

// One of every kind, with sizes that ask the screen for its own, and as they are made.
const char *kFill = R"JS(
  globalThis.fill = () => {
    const made = Object.keys(lv).filter(k => !["screen", "size", "textWidth", "timer", "symbol"].includes(k));
    for (const k of made) for (const props of [{}, { w: "50%", h: "50%", align: "center" }]) lv[k](lv.screen(), props);
    return made.length;
  };
)JS";

void the_tables_have_all_there_is() {
  run_script("");
  std::string props, methods;
  for (const Row &r : kProps) props += std::string(props.empty() ? "" : ",") + r.key;
  check_same("every prop has a row, in the order they are read",
             js_value("(() => { const keys = []; lv.screen().set(new Proxy({}, { get(t, k) { keys.push(k); } })); return keys; })()"), props);
  for (const Method &m : kMethods)
    if (("," + methods + ",").find("," + std::string(m.name) + ",") == std::string::npos) methods += (methods.empty() ? "" : ",") + std::string(m.name);
  check_same("every method has a row",
             js_value("Object.getOwnPropertyNames(Object.getPrototypeOf(lv.screen())).sort()"),
             js_value("'" + methods + "'.split(',').sort()"));
  stop();
}

// What is there when the prop comes, and what is made after it.
const struct { const char *name; bool before, after; } kTimes[] = {
    {"with nothing on it", false, false}, {"before the widgets", false, true}, {"after them", true, false}};

void any_prop_can_be_set() {
  for (const Row &r : kProps) {
    for (const auto &t : kTimes) {
      run_script(kFill);
      if (t.before) js_value("fill()");
      host_tick(40);
      for (const char *v : r.values) {
        if (!v) break;
        const std::string set = std::string("{ ") + r.key + ": " + v + " }";
        check_same("set " + set + " " + t.name, js_value("typeof lv.screen().set(" + set + ")"), "object");
        if (lv_obj_has_flag(lv_screen_active(), LV_OBJ_FLAG_HIDDEN)) bad(("set " + set).c_str(), "LVGL has a hidden screen");
        host_tick(40);
        draw_a_frame();
        if (t.after) check_same("and every kind can be made on it", js_value("fill() > 15"), "true");
        host_tick(40);
        draw_a_frame();
      }
      check_next_has_a_new_one(std::string(r.key) + ", " + t.name);
    }
  }
}

void any_method_can_be_called() {
  for (const Method &m : kMethods) {
    const std::string call = std::string("lv.screen().") + m.name + "(" + m.args + ")";
    for (const bool full : {false, true}) {
      run_script(kFill);
      if (full) js_value("fill()");
      host_tick(40);
      if (m.want) check_same(call, js_value(call), m.want);
      else check_same(call, js_value(call + ".index()"), "-1");
      host_tick(40);
      draw_a_frame();
      check_same("and every kind can be made on it", js_value("fill() > 15"), "true");
      draw_a_frame();
      check_next_has_a_new_one(call + (full ? ", with widgets on it" : ""));
    }
  }
}

void hidden_is_nothing_to_the_screen() {
  run_script(R"JS(
    globalThis.heard = [];
    const s = lv.screen();
    for (const e of ["press", "click"]) s.on(e, () => heard.push(e));
    s.set({ hidden: true, pad: 9 });
    globalThis.child = lv.box(s, { w: 40, h: 20 });
  )JS");
  check("LVGL has no hidden screen", !lv_obj_has_flag(lv_screen_active(), LV_OBJ_FLAG_HIDDEN));
  check_same("what came with it is set, and what is on it is laid out",
             js_value("(b => [b.x, b.y, b.w, b.h])(child.bounds())"), "9,9,40,20");
  put_down(160, 90);
  js_value("lv.screen().set({ hidden: true })");
  lift();
  check_same("a finger on it is left alone", js_value("heard"), "press,click");
  check_same("and it can be shown", js_value("lv.screen().set({ hidden: false }).index()"), "-1");
  check_same("while a widget on it is hidden", js_value("child.set({ hidden: true }).index()"), "0");
  check("as LVGL has it", lv_obj_has_flag(lv_obj_get_child(lv_screen_active(), 0), LV_OBJ_FLAG_HIDDEN));
  check_next_has_a_new_one("hidden, with a finger on it");
}

// As the docs have it: a size and an align are nothing to it, and x and y move it with what
// is on it.
void a_screen_keeps_its_size_and_can_be_moved() {
  const char *kPlaces = "(() => { const all = [lv.screen(), ...kids]; return all.map(w => (b => [b.x, b.y, b.w, b.h])(w.bounds())).join(' '); })()";
  const char *kKids = "globalThis.kids = [lv.box(lv.screen(), { w: '50%', h: '100%' }), lv.box(lv.screen(), { w: 20, h: 20, align: 'center' })];";
  const char *kAsMade = "0,0,320,172 0,0,160,172 150,76,20,20";
  for (const char *props : {"{}", "{ w: 50, h: 50 }", "{ w: '50%', h: '10%' }", "{ w: 'content', h: 'content' }", "{ align: 'center' }"}) {
    for (const bool first : {true, false}) {
      const std::string set = std::string("lv.screen().set(") + props + ");";
      run_script((first ? set + kKids : kKids + set).c_str());
      check_same(std::string("the screen with ") + props, js_value(kPlaces), kAsMade);
      stop();
    }
  }
  run_script((std::string(kKids) + "lv.screen().set({ x: 30, y: -10 })").c_str());
  check_same("the screen with { x: 30, y: -10 }", js_value(kPlaces), "30,-10,320,172 30,-10,160,172 180,66,20,20");
  draw_a_frame();
  check("it is drawn there", color_at(30, 0) != 0xffff && color_at(319, 161) != 0xffff);
  check("and what it has left is white", color_at(29, 0) == 0xffff && color_at(30, 162) == 0xffff);
  stop();
}

// All of it at once, with a finger that is still down, one that has thrown it and one that
// has only touched it.
void nothing_reaches_the_next_script() {
  const char *kAll = R"JS(
    const s = lv.screen().set({ x: 9, y: -7, w: "content", h: 40, align: "center", text: "a", bg: "#ff8800", color: "#00ff00",
      font: 28, fixedDigits: true, range: [1, 2], value: 1, pad: 12, radius: 30, hidden: true, flex: "column",
      flexAlign: ["start", "center"], border: 3, borderColor: "#0000ff", textAlign: "right", gap: 20, opacity: 0.5 });
    for (const e of ["press", "pressing", "click", "release", "longpress", "change", "ready", "cancel"]) s.on(e, () => {});
    for (let i = 0; i < 20; i++) lv.label(s, { text: "row " + i });
  )JS";
  run_script(kAll);
  check("the screen is not as it was made while a script has it", state_of(lv_screen_active()) != g_new);
  check_next_has_a_new_one("all props and handlers");

  run_script((std::string(kAll) + "s.set({ scroll: false, clickable: false })").c_str());
  check_next_has_a_new_one("all props, without touch");

  run_script("");
  put_down(160, 90);
  lift();
  host_tick(400);
  check_next_has_a_new_one("a tap on a bare one");

  for (const bool lifted : {false, true}) {
    run_script(kAll);
    host_tick(40);
    put_down(160, 150);
    move_up(14);
    if (lifted) lift();
    check("the finger has scrolled it", lv_obj_get_scroll_y(lv_screen_active()) > 0);
    check_next_has_a_new_one(lifted ? "a throw" : "a drag that goes on");
    lift();
  }
}

}  // namespace

int main() {
  host_lvgl_begin();
  lv_display_set_flush_cb(lv_display_get_default(), flush_to_panel);
  make_finger();
  lv_obj_t *made = lv_obj_create(nullptr);
  g_new = state_of(made);
  lv_obj_delete(made);

  the_tables_have_all_there_is();
  any_prop_can_be_set();
  any_method_can_be_called();
  hidden_is_nothing_to_the_screen();
  a_screen_keeps_its_size_and_can_be_moved();
  nothing_reaches_the_next_script();

  const int rc = report("test_screen");
  host_lvgl_end();
  return rc;
}
