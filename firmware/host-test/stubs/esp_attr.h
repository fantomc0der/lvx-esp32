// esp_attr.h — where the linker is to put a variable.
#pragma once

// A section of its own here too, which host_rtc_memory() in esp_system.h finds.
#define RTC_NOINIT_ATTR __attribute__((section("rtc_noinit")))
