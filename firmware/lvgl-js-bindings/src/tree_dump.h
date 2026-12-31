// tree_dump.h — the `tree` serial command: what is on the screen, for a program to read.
#pragma once

// Prints the widgets of the active screen and then those of LVGL's top layer, where the
// supervisor draws, one JSON object to a line, between two lines that start with "[tree]".
// `args` is what follows the command's name: nothing, or the number of the widget to start
// with. `app` is whose screen it is. The format is documented in docs/build-and-deploy.md.
//
// Runs no script, and changes nothing but that a layout which is due is worked out now
// rather than with the next frame.
void jsvm_tree_command(const char *args, const char *app);
