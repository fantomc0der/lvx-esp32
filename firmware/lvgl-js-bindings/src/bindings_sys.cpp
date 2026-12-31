// bindings_sys.cpp — the `sys` global: device facts and device control.
//
// Nothing here is board-specific. Readings that depend on wiring (backlight,
// battery, frame rate) are forwarded to the host hooks in js_bindings.h; the
// rest are ESP32 facts any board reports. Compile out with -DJSVM_WITH_SYS=0.
//
// This module holds no JS state, so it needs no teardown. The pinned-app path
// below is C state and deliberately outlives every script: it is a device
// setting, not something an app owns.

#include "jsvm_internal.h"

#if JSVM_WITH_SYS

#include <Preferences.h>
#include <esp_heap_caps.h>

// What the ESP32 has left, whoever took the rest: the script, LVGL, Wi-Fi or a task.
static JSValue js_sys_heap(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "internal", JS_NewUint32(ctx, heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
  JS_SetPropertyStr(ctx, o, "psram", JS_NewUint32(ctx, heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
  JS_SetPropertyStr(ctx, o, "internalLargest", JS_NewUint32(ctx, heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
  JS_SetPropertyStr(ctx, o, "psramLargest", JS_NewUint32(ctx, heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)));
  JS_SetPropertyStr(ctx, o, "internalMin", JS_NewUint32(ctx, heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)));
  JS_SetPropertyStr(ctx, o, "psramMin", JS_NewUint32(ctx, heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM)));
  return o;
}

// Collects, and says what is left of the script. The engine runs the same collection by
// itself, in the middle of whatever makes the object that is one too many, so a script
// may ask for it anywhere: what C holds is counted as a reference, and stays.
//
// The two are one call because the figures mean little without the collection, and take
// a walk over every object like it does.
//
// malloc_size is not among them. The engine adds up in it what the allocator says a block
// can hold, which here is 0 for each it did not cut out of a page of its own (kMallocFns
// in jsvm_core.cpp), so a script's largest strings and arrays would be missing.
static JSValue js_sys_gc(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  JSRuntime *rt = JS_GetRuntime(ctx);
  JS_RunGC(rt);
  JSMemoryUsage use;
  JS_ComputeMemoryUsage(rt, &use);
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "bytes", JS_NewInt64(ctx, use.memory_used_size));
  JS_SetPropertyStr(ctx, o, "objects", JS_NewInt64(ctx, use.obj_count));
  JS_SetPropertyStr(ctx, o, "blocks", JS_NewInt64(ctx, use.malloc_count));
  return o;
}

// Reading the battery is board wiring, so the host owns it. NAN means the
// reading is unavailable and surfaces to scripts as null rather than a
// confident wrong number.
static JSValue js_sys_battery(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  const float volts = jsvm_host_battery();
  if (isnan(volts)) return JS_NULL;
  return JS_NewFloat64(ctx, volts);
}

static JSValue js_sys_uptime(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  return JS_NewInt64(ctx, jsvm_uptime_ms());
}

static JSValue js_sys_fps(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  return JS_NewUint32(ctx, jsvm_host_fps());
}

// With no argument, reads the level in force: the one jsvm_set_backlight() keeps,
// since the host hook is write-only.
//
// Only a missing argument reads. One that is there has to actually be a number,
// so `undefined` throws, and every other type is refused rather than converted.
// JS conversion sends too many things to 0, which is the one value that must not
// be reachable by accident: null, false and "" all become it, true becomes 1, and
// none of those is a level anyone meant to ask for. 0 itself stays perfectly
// askable, it just has to be asked for as 0. A string has to be converted by the
// caller, because "" and "  " are 0 too.
static JSValue js_sys_backlight(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_NewUint32(ctx, jsvm_backlight());
  // Checked as a type before any conversion. JS_ToFloat64 would report success
  // for most of what this rejects: it fast-paths null and the booleans straight
  // to 0 and 1 without calling ToNumber at all, so nothing downstream could tell
  // them from a script that asked for those levels.
  if (!JS_IsNumber(argv[0]))
    return JS_ThrowTypeError(ctx, "backlight(pct) needs a number%s",
                             JS_IsString(argv[0]) ? ", so convert the string first" : "");
  // Cannot fail for a number, but a conversion result is checked rather than
  // discarded, which is what let the original bug through.
  double pct = 0;
  if (JS_ToFloat64(ctx, &pct, argv[0])) return JS_EXCEPTION;
  // NaN passes the type check and is still not a level.
  if (isnan(pct)) return JS_ThrowTypeError(ctx, "backlight(pct) needs a number, not NaN");
  // Clamped as a double on purpose: casting an out-of-range one to an integer
  // type is undefined behaviour, so 1e300 has to lose its range before the cast.
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  jsvm_set_backlight(static_cast<uint8_t>(pct));
  return JS_UNDEFINED;
}

static JSValue js_sys_info(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "model", JS_NewString(ctx, ESP.getChipModel()));
  JS_SetPropertyStr(ctx, o, "rev", JS_NewInt32(ctx, ESP.getChipRevision()));
  JS_SetPropertyStr(ctx, o, "cores", JS_NewInt32(ctx, ESP.getChipCores()));
  JS_SetPropertyStr(ctx, o, "mhz", JS_NewUint32(ctx, getCpuFrequencyMhz()));
  JS_SetPropertyStr(ctx, o, "flashMB", JS_NewUint32(ctx, ESP.getFlashChipSize() / (1024 * 1024)));
  JS_SetPropertyStr(ctx, o, "psramMB", JS_NewUint32(ctx, ESP.getPsramSize() / (1024 * 1024)));
  char lvgl_ver[16];
  snprintf(lvgl_ver, sizeof(lvgl_ver), "%d.%d", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR);
  JS_SetPropertyStr(ctx, o, "lvgl", JS_NewString(ctx, lvgl_ver));
  JS_SetPropertyStr(ctx, o, "quickjs", JS_NewString(ctx, JS_GetVersion()));
  lv_mem_monitor_t mon;
  lv_mem_monitor(&mon);
  JS_SetPropertyStr(ctx, o, "lvglFree", JS_NewUint32(ctx, mon.free_size));
  const char *commit = jsvm_build_commit(), *built = jsvm_build_time();
  JS_SetPropertyStr(ctx, o, "commit", commit ? JS_NewString(ctx, commit) : JS_NULL);
  JS_SetPropertyStr(ctx, o, "built", built ? JS_NewString(ctx, built) : JS_NULL);
  return o;
}

// Asks the host to run a different script. Returns immediately and the
// current app keeps running until the call stack unwinds — the switch cannot
// happen here, because tearing down the context mid-call would free the very
// closure that is executing. The host performs it from loop().
static JSValue js_sys_launch(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "launch(name) needs a script path");
  const char *s = JS_ToCString(ctx, argv[0]);
  if (!s) return JS_EXCEPTION;
  const bool ok = jsvm_request_launch(s);
  JS_FreeCString(ctx, s);
  // A path too long to record would otherwise be truncated and then reported
  // as a missing file, which sends the author looking for the wrong problem.
  if (!ok) return JS_ThrowRangeError(ctx, "script path is too long");
  return JS_UNDEFINED;
}

static JSValue js_sys_on_exit(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_ThrowTypeError(ctx, "onExit(fn) needs a function");
  return jsvm_on_exit(ctx, argv[0]);
}

// ---------------------------------------------------------------- pinning

static const char *kPrefsNamespace = "jsvm-app";

// Cached so the host can ask on every loop() without touching NVS. Empty means
// nothing is pinned; the empty string is never a valid script path.
static char g_pinned[128];
static bool g_pinned_loaded = false;

static void load_pinned() {
  if (g_pinned_loaded) return;
  g_pinned_loaded = true;
  Preferences p;
  if (!p.begin(kPrefsNamespace, true /* read-only */)) return;
  p.getString("pinned", g_pinned, sizeof(g_pinned));
  p.end();
}

const char *jsvm_pinned_app() {
  load_pinned();
  return g_pinned[0] ? g_pinned : nullptr;
}

// Writes through to NVS immediately: pinning is a one-shot user decision, and
// the point of it is to survive the power cycle that comes next.
bool jsvm_set_pinned_app(const char *path) {
  // Refuse an over-long path rather than storing a truncated one that loads
  // nothing.
  if (path && strlen(path) >= sizeof(g_pinned)) return false;
  char next[sizeof(g_pinned)];
  strncpy(next, path ? path : "", sizeof(next) - 1);
  next[sizeof(next) - 1] = '\0';

  load_pinned();  // before the write, or a later read would undo it
  Preferences p;
  if (!p.begin(kPrefsNamespace, false)) return false;
  if (path) p.putString("pinned", next); else p.remove("pinned");
  p.end();
  memcpy(g_pinned, next, sizeof(g_pinned));
  if (path) Serial.printf("[app] pinned %s\n", next);
  else Serial.println("[app] unpinned");
  return true;
}

// Pins a script so the board boots into it instead of the launcher. The switch
// is not made here — pinning says what should run next boot, not now; pair it
// with launch() if you want both.
static JSValue js_sys_pin(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "pin(path) needs a script path");
  const char *s = JS_ToCString(ctx, argv[0]);
  if (!s) return JS_EXCEPTION;
  // Same rule the loader and the fs bindings follow, so a pin that succeeds is
  // a path the host can actually load.
  if (*s != '/' && strncmp(s, "flash:/", 7) != 0) {
    JS_FreeCString(ctx, s);
    return JS_ThrowTypeError(ctx, "path must be absolute, e.g. \"/apps/clock.js\"");
  }
  const bool ok = jsvm_set_pinned_app(s);
  JS_FreeCString(ctx, s);
  return JS_NewBool(ctx, ok);
}

static JSValue js_sys_unpin(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  return JS_NewBool(ctx, jsvm_set_pinned_app(nullptr));
}

static JSValue js_sys_pinned(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  const char *path = jsvm_pinned_app();
  return path ? JS_NewString(ctx, path) : JS_NULL;
}

void js_install_sys(JSContext *ctx) {
  JSValue global = JS_GetGlobalObject(ctx);

  JSValue sys = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, sys, "heap", JS_NewCFunction(ctx, js_sys_heap, "heap", 0));
  JS_SetPropertyStr(ctx, sys, "gc", JS_NewCFunction(ctx, js_sys_gc, "gc", 0));
  JS_SetPropertyStr(ctx, sys, "battery", JS_NewCFunction(ctx, js_sys_battery, "battery", 0));
  JS_SetPropertyStr(ctx, sys, "uptime", JS_NewCFunction(ctx, js_sys_uptime, "uptime", 0));
  JS_SetPropertyStr(ctx, sys, "fps", JS_NewCFunction(ctx, js_sys_fps, "fps", 0));
  JS_SetPropertyStr(ctx, sys, "backlight", JS_NewCFunction(ctx, js_sys_backlight, "backlight", 1));
  JS_SetPropertyStr(ctx, sys, "info", JS_NewCFunction(ctx, js_sys_info, "info", 0));
  JS_SetPropertyStr(ctx, sys, "launch", JS_NewCFunction(ctx, js_sys_launch, "launch", 1));
  JS_SetPropertyStr(ctx, sys, "onExit", JS_NewCFunction(ctx, js_sys_on_exit, "onExit", 1));
  JS_SetPropertyStr(ctx, sys, "pin", JS_NewCFunction(ctx, js_sys_pin, "pin", 1));
  JS_SetPropertyStr(ctx, sys, "unpin", JS_NewCFunction(ctx, js_sys_unpin, "unpin", 0));
  JS_SetPropertyStr(ctx, sys, "pinned", JS_NewCFunction(ctx, js_sys_pinned, "pinned", 0));
  JS_SetPropertyStr(ctx, global, "sys", sys);

  JS_FreeValue(ctx, global);
}

#endif  // JSVM_WITH_SYS
