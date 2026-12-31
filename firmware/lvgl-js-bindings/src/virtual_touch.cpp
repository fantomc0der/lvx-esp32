// virtual_touch.cpp — the `touch` serial commands.
//
// No event is ever made here. LVGL reads this device as it reads a touch panel, and does
// the rest itself: what the point is on, whether it is a click or a scroll, when a press
// is a long one, where a slider goes. So to a script it is a person's finger, and every
// rule about those holds, "change" and "release" and the 5 seconds a handler has included.
//
// A gesture moves on when LVGL reads the device, never by itself. So LVGL sees every step
// of one however long a script keeps it waiting, and a tap cannot fall between two reads.
//
// There is one finger at a time. Everything the layer knows about a press, and much of what
// LVGL's widgets do, goes by that. A person's comes first: nothing starts while one is on
// the panel, and what is under way is stopped before LVGL lets the other one press.

#include "virtual_touch.h"

#include <lvgl_private.h>  // what LVGL knows about the other finger

#include "jsvm_internal.h"

// The longest `hold` or `drag`.
static constexpr int32_t kMaxGestureMs = 10000;

// A finger that was put down, and that nothing is asked of for this long, belongs to a
// program that is gone.
static constexpr uint32_t kForgottenMs = 10000;

static lv_indev_t *g_device = nullptr;

// ---------------------------------------------------------------- the gesture under way

enum Phase {
  kNone,
  kPressing,  // on its way from g_from to g_to
  kLifting,   // LVGL has seen it arrive, and sees it lift next
  kDone,      // LVGL has seen all of it, and whoever asked has not heard
};

static Phase g_phase = kNone;
static lv_point_t g_from, g_to;
static int32_t g_ms;       // from the one to the other
static bool g_lifts;       // at the end of it
static bool g_started;     // LVGL has seen it at g_from
static uint32_t g_since;   // then, and once it is done, the time of that

static bool g_down = false;       // as LVGL last saw it
static bool g_let_go = false;     // it was stopped while it was down, and LVGL has to see it up
static lv_point_t g_at;           // where it is, or was last
static const char *g_stopped = nullptr;  // why, until that has been said
static char g_command[40];        // the last one that was taken

// ---------------------------------------------------------------- the other finger

static lv_indev_t *next_other(lv_indev_t *in) {
  do in = lv_indev_get_next(in);
  while (in && (in == g_device || lv_indev_get_type(in) != LV_INDEV_TYPE_POINTER));
  return in;
}

static bool other_is_down() {
  for (lv_indev_t *in = next_other(nullptr); in; in = next_other(in))
    if (in->state == LV_INDEV_STATE_PRESSED) return true;
  return false;
}

// LVGL takes the focus from a widget when the device that gave it presses another, which is
// how a dropdown's list closes. So what one of the fingers pressed last is handed on to the
// other, or a list that this one opened would stay open under a person's.
static bool g_focus_to_give = false;

static void take_focus() {
  for (lv_indev_t *in = next_other(nullptr); in; in = next_other(in))
    g_device->pointer.last_pressed = in->pointer.last_pressed;
  g_focus_to_give = true;
}

static void give_focus() {
  if (!g_focus_to_give) return;
  g_focus_to_give = false;
  for (lv_indev_t *in = next_other(nullptr); in; in = next_other(in))
    in->pointer.last_pressed = g_device->pointer.last_pressed;
}

static const char kFingerOnPanel[] = "a finger is on the panel";

// LVGL raises this on the device ahead of the widget's own "press".
static void other_pressed_cb(lv_event_t *) { jsvm_touch_stop(kFingerOnPanel); }

static void watch_others() {
  for (lv_indev_t *in = next_other(nullptr); in; in = next_other(in)) {
    lv_indev_remove_event_cb_with_user_data(in, other_pressed_cb, nullptr);
    lv_indev_add_event_cb(in, other_pressed_cb, LV_EVENT_PRESSED, nullptr);
  }
}

// ---------------------------------------------------------------- what LVGL reads

// A panel gives its points as they are before LVGL turns the display, and LVGL turns them.
// The commands have them as they are on the screen, like the tree.
static lv_point_t before_rotation(const lv_point_t &p) {
  lv_display_t *display = lv_indev_get_display(g_device);
  const int32_t w = lv_display_get_original_horizontal_resolution(display);
  const int32_t h = lv_display_get_original_vertical_resolution(display);
  switch (lv_display_get_rotation(display)) {
    case LV_DISPLAY_ROTATION_90: return {p.y, h - p.x - 1};
    case LV_DISPLAY_ROTATION_180: return {w - p.x - 1, h - p.y - 1};
    case LV_DISPLAY_ROTATION_270: return {w - p.y - 1, p.x};
    default: return p;
  }
}

static void move_on() {
  if (!g_started) {
    g_started = true;
    g_since = lv_tick_get();
    if (!g_down) take_focus();
    g_down = true;
    g_at = g_from;
  } else {
    const int32_t t = LV_MIN(static_cast<int32_t>(lv_tick_elaps(g_since)), g_ms);
    g_at.x = t == g_ms ? g_to.x : g_from.x + (g_to.x - g_from.x) * t / g_ms;
    g_at.y = t == g_ms ? g_to.y : g_from.y + (g_to.y - g_from.y) * t / g_ms;
  }
  const bool there = static_cast<int32_t>(lv_tick_elaps(g_since)) >= g_ms && g_at.x == g_to.x && g_at.y == g_to.y;
  if (there) g_phase = g_lifts ? kLifting : kDone;
}

static void read_cb(lv_indev_t *, lv_indev_data_t *data) {
  give_focus();
  if (g_let_go) {
    g_let_go = false;
  } else if (g_phase == kPressing) {
    if (!g_down && other_is_down()) jsvm_touch_stop(kFingerOnPanel);
    else move_on();
  } else if (g_phase == kLifting) {
    g_down = false;
    g_phase = kDone;
  }
  data->point = before_rotation(g_at);
  data->state = g_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

// ---------------------------------------------------------------- the commands

static const struct Command { const char *name; int numbers; bool needs_down, lifts; } kCommands[] = {
    {"tap", 2, false, true},   {"hold", 3, false, true}, {"drag", 5, false, true},
    {"down", 2, false, false}, {"move", 2, true, false}, {"up", 0, true, true},
};

static bool on_screen(const lv_point_t &p) {
  lv_display_t *display = lv_indev_get_display(g_device);
  return p.x >= 0 && p.x < lv_display_get_horizontal_resolution(display) &&
         p.y >= 0 && p.y < lv_display_get_vertical_resolution(display);
}

// Fills in the gesture. Returns null, or why there is none.
static const char *prepare(const char *command) {
  static const char kUsage[] =
      "it is tap X Y, hold X Y MS, drag X1 Y1 X2 Y2 MS, down X Y, move X Y or up, in whole numbers";
  const size_t len = strcspn(command, " ");
  const Command *is = nullptr;
  for (auto &c : kCommands)
    if (strlen(c.name) == len && memcmp(c.name, command, len) == 0) is = &c;
  if (!is) return kUsage;

  int32_t n[5] = {};
  const char *at = command + len;
  for (int i = 0; i < is->numbers; i++) {
    char *end;
    const long given = strtol(at, &end, 10);
    if (end == at) return kUsage;
    n[i] = static_cast<int32_t>(LV_CLAMP(INT16_MIN, given, INT16_MAX));
    at = end;
  }
  if (*at) return kUsage;

  const bool up = is->numbers == 0, drag = is->numbers == 5;
  const lv_point_t from = up ? g_at : lv_point_t{n[0], n[1]}, to = drag ? lv_point_t{n[2], n[3]} : from;
  const int32_t ms = drag ? n[4] : n[2];
  if (!on_screen(from) || !on_screen(to)) return "that is not on the screen";
  if (ms < 0 || ms > kMaxGestureMs) return "MS goes from 0 to 10000";
  if (g_phase != kNone) return "the one before is not done";
  if (other_is_down()) return kFingerOnPanel;
  if (is->needs_down != g_down) return g_down ? "the finger is down, and has to go up first" : "the finger is not down";

  g_from = from;
  g_to = to;
  g_ms = ms;
  g_lifts = is->lifts;
  g_started = false;
  g_phase = up ? kLifting : kPressing;
  return nullptr;
}

void jsvm_touch_begin() {
  if (g_device) return;
  g_device = lv_indev_create();
  lv_indev_set_type(g_device, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(g_device, read_cb);
  lv_timer_pause(lv_indev_get_read_timer(g_device));
}

void jsvm_touch_command(const char *args) {
  while (*args == ' ') args++;
  if (const char *why = prepare(args)) {
    Serial.printf("[touch] refused %.*s: %s\n", (int)sizeof(g_command) - 1, args, why);
    return;
  }
  snprintf(g_command, sizeof(g_command), "%s", args);
  watch_others();
  lv_timer_resume(lv_indev_get_read_timer(g_device));
}

void jsvm_touch_stop(const char *why) {
  if (!g_down && (g_phase == kNone || g_phase == kDone)) return;
  if (g_down) {
    give_focus();
    jsvm_end_press(g_device);
    g_down = false;
    g_let_go = true;
  }
  g_phase = kNone;
  g_stopped = why;
}

void jsvm_touch_service() {
  if (g_down && other_is_down()) jsvm_touch_stop(kFingerOnPanel);
  if (g_down && g_phase == kNone && lv_tick_elaps(g_since) >= kForgottenMs) jsvm_touch_stop("nothing more was asked of it for 10 s");
  if (g_stopped) Serial.printf("[touch] stopped %s: %s\n", g_command, g_stopped);
  g_stopped = nullptr;
  if (g_phase == kDone) {
    g_phase = kNone;
    g_since = lv_tick_get();
    Serial.printf("[touch] done %s\n", g_command);
  }
  // Nothing is read while there is nothing to read.
  if (g_device && g_phase == kNone && !g_down && !g_let_go) lv_timer_pause(lv_indev_get_read_timer(g_device));
}
