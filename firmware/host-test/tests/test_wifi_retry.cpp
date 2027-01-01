// test_wifi_retry.cpp — the Wi-Fi supervisor's schedule, from wifi_retry.h.
//
// The rest of the Wi-Fi module is not in this build. This part is arithmetic on
// the clock and a counter, and both have limits that only a board left running
// for hours or weeks reaches.

#include "host_test.h"
#include "wifi_retry.h"

using namespace host_test;

namespace {

constexpr int64_t kWrapMs = int64_t{1} << 32;
constexpr int64_t kDayMs = 86400000;

void set_clock_ms(int64_t ms) { host_clock_set_us(ms * 1000); }

// Steps to the millisecond before the next attempt is due, then onto it.
void check_waits(const char *name, const WifiRetry &r, uint32_t ms) {
  host_clock_advance(ms - 1);
  const bool early = r.due();
  host_clock_advance(1);
  if (early) bad(name, "due a millisecond early");
  else if (!r.due()) bad(name, "not due on time");
  else ok(name);
}

void the_backoff_widens_to_a_minute() {
  WifiRetry r;
  r.start();
  const int64_t began = jsvm_uptime_ms();
  check_eq("retry: starts with no attempts", r.attempts(), 0);
  check_waits("retry: the first is 2 s after connecting", r, 2000);

  const uint32_t want[] = {2000, 4000, 8000, 16000, 32000, 60000, 60000, 60000};
  int n = 0;
  for (const uint32_t ms : want) {
    if (n == 5) check_eq("retry: the 6th attempt is due 64 s in", jsvm_uptime_ms() - began, 64000);
    char name[64];
    snprintf(name, sizeof(name), "retry: attempt %d is followed by %u ms", ++n, (unsigned)ms);
    check_eq(name, r.attempt(), ms);
    check_eq("retry: and is counted", r.attempts(), n);
    check_waits("retry: and that is when the next is due", r, ms);
    // The threshold the setup button hangs on.
    check_eq("retry: the network counts as gone from the 6th attempt", r.ap_is_gone(), n >= 6);
  }

  r.connected();
  check_eq("retry: a link clears the count", r.attempts(), 0);
  check("retry: and the network is there", !r.ap_is_gone());
  check_eq("retry: and the next failure backs off from the start", r.attempt(), 2000);

  r.attempt();
  r.start();
  check_eq("retry: so does connecting afresh", r.attempts(), 0);
  check_waits("retry: which waits its 2 s again", r, 2000);

  r.attempt();
  r.stop();
  check_eq("retry: and so does giving up", r.attempts(), 0);
}

void the_count_stops_at_the_top() {
  WifiRetry r;
  r.start();
  for (int n = 1; n <= 300; n++) {
    const uint32_t backoff = r.attempt();
    if (n != 255 && n != 256 && n != 300) continue;
    char name[64];
    snprintf(name, sizeof(name), "retry: %d attempts read as 255", n);
    check_eq(name, r.attempts(), 255);
    check("retry: still at the longest wait", backoff == 60000);
    check("retry: and the network is still gone", r.ap_is_gone());
  }
}

void deadlines_survive_the_32_bit_wrap() {
  // Set before the wrap, for a moment after it.
  WifiRetry across;
  set_clock_ms(kWrapMs - 500);
  across.start();
  check("retry: not due before the wrap", !across.due());
  check_waits("retry: a deadline past the wrap is met on time", across, 2000);

  // Set shortly before the wrap, and next looked at shortly after, when a 32-bit
  // count is far below it.
  WifiRetry leftover;
  set_clock_ms(2 * kWrapMs - 10000);
  leftover.start();
  set_clock_ms(2 * kWrapMs + 1000);
  check("retry: a deadline from before the wrap has passed after it", leftover.due());

  // The link held for 30 days. That is over half the 32-bit range, so comparing
  // the signed 32-bit difference gets this wrong as well.
  WifiRetry old;
  set_clock_ms(3 * kWrapMs - 10 * kDayMs);
  old.attempt();
  set_clock_ms(3 * kWrapMs + 20 * kDayMs);
  check("retry: a deadline 30 days old has passed", old.due());
}

}  // namespace

int main() {
  the_backoff_widens_to_a_minute();
  the_count_stops_at_the_top();
  deadlines_survive_the_32_bit_wrap();
  return report("test_wifi_retry");
}
