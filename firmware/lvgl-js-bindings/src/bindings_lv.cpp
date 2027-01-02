// bindings_lv.cpp — the `lv` global: widgets, props, and widget methods.
//
// This module owns vocabulary, not lifetime. Anything that has to outlive a
// call (an event handler, a timer callback) is handed to the core, which dups
// it and frees it at one place; nothing here stores a JSValue.
//
// Adding a widget is three lines: a WidgetKind, a case in js_lv_make's switch,
// and a row in kMakers, plus one in kMadeOfParts if LVGL builds it out of children
// it finds by position or by pointer. They all share apply_props, which is why
// this file has no per-widget structure — there is nothing per-widget to hold.

#include "jsvm_internal.h"

#include <forward_list>
#include <iterator>
#include <new>
#include <string_view>

#include <lvgl_private.h>  // whether a layout pass is running, and what a finger is on

// ---------------------------------------------------------------- names for values

static constexpr int32_t kNoFlex = -1;  // the rest are of lv_flex_flow_t

static const struct { const char *name; int32_t code; } kFlexFlows[] = {
    {"none", kNoFlex},
    {"row", LV_FLEX_FLOW_ROW},
    {"column", LV_FLEX_FLOW_COLUMN},
    {"row-wrap", LV_FLEX_FLOW_ROW_WRAP},
    {"column-wrap", LV_FLEX_FLOW_COLUMN_WRAP},
};

static const struct { const char *name; lv_flex_align_t code; } kFlexAligns[] = {
    {"start", LV_FLEX_ALIGN_START},
    {"end", LV_FLEX_ALIGN_END},
    {"center", LV_FLEX_ALIGN_CENTER},
    {"between", LV_FLEX_ALIGN_SPACE_BETWEEN},
    {"around", LV_FLEX_ALIGN_SPACE_AROUND},
    {"evenly", LV_FLEX_ALIGN_SPACE_EVENLY},
};

static const struct { const char *name; lv_align_t code; } kAligns[] = {
    {"center", LV_ALIGN_CENTER},
    {"top-left", LV_ALIGN_TOP_LEFT},
    {"top-mid", LV_ALIGN_TOP_MID},
    {"top-right", LV_ALIGN_TOP_RIGHT},
    {"bottom-left", LV_ALIGN_BOTTOM_LEFT},
    {"bottom-mid", LV_ALIGN_BOTTOM_MID},
    {"bottom-right", LV_ALIGN_BOTTOM_RIGHT},
    {"left-mid", LV_ALIGN_LEFT_MID},
    {"right-mid", LV_ALIGN_RIGHT_MID},
};

static const struct { const char *name; lv_text_align_t code; } kTextAligns[] = {
    {"left", LV_TEXT_ALIGN_LEFT},
    {"center", LV_TEXT_ALIGN_CENTER},
    {"right", LV_TEXT_ALIGN_RIGHT},
};

static const struct { const char *name; lv_label_long_mode_t code; } kLongModes[] = {
    {"wrap", LV_LABEL_LONG_MODE_WRAP},
    {"dots", LV_LABEL_LONG_MODE_DOTS},
    {"scroll", LV_LABEL_LONG_MODE_SCROLL},
    {"circular", LV_LABEL_LONG_MODE_SCROLL_CIRCULAR},
    {"clip", LV_LABEL_LONG_MODE_CLIP},
};

// Only sizes compiled into the firmware are reachable; anything else is
// ignored so a script degrades rather than throwing. Add a size by enabling
// LV_FONT_MONTSERRAT_<n> in lv_conf.h and adding a case here.
static const lv_font_t *font_by_size(int px) {
  switch (px) {
    case 14: return &lv_font_montserrat_14;
    case 16: return &lv_font_montserrat_16;
    case 20: return &lv_font_montserrat_20;
#if LV_FONT_MONTSERRAT_28
    case 28: return &lv_font_montserrat_28;
#endif
#if LV_FONT_MONTSERRAT_40
    case 40: return &lv_font_montserrat_40;
#endif
    default: return nullptr;
  }
}

// ---------------------------------------------------------------- digits of one width

// The digits of these fonts differ in width, and LVGL has no fixed pitch to ask for. So
// `fixedDigits` is a font of its own to LVGL: a copy of the other's few fields, with its
// bitmaps, in which each digit takes the room of the widest one and stands in the middle of
// that. A widget and LVGL's drawing keep a pointer to it, so one that has been made stays.
//
// The font is also where the prop is kept. One that is `borrowed` is on a widget that was
// given no `font`, over the one that it takes on from the widget it is in.
struct FixedFont {
  lv_font_t font;
  const lv_font_t *plain;
  int32_t pitch;
  bool borrowed;
};

static bool is_digit(uint32_t letter) { return letter >= '0' && letter <= '9'; }

// Neither side of a digit is kerned, or how wide a text is would depend on which digit it is.
static bool fixed_glyph_cb(const lv_font_t *font, lv_font_glyph_dsc_t *out, uint32_t letter, uint32_t next) {
  const FixedFont *fixed = static_cast<const FixedFont *>(font->user_data);
  const lv_font_t *plain = fixed->plain;
  if (!plain->get_glyph_dsc(plain, out, letter, is_digit(letter) || is_digit(next) ? 0 : next)) return false;
  if (is_digit(letter)) {
    out->ofs_x += (fixed->pitch - out->adv_w) / 2;
    out->adv_w = fixed->pitch;
  }
  return true;
}

static const FixedFont *fixed_font(const lv_font_t *font) {
  return font->get_glyph_dsc == fixed_glyph_cb ? static_cast<const FixedFont *>(font->user_data) : nullptr;
}

static const lv_font_t *with_fixed_digits(const lv_font_t *font, bool borrowed) {
  static std::forward_list<FixedFont> made;  // two at most for each font there is
  const FixedFont *fixed = fixed_font(font);
  const lv_font_t *plain = fixed ? fixed->plain : font;
  for (const FixedFont &f : made)
    if (f.plain == plain && f.borrowed == borrowed) return &f.font;
  made.push_front({*plain, plain, 0, borrowed});
  FixedFont &f = made.front();
  f.font.get_glyph_dsc = fixed_glyph_cb;
  f.font.user_data = &f;
  for (uint32_t digit = '0'; digit <= '9'; digit++) f.pitch = LV_MAX(f.pitch, lv_font_get_glyph_width(plain, digit, 0));
  return &f.font;
}

// ---------------------------------------------------------------- reading props

// Reading a prop can run script: a getter, a Proxy's trap, the toString() or
// valueOf() of the value, Error.prepareStackTrace() when a conversion fails. That
// script may delete the widget the props are for. So a props object is read into C
// values first, and only then is the widget looked up and changed. What each half
// is given keeps them apart: read_props() has a JSContext and no lv_obj_t to use,
// apply_props() has the lv_obj_t and no JSContext to convert anything with.

template <typename T>
struct Prop {
  bool given = false;  // undefined and null count as not given
  T v{};
};

// A style that a script sets over the theme's, or gives back to it with the word "theme".
template <typename T>
struct Themed {
  bool theme = false;
  T v{};
};

// A background: a color, or none at all.
struct Fill {
  bool none = false;
  lv_color_t color{};
};

struct Pair { int32_t a, b; };
struct FlexAlign { lv_flex_align_t main, cross; };

// Roller and dropdown take their choices as one newline-separated string.
struct OptionText {
  char *s = nullptr;  // malloc'd
  OptionText() = default;
  OptionText(const OptionText &) = delete;
  OptionText &operator=(const OptionText &) = delete;
  ~OptionText() { free(s); }

  bool append(const char *item) {
    const size_t n = strlen(item);
    if (used_ + n + 2 > room_) {
      const size_t room = (used_ + n + 2) * 2;
      char *grown = static_cast<char *>(realloc(s, room));
      if (!grown) return false;
      s = grown;
      room_ = room;
    }
    if (count_++) s[used_++] = '\n';
    memcpy(s + used_, item, n + 1);
    used_ += n;
    return true;
  }

 private:
  size_t used_ = 0, room_ = 0, count_ = 0;
};

// The whole number in 32 bits that is nearest to n, for what is held to limits: a value, an
// end of a range. JS_ToInt32() keeps the low 32 bits instead, which makes 3e9 a negative
// number and 2 ** 32 zero.
static int32_t nearest_int32(double n) {
  return isnan(n) ? 0 : static_cast<int32_t>(LV_CLAMP(INT32_MIN, n, INT32_MAX));
}

// False with an exception pending if v cannot be a number.
static bool to_nearest_int32(JSContext *ctx, JSValueConst v, int32_t *out) {
  double n = 0;
  if (JS_ToFloat64(ctx, &n, v)) return false;
  *out = nearest_int32(n);
  return true;
}

// What `value` was given as, in the one of these that the widget's kind takes.
struct WidgetValue {
  int32_t n = 0;
  bool on = false;
  JsvmText text;
};

// Converts a value for a widget of class cls. False with an exception pending if
// the value cannot be. A kind that has no value leaves it unconverted.
static bool read_value(JSContext *ctx, JSValueConst v, const lv_obj_class_t *cls, WidgetValue *out) {
  if (cls == &lv_textarea_class) return out->text.read(ctx, v);
  if (cls == &lv_switch_class || cls == &lv_checkbox_class || cls == &lv_led_class) {
    out->on = JS_ToBool(ctx, v);
    return true;
  }
  if (cls == &lv_slider_class || cls == &lv_bar_class || cls == &lv_arc_class ||
      cls == &lv_roller_class || cls == &lv_dropdown_class || cls == &lv_tabview_class)
    return to_nearest_int32(ctx, v, &out->n);
  return true;
}

// Every key that a PropReader is asked for, in the order that read_props() reads them in.
//
// The engine looks a property up by an atom, which is its number for a name. It drops one
// that nobody holds, as most of these are, and JS_GetPropertyStr() would have it made again
// for every read of every call, which takes far longer than the look itself. So each of these
// is made when it is first asked for, and held until js_teardown_lv().
static constexpr const char *kPropNames[] = {
    "w", "h", "align", "x", "y", "text", "bg", "color", "font", "fixedDigits", "range", "value", "pad", "radius",
    "scroll", "hidden", "flex", "flexAlign", "border", "borderColor", "clickable", "textAlign", "gap", "opacity",
    "longMode", "disabled", "rotation", "angles", "knob", "arcWidth", "trackColor", "indicatorColor", "knobColor",
    "points", "divs", "bar", "options", "infinite", "visibleRows", "brightness", "duration", "sweep", "placeholder",
    "password", "oneLine", "maxLength", "seriesColor",
};
static JSAtom g_prop_atoms[std::size(kPropNames)];  // JS_ATOM_NULL for one not made yet

// A key as its place in those two. The compiler works it out, and stops at a key that is not
// there, because it may not read past the end.
struct PropName {
  size_t at = 0;
  consteval PropName(const char *key) {
    while (kPropNames[at] != std::string_view(key)) at++;
  }
};

void js_teardown_lv() {
  for (JSAtom &atom : g_prop_atoms) {
    JS_FreeAtom(jsvm_ctx, atom);
    atom = JS_ATOM_NULL;
  }
}

// Reads props off an object, one call for each: the key, and where its value goes.
// Once one of them throws, the rest do nothing and the exception stays pending.
class PropReader {
 public:
  PropReader(JSContext *ctx, JSValueConst props) : ctx_(ctx), props_(props) {}

  bool ok() const { return ok_; }

  void number(PropName key, Prop<int32_t> *out) {
    read(key, out, [&](JSValueConst v) { return JS_ToInt32(ctx_, &out->v, v) == 0; });
  }

  // One that the widget holds to limits of its own.
  void held_number(PropName key, Prop<int32_t> *out) {
    read(key, out, [&](JSValueConst v) { return to_nearest_int32(ctx_, v, &out->v); });
  }

  void flag(PropName key, Prop<bool> *out) {
    read(key, out, [&](JSValueConst v) { out->v = JS_ToBool(ctx_, v); return true; });
  }

  void text(PropName key, Prop<JsvmText> *out) {
    read(key, out, [&](JSValueConst v) { return out->v.read(ctx_, v); });
  }

  void value(PropName key, const lv_obj_class_t *cls, Prop<WidgetValue> *out) {
    read(key, out, [&](JSValueConst v) { return read_value(ctx_, v, cls, &out->v); });
  }

  // Sizes accept a number of pixels, "50%" of the parent's content area, or
  // "content" to shrink-wrap children. Percentages are what let a script lay
  // out for any resolution instead of one panel's pixel count.
  void size(PropName key, Prop<int32_t> *out) {
    read(key, out, [&](JSValueConst v) {
      if (!JS_IsString(v)) return JS_ToInt32(ctx_, &out->v, v) == 0;
      JsvmText s;
      if (!s.read(ctx_, v)) return false;
      const size_t len = strlen(s.c_str());
      if (len && s.c_str()[len - 1] == '%') {
        out->v = LV_PCT(static_cast<int32_t>(strtol(s.c_str(), nullptr, 10)));
      } else {
        out->v = LV_SIZE_CONTENT;  // "content", and anything else we don't know
      }
      return true;
    });
  }

  // 0xff8800, "#ff8800" or "ff8800". Anything else is not a colour, and ignored.
  void color(PropName key, Prop<lv_color_t> *out) {
    read(key, out, [&](JSValueConst v) { return to_color(v, &out->v, &out->given); });
  }

  // One of those, or "theme".
  void theme_color(PropName key, Prop<Themed<lv_color_t>> *out) {
    read(key, out, [&](JSValueConst v) {
      return says(v, "theme", &out->v.theme) && (out->v.theme || to_color(v, &out->v.v, &out->given));
    });
  }

  // A number that the widget holds to limits of its own, or "theme".
  void theme_number(PropName key, Prop<Themed<int32_t>> *out) {
    read(key, out, [&](JSValueConst v) {
      return says(v, "theme", &out->v.theme) && (out->v.theme || to_nearest_int32(ctx_, v, &out->v.v));
    });
  }

  // A color, "none" or "theme".
  void theme_fill(PropName key, Prop<Themed<Fill>> *out) {
    read(key, out, [&](JSValueConst v) {
      return says(v, "theme", &out->v.theme) && says(v, "none", &out->v.v.none) &&
             (out->v.theme || out->v.v.none || to_color(v, &out->v.v.color, &out->given));
    });
  }

  // From 0 to 1, as an opacity of LVGL's, or "theme". What is no number is ignored.
  void theme_fraction(PropName key, Prop<Themed<lv_opa_t>> *out) {
    read(key, out, [&](JSValueConst v) {
      double n = 0;
      if (!says(v, "theme", &out->v.theme) || (!out->v.theme && JS_ToFloat64(ctx_, &n, v))) return false;
      if (isnan(n)) out->given = false;
      else out->v.v = static_cast<lv_opa_t>(lround(LV_CLAMP(0.0, n, 1.0) * static_cast<int>(LV_OPA_COVER)));
      return true;
    });
  }

  // One of a table's names, or "theme". Any other is ignored.
  template <typename Entry, size_t N, typename Code>
  void theme_word(PropName key, const Entry (&table)[N], Prop<Themed<Code>> *out) {
    read(key, out, [&](JSValueConst v) {
      JsvmText s;
      if (!s.read(ctx_, v)) return false;
      out->v.theme = strcmp(s.c_str(), "theme") == 0;
      out->given = out->v.theme;
      for (auto &e : table) {
        if (strcmp(s.c_str(), e.name) == 0) { out->v.v = e.code; out->given = true; break; }
      }
      return true;
    });
  }

  // [a, b]
  void pair(PropName key, Prop<Pair> *out) {
    read(key, out, [&](JSValueConst v) { return item(v, 0, &out->v.a) && item(v, 1, &out->v.b); });
  }

  // One of a table's names. A name that is not in it leaves a null.
  template <typename Entry, size_t N, typename Code>
  void word(PropName key, const Entry (&table)[N], Prop<const Code *> *out) {
    read(key, out, [&](JSValueConst v) {
      JsvmText s;
      if (!s.read(ctx_, v)) return false;
      for (auto &e : table) {
        if (strcmp(s.c_str(), e.name) == 0) { out->v = &e.code; break; }
      }
      return true;
    });
  }

  // "main" or ["main", "cross"]
  void flex_align(PropName key, Prop<FlexAlign> *out) {
    read(key, out, [&](JSValueConst v) {
      if (JS_IsString(v)) return align_word(v, &out->v.main);
      lv_flex_align_t *const places[] = {&out->v.main, &out->v.cross};
      for (uint32_t i = 0; i < 2; i++) {
        JSValue place = JS_GetPropertyUint32(ctx_, v, i);
        const bool ok = !JS_IsException(place) && (!JS_IsString(place) || align_word(place, places[i]));
        JS_FreeValue(ctx_, place);
        if (!ok) return false;
      }
      return true;
    });
  }

  // An array of choices, or one string for the caller who already has them joined.
  // Each is converted once: script that ran for a second time could answer with a
  // longer string than the first.
  void options(PropName key, Prop<OptionText> *out) {
    read(key, out, [&](JSValueConst v) {
      if (JS_IsString(v)) return option(v, &out->v);
      JSValue lenv = JS_GetPropertyStr(ctx_, v, "length");
      out->given = !JS_IsUndefined(lenv);
      uint32_t len = 0;
      bool ok = JS_ToUint32(ctx_, &len, lenv) == 0;
      JS_FreeValue(ctx_, lenv);
      if (ok && len == 0 && !out->v.append("")) ok = out_of_memory();
      for (uint32_t i = 0; ok && i < len; i++) {
        JSValue choice = JS_GetPropertyUint32(ctx_, v, i);
        ok = option(choice, &out->v);
        JS_FreeValue(ctx_, choice);
      }
      return ok;
    });
  }

 private:
  JSContext *ctx_;
  JSValueConst props_;
  bool ok_ = true;

  // convert() returns false with an exception pending when it cannot, and may
  // clear out->given for a value that means nothing.
  template <typename T, typename Convert>
  void read(PropName key, Prop<T> *out, Convert convert) {
    if (!ok_) return;
    JSValue v = look_up(key);
    if (JS_IsException(v)) {
      ok_ = false;
    } else if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
      out->given = true;
      ok_ = convert(v);
    }
    JS_FreeValue(ctx_, v);
  }

  // Not inlined, since read() is there once for each way to convert, and what every key goes
  // through is better in one place: half of a call's time is the wait for code from flash.
  [[gnu::noinline]] JSValue look_up(PropName key) {
    JSAtom &atom = g_prop_atoms[key.at];
    if (atom == JS_ATOM_NULL) atom = JS_NewAtom(ctx_, kPropNames[key.at]);
    if (atom == JS_ATOM_NULL) return JS_ThrowOutOfMemory(ctx_);
    return JS_GetProperty(ctx_, props_, atom);
  }

  bool to_color(JSValueConst v, lv_color_t *out, bool *given) {
    uint32_t rgb = 0;
    if (JS_IsNumber(v)) {
      JS_ToUint32(ctx_, &rgb, v);
    } else if (JS_IsString(v)) {
      JsvmText s;
      if (!s.read(ctx_, v)) return false;
      rgb = strtoul(s.c_str() + (s.c_str()[0] == '#'), nullptr, 16);
    } else {
      *given = false;
    }
    *out = lv_color_hex(rgb);
    return true;
  }

  bool says(JSValueConst v, const char *word, bool *out) {
    if (!JS_IsString(v)) return true;
    JsvmText s;
    if (!s.read(ctx_, v)) return false;
    *out = strcmp(s.c_str(), word) == 0;
    return true;
  }

  bool item(JSValueConst list, uint32_t i, int32_t *out) {
    JSValue v = JS_GetPropertyUint32(ctx_, list, i);
    const bool ok = to_nearest_int32(ctx_, v, out);  // fails for an exception too
    JS_FreeValue(ctx_, v);
    return ok;
  }

  bool align_word(JSValueConst v, lv_flex_align_t *out) {
    JsvmText s;
    if (!s.read(ctx_, v)) return false;
    for (auto &a : kFlexAligns) {
      if (strcmp(s.c_str(), a.name) == 0) { *out = a.code; break; }
    }
    return true;
  }

  bool option(JSValueConst v, OptionText *out) {
    JsvmText s;
    if (!s.read(ctx_, v)) return false;
    return out->append(s.c_str()) || out_of_memory();
  }

  bool out_of_memory() {
    JS_ThrowOutOfMemory(ctx_);
    return false;
  }
};

struct Props {
  Prop<int32_t> w, h, x, y, font, pad, radius, border;
  Prop<const lv_align_t *> align;
  Prop<JsvmText> text;
  Prop<Themed<Fill>> bg;
  Prop<lv_color_t> color, border_color;
  Prop<Themed<lv_text_align_t>> text_align;
  Prop<Themed<int32_t>> gap;
  Prop<Themed<lv_opa_t>> opacity;
  Prop<Themed<lv_color_t>> indicator_color, knob_color, track_color;  // slider, bar, arc, spinner, switch
  Prop<Pair> range;
  Prop<WidgetValue> value;
  Prop<bool> scroll, hidden, clickable, fixed_digits;
  Prop<bool> disabled;  // what a person operates
  Prop<const lv_label_long_mode_t *> long_mode;  // label
  Prop<const int32_t *> flex;
  Prop<FlexAlign> flex_align;
  Prop<int32_t> rotation;  // arc
  Prop<Pair> angles;
  Prop<bool> knob;
  Prop<Themed<int32_t>> arc_width;  // and spinner
  Prop<int32_t> points;  // chart
  Prop<Pair> divs;
  Prop<int32_t> bar;  // tabview
  Prop<OptionText> options;  // roller, dropdown
  Prop<bool> infinite;
  Prop<int32_t> visible_rows;
  Prop<int32_t> brightness;  // led
  Prop<int32_t> duration, sweep;  // spinner
  Prop<JsvmText> placeholder;  // textarea
  Prop<bool> password, one_line;
  Prop<int32_t> max_length;
};

// The Props of one call. Not on the stack, because script runs on top of them while they are
// read, at the bottom of a deep component tree in particular, and every new prop makes them
// larger. That script can make such a call again, which ends before the one it was made from
// goes on. So the outermost call has the one place that is always there, and only a call
// inside it takes its own from the engine's heap.
alignas(Props) static uint8_t g_props_place[sizeof(Props)];
static bool g_props_taken = false;

class HeldProps {
 public:
  explicit HeldProps(JSContext *ctx) : ctx_(ctx) {
    static_assert(alignof(Props) <= 8, "js_malloc() gives no more");
    void *const place = g_props_taken ? js_malloc(ctx, sizeof(Props)) : g_props_place;
    if (!place) return;
    g_props_taken = true;
    p_ = new (place) Props;
  }
  HeldProps(const HeldProps &) = delete;
  HeldProps &operator=(const HeldProps &) = delete;
  ~HeldProps() {
    if (!p_) return;
    p_->~Props();
    if (static_cast<void *>(p_) == g_props_place) g_props_taken = false;
    else js_free(ctx_, p_);
  }

  Props *get() const { return p_; }  // null with an exception pending if there is no memory

 private:
  JSContext *ctx_;
  Props *p_ = nullptr;
};

// Reads everything a widget of class cls takes. Returns false with an exception
// pending if script threw or a value cannot be converted, and then nothing has been
// applied. Unknown keys are ignored on purpose: scripts should degrade, not throw,
// when running on older firmware.
static bool read_props(JSContext *ctx, JSValueConst props, const lv_obj_class_t *cls, Props *p) {
  if (!JS_IsObject(props)) return true;
  PropReader in(ctx, props);

  in.size("w", &p->w);
  in.size("h", &p->h);
  in.word("align", kAligns, &p->align);
  in.number("x", &p->x);
  in.number("y", &p->y);
  in.text("text", &p->text);
  in.theme_fill("bg", &p->bg);
  in.color("color", &p->color);
  in.number("font", &p->font);
  in.flag("fixedDigits", &p->fixed_digits);
  in.pair("range", &p->range);
  in.value("value", cls, &p->value);
  in.held_number("pad", &p->pad);
  in.held_number("radius", &p->radius);
  in.flag("scroll", &p->scroll);
  in.flag("hidden", &p->hidden);
  in.word("flex", kFlexFlows, &p->flex);
  in.flex_align("flexAlign", &p->flex_align);
  in.held_number("border", &p->border);
  in.color("borderColor", &p->border_color);
  in.flag("clickable", &p->clickable);
  in.theme_word("textAlign", kTextAligns, &p->text_align);
  in.theme_number("gap", &p->gap);
  in.theme_fraction("opacity", &p->opacity);

  if (cls == &lv_label_class) in.word("longMode", kLongModes, &p->long_mode);
  if (cls == &lv_button_class || cls == &lv_list_button_class || cls == &lv_slider_class || cls == &lv_switch_class ||
      cls == &lv_arc_class || cls == &lv_checkbox_class || cls == &lv_roller_class || cls == &lv_dropdown_class ||
      cls == &lv_textarea_class)
    in.flag("disabled", &p->disabled);
  if (cls == &lv_arc_class) {
    in.number("rotation", &p->rotation);
    in.pair("angles", &p->angles);
    in.flag("knob", &p->knob);
  }
  if (cls == &lv_arc_class || cls == &lv_spinner_class) {
    in.theme_number("arcWidth", &p->arc_width);
    in.theme_color("trackColor", &p->track_color);
  }
  if (cls == &lv_slider_class || cls == &lv_bar_class || cls == &lv_arc_class || cls == &lv_spinner_class ||
      cls == &lv_switch_class)
    in.theme_color("indicatorColor", &p->indicator_color);
  if (cls == &lv_slider_class || cls == &lv_arc_class || cls == &lv_switch_class)
    in.theme_color("knobColor", &p->knob_color);
  if (cls == &lv_chart_class) {
    in.held_number("points", &p->points);
    in.pair("divs", &p->divs);
  }
  if (cls == &lv_tabview_class) in.number("bar", &p->bar);
  if (cls == &lv_roller_class || cls == &lv_dropdown_class) in.options("options", &p->options);
  if (cls == &lv_roller_class) {
    in.flag("infinite", &p->infinite);
    in.held_number("visibleRows", &p->visible_rows);
  }
  if (cls == &lv_led_class) in.held_number("brightness", &p->brightness);
  if (cls == &lv_spinner_class) {
    in.number("duration", &p->duration);
    in.number("sweep", &p->sweep);
  }
  if (cls == &lv_textarea_class) {
    in.text("placeholder", &p->placeholder);
    in.flag("password", &p->password);
    in.flag("oneLine", &p->one_line);
    in.number("maxLength", &p->max_length);
  }
  return in.ok();
}

// ---------------------------------------------------------------- setting text and values

static void widget_set_text(lv_obj_t *obj, const char *text) {
  if (lv_obj_check_type(obj, &lv_label_class)) {
    lv_label_set_text(obj, text);
    return;
  }
  if (lv_obj_check_type(obj, &lv_checkbox_class)) {
    lv_checkbox_set_text(obj, text);
    return;
  }
  if (lv_obj_has_class(obj, &lv_button_class)) {  // a list row is a kind of button
    // Reuse the button's existing label child if it has one, else create it.
    lv_obj_t *lbl = nullptr;
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
      lv_obj_t *c = lv_obj_get_child(obj, i);
      if (lv_obj_check_type(c, &lv_label_class)) { lbl = c; break; }
    }
    if (!lbl) {
      lbl = lv_label_create(obj);
      if (lv_obj_check_type(obj, &lv_list_button_class)) {  // like the one that LVGL makes a row with
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
        lv_obj_set_flex_grow(lbl, 1);
      }
    }
    lv_label_set_text(lbl, text);
    lv_obj_center(lbl);
  }
}

// No binding adds or removes a callback on a widget a script already holds, except
// the one .on() may add first of all: see EventHub in jsvm_core.cpp. So everything
// a textarea, a tabview, a keyboard, a dropdown, a slider, a roller, an arc, a spinner or
// a chart needs is put on it by js_lv_make().
static lv_obj_t *g_muted = nullptr;  // the textarea being set, a dropdown that the layer opens or closes, or end_press()'s

static void mute_event_cb(lv_event_t *e) {
  if (lv_event_get_current_target(e) == g_muted) lv_event_stop_processing(e);
}

// Which tab is shown changes when a person changes it, or a script says so. LVGL also
// works it out from how far the pages are scrolled whenever a scroll ends, and one ends
// each time it scrolls the shown page back into view after a resize, half way through
// laying out the new size. So that would end on another tab, raise a "change" that nobody
// made, and divide by the width of the pages, which is zero for a tabview that has been
// given no room. Only the end of a finger's own scroll, which is the one that comes with
// the device it was made with, gets through to LVGL, and only while there is a width.
// The state that says the pages are being scrolled is LVGL's to clear then, and has to go
// for the others too.
static void tabview_scrolled_cb(lv_event_t *e) {
  lv_obj_t *content = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
  if (lv_event_get_param(e) && lv_obj_get_content_width(content) > 0) return;
  lv_obj_remove_state(content, LV_STATE_SCROLLED);
  lv_event_stop_processing(e);
}

static void close_list_out_of_sight();  // a dropdown's, which can be on any tab

// A `value` past the last tab shows the last one, and is kept in user_data, one higher so
// that 0 is none, for the tabs that are still to be added: a tabview has none when it is
// made. What a person picks or a script says after that takes its place.
static void tabview_select(lv_obj_t *obj, int32_t tab) {
  const int32_t last = static_cast<int32_t>(lv_tabview_get_tab_count(obj)) - 1;
  lv_obj_set_user_data(obj, tab > last ? reinterpret_cast<void *>(static_cast<uintptr_t>(tab) + 1) : nullptr);
  const uint32_t held = static_cast<uint32_t>(LV_MAX(0, LV_MIN(tab, last)));
  // Not when it is there already, or a finger that is swiping would lose the pages.
  if (held == lv_tabview_get_tab_active(obj)) return;
  lv_tabview_set_active(obj, held, LV_ANIM_OFF);
  close_list_out_of_sight();
}

static void tabview_change_cb(lv_event_t *e) {
  lv_obj_set_user_data(static_cast<lv_obj_t *>(lv_event_get_current_target(e)), nullptr);
}

// A few widgets divide by their size or their range without asking whether it is zero,
// which resets the board. LVGL works most sizes out itself, from the parent, the padding
// and the layout, and may do so long after the script has run, so there is no prop to
// check for it. The size is looked at here instead, right before LVGL uses it. When there
// is no room, what LVGL is about to work with is taken away while it handles that one
// event, and is back before any handler of a script runs. The event itself is not
// stopped, so those hear the press they always would.
//
// A slider and an arc do nothing for a device that is no pointer, so a finger does not
// move them. A chart of type NONE has no point under a finger and draws no line. That and
// the grid it would also draw have to go when there is less than no room as well, because
// LVGL takes a negative width for a huge one there.
static lv_indev_t *g_hidden_finger = nullptr;
static uint32_t g_hidden_grid[2];

static bool has_room(lv_obj_t *obj) {
  if (lv_obj_check_type(obj, &lv_chart_class)) return lv_obj_get_content_width(obj) > 0 && lv_obj_get_content_height(obj) > 0;
  const int32_t w = lv_obj_get_width(obj), h = lv_obj_get_height(obj);
  const int32_t in_w = w - lv_obj_get_style_pad_left(obj, LV_PART_MAIN) - lv_obj_get_style_pad_right(obj, LV_PART_MAIN);
  const int32_t in_h = h - lv_obj_get_style_pad_top(obj, LV_PART_MAIN) - lv_obj_get_style_pad_bottom(obj, LV_PART_MAIN);
  if (lv_obj_check_type(obj, &lv_slider_class)) return (w >= h ? in_w : in_h) > 0;
  return LV_MIN(in_w, in_h) >= 2 && lv_arc_get_min_value(obj) != lv_arc_get_max_value(obj);  // a radius of 1
}

// LVGL keeps 4 bytes a point in its own heap, and restarts the board when a chart does not
// fit in it. On a 32-bit chip a large enough count also makes that size come round to next to
// nothing. Points past one for each pixel across only share columns, so this is more than a
// small panel can show, for 4 KB that jsvm_lvgl_room() always leaves.
static constexpr int32_t kMaxChartPoints = 1024;

// LVGL works out how high a chart's point is by multiplying how far its value is into the
// range by the chart's height, in 32 bits, and past those the line goes somewhere else. How
// wide a range can be then depends on a height that only LVGL knows. So for as long as LVGL
// draws a chart for which that is too much, it is given the pixels that the values come to
// for values, and the height for a range.
static int32_t g_chart_pixels[kMaxChartPoints], g_chart_range[2];
static int32_t *g_chart_values = nullptr;

static lv_chart_series_t *chart_series(lv_obj_t *obj) { return static_cast<lv_chart_series_t *>(lv_obj_get_user_data(obj)); }

static void chart_values_to_pixels(lv_obj_t *obj) {
  lv_chart_t *chart = reinterpret_cast<lv_chart_t *>(obj);
  const int32_t h = lv_obj_get_content_height(obj);
  const int64_t from = chart->ymin[0], span = chart->ymax[0] - from;
  lv_chart_series_t *ser = chart_series(obj);
  if (LV_ABS(span) * h <= INT32_MAX || !ser || chart->point_cnt > static_cast<uint32_t>(kMaxChartPoints)) return;

  const int64_t top = LV_MIN(h, INT32_MAX / h);  // fewer steps than pixels, if those are too many as well
  g_chart_values = ser->y_points;
  for (uint32_t i = 0; i < chart->point_cnt; i++) {
    const int32_t v = g_chart_values[i];
    g_chart_pixels[i] = v == LV_CHART_POINT_NONE ? v : static_cast<int32_t>(LV_CLAMP(0, (v - from) * top / span, top));
  }
  ser->y_points = g_chart_pixels;
  g_chart_range[0] = chart->ymin[0];
  g_chart_range[1] = chart->ymax[0];
  chart->ymin[0] = 0;
  chart->ymax[0] = static_cast<int32_t>(top);
}

static void chart_pixels_to_values(lv_obj_t *obj) {
  if (!g_chart_values) return;
  lv_chart_t *chart = reinterpret_cast<lv_chart_t *>(obj);
  chart_series(obj)->y_points = g_chart_values;
  chart->ymin[0] = g_chart_range[0];
  chart->ymax[0] = g_chart_range[1];
  g_chart_values = nullptr;
}

// LVGL adds the start of a slider's range to how far along the finger is, before it holds
// the sum to the range. For a finger that is many times the slider's length past its end
// the sum does not fit in 32 bits when the range starts far from 0. So the range starts at
// 0 for as long as LVGL looks at the finger.
static int32_t g_slider_start = 0;

static void slider_move_range(lv_obj_t *obj, int64_t by) {
  lv_bar_t *bar = reinterpret_cast<lv_bar_t *>(obj);
  for (int32_t *n : {&bar->min_value, &bar->max_value, &bar->start_value, &bar->cur_value})
    *n = static_cast<int32_t>(*n + by);
}

// ---------------------------------------------------------------- a finger on an arc

// LVGL turns an arc to where the finger is, and has two things about its ends wrong.
//
// An end is as far as a drag goes, and LVGL means it to be. But a finger that goes on past it
// is, on a full circle, over the other end at once, and once it has crossed the gap on any
// other. The arc then turns all the way back to it, through every value. So the layer keeps
// count of where along the ring the finger has gone. While that is past an end, it keeps the
// finger from LVGL and turns the arc to that end itself.
//
// And LVGL turns an arc by the time since it last moved, which it counts from anew each time
// it looks while the value is one of the ends. Where that is too little for half of the way
// to the next value, the arc never leaves. See arc_save_time().
//
// There is one finger, so there is one of these. A press on an arc starts it over.
static struct {
  bool known;       // that the finger has been seen, and `at` says where
  bool past;        // it has gone past an end
  int32_t at;       // in degrees from the start of the ring, which go on past either end
  bool turning;     // LVGL is looking at it, and had it turn the arc before
  uint32_t since;   // the time it counts from
} g_dial;

// How much of the circle an arc has, in degrees. 0 for one that LVGL cannot turn.
static int32_t arc_turn(const lv_arc_t *arc) {
  const int32_t turn = static_cast<int32_t>(arc->bg_angle_end - arc->bg_angle_start) % 360;
  return turn ? (turn + 360) % 360 : arc->bg_angle_end == arc->bg_angle_start ? 0 : 360;
}

static void arc_find_finger(lv_obj_t *obj) {
  const lv_arc_t *arc = reinterpret_cast<lv_arc_t *>(obj);
  const int32_t left = lv_obj_get_style_pad_left(obj, LV_PART_MAIN), top = lv_obj_get_style_pad_top(obj, LV_PART_MAIN);
  const int32_t r = LV_MIN(lv_obj_get_width(obj) - left - lv_obj_get_style_pad_right(obj, LV_PART_MAIN),
                           lv_obj_get_height(obj) - top - lv_obj_get_style_pad_bottom(obj, LV_PART_MAIN)) / 2;
  lv_point_t p;
  lv_indev_get_point(lv_indev_active(), &p);
  const int64_t x = p.x - (obj->coords.x1 + r + left), y = p.y - (obj->coords.y1 + r + top);
  const int32_t turn = arc_turn(arc);
  // Nearer to the middle than to the ring it is on its way across, to any place on that.
  if (!turn || 4 * (x * x + y * y) < static_cast<int64_t>(r) * r) {
    g_dial.known = g_dial.past = false;
    return;
  }
  const int32_t angle = lv_atan2(static_cast<int32_t>(y), static_cast<int32_t>(x)) - arc->rotation - arc->bg_angle_start;
  const int32_t on_ring = (angle % 360 + 360) % 360;

  if (!g_dial.known) {
    // One that comes down past an end is only there if it has hold of a knob at or near that
    // end. The reach is LVGL's own for an end, but no more than an eighth of the circle, which
    // it would come to on a tiny arc.
    const int32_t reach = static_cast<int32_t>(LV_MIN(45, 360 * lv_dpx(20) / (static_cast<int64_t>(r) * 628 / 100)));
    const int32_t knob = arc->last_angle - arc->bg_angle_start;
    const int32_t after = (on_ring - turn + 360) % 360, before = 360 - on_ring;
    const bool at_last = turn + after - knob <= reach, at_first = knob + before <= reach;
    g_dial.known = true;
    g_dial.at = at_last ? turn + after : at_first ? -before : on_ring;
    g_dial.past = at_last || at_first;
    return;
  }
  const bool from_ring = g_dial.at <= turn;
  const int32_t moved = ((on_ring - g_dial.at) % 360 + 540) % 360 - 180;
  if (LV_ABS(moved) > 90) {  // across the middle, between two looks
    g_dial.past = false;
    g_dial.at = on_ring;
    return;
  }
  g_dial.at += moved;
  // A full circle begins where it ends, but that is its end for one that comes round to there.
  const bool beyond = g_dial.at < 0 || g_dial.at > turn || g_dial.at >= 360;
  g_dial.past = beyond && (g_dial.past || from_ring);
  if (!g_dial.past) g_dial.at = on_ring;
  // However often it goes round out there, it is back when it comes back over the end.
  else if (g_dial.at > turn + 360) g_dial.at -= 360;
  else if (g_dial.at < -360) g_dial.at += 360;
}

// An arc that rests at an end counts the time since `since`, but no more than it needs to
// turn to the next value. That leaves a finger that has rested there for long no faster than
// one that has not.
static void arc_save_time(lv_arc_t *arc, uint32_t since) {
  const int64_t span = static_cast<int64_t>(arc->max_value) - arc->min_value;
  if (!span) return;  // since the "change" that has just been heard
  // LVGL rounds to the nearest value, so half a step will do. The time until it looks again
  // makes up for what it cuts off on the way.
  const uint32_t enough = static_cast<uint32_t>(arc_turn(arc) * 500 / span / arc->chg_rate);
  const uint32_t now = lv_tick_get();
  arc->last_tick = now - LV_MIN(now - since, enough);
}

// LVGL takes a value of -32768 for an arc that was given none, and leaves the ring and the
// knob where they were. An arc that really has it looks as it would with a value and a range
// that are one higher, so it has those while LVGL works out where the two go. This has to
// follow whatever sets an arc's value, range or angles.
static void arc_place_knob(lv_obj_t *obj) {
  lv_arc_t *arc = reinterpret_cast<lv_arc_t *>(obj);
  if (arc->value != INT16_MIN) return;
  const auto move = [arc](int32_t by) {
    for (int32_t *n : {&arc->min_value, &arc->max_value, &arc->value}) *n += by;
  };
  move(1);
  lv_arc_set_bg_start_angle(obj, arc->bg_angle_start);  // the same one, for what else it does
  move(-1);
}

// Turns an arc to the end that the finger is past, as fast as LVGL turns one. May delete it.
static void arc_turn_to_end(lv_obj_t *obj) {
  lv_arc_t *arc = reinterpret_cast<lv_arc_t *>(obj);
  const bool most = (g_dial.at > 0) == (arc->type != LV_ARC_MODE_REVERSE);
  const int64_t left = static_cast<int64_t>(most ? arc->max_value : arc->min_value) - arc->value;
  if (!left) {
    arc_save_time(arc, arc->last_tick);
    return;
  }
  const int64_t span = static_cast<int64_t>(arc->max_value) - arc->min_value;
  const int64_t by = span * arc->chg_rate * lv_tick_elaps(arc->last_tick) / (1000 * arc_turn(arc));
  if (!by) return;  // the time adds up
  arc->last_tick = lv_tick_get();
  lv_arc_set_value(obj, static_cast<int32_t>(arc->value + LV_CLAMP(-by, left, by)));
  arc_place_knob(obj);
  lv_obj_send_event(obj, LV_EVENT_VALUE_CHANGED, nullptr);
}

static void arc_before_lvgl(lv_obj_t *obj) {
  const lv_arc_t *arc = reinterpret_cast<lv_arc_t *>(obj);
  g_dial.turning = arc->dragging;
  if (!arc->dragging) g_dial.known = g_dial.past = false;
  arc_find_finger(obj);
  g_dial.since = arc->last_tick;
}

static void arc_after_lvgl(lv_obj_t *obj) {
  lv_arc_t *arc = reinterpret_cast<lv_arc_t *>(obj);
  arc_place_knob(obj);
  if (!g_dial.turning) return;
  g_dial.turning = false;
  if (g_dial.past) arc_turn_to_end(obj);
  else if (arc->value == arc->min_value || arc->value == arc->max_value) arc_save_time(arc, g_dial.since);
}

// ---------------------------------------------------------------- before and after LVGL

// Keeps the finger from LVGL while it handles one event.
static void hide_finger() {
  lv_indev_t *in = lv_indev_active();
  if (!in || in->type != LV_INDEV_TYPE_POINTER) return;
  g_hidden_finger = in;
  in->type = LV_INDEV_TYPE_NONE;
}

// The events that LVGL divides in. It raises others in the middle of these, which are to
// change nothing.
static bool divides_in(lv_obj_t *obj, lv_event_code_t code) {
  if (lv_obj_check_type(obj, &lv_chart_class)) return code == LV_EVENT_PRESSED || code == LV_EVENT_DRAW_MAIN;
  return code == LV_EVENT_PRESSING || code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST;
}

static void before_lvgl_cb(lv_event_t *e) {
  const lv_event_code_t code = lv_event_get_code(e);
  lv_obj_t *obj = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
  if (!divides_in(obj, code)) return;
  if (has_room(obj)) {
    if (code == LV_EVENT_DRAW_MAIN) {
      chart_values_to_pixels(obj);
    } else if (lv_obj_check_type(obj, &lv_slider_class)) {
      g_slider_start = reinterpret_cast<lv_bar_t *>(obj)->min_value;
      slider_move_range(obj, -static_cast<int64_t>(g_slider_start));
    } else if (code == LV_EVENT_PRESSING && lv_obj_check_type(obj, &lv_arc_class)) {
      arc_before_lvgl(obj);
      if (g_dial.turning && g_dial.past) hide_finger();
    }
    return;
  }
  if (lv_obj_check_type(obj, &lv_chart_class)) {
    lv_chart_t *chart = reinterpret_cast<lv_chart_t *>(obj);
    chart->type = LV_CHART_TYPE_NONE;
    if (code != LV_EVENT_DRAW_MAIN) return;
    g_hidden_grid[0] = chart->hdiv_cnt;
    g_hidden_grid[1] = chart->vdiv_cnt;
    chart->hdiv_cnt = chart->vdiv_cnt = 0;
    return;
  }
  hide_finger();
}

// A drag takes a slider's scroll chaining off, and only LVGL's own handling of a finger
// puts it back.
static void slider_chain_scroll(lv_obj_t *slider) {
  lv_obj_add_flag(slider, lv_obj_get_width(slider) >= lv_obj_get_height(slider) ? LV_OBJ_FLAG_SCROLL_CHAIN_VER
                                                                                : LV_OBJ_FLAG_SCROLL_CHAIN_HOR);
}

static void after_lvgl_cb(lv_event_t *e) {
  const lv_event_code_t code = lv_event_get_code(e);
  lv_obj_t *obj = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
  if (!divides_in(obj, code)) return;
  if (lv_obj_check_type(obj, &lv_chart_class)) {
    lv_chart_t *chart = reinterpret_cast<lv_chart_t *>(obj);
    chart_pixels_to_values(obj);
    if (chart->type != LV_CHART_TYPE_NONE) return;
    chart->type = LV_CHART_TYPE_LINE;
    if (code != LV_EVENT_DRAW_MAIN) return;
    chart->hdiv_cnt = g_hidden_grid[0];
    chart->vdiv_cnt = g_hidden_grid[1];
    return;
  }
  if (g_slider_start) slider_move_range(obj, g_slider_start);
  g_slider_start = 0;
  if (g_hidden_finger) {
    g_hidden_finger->type = LV_INDEV_TYPE_POINTER;
    g_hidden_finger = nullptr;
    if (code != LV_EVENT_PRESSING && lv_obj_check_type(obj, &lv_slider_class)) slider_chain_scroll(obj);
  }
  if (code == LV_EVENT_PRESSING && lv_obj_check_type(obj, &lv_arc_class)) arc_after_lvgl(obj);  // may delete obj
}

// LVGL cuts a round corner with a table that it makes for the radius, and for some radii from
// 922 on it never gets to the end of making it and writes on past its buffer. A radius comes
// out of a widget's size as often as from a prop, and one widget is drawn with several. So
// they are looked at in what LVGL is about to draw, in the one place that all of it comes
// through: the software renderer is asked about each task before any is drawn.
static constexpr int32_t kMaxMaskRadius = 921;

// A shadow is blurred in a square as wide as the shadow and the radius together, with 2 bytes
// a pixel, and LVGL restarts the board without the memory. This is 32 KB, of what
// jsvm_lvgl_room() always leaves in one piece, and enough for an LED as high as the panel.
static constexpr int32_t kMaxShadowCorner = 128;

static int32_t shadow_corner(const lv_draw_task_t *t, const lv_draw_box_shadow_dsc_t *shadow) {
  const int32_t half = LV_MIN(lv_area_get_width(&t->area), lv_area_get_height(&t->area)) / 2 + shadow->spread;
  return LV_MIN(shadow->radius, half) + shadow->width;
}

// The corners of a shape that is larger than this are drawn less round. A ring cannot be, so
// it is not drawn, and neither is a shadow. False for what is not to be drawn.
static bool hold_radius(lv_draw_task_t *t) {
  const auto hold = [](int32_t *radius) { *radius = LV_MIN(*radius, kMaxMaskRadius); };
  if (lv_draw_fill_dsc_t *fill = lv_draw_task_get_fill_dsc(t)) {
    hold(&fill->radius);
  } else if (lv_draw_border_dsc_t *border = lv_draw_task_get_border_dsc(t)) {
    hold(&border->radius);
  } else if (const lv_draw_box_shadow_dsc_t *shadow = lv_draw_task_get_box_shadow_dsc(t)) {
    return shadow_corner(t, shadow) <= kMaxShadowCorner;
  } else if (const lv_draw_arc_dsc_t *arc = lv_draw_task_get_arc_dsc(t)) {
    return arc->radius <= kMaxMaskRadius;
  } else if (lv_draw_mask_rect_dsc_t *mask = lv_draw_task_get_mask_rect_dsc(t)) {
    hold(&mask->radius);
  }
  return true;
}

// Each kind once for a script, since it would be said with every frame.
enum LeftOut : uint8_t { kLeftOutShape = 1, kLeftOutLayer = 2 };
static uint8_t g_said_left_out = 0;

static void say_left_out(LeftOut what, const lv_area_t &a) {
  if (g_said_left_out & what) return;
  g_said_left_out |= what;
  Serial.printf("[js] LVGL cannot draw a %s of %d x %d pixels, so it is left out\n",
                what == kLeftOutLayer ? "layer" : "text, shadow or round shape",
                (int)lv_area_get_width(&a), (int)lv_area_get_height(&a));
}

// A bar whose filled part is less round than the whole draws that part in a layer, which
// LVGL makes as large as the part, at 4 bytes a pixel. No more of it is seen than the
// piece of the screen that is being drawn, so the layer is made to hold only that.
static void cut_bar_layer(lv_layer_t *layer) {
  const lv_event_t *drawing = LV_GLOBAL_DEFAULT()->event_header;
  if (!layer->parent || !drawing || drawing->code != LV_EVENT_DRAW_MAIN ||
      !lv_obj_has_class(static_cast<lv_obj_t *>(drawing->current_target), &lv_bar_class)) return;
  lv_area_t seen;
  if (!lv_area_intersect(&seen, &layer->buf_area, &layer->parent->_clip_area)) {
    seen = {layer->buf_area.x1, layer->buf_area.y1, layer->buf_area.x1, layer->buf_area.y1};
  }
  layer->buf_area = layer->phy_clip_area = layer->_clip_area = seen;
  layer->user_data = layer;  // for place_cut_layer()
}

// The bar puts the layer where the whole part goes.
static void place_cut_layer(lv_draw_task_t *t) {
  if (t->type != LV_DRAW_TASK_TYPE_LAYER) return;
  lv_draw_image_dsc_t *dsc = static_cast<lv_draw_image_dsc_t *>(t->draw_dsc);
  const lv_layer_t *layer = static_cast<const lv_layer_t *>(dsc->src);
  if (layer->user_data == layer) t->area = t->_real_area = dsc->image_area = layer->buf_area;
}

static void (*g_sw_event)(lv_event_t *) = nullptr;

static void sw_event_cb(lv_event_t *e) {
  if (lv_event_get_code(e) == LV_EVENT_CHILD_CREATED) cut_bar_layer(static_cast<lv_layer_t *>(lv_event_get_param(e)));
  if (g_sw_event) g_sw_event(e);
}

static int32_t (*g_sw_evaluate)(lv_draw_unit_t *, lv_draw_task_t *) = nullptr;

static int32_t sw_evaluate_cb(lv_draw_unit_t *unit, lv_draw_task_t *t) {
  place_cut_layer(t);
  const bool drawn = hold_radius(t);
  const int32_t score = g_sw_evaluate(unit, t);
  if (!drawn) {
    say_left_out(kLeftOutShape, t->area);
    t->state = LV_DRAW_TASK_STATE_FINISHED;
  }
  return score;
}

// What the renderer takes of LVGL's heap for one task, at most. It does not ask whether it
// got it.
static size_t bytes_to_draw(lv_draw_task_t *t) {
  // For each radius a table, and another while it makes that. A ring has two.
  constexpr size_t kPerRadius = 28;
  constexpr size_t kSmall = 1024;  // a line of the screen, and what else there is
  // An area can have less than no size.
  const auto round = [](int32_t radius, const lv_area_t &a) {
    const int32_t half = LV_MIN(lv_area_get_width(&a), lv_area_get_height(&a)) / 2;
    return kSmall + LV_MAX(0, LV_MIN(radius, half)) * kPerRadius;
  };
  if (const lv_draw_fill_dsc_t *fill = lv_draw_task_get_fill_dsc(t)) return round(fill->radius, t->area);
  if (const lv_draw_border_dsc_t *border = lv_draw_task_get_border_dsc(t)) return round(border->radius, t->area);
  if (const lv_draw_mask_rect_dsc_t *mask = lv_draw_task_get_mask_rect_dsc(t)) return round(mask->radius, mask->area);
  if (const lv_draw_arc_dsc_t *arc = lv_draw_task_get_arc_dsc(t)) {
    return round(arc->radius, t->area) + (arc->rounded ? arc->width * arc->width : 0);
  }
  if (const lv_draw_box_shadow_dsc_t *shadow = lv_draw_task_get_box_shadow_dsc(t)) {
    const size_t corner = LV_MAX(0, shadow_corner(t, shadow));
    return kSmall + corner * corner * 2 + corner * kPerRadius;
  }
  if (const lv_draw_label_dsc_t *label = lv_draw_task_get_label_dsc(t)) {
    // One buffer for all its letters, at a byte a pixel and as high as a multiple of 32. No
    // letter of LVGL's fonts is more than twice as wide as a line is high.
    const int32_t line = lv_font_get_line_height(label->font);
    return kSmall + 2 * line * LV_ROUND_UP(line, 32);
  }
  return 0;
}

static bool lvgl_has(size_t bytes) {
  void *block = lv_malloc(bytes);
  if (block) lv_free(block);
  return block;
}

// For a layer that there is no memory for, LVGL tries again for ever, and for anything else
// it goes on without the memory. Layers inside one another are all there at the same time,
// so no limit on one of them would do. This is asked each time before a task is drawn, and
// one that cannot be is ticked off instead. What is in a layer that was never made is not
// drawn, and LVGL takes that for an empty one.
static int32_t (*g_sw_dispatch)(lv_draw_unit_t *, lv_layer_t *) = nullptr;

static int32_t sw_dispatch_cb(lv_draw_unit_t *unit, lv_layer_t *layer) {
  constexpr uint8_t kSwUnit = 1;      // DRAW_UNIT_ID_SW in lv_draw_sw.c
  constexpr size_t kInLayer = 10240;  // for what is drawn in it
  lv_draw_task_t *t = lv_draw_get_available_task(layer, nullptr, kSwUnit);
  if (t) jsvm_feed_watchdog();  // a frame can take long, and each of its tasks is drawn once
  size_t bytes = t ? bytes_to_draw(t) : 0;
  const bool needs_layer = t && layer->parent && !layer->draw_buf;
  if (needs_layer) {
    const int32_t w = lv_area_get_width(&layer->buf_area), h = lv_area_get_height(&layer->buf_area);
    bytes = h * lv_draw_buf_width_to_stride(w, layer->color_format) + LV_MAX(bytes, kInLayer);
  }
  if (!bytes || lvgl_has(bytes)) return g_sw_dispatch(unit, layer);
  say_left_out(needs_layer ? kLeftOutLayer : kLeftOutShape, needs_layer ? layer->buf_area : t->area);
  t->state = LV_DRAW_TASK_STATE_FINISHED;
  lv_draw_dispatch_request();
  return 1;
}

// A size in percent and a parent as large as its content each wait for the other. LVGL lets
// such a child add nothing to its parent, and then gives it its part of what the others came
// to, but not in a flex layout: there the parent grows by what the child has just grown by,
// for as many passes as there are numbers, inside one call. So for a flex layout with such
// a child in it the size is worked out here by the same rule, from nothing that depends on
// the size itself. Every way to make or change a layout ends in LVGL asking for that size.
static lv_layout_get_min_size_cb_t g_flex_min_size = nullptr;

static int32_t style_size(lv_obj_t *obj, bool wide) {
  return wide ? lv_obj_get_style_width(obj, LV_PART_MAIN) : lv_obj_get_style_height(obj, LV_PART_MAIN);
}

static int32_t size_of(lv_obj_t *obj, bool wide) {
  return wide ? lv_obj_get_width(obj) : lv_obj_get_height(obj);
}

static bool flex_min_size_cb(lv_obj_t *parent, int32_t *size, bool wide, void *user_data) {
  const lv_flex_flow_t flow = lv_obj_get_style_flex_flow(parent, LV_PART_MAIN);
  const bool row = !(flow & LV_FLEX_COLUMN), along = row == wide;
  const auto laid_out = [](lv_obj_t *child) {
    return !lv_obj_has_flag_any(child, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_FLOATING));
  };
  const auto grows = [](lv_obj_t *child) { return lv_obj_get_style_flex_grow(child, LV_PART_MAIN) > 0; };
  const auto is_share = [&](lv_obj_t *child) { return LV_COORD_IS_PCT(style_size(child, wide)); };

  const uint32_t count = lv_obj_get_child_count(parent);
  bool shares = false;
  for (uint32_t i = 0; i < count && !shares; i++) {
    lv_obj_t *child = lv_obj_get_child(parent, static_cast<int32_t>(i));
    shares = laid_out(child) && is_share(child);
  }
  if (!shares) return g_flex_min_size(parent, size, wide, user_data);

  const int32_t gap_x = lv_obj_get_style_pad_column(parent, LV_PART_MAIN), gap_y = lv_obj_get_style_pad_row(parent, LV_PART_MAIN);
  int64_t total = 0;
  if (along) {
    int32_t gap = 0;  // none before the first
    for (uint32_t i = 0; i < count; i++) {
      lv_obj_t *child = lv_obj_get_child(parent, static_cast<int32_t>(i));
      if (!laid_out(child)) continue;
      total += gap;
      gap = row ? gap_x : gap_y;
      if (!is_share(child) && !grows(child)) total += size_of(child, wide);
    }
  } else {
    // How many lines there are is up to the others as well: a label that is given less room
    // is higher, which can take another line, and with that comes more room.
    // In one as long as its content nothing needs to wrap, whatever its length is right now.
    const bool wraps = (flow & LV_FLEX_WRAP) && style_size(parent, !wide) != LV_SIZE_CONTENT;
    const int64_t room = !wraps ? INT64_MAX
                         : row  ? lv_obj_get_content_width(parent)
                                : lv_obj_get_content_height(parent);
    int64_t filled = 0;
    int32_t thickest = 0;
    bool first = true;
    for (uint32_t i = 0; i < count; i++) {
      lv_obj_t *child = lv_obj_get_child(parent, static_cast<int32_t>(i));
      if (!laid_out(child) || is_share(child)) continue;
      const int32_t needs = (first ? 0 : row ? gap_x : gap_y) + (grows(child) ? 0 : size_of(child, !wide));
      if (!first && filled + needs > room) {
        total += thickest + (row ? gap_y : gap_x);
        thickest = 0;
        filled = grows(child) ? 0 : size_of(child, !wide);
      } else {
        filled += needs;
      }
      first = false;
      thickest = LV_MAX(thickest, size_of(child, wide));
    }
    total += thickest;
  }
  total += wide ? lv_obj_get_style_space_left(parent, LV_PART_MAIN) + lv_obj_get_style_space_right(parent, LV_PART_MAIN)
                : lv_obj_get_style_space_top(parent, LV_PART_MAIN) + lv_obj_get_style_space_bottom(parent, LV_PART_MAIN);
  *size = static_cast<int32_t>(LV_CLAMP(LV_COORD_MIN, total, LV_COORD_MAX));
  return true;
}

// In every other layout LVGL leaves out a child whose size is in percent, but not one that
// comes to exactly its least size, because it takes it to have that size and no share. That
// is 0, so in a parent with nothing else in it the child is 0 wide, which counts its `x`,
// which makes it wider, which leaves it out again, without end. A least size of 0% is the
// same size, and in percent. It is there before any other prop is set, because LVGL lays out
// a textarea from inside a setter, and gone with the percentage, since a size of 0 pixels
// would be left out as well.
static void set_size(lv_obj_t *obj, bool wide, int32_t size) {
  const lv_style_prop_t least = wide ? LV_STYLE_MIN_WIDTH : LV_STYLE_MIN_HEIGHT;
  const bool share = LV_COORD_IS_PCT(size);
  lv_style_value_t v = {};
  if (share && lv_obj_get_local_style_prop(obj, least, &v, LV_PART_MAIN) != LV_STYLE_RES_FOUND) {
    v.num = LV_PCT(0);
    lv_obj_set_local_style_prop(obj, least, v, LV_PART_MAIN);
  }
  if (size != style_size(obj, wide)) {
    if (wide) lv_obj_set_width(obj, size);
    else lv_obj_set_height(obj, size);
  }
  if (!share) lv_obj_remove_local_style_prop(obj, least, LV_PART_MAIN);
}

// Puts the two above in LVGL's way, once for each lv_init().
static void guard_lvgl() {
  bool held = false;
  for (lv_draw_unit_t *unit = LV_GLOBAL_DEFAULT()->draw_info.unit_head; unit; unit = unit->next) {
    // "SW", or "SW_ARM2D" for the same renderer with some of its copying done by Arm-2D.
    if (!unit->name || strncmp(unit->name, "SW", 2) != 0) continue;
    held = true;
    if (unit->evaluate_cb == sw_evaluate_cb) continue;
    g_sw_evaluate = unit->evaluate_cb;
    unit->evaluate_cb = sw_evaluate_cb;
    g_sw_dispatch = unit->dispatch_cb;
    unit->dispatch_cb = sw_dispatch_cb;
    g_sw_event = unit->event_cb;
    unit->event_cb = sw_event_cb;
  }
  static bool said = false;
  if (!held && !said) {
    said = true;
    Serial.printf("[js] LVGL has no draw unit called SW, so nothing holds round corners to a radius of %d\n", (int)kMaxMaskRadius);
  }
  lv_layout_callbacks_t &flex = LV_GLOBAL_DEFAULT()->layout_list[LV_LAYOUT_FLEX].callbacks;
  if (flex.get_min_size_cb == flex_min_size_cb) return;
  g_flex_min_size = flex.get_min_size_cb;
  flex.get_min_size_cb = flex_min_size_cb;
}

// ---------------------------------------------------------------- a dropdown's list

// LVGL picks the row nearest to where the finger lifts, and takes one above the list for the
// last. Either way a finger that slides off the list, back onto the dropdown for one, would
// pick something. So it picks nothing there, and the list stays open, as after a scroll.
static void list_released_cb(lv_event_t *e) {
  lv_obj_t *list = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
  lv_point_t p;
  lv_indev_get_point(lv_indev_active(), &p);
  if (p.y >= list->coords.y1 && p.y <= list->coords.y2) return;
  // What LVGL does on any release, and what it forgets when a scroll begins.
  lv_obj_remove_state(list, LV_STATE_PRESSED);
  lv_obj_t *dropdown = reinterpret_cast<lv_dropdown_list_t *>(list)->dropdown;
  reinterpret_cast<lv_dropdown_t *>(dropdown)->pr_opt_id = 0xFFFF;  // LV_DROPDOWN_PR_NONE, which is LVGL's own
  lv_obj_invalidate(list);
  lv_event_stop_processing(e);
}

// A list that has just been opened starts at the left edge of its dropdown, and can go off
// the right of the screen, or off the bottom by the one pixel that LVGL is out. A drag on it
// would then scroll the screen, app and all. It is no wider than the screen (see
// postpone_event_cb()), so moving it is enough.
static void list_hold_on_screen(lv_obj_t *dropdown) {
  lv_obj_t *list = lv_dropdown_get_list(dropdown), *screen = lv_obj_get_screen(dropdown);
  const int32_t right = list->coords.x2 - (screen->coords.x2 - lv_obj_get_style_space_right(screen, LV_PART_MAIN));
  const int32_t below = list->coords.y2 - screen->coords.y2;
  // One that is as wide as its content loses width while a finger scrolls that.
  lv_obj_set_width(list, lv_obj_get_width(list));
  if (right > 0) lv_obj_set_x(list, lv_obj_get_style_x(list, LV_PART_MAIN) - right);
  if (below > 0) lv_obj_set_y(list, lv_obj_get_style_y(list, LV_PART_MAIN) - below);
}

// LVGL goes on using a dropdown after raising its "ready" and "cancel", and a slider
// after the "change" of a release, without asking whether a handler has deleted it.
// So those are taken off LVGL here and raised again from the event that LVGL was
// handling at the time. A widget's callbacks run after LVGL's own handler for it, so
// by then LVGL is done. For a row that is picked it is the "change" that follows the
// "cancel", which LVGL does check. The one that waits is kept in user_data.
//
// LVGL closes a dropdown's list whenever the dropdown loses the focus, and raises "cancel"
// then even if the list is closed. So only the "cancel" of g_open is a script's to hear.
static lv_obj_t *g_open = nullptr;  // the dropdown whose list is open, whoever opened it
static lv_point_t g_open_scroll;    // how far the screen was scrolled then

static void dropdown_close(lv_obj_t *obj);

static void postpone_event_cb(lv_event_t *e) {
  static char again;  // its address marks an event as raised here
  if (lv_event_get_param(e) == &again) return;

  lv_obj_t *obj = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
  const lv_event_code_t code = lv_event_get_code(e);
  const bool too_early = lv_obj_check_type(obj, &lv_dropdown_class)
                             ? code == LV_EVENT_READY || code == LV_EVENT_CANCEL
                             : code == LV_EVENT_VALUE_CHANGED;
  const uintptr_t waiting = reinterpret_cast<uintptr_t>(lv_obj_get_user_data(obj));
  if (code == LV_EVENT_DELETE && obj == g_open) g_open = nullptr;
  if (too_early) {
    lv_event_stop_processing(e);
    const bool muted = obj == g_muted, was_open = obj == g_open;
    if (code == LV_EVENT_READY) {  // LVGL is about to size the list, less what it is scrolled past
      // Another can be open still, if a script opened it while the finger was on its way here.
      if (g_open && !was_open) dropdown_close(g_open);
      g_open = obj;
      // New options open a list again that is open, and the screen can have been scrolled since.
      if (!was_open) g_open_scroll = {lv_obj_get_scroll_x(lv_obj_get_screen(obj)), lv_obj_get_scroll_y(lv_obj_get_screen(obj))};
      lv_obj_t *list = lv_dropdown_get_list(obj);
      lv_obj_scroll_to_x(list, 0, LV_ANIM_OFF);
      lv_obj_set_style_max_width(list, LV_PCT(100), LV_PART_MAIN);
    }
    // The list has just been hidden. One that reached into the padding of the screen let a
    // finger scroll that by as much.
    if (code == LV_EVENT_CANCEL && was_open) {
      g_open = nullptr;
      lv_obj_readjust_scroll(lv_obj_get_screen(obj), LV_ANIM_OFF);
    }
    if (muted || (code == LV_EVENT_CANCEL && !was_open)) return;
    lv_obj_set_user_data(obj, reinterpret_cast<void *>(static_cast<uintptr_t>(code)));
    return;
  }

  switch (code) {
    case LV_EVENT_PRESSING:
    case LV_EVENT_PRESS_LOST:
    case LV_EVENT_RELEASED:
    case LV_EVENT_FOCUSED:
    case LV_EVENT_DEFOCUSED:
    case LV_EVENT_LEAVE:
    case LV_EVENT_KEY:
    case LV_EVENT_ROTARY:
    case LV_EVENT_VALUE_CHANGED:
      break;
    default:  // LVGL may still be in the middle: it raises others while it opens a list
      return;
  }
  if (!waiting) return;
  lv_obj_set_user_data(obj, nullptr);
  if (waiting == LV_EVENT_READY) list_hold_on_screen(obj);
  lv_obj_send_event(obj, static_cast<lv_event_code_t>(waiting), &again);  // may delete obj
}

// The one setter that LVGL raises "change" from, and once more for every character when
// there is a maxLength. No handler of any widget runs while it is muted: nothing else a
// script can listen for is raised by setting text, or by the layout pass that starts.
//
// LVGL holds the text to maxLength, and drops a line break where there is one line, only
// in the label. A password it keeps beside that, and keeps whole. So the field is not one
// while it is given its text.
static void textarea_set_text(lv_obj_t *obj, const char *text) {
  const bool password = lv_textarea_get_password_mode(obj);
  g_muted = obj;
  lv_textarea_set_password_mode(obj, false);
  lv_textarea_set_text(obj, text);
  lv_textarea_set_password_mode(obj, password);
  g_muted = nullptr;
}

// Cuts a text that a lower maxLength leaves too long, which LVGL does not. The cursor
// stays where it is if that is still in the text.
static void textarea_cut(lv_obj_t *obj) {
  const char *text = lv_textarea_get_text(obj);
  const uint32_t max = lv_textarea_get_max_length(obj), cursor = lv_textarea_get_cursor_pos(obj);
  if (!max || lv_text_get_encoded_length(text) <= max) return;
  char *copy = strdup(text);  // LVGL frees its own before it reads the new one
  if (!copy) return;
  textarea_set_text(obj, copy);
  free(copy);
  lv_textarea_set_cursor_pos(obj, static_cast<int32_t>(LV_MIN(cursor, max)));
}

// LVGL has one number for an LED, how brightly to draw it, and holds that to no less
// than LV_LED_BRIGHT_MIN. A script has two: whether the lamp is lit, and how bright it
// is while it is. Both are kept in user_data, and LVGL is given what they come to.
#if LV_LED_BRIGHT_MIN != 0
#error "lv_conf.h has to define LV_LED_BRIGHT_MIN as 0, or an LED that is off is still lit"
#endif
static constexpr uintptr_t kLedOn = 0x100;  // above the brightness, which is 0 to 255

static uintptr_t led_state(lv_obj_t *led) { return reinterpret_cast<uintptr_t>(lv_obj_get_user_data(led)); }
static bool led_is_on(lv_obj_t *led) { return led_state(led) & kLedOn; }
bool jsvm_led_is_on(lv_obj_t *led) { return led_is_on(led); }
static uint8_t led_brightness(lv_obj_t *led) { return static_cast<uint8_t>(led_state(led)); }

static void led_set(lv_obj_t *led, bool on, uint8_t brightness) {
  lv_obj_set_user_data(led, reinterpret_cast<void *>(brightness | (on ? kLedOn : 0)));
  lv_led_set_brightness(led, on ? brightness : 0);
}

// Sets one style of a part of a widget over the theme's, or takes that off again.
static void part_set_style(lv_obj_t *obj, lv_style_selector_t part, lv_style_prop_t prop, bool theme, lv_style_value_t v) {
  if (theme && lv_obj_get_local_style_prop(obj, prop, &v, part) != LV_STYLE_RES_FOUND) return;
  // Also for a style that goes: setting one ends a transition to it, which removing it does
  // not, and a switch that has just changed would go on to the color it no longer has.
  lv_obj_set_local_style_prop(obj, prop, v, part);
  if (theme) lv_obj_remove_local_style_prop(obj, prop, part);
}

static void part_set_color(lv_obj_t *obj, lv_style_selector_t part, lv_style_prop_t prop, const Themed<lv_color_t> &color) {
  lv_style_value_t v = {};
  v.color = color.v;
  part_set_style(obj, part, prop, color.theme, v);
}

// "none" is nothing but the opacity. The color is the theme's again, so that no other one is
// there for a background that shows.
static void set_background(lv_obj_t *obj, const Themed<Fill> &bg) {
  lv_style_value_t v = {};
  v.num = bg.v.none ? LV_OPA_TRANSP : LV_OPA_COVER;
  part_set_style(obj, LV_PART_MAIN, LV_STYLE_BG_OPA, bg.theme, v);
  part_set_color(obj, LV_PART_MAIN, LV_STYLE_BG_COLOR, {bg.theme || bg.v.none, bg.v.color});
}

// More than a panel is wide, and far from where the sum over many children would not fit in
// LVGL's coordinates.
static constexpr int32_t kMaxGap = 1000;

// The same for what goes round a widget. LVGL adds both sides of it to sizes and places, and
// draws a border on round corners line by line, those off the screen included, in a call that
// no limit on scripts can end.
static constexpr int32_t kMaxEdge = 1000;

// Between the children of a flex layout, and between its lines if it wraps.
static void set_gap(lv_obj_t *obj, const Themed<int32_t> &gap) {
  lv_style_value_t v = {};
  v.num = LV_CLAMP(0, gap.v, kMaxGap);
  part_set_style(obj, LV_PART_MAIN, LV_STYLE_PAD_ROW, gap.theme, v);
  part_set_style(obj, LV_PART_MAIN, LV_STYLE_PAD_COLUMN, gap.theme, v);
}

// This is the opacity that LVGL multiplies into every color it draws the widget and what is
// in it with. The other one, LV_STYLE_OPA_LAYERED, draws them to a layer in its heap first.
static void set_opacity(lv_obj_t *obj, const Themed<lv_opa_t> &opacity) {
  lv_style_value_t v = {};
  v.num = opacity.v;
  part_set_style(obj, LV_PART_MAIN, LV_STYLE_OPA, opacity.theme, v);
}

static void set_text_align(lv_obj_t *obj, const Themed<lv_text_align_t> &align) {
  lv_style_value_t v = {};
  v.num = align.v;
  part_set_style(obj, LV_PART_MAIN, LV_STYLE_TEXT_ALIGN, align.theme, v);
}

// The font that a widget has over what the theme and the widget it is in give it, or null.
static const lv_font_t *local_font(lv_obj_t *obj) {
  lv_style_value_t v = {};
  if (lv_obj_get_local_style_prop(obj, LV_STYLE_TEXT_FONT, &v, LV_PART_MAIN) != LV_STYLE_RES_FOUND) return nullptr;
  return static_cast<const lv_font_t *>(v.ptr);
}

static void borrow_font(lv_obj_t *obj) {
  lv_obj_remove_local_style_prop(obj, LV_STYLE_TEXT_FONT, LV_PART_MAIN);
  lv_obj_set_style_text_font(obj, with_fixed_digits(lv_obj_get_style_text_font(obj, LV_PART_MAIN), true), 0);
}

// Either may be left out: `font` is null then. Without a font of its own a widget goes on
// with the one it takes on, and what is in it with this one's, so whatever has borrowed one
// in there borrows again.
static void set_font(lv_obj_t *obj, const lv_font_t *font, const Prop<bool> &fixed_digits) {
  const lv_font_t *had = local_font(obj);
  const FixedFont *fixed = had ? fixed_font(had) : nullptr;
  if (!font) font = !fixed ? had : fixed->borrowed ? nullptr : fixed->plain;
  const bool fix = fixed_digits.given ? fixed_digits.v : fixed != nullptr;
  if (font) lv_obj_set_style_text_font(obj, fix ? with_fixed_digits(font, false) : font, 0);
  else if (fix) borrow_font(obj);
  else if (had) lv_obj_remove_local_style_prop(obj, LV_STYLE_TEXT_FONT, LV_PART_MAIN);

  lv_obj_tree_walk(obj, [](lv_obj_t *in, void *top) {
    const lv_font_t *own = in == top ? nullptr : local_font(in);
    if (own && fixed_font(own) && fixed_font(own)->borrowed) borrow_font(in);
    return LV_OBJ_TREE_WALK_NEXT;
  }, obj);
}

// The filled part. A switch has one only while it is on, and the theme colors it for that
// state, which goes before a style for any state.
static void indicator_set_color(lv_obj_t *obj, const Themed<lv_color_t> &color) {
  if (lv_obj_check_type(obj, &lv_arc_class) || lv_obj_check_type(obj, &lv_spinner_class))
    part_set_color(obj, LV_PART_INDICATOR, LV_STYLE_ARC_COLOR, color);
  else if (lv_obj_check_type(obj, &lv_switch_class))
    part_set_color(obj, static_cast<lv_style_selector_t>(LV_PART_INDICATOR) | static_cast<lv_style_selector_t>(LV_STATE_CHECKED),
                   LV_STYLE_BG_COLOR, color);
  else
    part_set_color(obj, LV_PART_INDICATOR, LV_STYLE_BG_COLOR, color);
}

// LVGL draws the round ends of an arc from a square of memory as wide as its line, or as
// half the arc if that is less, and restarts the board when there is none. This is 10 KB,
// of what jsvm_lvgl_room() always leaves, and wider than half of the panel's shorter side.
static constexpr int32_t kMaxArcWidth = 100;

// The ring and its filled part are one line. LVGL makes the knob as large as the latter is
// wide, with its padding around that.
static void arc_set_width(lv_obj_t *arc, const Themed<int32_t> &width) {
  lv_style_value_t v = {};
  v.num = LV_CLAMP(0, width.v, kMaxArcWidth);
  for (const lv_style_selector_t part : {LV_PART_MAIN, LV_PART_INDICATOR})
    part_set_style(arc, part, LV_STYLE_ARC_WIDTH, width.theme, v);
}

// What an arc without a knob wears on that part, over the theme's style and whatever
// else is there, so that taking this one off again brings all of it back. The padding
// is what the knob's size and the area LVGL redraws around the arc are worked out from.
static const lv_style_const_prop_t kNoKnobProps[] = {
    LV_STYLE_CONST_OPA(LV_OPA_TRANSP),
    LV_STYLE_CONST_PAD_TOP(0),
    LV_STYLE_CONST_PAD_BOTTOM(0),
    LV_STYLE_CONST_PAD_LEFT(0),
    LV_STYLE_CONST_PAD_RIGHT(0),
    LV_STYLE_CONST_PROPS_END,
};
static LV_STYLE_CONST_INIT(kNoKnob, kNoKnobProps);

// An arc can be touched when it has a knob and `clickable` is not false. LVGL has one
// flag for that, so which of the two a script has turned off is kept in user_data.
static constexpr uintptr_t kArcKnobOff = 1, kArcClickableOff = 2;

static void arc_set_touch(lv_obj_t *arc, const Prop<bool> &knob, const Prop<bool> &clickable) {
  uintptr_t off = reinterpret_cast<uintptr_t>(lv_obj_get_user_data(arc));
  if (knob.given) {
    off = knob.v ? off & ~kArcKnobOff : off | kArcKnobOff;
    if (knob.v) lv_obj_remove_style(arc, &kNoKnob, LV_PART_KNOB);
    else lv_obj_add_style(arc, &kNoKnob, LV_PART_KNOB);  // LVGL adds it once at most
  }
  if (clickable.given) off = clickable.v ? off & ~kArcClickableOff : off | kArcClickableOff;
  lv_obj_set_user_data(arc, reinterpret_cast<void *>(off));
  lv_obj_set_flag(arc, LV_OBJ_FLAG_CLICKABLE, !off);
}

// What the theme draws a disabled button in, half of this gray over every color. It has that
// for a few kinds only, so the layer gives it to all of them. LVGL passes it on to the parts
// of a widget and to what is inside it.
static const lv_style_const_prop_t kDisabledProps[] = {
    LV_STYLE_CONST_RECOLOR(LV_COLOR_MAKE(0x61, 0x61, 0x61)),
    LV_STYLE_CONST_RECOLOR_OPA(LV_OPA_50),
    LV_STYLE_CONST_PROPS_END,
};
static LV_STYLE_CONST_INIT(kDisabled, kDisabledProps);

// LVGL sends a widget in this state nothing that a finger does, and scrolls it all the same.
// So it is left no direction to scroll in, which the layer uses for nothing else: the flag is
// the script's own `scroll`, and holds again once the widget is enabled. The list of a
// dropdown is a widget of its own, which would still take a finger, so it closes. No "cancel"
// comes of that: it is a script that closed it.
static void set_disabled(lv_obj_t *obj, bool disabled) {
  // LVGL takes memory for the widget before it looks whether the direction is another.
  const lv_dir_t ways = disabled ? LV_DIR_NONE : LV_DIR_ALL;
  if (lv_obj_get_scroll_dir(obj) != ways) lv_obj_set_scroll_dir(obj, ways);
  if (!disabled) {
    lv_obj_remove_state(obj, LV_STATE_DISABLED);
    return;
  }
  lv_obj_add_style(obj, &kDisabled, static_cast<lv_style_selector_t>(LV_PART_MAIN) | static_cast<lv_style_selector_t>(LV_STATE_DISABLED));
  lv_obj_add_state(obj, LV_STATE_DISABLED);
  if (obj == g_open) dropdown_close(obj);
}

// A one-line textarea is as tall as its line. LVGL does that by writing over the height,
// and then forgets it when `oneLine` is turned off. So the last `h` a script gave is kept
// in user_data, for the field to have when it is not one line, whichever was set first.
static void textarea_set_height(lv_obj_t *ta, const Prop<int32_t> &h, const Prop<bool> &one_line) {
  if (h.given)  // the low bit tells an `h` of 0 from none
    lv_obj_set_user_data(ta, reinterpret_cast<void *>(static_cast<uintptr_t>(static_cast<uint32_t>(h.v) << 1 | 1)));
  if (one_line.given) lv_textarea_set_one_line(ta, one_line.v);
  const uint32_t kept = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(ta)));
  if (lv_textarea_get_one_line(ta)) set_size(ta, false, LV_SIZE_CONTENT);
  else if (kept) set_size(ta, false, static_cast<int32_t>(kept) >> 1);
}

// LVGL takes an index past the end of an infinite roller's options for a row further
// round it, so it is held to the last option here, which is what LVGL does with one
// for a dropdown or any other roller.
static void roller_select(lv_obj_t *obj, int32_t row) {
  const int32_t last = static_cast<int32_t>(lv_roller_get_option_count(obj)) - 1;
  lv_roller_set_selected(obj, row < 0 ? 0 : static_cast<uint32_t>(row > last ? last : row), LV_ANIM_OFF);
}

static void dropdown_select(lv_obj_t *obj, int32_t row) {
  lv_dropdown_set_selected(obj, row < 0 ? 0 : static_cast<uint32_t>(row));
}

// ---------------------------------------------------------------- a press in progress

// The flags a script can take a widget's touch away with only decide what a new touch
// lands on. LVGL goes on sending the widget under a finger what that finger does, and
// scrolling what it scrolls. So the layer ends such a press itself: the widgets are left
// as the finger last put them, and it is ignored by everything until it is lifted.

// The widget a script holds that obj is a part of, or obj. These are the parts that a
// finger can be on: a dropdown's list, and a tabview's content, bar and tab buttons.
static lv_obj_t *whole_of(lv_obj_t *obj) {
  if (lv_obj_check_type(obj, &lv_dropdownlist_class)) return reinterpret_cast<lv_dropdown_list_t *>(obj)->dropdown;
  lv_obj_t *parent = lv_obj_get_parent(obj);
  if (!parent) return obj;
  if (lv_obj_check_type(parent, &lv_tabview_class)) return parent;
  lv_obj_t *over = lv_obj_get_parent(parent);
  const bool in_bar = over && lv_obj_check_type(over, &lv_tabview_class) && lv_tabview_get_tab_bar(over) == parent;
  return in_bar ? over : obj;
}

static bool is_in(lv_obj_t *obj, const lv_obj_t *ancestor) {
  while (obj && obj != ancestor) obj = lv_obj_get_parent(obj);
  return obj != nullptr;
}

// Where along one axis to scroll to, from how far the content goes past the two edges,
// so that it does not stop short of either.
static int32_t scroll_within(int32_t before, int32_t after) {
  return LV_MAX(0, after < 0 ? before + after : before);
}

// This is what LVGL does to a finger whose widget is deleted. lv_indev_wait_release()
// is not enough alone: the press lasts until the finger lifts, and then a slider and a
// roller take losing it for a release, and move.
static void end_press(lv_indev_t *in) {
  lv_obj_t *obj = in->pointer.act_obj, *scrolled = in->pointer.scroll_obj, *last = in->pointer.last_pressed;

  // The kinds clean up on this event, all without raising anything but a "change".
  const bool slider = lv_obj_check_type(obj, &lv_slider_class), roller = lv_obj_check_type(obj, &lv_roller_class);
  const int32_t value = slider ? lv_slider_get_value(obj) : roller ? lv_roller_get_selected(obj) : 0;
  g_muted = obj;
  lv_obj_send_event(obj, LV_EVENT_PRESS_LOST, in);
  g_muted = nullptr;
  if (roller) roller_select(obj, value);
  if (slider) {
    lv_slider_set_value(obj, value, LV_ANIM_OFF);
    slider_chain_scroll(obj);
  }
  // Which a chart forgets only on a release, and raises "change" for a different one.
  if (lv_obj_check_type(obj, &lv_chart_class)) reinterpret_cast<lv_chart_t *>(obj)->pressed_point_id = LV_CHART_POINT_NONE;

  // Not from a handler of the release itself, where only "click" is still to come: the
  // finger is up, and it would be the next one that is ignored.
  if (in->state != LV_INDEV_STATE_RELEASED) lv_indev_wait_release(in);
  lv_indev_reset(in, obj);
  // Which would forget the widget that has the focus, and so never take it away.
  in->pointer.last_pressed = last;

  if (!scrolled) return;
  lv_obj_t *whole = whole_of(scrolled);
  if (lv_obj_check_type(whole, &lv_tabview_class)) {
    lv_tabview_set_active(whole, lv_tabview_get_tab_active(whole), LV_ANIM_OFF);
  } else {
    lv_obj_scroll_to(scrolled, scroll_within(lv_obj_get_scroll_left(scrolled), lv_obj_get_scroll_right(scrolled)),
                     scroll_within(lv_obj_get_scroll_top(scrolled), lv_obj_get_scroll_bottom(scrolled)), LV_ANIM_ON);
  }
}

void jsvm_end_press(lv_indev_t *in) {
  if (in->pointer.act_obj) end_press(in);
}

// Ends the presses that these props of obj, already applied, are to stop.
static void end_presses(lv_obj_t *obj, const Prop<bool> &hide, const Prop<bool> &clickable, const Prop<bool> &knob,
                        const Prop<bool> &scroll, const Prop<bool> &disabled) {
  const bool hidden = hide.given && hide.v, off = disabled.given && disabled.v;
  const bool untouchable = (clickable.given && !clickable.v) || (knob.given && !knob.v) || off;
  const bool held = (scroll.given && !scroll.v) || off;
  for (lv_indev_t *in = lv_indev_get_next(nullptr); in; in = lv_indev_get_next(in)) {
    lv_obj_t *on = in->pointer.act_obj, *scrolled = in->pointer.scroll_obj;
    if (!on) continue;
    // Hiding covers what is inside. The rest is about obj alone: a child that can still
    // be touched keeps its finger, though not to swipe a tabview that cannot.
    if ((hidden && is_in(whole_of(on), obj)) || (untouchable && whole_of(on) == obj) ||
        (untouchable && scrolled && scrolled != obj && whole_of(scrolled) == obj) || (held && scrolled == obj))
      end_press(in);
  }
}

// ---------------------------------------------------------------- opening and closing a list

// What the layer does to a list is no person's doing, so neither of these raises anything.

// A finger that is on the dropdown or its list would close what has just been opened, or the
// other way round, when it lifts. And a list that was thrown scrolls on, open or not.
static void dropdown_let_go(lv_obj_t *obj) {
  lv_obj_t *list = lv_dropdown_get_list(obj);
  for (lv_indev_t *in = lv_indev_get_next(nullptr); in; in = lv_indev_get_next(in)) {
    const bool down = in->state != LV_INDEV_STATE_RELEASED;
    if (down && in->pointer.act_obj && whole_of(in->pointer.act_obj) == obj) end_press(in);
    else if (!in->pointer.act_obj && in->pointer.scroll_obj == list) lv_indev_reset(in, list);
  }
}

static void dropdown_close(lv_obj_t *obj) {
  dropdown_let_go(obj);
  g_muted = obj;
  lv_dropdown_close(obj);
  g_muted = nullptr;
}

// Whether any of a dropdown is on the panel. A list moves along when the screen scrolls, as a
// person does to see more of it, so that counts for nothing while it is open.
static bool dropdown_in_sight(lv_obj_t *obj) {
  lv_obj_update_layout(obj);
  lv_obj_t *screen = lv_obj_get_screen(obj);
  lv_area_t seen = obj->coords;
  for (lv_obj_t *in = obj; in != screen; in = lv_obj_get_parent(in))
    if (lv_obj_has_flag(in, LV_OBJ_FLAG_HIDDEN) || !lv_area_intersect(&seen, &seen, &in->coords)) return false;
  if (obj == g_open) lv_area_move(&seen, lv_obj_get_scroll_x(screen) - g_open_scroll.x, lv_obj_get_scroll_y(screen) - g_open_scroll.y);
  return lv_area_intersect(&seen, &seen, &screen->coords);
}

// Not where a person could not open it either.
static void dropdown_open(lv_obj_t *obj) {
  if (obj == g_open || lv_obj_has_state(obj, LV_STATE_DISABLED) || !dropdown_in_sight(obj)) return;
  dropdown_let_go(obj);
  // After a "press" LVGL takes the focus from what that finger was on last, and a dropdown that
  // loses it closes its list. jsvm_follow_open_list() gives it to this one when the pass is over.
  for (lv_indev_t *in = lv_indev_get_next(nullptr); in; in = lv_indev_get_next(in))
    if (in->type == LV_INDEV_TYPE_POINTER && in->pointer.last_pressed == obj) in->pointer.last_pressed = nullptr;
  g_muted = obj;
  lv_dropdown_open(obj);
  g_muted = nullptr;
  list_hold_on_screen(obj);
}

// LVGL has the list on the screen, and tells it nothing of what becomes of its dropdown.
static void close_list_out_of_sight() {
  if (g_open && !dropdown_in_sight(g_open)) dropdown_close(g_open);
}

// LVGL closes a list when its dropdown loses the focus, which a finger gives to what it is
// put down on. So a dropdown that a script has opened is given it here, and not in the call
// that opens it, which can be from a handler that LVGL runs as it gives the focus away.
void jsvm_follow_open_list() {
  close_list_out_of_sight();
  for (lv_indev_t *in = lv_indev_get_next(nullptr); g_open && in; in = lv_indev_get_next(in)) {
    lv_obj_t *last = in->pointer.last_pressed;
    if (in->type != LV_INDEV_TYPE_POINTER || last == g_open) continue;
    in->pointer.last_pressed = g_open;
    if (last) lv_obj_send_event(last, LV_EVENT_DEFOCUSED, in);
  }
}

// ---------------------------------------------------------------- setting values and options

// Raises no "change": that is for what a person does.
static void widget_set_value(lv_obj_t *obj, const WidgetValue &v) {
  if (lv_obj_check_type(obj, &lv_slider_class)) {
    lv_slider_set_value(obj, v.n, LV_ANIM_OFF);
  } else if (lv_obj_check_type(obj, &lv_bar_class)) {
    // A slider is an lv_bar subclass, but lv_obj_check_type matches the exact
    // class, so this only ever sees a real bar.
    lv_bar_set_value(obj, v.n, LV_ANIM_OFF);
  } else if (lv_obj_check_type(obj, &lv_arc_class)) {
    lv_arc_set_value(obj, v.n);
    arc_place_knob(obj);
  } else if (lv_obj_check_type(obj, &lv_switch_class) ||
             lv_obj_check_type(obj, &lv_checkbox_class)) {
    // Both are on/off, and both carry it in the same state bit.
    if (v.on) lv_obj_add_state(obj, LV_STATE_CHECKED);
    else lv_obj_remove_state(obj, LV_STATE_CHECKED);
  } else if (lv_obj_check_type(obj, &lv_roller_class)) {
    // The value of a picker is which option is picked, by index.
    roller_select(obj, v.n);
  } else if (lv_obj_check_type(obj, &lv_dropdown_class)) {
    dropdown_select(obj, v.n);
  } else if (lv_obj_check_type(obj, &lv_tabview_class)) {
    tabview_select(obj, v.n);
  } else if (lv_obj_check_type(obj, &lv_led_class)) {
    led_set(obj, v.on, led_brightness(obj));
  } else if (lv_obj_check_type(obj, &lv_textarea_class)) {
    // A text field's "value" is its text, which is what a script wants back
    // from .value() after the user has typed.
    textarea_set_text(obj, v.text.c_str());
  }
}

// The start of a row of newline-separated options, or null if there are not that many.
static const char *option_row(const char *options, uint32_t row) {
  while (row--) {
    options = strchr(options, '\n');
    if (!options) return nullptr;
    options++;
  }
  return options;
}

static bool same_option(const char *a, const char *b) {
  const size_t n = strcspn(a, "\n");
  return n == strcspn(b, "\n") && memcmp(a, b, n) == 0;
}

// The row to select when `now` replaces `old` and no value came with it: the option
// that was selected, by its text, wherever it is. The same row goes first, so that
// one of several alike stays put. If it is gone the row number stays, and may be past
// the end. An empty list is one empty option to LVGL, which nobody picked.
static int32_t row_to_keep(const char *old, uint32_t selected, const char *now) {
  const int32_t row = static_cast<int32_t>(selected);
  if (!*old) return row;
  const char *picked = option_row(old, selected);
  const char *there = option_row(now, selected);
  if (there && same_option(there, picked)) return row;
  int32_t i = 0;
  for (const char *at = now; at; at = option_row(at, 1), i++)
    if (same_option(at, picked)) return i;
  return row;
}

// How long the options of a roller are in its label, where an infinite one repeats them.
static size_t roller_options_length(lv_obj_t *obj) {
  const char *own = lv_label_get_text(lv_obj_get_child(obj, 0));
  const char *repeat = option_row(own, lv_roller_get_option_count(obj));
  return repeat ? repeat - own - 1 : strlen(own);
}

static bool roller_is_infinite(lv_obj_t *obj) {
  return lv_label_get_text(lv_obj_get_child(obj, 0))[roller_options_length(obj)] != '\0';
}

// LVGL multiplies the number of rows by the height of one in 32 bits, and takes what comes out
// for a size: one in percent, or less than nothing, if there are too many. No screen shows
// more than these.
static constexpr int32_t kMaxVisibleRows = 1000;

// Replaces a roller's options, its mode or both, and then selects a row. LVGL takes
// the two together and selects the first row, so what was not given is what the roller
// has. It has both in the text of its label, where an infinite one repeats its options.
// Without a change to either, a roller under a finger or still moving is left alone.
static void roller_set_options(lv_obj_t *obj, const char *options, const Prop<bool> &infinite,
                               const Prop<WidgetValue> &value) {
  char *own = lv_label_get_text(lv_obj_get_child(obj, 0));
  const size_t length = roller_options_length(obj);
  const bool was_infinite = roller_is_infinite(obj);
  const bool now_infinite = infinite.given ? infinite.v : was_infinite;
  const bool same = !options || (strlen(options) == length && memcmp(options, own, length) == 0);
  if (same && now_infinite == was_infinite) return;

  own[length] = '\0';
  if (!options) options = own;  // LVGL allows a label to be given its own text
  const int32_t row = value.given ? value.v.n : row_to_keep(own, lv_roller_get_selected(obj), options);
  lv_roller_set_options(obj, options, now_infinite ? LV_ROLLER_MODE_INFINITE : LV_ROLLER_MODE_NORMAL);
  // Even for row 0: LVGL leaves the roller standing at the old row, or moving there,
  // when the new text is the size of the old.
  roller_select(obj, row);
}

// Replaces a dropdown's options, and then selects a row.
//
// The list is a label on the screen that LVGL points at the dropdown's own copy of
// the options when it opens, and leaves pointing there when it closes. Setting new
// ones frees that copy, so the label is made to let go of it first, open or not.
//
// An open list stays open, or one refreshed by a timer would keep snapping shut.
// lv_dropdown_open() is what gives a list its text, size and place, and it can be
// called on an open one. It scrolls to the selected row, which would take the list
// out from under a finger at every refresh, so unless a value has moved the selection
// the list goes back to where it was. It also raises "ready", which is muted because
// nothing has opened.
static void dropdown_set_options(lv_obj_t *obj, const char *options, const Prop<WidgetValue> &value) {
  const char *old = lv_dropdown_get_options(obj);
  if (strcmp(options, old) == 0) return;  // any value has been applied to these already

  lv_obj_t *list = lv_dropdown_get_list(obj);
  const int32_t scroll = lv_obj_get_scroll_y(list), across = lv_obj_get_scroll_x(list);
  const uint32_t selected = lv_dropdown_get_selected(obj);
  const int32_t row = value.given ? value.v.n : row_to_keep(old, selected, options);
  lv_label_set_text_static(lv_obj_get_child(list, 0), "");
  lv_dropdown_set_options(obj, options);
  dropdown_select(obj, row);
  if (!lv_dropdown_is_open(obj)) return;

  g_muted = obj;
  lv_dropdown_open(obj);
  g_muted = nullptr;
  list_hold_on_screen(obj);
  lv_obj_scroll_to_x(list, across, LV_ANIM_OFF);
  if (!value.given || lv_dropdown_get_selected(obj) == selected)
    lv_obj_scroll_to_y(list, scroll, LV_ANIM_OFF);
}

// ---------------------------------------------------------------- applying props

// A chart that is given more points draws what it would if it had always had them: its
// values at the right end, and the new points, empty, to the left of them. LVGL puts the
// new ones after the newest value, so the next .push() would leave a gap and take the
// oldest value off. And it empties the newest as well when its ring starts at the first
// point, which is after as many values as there are points. Of a chart that is given fewer,
// LVGL keeps the points that its ring starts with, so the ring is made to start further on.
static void chart_set_points(lv_obj_t *obj, int32_t points) {
  const uint32_t before = lv_chart_get_point_count(obj), now = static_cast<uint32_t>(LV_CLAMP(1, points, kMaxChartPoints));
  lv_chart_series_t *ser = chart_series(obj);  // none yet in the maker
  if (!ser) {
    lv_chart_set_point_count(obj, now);
    return;
  }
  const uint32_t start = lv_chart_get_x_start_point(obj, ser);
  if (now < before) lv_chart_set_x_start_point(obj, ser, (start + before - now) % before);
  const int32_t newest = lv_chart_get_series_y_array(obj, ser)[before - 1];
  lv_chart_set_point_count(obj, now);
  // With no more points than before neither changes a thing: LVGL ignores a point past the
  // last one, and the newest value of as many points is where it was.
  if (start == 0) lv_chart_set_series_value_by_id(obj, ser, before - 1, newest);
  lv_chart_set_x_start_point(obj, ser, before);
}

// LVGL works out where a slider, a bar and an arc stand by multiplying a part of the range,
// in 32 bits, by a length in pixels or by up to 360 degrees. Past those bits the knob is
// drawn somewhere else, and jumps under a finger. This span leaves room for 536 pixels.
static constexpr int32_t kMaxRangeSpan = 4000000;

// The second end is brought as near the first as it has to be.
static void set_held_range(lv_obj_t *obj, void (*set)(lv_obj_t *, int32_t, int32_t), const Pair &range) {
  const int64_t span = static_cast<int64_t>(range.b) - range.a;
  set(obj, range.a, static_cast<int32_t>(range.a + LV_CLAMP(-kMaxRangeSpan, span, kMaxRangeSpan)));
}

// LVGL holds an arc's value to a minimum that is the larger end as if it were the smaller,
// which leaves room for only one value. Its reverse mode is what a range that goes down is
// for a slider: the arc starts at the larger end, and is filled from the smaller.
static void arc_set_range(lv_obj_t *obj, int32_t from, int32_t to) {
  const lv_arc_mode_t mode = from > to ? LV_ARC_MODE_REVERSE : LV_ARC_MODE_NORMAL;
  if (mode != lv_arc_get_mode(obj)) {
    lv_arc_set_mode(obj, mode);
    lv_arc_set_bg_start_angle(obj, lv_arc_get_bg_angle_start(obj));  // which leaves a value of -1 as it was drawn
  }
  lv_arc_set_range(obj, LV_MIN(from, to), LV_MAX(from, to));
}

// LVGL takes 360 off an angle once when it is set, and as often as it goes when it draws,
// which for one near the end of 32 bits is millions of times for every frame. A rotation it
// brings into the circle one turn at a time as it is set. So one more than a turn from the
// circle is brought nearer by whole turns, and points the same way.
static int32_t within_turns(int32_t angle) {
  return angle > 720 ? angle % 360 + 360 : angle < -360 ? angle % 360 : angle;
}

// obj has to be of the class the props were read for.
static void apply_props(lv_obj_t *obj, const Props &p) {
  // Also without a `w` or an `h`: a few kinds are made with a size in percent.
  set_size(obj, true, p.w.given ? p.w.v : style_size(obj, true));
  set_size(obj, false, p.h.given ? p.h.v : style_size(obj, false));

  // Each on its own: lv_obj_align() and lv_obj_set_pos() would also write the ones that
  // were not given.
  if (p.align.v) lv_obj_set_align(obj, *p.align.v);
  if (p.x.given) lv_obj_set_x(obj, p.x.v);
  if (p.y.given) lv_obj_set_y(obj, p.y.v);

  if (p.text.given) widget_set_text(obj, p.text.v.c_str());

  if (p.bg.given) set_background(obj, p.bg.v);
  if (p.opacity.given) set_opacity(obj, p.opacity.v);

  if (p.color.given) {
    // An LED has no text, so `color` means the only colour it has. Anywhere
    // else it is the text colour, which is what every other widget wants.
    if (lv_obj_check_type(obj, &lv_led_class)) lv_led_set_color(obj, p.color.v);
    else lv_obj_set_style_text_color(obj, p.color.v, 0);
  }

  if (p.font.given || p.fixed_digits.given)
    set_font(obj, p.font.given ? font_by_size(p.font.v) : nullptr, p.fixed_digits);
  if (p.text_align.given) set_text_align(obj, p.text_align.v);

  if (p.range.given) {
    if (lv_obj_check_type(obj, &lv_slider_class)) set_held_range(obj, lv_slider_set_range, p.range.v);
    else if (lv_obj_check_type(obj, &lv_bar_class)) set_held_range(obj, lv_bar_set_range, p.range.v);
    else if (lv_obj_check_type(obj, &lv_arc_class)) set_held_range(obj, arc_set_range, p.range.v);
    else if (lv_obj_check_type(obj, &lv_chart_class))
      lv_chart_set_axis_range(obj, LV_CHART_AXIS_PRIMARY_Y, p.range.v.a, p.range.v.b);
  }

  if (p.value.given && !lv_obj_check_type(obj, &lv_textarea_class)) widget_set_value(obj, p.value.v);
  if (p.pad.given) lv_obj_set_style_pad_all(obj, LV_CLAMP(-kMaxEdge, p.pad.v, kMaxEdge), 0);
  // Below 0 LVGL draws past the widget. hold_radius() sees to the other end.
  if (p.radius.given) lv_obj_set_style_radius(obj, LV_MAX(0, p.radius.v), 0);
  if (p.scroll.given) lv_obj_set_flag(obj, LV_OBJ_FLAG_SCROLLABLE, p.scroll.v);
  if (p.hidden.given) lv_obj_set_flag(obj, LV_OBJ_FLAG_HIDDEN, p.hidden.v);

  // flex: children lay themselves out, so the parent adapts to any resolution
  // instead of the script hardcoding each child's position.
  if (p.flex_align.given) {
    // This turns flex on, which is not for a widget that was told `flex: "none"`.
    lv_style_value_t layout;
    const bool none = lv_obj_get_local_style_prop(obj, LV_STYLE_LAYOUT, &layout, 0) == LV_STYLE_RES_FOUND &&
                      layout.num == LV_LAYOUT_NONE;
    // track alignment follows cross
    lv_obj_set_flex_align(obj, p.flex_align.v.main, p.flex_align.v.cross, p.flex_align.v.cross);
    if (none) lv_obj_set_layout(obj, LV_LAYOUT_NONE);
  }
  if (p.flex.v && *p.flex.v == kNoFlex) lv_obj_set_layout(obj, LV_LAYOUT_NONE);
  else if (p.flex.v) lv_obj_set_flex_flow(obj, static_cast<lv_flex_flow_t>(*p.flex.v));

  if (p.gap.given) set_gap(obj, p.gap.v);

  if (p.border.given) lv_obj_set_style_border_width(obj, LV_CLAMP(0, p.border.v, kMaxEdge), 0);
  if (p.border_color.given) lv_obj_set_style_border_color(obj, p.border_color.v, 0);

  if (p.indicator_color.given) indicator_set_color(obj, p.indicator_color.v);
  if (p.knob_color.given) part_set_color(obj, LV_PART_KNOB, LV_STYLE_BG_COLOR, p.knob_color.v);
  if (p.track_color.given) part_set_color(obj, LV_PART_MAIN, LV_STYLE_ARC_COLOR, p.track_color.v);
  if (p.arc_width.given) arc_set_width(obj, p.arc_width.v);

  if (p.long_mode.v) lv_label_set_long_mode(obj, *p.long_mode.v);
  if (p.disabled.given) set_disabled(obj, p.disabled.v);
  if (p.clickable.given) lv_obj_set_flag(obj, LV_OBJ_FLAG_CLICKABLE, p.clickable.v);

  if (lv_obj_check_type(obj, &lv_arc_class)) {
    if (p.rotation.given) lv_arc_set_rotation(obj, within_turns(p.rotation.v));
    if (p.angles.given) lv_arc_set_bg_angles(obj, within_turns(p.angles.v.a), within_turns(p.angles.v.b));
    if (p.range.given || p.angles.given) arc_place_knob(obj);
    if (p.knob.given || p.clickable.given) arc_set_touch(obj, p.knob, p.clickable);
  }

  if (lv_obj_check_type(obj, &lv_chart_class)) {
    if (p.points.given) chart_set_points(obj, p.points.v);
    if (p.divs.given) lv_chart_set_div_line_count(obj, p.divs.v.a, p.divs.v.b);
  }

  if (lv_obj_check_type(obj, &lv_tabview_class)) {
    if (p.bar.given) lv_tabview_set_tab_bar_size(obj, p.bar.v);
  }

  // Order matters here in a way it does not for any other prop. `value` is applied
  // near the top, to the options the picker already has, and LVGL holds it to those.
  // So these two apply it a second time, once the new options exist. Otherwise
  // `{options: [...], value: 2}` in a single call could land on an earlier row.
  if (lv_obj_check_type(obj, &lv_roller_class) || lv_obj_check_type(obj, &lv_dropdown_class)) {
    const bool roller = lv_obj_check_type(obj, &lv_roller_class);
    if (roller) {
      if (p.options.given || p.infinite.given) roller_set_options(obj, p.options.v.s, p.infinite, p.value);
      if (p.visible_rows.given) lv_roller_set_visible_row_count(obj, LV_CLAMP(1, p.visible_rows.v, kMaxVisibleRows));
    } else if (p.options.given) {
      dropdown_set_options(obj, p.options.v.s, p.value);
    }
  }

  if (lv_obj_check_type(obj, &lv_led_class)) {
    if (p.brightness.given) {
      const int32_t n = p.brightness.v;
      led_set(obj, led_is_on(obj), static_cast<uint8_t>(n < 0 ? 0 : (n > 255 ? 255 : n)));
    }
  }

  if (lv_obj_check_type(obj, &lv_spinner_class)) {
    // One call sets both, so keep whatever was not given.
    if (p.duration.given || p.sweep.given) {
      const int32_t t = static_cast<int32_t>(lv_spinner_get_anim_duration(obj));
      const int32_t a = static_cast<int32_t>(lv_spinner_get_arc_sweep(obj));
      lv_spinner_set_anim_params(obj, p.duration.given ? p.duration.v : t, p.sweep.given ? p.sweep.v : a);
    }
  }

  if (lv_obj_check_type(obj, &lv_textarea_class)) {
    if (p.placeholder.given) lv_textarea_set_placeholder_text(obj, p.placeholder.v.c_str());
    // Masks typed characters — the reason a password field is not just a label.
    if (p.password.given) lv_textarea_set_password_mode(obj, p.password.v);
    if (p.h.given || p.one_line.given) textarea_set_height(obj, p.h, p.one_line);
    if (p.max_length.given) lv_textarea_set_max_length(obj, p.max_length.v);
    // The text comes last, to be held to the limit that comes with it and not to the
    // one before.
    if (p.value.given) widget_set_value(obj, p.value.v);
    else if (p.max_length.given) textarea_cut(obj);
  }

  // After every prop above that takes a widget's touch away, whichever it was.
  if (p.hidden.given || p.clickable.given || p.knob.given || p.scroll.given || p.disabled.given)
    end_presses(obj, p.hidden, p.clickable, p.knob, p.scroll, p.disabled);
  if (p.hidden.given && p.hidden.v) close_list_out_of_sight();
}

// ---------------------------------------------------------------- what the props cost

static size_t length_of(const JsvmText &text) { return text.c_str() ? strlen(text.c_str()) : 0; }

// LVGL has a password as it is, and twice as bullets of three bytes each, one of them for
// its label, with the old text and the new there at once.
static constexpr size_t kPasswordCopies = 8;
// An infinite roller has up to 15 copies of its options, put together in one piece of memory
// and then copied to its label.
static constexpr size_t kInfiniteCopies = 32;

// The most that LVGL allocates for the texts in these props, of a widget of class cls. obj is
// null while there is none. The rest of the props take a few bytes each, but for a chart's
// points, which are held to kMaxChartPoints.
static size_t bytes_for(const Props &p, const lv_obj_class_t *cls, lv_obj_t *obj) {
  size_t bytes = length_of(p.text.v) + length_of(p.placeholder.v);
  if (cls == &lv_textarea_class) {
    const bool password = p.password.given ? p.password.v : obj && lv_textarea_get_password_mode(obj);
    const size_t length = p.value.given ? length_of(p.value.v.text)
                          : p.password.given && obj ? strlen(lv_textarea_get_text(obj)) : 0;
    bytes += (password ? kPasswordCopies : 1) * length;
  }
  if (cls == &lv_dropdown_class && p.options.given) bytes += strlen(p.options.v.s);
  if (cls == &lv_roller_class && (p.options.given || p.infinite.given)) {
    const bool infinite = p.infinite.given ? p.infinite.v : obj && roller_is_infinite(obj);
    const size_t length = p.options.given ? strlen(p.options.v.s) : obj ? roller_options_length(obj) : 0;
    bytes += (infinite ? kInfiniteCopies : 1) * length;
  }
  return bytes;
}

// ---------------------------------------------------------------- widget methods

// A method that converts an argument does it before it looks the widget up, since
// the conversion can run script that deletes the widget. The two whose conversion
// depends on the kind of widget get the kind first, as a class rather than a
// widget, and jsvm_arg_widget() then checks that it is still that.

static JSValue js_widget_set(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  const lv_obj_class_t *cls = jsvm_arg_class(ctx, this_val);
  if (!cls) return JS_EXCEPTION;
  if (argc >= 1) {
    const HeldProps held(ctx);
    if (!held.get() || !read_props(ctx, argv[0], cls, held.get())) return JS_EXCEPTION;
    Props &p = *held.get();
    lv_obj_t *obj = jsvm_arg_widget(ctx, this_val, cls);
    if (!obj || !jsvm_lvgl_room(ctx, JsvmLvglUse::kChange, bytes_for(p, cls, obj))) return JS_EXCEPTION;
    // To show a widget again LVGL writes to what the widget is in, and the screen is in nothing.
    if (obj == lv_screen_active()) p.hidden.given = false;
    apply_props(obj, p);
  }
  return JS_DupValue(ctx, this_val);
}

static const struct { const char *name; lv_event_code_t code; } kEvents[] = {
    {"click", LV_EVENT_CLICKED},
    {"change", LV_EVENT_VALUE_CHANGED},
    {"pressing", LV_EVENT_PRESSING},
    {"press", LV_EVENT_PRESSED},
    // Fires while the finger is still down. LVGL sends "click" as well when it
    // lifts, so a handler that wants only the long press has to say so.
    {"longpress", LV_EVENT_LONG_PRESSED},
    // Once for each "press", however the press ends: see end_heard_press() in jsvm_core.cpp.
    {"release", LV_EVENT_RELEASED},
    // From a keyboard, for its tick key and for the one that shows a keyboard or a cross, and
    // from the textarea it types into. From a textarea with one line, "ready" for its enter
    // key. From a dropdown, when its list has opened and closed: see postpone_event_cb().
    {"ready", LV_EVENT_READY},
    {"cancel", LV_EVENT_CANCEL},
};

static JSValue js_widget_on(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  if (argc < 2 || !JS_IsFunction(ctx, argv[1]))
    return JS_ThrowTypeError(ctx, "on(event, fn) needs a function");

  JsvmText name;
  if (!name.read(ctx, argv[0])) return JS_EXCEPTION;
  lv_event_code_t code = LV_EVENT_ALL;
  for (auto &e : kEvents) {
    if (strcmp(name.c_str(), e.name) == 0) { code = e.code; break; }
  }
  if (code == LV_EVENT_ALL)
    return JS_ThrowTypeError(ctx, "unknown event (click/change/press/pressing/longpress/release/ready/cancel)");

  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val);
  if (!obj || !jsvm_lvgl_room(ctx, JsvmLvglUse::kChange)) return JS_EXCEPTION;
  // The core takes ownership of the callback from here.
  if (!jsvm_bind_event(ctx, obj, code, argv[1], this_val))
    return JS_ThrowOutOfMemory(ctx);
  return JS_DupValue(ctx, this_val);
}

static JSValue js_widget_value(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  const lv_obj_class_t *cls = jsvm_arg_class(ctx, this_val);
  if (!cls) return JS_EXCEPTION;
  WidgetValue v;
  if (argc >= 1 && !read_value(ctx, argv[0], cls, &v)) return JS_EXCEPTION;
  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val, cls);
  if (!obj) return JS_EXCEPTION;
  if (argc >= 1) {
    if (cls == &lv_textarea_class && !jsvm_lvgl_room(ctx, JsvmLvglUse::kChange, kPasswordCopies * length_of(v.text)))
      return JS_EXCEPTION;
    widget_set_value(obj, v);
    return JS_DupValue(ctx, this_val);
  }
  if (lv_obj_check_type(obj, &lv_slider_class)) return JS_NewInt32(ctx, lv_slider_get_value(obj));
  if (lv_obj_check_type(obj, &lv_bar_class)) return JS_NewInt32(ctx, lv_bar_get_value(obj));
  if (lv_obj_check_type(obj, &lv_arc_class)) return JS_NewInt32(ctx, lv_arc_get_value(obj));
  if (lv_obj_check_type(obj, &lv_switch_class) || lv_obj_check_type(obj, &lv_checkbox_class))
    return JS_NewBool(ctx, lv_obj_has_state(obj, LV_STATE_CHECKED));
  if (lv_obj_check_type(obj, &lv_led_class))
    return JS_NewBool(ctx, led_is_on(obj));
  // A picker's value is which option is picked, by index into the list the
  // script passed as `options` — so it never has to parse a string back.
  if (lv_obj_check_type(obj, &lv_roller_class))
    return JS_NewInt32(ctx, static_cast<int32_t>(lv_roller_get_selected(obj)));
  if (lv_obj_check_type(obj, &lv_dropdown_class))
    return JS_NewInt32(ctx, static_cast<int32_t>(lv_dropdown_get_selected(obj)));
  if (lv_obj_check_type(obj, &lv_tabview_class))
    return JS_NewInt32(ctx, static_cast<int32_t>(lv_tabview_get_tab_active(obj)));
  if (lv_obj_check_type(obj, &lv_textarea_class)) {
    const char *s = lv_textarea_get_text(obj);
    return JS_NewString(ctx, s ? s : "");
  }
  return JS_UNDEFINED;
}

// list.add(text) -> button wrapper (for .on("click", ...))
//
// Without a text the row has no label. An empty one would take all the room that the
// widgets a script puts in the row leave.
static JSValue js_widget_add(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  JsvmText text;
  if (argc >= 1 && !text.read(ctx, argv[0])) return JS_EXCEPTION;
  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val);
  if (!obj) return JS_EXCEPTION;
  if (!lv_obj_check_type(obj, &lv_list_class))
    return JS_ThrowTypeError(ctx, "add() only works on lv.list widgets");
  if (!jsvm_nesting_ok(ctx, obj) || !jsvm_lvgl_room(ctx, JsvmLvglUse::kMake, length_of(text))) return JS_EXCEPTION;
  lv_obj_t *btn = lv_list_add_button(obj, nullptr, argc >= 1 ? text.c_str() : nullptr);
  return jsvm_wrap_widget(ctx, btn);
}

// tabview.addTab(name) -> the tab's content container
static JSValue js_widget_add_tab(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  JsvmText name;
  if (argc >= 1 && !name.read(ctx, argv[0])) return JS_EXCEPTION;
  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val);
  if (!obj) return JS_EXCEPTION;
  if (!lv_obj_check_type(obj, &lv_tabview_class))
    return JS_ThrowTypeError(ctx, "addTab() only works on lv.tabview widgets");
  if (argc < 1) return JS_ThrowTypeError(ctx, "addTab(name) needs a name");
  if (!jsvm_nesting_ok(ctx, obj, 2) || !jsvm_lvgl_room(ctx, JsvmLvglUse::kMake, length_of(name))) return JS_EXCEPTION;
  lv_obj_t *tab = lv_tabview_add_tab(obj, name.c_str());
  if (const uintptr_t waiting = reinterpret_cast<uintptr_t>(lv_obj_get_user_data(obj)))
    tabview_select(obj, static_cast<int32_t>(waiting - 1));
  return jsvm_wrap_widget(ctx, tab);
}

// chart.push(n) — append to the single series, shifting left when full
static JSValue js_widget_push(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  double given = 0;
  if (argc >= 1 && JS_ToFloat64(ctx, &given, argv[0])) return JS_EXCEPTION;
  // The largest number in 32 bits is LVGL's mark for a point with no value, which is not
  // what one that is larger still should come to.
  const int32_t n = given > LV_CHART_POINT_NONE ? LV_CHART_POINT_NONE - 1 : nearest_int32(given);
  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val);
  if (!obj) return JS_EXCEPTION;
  if (!lv_obj_check_type(obj, &lv_chart_class))
    return JS_ThrowTypeError(ctx, "push() only works on lv.chart widgets");
  lv_chart_series_t *ser = chart_series(obj);
  if (ser) lv_chart_set_next_value(obj, ser, n);
  return JS_DupValue(ctx, this_val);
}

// The keyboard keeps a bare pointer to its textarea that LVGL never clears, and
// types through it on every key. So every textarea, when it is deleted, detaches
// the keyboards that point at it. Those are found in a list of all the keyboards
// there are, linked through their user_data, which a keyboard leaves when it goes.
static lv_obj_t *g_keyboards = nullptr;

static lv_obj_t *next_keyboard(lv_obj_t *kb) { return static_cast<lv_obj_t *>(lv_obj_get_user_data(kb)); }

// A finger is taken off the textarea here too. LVGL does that itself, but only once the
// label is gone, and a textarea whose style that changes looks for its cursor in it.
static void textarea_deleted_cb(lv_event_t *e) {
  lv_obj_t *gone = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
  for (lv_obj_t *kb = g_keyboards; kb; kb = next_keyboard(kb))
    if (lv_keyboard_get_textarea(kb) == gone) lv_keyboard_set_textarea(kb, nullptr);
  for (lv_indev_t *in = lv_indev_get_next(nullptr); in; in = lv_indev_get_next(in)) {
    if (in->pointer.act_obj != gone && in->pointer.scroll_obj != gone) continue;
    if (in->state != LV_INDEV_STATE_RELEASED) lv_indev_wait_release(in);
    lv_indev_reset(in, gone);
  }
}

static void keyboard_deleted_cb(lv_event_t *e) {
  lv_obj_t *gone = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
  if (g_keyboards == gone) {
    g_keyboards = next_keyboard(gone);
    return;
  }
  for (lv_obj_t *kb = g_keyboards; kb; kb = next_keyboard(kb))
    if (next_keyboard(kb) == gone) lv_obj_set_user_data(kb, next_keyboard(gone));
}

// Whether a key does something to the keyboard and not to its textarea: the ones that show
// other keys, and those that raise "ready" and "cancel".
static bool is_keyboards_own(const char *key) {
  for (const char *own : {"abc", "ABC", "1#", LV_SYMBOL_OK, LV_SYMBOL_CLOSE, LV_SYMBOL_KEYBOARD})
    if (strcmp(key, own) == 0) return true;
  return false;
}

// Stands in for lv_keyboard_def_event_cb on every keyboard. On the enter key that
// one types the newline and then goes back to the keyboard for its textarea, and
// typing raises "change", whose handler may have deleted either or detached them.
// So the newline is typed here, as the last thing done. In a one-line field enter
// types nothing, and every other key ends with the event it raises or stops at
// one that deleted its target. LVGL takes a key labelled "Enter" the same way, so
// a binding that lets a script set the map has to handle that one here too.
static void keyboard_key_cb(lv_event_t *e) {
  lv_obj_t *kb = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
  lv_obj_t *ta = lv_keyboard_get_textarea(kb);
  const char *text = lv_keyboard_get_button_text(kb, lv_keyboard_get_selected_button(kb));
  if (ta && text && lv_obj_has_state(ta, LV_STATE_DISABLED) && !is_keyboards_own(text)) return;
  if (ta && text && strcmp(text, LV_SYMBOL_NEW_LINE) == 0 && !lv_textarea_get_one_line(ta))
    lv_textarea_add_char(ta, '\n');
  else
    lv_keyboard_def_event_cb(e);
}

// keyboard.target(textarea) — routes typing into that field, or nowhere for
// null. LVGL wires the key handling, so a script never sees individual
// keystrokes.
static JSValue js_widget_target(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val);
  if (!obj) return JS_EXCEPTION;
  if (!lv_obj_check_type(obj, &lv_keyboard_class))
    return JS_ThrowTypeError(ctx, "target() only works on lv.keyboard widgets");
  static const char *const kNeeds = "target() needs an lv.textarea, or null to detach";
  if (argc < 1) return JS_ThrowTypeError(ctx, "%s", kNeeds);
  lv_obj_t *ta = nullptr;
  if (!JS_IsNull(argv[0])) {
    ta = jsvm_arg_widget(ctx, argv[0]);
    if (!ta) return JS_EXCEPTION;
    if (!lv_obj_check_type(ta, &lv_textarea_class)) return JS_ThrowTypeError(ctx, "%s", kNeeds);
  }
  lv_keyboard_set_textarea(obj, ta);
  return JS_DupValue(ctx, this_val);
}

// The kinds LVGL builds out of ordinary children: a roller's and a textarea's label,
// a tabview's bar and pages. It goes back to those by their position among the
// children or by a pointer it keeps, so a script may not delete them (clean()), nor
// have widgets of its own among them (a maker), where .index() could put one in
// their place. tools/widget-methods.mjs reads this table.
static const struct { const lv_obj_class_t *cls; const char *name; } kMadeOfParts[] = {
    {&lv_roller_class, "roller"},
    {&lv_tabview_class, "tabview"},
    {&lv_textarea_class, "textarea"},
};

// The name of the kind if obj is one of those, or null.
static const char *made_of_parts(lv_obj_t *obj) {
  for (auto &k : kMadeOfParts)
    if (lv_obj_check_type(obj, k.cls)) return k.name;
  return nullptr;
}

// dropdown.open() — opens its list as a tap does, but for the events.
static JSValue js_widget_open(JSContext *ctx, JSValueConst this_val, int, JSValueConst *) {
  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val);
  if (!obj) return JS_EXCEPTION;
  if (!lv_obj_check_type(obj, &lv_dropdown_class))
    return JS_ThrowTypeError(ctx, "open() only works on lv.dropdown widgets");
  if (!jsvm_lvgl_room(ctx, JsvmLvglUse::kChange)) return JS_EXCEPTION;
  dropdown_open(obj);
  return JS_DupValue(ctx, this_val);
}

// dropdown.close() — asks for no room in LVGL's heap: what it takes of that is next to
// nothing and does not add up, and a list can be closed when there is none left too.
static JSValue js_widget_close(JSContext *ctx, JSValueConst this_val, int, JSValueConst *) {
  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val);
  if (!obj) return JS_EXCEPTION;
  if (!lv_obj_check_type(obj, &lv_dropdown_class))
    return JS_ThrowTypeError(ctx, "close() only works on lv.dropdown widgets");
  if (obj == g_open) dropdown_close(obj);
  return JS_DupValue(ctx, this_val);
}

static JSValue js_widget_is_open(JSContext *ctx, JSValueConst this_val, int, JSValueConst *) {
  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val);
  if (!obj) return JS_EXCEPTION;
  if (!lv_obj_check_type(obj, &lv_dropdown_class))
    return JS_ThrowTypeError(ctx, "isOpen() only works on lv.dropdown widgets");
  return JS_NewBool(ctx, obj == g_open);
}

// widget.clean() — delete all children (their event bindings are released by
// the LV_EVENT_DELETE hooks).
static JSValue js_widget_clean(JSContext *ctx, JSValueConst this_val, int, JSValueConst *) {
  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val);
  if (!obj) return JS_EXCEPTION;
  if (made_of_parts(obj))
    return JS_ThrowTypeError(ctx, "clean() would delete the parts this widget is made of");
  lv_obj_clean(obj);
  return JS_DupValue(ctx, this_val);
}

// The tabview that obj is a page of, or null. A page is in the tabview's content, and
// nothing else a script can hold is that far inside one.
static lv_obj_t *tabview_of_page(lv_obj_t *obj) {
  lv_obj_t *tabview = lv_obj_get_parent(lv_obj_get_parent(obj));
  return lv_obj_check_type(tabview, &lv_tabview_class) ? tabview : nullptr;
}

// LVGL has no call to remove a tab. It pairs the buttons in the bar with the pages by
// position, counts the tabs by the buttons and keeps the active one as a number, so the
// two go together and the number is set again. The page shown stays, and one that is
// deleted itself gives way to the next, or to the one before if it was the last.
//
// Going to it starts with a layout pass, because the content has lost a child. That ends
// a scroll that is still running, which tabview_scrolled_cb() keeps from picking a tab.
// A `value` that waits for its tab does not outlast this: the tabs have other numbers now.
static void tab_delete(lv_obj_t *tabview, lv_obj_t *page) {
  const uint32_t at = lv_obj_get_index(page), last = lv_tabview_get_tab_count(tabview) - 1;
  uint32_t active = lv_tabview_get_tab_active(tabview);
  if (at < active || (active == last && active > 0)) active--;
  lv_obj_delete(lv_tabview_get_tab_button(tabview, at));
  lv_obj_delete(page);
  lv_tabview_set_active(tabview, active, LV_ANIM_OFF);
  lv_obj_set_user_data(tabview, nullptr);
}

// widget.delete() — delete this one widget and its subtree, and for a tab page its
// button in the bar.
//
// `.clean()` empties a container; this removes a single child, which is what a
// diffing layer needs when one item leaves a list and its siblings stay. A
// handler may do either to its own widget or to what holds it. Where LVGL would go
// on using the widget afterwards, postpone_event_cb() and keyboard_key_cb() keep the
// event away from it until it is done.
//
// Refuses the active screen: nothing in a script owns that, and deleting it
// leaves LVGL with no screen to draw.
static JSValue js_widget_delete(JSContext *ctx, JSValueConst this_val, int, JSValueConst *) {
  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val);
  if (!obj) return JS_EXCEPTION;
  if (obj == lv_screen_active())
    return JS_ThrowTypeError(ctx, "the screen cannot be deleted (use .clean())");
  if (lv_obj_t *tabview = tabview_of_page(obj)) tab_delete(tabview, obj);
  else lv_obj_delete(obj);
  return JS_UNDEFINED;
}

// widget.index() / .index(n) — read or set this widget's position among its
// parent's children. Reordering existing widgets is how a keyed list survives a
// reshuffle without deleting and rebuilding the rows that only moved.
//
// Any position is safe. The one widget a script can hold that LVGL finds by its
// position is a tab page, and moving that only changes which tab shows it. The
// rest are kept out of such places by kMadeOfParts.
static JSValue js_widget_index(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
  int32_t n = 0;
  if (argc >= 1 && JS_ToInt32(ctx, &n, argv[0])) return JS_EXCEPTION;
  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val);
  if (!obj) return JS_EXCEPTION;
  if (argc < 1) return JS_NewInt32(ctx, static_cast<int32_t>(lv_obj_get_index(obj)));
  lv_obj_move_to_index(obj, n);
  close_list_out_of_sight();  // a tab's page that is moved leaves the tab to another
  return JS_DupValue(ctx, this_val);
}

// widget.bounds() -> {x, y, w, h} of the content area in screen coordinates —
// what you need to place children under a touch point.
static JSValue js_widget_bounds(JSContext *ctx, JSValueConst this_val, int, JSValueConst *) {
  lv_obj_t *obj = jsvm_arg_widget(ctx, this_val);
  if (!obj) return JS_EXCEPTION;
  lv_obj_update_layout(obj);
  lv_area_t a;
  lv_obj_get_content_coords(obj, &a);
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "x", JS_NewInt32(ctx, a.x1));
  JS_SetPropertyStr(ctx, o, "y", JS_NewInt32(ctx, a.y1));
  JS_SetPropertyStr(ctx, o, "w", JS_NewInt32(ctx, lv_area_get_width(&a)));
  JS_SetPropertyStr(ctx, o, "h", JS_NewInt32(ctx, lv_area_get_height(&a)));
  return jsvm_filled(ctx, o);
}

// ---------------------------------------------------------------- constructors

enum WidgetKind { W_OBJ, W_BUTTON, W_LABEL, W_SLIDER, W_SWITCH, W_ARC, W_LIST, W_CHART,
                  W_TABVIEW, W_TEXTAREA, W_KEYBOARD, W_BAR, W_CHECKBOX, W_ROLLER,
                  W_DROPDOWN, W_SPINNER, W_LED, W_BOX };

static JSValue js_lv_make(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv, int magic) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "widget(parent, props?) needs a parent");

  lv_obj_t *(*create)(lv_obj_t *) = nullptr;
  const lv_obj_class_t *cls = nullptr;
  switch (magic) {
    case W_OBJ:      create = lv_obj_create; cls = &lv_obj_class; break;
    case W_BUTTON:   create = lv_button_create; cls = &lv_button_class; break;
    case W_LABEL:    create = lv_label_create; cls = &lv_label_class; break;
    case W_SLIDER:   create = lv_slider_create; cls = &lv_slider_class; break;
    case W_SWITCH:   create = lv_switch_create; cls = &lv_switch_class; break;
    case W_ARC:      create = lv_arc_create; cls = &lv_arc_class; break;
    case W_LIST:     create = lv_list_create; cls = &lv_list_class; break;
    case W_CHART:    create = lv_chart_create; cls = &lv_chart_class; break;
    case W_TABVIEW:  create = lv_tabview_create; cls = &lv_tabview_class; break;
    case W_TEXTAREA: create = lv_textarea_create; cls = &lv_textarea_class; break;
    case W_KEYBOARD: create = lv_keyboard_create; cls = &lv_keyboard_class; break;
    case W_BAR:      create = lv_bar_create; cls = &lv_bar_class; break;
    case W_CHECKBOX: create = lv_checkbox_create; cls = &lv_checkbox_class; break;
    case W_ROLLER:   create = lv_roller_create; cls = &lv_roller_class; break;
    case W_DROPDOWN: create = lv_dropdown_create; cls = &lv_dropdown_class; break;
    case W_SPINNER:  create = lv_spinner_create; cls = &lv_spinner_class; break;
    case W_LED:      create = lv_led_create; cls = &lv_led_class; break;
    case W_BOX:      create = lv_obj_create; cls = &lv_obj_class; break;
  }

  // Read in full before the parent is looked up, as any method does. So a throw
  // from the props leaves no widget behind.
  const HeldProps held(ctx);
  if (!held.get()) return JS_EXCEPTION;
  Props &p = *held.get();
  Prop<lv_color_t> series_color;
  if (argc >= 2) {
    if (!read_props(ctx, argv[1], cls, &p)) return JS_EXCEPTION;
    if (magic == W_CHART && JS_IsObject(argv[1])) {
      PropReader in(ctx, argv[1]);
      in.color("seriesColor", &series_color);
      if (!in.ok()) return JS_EXCEPTION;
    }
  }

  lv_obj_t *parent = jsvm_arg_widget(ctx, argv[0]);
  if (!parent) return JS_EXCEPTION;
  if (const char *kind = made_of_parts(parent))
    return JS_ThrowTypeError(ctx, "an lv.%s cannot have other widgets inside it", kind);
  if (!jsvm_nesting_ok(ctx, parent) || !jsvm_lvgl_room(ctx, JsvmLvglUse::kMake, bytes_for(p, cls, nullptr)))
    return JS_EXCEPTION;
  lv_obj_t *obj = create(parent);
  if (!obj) return JS_ThrowInternalError(ctx, "widget create failed");
  if (magic == W_TEXTAREA) {
    // Ahead of any handler, since it works by stopping the event there.
    lv_obj_add_event_cb(obj, mute_event_cb, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(obj, textarea_deleted_cb, LV_EVENT_DELETE, nullptr);
  }
  if (magic == W_ROLLER) lv_obj_add_event_cb(obj, mute_event_cb, LV_EVENT_VALUE_CHANGED, nullptr);  // likewise
  if (magic == W_TABVIEW) {
    lv_obj_add_event_cb(obj, tabview_change_cb, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(lv_tabview_get_content(obj), tabview_scrolled_cb,
                        static_cast<lv_event_code_t>(LV_EVENT_SCROLL_END | LV_EVENT_PREPROCESS), nullptr);
  }
  if (magic == W_SLIDER || magic == W_ARC || magic == W_SPINNER || magic == W_CHART) {
    lv_obj_add_event_cb(obj, before_lvgl_cb, static_cast<lv_event_code_t>(LV_EVENT_ALL | LV_EVENT_PREPROCESS), nullptr);
    lv_obj_add_event_cb(obj, after_lvgl_cb, LV_EVENT_ALL, nullptr);  // the first of all that run after LVGL
  }
  if (magic == W_DROPDOWN || magic == W_SLIDER)  // ahead of any handler too, for the same reason
    lv_obj_add_event_cb(obj, postpone_event_cb, LV_EVENT_ALL, nullptr);
  if (magic == W_DROPDOWN)
    lv_obj_add_event_cb(lv_dropdown_get_list(obj), list_released_cb,
                        static_cast<lv_event_code_t>(LV_EVENT_RELEASED | LV_EVENT_PREPROCESS), nullptr);
  if (magic == W_LED) led_set(obj, true, 255);
  if (magic == W_BOX) {
    // For grouping: nothing to see, nothing for a finger, and as large as what is in it.
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_size(obj, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_add_flag(obj, kJsvmBoxFlag);
  }
  // LVGL makes an arc with no value, which reads as -32768 and is drawn as half full. This is
  // what a slider has, and a `range` holds it the same way.
  if (magic == W_ARC) lv_arc_set_value(obj, 0);
  if (magic == W_KEYBOARD) {
    lv_obj_remove_event_cb(obj, lv_keyboard_def_event_cb);
    lv_obj_add_event_cb(obj, keyboard_key_cb, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_obj_add_event_cb(obj, keyboard_deleted_cb, LV_EVENT_DELETE, nullptr);
    lv_obj_set_user_data(obj, g_keyboards);
    g_keyboards = obj;
    // A key press runs the field's handlers from inside the keyboard's own event.
    if (!jsvm_prepare_events(obj)) {
      lv_obj_delete(obj);
      return JS_ThrowOutOfMemory(ctx);
    }
  }
  // The options LVGL makes a picker with are placeholders, so there is no selection in
  // them to keep. Without a value, the first of the script's own is the one selected.
  if (p.options.given) p.value.given = true;
  apply_props(obj, p);

  if (magic == W_CHART) {
    // v1 charts are single-series line charts in shift mode with hidden point
    // dots — exactly the C demo's heap trace. The series rides in user_data so
    // .push() can find it.
    lv_chart_set_type(obj, LV_CHART_TYPE_LINE);
    lv_chart_set_update_mode(obj, LV_CHART_UPDATE_MODE_SHIFT);
    lv_obj_set_style_size(obj, 0, 0, LV_PART_INDICATOR);
    const lv_color_t sc = series_color.given ? series_color.v : lv_palette_main(LV_PALETTE_CYAN);
    lv_obj_set_user_data(obj, lv_chart_add_series(obj, sc, LV_CHART_AXIS_PRIMARY_Y));
  }
  return jsvm_wrap_widget(ctx, obj);
}

static JSValue js_lv_screen(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  return jsvm_wrap_widget(ctx, lv_screen_active());
}

// lv.size() -> {w, h} of the active display, in pixels.
//
// Percentages and flex cover most of what a layout needs, but not all of it: a
// chart's point count, how many list rows fit, whether a two-column split is
// worth making at all — those are decisions a script has to make from a number,
// and this is where it gets one. Read once at startup; a panel does not resize.
static JSValue js_lv_size(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  lv_display_t *d = lv_display_get_default();
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "w", JS_NewInt32(ctx, d ? lv_display_get_horizontal_resolution(d) : 0));
  JS_SetPropertyStr(ctx, o, "h", JS_NewInt32(ctx, d ? lv_display_get_vertical_resolution(d) : 0));
  return jsvm_filled(ctx, o);
}

// lv.textWidth(text, props?) -> how many pixels wide a label is that has this text and these
// of its props, `font` and `fixedDigits`, and no `w`. Without a `font` it is the screen's.
static JSValue js_lv_text_width(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "textWidth(text, props) needs a text");
  JsvmText text;
  if (!text.read(ctx, argv[0])) return JS_EXCEPTION;
  Prop<int32_t> size;
  Prop<bool> fixed_digits;
  if (argc > 1 && !JS_IsUndefined(argv[1])) {
    // Refused rather than ignored: lv.textWidth(text, 40) would measure in the default font.
    if (!JS_IsObject(argv[1]))
      return JS_ThrowTypeError(ctx, "textWidth(text, props) needs an object, as in { font: 28 }");
    PropReader in(ctx, argv[1]);
    in.number("font", &size);
    in.flag("fixedDigits", &fixed_digits);
    if (!in.ok()) return JS_EXCEPTION;
  }
  const lv_font_t *font = size.given ? font_by_size(size.v) : nullptr;
  if (!font) font = lv_obj_get_style_text_font(lv_screen_active(), LV_PART_MAIN);
  if (fixed_digits.v) font = with_fixed_digits(font, false);

  // The sum that LVGL makes for a line. Its own function takes a text whole, however long,
  // and one that a script can hold is seconds of work. A thousand characters are 2 ms.
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  int64_t line = 0, widest = 0;
  uint32_t at = 0, done = 0;
  uint32_t letter = lv_text_encoded_next(text.c_str(), &at);
  while (letter) {
    if (++done % 1024 == 0 && !jsvm_in_time(ctx)) return JS_EXCEPTION;
    const uint32_t next = lv_text_encoded_next(text.c_str(), &at);
    line = letter == '\n' || letter == '\r' ? 0 : line + lv_font_get_glyph_width(font, letter, next);
    widest = LV_MAX(widest, line);
    letter = next;
  }
  return JS_NewInt64(ctx, widest);
}

static JSValue js_lv_timer(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 2 || !JS_IsFunction(ctx, argv[1]))
    return JS_ThrowTypeError(ctx, "timer(ms, fn) needs a function");
  // Clamped rather than converted with JS_ToInt32(), which keeps the low 32 bits:
  // 30 days would come out negative and fire every 10 ms. NaN fails both
  // comparisons and gets the floor.
  double ms = 0;
  if (JS_ToFloat64(ctx, &ms, argv[0])) return JS_EXCEPTION;
  const int32_t period = ms >= INT32_MAX ? INT32_MAX : ms > 0 ? static_cast<int32_t>(ms) : 0;
  bool once = false;
  if (argc > 2 && !JS_IsUndefined(argv[2])) {
    // Refused rather than ignored: lv.timer(600, save, true) would go on saving.
    if (!JS_IsObject(argv[2]))
      return JS_ThrowTypeError(ctx, "timer(ms, fn, options) needs an object, as in { once: true }");
    JSValue v = JS_GetPropertyStr(ctx, argv[2], "once");
    if (JS_IsException(v)) return JS_EXCEPTION;
    once = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
  }
  return jsvm_create_timer(ctx, period, once, argv[1]);  // core owns the callback
}

// ---------------------------------------------------------------- install

void js_install_lv(JSContext *ctx) {
  guard_lvgl();
  g_said_left_out = 0;
  JSValue global = JS_GetGlobalObject(ctx);

  // Widget prototype. The class itself is core's, since core hands out and
  // validates the handles.
  JSValue wproto = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, wproto, "set", JS_NewCFunction(ctx, js_widget_set, "set", 1));
  JS_SetPropertyStr(ctx, wproto, "on", JS_NewCFunction(ctx, js_widget_on, "on", 2));
  JS_SetPropertyStr(ctx, wproto, "value", JS_NewCFunction(ctx, js_widget_value, "value", 1));
  JS_SetPropertyStr(ctx, wproto, "add", JS_NewCFunction(ctx, js_widget_add, "add", 1));
  JS_SetPropertyStr(ctx, wproto, "addTab", JS_NewCFunction(ctx, js_widget_add_tab, "addTab", 1));
  JS_SetPropertyStr(ctx, wproto, "push", JS_NewCFunction(ctx, js_widget_push, "push", 1));
  JS_SetPropertyStr(ctx, wproto, "target", JS_NewCFunction(ctx, js_widget_target, "target", 1));
  JS_SetPropertyStr(ctx, wproto, "open", JS_NewCFunction(ctx, js_widget_open, "open", 0));
  JS_SetPropertyStr(ctx, wproto, "close", JS_NewCFunction(ctx, js_widget_close, "close", 0));
  JS_SetPropertyStr(ctx, wproto, "isOpen", JS_NewCFunction(ctx, js_widget_is_open, "isOpen", 0));
  JS_SetPropertyStr(ctx, wproto, "clean", JS_NewCFunction(ctx, js_widget_clean, "clean", 0));
  JS_SetPropertyStr(ctx, wproto, "delete", JS_NewCFunction(ctx, js_widget_delete, "delete", 0));
  JS_SetPropertyStr(ctx, wproto, "index", JS_NewCFunction(ctx, js_widget_index, "index", 1));
  JS_SetPropertyStr(ctx, wproto, "bounds", JS_NewCFunction(ctx, js_widget_bounds, "bounds", 0));
  JS_SetClassProto(ctx, jsvm_widget_class, wproto);

  JSValue lv = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, lv, "screen", JS_NewCFunction(ctx, js_lv_screen, "screen", 0));
  JS_SetPropertyStr(ctx, lv, "size", JS_NewCFunction(ctx, js_lv_size, "size", 0));
  JS_SetPropertyStr(ctx, lv, "textWidth", JS_NewCFunction(ctx, js_lv_text_width, "textWidth", 2));
  JS_SetPropertyStr(ctx, lv, "timer", JS_NewCFunction(ctx, js_lv_timer, "timer", 2));
  static const struct { const char *name; WidgetKind kind; } kMakers[] = {
      {"obj", W_OBJ}, {"button", W_BUTTON}, {"label", W_LABEL}, {"slider", W_SLIDER},
      {"switch", W_SWITCH}, {"arc", W_ARC}, {"list", W_LIST}, {"chart", W_CHART},
      {"tabview", W_TABVIEW}, {"textarea", W_TEXTAREA}, {"keyboard", W_KEYBOARD},
      {"bar", W_BAR}, {"checkbox", W_CHECKBOX}, {"roller", W_ROLLER},
      {"dropdown", W_DROPDOWN}, {"spinner", W_SPINNER}, {"led", W_LED}, {"box", W_BOX},
  };
  for (auto &m : kMakers) {
    JS_SetPropertyStr(ctx, lv, m.name,
                      JS_NewCFunctionMagic(ctx, js_lv_make, m.name, 2, JS_CFUNC_generic_magic, m.kind));
  }

  // lv.symbol: the icons LVGL's fonts carry, by LVGL's own name for each in lower
  // case. The strings are LVGL's macros, so they cannot name another glyph than
  // the font holds. LV_SYMBOL_DUMMY is absent because no font draws it.
  static const struct { const char *name; const char *text; } kSymbols[] = {
      {"bullet", LV_SYMBOL_BULLET}, {"audio", LV_SYMBOL_AUDIO}, {"video", LV_SYMBOL_VIDEO},
      {"list", LV_SYMBOL_LIST}, {"ok", LV_SYMBOL_OK}, {"close", LV_SYMBOL_CLOSE},
      {"power", LV_SYMBOL_POWER}, {"settings", LV_SYMBOL_SETTINGS}, {"home", LV_SYMBOL_HOME},
      {"download", LV_SYMBOL_DOWNLOAD}, {"drive", LV_SYMBOL_DRIVE},
      {"refresh", LV_SYMBOL_REFRESH}, {"mute", LV_SYMBOL_MUTE},
      {"volume_mid", LV_SYMBOL_VOLUME_MID}, {"volume_max", LV_SYMBOL_VOLUME_MAX},
      {"image", LV_SYMBOL_IMAGE}, {"tint", LV_SYMBOL_TINT}, {"prev", LV_SYMBOL_PREV},
      {"play", LV_SYMBOL_PLAY}, {"pause", LV_SYMBOL_PAUSE}, {"stop", LV_SYMBOL_STOP},
      {"next", LV_SYMBOL_NEXT}, {"eject", LV_SYMBOL_EJECT}, {"left", LV_SYMBOL_LEFT},
      {"right", LV_SYMBOL_RIGHT}, {"plus", LV_SYMBOL_PLUS}, {"minus", LV_SYMBOL_MINUS},
      {"eye_open", LV_SYMBOL_EYE_OPEN}, {"eye_close", LV_SYMBOL_EYE_CLOSE},
      {"warning", LV_SYMBOL_WARNING}, {"shuffle", LV_SYMBOL_SHUFFLE}, {"up", LV_SYMBOL_UP},
      {"down", LV_SYMBOL_DOWN}, {"loop", LV_SYMBOL_LOOP}, {"directory", LV_SYMBOL_DIRECTORY},
      {"upload", LV_SYMBOL_UPLOAD}, {"call", LV_SYMBOL_CALL}, {"cut", LV_SYMBOL_CUT},
      {"copy", LV_SYMBOL_COPY}, {"save", LV_SYMBOL_SAVE}, {"bars", LV_SYMBOL_BARS},
      {"envelope", LV_SYMBOL_ENVELOPE}, {"charge", LV_SYMBOL_CHARGE},
      {"paste", LV_SYMBOL_PASTE}, {"bell", LV_SYMBOL_BELL}, {"keyboard", LV_SYMBOL_KEYBOARD},
      {"gps", LV_SYMBOL_GPS}, {"file", LV_SYMBOL_FILE}, {"wifi", LV_SYMBOL_WIFI},
      {"battery_full", LV_SYMBOL_BATTERY_FULL}, {"battery_3", LV_SYMBOL_BATTERY_3},
      {"battery_2", LV_SYMBOL_BATTERY_2}, {"battery_1", LV_SYMBOL_BATTERY_1},
      {"battery_empty", LV_SYMBOL_BATTERY_EMPTY}, {"usb", LV_SYMBOL_USB},
      {"bluetooth", LV_SYMBOL_BLUETOOTH}, {"trash", LV_SYMBOL_TRASH}, {"edit", LV_SYMBOL_EDIT},
      {"backspace", LV_SYMBOL_BACKSPACE}, {"sd_card", LV_SYMBOL_SD_CARD},
      {"new_line", LV_SYMBOL_NEW_LINE},
  };
  JSValue symbol = JS_NewObject(ctx);
  for (auto &s : kSymbols) JS_SetPropertyStr(ctx, symbol, s.name, JS_NewString(ctx, s.text));
  JS_SetPropertyStr(ctx, lv, "symbol", symbol);

  JS_SetPropertyStr(ctx, global, "lv", lv);

  JS_FreeValue(ctx, global);
}
