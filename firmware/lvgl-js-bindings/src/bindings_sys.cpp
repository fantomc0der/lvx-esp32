// bindings_sys.cpp — the `sys` global: device facts and device control.
//
// Nothing here is board-specific. Readings that depend on wiring (backlight,
// battery, frame rate) are forwarded to the host hooks in js_bindings.h; the
// rest are ESP32 facts any board reports. Compile out with -DJSVM_WITH_SYS=0.
//
// This module holds no JS state, so it needs no teardown. The pinned-app path
// and the time zone below are C state and deliberately outlive every script: they
// are device settings, not something an app owns.

#include "jsvm_internal.h"

#if JSVM_WITH_SYS

#include <Preferences.h>
#include <esp_heap_caps.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>
#ifdef __NEWLIB__
extern "C" {
#include <sys/_tz_structs.h>
}
#endif

#include "time_zone.h"
#include "write_file.h"

// What the ESP32 has left, whoever took the rest: the script, LVGL, Wi-Fi or a task.
static JSValue js_sys_heap(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "internal", JS_NewUint32(ctx, heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
  JS_SetPropertyStr(ctx, o, "psram", JS_NewUint32(ctx, heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
  JS_SetPropertyStr(ctx, o, "internalLargest", JS_NewUint32(ctx, heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
  JS_SetPropertyStr(ctx, o, "psramLargest", JS_NewUint32(ctx, heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)));
  JS_SetPropertyStr(ctx, o, "internalMin", JS_NewUint32(ctx, heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)));
  JS_SetPropertyStr(ctx, o, "psramMin", JS_NewUint32(ctx, heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM)));
  return jsvm_filled(ctx, o);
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
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  JSRuntime *rt = JS_GetRuntime(ctx);
  jsvm_collect();
  JSMemoryUsage use;
  JS_ComputeMemoryUsage(rt, &use);
  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "bytes", JS_NewInt64(ctx, use.memory_used_size));
  JS_SetPropertyStr(ctx, o, "objects", JS_NewInt64(ctx, use.obj_count));
  JS_SetPropertyStr(ctx, o, "blocks", JS_NewInt64(ctx, use.malloc_count));
  return jsvm_filled(ctx, o);
}

// Reading the battery is board wiring, so the host owns it. NAN means the
// reading is unavailable and surfaces to scripts as null rather than a
// confident wrong number.
static JSValue js_sys_battery(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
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
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  jsvm_set_backlight(static_cast<uint8_t>(pct));
  return JS_UNDEFINED;
}

static JSValue js_sys_info(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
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
  return jsvm_filled(ctx, o);
}

// Asks the host to run a different script. Returns immediately and the
// current app keeps running until the call stack unwinds — the switch cannot
// happen here, because tearing down the context mid-call would free the very
// closure that is executing. The host performs it from loop().
static JSValue js_sys_launch(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "launch(name) needs a script path");
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  size_t len;
  const char *s = JS_ToCStringLen(ctx, &len, argv[0]);
  if (!s) return JS_EXCEPTION;
  if (jsvm_has_control_char(s, len)) {
    JS_FreeCString(ctx, s);
    return JS_ThrowTypeError(ctx, "%s", kJsvmControlCharInPath);
  }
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
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  if (argc < 1) return JS_ThrowTypeError(ctx, "pin(path) needs a script path");
  size_t len;
  const char *s = JS_ToCStringLen(ctx, &len, argv[0]);
  if (!s) return JS_EXCEPTION;
  // Same rule the loader and the fs bindings follow, so a pin that succeeds is
  // a path the host can actually load.
  if (*s != '/' && strncmp(s, "flash:/", 7) != 0) {
    JS_FreeCString(ctx, s);
    return JS_ThrowTypeError(ctx, "path must be absolute, e.g. \"/apps/clock.js\"");
  }
  if (jsvm_has_control_char(s, len)) {
    JS_FreeCString(ctx, s);
    return JS_ThrowTypeError(ctx, "%s", kJsvmControlCharInPath);
  }
  const bool ok = jsvm_set_pinned_app(s);
  JS_FreeCString(ctx, s);
  return JS_NewBool(ctx, ok);
}

static JSValue js_sys_unpin(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  return JS_NewBool(ctx, jsvm_set_pinned_app(nullptr));
}

static JSValue js_sys_pinned(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  const char *path = jsvm_pinned_app();
  return path ? JS_NewString(ctx, path) : JS_NULL;
}

// ---------------------------------------------------------------- the time

// From here on the clock has been set. It starts at 1970 when the power comes, so it does
// not get this far by itself.
//
// The clock is asked, and no flag kept, because the clock goes on through a reset that RAM
// does not outlive. It also makes no difference who set it: SNTP, on a task of its own
// (bindings_wifi.cpp), or a sketch for a board with a clock chip.
static constexpr int64_t kClockSetFromMs = 1767225600000;  // 2026-01-01T00:00:00Z

// What Date.now() says, which reads the same clock, or null while that is not the time.
static JSValue js_sys_time(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  const int64_t ms = static_cast<int64_t>(tv.tv_sec) * 1000 + tv.tv_usec / 1000;
  return ms < kClockSetFromMs ? JS_NULL : JS_NewInt64(ctx, ms);
}

// Empty while none is set, which is UTC.
static char g_zone[64];

// The engine works out local time with localtime_r(), so all that is needed for Date to
// follow is to tell the C library.
//
// None is said as "UTC0". Without a TZ, newlib takes UTC but other C libraries the zone of
// the machine, and unsetenv() leaks the string there was, as setenv() does in newlib when
// the new one is longer.
static void apply_zone() {
  setenv("TZ", g_zone[0] ? g_zone : "UTC0", 1);
  tzset();
#ifdef __NEWLIB__
  // newlib reads the time of a change without its sign: -1 hour is 65535 to it. So it is
  // given both times as they were read here. They stay until TZ is another string, and a
  // year that no moment is in makes it work out the changes of the next one it is asked about.
  jsvm_time_zone::Zone zone;
  if (jsvm_time_zone::read(g_zone, zone)) {
    __tzinfo_type *tz = __gettzinfo();
    tz->__tzrule[0].s = zone.start.seconds;
    tz->__tzrule[1].s = zone.end.seconds;
    tz->__tzyear = INT_MIN;
  }
#endif
}

// Before each script, which may make a Date at once.
static void load_zone() {
  Preferences p;
  if (p.begin(kPrefsNamespace, true /* read-only */)) {
    p.getString("timezone", g_zone, sizeof(g_zone));
    p.end();
  }
  apply_zone();
}

// `zone` is one that fits and is valid, or empty for none.
static bool set_zone(const char *zone) {
  // An app may well set its zone each time it starts, and flash wears out.
  if (strcmp(zone, g_zone) == 0) return true;
  Preferences p;
  const bool stored = p.begin(kPrefsNamespace, false) &&
                      (zone[0] ? p.putString("timezone", zone) != 0 : p.remove("timezone"));
  p.end();
  if (!stored) return false;
  strcpy(g_zone, zone);
  apply_zone();
  return true;
}

// Reads a time zone that a script gave, or null for UTC, whose text is empty. Nothing is
// converted: what is not a string is no time zone either. False with an exception thrown.
static bool read_zone(JSContext *ctx, const char *call, JSValueConst v, char (&text)[sizeof(g_zone)],
                      jsvm_time_zone::Zone &zone) {
  text[0] = '\0';
  if (JS_IsNull(v)) return true;
  if (!JS_IsString(v)) {
    JS_ThrowTypeError(ctx, "%s needs a string, or null for UTC", call);
    return false;
  }
  size_t len;
  const char *s = JS_ToCStringLen(ctx, &len, v);
  if (!s) return false;
  // The length also refuses one with a NUL in it, of which C sees only the start.
  const bool valid = len < sizeof(text) && strlen(s) == len && jsvm_time_zone::read(s, zone);
  if (valid) strcpy(text, s);
  JS_FreeCString(ctx, s);
  if (!valid)
    JS_ThrowTypeError(ctx, "%s needs a POSIX time zone, e.g. \"CET-1CEST,M3.5.0,M10.5.0/3\"", call);
  return valid;
}

static JSValue js_sys_timezone(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  if (argc < 1) return g_zone[0] ? JS_NewString(ctx, g_zone) : JS_NULL;
  char text[sizeof(g_zone)];
  jsvm_time_zone::Zone zone;
  if (!read_zone(ctx, "timezone(tz)", argv[0], text, zone)) return JS_EXCEPTION;
  return JS_NewBool(ctx, set_zone(text));
}

// The furthest from 1970 that a Date can be, either way.
static constexpr double kMaxDateMs = 8.64e15;

// Any zone, at any moment, with the board's own left alone and nothing written.
// Both arguments are there: the engine makes undefined of one that was left out.
static JSValue js_sys_utc_offset(JSContext *ctx, JSValueConst, int, JSValueConst *argv) {
  char text[sizeof(g_zone)];
  jsvm_time_zone::Zone zone;
  if (!read_zone(ctx, "utcOffset(tz, ms)", argv[0], text, zone)) return JS_EXCEPTION;
  double ms = NAN;
  if (JS_IsNumber(argv[1]) && JS_ToFloat64(ctx, &ms, argv[1])) return JS_EXCEPTION;
  if (!(fabs(ms) <= kMaxDateMs))
    return JS_ThrowTypeError(ctx, "utcOffset(tz, ms) needs a time in milliseconds since 1970");
  const int seconds = jsvm_time_zone::offset_at(zone, static_cast<int64_t>(floor(ms / 1000)));
  return JS_NewFloat64(ctx, seconds / 60.0);
}

void js_install_sys(JSContext *ctx) {
  load_zone();
  JSValue global = JS_GetGlobalObject(ctx);

  JSValue sys = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, sys, "heap", JS_NewCFunction(ctx, js_sys_heap, "heap", 0));
  JS_SetPropertyStr(ctx, sys, "gc", JS_NewCFunction(ctx, js_sys_gc, "gc", 0));
  JS_SetPropertyStr(ctx, sys, "battery", JS_NewCFunction(ctx, js_sys_battery, "battery", 0));
  JS_SetPropertyStr(ctx, sys, "uptime", JS_NewCFunction(ctx, js_sys_uptime, "uptime", 0));
  JS_SetPropertyStr(ctx, sys, "time", JS_NewCFunction(ctx, js_sys_time, "time", 0));
  JS_SetPropertyStr(ctx, sys, "timezone", JS_NewCFunction(ctx, js_sys_timezone, "timezone", 1));
  JS_SetPropertyStr(ctx, sys, "utcOffset", JS_NewCFunction(ctx, js_sys_utc_offset, "utcOffset", 2));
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
