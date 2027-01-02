// jsvm_internal.h — the surface the VM core shares with the binding modules.
//
// Private to this library; hosts include js_bindings.h instead. The split it
// enforces:
//
//   jsvm_core.cpp     owns QuickJS, JSValue lifetime, and teardown order. It
//                     knows nothing about which widgets or device APIs exist,
//                     beyond being the composition root that installs them.
//   bindings_*.cpp    own one domain each, and know only this header. They
//                     never touch another module's state.
//
// Everything a module needs in order to hold a JS callback safely lives here,
// because getting that wrong is how this library corrupts memory rather than
// failing cleanly (see docs/runtime-architecture.md).
#pragma once

#include <lvgl.h>

#include "js_bindings.h"
#include "quickjs.h"

// ---------------------------------------------------------------- live context
// Valid only between jsvm_start() and jsvm_stop(); null otherwise.
extern JSContext *jsvm_ctx;

// ---------------------------------------------------------------- how long script may run
// On the stack of every C function that starts script, for as long as script can run: a
// call, and what comes before or after it that can run a getter or a toString(). The
// outermost one has kJsvmCallBudgetMs. If script is still running then, it is ended, and
// when that object goes so is the script as a whole (jsvm_script_ended()), or only this
// call if `ends_script` is false. A native function that a script calls needs none, since
// the script that called it is in one.
class JsvmScriptCall {
 public:
  explicit JsvmScriptCall(bool ends_script = true);
  ~JsvmScriptCall();
  JsvmScriptCall(const JsvmScriptCall &) = delete;
  JsvmScriptCall &operator=(const JsvmScriptCall &) = delete;

  // False once the script was ended: call nothing of it.
  bool allowed() const { return allowed_; }

 private:
  const bool ends_script_;
  bool allowed_;
};

// Whether there is one on the stack. The host tests ask this of every call the layer makes
// into the engine that can run script.
bool jsvm_in_script_call();

// For a native function that can take long, before it begins: false with an error pending,
// which script cannot catch, if the time of the call it is in is up. jsvm_arg_widget() asks
// for all that is done to a widget.
bool jsvm_in_time(JSContext *ctx);

// ---------------------------------------------------------------- LVGL timers
// In place of lv_timer_create() and lv_timer_delete(), for any timer that script can bring
// about. LVGL's own make it start its pass over the timers again, and a pass that script can
// start again for ever never gets to the display (see jsvm_core.cpp). A deleted one is never
// called again, and its memory comes back with the next jsvm_pump().
lv_timer_t *jsvm_lv_timer_create(lv_timer_cb_t cb, uint32_t ms, void *user_data);
void jsvm_lv_timer_delete(lv_timer_t *t);

// ---------------------------------------------------------------- diagnostics
// Inside the JsvmScriptCall that the exception came from.
void jsvm_report_exception();

// Calls fn and reports (never propagates) an exception, so a broken script
// handler cannot unwind into C. Does nothing for a script that was ended.
// BORROWS fn: JS_Call does not retain it, so the
// caller must hold a reference for the whole call. Never pass a value that the
// callback itself could free — dup it first. That is the rule the trampolines
// exist to honour.
void jsvm_call_reporting(JSValue fn, int argc, JSValueConst *argv);

// ---------------------------------------------------------------- widget handles
extern JSClassID jsvm_widget_class;

JSValue jsvm_wrap_widget(JSContext *ctx, lv_obj_t *obj);

// Unwraps and validates. Returns null with a JS exception pending if the value
// is not a widget, if its widget has since been deleted, or if the script's time is up.
//
// The pointer is good until script next runs, and these can run it: JS_ToInt32()
// and the other JS_To* except JS_ToBool(), JS_GetProperty*(), and any JS_Throw*(),
// through Error.prepareStackTrace(). So convert every argument to a C value first,
// and call this after the last of them. When the conversion depends on the kind of
// widget, get that from jsvm_arg_class() and pass it here as cls, so that another
// kind of widget is refused like a deleted one.
lv_obj_t *jsvm_arg_widget(JSContext *ctx, JSValueConst v, const lv_obj_class_t *cls = nullptr);

// What the layer notes on a widget in LVGL's flags, for tree_dump.cpp to tell what a script
// made or was given from what LVGL built around it, and an lv.box from an lv.obj.
constexpr lv_obj_flag_t kJsvmScriptFlag = LV_OBJ_FLAG_USER_1;
constexpr lv_obj_flag_t kJsvmBoxFlag = LV_OBJ_FLAG_USER_2;

// Whether an LED is lit, which LVGL does not know (led_set() in bindings_lv.cpp).
bool jsvm_led_is_on(lv_obj_t *led);

// Ends the press of an input device, if it is on anything: nothing that LVGL or a script
// makes of a finger lifting comes of it but the "release", and the device is ignored until
// LVGL has read it as released.
void jsvm_end_press(lv_indev_t *in);

// Once a pass, for a dropdown whose list is open, if there is one: closes the list when the
// dropdown is out of sight, and otherwise sees that a touch beside the list closes it.
void jsvm_follow_open_list();

// The class of the widget, checked the same way. Unlike the widget, it is constant
// data that script cannot take away.
const lv_obj_class_t *jsvm_arg_class(JSContext *ctx, JSValueConst v);

// ---------------------------------------------------------------- LVGL's memory and stack
// What a binding is about to have LVGL allocate for a script: something new, or a change
// to something that is there. New things stop first, with half of LVGL's heap still free,
// so that an app which has made all it can goes on being able to change it. Changes stop at
// a quarter, which is what is always left for drawing.
enum class JsvmLvglUse { kMake, kChange };

// False with a RangeError pending if LVGL has not that much left. `bytes` is what the
// binding asks for beyond a few hundred bytes: the texts, which a script can make as long as
// it likes. Call it before LVGL is changed, and nothing of the script runs in it unless it
// fails.
bool jsvm_lvgl_room(JSContext *ctx, JsvmLvglUse use, size_t bytes = 0);

// What LVGL takes of its heap for the letters of a text in this font, whatever they are. It has
// one buffer for all of them, at a byte a pixel and as high as a multiple of 32. No letter of
// LVGL's fonts is more than twice as wide as a line is high.
inline size_t jsvm_letter_bytes(const lv_font_t *font) {
  const int32_t line = lv_font_get_line_height(font);
  return 2 * line * LV_ROUND_UP(line, 32);
}

// Collects the script's garbage now. In place of JS_RunGC(), which the allocator hooks
// would not know of.
void jsvm_collect();

// False with a RangeError pending if a widget made in `parent`, and `levels` - 1 more inside
// it, would be deeper down than LVGL has the stack to draw.
bool jsvm_nesting_ok(JSContext *ctx, lv_obj_t *parent, size_t levels = 1);

// ---------------------------------------------------------------- arguments
// A value converted to text, which is let go with this object, so that no return
// between the conversion and the use can leak it.
class JsvmText {
 public:
  JsvmText() = default;
  JsvmText(const JsvmText &) = delete;
  JsvmText &operator=(const JsvmText &) = delete;
  ~JsvmText() { if (s_) JS_FreeCString(ctx_, s_); }

  // False with an exception pending if it cannot be converted. Text from an earlier
  // call is let go either way.
  bool read(JSContext *ctx, JSValueConst v) {
    if (s_) JS_FreeCString(ctx_, s_);
    ctx_ = ctx;
    s_ = JS_ToCStringLen(ctx, &len_, v);
    return s_ != nullptr;
  }

  const char *c_str() const { return s_; }  // null until read() succeeds
  size_t length() const { return len_; }    // more than strlen() says if there is a NUL in it

 private:
  JSContext *ctx_ = nullptr;
  const char *s_ = nullptr;
  size_t len_ = 0;
};

// What a native function gives script, while its properties are put in. Each can run a setter
// that a script has put on Object.prototype, and needs memory, so each can fail. The first that
// does ends the filling, with its exception pending: the object is let go and no other setter
// runs, because one that calls a function of the layer in a try would catch that exception as
// if it were the call's own.
class JsvmFill {
 public:
  // Takes `object`, which may be an exception.
  JsvmFill(JSContext *ctx, JSValue object) : ctx_(ctx), object_(object) {}

  // Takes `v` whatever comes of it. It may be an exception too.
  void set(const char *key, JSValue v) {
    if (takes(v)) heed(JS_SetPropertyStr(ctx_, object_, key, v));
  }
  void set(uint32_t index, JSValue v) {
    if (takes(v)) heed(JS_SetPropertyUint32(ctx_, object_, index, v));
  }

  bool failed() const { return JS_IsException(object_); }

  // To be called once, for the caller to own: the object, or JS_EXCEPTION if anything failed.
  JSValue done() const { return object_; }

 private:
  bool takes(JSValue v) {
    if (JS_IsException(v)) fail();
    if (failed()) JS_FreeValue(ctx_, v);
    return !failed();
  }
  void heed(int result) {
    if (result < 0) fail();
  }
  void fail() {
    JS_FreeValue(ctx_, object_);
    object_ = JS_EXCEPTION;
  }

  JSContext *const ctx_;
  JSValue object_;
};

// ---------------------------------------------------------------- owned bindings
// Each of these hands a JS callback to the core, which dups it, calls it, and frees
// it at exactly one release point. A module
// never stores a JSValue itself.

// Registers fn for `code` on obj. `widget` is the wrapper handed back to the
// callback. Released on the widget's LV_EVENT_DELETE, or at teardown.
bool jsvm_bind_event(JSContext *ctx, lv_obj_t *obj, lv_event_code_t code,
                     JSValueConst fn, JSValueConst widget);

// Adds the one LVGL callback that all of obj's handlers share, which the first
// jsvm_bind_event() does otherwise. For a widget whose own event can run another
// widget's handler: by then it is too late to add one (see EventHub).
bool jsvm_prepare_events(lv_obj_t *obj);

// Creates an LVGL timer driving fn, for one call if `once`. Returns a JS handle with
// .stop() and .restart(), or an exception. fn is released with the handle, which the
// core keeps for as long as the timer is running.
JSValue jsvm_create_timer(JSContext *ctx, int32_t ms, bool once, JSValueConst fn);

// Has jsvm_stop() call fn before it takes anything down. Returns a JS function that
// takes that back, or an exception. fn is released once it has run, when it is taken
// back, or when the script turns out not to evaluate.
JSValue jsvm_on_exit(JSContext *ctx, JSValueConst fn);

// ---------------------------------------------------------------- app switching
// Records a launch request for the host to pick up after the current call
// unwinds. See jsvm_take_pending_launch() in js_bindings.h for why it cannot
// happen synchronously. Returns false, and records nothing, for a path too
// long to store: the same answer jsvm_set_pinned_app() gives, since a
// truncated path is a request for a file nobody asked for. From an exit handler it
// records nothing either, and says so on Serial.
bool jsvm_request_launch(const char *name);

// ---------------------------------------------------------------- modules
// Each module installs its globals on a fresh context at every jsvm_start(),
// since a reload destroys the previous one. A module holding state across the
// call also provides a teardown, which the core runs after the exit handlers and
// before any widget is deleted.
void js_install_lv(JSContext *ctx);
void js_teardown_lv();

#if JSVM_WITH_SYS
void js_install_sys(JSContext *ctx);
#endif

#if JSVM_WITH_FS
void js_install_fs(JSContext *ctx);
#endif

#if JSVM_WITH_WIFI
void js_install_wifi(JSContext *ctx);
void js_teardown_wifi();
#endif
