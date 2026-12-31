// tree_dump.cpp — the `tree` serial command.
//
// Everything here comes from LVGL and from what the layer keeps in LVGL's own widgets.
// Nothing asks the engine for anything, so it works with no script running, and no getter
// or toString() of a script's can run while the tree is being walked.

#include "tree_dump.h"

#include <lvgl_private.h>  // the name of a widget's class

#include "jsvm_internal.h"

// How many widgets one command prints. A screen has a few dozen, and a list of a thousand
// rows would keep the one task that draws busy for as long as the port takes.
static constexpr uint32_t kMaxWidgets = 500;

// How much of a text is printed, in characters.
static constexpr uint32_t kMaxText = 200;

// ---------------------------------------------------------------- writing JSON

// Plain ASCII, whatever the text has in it, so that neither the port's encoding nor a line
// break in a label can spoil a line.
class JsonLine {
 public:
  void key(const char *name) {
    raw(used_any_ ? ",\"" : "{\"");
    used_any_ = true;
    raw(name);
    raw("\":");
  }

  void number(const char *name, int32_t n) {
    key(name);
    value(n);
  }

  void flag(const char *name, bool on) {
    key(name);
    raw(on ? "true" : "false");
  }

  void word(const char *name, const char *s) { text(name, s, strlen(s)); }

  // Returns false if there was more than kMaxText of it.
  bool text(const char *name, const char *s, size_t len) {
    key(name);
    raw("\"");
    const char *const end = s + len;
    for (uint32_t n = 0; s < end; n++) {
      if (n == kMaxText) {
        raw("\"");
        return false;
      }
      character(next(&s, end));
    }
    raw("\"");
    return true;
  }

  void numbers(const char *name, std::initializer_list<int32_t> all) {
    key(name);
    const char *before = "[";
    for (const int32_t n : all) {
      raw(before);
      value(n);
      before = ",";
    }
    raw("]");
  }

  void end() {
    raw("}\n");
    flush();
  }

 private:
  char buf_[256];
  size_t used_ = 0;
  bool used_any_ = false;

  void flush() {
    buf_[used_] = '\0';
    Serial.print(buf_);
    used_ = 0;
  }

  void raw(const char *s) {
    for (; *s; s++) {
      if (used_ == sizeof(buf_) - 1) flush();
      buf_[used_++] = *s;
    }
  }

  void value(int32_t n) {
    char s[12];
    snprintf(s, sizeof(s), "%d", static_cast<int>(n));
    raw(s);
  }

  void unit(uint32_t u) {
    char s[8];
    snprintf(s, sizeof(s), "\\u%04x", static_cast<unsigned>(u & 0xFFFF));
    raw(s);
  }

  void character(uint32_t c) {
    if (c >= 0x10000) {
      unit(0xD800 + ((c - 0x10000) >> 10));
      unit(0xDC00 + ((c - 0x10000) & 0x3FF));
    } else if (c < 0x20 || c > 0x7E) {
      unit(c);
    } else {
      const char s[] = {static_cast<char>(c), '\0'};
      if (c == '"' || c == '\\') raw("\\");
      raw(s);
    }
  }

  // The next character of UTF-8, or U+FFFD for a byte that is none. LVGL can have cut a
  // text anywhere.
  static uint32_t next(const char **s, const char *end) {
    const uint8_t first = static_cast<uint8_t>(*(*s)++);
    if (first < 0x80) return first;
    const int more = first >= 0xF0 ? 3 : first >= 0xE0 ? 2 : 1;
    if (first < 0xC0 || first > 0xF4) return 0xFFFD;
    uint32_t c = first & (0x3F >> more);
    for (int i = 0; i < more; i++) {
      if (*s == end || (static_cast<uint8_t>(**s) & 0xC0) != 0x80) return 0xFFFD;
      c = c << 6 | (static_cast<uint8_t>(*(*s)++) & 0x3F);
    }
    return c <= 0x10FFFF ? c : 0xFFFD;
  }
};

// ---------------------------------------------------------------- what a widget is

static bool is_a(const lv_obj_t *obj, const lv_obj_class_t *cls) { return obj && lv_obj_check_type(obj, cls); }

static bool is_tab_page(lv_obj_t *obj) {
  lv_obj_t *in = lv_obj_get_parent(obj), *over = in ? lv_obj_get_parent(in) : nullptr;
  return is_a(over, &lv_tabview_class) && lv_tabview_get_content(over) == in;
}

// The name of its maker in `lv`, which is LVGL's own name for the class but for the
// "lv_" in front, or what else a script gets it from. LVGL's parts go by the same rule.
static const char *kind_of(lv_obj_t *obj) {
  if (obj == lv_screen_active()) return "screen";
  if (obj == lv_layer_top()) return "top";
  if (lv_obj_has_flag(obj, kJsvmBoxFlag)) return "box";
  if (is_a(obj, &lv_list_button_class)) return "row";
  if (is_tab_page(obj)) return "tab";
  const char *name = lv_obj_get_class(obj)->name;
  return strncmp(name, "lv_", 3) == 0 ? name + 3 : name;
}

struct Text {
  const char *s = nullptr;
  size_t len = 0;
};

static Text whole(const char *s) { return {s, s ? strlen(s) : 0}; }

static Text option(const char *options, uint32_t row) {
  while (row-- && options) {
    options = strchr(options, '\n');
    if (options) options++;
  }
  return {options, options ? strcspn(options, "\n") : 0};
}

static bool is_password(const lv_obj_t *obj) {
  return is_a(obj, &lv_textarea_class) && lv_textarea_get_password_mode(obj);
}

// What a password field holds is not given away, and neither is its label, in which the
// last character typed can be read for a moment.
static Text text_of(lv_obj_t *obj) {
  if (is_password(obj) || is_password(lv_obj_get_parent(obj))) return {};
  if (is_a(obj, &lv_checkbox_class)) return whole(lv_checkbox_get_text(obj));
  if (is_a(obj, &lv_textarea_class)) return whole(lv_textarea_get_text(obj));
  if (is_a(obj, &lv_dropdown_class)) return option(lv_dropdown_get_options(obj), lv_dropdown_get_selected(obj));
  if (is_a(obj, &lv_roller_class)) return option(lv_label_get_text(lv_obj_get_child(obj, 0)), lv_roller_get_selected(obj));
  if (lv_obj_has_class(obj, &lv_label_class)) return whole(lv_label_get_text(obj));
  if (!lv_obj_has_class(obj, &lv_button_class)) return {};
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
    lv_obj_t *child = lv_obj_get_child(obj, i);
    if (is_a(child, &lv_label_class)) return whole(lv_label_get_text(child));
  }
  return {};
}

static void print_value(JsonLine *line, lv_obj_t *obj) {
  if (is_a(obj, &lv_slider_class) || is_a(obj, &lv_bar_class)) line->number("value", lv_bar_get_value(obj));
  if (is_a(obj, &lv_arc_class)) line->number("value", lv_arc_get_value(obj));
  if (is_a(obj, &lv_roller_class)) line->number("value", lv_roller_get_selected(obj));
  if (is_a(obj, &lv_tabview_class)) line->number("value", lv_tabview_get_tab_active(obj));
  if (is_a(obj, &lv_switch_class) || is_a(obj, &lv_checkbox_class)) line->flag("value", lv_obj_has_state(obj, LV_STATE_CHECKED));
  if (is_a(obj, &lv_led_class)) line->flag("value", jsvm_led_is_on(obj));
  if (is_a(obj, &lv_dropdown_class)) {
    line->number("value", lv_dropdown_get_selected(obj));
    line->flag("open", lv_dropdown_is_open(obj));
  }
}

// Apart from walk(), so that the buffer is on the stack once and not for every level.
static __attribute__((noinline)) void print_widget(lv_obj_t *obj, uint32_t depth) {
  JsonLine line;
  line.number("depth", depth);
  line.word("kind", kind_of(obj));
  if (depth > 0 && !lv_obj_has_flag(obj, kJsvmScriptFlag)) line.flag("part", true);
  lv_area_t at;
  lv_obj_get_coords(obj, &at);
  line.number("x", at.x1);
  line.number("y", at.y1);
  line.number("w", lv_area_get_width(&at));
  line.number("h", lv_area_get_height(&at));

  if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) line.flag("hidden", true);
  if (lv_obj_has_flag(obj, LV_OBJ_FLAG_CLICKABLE)) line.flag("clickable", true);
  if (lv_obj_has_state(obj, LV_STATE_DISABLED)) line.flag("disabled", true);
  if (lv_obj_has_state(obj, LV_STATE_PRESSED)) line.flag("pressed", true);
  if (lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLLABLE)) {
    line.flag("scrollable", true);
    const int32_t left = LV_MAX(0, lv_obj_get_scroll_left(obj)), top = LV_MAX(0, lv_obj_get_scroll_top(obj));
    const int32_t right = LV_MAX(0, lv_obj_get_scroll_right(obj)), bottom = LV_MAX(0, lv_obj_get_scroll_bottom(obj));
    if (left || top || right || bottom) line.numbers("beyond", {left, top, right, bottom});
  }
  const bool across = lv_obj_has_flag(obj, kJsvmKeepHorFlag), down = lv_obj_has_flag(obj, kJsvmKeepVerFlag);
  if (across || down) line.word("keepDrag", across && down ? "both" : across ? "horizontal" : "vertical");

  const Text text = text_of(obj);
  if (text.s && !line.text("text", text.s, text.len)) line.flag("cut", true);
  if (is_password(obj)) line.number("password", lv_text_get_encoded_length(lv_textarea_get_text(obj)));
  print_value(&line, obj);
  line.end();
}

// ---------------------------------------------------------------- the command

static uint32_t count(const lv_obj_t *obj) {
  uint32_t n = 1;
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) n += count(lv_obj_get_child(obj, i));
  return n;
}

// Prints those of obj and what is in it whose number is in [from, to). `at` is obj's.
// Returns the number of the next widget after them.
static uint32_t walk(lv_obj_t *obj, uint32_t depth, uint32_t at, uint32_t from, uint32_t to) {
  if (at >= from && at < to) print_widget(obj, depth);
  at++;
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) at = walk(lv_obj_get_child(obj, i), depth + 1, at, from, to);
  return at;
}

void jsvm_tree_command(const char *args, const char *app) {
  char *end;
  const long first = strtol(args, &end, 10);
  if (*end || first < 0) {
    Serial.println("[tree] refused: it takes the number of the widget to start with, or nothing");
    return;
  }
  lv_obj_t *const roots[] = {lv_screen_active(), lv_layer_top()};
  uint32_t total = 0;
  for (lv_obj_t *root : roots) {
    lv_obj_update_layout(root);
    total += count(root);
  }
  const uint32_t from = LV_MIN(static_cast<uint32_t>(LV_MIN(first, INT32_MAX)), total);
  const uint32_t to = LV_MIN(from + kMaxWidgets, total);
  Serial.printf("[tree] begin %u of %u in %s\n", (unsigned)from, (unsigned)total, app);
  uint32_t at = 0;
  for (lv_obj_t *root : roots) at = walk(root, 0, at, from, to);
  Serial.printf("[tree] end %u of %u\n", (unsigned)to, (unsigned)total);
}
