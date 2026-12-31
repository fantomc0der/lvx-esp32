// esp_sntp.h — a time server that answers when a test says so.
//
// lwIP asks on a task of its own and sets the system clock with what it hears. Here
// host_sntp_answer() does the second half, and only while the layer has asked.
#pragma once

#include <stdint.h>

#include <string>

#include "host_serial.h"

enum esp_sntp_operatingmode_t { ESP_SNTP_OPMODE_POLL, ESP_SNTP_OPMODE_LISTENONLY };

struct HostSntp {
  bool asking = false;
  int started = 0;
  std::string server;
};
inline HostSntp host_sntp;

inline void esp_sntp_setoperatingmode(esp_sntp_operatingmode_t) {}
inline void esp_sntp_setservername(uint8_t, const char *server) { host_sntp.server = server; }
inline void esp_sntp_init() {
  host_sntp.asking = true;
  host_sntp.started++;
}
inline void esp_sntp_stop() { host_sntp.asking = false; }

// The server says that it is `ms` past 1970. False, with the clock left alone, if nobody asked.
inline bool host_sntp_answer(int64_t ms) {
  if (host_sntp.asking) host_wall_clock_set_ms(ms);
  return host_sntp.asking;
}
