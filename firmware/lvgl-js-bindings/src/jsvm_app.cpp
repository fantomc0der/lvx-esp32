// jsvm_app.cpp — the app supervisor: where scripts come from, how you get back
// out of one, and what the serial port does.
//
// This is policy rather than hardware. Which file boots, what happens when it
// throws, what the corner button offers, how a script arrives over serial: none
// of it depends on the panel it runs on, so it lives here instead of being
// copied into every board sketch and drifting between them.
//
// The board's half of the deal is the hardware: bring up the display, touch and
// LVGL, mount storage, then call jsvm_app_begin() and jsvm_app_service().
//
// Two rules shape everything below.
//
// An app switch is always queued and performed from jsvm_app_service(), never
// where it was asked for (see jsvm_app_request). LVGL event dispatch, the serial
// REPL and the promise queue can all ask for one, and none of them survives
// having the context torn down underneath it.
//
// There is no way to end up staring at a dead panel. A missing or throwing app
// falls back to the launcher, and a broken launcher falls back to a screen built
// into the firmware. An app that hangs is ended by the core and counts as broken
// from then on, whether that was while it started or an hour later. One that takes the
// whole board down is left out by the boot that follows. None of this goes back to a
// script that failed, or touches a pin: the next boot tries it once more, and that is
// over in kJsvmCallBudgetMs or with one more crash.

#include <Arduino.h>
#include <FS.h>
#include <esp_heap_caps.h>
#include <lvgl.h>

#include <algorithm>
#include <utility>

#include "fat_path.h"
#include "js_bindings.h"
#include "tree_dump.h"
#include "virtual_touch.h"
#include "write_file.h"

// The script run when nothing else loads. Doubles as a minimal self-test:
// it builds widgets, wires a click handler and logs, so a working fallback
// screen proves the JS stack end to end.
static const char kFallbackScript[] = R"js(
const scr = lv.screen().set({ bg: "#1A1022" });
lv.label(scr, { align: "top-mid", y: 12, font: 20, color: "#FFFFFF", text: "app.js did not start" });
lv.label(scr, { align: "center", y: -4, font: 14, color: "#C0B0D0",
                text: "put a working app.js on the SD card,\nthen long-press the board's button to reload" });
let taps = 0;
const btn = lv.button(scr, { w: 130, h: 34, align: "bottom-mid", y: -10, text: "tap me" });
btn.on("click", () => btn.set({ text: "taps: " + (++taps) }));
console.log("[fallback] bindings alive, quickjs", sys.info().quickjs);
)js";

static JsvmAppConfig g_cfg;
static char g_current_app[kJsvmMaxAppPath + 1] = "";
static char g_next_app[kJsvmMaxAppPath + 1] = "";

// ---------------------------------------------------------------- script loading

// The same limit fs.read() enforces, for the same reason: past a certain size
// a file is not a script, and the alternative to a cap is an allocation big
// enough to fail. Without it a large file on the card arrived as "not found",
// which points at the wrong problem entirely.
static const size_t kMaxScript = 256 * 1024;

// Reads a whole file into a PSRAM buffer (caller frees), with a NUL behind it that *len
// does not count. nullptr on any miss —
// silently for a file that simply isn't there, since the caller tries more than
// one filesystem, but with a line of its own for a file that is there and
// cannot be loaded, and *there set.
static char *readAll(fs::FS &fs, const char *path, size_t *len, bool *there) {
  const size_t typed = strlen(path);
  if (jsvm_path_length(path, typed) < typed || jsvm_follow_path(fs, path, false) != JsvmPath::kNamed) return nullptr;
  File f = fs.open(path, FILE_READ);
  if (!f || f.isDirectory()) return nullptr;
  *there = true;
  const size_t n = f.size();
  if (n > kMaxScript) {
    Serial.printf("[app] %s is %u bytes, past the %u byte script limit\n", path, (unsigned)n,
                  (unsigned)kMaxScript);
    f.close();
    return nullptr;
  }
  char *buf = static_cast<char *>(heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM));
  if (!buf) {
    Serial.printf("[app] %s: no PSRAM for %u bytes (largest free block %u)\n", path,
                  (unsigned)(n + 1), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    f.close();
    return nullptr;
  }
  const size_t got = f.read(reinterpret_cast<uint8_t *>(buf), n);
  f.close();
  // A part of a script can be a script too, and would run as if it were all of it.
  if (got != n) {
    Serial.printf("[app] %s: only %u of its %u bytes could be read\n", path, (unsigned)got, (unsigned)n);
    heap_caps_free(buf);
    return nullptr;
  }
  buf[n] = '\0';
  *len = n;
  return buf;
}

// "flash:/x" reads the flash filesystem explicitly. Any other path prefers the
// card and falls back to flash, so the same script paths work whether or not a
// card is fitted.
static char *loadScript(const char *path, size_t *len, bool *there) {
  if (strncmp(path, "flash:", 6) == 0) {
    return g_cfg.flash ? readAll(*g_cfg.flash, path + 6, len, there) : nullptr;
  }
  char *src = g_cfg.sd ? readAll(*g_cfg.sd, path, len, there) : nullptr;
  if (!src && g_cfg.flash) src = readAll(*g_cfg.flash, path, len, there);
  return src;
}

// Same convention for the host commands that touch storage directly.
static fs::FS *resolveFs(const char *path, const char **out_path) {
  if (strncmp(path, "flash:", 6) == 0) {
    *out_path = path + 6;
    return g_cfg.flash;
  }
  *out_path = path;
  return g_cfg.sd ? g_cfg.sd : g_cfg.flash;
}

bool jsvm_app_request(const char *path) {
  // Refuse rather than truncate. A truncated path is a request for a file
  // nobody asked for, and it comes back as "not found" against a path the user
  // typed correctly. jsvm_set_pinned_app() answers the same question the same
  // way.
  if (strlen(path) >= sizeof(g_next_app)) {
    Serial.printf("[app] path too long (max %u): %s\n", (unsigned)(sizeof(g_next_app) - 1), path);
    return false;
  }
  strcpy(g_next_app, path);
  return true;
}

const char *jsvm_app_current() { return g_current_app[0] ? g_current_app : nullptr; }

// ---------------------------------------------------------------- corner button

// One slot in the bottom-right corner, and at most one control in it. What
// belongs there is derived from where you are and what the running app needs,
// never set by whoever caused the change, because a script can pin itself or
// discover it has no network at any moment.
enum CornerButton {
  kCornerNone,
  kCornerHome,  // to the launcher
  kCornerBack,  // to the pinned app, from a detour away from it
  kCornerWifi,  // to network setup
};

static lv_obj_t *g_corner_btn = nullptr;
static lv_obj_t *g_corner_icon = nullptr;
static CornerButton g_corner = kCornerNone;  // createCornerButton() starts it hidden

// The script a user pinned, or null. Without the sys module there is no pinning,
// so the corner is always a plain way home.
static const char *pinnedApp() {
#if JSVM_WITH_SYS
  return jsvm_pinned_app();
#else
  return nullptr;
#endif
}

// Where leaving the current app goes. Normally the launcher; on a pinned board
// the pinned app, since a pin says the launcher is not part of the product and
// the appliance is what you expect to come back to.
static const char *cornerBackTarget() {
  const char *pinned = pinnedApp();
  return pinned ? pinned : g_cfg.launcher;
}

// Cheap enough to call every service pass, which is what keeps the corner right
// without anything having to remember to update it.
static void updateCornerButton() {
  if (!g_corner_btn) return;

  CornerButton want;
#if JSVM_WITH_WIFI
  const bool wifi_wanted = g_cfg.wifi_app && jsvm_network_setup_needed() &&
                           strcmp(g_current_app, g_cfg.wifi_app) != 0;
#else
  const bool wifi_wanted = false;
#endif
  if (wifi_wanted) {
    // Setup outranks navigation. An app with no network to talk to is stuck at
    // something the user can fix in two taps, and on a pinned board this is the
    // only visible route to fixing it — the corner would otherwise be empty and
    // a button long-press is not something anyone discovers. Not offered inside
    // the Wi-Fi app itself, which is already the destination.
    want = kCornerWifi;
  } else if (strcmp(g_current_app, cornerBackTarget()) == 0) {
    // Nothing to offer while you are already where the button would take you:
    // an escape hatch you are not meant to use is a stray control on the UI.
    want = kCornerNone;
  } else {
    want = pinnedApp() ? kCornerBack : kCornerHome;
  }

  if (want == g_corner) return;
  g_corner = want;
  if (want == kCornerNone) {
    lv_obj_add_flag(g_corner_btn, LV_OBJ_FLAG_HIDDEN);
    return;
  }
  lv_label_set_text(g_corner_icon, want == kCornerWifi ? LV_SYMBOL_WIFI
                                 : want == kCornerBack ? LV_SYMBOL_LEFT
                                                       : LV_SYMBOL_HOME);
  lv_obj_remove_flag(g_corner_btn, LV_OBJ_FLAG_HIDDEN);
}

// Tapping only queues the switch; see jsvm_app_request(). Reading g_corner
// rather than recomputing keeps the tap honest: you get the button you saw.
static void cornerClicked(lv_event_t *) {
  jsvm_app_request(g_corner == kCornerWifi ? g_cfg.wifi_app : cornerBackTarget());
}

// Drawn once and owned by the firmware. It lives on LVGL's top layer rather
// than the active screen, so jsvm_stop()'s lv_obj_clean() cannot delete it and
// no script can reach it — every app gets an escape hatch it is incapable of
// breaking.
static void createCornerButton() {
  g_corner_btn = lv_button_create(lv_layer_top());
  lv_obj_set_size(g_corner_btn, 34, 34);
  lv_obj_align(g_corner_btn, LV_ALIGN_BOTTOM_RIGHT, -3, -3);
  lv_obj_set_style_radius(g_corner_btn, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(g_corner_btn, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(g_corner_btn, LV_OPA_60, 0);
  lv_obj_set_style_border_color(g_corner_btn, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_border_width(g_corner_btn, 1, 0);
  lv_obj_set_style_border_opa(g_corner_btn, LV_OPA_50, 0);
  lv_obj_set_style_shadow_width(g_corner_btn, 0, 0);
  lv_obj_add_event_cb(g_corner_btn, cornerClicked, LV_EVENT_CLICKED, nullptr);

  g_corner_icon = lv_label_create(g_corner_btn);
  lv_label_set_text(g_corner_icon, LV_SYMBOL_HOME);
  lv_obj_center(g_corner_icon);
  lv_obj_add_flag(g_corner_btn, LV_OBJ_FLAG_HIDDEN);
}

// ---------------------------------------------------------------- notice

// Why the script that was up is not any more, over whatever is there now. On the
// top layer for the same reason as the corner button, and it takes no touch.
static lv_obj_t *g_notice = nullptr;
static uint32_t g_notice_since = 0;
static constexpr uint32_t kNoticeMs = 10000;

static void createNotice() {
  g_notice = lv_label_create(lv_layer_top());
  lv_obj_set_width(g_notice, lv_pct(100));
  lv_obj_set_style_bg_color(g_notice, lv_color_hex(0x8B1A1A), 0);
  lv_obj_set_style_bg_opa(g_notice, LV_OPA_COVER, 0);
  lv_obj_set_style_text_color(g_notice, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_pad_all(g_notice, 6, 0);
  lv_obj_add_flag(g_notice, LV_OBJ_FLAG_HIDDEN);
}

static void showNotice(const char *path, const char *why) {
  lv_label_set_text_fmt(g_notice, "%s %s", path[0] ? path : "the built-in screen", why);
  lv_obj_remove_flag(g_notice, LV_OBJ_FLAG_HIDDEN);
  g_notice_since = millis();
}

static void showEnded(const char *path) {
  char why[48];
  snprintf(why, sizeof(why), "was ended: it did not return for %u s", (unsigned)(kJsvmCallBudgetMs / 1000));
  showNotice(path, why);
}

static void updateNotice() {
  if (!lv_obj_has_flag(g_notice, LV_OBJ_FLAG_HIDDEN) && millis() - g_notice_since >= kNoticeMs)
    lv_obj_add_flag(g_notice, LV_OBJ_FLAG_HIDDEN);
}

// ---------------------------------------------------------------- running apps

// Every script starts here, whatever asked for it, so every script starts at the
// board's backlight level and not at the one the last script left. It is set
// before the script runs so that a level the script sets itself stands. A
// script that dims the panel and then throws is why the built-in screen has to
// come this way too.
static bool startScript(const char *src, size_t len, const char *name) {
  jsvm_touch_stop("the script it was for is gone");
  jsvm_set_backlight(g_cfg.backlight);
  return jsvm_start(src, len, name);
}

static void runApp(const char *path);

static const char kHung[] = "a call did not return";

static void sayFailure(const char *failure, const char *path, const char *next) {
  Serial.printf("[app] %s while %s ran, %s\n", failure, path[0] ? path : "the built-in screen", next);
}

// What comes after a script that failed: the launcher, or the built-in screen if that
// is what failed. `failure` says how, or is null if it did not start for a reason that
// serial has already. The same rule after a restart as without one, and it never leads
// back to the script that failed.
static void runInsteadOf(const char *path, const char *failure) {
  // All that can have been asked for by now is the launcher, with the button. That
  // comes anyway, or is what failed.
  g_next_app[0] = '\0';
  const bool to_launcher = strcmp(path, g_cfg.launcher) != 0;
  if (failure) sayFailure(failure, path, to_launcher ? "opening the launcher" : "using the built-in screen");
  if (to_launcher) {
    if (!failure) Serial.println("[app] falling back to the launcher");
    runApp(g_cfg.launcher);
    return;
  }
  jsvm_stop();
  if (!failure) Serial.println("[app] no launcher, using the built-in screen");
  startScript(kFallbackScript, sizeof(kFallbackScript) - 1, "built-in fallback");
  g_current_app[0] = '\0';
  updateCornerButton();
}

// Starts an app. A missing or throwing app, or one that hangs, falls back to the
// launcher, and a broken launcher falls back to the built-in screen. Recursion is
// bounded at one level: the retry always targets the launcher, which takes the
// built-in branch if it fails.
static void runApp(const char *path) {
  jsvm_stop();

  size_t len = 0;
  bool there = false;
  char *src = loadScript(path, &len, &there);
  bool ok = false;
  if (src) {
    Serial.printf("[app] running %s\n", path);
    ok = startScript(src, len, path);
    heap_caps_free(src);
  } else if (!there) {
    Serial.printf("[app] %s not found\n", path);
  }
  if (!ok) {
    const bool ended = jsvm_script_ended();
    if (ended) showEnded(path);
    runInsteadOf(path, ended ? kHung : nullptr);
    return;
  }

  strncpy(g_current_app, path, sizeof(g_current_app) - 1);
  g_current_app[sizeof(g_current_app) - 1] = '\0';
  updateCornerButton();
}

// Replaces the running script after the core has ended it. Not by itself: a loop that
// ran once will run again, and on a launcher that would leave no way to anywhere else.
// Another app that somebody asked for while it hung comes first.
static void leaveEnded() {
  showEnded(g_current_app);
  if (g_next_app[0] && strcmp(g_next_app, g_cfg.launcher) != 0) return;
  runInsteadOf(g_current_app, kHung);
}

// ---------------------------------------------------------------- serial

static bool isFirmwares(const char *path) {
  if (!jsvm_is_upload_name(path)) return false;
  Serial.println("[fs] names ending in .upload-new and .upload-over are the firmware's");
  return true;
}

// What a line on serial has in front of a path, to say which filesystem it is on.
static const char *prefixOf(const fs::FS *fs) { return fs == g_cfg.flash ? "flash:" : ""; }

// A path that came over serial, looked up as the fs bindings do it: `rm` must not delete a
// file that nobody named.
struct TypedPath {
  fs::FS *fs = nullptr;  // null, with the reason said, for one that the filesystem would cut
  String text;           // without the prefix and the slashes at its end
  bool folder = false;   // it had some
  JsvmPath leads = JsvmPath::kNothing;

  explicit TypedPath(const String &path, size_t most = kJsvmMaxPath) {
    const char *p;
    fs::FS *on = resolveFs(path.c_str(), &p);
    if (!on) return;
    const size_t len = path.length() - (p - path.c_str()), kept = jsvm_path_length(p, len);
    if (const char *why = jsvm_path_refusal(p, len, most)) {
      Serial.printf("[fs] %s\n", why);
      return;
    }
    fs = on;
    text = p;
    text.remove(kept);
    folder = kept < len && kept > 1;
    leads = jsvm_follow_path(*fs, text.c_str(), folder);
  }
  bool named() const { return fs && leads == JsvmPath::kNamed; }
};

static bool writeScript(const String &path, const String &text) {
  const TypedPath to(path, kJsvmMaxUploadPath);
  fs::FS *dest = to.fs;
  const char *p = to.text.c_str();
  if (!dest) return false;

  if (!*p) return false;  // "flash:" with nothing after it leaves p empty
  if (isFirmwares(p)) return false;
  // Before a folder is made for it.
  if (to.folder || !to.named()) {
    Serial.printf("[fs] %s\n", to.folder ? "path ends in a slash, and only that of a folder can"
                               : to.leads == JsvmPath::kUnknown ? "the filesystem gives an error for that path" : kJsvmNameTaken);
    return false;
  }

  // Writing a file creates no directories, so uploading /apps/x.js to a freshly
  // formatted card would report only "write FAILED", which reads as a broken card
  // rather than a missing folder. Walk the path and create each level: mkdir()
  // itself is not recursive either, so creating only the immediate parent would
  // leave a nested path failing the same silent way. Starting at p + 1 skips
  // a leading slash, which is the root and always exists.
  for (const char *slash = strchr(p + 1, '/'); slash; slash = strchr(slash + 1, '/')) {
    String dir(p);
    dir.remove(slash - p);
    if (dest->exists(dir.c_str())) continue;
    if (isFirmwares(dir.c_str())) return false;
    if (!dest->mkdir(dir.c_str())) {
      // Say which level failed. Otherwise this lands as the same undifferentiated
      // "write FAILED" the walk exists to eliminate.
      Serial.printf("[fs] mkdir %s%s FAILED\n", prefixOf(dest), dir.c_str());
      return false;
    }
  }

  return jsvm_replace_file(*dest, p, text.c_str(), text.length(), prefixOf(dest));
}

// An upload that was cut off as it was written may have left the launcher or an app under
// another name. Before anything is started, or listed by the launcher: in its directory,
// in the one it lists, and in that of the pinned app.
static void finishUploads() {
  for (const char *script : {g_cfg.launcher, "/apps/", pinnedApp()}) {
    if (!script) continue;
    const char *p;
    resolveFs(script, &p);
    String dir(p);
    dir.remove(std::max(dir.lastIndexOf('/'), 1));  // the root keeps its slash
    for (fs::FS *f : {g_cfg.sd, g_cfg.flash}) {
      if (f) jsvm_finish_files(*f, dir.c_str(), prefixOf(f));
    }
  }
}

// Gives a String's memory back. Assigning "" keeps all of it, and so does assigning an
// empty String.
static void release(String &s) { String gone(std::move(s)); }

// One line from serial = one JS eval in the running app's context, except for
// host commands:
//   home                       open the launcher
//   reload                     restart the current app from storage
//   pin [path]                 boot straight into this app from now on,
//                              defaulting to whatever is running
//   unpin                      go back to booting the launcher
//   ls [dir]                   list a directory (default /)
//   rm <path>                  delete a file
//   tree [n]                   print what is on the screen (tree_dump.cpp)
//   touch <gesture>            tap, hold or drag, as a finger (virtual_touch.cpp)
//   app-begin [path]           start receiving a script; defaults to whatever
//     ...lines...              is running now, so the usual edit loop is just
//   app-end                    app-begin / paste / app-end, then it reloads
//
// An upload has a sender that can be gone at any point of it, and nothing is
// written before app-end. So app-begin starts over inside an upload too, which is
// how the next sender gets past one that is gone, and an upload that hears
// nothing for kUploadIdleMs ends by itself, which is how the commands come back
// when there is no next sender.
static void pollSerialRepl() {
  static String line;
  static String upload;
  static String upload_path;
  static bool uploading = false;
  // Set when a line could not be stored in full, either because it passed the
  // cap or because the String would not grow. Both are checked at the newline
  // rather than here: what matters is that the line never reaches the REPL or
  // the file, and that whoever sent it is told.
  static bool line_lost = false;
  // Input is either interpreted or discarded, and one invariant decides which:
  // bytes are interpreted only from a known line boundary with no drop since.
  // Boot counts as a boundary, and so does each newline read while nothing has
  // been dropped.
  //
  // Discarding starts when the driver has dropped bytes, since a newline may be
  // among them, and when an upload is aborted, since its sender does not know
  // and the rest of the file must not run as REPL input. It has one exit: the
  // buffer is empty and nothing has been read for discard_quiet_ms. Everything
  // sent before the pause is gone by then, so a drop while discarding needs no
  // tracking. An app-end seen on the way only shortens the wait, because bytes
  // behind it in the same burst may already have a gap in them.
  static uint32_t discard_quiet_ms = 0;  // 0 while interpreting
  static int64_t last_read = 0;          // when a byte was last read, whatever became of it
  constexpr uint32_t kPauseMs = 50;
  // With no app-end yet, the pause has to outlast the gaps in a slowly paced
  // upload, or what is left of the file would run in the REPL. The longest gap
  // push.ps1 leaves (-LineDelayMs) has to stay well below it.
  constexpr uint32_t kUploadGoneMs = 2000;
  // Long enough for a person who types app-begin and then goes to copy the file,
  // because what arrives after this is commands again and not the file.
  constexpr uint32_t kUploadIdleMs = 30000;
  // Caps so a hostile/broken sender can't grow these Strings until the
  // heap dies: REPL lines beyond 4 KB are refused, uploads beyond
  // 256 KB abort the transfer. The core puts a String of more than 4 KB in
  // PSRAM, so on this board an upload gets as far as the cap; the allocation
  // check below is for one that has less to give.
  constexpr size_t kMaxUpload = 256 * 1024;

  const auto discardUntilQuiet = [](uint32_t quiet_ms) {
    line = "";
    line_lost = false;
    discard_quiet_ms = quiet_ms;
  };
  const auto abortUpload = [&](const char *why) {
    uploading = false;
    release(upload);
    discardUntilQuiet(kUploadGoneMs);
    Serial.printf("[app] upload aborted: %s; ignoring input until app-end and a pause, or 2 s of silence\n",
                  why);
  };

  const uint32_t quiet_ms = uploading ? kUploadIdleMs : discard_quiet_ms;
  if (quiet_ms && !Serial.available() && jsvm_uptime_ms() - last_read >= quiet_ms) {
    if (quiet_ms != kPauseMs) {
      Serial.println("[app] no app-end, accepting input again");
    }
    uploading = false;
    release(upload);
    discard_quiet_ms = 0;
    line = "";
    line_lost = false;
  }
  while (const int waiting = Serial.available()) {
    if (waiting < 0) break;  // the port has no buffer at all
    // The driver drops bytes only when the buffer is full. One short of full
    // counts too, because a drop between available() and the read() below is
    // seen here only after that read has taken a byte out.
    if (!discard_quiet_ms && waiting >= static_cast<int>(kJsvmSerialRxBytes) - 1) {
      if (uploading) {
        abortUpload("serial input arrived faster than it could be read");
      } else {
        discardUntilQuiet(kPauseMs);
        Serial.println("[app] input ignored: too long, or arrived faster than it could be read");
      }
    }
    const char ch = static_cast<char>(Serial.read());
    last_read = jsvm_uptime_ms();
    if (discard_quiet_ms) {
      if (ch == '\n') {
        if (line == "app-end") discard_quiet_ms = kPauseMs;
        line = "";
      } else if (ch != '\r' && line.length() <= strlen("app-end")) {
        line.concat(ch);  // one byte past a match is enough to rule it out
      }
      continue;
    }
    if (ch == '\r') continue;
    if (ch != '\n') {
      if (line.length() >= kJsvmMaxSerialLine || !line.concat(ch)) line_lost = true;
      continue;
    }
    // A partial line is not a line. Dropping the tail and carrying on used to
    // write a corrupted script to the card and report success.
    if (line_lost) {
      line_lost = false;
      if (uploading) {
        abortUpload("a line was too long or memory ran out");
      } else {
        Serial.println("[app] line ignored: longer than the 4 KB cap");
      }
      line = "";
      continue;
    }
    if (uploading && upload.length() + line.length() > kMaxUpload) {
      abortUpload("exceeds 256 KB cap");
      continue;
    }

    if (line == "app-begin" || line.startsWith("app-begin ")) {
      // No path given means "replace what is running", which is the common
      // case while iterating on one app.
      upload_path = (line.length() > 10) ? line.substring(10)
                                         : String(g_current_app[0] ? g_current_app : g_cfg.launcher);
      uploading = true;
      upload = "";
      Serial.printf("[app] receiving into %s; finish with app-end\n", upload_path.c_str());
    } else if (uploading) {
      if (line == "app-end") {
        uploading = false;
        if (writeScript(upload_path, upload)) {
          Serial.printf("[app] wrote %u bytes to %s\n", upload.length(), upload_path.c_str());
          jsvm_app_request(upload_path.c_str());
        } else {
          Serial.printf("[app] write to %s FAILED\n", upload_path.c_str());
        }
        release(upload);
      } else if (!upload.concat(line) || !upload.concat('\n')) {
        // Out of memory. String's += reports this by quietly not
        // growing, which would surface as a script that is missing a line
        // somewhere in the middle and still gets written out.
        abortUpload("out of memory");
      }
    } else if (line == "home") {
      jsvm_app_request(g_cfg.launcher);
    } else if (line == "reload") {
      Serial.println("[app] reload requested over serial");
      jsvm_app_request(g_current_app[0] ? g_current_app : g_cfg.launcher);
#if JSVM_WITH_SYS
    } else if (line == "pin" || line.startsWith("pin ")) {
      // Bare `pin` means "this one", the case you are in after tapping an app.
      const String target = (line.length() > 4) ? line.substring(4) : String(g_current_app);
      if (target.isEmpty() || target == g_cfg.launcher) {
        Serial.println("[app] pin <path>, or run the app you want pinned first");
      } else if (!target.startsWith("/") && !target.startsWith("flash:/")) {
        // As sys.pin() does.
        Serial.println("[app] pin refused: the path must be absolute, e.g. /apps/clock.js");
      } else if (jsvm_has_control_char(target.c_str(), target.length())) {
        Serial.printf("[app] pin refused: the %s\n", kJsvmControlCharInPath);
      } else if (target.length() > kJsvmMaxAppPath) {
        Serial.printf("[app] pin refused: a path can have at most %u bytes, and this one has %u\n",
                      (unsigned)kJsvmMaxAppPath, (unsigned)target.length());
      } else if (!jsvm_set_pinned_app(target.c_str())) {
        Serial.println("[app] pin FAILED: NVS could not store it");
      }
    } else if (line == "unpin") {
      if (!jsvm_set_pinned_app(nullptr)) Serial.println("[app] unpin FAILED: NVS could not clear the pin");
#endif
    } else if (line == "ls" || line.startsWith("ls ")) {
      const String dir = (line.length() > 3) ? line.substring(3) : String("/");
      const TypedPath at(dir);
      File d = at.named() ? at.fs->open(at.text.c_str()) : File();
      if (!d || !d.isDirectory()) {
        Serial.printf("[fs] %s is not a directory\n", dir.c_str());
      } else {
        for (File e = d.openNextFile(); e; e = d.openNextFile()) {
          jsvm_feed_watchdog();
          Serial.printf("  %-28s %8u%s\n", e.name(), (unsigned)e.size(),
                        e.isDirectory() ? "  <dir>" : "");
          e.close();
        }
      }
      if (d) d.close();
    } else if (line.startsWith("rm ")) {
      const String target = line.substring(3);
      const TypedPath at(target);
      Serial.printf("[fs] rm %s %s\n", target.c_str(),
                    at.named() && at.fs->remove(at.text.c_str()) ? "ok" : "FAILED");
    } else if (line == "tree" || line.startsWith("tree ")) {
      jsvm_tree_command(line.c_str() + 4, g_current_app[0] ? g_current_app : "the built-in screen");
    } else if (line == "touch" || line.startsWith("touch ")) {
      jsvm_touch_command(line.c_str() + 5);
    } else if (line.length()) {
      jsvm_repl_line(line.c_str());
    }
    line = "";
  }
}

// ---------------------------------------------------------------- the button

// Long-press (>= 700 ms) opens the launcher. This is the hardware escape hatch: it
// works even if an app has covered the corner button, a pin has removed it, or the
// touch panel has stopped responding.
//
// Also looked at while script runs, so that one that is busy for seconds at a time does
// not miss it. It only queues the switch there too: a script that is slow is let
// finish what it is doing, which may be a save, and one that hangs is ended anyway.
static void pollHomeButton() {
  static uint32_t down_since = 0;
  static bool fired = false;
  const uint32_t now = millis();
  if (digitalRead(g_cfg.home_button_pin) == LOW) {
    if (down_since == 0) down_since = now;
    if (!fired && now - down_since >= 700) {
      fired = true;
      Serial.println("[app] launcher requested via button long-press");
      jsvm_app_request(g_cfg.launcher);
    }
  } else {
    down_since = 0;
    fired = false;
  }
}

// ---------------------------------------------------------------- begin / service

void jsvm_app_begin(const JsvmAppConfig &cfg) {
  g_cfg = cfg;
  if (!g_cfg.launcher) g_cfg.launcher = "/app.js";

  // Before anything else here, so that what goes wrong from here on is not held against it.
  const char *how;
  const char *failed = jsvm_failed_script(&how);

  jsvm_print_build();

  jsvm_set_filesystem(g_cfg.sd, g_cfg.flash);
  Serial.printf("[app] storage: sd %s, flash %s\n", g_cfg.sd ? "ok" : "none",
                g_cfg.flash ? "ok" : "none");
  finishUploads();

  if (g_cfg.home_button_pin >= 0) {
    // Pulled up because the button shorts to ground; a board with its own
    // external pull-up is unaffected.
    pinMode(g_cfg.home_button_pin, INPUT_PULLUP);
    jsvm_set_watch(pollHomeButton);
  }

  createCornerButton();
  createNotice();
  jsvm_touch_begin();

#if JSVM_WITH_WIFI
  jsvm_set_time_server(g_cfg.time_server);
  // Safe here rather than earlier: LVGL exists by now, so the binding can
  // create the lv_timer that supervises reconnection.
  if (!jsvm_wifi_autoconnect()) {
    Serial.println("[wifi] no saved network — use the Wifi app or wifi.save()");
  }
#endif

  // A pinned app takes the place of the launcher entirely. If it is missing or
  // throws, runApp() still lands on the launcher, so a bad pin costs you the
  // appliance behaviour but never the board.
  const char *pinned = pinnedApp();
  if (pinned) Serial.printf("[app] %s is pinned — skipping the launcher\n", pinned);

  // Not the one that the board went down under, or it would restart for ever. After the
  // launcher not the pinned app either, since those two could take turns.
  if (failed) showNotice(failed, "took the board down, which restarted");
  if (failed && (strcmp(failed, g_cfg.launcher) == 0 || (pinned && strcmp(failed, pinned) == 0))) {
    runInsteadOf(failed, how);
  } else {
    if (failed) sayFailure(how, failed, "starting as usual");
    runApp(pinned ? pinned : g_cfg.launcher);
  }

  Serial.println("[app] ready — serial is a JS REPL; 'reload' restarts the app, 'home' opens the launcher");
}

void jsvm_app_service() {
  if (g_cfg.home_button_pin >= 0) pollHomeButton();
  // Ahead of the serial port, so that a line or a file sent meanwhile finds a script.
  if (jsvm_script_ended()) leaveEnded();
  updateNotice();

  pollSerialRepl();
  jsvm_pump();  // promise reactions / async continuations
  // A script may have pinned itself, or found it has no network, since the
  // last pass.
  updateCornerButton();

  // Switch apps only here, once everything that could be mid-callback has
  // finished: LVGL event dispatch, the serial REPL, and the promise queue can
  // all ask for a switch, and none of them can survive their own teardown.
  const char *from_js = jsvm_take_pending_launch();
  if (from_js) jsvm_app_request(from_js);
  if (g_next_app[0] != '\0') {
    char path[sizeof(g_next_app)];
    strncpy(path, g_next_app, sizeof(path));
    g_next_app[0] = '\0';
    runApp(path);
  }
  jsvm_touch_service();
}
