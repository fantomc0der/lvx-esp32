// write_file.cpp — for fs.write(), fs.append() and an upload.
//
// Not through the core's File: that keeps the last 4 KB in a buffer of its own until it
// is closed, and its close() returns nothing, so neither a full card nor an error of the
// card is ever heard of. The calls under it say both. A full filesystem is an error of
// write(), and close() is where FatFs writes the last sector and the directory entry.

#include "write_file.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
