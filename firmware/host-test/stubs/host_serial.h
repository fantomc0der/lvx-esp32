// host_serial.h — reading back what Serial emitted, and driving the clock.
//
// Only the tests include this; the binding layer sees Arduino.h and nothing
// more. Serial output is the layer's observable behaviour on a real board, so
// asserting on it is asserting on the same thing a person reads off the monitor.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string>

// Everything Serial emitted since `mark` (from host_serial_mark()).
std::string host_serial_since(size_t mark);

// Whether `needle` appears in the output since `mark`.
bool host_serial_contains_since(size_t mark, const char *needle);

// Puts `text` in the port's receive buffer, as if somebody had sent it.
void host_serial_type(const std::string &text);

// What digitalRead() says of a pin, HIGH until this is called.
void host_pin_set(int pin, int level);

// The clock millis() reports, advanced explicitly rather than by sleeping, so
// timer tests are exact instead of racing wall time. LVGL's tick is fed from
// the same counter (the harness's tick_cb returns millis()), which keeps
// lv_timer and the JS side agreeing on how much time has passed.
void host_clock_advance(uint32_t ms);

// Puts the clock at `us` microseconds since boot, for a test that needs a board
// that has been up for weeks. Only ever forwards: LVGL reads a step back as an
// interval of most of 49.7 days.
void host_clock_set_us(int64_t us);

// Sets the clock that gettimeofday() and so Date read, to `ms` past 1970. Until then it says
// how long the board has been up, as on the board after the power comes. It goes on with the
// clock above.
void host_wall_clock_set_ms(int64_t ms);

// From here on each reading of the 64-bit clock (sys.uptime() is one) finds it `ms`
// further, for script that never returns and so gives a test no chance to advance it.
// 0 stops that.
void host_clock_run(uint32_t ms);
