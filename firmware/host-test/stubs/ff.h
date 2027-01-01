// ff.h — the two functions of FatFs that the layer itself calls. ESP-IDF's ff.h has them too.
#pragma once

#include <stdint.h>

typedef uint16_t WCHAR;

// What the core's sdkconfig.h and ffconf.h say.
#define FF_CODE_PAGE 850
#define FF_LFN_UNICODE 2  // UTF-8
#define FF_FS_EXFAT 0

extern "C" {
uint32_t ff_wtoupper(uint32_t unicode);
WCHAR ff_uni2oem(uint32_t unicode, uint16_t code_page);  // 0 for a letter that is not in it
}
