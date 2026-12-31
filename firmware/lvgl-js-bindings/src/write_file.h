// write_file.h — putting a text into a file, and knowing that it is there.
#pragma once

#include <FS.h>

// Writes len bytes to the file, or adds them at its end. The path is absolute and has
// no "flash:" in front. True means that the filesystem took every byte and closed the
// file without an error. After a false the file may hold a part of them.
bool jsvm_write_file(fs::FS &fs, const char *path, const char *data, size_t len, bool append);
