// test_remote.cpp — the serial commands that let a program see and touch the screen:
// `tree` (tree_dump.cpp) and `touch` (virtual_touch.cpp), through the supervisor.
//
// A person's finger is here too, as a device like the one a board sketch makes, since most
// of what can go wrong is the two of them at once.

#include "host_test.h"

#include <lvgl.h>
#include <lvgl_private.h>

#include <sstream>
#include <vector>

#include "jsvm_internal.h"
#include "stubs/Preferences.h"

using namespace host_test;

namespace {

fs::FS g_sd;
constexpr int kButton = 0;

void put(const std::string &path, const std::string &text) {
  if (path.rfind("/apps/", 0) == 0) g_sd.mkdir("/apps");
  g_sd.open(path.c_str(), FILE_WRITE).write(reinterpret_cast<const uint8_t *>(text.data()), text.size());
}

std::string read(const char *path) {
  File f = g_sd.open(path);
  std::string text(f.size(), '\0');
  f.read(reinterpret_cast<uint8_t *>(&text[0]), text.size());
  return text;
}

// loop() in the sketch.
void turn(int passes = 1) {
  while (passes--) {
    host_clock_advance(10);
    lv_timer_handler();
    jsvm_app_service();
  }
}

std::string since(size_t mark) { return host_serial_since(mark); }

int times(const std::string &in, const std::string &what) {
  int n = 0;
  for (size_t at = in.find(what); at != std::string::npos; at = in.find(what, at + 1)) n++;
  return n;
}

void check_text(const std::string &name, const std::string &got, const std::string &want) {
  if (got == want) ok(name.c_str());
  else bad(name.c_str(), "wanted \"" + want + "\", got \"" + got + "\"");
}

void check_has(const std::string &name, const std::string &in, const std::string &what) {
  if (in.find(what) != std::string::npos) ok(name.c_str());
  else bad(name.c_str(), "no \"" + what + "\" in: " + in);
}

// Starts the board with `app` running from /apps/it.js, or with the launcher alone.
void boot(const std::string &app, const char *pinned = nullptr) {
  jsvm_stop();
  lv_obj_clean(lv_layer_top());
  g_sd.host_clear();
  put("/app.js", "lv.label(lv.screen(), { text: 'launcher' });");
  if (!app.empty()) put("/apps/it.js", app);
  jsvm_set_pinned_app(pinned);
  JsvmAppConfig cfg;
  cfg.sd = &g_sd;
  cfg.home_button_pin = kButton;
  jsvm_app_begin(cfg);
  if (!app.empty()) jsvm_app_request("/apps/it.js");
  turn(5);
}

// Sends one line, and gives back what the board has said when it has answered, or after
// two minutes if it does not.
std::string ask(const std::string &line) {
  const size_t mark = host_serial_mark();
  host_serial_type(line + "\n");
  for (int i = 0; i < 12000; i++) {
    turn();
    const std::string got = since(mark);
    if (got.find("[touch] ") != std::string::npos || got.find("[tree] end ") != std::string::npos ||
        got.find("[tree] refused") != std::string::npos) return got;
  }
  return since(mark);
}

// The board's answer alone.
std::string answer(const std::string &line) {
  const std::string got = ask(line);
  const size_t at = got.find("[touch] ");
  return at == std::string::npos ? "(none)" : got.substr(at, got.find('\n', at) - at);
}

void check_done(const std::string &name, const std::string &gesture) {
  check_text(name, answer("touch " + gesture), "[touch] done " + gesture);
}

// A line of JavaScript, and what it comes to.
std::string repl(const std::string &js) {
  const size_t mark = host_serial_mark();
  host_serial_type(js + "\n");
  turn();
  const std::string got = since(mark);
  const size_t at = got.find("[repl] ");
  return at == std::string::npos ? got : got.substr(at + 7, got.find('\n', at) - at - 7);
}

// The lines of the tree for widgets, without the first and the last.
std::vector<std::string> tree() {
  std::vector<std::string> lines;
  const std::string all = ask("tree");
  for (size_t at = 0; at < all.size();) {
    const size_t end = all.find('\n', at);
    if (all[at] == '{') lines.push_back(all.substr(at, end - at));
    at = end + 1;
  }
  return lines;
}

// The first line of the tree with this in it, or "".
std::string widget(const std::string &what) {
  for (const std::string &line : tree()) if (line.find(what) != std::string::npos) return line;
  return "";
}

// What every widget hears, in `heard`, as one string.
const char kListen[] = R"JS(
  globalThis.heard = [];
  globalThis.listen = (w, name) => {
    for (const e of ["press", "longpress", "release", "click", "change", "ready", "cancel"])
      w.on(e, () => heard.push(name + ":" + e));
    return w;
  };
  globalThis.told = () => { const all = heard.join(" "); heard = []; return all; };
  const plain = { pad: 0, border: 0, radius: 0 };
  lv.screen().set({ pad: 0, scroll: false });
)JS";

// A person's finger, made as a sketch does.
struct Person {
  static inline lv_point_t at = {0, 0};
  static inline bool down = false;
  lv_indev_t *indev = lv_indev_create();
  Person() {
    down = false;
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, [](lv_indev_t *, lv_indev_data_t *d) {
      if (down) d->point = at;
      d->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    });
  }
  ~Person() { lv_indev_delete(indev); }
  void press(int32_t x, int32_t y) { at.x = x; at.y = y; down = true; turn(4); }
  void lift() { down = false; turn(4); }
  void tap(int32_t x, int32_t y) { press(x, y); lift(); }
};

// ---------------------------------------------------------------- the tree

void the_tree() {
  boot(std::string(kListen) + R"JS(
    const box = lv.box(lv.screen(), { x: 10, y: 20, w: 200, h: 100 });
    lv.label(box, { x: 5, y: 6, w: 50, h: 20, text: "a \"b\"\\\n21\u00B0 \u{1F600}\u0001" });
    lv.button(box, { x: 100, y: 0, w: 60, h: 30, text: "go", disabled: true });
    lv.obj(lv.screen(), { hidden: true, clickable: false });
    lv.label(lv.obj(lv.screen(), { ...plain, x: 220, y: 0, w: 50, h: 40 }), { y: 90, w: 50, h: 10, text: "low" });
  )JS");
  const std::string all = ask("tree");
  check_has("tree: it begins with how many there are, and whose they are", all, "[tree] begin 0 of 12 in /apps/it.js\n{\"depth\":0,\"kind\":\"screen\",\"x\":0,\"y\":0,\"w\":320,\"h\":172,");
  check_has("tree: and ends", all, "}\n[tree] end 12 of 12\n");
  check_eq("tree: with a line for each", tree().size(), 12);
  check_has("tree: a box is no lv.obj", all, "\n{\"depth\":1,\"kind\":\"box\",\"x\":10,\"y\":20,\"w\":200,\"h\":100}\n");
  check_has("tree: a text is plain ASCII", all, "{\"depth\":2,\"kind\":\"label\",\"x\":15,\"y\":26,\"w\":50,\"h\":20,\"scrollable\":true,\"beyond\":[0,0,0,12],\"text\":\"a \\\"b\\\"\\\\\\u000a21\\u00b0 \\ud83d\\ude00\\u0001\"}\n");
  check_has("tree: a button has its caption", all, "{\"depth\":2,\"kind\":\"button\",\"x\":110,\"y\":20,\"w\":60,\"h\":30,\"clickable\":true,\"disabled\":true,\"text\":\"go\"}\n");
  check_has("tree: in a label that no script made", all, "{\"depth\":3,\"kind\":\"label\",\"part\":true,");
  check("tree: a hidden one", !widget("\"hidden\":true,\"scrollable\":true}").empty());
  check_has("tree: what lies beyond the edges", all, "\"clickable\":true,\"scrollable\":true,\"beyond\":[0,0,0,60]}");
  check_has("tree: the top layer comes last", all, "{\"depth\":0,\"kind\":\"top\",\"x\":0,");
  check_has("tree: with the corner button", all, "{\"depth\":1,\"kind\":\"button\",\"part\":true,\"x\":283,\"y\":135,\"w\":34,\"h\":34,\"clickable\":true,\"text\":\"\\uf015\"}");

  repl("lv.screen().clean(); lv.label(lv.screen(), { text: 'x'.repeat(200) }); lv.label(lv.screen(), { text: '\u00B0'.repeat(201) }); 0");
  check_has("tree: 200 characters are whole", widget("xxx"), std::string(200, 'x') + "\"}");
  std::string cut;
  for (int i = 0; i < 200; i++) cut += "\\u00b0";
  check_has("tree: and more are cut", widget("u00b0"), "\"" + cut + "\",\"cut\":true}");

  // A label is laid out as the script left it, with no frame in between.
  repl("lv.screen().clean(); globalThis.l = lv.label(lv.screen(), { x: 40, y: 50, w: 60, h: 20 }); 0");
  check("tree: it is laid out by then", !widget("\"x\":40,\"y\":50,\"w\":60,\"h\":20").empty());

  // LVGL cuts a text in the middle of a character only by accident, but the board must
  // not send what is no JSON.
  repl("l.set({ text: 'ab' }); 0");
  char *text = lv_label_get_text(lv_obj_get_child(lv_screen_active(), 0));
  const struct { const char *bytes, *want; } rows[] = {
    {"\xC2", "\\ufffd"}, {"\x80", "\\ufffd"}, {"\xE2\x82", "\\ufffd"}, {"\xF5", "\\ufffd"}, {"\xC2x", "\\ufffdx"},
    {"\x80\x80", "\\ufffd\\ufffd"},
    {"\xED\xA0", "\\ufffd"},
  };
  for (const auto &row : rows) {
    strcpy(text, row.bytes);
    check_has("tree: bytes that are no text", widget("label"), std::string("\"text\":\"") + row.want + "\"}");
  }
  repl("l.set({ text: '\\uD800' }); 0");
  check_has("tree: half a pair", widget("label"), "\"text\":\"\\ud800\"}");
  repl("l.set({ text: 'long enough' }); 0");
  strcpy(lv_label_get_text(lv_obj_get_child(lv_screen_active(), 0)), "\xF4\x90\x80\x80");
  check_has("tree: a number past the last character", widget("label"), "\"text\":\"\\ufffd\"}");
  strcpy(lv_label_get_text(lv_obj_get_child(lv_screen_active(), 0)), "\xF8\x90\x80\x80");
  check_has("tree: a first byte that is none", widget("label"), "\"text\":\"\\ufffd\\ufffd\\ufffd\\ufffd\"}");
}

// A row's text is that of the first label in it, whoever made that, and each column is a
// widget of its own.
void a_row_with_columns() {
  boot(R"JS(
    const list = lv.list(lv.screen(), { w: 300, h: 150 });
    list.add();
    const row = list.add().set({ gap: 0 });
    for (const text of ["#1", "Focus", "5:00"]) lv.label(row, { w: "30%", text });
    list.add().set({ text: "caption" });
    for (const text of ["11:11", "00:00"]) lv.label(lv.screen(), { text, fixedDigits: true });
    0;
  )JS");
  const std::string all = ask("tree");
  std::vector<std::string> rows, labels, widths;
  std::istringstream lines(all);
  for (std::string line; std::getline(lines, line);) {
    if (line.find("\"kind\":\"row\"") != std::string::npos) rows.push_back(line);
    if (line.find("\"depth\":3,\"kind\":\"label\"") != std::string::npos) labels.push_back(line);
    if (line.find("\":\"11:11\"") != std::string::npos || line.find("\":\"00:00\"") != std::string::npos) {
      const size_t w = line.find("\"w\":");
      widths.push_back(line.substr(w, line.find(',', w) - w));
    }
  }
  check_eq("columns: three rows", static_cast<int>(rows.size()), 3);
  check_eq("columns: and four labels in them", static_cast<int>(labels.size()), 4);
  check_eq("columns: two labels with digits of one width", static_cast<int>(widths.size()), 2);
  if (rows.size() != 3 || labels.size() != 4 || widths.size() != 2) return;
  check("columns: a row with no label has no text", rows[0].find("\"text\"") == std::string::npos);
  check_has("columns: a row has that of its first column", rows[1], "\"text\":\"#1\"");
  check_has("columns: which has it too", labels[0], "\"text\":\"#1\"");
  check_has("columns: as has the last", labels[2], "\"text\":\"5:00\"");
  check("columns: they are the script's", labels[0].find("\"part\"") == std::string::npos);
  check_has("columns: and a caption is not", labels[3], "\"part\":true,");
  check_text("columns: 11:11 is as wide as 00:00", widths[0], widths[1]);

  // A finger on a column is on the row, for a tap and for a drag.
  boot(std::string(kListen) + R"JS(
    const list = lv.list(lv.screen(), { w: 300, h: 150 });
    for (let i = 0; i < 9; i++) {
      const row = list.add().set({ gap: 0 });
      row.on("click", () => heard.push("row" + i));
      for (const text of ["#" + i, "Focus", "5:00"]) lv.label(row, { w: "30%", text });
    }
    0;
  )JS");
  ask("touch tap 150 60");
  const std::string tapped = repl("heard.join()");
  check("columns: a tap on one is a click on its row", tapped.rfind("row", 0) == 0 && tapped.find(',') == std::string::npos);
  const auto scrolled = [] { return lv_obj_get_scroll_top(lv_obj_get_child(lv_screen_active(), 0)); };
  check_eq("columns: the list is at its top", scrolled(), 0);
  ask("touch drag 150 130 150 40 300");
  check("columns: a drag from one scrolls the list", scrolled() >= 60);
  check_text("columns: and is no click", repl("heard.join()"), tapped);
}

// Whatever is added to `lv` is in here without a change, but for what it is given.
void every_kind() {
  boot(std::string(kListen) + R"JS(
    globalThis.kinds = Object.keys(lv).filter(k => typeof lv[k] === "function" && !["screen", "size", "textWidth", "timer"].includes(k));
    globalThis.w = {};
    for (const k of kinds) w[k] = lv[k](lv.screen(), { w: 60, h: 40, x: 1, y: 1 });
    w.list.add("first");
    w.tabview.addTab("one"); lv.label(w.tabview.addTab("two"), { text: "in two" });
  )JS");
  const std::string kinds = repl("kinds.join(' ') + ' '");
  check("kinds: there are some", times(kinds, " ") >= 18);
  std::string all = ask("tree");
  for (size_t at = 0; at < kinds.size() && kinds.find(' ', at) != std::string::npos; at = kinds.find(' ', at) + 1) {
    const std::string kind = kinds.substr(at, kinds.find(' ', at) - at);
    check_has("kinds: lv." + kind + " has its name", all, "\n{\"depth\":1,\"kind\":\"" + kind + "\",\"x\":");
  }
  check_eq("kinds: no other is the script's", times(all, "\n{\"depth\":1,\"kind\":\""), times(kinds, " ") + 2 + 1);  // two of the firmware's, and a dropdown's list
  check_has("kinds: a row of a list", all, "{\"depth\":2,\"kind\":\"row\",\"x\":");
  check_has("kinds: and its text", widget("\"kind\":\"row\""), "\"text\":\"first\"");
  check_has("kinds: a tab page is inside a part", all, "{\"depth\":3,\"kind\":\"tab\",\"x\":");
  check_has("kinds: whose button is one too", all, "{\"depth\":3,\"kind\":\"button\",\"part\":true,");
  check_has("kinds: with the name on it", all, ",\"text\":\"two\"}");
  check_has("kinds: what is in a page is the script's", all, "{\"depth\":4,\"kind\":\"label\",\"x\":");
  check_has("kinds: a dropdown's list is a part of the screen", all, "{\"depth\":1,\"kind\":\"dropdown-list\",\"part\":true,");
  check_has("kinds: and so is a roller's label", all, "{\"depth\":2,\"kind\":\"roller_label\",\"part\":true,");

  const struct { const char *name, *set, *kind, *want; } rows[] = {
    {"slider", "w.slider.set({ range: [0, 500], value: 320 })", "slider", "\"value\":320}"},
    {"bar", "w.bar.value(33)", "bar", "\"value\":33}"},
    {"arc", "w.arc.value(-1); w.arc.set({ range: [-5, 5], value: -3 })", "arc", "\"value\":-3}"},
    {"switch", "w.switch.value(true)", "switch", "\"value\":true}"},
    {"switch off", "w.switch.value(false)", "switch", "\"value\":false}"},
    {"checkbox", "w.checkbox.set({ text: 'pick', value: true })", "checkbox", "\"text\":\"pick\",\"value\":true}"},
    {"led", "w.led.set({ value: true, brightness: 0 })", "led", "\"value\":true}"},
    {"led off", "w.led.set({ value: false, brightness: 200 })", "led", "\"value\":false}"},
    {"tabview", "w.tabview.value(1)", "tabview", "\"value\":1}"},
    {"roller", "w.roller.set({ options: ['a', 'bc', 'd'], value: 1 })", "roller", "\"text\":\"bc\",\"value\":1}"},
    {"infinite roller", "w.roller.set({ infinite: true, value: 2 })", "roller", "\"text\":\"d\",\"value\":2}"},
    {"dropdown", "w.dropdown.set({ options: ['a', 'bc', 'd'], value: 1 })", "dropdown", "\"text\":\"bc\",\"value\":1,\"open\":false}"},
    {"dropdown at its last", "w.dropdown.value(2)", "dropdown", "\"text\":\"d\",\"value\":2,\"open\":false}"},
    {"dropdown that is open", "w.dropdown.open()", "dropdown", "\"text\":\"d\",\"value\":2,\"open\":true}"},
    {"dropdown that was", "w.dropdown.close()", "dropdown", "\"text\":\"d\",\"value\":2,\"open\":false}"},
    {"textarea", "w.textarea.set({ value: 'typed' })", "textarea", "\"text\":\"typed\"}"},
    {"empty textarea", "w.textarea.set({ value: '', placeholder: 'name' })", "textarea", "\"text\":\"\"}"},
    {"password", "w.textarea.set({ password: true, value: 'se\u00B0ret' })", "textarea", ",\"password\":6}"},
    {"box", "0", "box", "\"h\":40}"},
  };
  for (const auto &row : rows) {
    repl(std::string(row.set) + "; 0");
    check_has(std::string("kinds: what a ") + row.name + " says", widget(std::string("\"kind\":\"") + row.kind + "\""), row.want);
  }
  all = ask("tree");
  check("kinds: a password is nowhere", all.find("ret") == std::string::npos && all.find("\\u2022") == std::string::npos);
  repl("w.textarea.set({ password: false }); 0");
  check_has("kinds: and a field that is none has its label", ask("tree"), "\"kind\":\"label\",\"part\":true,");
}

void a_tree_of_many() {
  boot("for (let i = 0; i < 1000; i++) lv.label(lv.screen(), { text: 'n' + i });");
  std::string all = ask("tree");  // with the two roots, the corner's two and the notice
  check_has("many: the first are 500", all, "[tree] begin 0 of 1005 in /apps/it.js\n");
  check_has("many: and it says so", all, "[tree] end 500 of 1005\n");
  check_eq("many: no more are printed", times(all, "\n{"), 500);
  check_has("many: up to there", all, "\"text\":\"n498\"}\n[tree] end");
  all = ask("tree 500");
  check_has("many: then the next", all, "[tree] begin 500 of 1005 in /apps/it.js\n{\"depth\":1,\"kind\":\"label\",");
  check_has("many: from there", all, "\"text\":\"n499\"}");
  check_eq("many: as many", times(all, "\n{"), 500);
  all = ask("tree 1000");
  check_eq("many: and the rest", times(all, "\n{"), 5);
  check_has("many: which is all", all, "[tree] end 1005 of 1005\n");
  check_has("many: past the end is nothing", ask("tree 99999999999999999999"), "[tree] begin 1005 of 1005 in /apps/it.js\n[tree] end 1005 of 1005\n");
  check_has("many: nor from the start again", ask("tree 4294967296"), "[tree] begin 1005 of 1005 in ");
  for (const char *bad : {"tree x", "tree 5x", "tree -1", "tree "}) check_has(std::string("many: refused, ") + bad, ask(bad), "[tree] refused: ");
}

void a_tree_at_any_time() {
  boot("Object.defineProperty(Object.prototype, 'depth', { set() { console.log('ran=script'); } }); lv.obj(lv.screen());"
       "const l = lv.label(lv.screen()); l.toString = () => { console.log('ran=script'); return ''; };");
  const size_t mark = host_serial_mark();
  const std::string first = ask("tree"), second = ask("tree");
  check_text("any time: nothing changes by looking", first, second);
  check_eq("any time: no script runs", times(since(mark), "ran=script"), 0);

  boot("");
  check_has("any time: the launcher", ask("tree"), " in /app.js\n");
  put("/app.js", "throw 1;");
  host_serial_type("reload\n");
  turn(3);
  const std::string builtin = ask("tree");
  check_has("any time: the built-in screen", builtin, " in the built-in screen\n");
  check_has("any time: with its button", builtin, "\"text\":\"tap me\"}");
  jsvm_stop();
  check_has("any time: no script at all", ask("tree"), "[tree] end 5 of 5\n");
}

// ---------------------------------------------------------------- one finger

void the_gestures() {
  boot(std::string(kListen) + R"JS(
    listen(lv.button(lv.screen(), { x: 0, y: 0, w: 100, h: 50 }), "b");
    globalThis.s = listen(lv.slider(lv.screen(), { x: 20, y: 80, w: 200, h: 10, value: 0 }), "s");
    globalThis.at = [];
    const pad = lv.obj(lv.screen(), { ...plain, x: 120, y: 0, w: 100, h: 50, scroll: false });
    for (const e of ["press", "pressing", "release"]) pad.on(e, (w, x, y) => at.push(e + " " + x + "," + y));
  )JS");
  check_text("touch: nothing is heard at first", repl("told()"), "");
  check_done("touch: a tap", "tap 50 25");
  check_text("touch: is a click", repl("told()"), "b:press b:release b:click");
  check_done("touch: another", "tap 50 25");
  check_text("touch: is another click", repl("told()"), "b:press b:release b:click");
  check_done("touch: a short hold", "hold 50 25 300");
  check_text("touch: is no long press", repl("told()"), "b:press b:release b:click");
  check_done("touch: a hold as long as LVGL wants", "hold 50 25 400");
  check_text("touch: is one", repl("told()"), "b:press b:longpress b:release b:click");

  size_t mark = host_serial_mark();
  check_done("touch: a tap elsewhere", "tap 170 25");
  check_text("touch: comes with its place", repl("at.splice(0).join(' ')"), "press 170,25 pressing 170,25 release 170,25");
  check_done("touch: a drag", "drag 130 10 210 40 100");
  const std::string path = repl("at.join(' ')");
  check("touch: starts where it is told", path.rfind("press 130,10 ", 0) == 0);
  check_has("touch: ends there", path, "pressing 210,40 release 210,40");
  check("touch: goes past the middle", times(path, "pressing") >= 5 && path.find("210,40") > 60);
  check_text("touch: at an even pace", repl("at.map(a => a.split(' ')[1].split(',')).every(([x, y]) => Math.abs((x - 130) * 3 / 8 - (y - 10)) < 1.5)"), "true");
  repl("at = []");
  check_done("touch: a drag in no time", "drag 130 10 210 40 0");
  check_text("touch: has both ends", repl("at.join(' ')"), "press 130,10 pressing 130,10 pressing 210,40 release 210,40");
  check_text("touch: a button hears nothing of all that", repl("told()"), "");

  check_done("touch: a slider", "drag 20 85 170 85 300");
  check_text("touch: goes along", repl("s.value() > 70 && s.value() < 80"), "true");
  const std::string heard = repl("told()");
  check("touch: and says so", times(heard, "s:change") > 3 && times(heard, "s:press") == 1 && times(heard, "s:release") == 1);

  check_done("touch: down", "down 50 25");
  check_text("touch: is a press", repl("told()"), "b:press");
  check_has("touch: which the tree shows", widget("\"x\":0,\"y\":0,\"w\":100"), "\"pressed\":true");
  turn(60);
  check_text("touch: that gets long", repl("told()"), "b:longpress");
  check_done("touch: a move", "move 60 30");
  check_text("touch: is none of them", repl("told()"), "");
  check_done("touch: up", "up");
  check_text("touch: is a click", repl("told()"), "b:release b:click");

  mark = host_serial_mark();
  check_done("touch: down again", "down 50 25");
  turn(990);
  check_eq("touch: a finger waits", times(since(mark), "stopped"), 0);
  check_done("touch: and longer when it is asked something", "move 51 25");
  turn(990);
  check_eq("touch: from then on", times(since(mark), "stopped"), 0);
  turn(20);
  check_eq("touch: but not for ever", times(since(mark), "[touch] stopped move 51 25: nothing more was asked of it for 10 s\n"), 1);
  check_text("touch: that is no click", repl("told()"), "b:press b:longpress b:release");
  check_done("touch: and the next one is", "tap 50 25");
  check_text("touch: whole", repl("told()"), "b:press b:release b:click");

  Person person;
  answer("touch tap 50 25");
  uint32_t watching = 0;
  for (lv_indev_t *in = nullptr; (in = lv_indev_get_next(in));) watching += lv_indev_get_event_count(in);
  for (int i = 0; i < 3; i++) answer("touch tap 50 25");
  uint32_t after = 0;
  for (lv_indev_t *in = nullptr; (in = lv_indev_get_next(in));) after += lv_indev_get_event_count(in);
  check_eq("touch: more of them leave nothing on the devices", after, watching);

  // A list that is pulled down past its top has nothing beyond that, rather than less.
  repl("lv.screen().clean(); const l = lv.list(lv.screen(), { ...plain, x: 0, y: 0, w: 200, h: 100 }); for (let i = 0; i < 9; i++) l.add('r' + i); 0");
  check_done("touch: a list at its top", "down 50 20");
  check_done("touch: that is pulled", "move 50 60");
  turn(5);
  check_has("touch: past it", widget("\"text\":\"r0\""), "\"text\":\"r0\"");
  check("touch: has moved", widget("\"text\":\"r0\"").find("\"y\":0,") == std::string::npos);
  check_has("touch: and nothing is above", widget("\"kind\":\"list\""), "\"beyond\":[0,0,0,");
  check_done("touch: until it lifts", "up");

  // Nothing is read in between.
  uint32_t resting = 0;
  for (lv_indev_t *in = nullptr; (in = lv_indev_get_next(in));) resting += lv_timer_get_paused(lv_indev_get_read_timer(in));
  check_eq("touch: at rest it costs nothing", resting, 1);
}

void what_is_refused() {
  boot(std::string(kListen) + "listen(lv.button(lv.screen(), { x: 0, y: 0, w: 320, h: 172 }), 'b');");
  const char kUsage[] = "it is tap X Y, hold X Y MS, drag X1 Y1 X2 Y2 MS, down X Y, move X Y or up, in whole numbers";
  const char kOff[] = "that is not on the screen", kMs[] = "MS goes from 0 to 10000";
  const struct { const char *command, *why; } rows[] = {
    {"", kUsage}, {"tap", kUsage}, {"tap 1", kUsage}, {"tap 1 2 3", kUsage}, {"tap 1 x", kUsage}, {"tap 1.5 2", kUsage},
    {"tapp 1 2", kUsage}, {"ta 1 2", kUsage}, {"up 1", kUsage}, {"hold 1 2", kUsage}, {"drag 1 2 3 4", kUsage},
    {"tap -1 5", kOff}, {"tap 320 5", kOff}, {"tap 5 -1", kOff}, {"tap 5 172", kOff}, {"tap 4294967297 5", kOff},
    {"drag 5 5 320 5 10", kOff}, {"drag 320 5 5 5 10", kOff}, {"down 400 400", kOff},
    {"hold 5 5 -1", kMs}, {"hold 5 5 10001", kMs}, {"drag 5 5 6 6 10001", kMs},
    {"up", "the finger is not down"}, {"move 5 5", "the finger is not down"},
  };
  for (const auto &row : rows)
    check_text(std::string("refused: ") + row.command, answer(std::string("touch ") + row.command),
               std::string("[touch] refused ") + row.command + ": " + row.why);
  check_text("refused: a long line", answer("touch " + std::string(3000, 'x')), "[touch] refused " + std::string(39, 'x') + ": " + kUsage);
  check_text("refused: and nothing is touched", repl("told()"), "");
  check_done("refused: the corners are on the screen", "drag 0 0 319 171 0");
  check_done("refused: 10 s are not too long", "hold 5 5 10000");
  repl("told()");

  check_done("refused: down", "down 5 5");
  for (const char *more : {"down 6 6", "tap 6 6", "hold 6 6 1", "drag 6 6 7 7 1"})
    check_text(std::string("refused: while it is down, ") + more, answer(std::string("touch ") + more),
               std::string("[touch] refused ") + more + ": the finger is down, and has to go up first");
  check_done("refused: up", "up");
  check_text("refused: which was one press", repl("told()"), "b:press b:release b:click");

  const size_t mark = host_serial_mark();
  host_serial_type("touch hold 5 5 200\ntouch tap 6 6\ntouch up\n");
  turn(60);
  const std::string got = since(mark);
  check_eq("refused: while another is under way", times(got, "[touch] refused tap 6 6: the one before is not done\n"), 1);
  check_eq("refused: up too", times(got, "[touch] refused up: the one before is not done\n"), 1);
  check_eq("refused: and that one goes on", times(got, "[touch] done hold 5 5 200\n"), 1);
  check_text("refused: whole", repl("told()"), "b:press b:release b:click");
}

void whose_line_it_is() {
  boot(std::string(kListen) + "listen(lv.button(lv.screen(), { x: 0, y: 0, w: 320, h: 172 }), 'b');");
  size_t mark = host_serial_mark();
  host_serial_type("app-begin /apps/other.js\n/*\ntouch tap 5 5\ntree\n*/ 1;\n");
  turn(20);
  check("upload: a command in it is no command", since(mark).find("[touch]") == std::string::npos && since(mark).find("[tree]") == std::string::npos);
  host_serial_type("app-end\n");
  turn(3);
  check_text("upload: but a line of the file", read("/apps/other.js"), "/*\ntouch tap 5 5\ntree\n*/ 1;\n");

  boot(std::string(kListen) + "listen(lv.button(lv.screen(), { x: 0, y: 0, w: 320, h: 172 }), 'b');");
  mark = host_serial_mark();
  host_serial_type("touch hold 5 5 100\napp-begin /apps/other.js\n1;\n");
  turn(20);
  check_eq("upload: a gesture before it goes on", times(since(mark), "[touch] done hold 5 5 100\n"), 1);
  host_serial_type("app-end\n");
  turn(3);

  repl("globalThis.treetop = 'top'; globalThis.touched = 'yes'");
  check_text("names: what starts like one is JavaScript", repl("treetop"), "top");
  check_text("names: or like the other", repl("touched"), "yes");

  // A script that is replaced under the finger.
  const struct { const char *name, *on; } rows[] = {{"the screen", "0"}, {"a button", "listen(lv.button(lv.screen(), { w: 320, h: 172 }), 'b')"}};
  for (const auto &row : rows) {
    const std::string name = std::string("replaced under a finger on ") + row.name;
    boot(std::string(kListen) + row.on + ";");
    check_done(name + ": down", "down 5 5");
    mark = host_serial_mark();
    host_serial_type("reload\n");
    turn(5);
    check_eq((name + ": it is taken off").c_str(), times(since(mark), "[touch] stopped down 5 5: the script it was for is gone\n"), 1);
    check_text(name + ": the next script hears nothing", repl("told()"), "");
    check_text(name + ": it is not down", answer("touch up"), "[touch] refused up: the finger is not down");
    check_done(name + ": and works", "tap 5 5");
  }
  boot("const b = lv.button(lv.screen(), { w: 200, h: 172 }); b.on('press', () => b.delete());");
  check_done("replaced under a finger whose widget is gone: down", "down 5 5");
  host_serial_type("reload\n");
  turn(5);
  check_done("replaced under a finger whose widget is gone: it works", "tap 5 5");
  boot("const b = lv.button(lv.screen(), { w: 200, h: 172 }); b.on('press', () => { b.delete(); sys.launch('/app.js'); });");
  check_text("replaced by a press that deletes the widget too", answer("touch tap 5 5"), "[touch] stopped tap 5 5: the script it was for is gone");
  check_done("replaced by a press that deletes the widget too: it works", "tap 5 5");
  boot(std::string(kListen) + "lv.button(lv.screen(), { w: 200, h: 172 }).on('press', () => sys.launch('/app.js'));");
  check_text("replaced by its own press", answer("touch tap 5 5"), "[touch] stopped tap 5 5: the script it was for is gone");
  boot(std::string(kListen) + "lv.button(lv.screen(), { w: 200, h: 172 }).on('click', () => sys.launch('/app.js'));");
  std::string got = ask("touch tap 5 5");
  check("replaced by its click: the other one runs when it is done", got.find("[app] running /app.js") < got.find("[touch] done tap 5 5"));

  // The time that a handler has is a script's, whoever raises the event.
  boot(std::string(kListen) + "lv.button(lv.screen(), { w: 200, h: 172 }).on('press', () => { while (true) {} });");
  host_clock_run(100);
  got = ask("touch tap 5 5");
  host_clock_run(0);
  check_has("hang: a handler that does not return is ended", got, "[js] ERROR: the script did not return for 5000 ms and was ended\n");
  check_has("hang: and the gesture with it", got, "[touch] stopped tap 5 5: the script it was for is gone\n");
  check_has("hang: the launcher takes over", ask("tree"), " in /app.js\n");
  check_done("hang: under a finger that works", "tap 5 5");

  // Renders of the component runtime run as promise jobs.
  boot(std::string(kListen) + "const b = lv.button(lv.screen(), { w: 200, h: 172 }).on('click', () => Promise.resolve().then(() => console.log('job=ran')));");
  got = ask("touch tap 5 5");
  check("done: comes after the jobs of a handler", got.find("job=ran") < got.find("[touch] done"));

  boot(std::string(kListen) + "1;", "/apps/it.js");
  check_done("pinned: a pinned board takes it", "tap 5 5");
  boot("", nullptr);
  put("/apps/it.js", "1;");
  jsvm_app_request("/apps/it.js");
  turn(3);
  check_done("corner: the firmware's button", "tap 300 152");
  check_has("corner: leads to the launcher", ask("tree"), " in /app.js\n");
}

// A person's finger is on the panel while one script goes and the next comes. That one hears
// nothing of it, whatever it was on, and hears the next touch.
void a_person_holds_on() {
  // LVGL has the newest device first, so one that nobody touches is in front of the person's.
  struct Idle {
    lv_indev_t *indev = lv_indev_create();
    Idle() { lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER); }
    ~Idle() { lv_indev_delete(indev); }
  };
  const struct { const char *name, *on; } rows[] = {
    {"the screen", "listen(lv.screen(), 's')"},
    {"a button", "listen(lv.button(lv.screen(), { w: 320, h: 172 }), 'b')"},
    {"a slider", "listen(lv.slider(lv.screen(), { w: 320, h: 172 }), 'b')"},
    {"a screen that takes no touch", "lv.screen().set({ clickable: false })"},
    {"a button that is gone", "const b = lv.button(lv.screen(), { w: 320, h: 172 }); b.on('press', () => b.delete())"},
  };
  for (const auto &row : rows) {
    for (const bool moves : {false, true}) {
      const std::string name = std::string("held on ") + row.name + (moves ? ", and moved: " : ": ");
      Person person;
      Idle idle;
      boot(std::string(kListen) + "lv.screen().on('pressing', () => heard.push('s:pressing'));" + row.on + ";");
      put("/apps/next.js", std::string(kListen) + "for (const [w, n] of [[lv.screen(), 's'], [lv.button(lv.screen(), { x: 100, y: 0, w: 100, h: 172 }), 'b']])"
                           " listen(w, n).on('pressing', () => { if (!heard.includes(n + ':pressing')) heard.push(n + ':pressing'); });");
      person.press(50, 90);
      const size_t mark = host_serial_mark();
      jsvm_app_request("/apps/next.js");
      turn(3);
      check_eq((name + "the next script runs").c_str(), times(since(mark), "[app] running /apps/next.js\n"), 1);
      if (moves) Person::at.x = 150;
      turn(60);
      check_text(name + "it hears nothing of that finger", repl("told()"), "");
      person.lift();
      check_text(name + "nor of its lift", repl("told()"), "");
      person.tap(150, 90);
      check_text(name + "but of the next touch", repl("told()"), "b:press b:pressing b:release b:click");
    }
  }

  // The firmware's own button is no way around that: by now it can lead somewhere else.
  Person person;
  boot("1;");
  put("/apps/next.js", "1;");
  person.press(300, 152);
  jsvm_app_request("/apps/next.js");
  turn(3);
  person.lift();
  check_has("held on the corner button: it does nothing under the next script", ask("tree"), " in /apps/next.js\n");
  person.tap(300, 152);
  check_has("held on the corner button: until it is pressed again", ask("tree"), " in /app.js\n");
}

// ---------------------------------------------------------------- two fingers

// Starts a tap at `place`, and has the person press at x, y once LVGL has read the first of
// it and before it reads the rest, whichever of the two its timers would read first.
void land_in_a_tap(Person &person, const std::string &place, int32_t x, int32_t y) {
  host_serial_type("touch tap " + place + "\n");
  const auto pressed = [] {
    lv_obj_t *screen = lv_screen_active();
    for (uint32_t i = 0; i < lv_obj_get_child_count(screen); i++)
      if (lv_obj_has_state(lv_obj_get_child(screen, i), LV_STATE_PRESSED)) return true;
    return false;
  };
  for (int i = 0; i < 20 && !pressed(); i++) turn();
  Person::at = {x, y};
  Person::down = true;
  lv_indev_read(person.indev);
  host_clock_advance(16);
  turn(4);
}

// `heard` is what comes of a tap that a person's finger lands with, which goes by whose is
// read first.
void two_fingers(const char *order, Person &person, const char *heard) {
  const std::string at = std::string("two fingers (") + order + "): ";
  const std::string app = std::string(kListen) + R"JS(
    listen(lv.button(lv.screen(), { x: 0, y: 0, w: 100, h: 50 }), "a");
    globalThis.b = listen(lv.button(lv.screen(), { x: 110, y: 0, w: 100, h: 50 }), "b");
    globalThis.s = listen(lv.slider(lv.screen(), { x: 20, y: 80, w: 200, h: 10, value: 0 }), "s");
  )JS";
  boot(app);
  person.press(50, 25);
  check_text(at + "nothing starts under a person's", answer("touch tap 150 25"), "[touch] refused tap 150 25: a finger is on the panel");
  person.lift();
  check_text(at + "who is not disturbed", repl("told()"), "a:press a:release a:click");
  check_done(at + "and then it does", "tap 150 25");
  repl("told()");

  // A person's finger lands while this one is down: on another widget, and on the same.
  for (const char *who : {"b", "a"}) {
    check_done(at + "down", "down 50 25");
    const size_t mark = host_serial_mark();
    person.press(who[0] == 'b' ? 150 : 40, 20);
    check_eq((at + "a person's takes over").c_str(), times(since(mark), "[touch] stopped down 50 25: a finger is on the panel\n"), 1);
    check_text(at + "which is one release and one press", repl("told()"), std::string("a:press a:release ") + who + ":press");
    person.lift();
    check_text(at + "and a click of the person's alone", repl("told()"), std::string(who) + ":release " + who + ":click");
  }

  check_done(at + "down", "down 25 85");
  check_done(at + "a slider under way", "move 120 85");
  const std::string value = repl("s.value()");
  repl("told()");
  person.press(50, 25);
  check_text(at + "stays where it was", repl("s.value()"), value);
  check_text(at + "with no change", repl("told()"), "s:release a:press");
  person.lift();
  repl("told()");

  // Where the person's touches nothing that hears it.
  repl("b.set({ disabled: true }); 0");
  check_done(at + "down", "down 50 25");
  size_t mark = host_serial_mark();
  person.press(150, 25);
  check_eq((at + "one on a disabled widget does too").c_str(), times(since(mark), "[touch] stopped down 50 25: a finger is on the panel\n"), 1);
  turn(3);
  check_text(at + "the press is over", repl("told()"), "a:press a:release");
  person.lift();
  repl("told()");
  mark = host_serial_mark();
  host_serial_type("touch tap 50 25\n");
  Person::at = {150, 25};
  jsvm_app_service();  // the command is taken, and LVGL reads both only after that
  Person::down = true;
  turn(5);
  check_eq((at + "and one before the first read").c_str(), times(since(mark), "[touch] stopped tap 50 25: a finger is on the panel\n"), 1);
  person.lift();
  check_text(at + "with no click of it", repl("told()"), heard);
  check_done(at + "and all is well", "tap 50 25");
  check_text(at + "again", repl("told()"), "a:press a:release a:click");

  // One that lands when LVGL has seen this one come down and would see it lift next.
  repl("b.set({ disabled: false }); 0");
  mark = host_serial_mark();
  land_in_a_tap(person, "50 25", 150, 25);
  check_text(at + "one in the middle of a tap leaves no click of that", repl("told()"), "a:press a:release b:press");
  check_eq((at + "which is stopped").c_str(), times(since(mark), "[touch] stopped tap 50 25: a finger is on the panel\n"), 1);
  person.lift();

  // The focus is one for both: a tap elsewhere closes a list, whoever opened it.
  boot(std::string(kListen) + R"JS(
    globalThis.d = lv.dropdown(lv.screen(), { x: 0, y: 0, w: 100, options: ["a", "b"] });
    lv.button(lv.screen(), { x: 200, y: 100, w: 80, h: 40 });
    lv.button(lv.screen(), { x: 200, y: 10, w: 80, h: 40 });
  )JS");
  const char kOpen[] = "\"open\":true", kElsewhere[] = "touch tap 240 120";
  check_done(at + "a list opened here", "tap 50 15");
  check(( at + "is open").c_str(), !widget(kOpen).empty());
  person.tap(240, 120);
  check((at + "closes there").c_str(), widget(kOpen).empty());
  person.tap(50, 15);
  check((at + "one opened there").c_str(), !widget(kOpen).empty());
  answer(kElsewhere);
  check((at + "closes here").c_str(), widget(kOpen).empty());
  // The person's press ends the one that opened it, before LVGL has read that again.
  person.tap(240, 120);
  check_done(at + "a list opened here", "tap 50 15");
  check_done(at + "with a finger left", "down 240 30");
  check((at + "is closed by that").c_str(), widget(kOpen).empty());
  person.tap(50, 15);
  check((at + "and one opened over that finger").c_str(), !widget(kOpen).empty());
  answer(kElsewhere);
  check((at + "closes too").c_str(), widget(kOpen).empty());
  land_in_a_tap(person, "240 120", 50, 15);
  person.lift();
  check((at + "one opened in the middle of a tap").c_str(), !widget(kOpen).empty());
  person.tap(240, 30);
  check((at + "closes as well").c_str(), widget(kOpen).empty());
  // And one that no finger opened, by either.
  repl("d.open(); 0");
  person.tap(240, 120);
  check((at + "one that the script opened closes there").c_str(), widget(kOpen).empty());
  repl("d.open(); 0");
  check((at + "opened again").c_str(), !widget(kOpen).empty());
  answer(kElsewhere);
  check((at + "closes here").c_str(), widget(kOpen).empty());
}

// ---------------------------------------------------------------- under the finger

// Every kind, deleted by each of its events, with LVGL in the middle of raising it for this
// finger. ASan sees what LVGL does after that. What test_ownership goes through with a
// device of its own is not gone through again for its own sake: what is new is that the
// device is the layer's, which goes on with a gesture whose widget is gone.
void deleted_under_it() {
  const char *const makes[] = {
    "lv.obj(box, { w: 200, h: 80 })", "lv.box(box, { w: 200, h: 80, clickable: true })", "lv.button(box, { w: 200, h: 80, text: 'x' })",
    "lv.label(box, { w: 200, h: 80, clickable: true })", "lv.slider(box, { w: 200, h: 80, value: 90 })", "lv.switch(box, { w: 200, h: 80 })",
    "lv.arc(box, { w: 110, h: 110 })", "lv.list(box, { w: 200, h: 80 })", "lv.list(box, { w: 200, h: 80 }).add('row')",
    "lv.chart(box, { w: 200, h: 80 })", "(() => { const t = lv.tabview(box, { w: 200, h: 100 }); t.addTab('a'); t.addTab('b'); return t; })()",
    "lv.textarea(box, { w: 200, h: 80, value: 'ab' })", "lv.keyboard(box, { w: 200, h: 100, align: 'top-left' })", "lv.bar(box, { w: 200, h: 80, clickable: true })",
    "lv.checkbox(box, { text: 'pick me' })", "lv.roller(box, { w: 200, options: ['a', 'b', 'c', 'd'], value: 1 })",
    "lv.dropdown(box, { w: 200, options: ['a', 'b', 'c'] })", "lv.spinner(box, { w: 80, h: 80, clickable: true })", "lv.led(box, { w: 80, h: 80, clickable: true })",
  };
  const char *const gestures[] = {"tap 15 15", "hold 40 30 500", "drag 150 10 20 60 150"};
  const char *const deletions[] = {"w.delete()", "lv.screen().clean()", "lv.screen().clean(); lv.button(lv.screen(), { w: 300, h: 160 })",
                                   "w.set({ hidden: true })", "sys.launch('/app.js')"};
  int raised = 0;
  for (const char *make : makes) {
    for (const char *event : {"press", "pressing", "longpress", "release", "click", "change", "ready", "cancel"}) {
      for (const char *deletion : deletions) {
        boot(std::string("lv.screen().set({ pad: 0 }); const box = lv.obj(lv.screen(), { w: '100%', h: '100%', pad: 0, border: 0 });"
                         "lv.obj(box, { y: 400 }); const w = ") + make + "; let once = false; w.on('" + event + "', () => { if (once) return; once = true; console.log('went=1'); " + deletion + "; });");
        for (const char *gesture : gestures) {
          const size_t mark = host_serial_mark();
          const std::string got = answer(std::string("touch ") + gesture);
          const std::string stopped = std::string("[touch] stopped ") + gesture + ": the script it was for is gone";
          if (got != std::string("[touch] done ") + gesture && !(got == stopped && deletion[0] == 's'))
            bad((std::string(make) + ", " + event + ", " + deletion).c_str(), got);
          raised += times(since(mark), "went=1");
          turn(3);
        }
      }
    }
  }
  check("deleted: the handlers did run", raised > 300);
  boot(std::string(kListen) + "listen(lv.button(lv.screen(), { x: 0, y: 0, w: 100, h: 50 }), 'b');");
  check_done("deleted: and the finger is whole", "tap 5 5");
  check_text("deleted: after all that", repl("told()"), "b:press b:release b:click");
}

// The tree gives places on the screen, and the commands take those, however LVGL has
// turned it from what the panel is.
void a_turned_display() {
  lv_display_t *display = lv_display_get_default();
  const lv_display_rotation_t all[] = {LV_DISPLAY_ROTATION_90, LV_DISPLAY_ROTATION_180, LV_DISPLAY_ROTATION_270};
  for (const lv_display_rotation_t rotation : all) {
    const std::string name = "turned by " + std::to_string(90 * static_cast<int>(rotation));
    lv_display_set_rotation(display, rotation);
    boot("lv.screen().on('press', (w, x, y) => { globalThis.at = x + ',' + y; });");
    check_done(name, "tap 7 100");
    check_text(name + ": it is where it was sent", repl("at"), "7,100");
    const bool upright = rotation != LV_DISPLAY_ROTATION_180;  // 172 wide and 320 high
    check_done(name + ": the last pixel", upright ? "tap 171 319" : "tap 319 171");
    for (const std::string past : {upright ? "tap 172 319" : "tap 320 171", upright ? "tap 171 320" : "tap 319 172"})
      check_text(name + ": and one past it, " + past, answer("touch " + past), "[touch] refused " + past + ": that is not on the screen");
  }
  lv_display_set_rotation(display, LV_DISPLAY_ROTATION_0);
}

}  // namespace

int main() {
  host_lvgl_begin();
  {
    // LVGL reads the newest device first. A sketch makes its own before the layer does.
    Person older;
    boot("");
    two_fingers("this one is read first", older, "a:press a:release");
  }
  {
    Person newer;
    two_fingers("the person's is read first", newer, "");
  }
  the_tree();
  every_kind();
  a_row_with_columns();
  a_tree_of_many();
  a_tree_at_any_time();
  the_gestures();
  what_is_refused();
  whose_line_it_is();
  a_person_holds_on();
  deleted_under_it();
  a_turned_display();

  jsvm_stop();
  host_lvgl_end();
  return report("test_remote");
}
