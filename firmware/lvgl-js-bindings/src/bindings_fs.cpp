// bindings_fs.cpp — the `fs` global: file access for scripts.
//
// Operates on whatever filesystems the host registers with
// jsvm_set_filesystem(), so this module stays board-agnostic: it never names
// SD_MMC or FFat, only the fs::FS interface both implement.
//
// A path is on the SD card, or on the flash partition when no card was mounted
// at boot. A "flash:" prefix always means flash, e.g. fs.read("flash:/app.js").
// The choice is made once per call from what is mounted, never from whether the
// file is there, so a script reads a file back from where it wrote it.
//
// Reads block the UI task, which is fine for the config-and-log sized files
// this is meant for and bad for megabytes; hence kMaxRead.

#include "jsvm_internal.h"
#include "write_file.h"

#if JSVM_WITH_FS

static fs::FS *g_sd = nullptr;
static fs::FS *g_flash = nullptr;

// A script can exhaust PSRAM by reading a huge file; cap it well below the
// JS heap so a bad read fails cleanly instead of taking the VM down.
static const size_t kMaxRead = 256 * 1024;

void jsvm_set_filesystem(fs::FS *sd, fs::FS *flash) {
  g_sd = sd;
  g_flash = flash;
}

// Resolves "flash:/x" to the flash FS and everything else to the card.
// Returns null when the requested filesystem is not mounted.
static fs::FS *resolve(const char *path, const char **out_path) {
  static const char kFlashPrefix[] = "flash:";
  if (strncmp(path, kFlashPrefix, sizeof(kFlashPrefix) - 1) == 0) {
    *out_path = path + sizeof(kFlashPrefix) - 1;
    return g_flash;
  }
  *out_path = path;
  // Unprefixed paths prefer the card, but fall back to flash so a script
  // written against "/apps/x.js" works on a board with no card fitted.
  return g_sd ? g_sd : g_flash;
}

// Every entry point needs the same unwrap-and-resolve, so it lives here, and with it the
// question whether there is time left for it.
// Leaves a JS exception pending and returns false when it fails.
static bool arg_path(JSContext *ctx, JSValueConst v, fs::FS **out_fs,
                     const char **out_path, const char **out_cstr) {
  size_t len;
  const char *raw = JS_ToCStringLen(ctx, &len, v);
  if (!raw) return false;
  fs::FS *fs_ptr = resolve(raw, out_path);
  if (!fs_ptr) {
    JS_FreeCString(ctx, raw);
    JS_ThrowTypeError(ctx, "no filesystem mounted for that path");
    return false;
  }
  if (**out_path != '/') {
    JS_FreeCString(ctx, raw);
    JS_ThrowTypeError(ctx, "path must be absolute, e.g. \"/apps/clock.js\"");
    return false;
  }
  // Not left to the filesystem, which would go on with the file that the start of the path names.
  if (const char *why = jsvm_path_refusal(*out_path, len - (*out_path - raw))) {
    JS_FreeCString(ctx, raw);
    JS_ThrowTypeError(ctx, "%s", why);
    return false;
  }
  if (!jsvm_in_time(ctx)) {
    JS_FreeCString(ctx, raw);
    return false;
  }
  *out_fs = fs_ptr;
  *out_cstr = raw;  // caller frees
  return true;
}

// The same for a path that a file or a directory is to be put at.
static bool arg_target(JSContext *ctx, JSValueConst v, fs::FS **out_fs,
                       const char **out_path, const char **out_cstr) {
  if (!arg_path(ctx, v, out_fs, out_path, out_cstr)) return false;
  if (!jsvm_is_upload_name(*out_path)) return true;
  JS_FreeCString(ctx, *out_cstr);
  JS_ThrowTypeError(ctx, "names ending in .upload-new and .upload-over are the firmware's, which removes such files when it starts");
  return false;
}

static JSValue js_fs_read(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "read(path) needs a path");
  fs::FS *fs_ptr; const char *path; const char *raw;
  if (!arg_path(ctx, argv[0], &fs_ptr, &path, &raw)) return JS_EXCEPTION;

  File f = fs_ptr->open(path, FILE_READ);
  if (!f || f.isDirectory()) {
    if (f) f.close();
    JS_FreeCString(ctx, raw);
    return JS_NULL;
  }
  const size_t n = f.size();
  if (n > kMaxRead) {
    f.close();
    JS_FreeCString(ctx, raw);
    return JS_ThrowRangeError(ctx, "file larger than the %u byte read limit",
                              (unsigned)kMaxRead);
  }
  char *buf = static_cast<char *>(heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM));
  if (!buf) {
    f.close();
    JS_FreeCString(ctx, raw);
    return JS_ThrowOutOfMemory(ctx);
  }
  const size_t got = f.read(reinterpret_cast<uint8_t *>(buf), n);
  f.close();
  JS_FreeCString(ctx, raw);
  // A part of a text can be a text too, and an app would go on with it as if it were all.
  JSValue s = got == n ? JS_NewStringLen(ctx, buf, n) : JS_NULL;
  heap_caps_free(buf);
  return s;
}

// Shared by write() and append().
static JSValue fs_write_common(JSContext *ctx, int argc, JSValueConst *argv, bool append) {
  if (argc < 2) return JS_ThrowTypeError(ctx, "%s(path, text) needs a path and a text", append ? "append" : "write");
  fs::FS *fs_ptr; const char *path; const char *raw;
  if (!arg_target(ctx, argv[0], &fs_ptr, &path, &raw)) return JS_EXCEPTION;

  size_t len = 0;
  const char *data = JS_ToCStringLen(ctx, &len, argv[1]);
  if (!data) { JS_FreeCString(ctx, raw); return JS_EXCEPTION; }

  const bool ok = jsvm_write_file(*fs_ptr, path, data, len, append,
                                  fs_ptr == g_flash ? kJsvmFlashSector : kJsvmCardSector);
  JS_FreeCString(ctx, data);
  JS_FreeCString(ctx, raw);
  return JS_NewBool(ctx, ok);
}

static JSValue js_fs_write(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  return fs_write_common(ctx, argc, argv, false);
}

static JSValue js_fs_append(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  return fs_write_common(ctx, argc, argv, true);
}

static JSValue js_fs_size(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "size(path) needs a path");
  fs::FS *fs_ptr; const char *path; const char *raw;
  if (!arg_path(ctx, argv[0], &fs_ptr, &path, &raw)) return JS_EXCEPTION;
  File f = fs_ptr->open(path, FILE_READ);
  const JSValue size = f && !f.isDirectory() ? JS_NewInt64(ctx, f.size()) : JS_NULL;
  if (f) f.close();
  JS_FreeCString(ctx, raw);
  return size;
}

// Files only. FatFs would move a directory into one below itself, and nothing in it
// could be reached any more.
static JSValue js_fs_rename(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 2) return JS_ThrowTypeError(ctx, "rename(from, to) needs two paths");
  fs::FS *from_fs; const char *from; const char *from_raw;
  if (!arg_path(ctx, argv[0], &from_fs, &from, &from_raw)) return JS_EXCEPTION;
  fs::FS *to_fs; const char *to; const char *to_raw;
  if (!arg_target(ctx, argv[1], &to_fs, &to, &to_raw)) {
    JS_FreeCString(ctx, from_raw);
    return JS_EXCEPTION;
  }
  bool ok = false;
  if (from_fs == to_fs) {
    File f = from_fs->open(from, FILE_READ);
    const bool is_file = f && !f.isDirectory();
    if (f) f.close();
    ok = is_file && from_fs->rename(from, to);
  }
  JS_FreeCString(ctx, to_raw);
  JS_FreeCString(ctx, from_raw);
  return JS_NewBool(ctx, ok);
}

static JSValue js_fs_exists(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "exists(path) needs a path");
  fs::FS *fs_ptr; const char *path; const char *raw;
  if (!arg_path(ctx, argv[0], &fs_ptr, &path, &raw)) return JS_EXCEPTION;
  const bool ok = jsvm_may_exist(*fs_ptr, path);
  JS_FreeCString(ctx, raw);
  return JS_NewBool(ctx, ok);
}

static JSValue js_fs_remove(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "remove(path) needs a path");
  fs::FS *fs_ptr; const char *path; const char *raw;
  if (!arg_path(ctx, argv[0], &fs_ptr, &path, &raw)) return JS_EXCEPTION;
  const bool ok = fs_ptr->remove(path);
  JS_FreeCString(ctx, raw);
  return JS_NewBool(ctx, ok);
}

static JSValue js_fs_mkdir(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "mkdir(path) needs a path");
  fs::FS *fs_ptr; const char *path; const char *raw;
  if (!arg_target(ctx, argv[0], &fs_ptr, &path, &raw)) return JS_EXCEPTION;
  const bool ok = fs_ptr->mkdir(path);
  JS_FreeCString(ctx, raw);
  return JS_NewBool(ctx, ok);
}

// Returns bare names, not paths, so a script can filter by extension and then
// rejoin. Directories are included; use fs.isDir() to tell them apart.
static JSValue js_fs_list(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "list(dir) needs a path");
  fs::FS *fs_ptr; const char *path; const char *raw;
  if (!arg_path(ctx, argv[0], &fs_ptr, &path, &raw)) return JS_EXCEPTION;

  File dir = fs_ptr->open(path);
  if (!dir || !dir.isDirectory()) {
    if (dir) dir.close();
    JS_FreeCString(ctx, raw);
    return JS_NULL;
  }
  JSValue arr = JS_NewArray(ctx);
  uint32_t i = 0;
  for (File e = dir.openNextFile(); e; e = dir.openNextFile()) {
    const char *full = e.name();
    // Some FS implementations return a full path, others a bare name; the
    // script wants the leaf either way.
    const char *slash = strrchr(full, '/');
    JS_SetPropertyUint32(ctx, arr, i++, JS_NewString(ctx, slash ? slash + 1 : full));
    e.close();
  }
  dir.close();
  JS_FreeCString(ctx, raw);
  return jsvm_filled(ctx, arr);
}

static JSValue js_fs_is_dir(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "isDir(path) needs a path");
  fs::FS *fs_ptr; const char *path; const char *raw;
  if (!arg_path(ctx, argv[0], &fs_ptr, &path, &raw)) return JS_EXCEPTION;
  File f = fs_ptr->open(path);
  const bool ok = f && f.isDirectory();
  if (f) f.close();
  JS_FreeCString(ctx, raw);
  return JS_NewBool(ctx, ok);
}

// True when unprefixed paths will reach *some* storage, so a script can
// degrade gracefully rather than throwing on every call.
static JSValue js_fs_available(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  return JS_NewBool(ctx, g_sd != nullptr || g_flash != nullptr);
}

void js_install_fs(JSContext *ctx) {
  JSValue global = JS_GetGlobalObject(ctx);

  JSValue o = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, o, "read", JS_NewCFunction(ctx, js_fs_read, "read", 1));
  JS_SetPropertyStr(ctx, o, "write", JS_NewCFunction(ctx, js_fs_write, "write", 2));
  JS_SetPropertyStr(ctx, o, "append", JS_NewCFunction(ctx, js_fs_append, "append", 2));
  JS_SetPropertyStr(ctx, o, "size", JS_NewCFunction(ctx, js_fs_size, "size", 1));
  JS_SetPropertyStr(ctx, o, "rename", JS_NewCFunction(ctx, js_fs_rename, "rename", 2));
  JS_SetPropertyStr(ctx, o, "exists", JS_NewCFunction(ctx, js_fs_exists, "exists", 1));
  JS_SetPropertyStr(ctx, o, "remove", JS_NewCFunction(ctx, js_fs_remove, "remove", 1));
  JS_SetPropertyStr(ctx, o, "mkdir", JS_NewCFunction(ctx, js_fs_mkdir, "mkdir", 1));
  JS_SetPropertyStr(ctx, o, "list", JS_NewCFunction(ctx, js_fs_list, "list", 1));
  JS_SetPropertyStr(ctx, o, "isDir", JS_NewCFunction(ctx, js_fs_is_dir, "isDir", 1));
  JS_SetPropertyStr(ctx, o, "available", JS_NewCFunction(ctx, js_fs_available, "available", 0));
  JS_SetPropertyStr(ctx, global, "fs", o);

  JS_FreeValue(ctx, global);
}

#endif  // JSVM_WITH_FS
