// write_file.h — putting a text into a file, and knowing that it is there.
#pragma once

#include <FS.h>

// What FatFs writes in one piece: on a card, and on a flash partition, where the core is
// built with one of the two sizes that wear levelling has. A core that does not say which
// gets the smaller, because one that is too large is not safe: see jsvm_write_file().
constexpr size_t kJsvmCardSector = 512;
#ifdef CONFIG_WL_SECTOR_SIZE
constexpr size_t kJsvmFlashSector = CONFIG_WL_SECTOR_SIZE;
#else
constexpr size_t kJsvmFlashSector = 512;
#endif

// Writes len bytes to the file, or adds them at its end. The path is absolute and has
// no "flash:" in front. True means that the filesystem took every byte and closed the
// file without an error, or that the file held just these bytes already. After a false the
// file may hold a part of them. A sector may be given as smaller than it is, never as
// larger: a file that fits into one is written over in place, and in two pieces it could be
// left with the front of the new text and the end of the old one.
bool jsvm_write_file(fs::FS &fs, const char *path, const char *data, size_t len, bool append, size_t sector);

// False only if the filesystem says that there is nothing at this path. So it is true for a
// file that cannot be opened, for a folder, and when an error keeps the filesystem from
// telling. The path is as for jsvm_write_file().
bool jsvm_may_exist(fs::FS &fs, const char *path);

// Writes a file so that its path never leads to a part of it: under another name beside
// it, which takes its place once it is whole. That needs room for both. Whatever stops it,
// the old file is still there or the new one is, after jsvm_finish_files() at the latest.
// Changes nothing if a folder has the path or one of the other names, or if there is a file
// at the path and it, or what an earlier one left to replace it, cannot be opened. Says so on
// Serial, with the prefix in front of the path of what is in the way: "flash:", or "" for
// the card.
bool jsvm_replace_file(fs::FS &fs, const char *path, const char *data, size_t len, const char *prefix);

// Whether this is a name that jsvm_replace_file() gives a file for as long as it is not done.
// Scripts and uploads may put no file and no directory there, wherever it is:
// jsvm_finish_files() goes by the name alone, the directory of a pinned app can be any, and
// a directory would be in the way of the next upload.
bool jsvm_is_upload_name(const char *path);

// For each jsvm_replace_file() in this directory that the power or an error cut off: puts
// the new file in its place if the old one is gone, and removes it otherwise. Says so on
// Serial, with the prefix in front of the path as above. For a time when nothing is being
// written, which is the start of the board.
void jsvm_finish_files(fs::FS &fs, const char *dir, const char *prefix);
