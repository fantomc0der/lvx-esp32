# CMakeLists.txt — the host build of the binding layer, under sanitizers.
#
# What this compiles: LVGL 9.5.0 (fetched, pinned to the version the board is
# verified against), the vendored quickjs-ng, and firmware/lvgl-js-bindings/src,
# against the Arduino stubs in stubs/. What it produces: one test binary per
# suite under tests/, all but test_depth_levels built with -fsanitize=address,undefined.
#
# Scope: the suites run with JSVM_WITH_WIFI=0 except test_wifi, which links a second
# build of the layer with the module in it, test_lvgl_memory links a third that uses
# LVGL's own heap, test_memory_arenas a fourth with an engine that ASan does not see
# into, and test_depth_levels a fifth without any sanitizer. WiFi.h, HTTPClient.h and
# NetworkClientSecure.h are stubbed only as far as fetch() and wifi.save() need to be
# called, since nothing about a network can be tested here. sys and fs are compiled
# in, because their stubs are small and real. So is wifi_retry.h, the module's retry
# schedule, which needs only the clock.

cmake_minimum_required(VERSION 3.22)
project(lvgl_js_bindings_host_test CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  # Debug, specifically NOT RelWithDebInfo: that one is `-O2 -g -DNDEBUG`, and
  # the NDEBUG compiles out all 139 assert()s in quickjs.c — including
  # `assert(p->ref_count > 0)` on the GC's decref path, which is the cheapest
  # detector available for an over-released JSValue. ASan only reports that once
  # the object is recycled into another allocation; the assert fires at the
  # moment the refcount goes wrong. Since catching exactly that class of bug is
  # the point of this target, giving it up for -O2 would be a poor trade.
  #
  # -O1 rather than Debug's -O0: it keeps stack traces readable and the
  # interpreter fast enough that the suites stay well under a second.
  set(CMAKE_BUILD_TYPE Debug)
endif()
set(CMAKE_CXX_FLAGS_DEBUG "-O1 -g")
set(CMAKE_C_FLAGS_DEBUG "-O1 -g")

# Strip -DNDEBUG out of every configuration, not just the default one. Choosing
# Debug above is not enough on its own: someone configuring with an explicit
# -DCMAKE_BUILD_TYPE=RelWithDebInfo would silently get NDEBUG back and lose the
# QuickJS asserts this target is built to keep. Removing it from the flags for all
# configurations means no build of this project can switch them off by accident.
foreach(cfg DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
  foreach(lang CXX C)
    string(REPLACE "-DNDEBUG" "" CMAKE_${lang}_FLAGS_${cfg} "${CMAKE_${lang}_FLAGS_${cfg}}")
  endforeach()
endforeach()

set(FIRMWARE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(BINDINGS_DIR ${FIRMWARE_DIR}/lvgl-js-bindings/src)
set(QUICKJS_DIR ${FIRMWARE_DIR}/quickjs-ng/src)

# ---- sanitizers -------------------------------------------------------------
# The reason this target exists. Applied to every target below, including LVGL
# and QuickJS, so an overflow anywhere in the chain is caught rather than only
# one in our own code.
set(SAN_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
add_compile_options(${SAN_FLAGS})
add_link_options(${SAN_FLAGS})

# ---- LVGL -------------------------------------------------------------------
# Fetched rather than vendored, pinned to the same 9.5.0 the firmware CI job
# installs through arduino-cli. A different version here would make a green host
# run say nothing about the board.
include(FetchContent)
set(LV_CONF_PATH ${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h CACHE FILEPATH "" FORCE)
set(LV_CONF_BUILD_DISABLE_EXAMPLES 1)
set(LV_CONF_BUILD_DISABLE_DEMOS 1)
FetchContent_Declare(
  lvgl
  GIT_REPOSITORY https://github.com/lvgl/lvgl.git
  GIT_TAG v9.5.0
  GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(lvgl)
# LVGL again, with the board's own heap in place of malloc(): see HOST_LVGL_HEAP in
# lv_conf.h.
get_target_property(LVGL_SOURCES lvgl SOURCES)
list(FILTER LVGL_SOURCES INCLUDE REGEX "\\.(c|cpp)$")  # not the assembly for other CPUs
add_library(lvgl_heap STATIC ${LVGL_SOURCES})
target_include_directories(lvgl_heap SYSTEM PUBLIC ${lvgl_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(lvgl_heap PUBLIC HOST_LVGL_HEAP LV_CONF_INCLUDE_SIMPLE)
# LVGL's roller shifts a negative number whenever it draws between two rows. GCC
# defines what that does, on the ESP32 too, and stopping at it would keep every
# test from drawing a roller that moves.
set_source_files_properties(${lvgl_SOURCE_DIR}/src/widgets/roller/lv_roller.c
  TARGET_DIRECTORY lvgl PROPERTIES COMPILE_OPTIONS -fno-sanitize=shift)
set_source_files_properties(${lvgl_SOURCE_DIR}/src/widgets/roller/lv_roller.c
  PROPERTIES COMPILE_OPTIONS -fno-sanitize=shift)

# ---- quickjs-ng -------------------------------------------------------------
# The vendored copy, unmodified, so the host runs the same engine as the board.
# The four .c files the vendored copy ships; cutils is header-only here.
#
# Under ASan the engine takes every block from the allocator by itself. host_quickjs_arenas
# is without ASan, so that it takes the small ones from pages of its own, as on the board:
# the allocator hooks then see the large ones only.
#
# host_quickjs_bare has no sanitizer at all, for test_depth_levels, which measures the stack.
foreach(lib host_quickjs host_quickjs_arenas host_quickjs_bare)
  add_library(${lib} STATIC
    ${QUICKJS_DIR}/quickjs.c
    ${QUICKJS_DIR}/libregexp.c
    ${QUICKJS_DIR}/libunicode.c
    ${QUICKJS_DIR}/dtoa.c
  )
  target_include_directories(${lib} PUBLIC ${QUICKJS_DIR})
  target_compile_definitions(${lib} PRIVATE _GNU_SOURCE)
endforeach()
# Third-party code we do not maintain: build it quietly so our own warnings are
# the ones visible, but keep it under the sanitizers. -fno-strict-aliasing
# compiles the engine as the board does (its build_opt.h applies the flag to
# every source there; here only QuickJS needs it). See engine-notes.md, Trap 5.
target_compile_options(host_quickjs PRIVATE -w -fno-strict-aliasing)
target_compile_options(host_quickjs_arenas PRIVATE -w -fno-strict-aliasing -fno-sanitize=address)
target_compile_options(host_quickjs_bare PRIVATE -w -fno-strict-aliasing -fno-sanitize=all)

# ---- the binding layer + stubs ---------------------------------------------
# jsvm_app.cpp, the supervisor, is in test_app, in test_remote for the serial commands that
# read and touch the screen, and in test_wifi for the one thing it tells that module. No other suite has it behind the scripts it runs.
set(HOST_BINDINGS_SOURCES
  ${BINDINGS_DIR}/jsvm_core.cpp
  ${BINDINGS_DIR}/bindings_lv.cpp
  ${BINDINGS_DIR}/bindings_sys.cpp
  ${BINDINGS_DIR}/bindings_fs.cpp
  ${BINDINGS_DIR}/build_info.cpp
  ${BINDINGS_DIR}/fat_path.cpp
  ${BINDINGS_DIR}/tree_dump.cpp
  ${BINDINGS_DIR}/virtual_touch.cpp
  ${BINDINGS_DIR}/write_file.cpp
  stubs/host_stubs.cpp
  stubs/fs_stub.cpp
  stubs/preferences_stub.cpp
  stubs/script_call_watch.cpp
  host_harness.cpp
)
add_library(host_bindings STATIC ${HOST_BINDINGS_SOURCES})
add_library(host_bindings_wifi STATIC ${HOST_BINDINGS_SOURCES} ${BINDINGS_DIR}/bindings_wifi.cpp)
add_library(host_bindings_heap STATIC ${HOST_BINDINGS_SOURCES})
add_library(host_bindings_arenas STATIC ${HOST_BINDINGS_SOURCES})
add_library(host_bindings_bare STATIC ${HOST_BINDINGS_SOURCES})
target_compile_definitions(host_bindings PUBLIC JSVM_WITH_WIFI=0)
target_compile_definitions(host_bindings_heap PUBLIC JSVM_WITH_WIFI=0)
target_compile_definitions(host_bindings_arenas PUBLIC JSVM_WITH_WIFI=0)
target_compile_definitions(host_bindings_bare PUBLIC JSVM_WITH_WIFI=0)
target_compile_definitions(host_bindings_wifi PUBLIC JSVM_WITH_WIFI=1)
# -Wall -Wextra, so "third-party built quietly, ours not" is actually true rather
# than everything being built with Ubuntu's bare defaults.
#
# -Wno-unused-parameter is the one exclusion, and it is not laziness: QuickJS's
# JSCFunction signature is fixed, so a binding that ignores an argument it is
# obliged to accept (js_timer_stop takes ctx and does not need it) is correct code.
# The alternative would be editing firmware to silence a host-only diagnostic,
# which is exactly the tail wagging the dog this target must avoid.
#
# Not -Werror either: the binding layer targets a 32-bit machine, so a host warning
# about width is information rather than grounds to fail a build.
foreach(lib host_bindings host_bindings_wifi host_bindings_heap host_bindings_arenas host_bindings_bare)
  target_compile_options(${lib} PRIVATE -Wall -Wextra -Wno-unused-parameter)
  # The C library here advises against readdir_r(), which is the better one in ESP-IDF's.
  set_source_files_properties(${BINDINGS_DIR}/fat_path.cpp PROPERTIES COMPILE_OPTIONS -Wno-deprecated-declarations)
  # Not part of -fsanitize=undefined, and scripts hand the layer doubles: a NaN or an
  # out-of-range number cast to an int without a check gives whatever the CPU does,
  # which is not the same here as on the ESP32.
  if(lib STREQUAL host_bindings_bare)
    target_compile_options(${lib} PRIVATE -fno-sanitize=all)
  else()
    target_compile_options(${lib} PRIVATE -fsanitize=float-cast-overflow)
  endif()
  target_include_directories(${lib} PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs
    ${BINDINGS_DIR}
  )
  if(lib STREQUAL host_bindings_heap)
    target_link_libraries(${lib} PUBLIC host_quickjs lvgl_heap)
  elseif(lib STREQUAL host_bindings_arenas)
    target_link_libraries(${lib} PUBLIC host_quickjs_arenas lvgl)
  elseif(lib STREQUAL host_bindings_bare)
    target_link_libraries(${lib} PUBLIC host_quickjs_bare lvgl)
  else()
    target_link_libraries(${lib} PUBLIC host_quickjs lvgl)
  endif()
  target_compile_definitions(${lib} PUBLIC JSVM_WITH_SYS=1 JSVM_WITH_FS=1 JSVM_NO_BUILD_STAMP)
  # fs_stub.cpp answers all but the last for the files of its filesystems, and host_stubs.cpp
  # that one from the clock that the tests move.
  target_link_options(${lib} INTERFACE -Wl,--wrap=open,--wrap=write,--wrap=close,--wrap=pread,--wrap=fstat,--wrap=stat
                      -Wl,--wrap=ftruncate,--wrap=opendir,--wrap=readdir_r,--wrap=closedir,--wrap=gettimeofday)
  # With _FORTIFY_SOURCE, which Ubuntu's compiler turns on, pread() is a call of another name.
  target_compile_options(${lib} PRIVATE -U_FORTIFY_SOURCE)
  # As in the Arduino core. PRIVATE, so that a suite sees what write_file.h does without it.
  target_compile_definitions(${lib} PRIVATE CONFIG_WL_SECTOR_SIZE=4096)
  # What the layer uses of the engine that can run script, and what turns a name into an atom:
  # see stubs/script_call_watch.cpp.
  foreach(fn NewContext Eval Call ExecutePendingJob GetProperty GetPropertyStr GetPropertyUint32
          SetPropertyStr SetPropertyUint32 ToCStringLen2 ToInt32 ToInt64 ToFloat64 NewAtom NewAtomLen)
    target_link_options(${lib} INTERFACE -Wl,--wrap=JS_${fn})
  endforeach()
endforeach()

# ---- tests ------------------------------------------------------------------
enable_testing()

# One binary per suite: a crash under ASan takes the process down, so separate
# binaries mean one failing suite still lets the others report.
#
# test_runaway_arenas is test_runaway once more, with the engine that has its own pages.
# Under ASan every small allocation goes through a hook that looks at the time, which would
# hide a native function that does not ask for it.
#
# test_depth_levels is test_depth with nothing of it, the engine or the layer under a sanitizer,
# so that a C frame is as large beside one of JavaScript as it is on the board.
foreach(suite test_ownership test_props test_reentrancy test_reuse test_reload test_exit test_runaway
        test_runaway_arenas test_timers test_app test_remote
        test_modules test_wifi test_wifi_retry test_depth test_depth_levels test_degenerate test_lvgl_memory
        test_memory test_memory_arenas test_screen test_rejections)
  if(suite STREQUAL test_runaway_arenas)
    add_executable(${suite} tests/test_runaway.cpp)
    target_compile_definitions(${suite} PRIVATE SUITE="test_runaway_arenas")
  elseif(suite STREQUAL test_depth_levels)
    add_executable(${suite} tests/test_depth.cpp)
    target_compile_options(${suite} PRIVATE -fno-sanitize=all)
    target_compile_definitions(${suite} PRIVATE DEPTH_LEVELS=1)
  else()
    add_executable(${suite} tests/${suite}.cpp)
  endif()
  if(suite STREQUAL test_app OR suite STREQUAL test_remote OR suite STREQUAL test_wifi)
    target_sources(${suite} PRIVATE ${BINDINGS_DIR}/jsvm_app.cpp)
  endif()
  if(suite STREQUAL test_wifi)
    target_link_libraries(${suite} PRIVATE host_bindings_wifi)
  elseif(suite STREQUAL test_lvgl_memory)
    target_link_libraries(${suite} PRIVATE host_bindings_heap)
  elseif(suite MATCHES "_arenas$")
    target_link_libraries(${suite} PRIVATE host_bindings_arenas)
  elseif(suite STREQUAL test_depth_levels)
    target_link_libraries(${suite} PRIVATE host_bindings_bare)
  else()
    target_link_libraries(${suite} PRIVATE host_bindings)
  endif()
  if(suite STREQUAL test_props)  # which looks at the angle that LVGL is asked for
    target_link_options(${suite} PRIVATE -Wl,--wrap=lv_arc_set_rotation)
  endif()
  if(suite STREQUAL test_memory)
    # Linked in place of the library's own, which knows of no build.
    target_sources(${suite} PRIVATE ${BINDINGS_DIR}/build_info.cpp)
    target_compile_definitions(${suite} PRIVATE
      JSVM_BUILD_COMMIT="abc1234-dirty" JSVM_BUILD_TIME="2026-12-30T21:06:05Z")
  endif()
  if(suite STREQUAL test_modules)
    # Also in place of the library's own: a copy with a build_stamp.h beside it, as the
    # source has while flash.ps1 compiles. This suite holds that no build is known.
    set(STAMPED_DIR ${CMAKE_CURRENT_BINARY_DIR}/stamped)
    configure_file(${BINDINGS_DIR}/build_info.cpp ${STAMPED_DIR}/build_info.cpp COPYONLY)
    file(WRITE ${STAMPED_DIR}/build_stamp.h
      "#define JSVM_BUILD_COMMIT \"1234567\"\n#define JSVM_BUILD_TIME \"2026-01-01T00:00:00Z\"\n")
    target_sources(${suite} PRIVATE ${STAMPED_DIR}/build_info.cpp)
  endif()
  # The suites need the warning flags too: host_bindings sets them PRIVATE, so
  # they do not propagate, and test code that nothing checks is how a suite ends
  # up asserting something other than what it reads as asserting.
  target_compile_options(${suite} PRIVATE -Wall -Wextra -Wno-unused-parameter)
  target_compile_definitions(${suite} PRIVATE
    BINDINGS_PATH="${BINDINGS_DIR}"
    UI_RUNTIME_PATH="${FIRMWARE_DIR}/../app/lib/ui.js"
    BINDING_API_PATH="${FIRMWARE_DIR}/../docs/binding-api.md"
    DEPTH_PROBE_PATH="${FIRMWARE_DIR}/../app/depth-probe.js")
  add_test(NAME ${suite} COMMAND ${suite})
  # halt_on_error keeps the first report as the failure rather than letting a
  # cascade bury it; detect_leaks is the point of the reload suite.
  # The time limit is for a layout that never settles, which hangs a suite. The slowest one
  # takes up to 4 minutes on a CI runner.
  set_tests_properties(${suite} PROPERTIES
    TIMEOUT 600
    ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:abort_on_error=0;UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1")
endforeach()
