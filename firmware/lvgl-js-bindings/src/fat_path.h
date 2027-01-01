// fat_path.h — whether FatFs finds what a path names, or something else.
#pragma once

#include <FS.h>

#include <functional>

// FatFs compares a name with the long names in a folder and with the short ones, of 8 and 3
// characters. Those have no accents, and one that is made for a long name can be asked for as
// well. So it takes /cafe.txt for a /café.txt, and /CAFE-L~1.TXT for a /cafe-list.txt. A PC
// gives other short names, so a card that it wrote to can have a /café.txt beside a /cafe.txt.
enum class JsvmPath {
  kNamed,    // what it finds is what the path names, or it finds nothing
  kTaken,    // it finds another file or folder, and so can make none with this name
  kNothing,  // there is nothing that the path names, and there can be nothing: a folder above
             // is another, or what should be a folder is a file
  kUnknown,  // the filesystem gives an error, or `go_on` said no
};

// Changes nothing. The path is absolute and has no "flash:" in front; `folder` is for one
// that had a slash at its end, which must lead to a folder if it leads anywhere. A folder is
// read through for each part of the path that has the form of a short name, and only for
// those. `go_on` is asked before each of these and now and then while it lasts.
JsvmPath jsvm_follow_path(fs::FS &fs, const char *path, bool folder, const std::function<bool()> &go_on = nullptr);

// How long the path is without the slashes at its end, of which the root keeps one.
size_t jsvm_path_length(const char *path, size_t len);

// What is said of a path that is kTaken.
extern const char kJsvmNameTaken[];
