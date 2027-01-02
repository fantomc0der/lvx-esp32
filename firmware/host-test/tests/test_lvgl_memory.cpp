// test_lvgl_memory.cpp — what a script gets when LVGL's heap runs out.
//
// This suite alone runs LVGL on the heap the board gives it, sizes and all, where the
// others give it malloc(). An allocation that fails in it calls jsvm_lvgl_failed(), as on
// the board, and the host's esp_restart() ends the process unless a test asked for one. So
// a script that gets past the layer's checks fails this suite by ending it.
//
// The sizes are the board's and the widgets are not: pointers are twice as long here. How
// many fit says nothing about the board.

#include <lvgl.h>

#include "host_test.h"
#include "jsvm_internal.h"
#include "stubs/esp_system.h"
#include "stubs/freertos/task.h"

using namespace host_test;

static size_t heap_size() {
  lv_mem_monitor_t mon;
  lv_mem_monitor(&mon);
  return mon.total_size;
}

// Draws the whole screen, which is what LVGL needs the memory for that is left.
static void draw() {
  lv_obj_invalidate(lv_screen_active());
  lv_refr_now(nullptr);
}

// Runs a script and leaves it running. It has to evaluate.
static void start(const char *name, const std::string &src) {
  if (!run_script(src.c_str(), "/apps/memory.js")) bad(name, "script evaluation threw");
}

static void stop() {
  jsvm_stop();
  host_settle();
}

static uint32_t widgets_in(lv_obj_t *obj) {
  uint32_t n = 1;
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) n += widgets_in(lv_obj_get_child(obj, i));
  return n;
}

static uint32_t timers() {
  uint32_t n = 0;
  for (lv_timer_t *t = lv_timer_get_next(nullptr); t; t = lv_timer_get_next(t)) n++;
  return n;
}

// Runs a call in the script that is there, which has to be refused and to leave everything as
// it was: the widgets, the timers, and LVGL's free memory to the byte.
static void check_refused(const std::string &name, const std::string &call) {
  lv_mem_monitor_t before, after;
  lv_mem_monitor(&before);
  const uint32_t had_widgets = widgets_in(lv_screen_active()), had_timers = timers();
  const size_t mark = host_serial_mark();
  jsvm_repl_line(("try { " + call + "; console.log('call=went through'); } catch (e) { console.log('call=' + e.name); }").c_str());
  check_printed((name + " is refused").c_str(), mark, "call", "RangeError");
  check_eq((name + " makes no widget when it is refused").c_str(), widgets_in(lv_screen_active()), had_widgets);
  check_eq((name + " makes no timer when it is refused").c_str(), timers(), had_timers);
  lv_mem_monitor(&after);
  check_eq((name + " takes no memory when it is refused").c_str(), after.free_size, before.free_size);
}

// What each script below starts with.
static const char kPrelude[] = R"js(
const scr = lv.screen();
const text = n => "a".repeat(n);
// Calls fn until it throws, and answers how often it did not.
function until(fn, most) {
  for (let n = 0; n < (most || 100000); n++) {
    try { fn(n); }
    catch (e) {
      if (!(e instanceof RangeError)) throw e;
      return n;
    }
  }
  throw new Error("it never ends");
}
)js";

// A text that LVGL has the bytes for, in one piece, and that leaves too few to draw with. This
// comes first, while nothing divides the heap, and has all of it in the first script already.
static void a_text_leaves_room_to_draw() {
  const size_t mark = host_serial_mark();
  start("a long text", std::string(kPrelude) + R"js(
    const label = lv.label(scr), all = sys.info().lvglFree;
    for (let i = 0; i < 300; i++) lv.label(scr, { text: "l" });  // more than internal RAM has
    const most = sys.info().lvglFree - all / 4;
    const says = n => { try { label.set({ text: text(n | 0) }); return "ok"; } catch (e) { return e.name; } };
    console.log("room=" + [says(most + 16000), says(most - 12000)]);
  )js");
  check_printed("a text that would leave less than a quarter of the heap is refused", mark, "room", "RangeError,ok");
  stop();
}

static void the_heap_grows_once() {
  start("the heap", "");
  const size_t size = heap_size();
  check("LVGL has the memory the board's lv_conf.h promises it",
        size > (LV_MEM_SIZE + LV_MEM_POOL_EXPAND_SIZE) * 9 / 10);
  stop();
  start("the heap again", "");
  check_eq("and no more after the next script", heap_size(), size);
  stop();
}

// Everything that makes something new, as a function of the holder and a number.
static const struct { const char *name, *holder, *make; } kMade[] = {
    {"obj", "lv.obj(scr)", "lv.obj(at)"},
    {"button", "lv.obj(scr)", "lv.button(at, { text: 'b' + i })"},
    {"label", "lv.obj(scr)", "lv.label(at, { text: 'l' + i })"},
    {"slider", "lv.obj(scr)", "lv.slider(at)"},
    {"switch", "lv.obj(scr)", "lv.switch(at)"},
    {"arc", "lv.obj(scr)", "lv.arc(at)"},
    {"list", "lv.obj(scr)", "lv.list(at)"},
    {"chart", "lv.obj(scr)", "lv.chart(at, { points: 1024 })"},
    {"tabview", "lv.obj(scr)", "lv.tabview(at)"},
    {"textarea", "lv.obj(scr)", "lv.textarea(at)"},
    {"keyboard", "lv.obj(scr)", "lv.keyboard(at)"},
    {"bar", "lv.obj(scr)", "lv.bar(at)"},
    {"checkbox", "lv.obj(scr)", "lv.checkbox(at, { text: 'c' + i })"},
    {"roller", "lv.obj(scr)", "lv.roller(at, { options: ['a', 'b'], infinite: true })"},
    {"dropdown", "lv.obj(scr)", "lv.dropdown(at, { options: ['a', 'b'] })"},
    {"spinner", "lv.obj(scr)", "lv.spinner(at)"},
    {"led", "lv.obj(scr)", "lv.led(at)"},
    {"box", "lv.obj(scr)", "lv.box(at)"},
    {"list row", "lv.list(scr, { w: '100%', h: '100%' })", "at.add('r' + i)"},
    {"tab", "lv.tabview(scr)", "at.addTab('t' + i)"},
    {"timer", "lv.obj(scr)", "lv.timer(1e6, () => {})"},
};

static void making_too_many_throws() {
  for (auto &m : kMade) {
    const std::string name = std::string("too many of ") + m.name;
    start(name.c_str(), std::string(kPrelude) + "const at = " + m.holder + ", i = 0, shown = lv.label(scr, { text: 'x' });\n" +
                            "globalThis.made = until(i => " + m.make + ");\n"
                            "globalThis.again = until(i => " + m.make + ");\n");
    draw();
    size_t mark = host_serial_mark();
    jsvm_repl_line("console.log('stopped=' + (made > 30 && again <= 1))");
    check_printed((name + " is a RangeError, and the screen is drawn").c_str(), mark, "stopped", "true");
    jsvm_repl_line((std::string("until(() => ") + m.make + ")").c_str());  // drawing can free a little
    check_refused(std::string("one more ") + m.name, m.make);
    mark = host_serial_mark();
    jsvm_repl_line("shown.set({ text: 'changed' }).on('click', () => {}); console.log('changed=' + (shown.bounds().w > 20))");
    check_printed((name + " leaves what is there open to change").c_str(), mark, "changed", "true");
    stop();
  }
}

static void deleting_makes_room() {
  start("deleting", std::string(kPrelude) + R"js(
    const at = lv.obj(scr);
    until(() => lv.label(at, { text: "l" }));
    at.clean();
    until(() => lv.label(at, { text: "l" }));
  )js");
  draw();
  stop();
  const size_t mark = host_serial_mark();
  start("the next script", std::string(kPrelude) + "console.log('next=' + (until(() => lv.label(scr, { text: 'l' })) > 500))");
  check_printed("a script after one that used it all has it all", mark, "next", "true");
  stop();
}

// Longer and longer texts, each on a widget of its own, up to the first that is refused. That
// one has to change nothing, and none before it may be more than LVGL can hold.
static const struct { const char *name, *make, *set, *read; } kTexts[] = {
    {"a label's text", "lv.label(scr, { text: 'was' })", "w.set({ text: t })", "0"},
    {"a new label's text", "lv.label(scr)", "lv.label(scr, { text: t }).delete()", "0"},
    {"a button's text", "lv.button(scr)", "w.set({ text: t })", "0"},
    {"a checkbox's text", "lv.checkbox(scr)", "w.set({ text: t })", "0"},
    {"a list row's text", "lv.list(scr)", "w.add(t).delete()", "0"},
    {"a tab's name", "lv.tabview(scr)", "w.addTab(t).delete()", "0"},
    {"a field's placeholder", "lv.textarea(scr)", "w.set({ placeholder: t })", "0"},
    {"a field's text", "lv.textarea(scr, { value: 'was' })", "w.set({ value: t })", "w.value().length"},
    {"a password", "lv.textarea(scr, { value: 'was', password: true })", "w.set({ value: t })", "w.value().length"},
    {"a password from .value()", "lv.textarea(scr, { value: 'was', password: true })", "w.value(t)", "w.value().length"},
    {"a new password", "lv.textarea(scr)", "lv.textarea(scr, { value: t, password: true }).delete()", "0"},
    {"a dropdown's options", "lv.dropdown(scr, { options: ['was'] })", "w.set({ options: [t, 'b'] })", "0"},
    {"a roller's options", "lv.roller(scr, { options: ['was'] })", "w.set({ options: [t, 'b'] })", "0"},
    {"an endless roller's options", "lv.roller(scr, { infinite: true, options: ['was'] })", "w.set({ options: [t] })", "0"},
    {"a new endless roller's options", "lv.roller(scr)", "lv.roller(scr, { infinite: true, options: [t] }).delete()", "0"},
};

static void a_text_too_long_throws() {
  for (auto &t : kTexts) {
    const size_t mark = host_serial_mark();
    start(t.name, std::string(kPrelude) + R"js(
      let last = 3, stopped = false, w, t;
      for (let n = 1000; n < 4e6 && !stopped; n = n * 5 >> 2) {
        scr.clean();
        w = )js" + t.make + R"js(;
        t = text(n);
        const was = )js" + t.read + R"js(;
        try { )js" + t.set + R"js(; last = n; }
        catch (e) {
          if (!(e instanceof RangeError)) throw e;
          stopped = )js" + t.read + R"js( === was;
        }
      }
      console.log("refused=" + (stopped && last > 2000 || last));
    )js");
    check_printed((std::string(t.name) + " is held to what LVGL has room for").c_str(), mark, "refused", "true");
    check_refused(t.name, t.set);
    stop();
  }
}

// These make LVGL copy a text that is there already.
static void a_mode_too_dear_throws() {
  const size_t mark = host_serial_mark();
  start("a mode", std::string(kPrelude) + R"js(
    const field = lv.textarea(scr), roller = lv.roller(scr);
    const refused = fn => { try { fn(); return false; } catch (e) { if (e instanceof RangeError) return true; throw e; } };
    let ok = 0;
    for (let n = 1000; ; n = n * 5 >> 2) {
      roller.set({ infinite: false, options: [text(n)] });
      if (refused(() => roller.set({ infinite: true }))) { ok++; break; }
    }
    roller.delete();
    for (let n = 1000; ; n = n * 5 >> 2) {
      field.set({ password: false, value: text(n) });
      if (refused(() => field.set({ password: true }))) { ok++; break; }
    }
    console.log("modes=" + ok);
  )js");
  check_printed("a password or an endless roller out of a long text is held to it as well", mark, "modes", "2");
  check_refused("a password out of a long text", "field.set({ password: true })");
  stop();
}

// Changes go on after new things stop, and stop in their turn while there is room to draw.
static void changes_stop_later() {
  const size_t mark = host_serial_mark();
  start("changes", std::string(kPrelude) + R"js(
    const at = lv.obj(scr), all = [];
    until(() => all.push(lv.label(at, { text: "l" })));
    const before = sys.info().lvglFree;
    const n = until(i => all[i % all.length].set({ text: text(500 + i) }));
    const after = sys.info().lvglFree;
    console.log("changes=" + (n > 100 && after < before * 0.7 && after > before * 0.3));
  )js");
  check_printed("changes go on for a while after new things stop, and leave room to draw", mark, "changes", "true");
  stop();
}

static void a_timer_is_not_restarted_without_room() {
  const size_t mark = host_serial_mark();
  start("a timer", std::string(kPrelude) + R"js(
    const at = lv.obj(scr), all = [], stopped = lv.timer(1000, () => {}), running = lv.timer(1000, () => {});
    stopped.stop();
    until(() => all.push(lv.label(at, { text: "l" })));
    until(i => all[i % all.length].set({ text: text(100 + i) }));
    until(i => all[all.length - 1 - i].on("press", () => {}));
    const says = fn => { try { fn(); return "ok"; } catch (e) { return e.name; } };
    globalThis.timers = () => console.log("timers=" + [() => stopped.restart(), () => running.restart(), () => at.on("click", () => {}),
                             () => at.delete(), () => stopped.restart()].map(says));
  )js");
  check_refused("a handler", "all[0].on('click', () => {})");
  check_refused("a timer that is started again", "stopped.restart()");
  jsvm_repl_line("timers()");
  check_printed("what needs memory is refused then, and what does not is not", mark, "timers",
                "RangeError,ok,RangeError,ok,ok");
  stop();
}

// What is open can be closed all the same, and to ask takes nothing.
static void a_list_is_not_opened_without_room() {
  const size_t mark = host_serial_mark();
  start("a dropdown's list", std::string(kPrelude) + R"js(
    const shut = lv.dropdown(scr, { options: ["a", "b"] }), open = lv.dropdown(scr, { x: 160, options: ["a", "b"] }).open();
    const at = lv.obj(scr, { w: 1, h: 1 }), all = [];
    until(() => all.push(lv.label(at, { text: "l" })));
    until(i => all[i % all.length].set({ text: text(100 + i) }));
    globalThis.fill = event => { until(i => all[all.length - 1 - i].on(event, () => {})); };
    fill("press");
    globalThis.lists = () => console.log("lists=" + [shut.isOpen(), open.isOpen(), open.close().isOpen()]);
  )js");
  draw();
  jsvm_repl_line("fill('click')");  // what drawing the open list has given back
  check_refused("a dropdown's list", "shut.open()");
  jsvm_repl_line("lists()");
  check_printed("one that is open closes without room", mark, "lists", "false,true,false");
  draw();
  stop();
}

// LVGL draws the round ends of an arc from a square of memory as wide as its line, or as half
// the arc. For these that would be 160 KB each, and they are drawn with little left.
static void a_wide_arc_is_drawn_in_what_is_left() {
  start("wide arcs", std::string(kPrelude) + R"js(
    const at = lv.obj(scr, { w: 1, h: 1 }), all = [];
    for (const x of [-700, 0]) lv.arc(scr, { x, y: -100, w: 800, h: 800, arcWidth: 1e9, value: 30 });
    until(() => all.push(lv.label(at, { text: "l" })));
    until(i => all[i % all.length].set({ text: text(500 + i) }));
  )js");
  draw();
  check("arcs with a line as wide as can be are drawn with the memory nearly full", true);
  stop();
}

// An opacity is no layer, which for one box over the whole screen would be 220 KB.
static void an_opacity_is_drawn_in_what_is_left() {
  start("boxes that can be seen through", std::string(kPrelude) + R"js(
    let at = scr;
    for (let i = 0; i < 9; i++) at = lv.box(at, { w: "100%", h: "100%", bg: "#204060", opacity: 0.9 });
    lv.button(at, { text: "a button", disabled: true });
    const all = [], small = lv.obj(scr, { w: 1, h: 1 });
    until(() => all.push(lv.label(small, { text: "l" })));
    until(i => all[i % all.length].set({ text: text(500 + i) }));
  )js");
  draw();
  check("nine boxes with an opacity and a disabled button are drawn with the memory nearly full", true);
  stop();
}

static size_t free_bytes() {
  lv_mem_monitor_t mon;
  lv_mem_monitor(&mon);
  return mon.free_size;
}

// How often the board has said that it left something out.
static int left_out(size_t mark) {
  const std::string said = host_serial_since(mark), line = ", so it is left out\n";
  int n = 0;
  for (size_t at = said.find(line); at != std::string::npos; at = said.find(line, at + 1)) n++;
  return n;
}

// The shadow of an LED or a round button, and the round corners of what is larger than LVGL
// can cut, take memory by the radius, and the filled part of a bar by its size. Several of
// these used to restart the board. What takes more than there is, is left out and said once.
static void a_huge_widget_is_drawn_in_what_is_left() {
  static const struct { const char *make; int left_out; } kHuge[] = {
      {"lv.led(scr, { w: 3000, h: 3000 })", 1}, {"lv.led(scr, { w: 224, h: 224 })", 0}, {"lv.led(scr, { w: 200, h: 200 })", 0},
      {"lv.button(scr, { w: 3000, h: 3000 })", 0},
      {"lv.button(scr, { w: 3000, h: 3000, radius: 32767 })", 0}, {"lv.button(scr, { w: 240, h: 240, radius: 32767 })", 0},
      {"lv.obj(scr, { w: 1842, h: 1842, radius: 32767, bg: '#204060' })", 0}, {"lv.arc(scr, { w: 1842, h: 1842, value: 50 })", 0},
      {"lv.slider(scr, { w: 3000, h: 3000 })", 0}, {"lv.switch(scr, { w: 3000, h: 3000 })", 0}, {"lv.spinner(scr, { w: 1842, h: 1842 })", 0},
      {"lv.bar(scr, { w: 600, h: 600, value: 20 })", 0}, {"lv.slider(scr, { w: 600, h: 600, value: 20 })", 0},
      {"lv.bar(scr, { w: 1844, h: 1844, value: 3 })", 0}, {"lv.slider(scr, { w: 3000, h: 3000, value: 20 })", 0},
      {"lv.bar(scr, { w: 320, h: 172, value: 30 })", 0},
  };
  for (const auto &huge : kHuge) {
    const std::string name = std::string("with the memory nearly full, ") + huge.make;
    size_t mark = host_serial_mark();
    start(huge.make, std::string(kPrelude) + "const at = lv.obj(scr, { w: 1, h: 1 }), all = [];\n" + huge.make + ";\n" + R"js(
      until(() => all.push(lv.label(at, { text: "l" })));
      until(i => all[i % all.length].set({ text: text(500 + i) }));
    )js");
    draw();
    draw();
    check_eq((name + " is drawn, but for what is too large").c_str(), left_out(mark), huge.left_out);
    stop();
  }
}

// Full-size lists with round corners each draw their children in a layer, and all of those are
// there at the same time. At some depth the next one does not fit, and nor does what is in the
// last one that did. None of it may be left behind.
static void layers_inside_one_another_are_left_out() {
  static const char *const kInside[] = {
      "lv.button(at, { text: 'b' })", "lv.led(at, { w: 150, h: 150 })", "lv.box(at, { w: 1842, h: 1842, radius: 921, bg: '#204060' })",
      "lv.box(at, { w: 1842, h: 1842, radius: 921, border: 3 })", "lv.arc(at, { w: 900, h: 900, x: -300, arcWidth: 100, value: 50 })",
      "lv.bar(at, { w: 1842, h: 1842, value: 20 })",
  };
  for (const char *inside : kInside) {
    for (const bool full : {false, true}) {
      const std::string name = std::string(inside) + (full ? " in lists, with the memory nearly full" : " in lists");
      int first = 0, more_than_two = 0, kept = 0;
      for (int lists = 1; lists <= 46; lists++) {
        size_t mark = host_serial_mark();
        start(name.c_str(), std::string(kPrelude) + "let at = scr;\nfor (let i = 0; i < " + std::to_string(lists) +
                                "; i++) at = lv.list(at, { w: '100%', h: '100%', border: 0, pad: 0 });\n" + inside + ";\n" + (full ? R"js(
          const small = lv.obj(scr, { w: 1, h: 1 }), all = [];
          until(() => all.push(lv.label(small, { text: "l" })));
          until(i => all[i % all.length].set({ text: text(500 + i) }));
        )js" : ""));
        draw();
        const size_t before = free_bytes();
        draw();
        draw();
        if (free_bytes() != before) kept++;
        const int said = left_out(mark);
        if (said && !first) first = lists;
        if (said > 2) more_than_two++;
        stop();
      }
      printf("LAYERS %s: %d lists before something is left out\n", name.c_str(), first ? first - 1 : 46);
      check((name + ": something is left out at some depth").c_str(), first > 0);
      check_eq((name + ": which is said once for a layer and once for a shape").c_str(), more_than_two, 0);
      check_eq((name + ": and no frame keeps any memory").c_str(), kept, 0);
    }
  }
}

// Each shape with one free block of every size up to what it can take, and small ones for
// LVGL's lists. It has to be drawn or left out, and never to be begun without the memory.
static void a_shape_is_drawn_whole_or_not_at_all() {
  static const char *const kShapes[] = {
      "lv.led(scr, { w: 150, h: 150 })",  // a shadow
      "lv.arc(scr, { w: 300, h: 300, arcWidth: 100, value: 50, knob: false })",
      "lv.box(scr, { w: 1842, h: 1842, radius: 921, bg: '#204060' })",
      "lv.box(scr, { w: 1842, h: 1842, radius: 921, border: 3 })",
      "lv.bar(scr, { w: 320, h: 172, value: 30 })",  // a layer, and the mask that rounds it
      "lv.label(scr, { font: 40, text: 'W' })",      // a buffer for the letter
      "lv.label(scr, { font: 40, text: lv.symbol.eye_close })",  // and for the largest there is
  };
  constexpr size_t kStep = 512, kMost = 80 * 1024;
  for (const char *shape : kShapes) {
    int drawn = 0, left = 0;
    for (size_t room = 0; room <= kMost; room += kStep) {
      const size_t mark = host_serial_mark();
      start(shape, std::string("const scr = lv.screen();\n") + shape + ";");
      lv_obj_update_layout(lv_screen_active());
      void *block = lv_malloc(room + 1);
      std::vector<void *> small, rest;
      for (int i = 0; i < 100; i++) {
        small.push_back(lv_malloc(500));
        rest.push_back(lv_malloc(8));
      }
      for (size_t size = 64 * 1024; size >= 8; size /= 2) {
        while (void *p = lv_malloc(size)) rest.push_back(p);
      }
      for (void *p : small) lv_free(p);
      lv_free(block);
      draw();
      (left_out(mark) ? left : drawn)++;
      for (void *p : rest) lv_free(p);
      stop();
    }
    const std::string name = std::string("with one block of any size, ") + shape;
    check((name + " is left out where that is too small").c_str(), left > 0);
    check((name + " and drawn where it is not").c_str(), drawn > 0);
  }
}

// What is asked for before a text is drawn goes by the height of a line, and what LVGL then
// takes by the size of the letter. The largest of font 40 is the one that kShapes[] has.
static void a_line_of_text_says_how_large_its_letters_are() {
  static const lv_font_t *const kFonts[] = {&lv_font_montserrat_14, &lv_font_montserrat_16, &lv_font_montserrat_20,
                                            &lv_font_montserrat_28, &lv_font_montserrat_40};
  for (const lv_font_t *font : kFonts) {
    const int32_t line = lv_font_get_line_height(font);
    int letters = 0, too_large = 0;
    size_t most = 0;
    uint32_t largest = 0;
    for (uint32_t c = 1; c < 0x10000; c++) {
      lv_font_glyph_dsc_t g;
      if (!lv_font_get_glyph_dsc(font, &g, c, 0) || g.is_placeholder) continue;
      letters++;
      const size_t bytes = g.box_w * LV_ROUND_UP(g.box_h, 32);
      if (bytes > jsvm_letter_bytes(font)) too_large++;
      if (bytes > most) most = bytes, largest = c;
    }
    if (font == &lv_font_montserrat_40) check_eq("the largest letter is the one that is drawn in one block", largest, 0xF070);
    check("a font has its letters", letters > 100);
    check_eq(("none of a font with lines of " + std::to_string(line) + " pixels is larger than a line lets expect").c_str(), too_large, 0);
  }
}

static size_t deepest(lv_obj_t *obj) {
  size_t most = 0;
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
    const size_t below = deepest(lv_obj_get_child(obj, i));
    if (below > most) most = below;
  }
  return most + 1;
}

// LVGL draws and lays out what is in a widget by calling itself, on the stack of the task.
static void too_deep_throws() {
  static const struct { const char *name, *first, *deeper; } kDeeper[] = {
      {"boxes", "scr", "lv.obj(at, { w: '100%', h: '100%' })"},
      {"rows", "lv.list(scr)", "lv.list(at.add('row'))"},
      {"lists", "scr", "lv.list(at, { w: '100%', h: '100%', pad: 0 })"},
      {"tabs", "scr", "lv.tabview(at).addTab('tab')"},
  };
  host_set_task_stack(kJsvmTaskStackBytes);  // which is where the limit comes from
  for (auto &d : kDeeper) {
    const size_t mark = host_serial_mark();
    start(d.name, std::string(kPrelude) + "let at = " + d.first + ";\nuntil(() => { at = " + d.deeper + "; });\n" + R"js(
      // What is left takes a box or two, but never one that is deeper than the limit.
      const more = until(() => { at = lv.obj(at); });
      let said = "";
      try { lv.label(at); } catch (e) { said = e.message; }
      console.log("deep=" + (more < 4 && said.indexOf("inside one another") > 0));
    )js");
    check_printed((std::string("too many ") + d.name + " inside one another are a RangeError").c_str(), mark, "deep", "true");
    draw();
    // The last of them, and the label that a row or a tab button adds.
    const size_t levels = deepest(lv_screen_active());
    check((std::string("and ") + d.name + " go as deep as the docs say").c_str(), levels >= 45 && levels <= 52);
    stop();
  }

  // Of a row and a page, each is at the last level or past it.
  const size_t mark = host_serial_mark();
  start("the last level", std::string(kPrelude) + R"js(
    const boxes = [scr];
    until(() => boxes.push(lv.obj(boxes[boxes.length - 1])));
    const says = fn => { try { fn(); return "ok"; } catch (e) { return e.message; } };
    const over = says(() => lv.obj(boxes[boxes.length - 1]));
    const most = Number((/: (\d+) is the most/.exec(over) || [])[1]);
    const inside = (level, make, add) => says(() => { const w = make(boxes[level - 2]); add(w); }) === over ? "over" : "ok";
    const row = n => inside(n, at => lv.list(at), w => w.add("row")), page = n => inside(n, at => lv.tabview(at), w => w.addTab("tab"));
    console.log("last=" + [boxes.length === most, row(most), row(most - 1), page(most - 1), page(most - 2)]);
  )js");
  check_printed("the last level is the one that the message names, for a row and a page too", mark, "last",
                "true,over,ok,over,ok");
  jsvm_repl_line("scr.clean(); let deep = scr, list; for (let n = 0; n < most - 2; n++) deep = lv.obj(deep);");
  jsvm_repl_line("list = lv.list(deep); const tabs = lv.tabview(deep);");
  check_refused("a widget past the last level", "lv.label(list)");
  check_refused("a row past the last level", "list.add('row')");
  check_refused("a page past the last level", "tabs.addTab('tab')");
  stop();
  host_set_task_stack(kHostTaskStackBytes);
}

// What a board does when LVGL fails all the same. Nothing of LVGL's can be used after the
// second one, so this is the last test.
static void a_failure_restarts_the_board() {
  const char *how = nullptr;
  start("a layer", "");
  size_t mark = host_serial_mark();
  if (setjmp(host_restart.back) == 0) {
    host_restart.armed = true;
    lv_draw_buf_create(2000, 2000, LV_COLOR_FORMAT_ARGB8888, 0);
    host_restart.armed = false;
    bad("a layer LVGL has no memory for restarts the board", "it did not");
  } else {
    check("a layer LVGL has no memory for restarts the board",
          host_serial_contains_since(mark, "LVGL failed while /apps/memory.js ran"));
  }
  const char *failed = jsvm_failed_script(&how);
  check("and the board knows afterwards which script it was", failed && strcmp(failed, "/apps/memory.js") == 0);
  check("and that it was LVGL", how && strcmp(how, "LVGL failed") == 0);
  check("which it says once", jsvm_failed_script(&how) == nullptr);

  // A timer that there is no room for, made without asking the layer.
  mark = host_serial_mark();
  if (setjmp(host_restart.back) == 0) {
    host_restart.armed = true;
    while (lv_malloc(16)) {}
    lv_timer_create([](lv_timer_t *) {}, 1000, nullptr);
    host_restart.armed = false;
    bad("a timer LVGL has no memory for restarts the board", "it did not");
  } else {
    check("a timer LVGL has no memory for restarts the board",
          host_serial_contains_since(mark, "LVGL failed while /apps/memory.js ran"));
  }
}

int main() {
  host_lvgl_begin();
  a_text_leaves_room_to_draw();
  the_heap_grows_once();
  making_too_many_throws();
  deleting_makes_room();
  a_text_too_long_throws();
  a_mode_too_dear_throws();
  changes_stop_later();
  a_timer_is_not_restarted_without_room();
  a_list_is_not_opened_without_room();
  a_wide_arc_is_drawn_in_what_is_left();
  an_opacity_is_drawn_in_what_is_left();
  a_huge_widget_is_drawn_in_what_is_left();
  layers_inside_one_another_are_left_out();
  a_shape_is_drawn_whole_or_not_at_all();
  a_line_of_text_says_how_large_its_letters_are();
  too_deep_throws();
  a_failure_restarts_the_board();
  const int status = report("test_lvgl_memory");
  fflush(stdout);
  _Exit(status);  // LVGL is in the middle of a frame, and cannot be taken down
}
