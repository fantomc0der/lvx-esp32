// wifi_retry.h — when the Wi-Fi supervisor asks again, and when it has asked
// enough times that waiting is not the answer.
//
// Only the arithmetic. What failed, and what to do about it, stays in
// bindings_wifi.cpp. Nothing here names Arduino or WiFi, so the host build can
// run it (firmware/host-test/tests/test_wifi_retry.cpp).
#pragma once

#include <stdint.h>

#include "jsvm_internal.h"

class WifiRetry {
 public:
  // A new connection: forget past failures, and let begin() settle before the
  // first retry.
  void start() {
    attempts_ = 0;
    next_at_ = jsvm_uptime_ms() + kFirstMs;
  }

  // The link is up, so the next failure starts the backoff from the beginning.
  void connected() { attempts_ = 0; }

  // Nothing is tried any more, so what failed is not news.
  void stop() { attempts_ = 0; }

  bool due() const { return jsvm_uptime_ms() >= next_at_; }

  // Counts an attempt made now, and returns the milliseconds until the next.
  uint32_t attempt() {
    const uint8_t shift = attempts_ < kMaxShift ? attempts_ : kMaxShift;
    uint32_t backoff = kFirstMs << shift;  // 2s, 4s, 8s, 16s, 32s, then the cap
    if (backoff > kMaxMs) backoff = kMaxMs;
    next_at_ = jsvm_uptime_ms() + backoff;
    // Stops at the top: a board left without its network for hours would come
    // round to 0, and look like one that has only just started trying.
    if (attempts_ < UINT8_MAX) attempts_++;
    return backoff;
  }

  // Attempts since the link was last up, or since start() or stop(). Holds at 255.
  uint8_t attempts() const { return attempts_; }

  // Where "not there right now" becomes "not there". The 6th attempt is due
  // about 64 seconds in (2+2+4+8+16+32), which is longer than a router takes to
  // reboot and shorter than anyone will stand in front of a board wondering.
  // Counting attempts rather than milliseconds keeps this tied to the schedule
  // above: change the backoff and this moves with it.
  bool ap_is_gone() const { return attempts_ >= 6; }

 private:
  static constexpr uint32_t kFirstMs = 2000;
  static constexpr uint32_t kMaxMs = 60000;
  static constexpr uint8_t kMaxShift = 5;

  // 64 bits because it can sit unread for as long as the link holds, which may
  // be weeks. In 32 bits a leftover deadline can read as still to come after the
  // clock wraps, and the board would then not retry until it passed.
  int64_t next_at_ = 0;
  uint8_t attempts_ = 0;
};
