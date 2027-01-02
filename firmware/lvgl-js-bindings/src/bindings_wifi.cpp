// bindings_wifi.cpp — the `wifi` global and `fetch()`.
//
// Owns everything network: joining an access point, remembering credentials,
// staying joined, HTTP, and asking for the time. Compile out with -DJSVM_WITH_WIFI=0, which also
// drops WiFi.h and HTTPClient from the firmware.
//
// Two rules shape this file.
//
// Credentials are write-only from JavaScript. wifi.save() stores them in NVS
// and wifi.status() reports the SSID, but nothing hands the password back, so
// a script loaded off a card cannot read the network password out of the
// device. NVS is not encrypted, so this guards against a rogue script, not
// against someone holding the board.
//
// Blocking work never runs on the LVGL task. An HTTP request takes hundreds of
// milliseconds to seconds — DNS, TCP, TLS, transfer — and doing that inline
// would freeze rendering and touch. fetch() hands the request to a worker task
// and collects the result from an lv_timer, so the JS callback still lands on
// the one task allowed to touch the VM.

#include "jsvm_internal.h"

#if JSVM_WITH_WIFI

#include "wifi_retry.h"
#include "write_file.h"

#include <atomic>

#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <esp_wifi.h>

// ---------------------------------------------------------------- credentials

static const char *kPrefsNamespace = "jsvm-wifi";
static bool g_events_hooked = false;
// Cleared by wifi.forget() so the reconnect handler stops fighting the user.
static bool g_want_connection = false;

// Set the first time the running script asks anything about the network, and
// cleared when that script is torn down. It is what lets a host offer Wi-Fi
// setup to an app that needs it without offering it to a clock — see
// jsvm_network_setup_needed().
static bool g_network_touched = false;

// Retrying is supervised from an lv_timer rather than driven straight from the
// WiFi event, for two reasons. Events arrive on the system event task, so
// creating or touching anything LVGL owns from there would break the
// single-task rule. And reconnecting the instant a disconnect arrives turns a
// wrong password into a continuous spin — the driver fails, fires the event,
// and we immediately ask again. The handler therefore only records what
// happened; the timer, on the LVGL task, decides when to try again.
static volatile uint8_t g_last_reason = 0;
static WifiRetry g_retry;
static lv_timer_t *g_supervisor = nullptr;

// The distinction that matters when nothing connects: a typo versus a network
// that isn't there.
static const char *reason_name(uint8_t r) {
  switch (r) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT: return "wrong password";
    case WIFI_REASON_NO_AP_FOUND:            return "network not found";
    case WIFI_REASON_ASSOC_FAIL:             return "association failed";
    case WIFI_REASON_BEACON_TIMEOUT:         return "lost the access point";
    default:                                 return "disconnected";
  }
}

// The second distinction, for the same reason codes: can a person at the setup
// screen do anything about this, or is waiting the only cure?
//
// A password that was typed wrong does not become right by retrying, so that
// one counts immediately. A network that has not been seen in a minute is more
// likely one the board has been carried away from, or a router that has been
// replaced, than one that is mid-reboot. Everything else — a lost beacon, a
// refused association, the first few attempts at anything — is what the
// supervisor exists for, and the app should say "offline" rather than send
// anyone to a screen with nothing to fix.
static bool failure_needs_a_person(uint8_t r) {
  switch (r) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT: return true;
    case WIFI_REASON_NO_AP_FOUND:            return g_retry.ap_is_gone();
    default:                                 return false;
  }
}

static void wifi_event(WiFiEvent_t event, WiFiEventInfo_t info) {
  switch (event) {
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      Serial.printf("[wifi] connected, ip %s\n", WiFi.localIP().toString().c_str());
      break;
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      // Recorded only. Acting on it here would mean both touching LVGL from
      // the wrong task and retrying with no delay.
      g_last_reason = info.wifi_sta_disconnected.reason;
      break;
    default:
      break;
  }
}

// ---------------------------------------------------------------- the time

// lwIP does the asking, on a task of its own, for as long as the board is on a network. It
// sends the first request within 5 seconds of being started, asks again after 15 seconds
// and then ever less often until there is an answer, and every 3 hours once there was one.
// It sets the system clock itself, which is all that Date and sys.time() look at, so there
// is no callback here and nothing to hand from one task to the other.
static const char *g_time_server = kJsvmDefaultTimeServer;
static bool g_asking_time = false;

// Stopped along with the network, so that a board that joins again asks at once and not
// when lwIP's next try is due.
//
// There is one client, and a sketch may run it itself, with configTime() for instance. It
// is left alone then: lwIP asserts when a client that runs is set up, and one that has been
// given another server since is not this module's to stop. One with the same server is as
// good as its own, and starts again with the network.
static void ask_time(bool on) {
  if (!g_time_server) on = false;
  if (on == g_asking_time) return;
  if (!on) {
    g_asking_time = false;
    if (esp_sntp_getservername(0) == g_time_server) esp_sntp_stop();
    return;
  }
  if (esp_sntp_enabled()) return;  // looked at again in a second
  g_asking_time = true;
  esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
  esp_sntp_setservername(0, g_time_server);
  esp_sntp_init();
}

void jsvm_set_time_server(const char *server) {
  ask_time(false);  // supervise() starts it again, with this one
  g_time_server = server && server[0] ? server : nullptr;
}

// Runs on the LVGL task. The ESP32 does not retry on its own — a router reboot
// or an expired DHCP lease otherwise leaves it off the network indefinitely —
// so this keeps asking, with a widening gap so a permanent failure costs an
// occasional line rather than a flood.
static void supervise(lv_timer_t *) {
  const bool up = WiFi.status() == WL_CONNECTED;
  ask_time(up);
  if (!g_want_connection) return;
  if (up) {
    g_retry.connected();
    return;
  }
  if (!g_retry.due()) return;
  const uint32_t backoff = g_retry.attempt();

  // Keep retrying forever (the network may come back) but stop narrating it.
  if (g_retry.attempts() <= 10) {
    Serial.printf("[wifi] %s — attempt %u, next in %lus\n", reason_name(g_last_reason),
                  g_retry.attempts(), (unsigned long)(backoff / 1000));
  }
  WiFi.reconnect();
}

static void ensure_events() {
  if (g_events_hooked) return;
  WiFi.onEvent(wifi_event);
  g_events_hooked = true;
}

// Must be called after lv_init(): it creates the supervisor timer. The
// supervisor deliberately outlives app teardown, since the connection should
// survive switching apps; it touches only WiFi and Serial, never the VM.
static void start_connection(const char *ssid, const char *pass) {
  ensure_events();
  g_want_connection = true;
  g_retry.start();
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, pass);
  if (!g_supervisor) g_supervisor = jsvm_lv_timer_create(supervise, 1000, nullptr);
}

// Joins with whatever is stored. Safe when nothing is; returns false then.
bool jsvm_wifi_autoconnect() {
  Preferences p;
  if (!p.begin(kPrefsNamespace, true /* read-only */)) return false;
  String ssid = p.getString("ssid", "");
  String pass = p.getString("pass", "");
  p.end();
  if (ssid.isEmpty()) return false;

  start_connection(ssid.c_str(), pass.c_str());
  Serial.printf("[wifi] connecting to %s\n", ssid.c_str());
  return true;
}

// What the radio takes of each, in bytes. WiFi.begin() refuses more, and says so to nobody.
static constexpr size_t kMaxSsid = 32;
static constexpr size_t kMaxPassword = 64;

// True if the next boot will read this text. What putString() returns does not tell, since
// that is 0 for a failure and for an empty text.
static bool put(Preferences &p, const char *key, const char *text) {
  p.putString(key, text);
  return p.getString(key, "") == text;
}

// Both or neither: a name with the password of another network would be worse than what was
// there. So when NVS has taken the password and then not the name, it is given the old one again.
// Only if it does not take that either is the old name left with the new password.
static bool store_network(const char *ssid, const char *pass) {
  Preferences p;
  if (!p.begin(kPrefsNamespace, false)) return false;
  const String old_pass = p.getString("pass", "");
  bool stored = put(p, "pass", pass);
  if (stored && !put(p, "ssid", ssid)) {
    put(p, "pass", old_pass.c_str());
    stored = false;
  }
  p.end();
  return stored;
}

static JSValue js_wifi_save(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "save(ssid, password) needs an ssid");
  JsvmText ssid, pass;
  if (!ssid.read(ctx, argv[0])) return JS_EXCEPTION;
  const bool has_pass = argc >= 2 && !JS_IsUndefined(argv[1]);
  if (has_pass && !pass.read(ctx, argv[1])) return JS_EXCEPTION;
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;

  if (ssid.length() > kMaxSsid)
    return JS_ThrowTypeError(ctx, "save(ssid, password) takes an ssid of at most %u bytes, and this one has %u",
                             (unsigned)kMaxSsid, (unsigned)ssid.length());
  const char *password = has_pass ? pass.c_str() : "";
  if (has_pass && pass.length() > kMaxPassword)
    return JS_ThrowTypeError(ctx, "save(ssid, password) takes a password of at most %u bytes, and this one has %u",
                             (unsigned)kMaxPassword, (unsigned)pass.length());

  if (!store_network(ssid.c_str(), password)) {
    Serial.println("[wifi] save FAILED: NVS could not store the network");
    return JS_FALSE;
  }
  start_connection(ssid.c_str(), password);
  Serial.printf("[wifi] saved, connecting to %s\n", ssid.c_str());
  return JS_TRUE;
}

// One that NVS still has would be joined again at the next boot. So if it cannot be cleared,
// the board stays on it, where a person can see that.
static JSValue js_wifi_forget(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  Preferences p;
  const bool cleared = p.begin(kPrefsNamespace, false) && p.clear();
  p.end();
  if (!cleared) {
    Serial.println("[wifi] forget FAILED: NVS could not clear the network");
    return JS_FALSE;
  }
  g_want_connection = false;
  g_retry.stop();
  WiFi.disconnect();
  Serial.println("[wifi] credentials cleared");
  return JS_TRUE;
}

static JSValue js_wifi_connect(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  return JS_NewBool(ctx, jsvm_wifi_autoconnect());
}

// Deliberately never reports the password.
static JSValue js_wifi_status(JSContext *ctx, JSValueConst, int, JSValueConst *) {
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  g_network_touched = true;
  const bool up = WiFi.status() == WL_CONNECTED;
  JsvmFill o(ctx, JS_NewObject(ctx));
  o.set("connected", JS_NewBool(ctx, up));
  o.set("ssid", JS_NewString(ctx, up ? WiFi.SSID().c_str() : ""));
  o.set("ip", JS_NewString(ctx, up ? WiFi.localIP().toString().c_str() : ""));
  o.set("rssi", JS_NewInt32(ctx, up ? WiFi.RSSI() : 0));
  o.set("saved", JS_NewBool(ctx, g_want_connection));
  // Why it isn't connecting, so a setup UI can say something better than
  // "not connected" and the user isn't left guessing whether to wait or retype
  // the password. Empty while connected or before the first failed attempt.
  o.set("error",
        JS_NewString(ctx, (!up && g_retry.attempts() > 0) ? reason_name(g_last_reason) : ""));
  o.set("attempts", JS_NewInt32(ctx, g_retry.attempts()));
  return o.done();
}

// ---------------------------------------------------------------- scan

static struct {
  bool active = false;
  JSValue cb = JS_UNDEFINED;  // duped while active
  lv_timer_t *poll = nullptr;
} g_scan;

static void scan_release() {
  if (!g_scan.active) return;
  g_scan.active = false;
  if (g_scan.poll) { jsvm_lv_timer_delete(g_scan.poll); g_scan.poll = nullptr; }
  JS_FreeValue(jsvm_ctx, g_scan.cb);
  g_scan.cb = JS_UNDEFINED;
}

static void scan_poll_timer(lv_timer_t *) {
  const int16_t n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) return;
  JsvmScriptCall call;  // a setter on Object.prototype sees the results being made
  if (!call.allowed()) return;

  JSValue arg = JS_NULL;  // what a scan that failed gives
  if (n >= 0) {
    JsvmFill nets(jsvm_ctx, JS_NewArray(jsvm_ctx));
    for (int16_t i = 0; i < n && !nets.failed(); i++) {
      JsvmFill net(jsvm_ctx, JS_NewObject(jsvm_ctx));
      net.set("ssid", JS_NewString(jsvm_ctx, WiFi.SSID(i).c_str()));
      net.set("rssi", JS_NewInt32(jsvm_ctx, WiFi.RSSI(i)));
      net.set("open", JS_NewBool(jsvm_ctx, WiFi.encryptionType(i) == WIFI_AUTH_OPEN));
      nets.set(i, net.done());
    }
    WiFi.scanDelete();
    arg = nets.done();
    if (JS_IsException(arg)) {
      jsvm_report_exception();
      arg = JS_NULL;
    }
  }

  // Release scan state BEFORE the callback runs, so the callback may start a
  // new scan immediately. Keep the fn alive for the call itself.
  JSValue fn = JS_DupValue(jsvm_ctx, g_scan.cb);
  scan_release();
  jsvm_call_reporting(fn, 1, &arg);
  JS_FreeValue(jsvm_ctx, fn);
  JS_FreeValue(jsvm_ctx, arg);
}

static JSValue js_wifi_scan(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
    return JS_ThrowTypeError(ctx, "scan(fn) needs a function");
  if (!jsvm_in_time(ctx)) return JS_EXCEPTION;
  if (g_scan.active) return JS_NewBool(ctx, false);

  g_scan.active = true;
  g_scan.cb = JS_DupValue(ctx, argv[0]);
  WiFi.scanNetworks(true /* async — lv_timer_handler keeps running */);
  g_scan.poll = jsvm_lv_timer_create(scan_poll_timer, 250, nullptr);
  return JS_NewBool(ctx, true);
}

// ---------------------------------------------------------------- fetch

struct FetchResult {
  uint32_t generation;
  int status;  // HTTP status, or one of the negative codes below
  char *body;  // PSRAM, owned by whoever pops it off the queue
  size_t len;
};

static const int kErrBadUrl = -1000;
static const int kErrTooLarge = -1001;
static const size_t kMaxBody = 128 * 1024;

static QueueHandle_t g_fetch_q = nullptr;
static lv_timer_t *g_fetch_poll = nullptr;
static bool g_fetch_busy = false;
static JSValue g_fetch_resolve = JS_UNDEFINED;
static JSValue g_fetch_reject = JS_UNDEFINED;
static char g_fetch_url[512];

// Bumped whenever a request is abandoned, which is why the worker never needs to be
// killed mid-flight: it puts its result in the queue all the same, and then finds that
// nobody is left to collect it.
static std::atomic<uint32_t> g_generation{1};

// Two different questions, which is why this is not g_fetch_busy. That one
// means "a promise is waiting for a result" and is cleared by teardown, since
// the promise dies with its context. This one means "a task is still inside a
// request" and only the task can clear it. Abandoning a fetch does not stop the
// worker — it is mid-handshake with a 10 second timeout — so without this an
// app switch followed by an immediate fetch() would start a second worker while
// the first is still using the network stack.
static volatile bool g_fetch_worker_alive = false;

static void fetch_release() {
  if (g_fetch_poll) { jsvm_lv_timer_delete(g_fetch_poll); g_fetch_poll = nullptr; }
  if (!JS_IsUndefined(g_fetch_resolve)) JS_FreeValue(jsvm_ctx, g_fetch_resolve);
  if (!JS_IsUndefined(g_fetch_reject)) JS_FreeValue(jsvm_ctx, g_fetch_reject);
  g_fetch_resolve = JS_UNDEFINED;
  g_fetch_reject = JS_UNDEFINED;
  g_fetch_busy = false;
}

static void free_result(FetchResult *r) {
  heap_caps_free(r->body);
  free(r);
}

// Empties the queue when nobody is waiting for what is in it. Called by both sides, each
// after it has done its own part: teardown after it has bumped the generation, and the
// worker after it has put the result in the queue. So whichever is the later one finds it
// there.
static void drop_results() {
  FetchResult *r = nullptr;
  while (xQueueReceive(g_fetch_q, &r, 0) == pdTRUE) free_result(r);
}

// Runs on its own task. Touches nothing the VM owns: only the URL captured
// before it started, and the queue on the way out.
static void fetch_worker(void *arg) {
  const uint32_t generation = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg));
  FetchResult *r = static_cast<FetchResult *>(calloc(1, sizeof(FetchResult)));
  if (r) {
    r->generation = generation;
    HTTPClient http;
    // Owned by this worker and freed below, rather than a function-local
    // static: a shared client would mean two workers driving one socket, with
    // either one's http.end() closing it under the other.
    NetworkClientSecure *tls = nullptr;
    bool begun;
    if (strncmp(g_fetch_url, "https:", 6) == 0) {
      tls = new NetworkClientSecure();
      // No certificate store on the device, so this trusts the network it is
      // on — the same trust level as the plain-HTTP case, and appropriate for
      // a LAN gadget rather than anything handling secrets.
      if (tls) tls->setInsecure();
      begun = tls && http.begin(*tls, g_fetch_url);
    } else {
      begun = http.begin(g_fetch_url);
    }

    if (!begun) {
      r->status = kErrBadUrl;
    } else {
      http.setTimeout(10000);
      r->status = http.GET();
      if (r->status > 0) {
        String body = http.getString();
        if (body.length() > kMaxBody) {
          r->status = kErrTooLarge;
        } else {
          r->body = static_cast<char *>(heap_caps_malloc(body.length() + 1, MALLOC_CAP_SPIRAM));
          if (r->body) {
            memcpy(r->body, body.c_str(), body.length() + 1);
            r->len = body.length();
          }
        }
      }
      http.end();
    }
    delete tls;

    if (xQueueSend(g_fetch_q, &r, 0) != pdTRUE) {
      if (r->body) heap_caps_free(r->body);
      free(r);
    } else if (generation != g_generation) {
      drop_results();
    }
  }
  // Last, and after the client is gone: this is what lets the next fetch start.
  g_fetch_worker_alive = false;
  vTaskDelete(nullptr);
}

static void fetch_poll_timer(lv_timer_t *) {
  JsvmScriptCall call;  // a setter on Object.prototype sees the answer being made
  if (!call.allowed()) return;
  FetchResult *r = nullptr;
  if (xQueueReceive(g_fetch_q, &r, 0) != pdTRUE || !r) return;
  // drop_results() leaves none of an earlier script here. If one ever is, that must not be
  // taken for the answer to this script's request.
  if (r->generation != g_generation) {
    free_result(r);
    return;
  }

  const bool answered = r->status > 0;
  JsvmFill given(jsvm_ctx, answered ? JS_NewObject(jsvm_ctx) : JS_NewError(jsvm_ctx));
  if (answered) {
    given.set("status", JS_NewInt32(jsvm_ctx, r->status));
    given.set("ok", JS_NewBool(jsvm_ctx, r->status >= 200 && r->status < 300));
    given.set("body", r->body ? JS_NewStringLen(jsvm_ctx, r->body, r->len)
                              : JS_NewString(jsvm_ctx, ""));
  } else {
    const char *why = (r->status == kErrTooLarge) ? "response too large"
                    : (r->status == kErrBadUrl)   ? "bad url"
                                                  : "request failed";
    given.set("message", JS_NewString(jsvm_ctx, why));
    given.set("status", JS_NewInt32(jsvm_ctx, r->status));
  }
  free_result(r);

  // No memory for the answer is a failed request too.
  JSValue arg = given.done();
  const bool made = !JS_IsException(arg);
  if (!made) arg = JS_GetException(jsvm_ctx);
  JSValue fn = JS_DupValue(jsvm_ctx, answered && made ? g_fetch_resolve : g_fetch_reject);

  // Release before settling: the .then() handler may start another fetch.
  fetch_release();
  jsvm_call_reporting(fn, 1, &arg);
  JS_FreeValue(jsvm_ctx, fn);
  JS_FreeValue(jsvm_ctx, arg);
}

static JSValue js_fetch(JSContext *ctx, JSValueConst, int argc, JSValueConst *argv) {
  if (argc < 1) return JS_ThrowTypeError(ctx, "fetch(url) needs a url");
  g_network_touched = true;
  // Ahead of the checks, because it can run script that calls fetch() itself.
  JsvmText url;
  if (!url.read(ctx, argv[0]) || !jsvm_in_time(ctx)) return JS_EXCEPTION;
  // HTTPClient sends a URL as it is, so a line break in it would begin a header.
  const size_t len = url.length();
  if (jsvm_has_control_char(url.c_str(), len))
    return JS_ThrowTypeError(ctx, "fetch(url) takes no url with a control character in it");
  // The start of a URL is a request for something else.
  if (len >= sizeof(g_fetch_url))
    return JS_ThrowTypeError(ctx, "fetch(url) takes a url of at most %u bytes, and this one has %u",
                             (unsigned)(sizeof(g_fetch_url) - 1), (unsigned)len);
  if (g_fetch_busy) return JS_ThrowInternalError(ctx, "a fetch is already in flight");
  // Reachable only right after an app switch, where the previous app's request
  // was abandoned but its worker has not finished. Refusing is the honest
  // answer: the radio is genuinely occupied, and a retry a moment later works.
  if (g_fetch_worker_alive)
    return JS_ThrowInternalError(ctx, "the previous fetch is still finishing");
  if (WiFi.status() != WL_CONNECTED) return JS_ThrowInternalError(ctx, "not connected to wifi");

  strcpy(g_fetch_url, url.c_str());

  if (!g_fetch_q) g_fetch_q = xQueueCreate(4, sizeof(FetchResult *));
  if (!g_fetch_q) return JS_ThrowOutOfMemory(ctx);

  JSValue funcs[2];
  JSValue promise = JS_NewPromiseCapability(ctx, funcs);
  if (JS_IsException(promise)) return promise;
  g_fetch_resolve = funcs[0];
  g_fetch_reject = funcs[1];
  g_fetch_busy = true;

  // Set before the task exists, not inside it: the worker may not be scheduled
  // before this function returns and the script calls fetch() again.
  g_fetch_worker_alive = true;

  // TLS is the reason for the stack size; plain HTTP needs far less.
  if (xTaskCreate(fetch_worker, "jsfetch", 16384,
                  reinterpret_cast<void *>(static_cast<uintptr_t>(g_generation)),
                  tskIDLE_PRIORITY + 2, nullptr) != pdPASS) {
    g_fetch_worker_alive = false;
    fetch_release();
    JS_FreeValue(ctx, promise);
    return JS_ThrowInternalError(ctx, "could not start the fetch task");
  }
  g_fetch_poll = jsvm_lv_timer_create(fetch_poll_timer, 50, nullptr);
  return promise;
}

// ---------------------------------------------------------------- setup prompt

// "The script on screen wants a network, and a person could get it one."
//
// Interest is inferred rather than declared: a script says it needs the radio
// by using it, which is a signal no app author can forget to send and no app
// that ignores the network can accidentally send. The cost is that it arrives
// on the first call rather than at load.
//
// Saved credentials are not by themselves an answer. Nothing saved is the
// obvious case, but a saved password that is wrong, or a saved network that
// has not been seen since the board moved, leaves an app just as stuck and
// with just as much for a person to fix — and unlike the transient failures,
// no amount of retrying gets there. What a saved network does rule out is the
// router that is merely rebooting; failure_needs_a_person() draws that line.
//
// A live connection rules everything out, which also covers a board joined by
// some route other than wifi.save().
bool jsvm_network_setup_needed() {
  if (!g_network_touched) return false;
  if (WiFi.status() == WL_CONNECTED) return false;
  if (!g_want_connection) return true;
  return failure_needs_a_person(g_last_reason);
}

// ---------------------------------------------------------------- lifecycle

void js_teardown_wifi() {
  // Interest belongs to the script that showed it, not to the device.
  g_network_touched = false;

  // Abandon any in-flight fetch. The worker may still be running, so bump the
  // generation instead of killing it: it frees its own result then. It clears
  // g_fetch_worker_alive when it finally exits, which is what keeps the next
  // app from starting a second worker on top of it. The result can be here already,
  // up to 128 KB of what the next script has to work with.
  if (g_fetch_busy) {
    g_generation++;
    drop_results();
    fetch_release();
  }
  if (g_scan.active) {
    scan_release();
    esp_wifi_scan_stop();
    WiFi.scanDelete();
  }
}

void js_install_wifi(JSContext *ctx) {
  JSValue global = JS_GetGlobalObject(ctx);

  JSValue wifi = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, wifi, "scan", JS_NewCFunction(ctx, js_wifi_scan, "scan", 1));
  JS_SetPropertyStr(ctx, wifi, "status", JS_NewCFunction(ctx, js_wifi_status, "status", 0));
  JS_SetPropertyStr(ctx, wifi, "save", JS_NewCFunction(ctx, js_wifi_save, "save", 2));
  JS_SetPropertyStr(ctx, wifi, "connect", JS_NewCFunction(ctx, js_wifi_connect, "connect", 0));
  JS_SetPropertyStr(ctx, wifi, "forget", JS_NewCFunction(ctx, js_wifi_forget, "forget", 0));
  JS_SetPropertyStr(ctx, global, "wifi", wifi);

  JS_SetPropertyStr(ctx, global, "fetch", JS_NewCFunction(ctx, js_fetch, "fetch", 1));

  JS_FreeValue(ctx, global);
}

#endif  // JSVM_WITH_WIFI
