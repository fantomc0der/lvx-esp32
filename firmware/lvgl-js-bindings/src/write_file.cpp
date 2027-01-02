// write_file.cpp — for fs.write(), fs.append() and an upload.
//
// Not through the core's File: that keeps the last 4 KB in a buffer of its own until it
// is closed, and its close() returns nothing, so neither a full card nor an error of the
// card is ever heard of. The calls under it say both. A full filesystem is an error of
// write(), and close() is where FatFs writes the last sector and the directory entry.

#include "write_file.h"

#include <Arduino.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <vector>

#include "fat_path.h"
#include "js_bindings.h"

const char kJsvmControlCharInPath[] = "path has a control character in it, and the filesystem would end it there";

bool jsvm_has_control_char(const char *text, size_t len) {
  return std::any_of(text, text + len, [](unsigned char c) { return c < ' '; });
}

const char *jsvm_path_refusal(const char *path, size_t len, size_t most) {
  if (jsvm_has_control_char(path, len)) return kJsvmControlCharInPath;
  return len > most ? "path is too long, and the filesystem would cut it" : nullptr;
}

char *jsvm_full_path(fs::FS &fs, const char *path) {
  const char *mount = fs.mountpoint();
  if (!mount) return nullptr;
  const size_t mount_len = strlen(mount);
  char *full = static_cast<char *>(malloc(mount_len + strlen(path) + 1));
  if (!full) return nullptr;
  memcpy(full, mount, mount_len);
  strcpy(full + mount_len, path);
  return full;
}

// Not with the core's exists(), which opens the file, and so takes one that cannot be opened
// for one that is not there. stat() only looks the name up, and says why it found none. FatFs
// has ENOENT for a name or a folder that is not there, and EINVAL for a name that no file can
// have. Anything else is an error on the way there.
bool jsvm_may_exist(fs::FS &fs, const char *path) {
  char *full = jsvm_full_path(fs, path);
  if (!full) return true;
  struct stat st;
  const bool gone = stat(full, &st) != 0 && (errno == ENOENT || errno == EINVAL);
  free(full);
  return !gone;
}

// Puts a text in the place of an old one, where both fit into the first sector of the file.
// Emptying the file first and filling it again is seven sectors for FatFs: the directory
// entry, both copies of the FAT, the text, both copies again and the entry again. This is
// two, the text and the entry, and none for the text that is there already. On the flash
// partition each of them is erased and written again, which takes about 40 ms.
//
// The text and what covers the rest of the old one go into the sector in one piece. So when
// the power goes before the entry has the new size, spaces are behind the new text and never
// the end of the old one.
//
// False means that nothing was changed, because the file is not there, is larger or cannot
// be read. Otherwise *ok says whether the text is in it.
static bool write_in_place(const char *full, const char *data, size_t len, size_t sector, bool *ok) {
  const int fd = open(full, O_RDWR);
  if (fd < 0) return false;
  struct stat st;
  const size_t old = fstat(fd, &st) == 0 ? st.st_size : SIZE_MAX;
  const size_t all = std::max(old, len);
  char *buf = all <= sector ? static_cast<char *>(malloc(all)) : nullptr;
  if (!buf || pread(fd, buf, old, 0) != static_cast<ssize_t>(old)) {
    free(buf);
    close(fd);
    return false;
  }
  bool done = old == len && memcmp(buf, data, len) == 0;
  if (!done) {
    memcpy(buf, data, len);
    memset(buf + len, ' ', all - len);
    done = write(fd, buf, all) == static_cast<ssize_t>(all) && (all == len || ftruncate(fd, len) == 0);
  }
  free(buf);
  const bool closed = close(fd) == 0;
  *ok = closed && done;
  return true;
}

bool jsvm_write_file(fs::FS &fs, const char *path, const char *data, size_t len, bool append, size_t sector) {
  char *full = jsvm_full_path(fs, path);
  if (!full) return false;
  bool ok = false;
  if (!append && len && write_in_place(full, data, len, sector, &ok)) {
    free(full);
    return ok;
  }
  const int fd = open(full, O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0666);
  free(full);
  if (fd < 0) return false;

  // In pieces, because a megabyte takes 9 s in flash, and the watchdog is not to take a long text
  // for a hang. FatFs holds back a sector that is not full, so none is written twice.
  size_t done = 0;
  while (done < len) {
    const ssize_t n = write(fd, data + done, std::min<size_t>(len - done, 64 * 1024));
    if (n <= 0) break;
    done += n;
    jsvm_feed_watchdog();
  }
  const bool closed = close(fd) == 0;
  return closed && done == len;
}

// What comes behind the name of a file until it has that name. All of a new one is written
// as kNew. One that is to replace a file goes on to kOver once it is whole, and only then
// is the old one removed. So whatever has kOver is whole, and if the file it is for is
// gone, that was removed for it. None ends in .js, or the launcher would list it.
static const char kOver[] = ".upload-over";
static const char kNew[] = ".upload-new";
static_assert(sizeof(kOver) - 1 == kJsvmMaxPath - kJsvmMaxUploadPath && sizeof(kNew) <= sizeof(kOver), "kJsvmMaxUploadPath");

bool jsvm_is_upload_name(const char *path) {
  // To FAT upper case is the same as lower case, and a slash, a dot or a space at the end is
  // no part of a name.
  size_t len = strlen(path);
  while (len && strchr("/\\. ", path[len - 1])) len--;
  for (const char *suffix : {kOver, kNew}) {
    const size_t n = strlen(suffix);
    if (len >= n && strncasecmp(path + len - n, suffix, n) == 0) return true;
  }
  return false;
}

bool jsvm_replace_file(fs::FS &fs, const char *path, const char *data, size_t len, const char *prefix) {
  String temp(path), over(path);
  if (!temp.concat(kNew) || !over.concat(kOver)) return false;
  // A folder at any of the three is somebody's, and remove() takes an empty one too. So this
  // is before anything is changed.
  for (const char *place : {path, temp.c_str(), over.c_str()}) {
    if (!fs.open(place).isDirectory()) continue;
    Serial.printf("[fs] %s%s is a folder, and in the way of the upload\n", prefix, place);
    return false;
  }
  const bool there = jsvm_may_exist(fs, path);
  // One that an error left is in the way of the next. While the file itself is there nobody
  // needs it, and otherwise it stays until that is. One that cannot be opened is not removed.
  const bool stale = fs.exists(over.c_str());
  // Nor is a file replaced that cannot be opened, or if that cannot be told.
  const char *shut = !there ? nullptr : !fs.exists(path) ? path
                   : !stale && jsvm_may_exist(fs, over.c_str()) ? over.c_str() : nullptr;
  if (shut) {
    Serial.printf("[fs] %s%s cannot be opened, and is in the way of the upload\n", prefix, shut);
    return false;
  }
  if (there && stale) fs.remove(over.c_str());
  if (!jsvm_write_file(fs, temp.c_str(), data, len, false, kJsvmCardSector) || !fs.rename(temp.c_str(), there ? over.c_str() : path)) {
    fs.remove(temp.c_str());
    return false;
  }
  if (!there) {
    if (stale) fs.remove(over.c_str());
    return true;
  }
  // rename() replaces nothing on FAT, so the old file goes first, and if it does not go the
  // rename fails too. What an error leaves from here on stays for jsvm_finish_files(),
  // because the new file may be the only one.
  fs.remove(path);
  return fs.rename(over.c_str(), path);
}

void jsvm_finish_files(fs::FS &fs, const char *dir, const char *prefix) {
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
    // Not with jsvm_may_exist(): an old file that is there and cannot be opened must not cost
    // the new one, which may be the only one that can be read. rename() replaces nothing, so
    // both stay then, and the next start tries again. So do they if what is found there is
    // another file, which has the same short name.
    const bool whole = over && (jsvm_follow_path(fs, path.c_str(), false) != JsvmPath::kNamed || !fs.exists(path.c_str()));
    const bool ok = whole ? fs.rename(temp.c_str(), path.c_str()) : fs.remove(temp.c_str());
    Serial.printf("[app] an upload to %s%s was cut off, %s%s\n", prefix, path.c_str(),
                  whole ? "putting the new file in place" : "removing what came of it", ok ? "" : " FAILED");
  }
}
