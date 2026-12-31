// task.h — what jsvm_core.cpp asks FreeRTOS: where this task's stack ends, and the ticks.
//
// The host's own stack is megabytes, so a test says how much of it there is.
#pragma once

#include <stddef.h>
#include <stdint.h>

// Milliseconds since boot, as on the board, where there are 1000 ticks in a second. Like
// millis(), and unlike esp_timer_get_time(), it does not move by being read.
typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(ms) static_cast<TickType_t>(ms)
TickType_t xTaskGetTickCount();

// The lowest address of the stack. Only the task that is running can be asked about.
uint8_t *pxTaskGetStackStart(void *task);

// Leaves `bytes` of stack below the caller, for every jsvm_start() from then on. Until
// it is called there are kHostTaskStackBytes below the first one to ask. That is several
// times the board's, because the engine's frames are too under AddressSanitizer: 1.5 to
// 1.9 KB for a plain call, by compiler, against 0.4 KB.
constexpr size_t kHostTaskStackBytes = 256 * 1024;
void host_set_task_stack(size_t bytes);
