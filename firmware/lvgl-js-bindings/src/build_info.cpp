// build_info.cpp — which source this firmware was built from.
//
// flash.ps1 writes build_stamp.h for as long as a build of its own runs, and every other
// build goes without. This file holds nothing else, because it is compiled again for each
// of them, and because __DATE__ in a file that is not would be the day of an older build.
// The host build defines JSVM_NO_BUILD_STAMP: the header is not about it, and flash.ps1 may
// be compiling in the same checkout.

#include "js_bindings.h"

#if !defined(JSVM_NO_BUILD_STAMP) && __has_include("build_stamp.h")
#include "build_stamp.h"
#endif

#ifndef JSVM_BUILD_COMMIT
#define JSVM_BUILD_COMMIT nullptr
#endif
#ifndef JSVM_BUILD_TIME
#define JSVM_BUILD_TIME nullptr
#endif

const char *jsvm_build_commit() { return JSVM_BUILD_COMMIT; }
const char *jsvm_build_time() { return JSVM_BUILD_TIME; }
