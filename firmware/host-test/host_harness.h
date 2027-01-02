// host_harness.h — bringing LVGL up headless, and the test vocabulary.
//
// The harness owns the parts of a board sketch that are not the binding layer:
// an LVGL display, a tick source, and the three jsvm_host_* hooks. Tests then
// drive jsvm_start()/jsvm_pump()/jsvm_stop() exactly as loop() does.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string>

// Creates the LVGL display (a null driver writing into a plain buffer, no SDL
// and no display libraries in CI) at the panel's landscape 320x172, taken from
// the board's own SCREEN_W/SCREEN_H. The resolution matters: percentage sizes and
// alignment resolve against it, so a layout assertion here means the same thing
// it would on the panel.
void host_lvgl_begin();

// Tears LVGL back down. Frees the display and its buffers so a leak in the
// harness itself cannot be mistaken for one in the binding layer.
void host_lvgl_end();

// Advances the clock by `ms` and lets LVGL act on it: runs due lv_timers, so a
// JS timer created with lv.timer() actually fires, and pumps the promise queue
// the way jsvm_app_service() does on the board. This is the host's loop().
void host_tick(uint32_t ms);

// Runs LVGL and the job queue without moving the clock, for asserting on what a
// script did at evaluation time.
void host_settle();

// How often script was started outside of a JsvmScriptCall since the last time this was
// asked. A suite that ends with any fails. See stubs/script_call_watch.cpp.
int host_calls_outside();

// How often JS_GetPropertyStr(), JS_NewAtom() and JS_NewAtomLen() were called from outside of
// the engine, each of which has it look for the atom of a name given as text, or make it. Only
// goes up. No other function that takes a name so is counted: not JS_SetPropertyStr(),
// JS_ValueToAtom(), JS_NewAtomString() or JS_GetPropertyValue() with a string for its key. And
// a call is seen only if it is made, so a test that gives no value for a prop learns of the
// names every call asks for, and not of one that is asked for while a value is converted.
// Also in stubs/script_call_watch.cpp.
size_t host_names_looked_for();

// Frames LVGL has handed to the display so far.
int host_frames();

// What the host hooks report, so a test can set a battery voltage or an FPS and
// check what a script reads back.
void host_set_fps(uint32_t fps);
void host_set_battery(float volts);
uint8_t host_backlight();          // last value sys.backlight() set
int host_backlight_call_count();
void host_hooks_reset();
