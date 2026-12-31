// write_file.cpp — for fs.write(), fs.append() and an upload.
//
// Not through the core's File: that keeps the last 4 KB in a buffer of its own until it
// is closed, and its close() returns nothing, so neither a full card nor an error of the
// card is ever heard of. The calls under it say both. A full filesystem is an error of
// write(), and close() is where FatFs writes the last sector and the directory entry.

#include "write_file.h"

#include <Arduino.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <vector>

bool jsvm_write_file(fs::FS &fs, const char *path, const char *data, size_t len, bool append) {
  const char *mount = fs.mountpoint();
  if (!mount) return false;
  const size_t mount_len = strlen(mount);
  // A script decides how long the path is, so this may not fit.
  char *full = static_cast<char *>(malloc(mount_len + strlen(path) + 1));
  if (!full) return false;
  memcpy(full, mount, mount_len);
  strcpy(full + mount_len, path);
  const int fd = open(full, O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0666);
  free(full);
  if (fd < 0) return false;

  size_t done = 0;
  while (done < len) {
    const ssize_t n = write(fd, data + done, len - done);
    if (n <= 0) break;
    done += n;
  }
  const bool closed = close(fd) == 0;
  return closed && done == len;
}

// What comes behind the name of a file until all of it is there. Which of the two it is
// says whether there was a file of that name when the writing began. So one that was there
// and is not any more was removed for a new one that is whole. None ends in .js, or the
// launcher would list it.
static const char kOver[] = ".upload-over";
static const char kNew[] = ".upload-new";

bool jsvm_replace_file(fs::FS &fs, const char *path, const char *data, size_t len) {
  const bool there = fs.exists(path);
  if (there) {
    // remove() takes an empty directory too.
    File f = fs.open(path);
    const bool is_dir = f && f.isDirectory();
    if (f) f.close();
    if (is_dir) return false;
  }
  String temp(path);
  if (!temp.concat(there ? kOver : kNew)) return false;
  if (!jsvm_write_file(fs, temp.c_str(), data, len, false)) {
    fs.remove(temp.c_str());
    return false;
  }
  // rename() replaces nothing on FAT, so the old file goes first, and if it does not go the
  // rename fails too. What an error leaves from here on stays for jsvm_finish_files(),
  // because the new file may be the only one.
  if (there) fs.remove(path);
  return fs.rename(temp.c_str(), path);
}

void jsvm_finish_files(fs::FS &fs, const char *dir) {
  File d = fs.open(dir);
  // All of them first, since FAT gives no promise about a directory that changes while it
  // is read. By name alone, because opening each file would take long in a full directory.
  std::vector<String> left;
  bool is_dir = false;
  for (String name = d.getNextFileName(&is_dir); !name.isEmpty(); name = d.getNextFileName(&is_dir)) {
    if (!is_dir && (name.endsWith(kOver) || name.endsWith(kNew))) left.push_back(name);
  }
  d.close();
  for (const String &temp : left) {
    const bool over = temp.endsWith(kOver);
    String path(temp);
    path.remove(path.length() - strlen(over ? kOver : kNew));
    const bool whole = over && !fs.exists(path.c_str());
    const bool ok = whole ? fs.rename(temp.c_str(), path.c_str()) : fs.remove(temp.c_str());
    Serial.printf("[app] an upload to %s was cut off, %s%s\n", path.c_str(),
                  whole ? "putting the new file in place" : "removing what came of it", ok ? "" : " FAILED");
  }
}
