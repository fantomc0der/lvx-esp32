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

#include "fat_path.h"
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
// question whether there is time left for it. read(), read_target() and follow() leave a JS
// exception pending when they return false.
class PathArg {
 public:
  explicit PathArg(JSContext *ctx) : ctx_(ctx) {}
  PathArg(const PathArg &) = delete;
  ~PathArg() { js_free(ctx_, text_); }

  bool read(JSValueConst v) {
    size_t len;
    const char *raw = JS_ToCStringLen(ctx_, &len, v);
    if (!raw) return false;
    const bool ok = take(raw, len);
    JS_FreeCString(ctx_, raw);
    return ok && jsvm_in_time(ctx_);
  }

  // The same for a path that a file or a directory is to be put at.
  bool read_target(JSValueConst v) {
    if (!read(v)) return false;
    if (!jsvm_is_upload_name(text_)) return true;
    JS_ThrowTypeError(ctx_, "names ending in .upload-new and .upload-over are the firmware's, which removes such files when it starts");
    return false;
  }

  // Looks the path up, for leads(). Only once everything is converted, since a conversion can
  // change what is there.
  bool follow() {
    bool in_time = true;
    leads_ = jsvm_follow_path(*fs_, text_, folder_, [&] { return in_time = jsvm_in_time(ctx_); });
    return in_time;
  }
  JsvmPath leads() const { return leads_; }

  fs::FS &fs() const { return *fs_; }
  const char *text() const { return text_; }  // without the slashes at its end
  bool folder() const { return folder_; }     // it had one

 private:
  bool take(const char *raw, size_t len) {
    const char *path;
    fs_ = resolve(raw, &path);
    len -= path - raw;
    const char *why = !fs_ ? "no filesystem mounted for that path"
                    : *path != '/' ? "path must be absolute, e.g. \"/apps/clock.js\""
                    // Not left to the filesystem, which would go on with the file that the start
                    // of the path names.
                    : jsvm_path_refusal(path, len);
    if (why) {
      JS_ThrowTypeError(ctx_, "%s", why);
      return false;
    }
    const size_t kept = jsvm_path_length(path, len);
    folder_ = kept < len && kept > 1;
    text_ = js_strndup(ctx_, path, kept);
    return text_ != nullptr;
  }

  JSContext *ctx_;
  fs::FS *fs_ = nullptr;
  char *text_ = nullptr;
  bool folder_ = false;
  JsvmPath leads_ = JsvmPath::kUnknown;
};

static JSValue js_fs_read(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "read(path) needs a path");
  PathArg path(ctx);
  if (!path.read(argv[0]) || !path.follow()) return JS_EXCEPTION;
  if (path.leads() != JsvmPath::kNamed) return JS_NULL;

  File f = path.fs().open(path.text(), FILE_READ);
  if (!f || f.isDirectory()) {
    if (f) f.close();
    return JS_NULL;
  }
  const size_t n = f.size();
  if (n > kMaxRead) {
    f.close();
    return JS_ThrowRangeError(ctx, "file larger than the %u byte read limit",
                              (unsigned)kMaxRead);
  }
  char *buf = static_cast<char *>(heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM));
  if (!buf) {
    f.close();
    return JS_ThrowOutOfMemory(ctx);
  }
  const size_t got = f.read(reinterpret_cast<uint8_t *>(buf), n);
  f.close();
  // A part of a text can be a text too, and an app would go on with it as if it were all.
  JSValue s = got == n ? JS_NewStringLen(ctx, buf, n) : JS_NULL;
  heap_caps_free(buf);
  return s;
}

// Shared by write() and append().
static JSValue fs_write_common(JSContext *ctx, int argc, JSValueConst *argv, bool append) {
  if (argc < 2) return JS_ThrowTypeError(ctx, "%s(path, text) needs a path and a text", append ? "append" : "write");
  PathArg path(ctx);
  if (!path.read_target(argv[0])) return JS_EXCEPTION;

  size_t len = 0;
  const char *data = JS_ToCStringLen(ctx, &len, argv[1]);
  if (!data) return JS_EXCEPTION;

  JSValue result = JS_EXCEPTION;
  if (path.follow()) {
    if (path.leads() == JsvmPath::kTaken && !path.folder()) JS_ThrowTypeError(ctx, "%s", kJsvmNameTaken);
    else result = JS_NewBool(ctx, path.leads() == JsvmPath::kNamed && !path.folder() &&
                                  jsvm_write_file(path.fs(), path.text(), data, len, append,
                                                  &path.fs() == g_flash ? kJsvmFlashSector : kJsvmCardSector));
  }
  JS_FreeCString(ctx, data);
  return result;
}

static JSValue js_fs_write(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  return fs_write_common(ctx, argc, argv, false);
}

static JSValue js_fs_append(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  return fs_write_common(ctx, argc, argv, true);
}

static JSValue js_fs_size(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "size(path) needs a path");
  PathArg path(ctx);
  if (!path.read(argv[0]) || !path.follow()) return JS_EXCEPTION;
  if (path.leads() != JsvmPath::kNamed) return JS_NULL;
  File f = path.fs().open(path.text(), FILE_READ);
  const JSValue size = f && !f.isDirectory() ? JS_NewInt64(ctx, f.size()) : JS_NULL;
  if (f) f.close();
  return size;
}

// Files only. FatFs would move a directory into one below itself, and nothing in it
// could be reached any more.
static JSValue js_fs_rename(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 2) return JS_ThrowTypeError(ctx, "rename(from, to) needs two paths");
  PathArg from(ctx), to(ctx);
  if (!from.read(argv[0]) || !to.read_target(argv[1]) || !from.follow() || !to.follow()) return JS_EXCEPTION;
  const bool taken = to.leads() == JsvmPath::kTaken;
  bool ok = false;
  if (&from.fs() == &to.fs() && from.leads() == JsvmPath::kNamed && (to.leads() == JsvmPath::kNamed || taken) && !to.folder()) {
    File f = from.fs().open(from.text(), FILE_READ);
    const bool is_file = f && !f.isDirectory();
    if (f) f.close();
    // One that is taken is left to the filesystem, which replaces nothing: it can be this very
    // file that has the short name, and is to get or lose an accent.
    ok = is_file && from.fs().rename(from.text(), to.text());
  }
  if (!ok && taken && !to.folder()) return JS_ThrowTypeError(ctx, "%s", kJsvmNameTaken);
  return JS_NewBool(ctx, ok);
}

static JSValue js_fs_exists(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "exists(path) needs a path");
  PathArg path(ctx);
  if (!path.read(argv[0]) || !path.follow()) return JS_EXCEPTION;
  return JS_NewBool(ctx, path.leads() == JsvmPath::kUnknown ||
                         (path.leads() == JsvmPath::kNamed && jsvm_may_exist(path.fs(), path.text())));
}

static JSValue js_fs_remove(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "remove(path) needs a path");
  PathArg path(ctx);
  if (!path.read(argv[0]) || !path.follow()) return JS_EXCEPTION;
  return JS_NewBool(ctx, path.leads() == JsvmPath::kNamed && path.fs().remove(path.text()));
}

static JSValue js_fs_mkdir(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "mkdir(path) needs a path");
  PathArg path(ctx);
  if (!path.read_target(argv[0]) || !path.follow()) return JS_EXCEPTION;
  if (path.leads() == JsvmPath::kTaken) return JS_ThrowTypeError(ctx, "%s", kJsvmNameTaken);
  return JS_NewBool(ctx, path.leads() == JsvmPath::kNamed && path.fs().mkdir(path.text()));
}

// Returns bare names, not paths, so a script can filter by extension and then
// rejoin. Directories are included; use fs.isDir() to tell them apart.
static JSValue js_fs_list(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "list(dir) needs a path");
  PathArg path(ctx);
  if (!path.read(argv[0]) || !path.follow()) return JS_EXCEPTION;
  if (path.leads() != JsvmPath::kNamed) return JS_NULL;

  File dir = path.fs().open(path.text());
  if (!dir || !dir.isDirectory()) {
    if (dir) dir.close();
    return JS_NULL;
  }
  JSValue arr = JS_NewArray(ctx);
  uint32_t i = 0;
  for (File e = dir.openNextFile(); e; e = dir.openNextFile()) {
    jsvm_feed_watchdog();  // each is looked up by its name, which takes longer the more there are
    const char *full = e.name();
    // Some FS implementations return a full path, others a bare name; the
    // script wants the leaf either way.
    const char *slash = strrchr(full, '/');
    JS_SetPropertyUint32(ctx, arr, i++, JS_NewString(ctx, slash ? slash + 1 : full));
    e.close();
  }
  dir.close();
  return jsvm_filled(ctx, arr);
}

static JSValue js_fs_is_dir(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "isDir(path) needs a path");
  PathArg path(ctx);
  if (!path.read(argv[0]) || !path.follow()) return JS_EXCEPTION;
  if (path.leads() != JsvmPath::kNamed) return JS_FALSE;
  File f = path.fs().open(path.text());
  const bool ok = f && f.isDirectory();
  if (f) f.close();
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
