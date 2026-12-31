// esp_system.h — the host stand-in for restarting the chip.
//
// The host cannot start over, so esp_restart() goes back to the test that asked for it with
// host_catch_restart(), and ends the process if none did: a restart that a test does not
// expect is a failure.
#pragma once

#include <setjmp.h>

typedef enum { ESP_RST_POWERON = 1, ESP_RST_SW = 3, ESP_RST_PANIC = 4 } esp_reset_reason_t;

extern "C" void esp_restart(void) __attribute__((noreturn));

// Power-on until a test says otherwise or esp_restart() is called.
esp_reset_reason_t esp_reset_reason(void);
void host_set_reset_reason(esp_reset_reason_t reason);

// setjmp() on this and set `armed`, and esp_restart() comes back there. What LVGL was in the
// middle of is left as it was, so nothing in it can be used afterwards, as on the board.
struct HostRestart {
  jmp_buf back;
  bool armed;
};
extern HostRestart host_restart;
