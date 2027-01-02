// script_call_watch.cpp — whether the layer starts script only inside a JsvmScriptCall.
//
// Script outside of one has no time, and a script that never returns there hangs the board.
// The linker sends each call from outside the engine to these functions first (--wrap in
// CMakeLists.txt), so a place without one fails its suite whatever the script does there.
//
// These are the functions of the engine that the layer uses and that can run script. A
// conversion runs it for an object only. Setting a property does through a setter on
// Object.prototype, which takes a script that has run.
//
// The functions that read a name given as text are counted beside that, since what such a read
// costs shows in nothing that a script or the allocator sees.

#include <stdio.h>

#include "host_harness.h"
#include "jsvm_internal.h"

static int g_outside = 0;
static bool g_script_ran = false;  // in the context there is now
static size_t g_names = 0;

int host_calls_outside() {
  const int n = g_outside;
  g_outside = 0;
  return n;
}

size_t host_names_looked_for() { return g_names; }

static void starts_script(const char *what) {
  if (jsvm_in_script_call()) return;
  g_outside++;
  printf("[host] %s runs script outside of a JsvmScriptCall\n", what);
}

static void converts(const char *what, JSValueConst v) {
  if (JS_IsObject(v)) starts_script(what);
}

// The tests put functions of their own on the global object.
static void sets(const char *what, JSContext *ctx, JSValueConst obj) {
  JSValue global = JS_GetGlobalObject(ctx);
  if (g_script_ran && JS_VALUE_GET_PTR(obj) != JS_VALUE_GET_PTR(global)) starts_script(what);
  JS_FreeValue(ctx, global);
}

extern "C" {

JSContext *__real_JS_NewContext(JSRuntime *);
JSContext *__wrap_JS_NewContext(JSRuntime *rt) {
  g_script_ran = false;
  // An atom that the layer does not let go is no leak to ASan, because the engine frees
  // those that are left with the runtime. This has it name them, and anything else that is
  // still held then, and abort.
  JS_SetDumpFlags(rt, JS_ABORT_ON_LEAKS);
  return __real_JS_NewContext(rt);
}

JSValue __real_JS_Eval(JSContext *, const char *, size_t, const char *, int);
JSValue __wrap_JS_Eval(JSContext *ctx, const char *src, size_t len, const char *name, int flags) {
  starts_script("JS_Eval()");
  g_script_ran = true;
  return __real_JS_Eval(ctx, src, len, name, flags);
}

JSValue __real_JS_Call(JSContext *, JSValueConst, JSValueConst, int, JSValueConst *);
JSValue __wrap_JS_Call(JSContext *ctx, JSValueConst fn, JSValueConst self, int argc, JSValueConst *argv) {
  starts_script("JS_Call()");
  return __real_JS_Call(ctx, fn, self, argc, argv);
}

int __real_JS_ExecutePendingJob(JSRuntime *, JSContext **);
int __wrap_JS_ExecutePendingJob(JSRuntime *rt, JSContext **ctx) {
  starts_script("JS_ExecutePendingJob()");
  return __real_JS_ExecutePendingJob(rt, ctx);
}

JSValue __real_JS_GetProperty(JSContext *, JSValueConst, JSAtom);
JSValue __wrap_JS_GetProperty(JSContext *ctx, JSValueConst obj, JSAtom key) {
  starts_script("JS_GetProperty()");
  return __real_JS_GetProperty(ctx, obj, key);
}

JSValue __real_JS_GetPropertyStr(JSContext *, JSValueConst, const char *);
JSValue __wrap_JS_GetPropertyStr(JSContext *ctx, JSValueConst obj, const char *key) {
  starts_script("JS_GetPropertyStr()");
  g_names++;
  return __real_JS_GetPropertyStr(ctx, obj, key);
}

JSAtom __real_JS_NewAtom(JSContext *, const char *);
JSAtom __wrap_JS_NewAtom(JSContext *ctx, const char *name) {
  g_names++;
  return __real_JS_NewAtom(ctx, name);
}

JSAtom __real_JS_NewAtomLen(JSContext *, const char *, size_t);
JSAtom __wrap_JS_NewAtomLen(JSContext *ctx, const char *name, size_t len) {
  g_names++;
  return __real_JS_NewAtomLen(ctx, name, len);
}

JSValue __real_JS_GetPropertyUint32(JSContext *, JSValueConst, uint32_t);
JSValue __wrap_JS_GetPropertyUint32(JSContext *ctx, JSValueConst obj, uint32_t i) {
  starts_script("JS_GetPropertyUint32()");
  return __real_JS_GetPropertyUint32(ctx, obj, i);
}

int __real_JS_SetPropertyStr(JSContext *, JSValueConst, const char *, JSValue);
int __wrap_JS_SetPropertyStr(JSContext *ctx, JSValueConst obj, const char *key, JSValue v) {
  sets("JS_SetPropertyStr()", ctx, obj);
  return __real_JS_SetPropertyStr(ctx, obj, key, v);
}

int __real_JS_SetPropertyUint32(JSContext *, JSValueConst, uint32_t, JSValue);
int __wrap_JS_SetPropertyUint32(JSContext *ctx, JSValueConst obj, uint32_t i, JSValue v) {
  sets("JS_SetPropertyUint32()", ctx, obj);
  return __real_JS_SetPropertyUint32(ctx, obj, i, v);
}

const char *__real_JS_ToCStringLen2(JSContext *, size_t *, JSValueConst, bool);
const char *__wrap_JS_ToCStringLen2(JSContext *ctx, size_t *len, JSValueConst v, bool cesu8) {
  converts("JS_ToCString()", v);
  return __real_JS_ToCStringLen2(ctx, len, v, cesu8);
}

int __real_JS_ToInt32(JSContext *, int32_t *, JSValueConst);
int __wrap_JS_ToInt32(JSContext *ctx, int32_t *out, JSValueConst v) {
  converts("JS_ToInt32()", v);
  return __real_JS_ToInt32(ctx, out, v);
}

int __real_JS_ToInt64(JSContext *, int64_t *, JSValueConst);
int __wrap_JS_ToInt64(JSContext *ctx, int64_t *out, JSValueConst v) {
  converts("JS_ToInt64()", v);
  return __real_JS_ToInt64(ctx, out, v);
}

int __real_JS_ToFloat64(JSContext *, double *, JSValueConst);
int __wrap_JS_ToFloat64(JSContext *ctx, double *out, JSValueConst v) {
  converts("JS_ToFloat64()", v);
  return __real_JS_ToFloat64(ctx, out, v);
}

}  // extern "C"
