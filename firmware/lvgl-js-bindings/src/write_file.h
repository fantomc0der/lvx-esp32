// write_file.h — putting a text into a file, and knowing that it is there.
#pragma once

#include <FS.h>

// Writes len bytes to the file, or adds them at its end. The path is absolute and has
// no "flash:" in front. True means that the filesystem took every byte and closed the
// file without an error. After a false the file may hold a part of them.
bool jsvm_write_file(fs::FS &fs, const char *path, const char *data, size_t len, bool append);

// Writes a file so that its path never leads to a part of it: under another name beside
// it, which takes its place once it is whole. That needs room for both. Whatever stops it,
// the old file is still there or the new one is, after jsvm_finish_files() at the latest.
bool jsvm_replace_file(fs::FS &fs, const char *path, const char *data, size_t len);

// Whether this is a name that jsvm_replace_file() gives a file for as long as it is not done.
// Scripts and uploads may put no file and no directory there, wherever it is:
// jsvm_finish_files() goes by the name alone, the directory of a pinned app can be any, and
// a directory would be in the way of the next upload.
bool jsvm_is_upload_name(const char *path);

// For each jsvm_replace_file() in this directory that the power or an error cut off: puts
// the new file in its place if the old one is gone, and removes it otherwise. Says so on
// Serial. For a time when nothing is being written, which is the start of the board.
void jsvm_finish_files(fs::FS &fs, const char *dir);
