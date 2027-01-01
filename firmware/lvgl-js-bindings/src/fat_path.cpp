// fat_path.cpp — what FatFs takes a path for. The names are those of ff.c in ESP-IDF.

#include "fat_path.h"

#include <dirent.h>
#include <errno.h>
#include <ff.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "write_file.h"

const char kJsvmNameTaken[] = "another file or folder there has the same short name, and the filesystem cannot hold both";

static_assert(FF_CODE_PAGE == 850, "kUpper is for code page 850");

// The upper half of code page 850 in upper case, as create_name() has it: TBL_CT850. This is
// where an accent is lost, since most letters with one have the letter without it here.
static const uint8_t kUpper[128] = {
    0x43, 0x55, 0x45, 0x41, 0x41, 0x41, 0x41, 0x43, 0x45, 0x45, 0x45, 0x49, 0x49, 0x49, 0x41, 0x41,
    0x45, 0x92, 0x92, 0x4F, 0x4F, 0x4F, 0x55, 0x55, 0x59, 0x4F, 0x55, 0x4F, 0x9C, 0x4F, 0x9E, 0x9F,
    0x41, 0x49, 0x4F, 0x55, 0xA5, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF,
    0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0x41, 0x41, 0x41, 0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF,
    0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0x41, 0x41, 0xC8, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF,
    0xD1, 0xD1, 0x45, 0x45, 0x45, 0x49, 0x49, 0x49, 0x49, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0x49, 0xDF,
    0x4F, 0xE1, 0x4F, 0x4F, 0x4F, 0x4F, 0xE6, 0xE8, 0xE8, 0x55, 0x55, 0x55, 0x59, 0x59, 0xEE, 0xEF,
    0xF0, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF};

static const char kSeparators[] = "/\\";

namespace {

// A name of a file or folder, if it is not too long to be a short one.
class Name {
 public:
  // False if it is longer than that, or not UTF-8.
  bool read(const char *text, size_t len) {
    while (len && strchr(" .", text[len - 1])) len--;  // FatFs drops these
    for (len_ = 0; len; len_++) {
      const unsigned char lead = *text++;
      const int more = lead < 0x80 ? 0 : (lead & 0xE0) == 0xC0 ? 1 : (lead & 0xF0) == 0xE0 ? 2 : -1;
      len--;
      // What takes four bytes is in no code page, and so in no short name.
      if (more < 0 || len < static_cast<size_t>(more) || len_ == kMost) return false;
      WCHAR c = more ? lead & (0x3F >> more) : lead;
      for (int i = 0; i < more; i++, len--) {
        if ((*text & 0xC0) != 0x80) return false;
        c = c << 6 | (*text++ & 0x3F);
      }
      units_[len_] = c;
    }
    return true;
  }

  // As cmp_lfn() compares two long names.
  bool is(const Name &other) const {
    for (size_t i = 0; i < len_ && len_ == other.len_; i++)
      if (ff_wtoupper(units_[i]) != ff_wtoupper(other.units_[i])) return false;
    return len_ == other.len_;
  }

  // Makes the short name that create_name() makes. False for a name that loses something by
  // it, which is NS_LOSS there: dir_find() then looks for the long name only.
  bool shorten() {
    size_t dot = len_;
    while (dot && units_[dot - 1] != '.') dot--;
    if (!len_ || dot == 1) return false;
    memset(short_, ' ', sizeof(short_));
    size_t at = 0, end = 8;
    for (size_t i = 0; i < len_; i++) {
      WCHAR c = units_[i];
      if (i + 1 == dot) {
        at = 8;
        end = 11;
        continue;
      }
      if (at == end || (c < 0x80 && strchr(" .+,;=[]\"*:<>?|\x7f", c))) return false;
      if (c >= 0x80) {
        c = ff_uni2oem(c, FF_CODE_PAGE);
        if (!c) return false;
        c = kUpper[c & 0x7F];
      } else if (c >= 'a' && c <= 'z') {
        c -= 'a' - 'A';
      }
      short_[at++] = c;
    }
    return true;
  }

  bool has_short_name_of(const Name &other) const { return memcmp(short_, other.short_, sizeof(short_)) == 0; }

 private:
  static constexpr size_t kMost = 12;
  WCHAR units_[kMost];
  size_t len_ = 0;
  uint8_t short_[11];
};

}  // namespace

// For the part of the path `full` that begins at `at` and ends where `full` does.
static JsvmPath find_part(char *full, char *at, const Name &asked, const std::function<bool()> &go_on) {
  const char first = *at;
  *at = '\0';
  DIR *d = opendir(full);
  *at = first;
  if (!d) return errno == ENOENT || errno == EINVAL ? JsvmPath::kNamed : JsvmPath::kUnknown;
  JsvmPath found = JsvmPath::kNamed;
  bool all = false;
  // In the order in which FatFs looks through them, and it takes the first that fits. So on a
  // card that a PC wrote both names to, the one that comes first is in the way of the other.
  // Not with readdir(), which ESP-IDF has keep a copy of each entry for the next stat(). That
  // takes longer than all the rest, and stat() would find a file that was removed since.
  for (size_t n = 1;; n++) {
    dirent entry, *next;
    if (readdir_r(d, &entry, &next) != 0) {
      found = JsvmPath::kUnknown;
      break;
    }
    if (!next) {
      all = true;
      break;
    }
    Name name;
    if (name.read(entry.d_name, strlen(entry.d_name))) {
      if (name.is(asked)) break;
      if (name.shorten() && name.has_short_name_of(asked)) {
        found = JsvmPath::kTaken;
        break;
      }
    }
    if (n % 32 == 0 && go_on && !go_on()) {
      found = JsvmPath::kUnknown;
      break;
    }
  }
  closedir(d);
  if (!all) return found;
  // No such name. If there is something all the same, it was found by the short name that was
  // made for a long one.
  struct stat st;
  if (stat(full, &st) == 0) return JsvmPath::kTaken;
  return errno == ENOENT || errno == EINVAL ? JsvmPath::kNamed : JsvmPath::kUnknown;
}

JsvmPath jsvm_follow_path(fs::FS &fs, const char *path, bool folder, const std::function<bool()> &go_on) {
  char *full = jsvm_full_path(fs, path);
  if (!full) return JsvmPath::kUnknown;
  JsvmPath found = JsvmPath::kNamed;
  for (char *at = full + strlen(full) - strlen(path); found == JsvmPath::kNamed;) {
    at += strspn(at, kSeparators);
    if (!*at) break;
    char *const end = at + strcspn(at, kSeparators);
    Name asked;
    if (asked.read(at, end - at) && asked.shorten()) {
      const char after = *end;
      *end = '\0';
      found = find_part(full, at, asked, go_on);
      *end = after;
      if (found == JsvmPath::kTaken && end[strspn(end, kSeparators)]) found = JsvmPath::kNothing;
    }
    at = end;
  }
  struct stat st;
  if (folder && found == JsvmPath::kNamed && stat(full, &st) == 0 && !S_ISDIR(st.st_mode)) found = JsvmPath::kNothing;
  free(full);
  return found;
}

size_t jsvm_path_length(const char *path, size_t len) {
  while (len > 1 && strchr(kSeparators, path[len - 1])) len--;
  return len;
}
