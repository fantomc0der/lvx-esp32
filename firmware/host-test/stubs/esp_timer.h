// esp_timer.h — the 64-bit clock, reduced to the one call the layer makes.
//
// On the board millis() is this count divided down and cut to 32 bits. The stub
// keeps that relation (host_stubs.cpp), so a test can take both past the point
// where millis() wraps and this does not.
#pragma once

#include <stdint.h>

extern "C" int64_t esp_timer_get_time();  // microseconds since boot
