// host_stubs.cpp — implementations for the Arduino/IDF surface the layer needs.
//
// Seven groups, each small on purpose: Serial (recorded so tests can assert on
// what a script printed), the pins, restarting, the task
// watchdog, the heap_caps_* shim over malloc, the clock,
// and where the stack ends.

#include "Arduino.h"

#include <sys/time.h>

#include <map>
#include <string>
#include <vector>

#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "host_serial.h"

// ---------------------------------------------------------------- Serial

HostSerial Serial;

// Everything Serial has emitted this process. Kept whole rather than as a ring
// buffer: a test run prints little, and a truncated log is worse than a big one
// when something fails in CI.
static std::string g_serial_log;

// Echoing as we go rather than at exit means a crash (or an ASan abort) still
// leaves the output that led up to it visible in the CI log.
static void serial_emit(const char *s, size_t n) {
  g_serial_log.append(s, n);
  fwrite(s, 1, n, stdout);
  fflush(stdout);
}

void HostSerial::print(const char *s) {
  if (s) serial_emit(s, strlen(s));
}

void HostSerial::print(char c) { serial_emit(&c, 1); }

void HostSerial::println() { serial_emit("\n", 1); }

void HostSerial::println(const char *s) {
  print(s);
  println();
}

void HostSerial::write(uint8_t c) {
  const char ch = static_cast<char>(c);
  serial_emit(&ch, 1);
}

void HostSerial::printf(const char *fmt, ...) {
  // Two passes so a long line is never truncated: vsnprintf reports the length
  // it wanted, then we allocate exactly that. The layer prints stack traces
  // through here, which comfortably exceed any fixed buffer worth stack-space.
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  const int need = vsnprintf(nullptr, 0, fmt, ap);
  va_end(ap);
  if (need < 0) {
    va_end(ap2);
    return;
  }
  std::vector<char> buf(static_cast<size_t>(need) + 1);
  vsnprintf(buf.data(), buf.size(), fmt, ap2);
  va_end(ap2);
  serial_emit(buf.data(), static_cast<size_t>(need));
}

size_t host_serial_mark() { return g_serial_log.size(); }

std::string host_serial_since(size_t mark) {
  if (mark >= g_serial_log.size()) return std::string();
  return g_serial_log.substr(mark);
}

bool host_serial_contains_since(size_t mark, const char *needle) {
  return host_serial_since(mark).find(needle) != std::string::npos;
}

static std::string g_serial_in;

void host_serial_type(const std::string &text) { g_serial_in += text; }

int HostSerial::available() { return static_cast<int>(g_serial_in.size()); }

int HostSerial::read() {
  if (g_serial_in.empty()) return -1;
  const uint8_t c = g_serial_in[0];
  g_serial_in.erase(0, 1);
  return c;
}

// ---------------------------------------------------------------- pins

static std::map<int, int> g_pins;

void host_pin_set(int pin, int level) { g_pins[pin] = level; }

int digitalRead(int pin) { return g_pins.count(pin) ? g_pins[pin] : HIGH; }

// ---------------------------------------------------------------- chip identity

HostESP ESP;

uint32_t getCpuFrequencyMhz() { return 240; }

// ---------------------------------------------------------------- restarting

HostRestart host_restart;
static esp_reset_reason_t g_reset_reason = ESP_RST_POWERON;

esp_reset_reason_t esp_reset_reason(void) { return g_reset_reason; }
void host_set_reset_reason(esp_reset_reason_t reason) { g_reset_reason = reason; }

extern "C" unsigned char __start_rtc_noinit[], __stop_rtc_noinit[];
HostRtcMemory host_rtc_memory() {
  return {__start_rtc_noinit, static_cast<size_t>(__stop_rtc_noinit - __start_rtc_noinit)};
}

extern "C" void esp_restart(void) {
  if (!host_restart.armed) {
    fprintf(stderr, "\n[host] the board would restart here, and no test expects it\n");
    abort();
  }
  host_restart.armed = false;
  g_reset_reason = ESP_RST_SW;
  longjmp(host_restart.back, 1);
}

// ---------------------------------------------------------------- the task watchdog

HostWatchdog host_watchdog;
static uint32_t g_fed_at = 0;
struct esp_task_wdt_user_handle_s { int unused; };
static esp_task_wdt_user_handle_s g_watched;

static esp_err_t watchdog_mistake() {
  host_watchdog.mistakes++;
  return -1;
}

static void watchdog_look() {
  if (host_watchdog.watched && millis() - g_fed_at > host_watchdog.longest) host_watchdog.longest = millis() - g_fed_at;
  g_fed_at = millis();
}

uint32_t host_watchdog_longest() {
  watchdog_look();
  const uint32_t longest = host_watchdog.longest;
  host_watchdog.longest = 0;
  return longest;
}

esp_err_t esp_task_wdt_reconfigure(const esp_task_wdt_config_t *config) {
  if (host_watchdog.refuses_config) return -1;
  host_watchdog.config = *config;
  host_watchdog.configured++;
  return ESP_OK;
}

esp_err_t esp_task_wdt_add_user(const char *user_name, esp_task_wdt_user_handle_t *user_handle_ret) {
  if (host_watchdog.refuses_users) return -1;
  if (host_watchdog.watched) return watchdog_mistake();
  watchdog_look();
  host_watchdog.watched = user_name;
  *user_handle_ret = &g_watched;
  return ESP_OK;
}

esp_err_t esp_task_wdt_reset_user(esp_task_wdt_user_handle_t user_handle) {
  if (user_handle != &g_watched || !host_watchdog.watched) return watchdog_mistake();
  watchdog_look();
  host_watchdog.fed++;
  return ESP_OK;
}

esp_err_t esp_task_wdt_delete_user(esp_task_wdt_user_handle_t user_handle) {
  if (user_handle != &g_watched || !host_watchdog.watched) return watchdog_mistake();
  watchdog_look();
  host_watchdog.watched = nullptr;
  return ESP_OK;
}

// ---------------------------------------------------------------- heap shim

// Outstanding bytes and blocks. Tracked with a header ahead of each allocation
// so free() knows the size; ASan still sees an ordinary malloc/free pair, which
// is what we want it instrumenting.
namespace {

struct BlockHeader {
  size_t size;
};

// The header is padded out to max_align_t so the pointer handed back keeps the
// alignment malloc promised. Without this the offset is sizeof(size_t) == 8 and
// every pointer comes back 8-mod-16, which is weaker than both malloc and the
// IDF allocator guarantee — so a host run could pass while the same code hit an
// alignment fault on a target that cares.
constexpr size_t kHeaderSize =
    ((sizeof(BlockHeader) + alignof(max_align_t) - 1) / alignof(max_align_t)) *
    alignof(max_align_t);

size_t g_live_bytes = 0;
size_t g_live_blocks = 0;
size_t g_allocations = 0;

// What host_heap_refuse() was given, as numbers of allocations: from the first to the last.
size_t g_refuse_from = 0, g_refuse_to = 0;

// How much there is, which is what the board's PSRAM has. An allocation past it fails, and
// that is all it is like: no fragments, and the engine's pointers are twice as long here.
constexpr size_t kNotionalPool = 8u * 1024u * 1024u;

// The most that has been outstanding, for the lowest that was ever free.
size_t g_most_bytes = 0;

// What host_heap_set() was given.
struct SetPool {
  uint32_t caps, free, largest, minimum;
};
std::vector<SetPool> g_set_pools;

const SetPool *set_pool(uint32_t caps) {
  for (const SetPool &p : g_set_pools)
    if (p.caps == caps) return &p;
  return nullptr;
}

uint32_t notional_free(size_t outstanding) {
  return static_cast<uint32_t>(outstanding >= kNotionalPool ? 0 : kNotionalPool - outstanding);
}

void *alloc_tracked(size_t size) {
  g_allocations++;
  if (g_allocations > g_refuse_from && g_allocations <= g_refuse_to) return nullptr;
  // malloc(0) is allowed to return either NULL or a unique pointer; force the
  // latter so callers that only check for NULL as failure behave consistently.
  if (size == 0) size = 1;
  // Refuse rather than wrap: adding the header to a size near SIZE_MAX would
  // otherwise allocate something tiny and hand back a pointer the caller
  // believes is huge, which is a heap overflow rather than an allocation failure.
  if (size > SIZE_MAX - kHeaderSize) return nullptr;
  if (g_live_bytes + size > kNotionalPool) return nullptr;
  void *raw = malloc(kHeaderSize + size);
  if (!raw) return nullptr;
  static_cast<BlockHeader *>(raw)->size = size;
  g_live_bytes += size;
  g_live_blocks++;
  if (g_live_bytes > g_most_bytes) g_most_bytes = g_live_bytes;
  return static_cast<char *>(raw) + kHeaderSize;
}

}  // namespace

extern "C" {

void *heap_caps_malloc(size_t size, uint32_t) { return alloc_tracked(size); }

void *heap_caps_calloc(size_t n, size_t size, uint32_t) {
  // Overflow check before multiplying: the real allocator returns NULL rather
  // than wrapping, and a wrapped size here would be a heap overflow.
  if (n && size > SIZE_MAX / n) return nullptr;
  const size_t total = n * size;
  void *p = alloc_tracked(total);
  if (p) memset(p, 0, total);
  return p;
}

void heap_caps_free(void *ptr) {
  if (!ptr) return;
  void *raw = static_cast<char *>(ptr) - kHeaderSize;
  g_live_bytes -= static_cast<BlockHeader *>(raw)->size;
  g_live_blocks--;
  free(raw);
}

void *heap_caps_realloc(void *ptr, size_t size, uint32_t caps) {
  if (!ptr) return heap_caps_malloc(size, caps);
  if (size == 0) {
    heap_caps_free(ptr);
    return nullptr;
  }
  void *raw = static_cast<char *>(ptr) - kHeaderSize;
  const size_t old = static_cast<BlockHeader *>(raw)->size;
  void *fresh = heap_caps_malloc(size, caps);
  if (!fresh) return nullptr;  // original stays valid, as realloc promises
  memcpy(fresh, ptr, old < size ? old : size);
  heap_caps_free(ptr);
  return fresh;
}

uint32_t heap_caps_get_free_size(uint32_t caps) {
  const SetPool *p = set_pool(caps);
  return p ? p->free : notional_free(g_live_bytes);
}

uint32_t heap_caps_get_largest_free_block(uint32_t caps) {
  const SetPool *p = set_pool(caps);
  return p ? p->largest : notional_free(g_live_bytes);
}

uint32_t heap_caps_get_minimum_free_size(uint32_t caps) {
  const SetPool *p = set_pool(caps);
  return p ? p->minimum : notional_free(g_most_bytes);
}

void host_heap_set(uint32_t caps, uint32_t free, uint32_t largest, uint32_t minimum) {
  g_set_pools.push_back({caps, free, largest, minimum});
}

void host_heap_unset() { g_set_pools.clear(); }

uint32_t heap_caps_get_total_size(uint32_t) {
  return static_cast<uint32_t>(kNotionalPool);
}

size_t heap_caps_get_allocated_size(void *ptr) {
  if (!ptr) return 0;
  return static_cast<BlockHeader *>(
             static_cast<void *>(static_cast<char *>(ptr) - kHeaderSize))
      ->size;
}

size_t host_heap_live_bytes() { return g_live_bytes; }
size_t host_heap_live_blocks() { return g_live_blocks; }
size_t host_heap_allocations() { return g_allocations; }

void host_heap_refuse(size_t skip, size_t count) {
  g_refuse_from = g_allocations + skip;
  g_refuse_to = g_refuse_from + count;
}

}  // extern "C"

// ---------------------------------------------------------------- clock

// A virtual clock, advanced explicitly by the tests. Real time would make the
// timer tests either slow (sleeping for the interval) or flaky (racing it);
// stepping the clock makes "this timer fired twice" exact and instant.
//
// Kept in microseconds and 64 bits, as the ESP32's is, with millis() cut down from
// it the way the Arduino core does.
static int64_t g_micros = 0;
static int64_t g_micros_per_read = 0;

int64_t esp_timer_get_time() {
  g_micros += g_micros_per_read;
  return g_micros;
}

uint32_t millis() { return static_cast<uint32_t>(g_micros / 1000); }

TickType_t xTaskGetTickCount() { return millis(); }

void delay(uint32_t ms) { host_clock_advance(ms); }

void host_clock_advance(uint32_t ms) { g_micros += static_cast<int64_t>(ms) * 1000; }

void host_clock_set_us(int64_t us) { g_micros = us; }

void host_clock_run(uint32_t ms) { g_micros_per_read = static_cast<int64_t>(ms) * 1000; }

// The time of day, which starts at 1970 with the board. Linked in place of the C library's
// (see CMakeLists.txt), so that the engine's Date reads it too.
static int64_t g_wall_ahead_us = 0;

void host_wall_clock_set_ms(int64_t ms) { g_wall_ahead_us = ms * 1000 - g_micros; }

extern "C" int __wrap_gettimeofday(struct timeval *tv, void *) {
  const int64_t us = g_wall_ahead_us + g_micros;
  tv->tv_sec = us / 1000000;
  tv->tv_usec = us % 1000000;
  return 0;
}

// ---------------------------------------------------------------- the task's stack

static uint8_t *g_stack_start = nullptr;

void host_set_task_stack(size_t bytes) {
  g_stack_start = static_cast<uint8_t *>(__builtin_frame_address(0)) - bytes;
}

uint8_t *pxTaskGetStackStart(void *) {
  if (!g_stack_start) host_set_task_stack(kHostTaskStackBytes);
  return g_stack_start;
}
