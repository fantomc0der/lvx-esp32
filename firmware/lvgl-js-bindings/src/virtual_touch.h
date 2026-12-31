// virtual_touch.h — the `touch` serial commands: a finger that a program moves.
#pragma once

// Makes the LVGL input device behind the commands. It is the layer's own, beside whatever
// the sketch registered, and does nothing until a command comes. Once, after LVGL is up.
void jsvm_touch_begin();

// Carries out one command, or says why not. `args` is what follows "touch". They are
// documented in docs/build-and-deploy.md.
void jsvm_touch_command(const char *args);

// Takes the finger off whatever it is on, so that nothing hears a click of it, and says
// `why`, a string literal. Does nothing if no gesture is under way and it is not down.
void jsvm_touch_stop(const char *why);

// Says what has come of a command, once LVGL has seen all of it. Last in each pass of
// loop(), so that everything the gesture led to in that pass is there by then.
void jsvm_touch_service();
