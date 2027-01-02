// esp_system.h — the host stand-in for restarting the chip.
//
// The host cannot start over, so esp_restart() goes back to the test that asked for it with
// host_catch_restart(), and ends the process if none did: a restart that a test does not
// expect is a failure.
#pragma once

#include <setjmp.h>
#include <stddef.h>

typedef enum {
  ESP_RST_UNKNOWN, ESP_RST_POWERON, ESP_RST_EXT, ESP_RST_SW, ESP_RST_PANIC, ESP_RST_INT_WDT, ESP_RST_TASK_WDT,
  ESP_RST_WDT, ESP_RST_DEEPSLEEP, ESP_RST_BROWNOUT, ESP_RST_SDIO, ESP_RST_USB, ESP_RST_JTAG, ESP_RST_EFUSE,
  ESP_RST_PWR_GLITCH, ESP_RST_CPU_LOCKUP,
} esp_reset_reason_t;

extern "C" void esp_restart(void) __attribute__((noreturn));

// Power-on until a test says otherwise or esp_restart() is called.
esp_reset_reason_t esp_reset_reason(void);
void host_set_reset_reason(esp_reset_reason_t reason);

// What a restart leaves alone, which is all that is RTC_NOINIT_ATTR. A test that restarts
// the board keeps a copy of it from before it takes the script down and puts it back.
struct HostRtcMemory { unsigned char *at; size_t size; };
HostRtcMemory host_rtc_memory();

// setjmp() on this and set `armed`, and esp_restart() comes back there. What LVGL was in the
// middle of is left as it was, so nothing in it can be used afterwards, as on the board.
struct HostRestart {
  jmp_buf back;
  bool armed;
};
extern HostRestart host_restart;
