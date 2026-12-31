// freertos_stub.h — the tasks and queues bindings_wifi.cpp uses.
//
// A task does not run when it is created. It waits for host_run_tasks(), so a test
// can look at what a script does while a worker is still busy.
#pragma once

#include <stdint.h>
#include <string.h>

#include <deque>
#include <vector>

typedef int BaseType_t;
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS pdTRUE
#define tskIDLE_PRIORITY 0

struct HostQueue {
  size_t item_size;
  std::deque<std::vector<uint8_t>> items;
};
typedef HostQueue *QueueHandle_t;

inline QueueHandle_t xQueueCreate(unsigned, size_t item_size) { return new HostQueue{item_size, {}}; }

// Called once, right before the next item gets into a queue: what the LVGL task does while a
// worker is that far.
inline void (*host_before_send)() = nullptr;

inline BaseType_t xQueueSend(QueueHandle_t q, const void *item, uint32_t) {
  if (void (*fn)() = host_before_send) { host_before_send = nullptr; fn(); }
  const uint8_t *from = static_cast<const uint8_t *>(item);
  q->items.emplace_back(from, from + q->item_size);
  return pdTRUE;
}

inline BaseType_t xQueueReceive(QueueHandle_t q, void *item, uint32_t) {
  if (q->items.empty()) return pdFALSE;
  memcpy(item, q->items.front().data(), q->item_size);
  q->items.pop_front();
  return pdTRUE;
}

struct HostTask { void (*fn)(void *); void *arg; };
inline std::vector<HostTask> g_host_tasks;

inline BaseType_t xTaskCreate(void (*fn)(void *), const char *, uint32_t, void *arg, unsigned, void *) {
  g_host_tasks.push_back({fn, arg});
  return pdPASS;
}
inline void vTaskDelete(void *) {}

inline void host_run_tasks() {
  std::vector<HostTask> due;
  due.swap(g_host_tasks);
  for (const HostTask &t : due) t.fn(t.arg);
}
