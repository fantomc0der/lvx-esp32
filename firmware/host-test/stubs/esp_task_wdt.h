// esp_task_wdt.h — the chip's task watchdog, as far as the layer uses it.
//
// It never bites here. It writes down how it was set, who is watched, and by the tests'
// clock how long it was left without a feed, and a test compares that with the timeout.
// That it restarts the board, and with which reason, is for the board to show.
#pragma once

#include <stdint.h>

// As in the Arduino core: the idle task of the first core is watched, and no other.
#define CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0 1

typedef int esp_err_t;
#ifndef ESP_OK
#define ESP_OK 0
#endif

typedef struct {
  uint32_t timeout_ms;
  uint32_t idle_core_mask;
  bool trigger_panic;
} esp_task_wdt_config_t;
typedef struct esp_task_wdt_user_handle_s *esp_task_wdt_user_handle_t;

extern "C" {
esp_err_t esp_task_wdt_reconfigure(const esp_task_wdt_config_t *config);
esp_err_t esp_task_wdt_add_user(const char *user_name, esp_task_wdt_user_handle_t *user_handle_ret);
esp_err_t esp_task_wdt_reset_user(esp_task_wdt_user_handle_t user_handle);
esp_err_t esp_task_wdt_delete_user(esp_task_wdt_user_handle_t user_handle);
}

struct HostWatchdog {
  bool refuses_config = false;       // set by a test
  bool refuses_users = false;        // and this
  esp_task_wdt_config_t config = {};
  int configured = 0;                // how often
  const char *watched = nullptr;     // the one user there is
  int mistakes = 0;                  // a second user, or a call for one that is not there
  uint32_t fed = 0;                  // how often
  uint32_t longest = 0;              // ms without a feed while somebody was watched
};
extern HostWatchdog host_watchdog;

// `longest` up to now, and it starts over.
uint32_t host_watchdog_longest();
