// fs_stub.cpp — the in-memory filesystem behind FS.h.

#include "FS.h"
#include "Arduino.h"
#include "host_serial.h"
#include "esp_timer.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wctype.h>

#include <algorithm>
#include <cstdarg>
#include <cstring>
#include <set>

#include "ff.h"

namespace fs {

// ---------------------------------------------------------------- File

File::File(FS *owner, std::string path, bool is_dir, std::vector<uint8_t> *data,
           bool append)
    : owner_(owner), path_(std::move(path)), is_dir_(is_dir), valid_(true), data_(data) {
  // name() is the last path segment, matching the real File.
  const size_t slash = path_.find_last_of('/');
  name_ = (slash == std::string::npos) ? path_ : path_.substr(slash + 1);
  if (append && data_) pos_ = data_->size();
}

size_t File::read(uint8_t *buf, size_t len) {
  if (!valid_ || !data_) return 0;
  const size_t avail = data_->size() - std::min(pos_, data_->size());
  const size_t n = std::min({len, avail, std::exchange(owner_->read_limit_, SIZE_MAX)});
  if (n) memcpy(buf, data_->data() + pos_, n);
  pos_ += n;
  return n;
}

size_t File::write(const uint8_t *buf, size_t len) {
  if (!valid_ || !data_) return 0;
  if (pos_ + len > data_->size()) data_->resize(pos_ + len);
  if (len) memcpy(data_->data() + pos_, buf, len);
  pos_ += len;
  return len;
}

size_t File::size() const {
  if (!data_) return 0;
  return data_->size();
}

File File::openNextFile() {
  if (!valid_ || !is_dir_ || !owner_) return File();
  const std::vector<std::string> kids = owner_->children_of(path_);
  if (child_index_ >= kids.size()) {
    owner_->last_seen("");
    return File();
  }
  const std::string &child = kids[child_index_++];
  const bool dir = owner_->is_directory(child);
  owner_->last_seen(child.substr(child.rfind('/') + 1), dir);
  if (dir) owner_->look_at(child, nullptr), owner_->dir_path_ = child;  // the core opens each
  std::vector<uint8_t> *data = nullptr;
  if (!dir) {
    auto it = owner_->files_.find(child);
    if (it != owner_->files_.end()) data = &it->second;
  }
  return File(owner_, child, dir, data, false);
}

String File::getNextFileName(bool *is_dir) {
  File next = openNextFile();
  if (next) *is_dir = next.isDirectory();
  return String(next.path());
}

// ---------------------------------------------------------------- FS

bool FS::may_change() {
  if (changes_left_ == 0) return false;
  changes_left_--;
  return true;
}

// A name or a path in UTF-16 and in upper case, or an empty one if it is not UTF-8. FatFs takes
// a letter for its upper case if that is one unit too, and no other letter for one in ASCII.
// The C library knows a few pairs that FatFs's older table lacks.
static std::u16string in_upper_case(const std::string &text, bool as_it_is = false) {
  std::u16string out;
  for (size_t i = 0; i < text.size();) {
    const unsigned char lead = text[i++];
    const int more = lead < 0x80 ? 0 : (lead & 0xE0) == 0xC0 ? 1 : (lead & 0xF0) == 0xE0 ? 2 : (lead & 0xF8) == 0xF0 ? 3 : -1;
    if (more < 0) return {};
    char32_t c = more ? lead & (0x3F >> more) : lead;
    for (int k = 0; k < more; k++, i++) {
      if (i == text.size() || (text[i] & 0xC0) != 0x80) return {};
      c = c << 6 | (text[i] & 0x3F);
    }
    if ((more && c < 0x80) || (c >= 0xD800 && c < 0xE000) || c >= 0x110000) return {};
    if (c >= 0x10000) {
      out += static_cast<char16_t>(0xD7C0 + (c >> 10));
      out += static_cast<char16_t>(0xDC00 + (c & 0x3FF));
      continue;
    }
    out += static_cast<char16_t>(as_it_is ? c : ff_wtoupper(c));
  }
  return out;
}

// The upper half of code page 850, and which of it create_name() takes for a letter of ASCII.
static const char16_t kCodePage[] =
    u"\u00c7\u00fc\u00e9\u00e2\u00e4\u00e0\u00e5\u00e7\u00ea\u00eb\u00e8\u00ef\u00ee\u00ec\u00c4\u00c5"
    u"\u00c9\u00e6\u00c6\u00f4\u00f6\u00f2\u00fb\u00f9\u00ff\u00d6\u00dc\u00f8\u00a3\u00d8\u00d7\u0192"
    u"\u00e1\u00ed\u00f3\u00fa\u00f1\u00d1\u00aa\u00ba\u00bf\u00ae\u00ac\u00bd\u00bc\u00a1\u00ab\u00bb"
    u"\u2591\u2592\u2593\u2502\u2524\u00c1\u00c2\u00c0\u00a9\u2563\u2551\u2557\u255d\u00a2\u00a5\u2510"
    u"\u2514\u2534\u252c\u251c\u2500\u253c\u00e3\u00c3\u255a\u2554\u2569\u2566\u2560\u2550\u256c\u00a4"
    u"\u00f0\u00d0\u00ca\u00cb\u00c8\u0131\u00cd\u00ce\u00cf\u2518\u250c\u2588\u2584\u00a6\u00cc\u2580"
    u"\u00d3\u00df\u00d4\u00d2\u00f5\u00d5\u00b5\u00fe\u00de\u00da\u00db\u00d9\u00fd\u00dd\u00af\u00b4"
    u"\u00ad\u00b1\u2017\u00be\u00b6\u00a7\u00f7\u00b8\u00b0\u00a8\u00b7\u00b9\u00b3\u00b2\u25a0\u00a0";
static const struct { const char16_t *letters; char as; } kWithoutAccent[] = {
    {u"\u00e0\u00e1\u00e2\u00e3\u00e4\u00e5\u00c0\u00c1\u00c2\u00c3\u00c4\u00c5", 'A'}, {u"\u00e7\u00c7", 'C'},
    {u"\u00e8\u00e9\u00ea\u00eb\u00c8\u00c9\u00ca\u00cb", 'E'}, {u"\u00ec\u00ed\u00ee\u00ef\u0131\u00cc\u00cd\u00ce\u00cf", 'I'},
    {u"\u00f2\u00f3\u00f4\u00f5\u00f6\u00f8\u00d2\u00d3\u00d4\u00d5\u00d6\u00d8", 'O'}, {u"\u00f9\u00fa\u00fb\u00fc\u00d9\u00da\u00db\u00dc", 'U'},
    {u"\u00fd\u00ff\u00dd", 'Y'}};

// The short name of a file or folder, as create_name() makes it: 8 characters and 3, filled up
// with spaces. *loss says that something of the name is not in it.
static std::string short_name(const std::string &name, bool *loss) {
  const std::u16string text = in_upper_case(name, true);
  const size_t first = text.find_first_not_of(u' '), dot = text.rfind(u'.');
  *loss = first > 0 || text[first] == u'.';
  std::string part[2];
  for (size_t i = first; i < text.size(); i++) {
    const bool ending = dot != std::u16string::npos && i > dot;
    if (i == dot) continue;
    if (text[i] == u' ' || text[i] == u'.') { *loss = true; continue; }
    if (part[ending].size() == (ending ? 3 : 8)) { *loss = true; continue; }
    char c = static_cast<char>(toupper(text[i] & 0x7F));
    if (text[i] >= 0x80) {
      const WCHAR own = ff_uni2oem(text[i], FF_CODE_PAGE), upper = ff_uni2oem(ff_wtoupper(text[i]), FF_CODE_PAGE);
      c = static_cast<char>(own && upper ? upper : own);
      for (const auto &row : kWithoutAccent)
        if (std::u16string(row.letters).find(text[i]) != std::u16string::npos) c = row.as;
    }
    if (!c || strchr("+,;=[]", c)) { c = '_'; *loss = true; }
    part[ending] += c;
  }
  part[0].resize(8, ' ');
  part[1].resize(3, ' ');
  return part[0] + part[1];
}

// Each entry of a directory has one of its own, with a number if it lost something. Made for
// those that have come since, and dropped for those that are gone.
const std::string &FS::short_of(const std::string &path) const {
  for (auto it = shorts_.begin(); it != shorts_.end();)
    it = files_.count(it->first) || is_directory(it->first) ? std::next(it) : shorts_.erase(it);
  const auto known = shorts_.find(path);
  if (known != shorts_.end()) return known->second;
  const size_t slash = path.rfind('/');
  bool loss;
  const std::string made = short_name(path.substr(slash + 1), &loss);
  std::string name = made;
  const auto there = [&](const auto &kv) { return kv.second == name && kv.first.rfind('/') == slash && kv.first.compare(0, slash, path, 0, slash) == 0; };
  for (int n = 1; loss && (n == 1 || std::any_of(shorts_.begin(), shorts_.end(), there)); n++) {
    const std::string number = "~" + std::to_string(n);
    const size_t at = std::min(made.find(' '), 8 - number.size());
    name = made.substr(0, at) + number + std::string(8 - at - number.size(), ' ') + made.substr(8);
  }
  return shorts_[path] = name;
}

// The board's card and its flash were asked what becomes of each of these. What they do and
// this does not: a name of more than 255 bytes is listed there under a short one, "EEEEEE~2".
std::string FS::place(const char *raw, bool anew) const {
  const std::string path(raw, strnlen(raw, kMaxPath));
  raw = path.c_str();
  std::string at;
  while (static_cast<unsigned char>(*raw) >= ' ') {
    const char *end = raw;
    while (static_cast<unsigned char>(*end) >= ' ' && !strchr("/\\", *end)) end++;
    std::string name(raw, end);
    raw += name.size();
    raw += strspn(raw, "/\\");
    if (name.empty()) continue;
    const size_t units = in_upper_case(name).size();
    if (units == 0 || units > 255) return "";
    name.erase(name.find_last_not_of(". ") + 1);
    if (name.empty() || name.find_first_of("\"*:<>?|\x7f") != std::string::npos) return "";
    const std::string in = at.empty() ? "/" : at;
    at += "/" + name;
    if (anew && static_cast<unsigned char>(*raw) < ' ') return at;
    // As dir_find() has it: the first one with the long name, or with the short one if the
    // name that is asked for loses nothing by being one.
    bool loss;
    const std::string brief = short_name(name, &loss);
    const std::u16string wanted = in_upper_case(at);
    for (const std::string &kid : children_of(in)) {
      if (in_upper_case(kid) != wanted && (loss || short_of(kid) != brief)) continue;
      at = kid;
      break;
    }
  }
  return at.empty() ? "/" : at;
}

void FS::last_seen(const std::string &name, bool dir) {
  cached_path_ = (dir_path_ == "/" ? "" : dir_path_) + "/" + name;
  cached_dir_ = dir;
}

// stat() as the board has it, with the path as it is given. It answers once from what
// readdir() saw last, and after the last entry that is a file without a name.
int FS::look_at(const std::string &path, struct stat *st) {
  const std::string p = place(path.c_str());
  const auto it = files_.find(p);
  const bool cached = path != "/" && path == std::exchange(cached_path_, ""), dir = cached ? cached_dir_ : is_directory(p);
  if (!cached && !dir && it == files_.end()) {
    errno = p.empty() ? EINVAL : ENOENT;
    return -1;
  }
  if (!st) return dir;
  *st = {};
  st->st_mode = dir ? S_IFDIR : S_IFREG;
  st->st_size = it == files_.end() ? 0 : it->second.size();
  const auto at = times_.find(p);
  st->st_mtime = at == times_.end() ? 0 : at->second;
  return 0;
}

bool FS::is_directory(const std::string &path) const {
  return path == "/" || std::find(dirs_.begin(), dirs_.end(), path) != dirs_.end();
}

bool FS::has_directory(const std::string &path) const {
  return is_directory(path.substr(0, std::max<size_t>(path.rfind('/'), 1)));
}

std::vector<std::string> FS::children_of(const std::string &path) const {
  const std::string prefix = (path == "/") ? "/" : path + "/";
  std::vector<std::string> out;
  for (const auto &kv : files_) {
    const std::string &f = kv.first;
    if (f.size() <= prefix.size()) continue;
    if (f.compare(0, prefix.size(), prefix) != 0) continue;
    if (f.find('/', prefix.size()) == std::string::npos) out.push_back(f);
  }
  for (const auto &d : dirs_) {
    if (d.size() <= prefix.size()) continue;
    if (d.compare(0, prefix.size(), prefix) != 0) continue;
    if (d.find('/', prefix.size()) == std::string::npos) out.push_back(d);
  }
  std::sort(out.begin(), out.end());
  const auto rank = [&](const std::string &kid) { return std::find(first_.begin(), first_.end(), kid) - first_.begin(); };
  std::stable_sort(out.begin(), out.end(), [&](const std::string &a, const std::string &b) { return rank(a) < rank(b); });
  return out;
}

File FS::open(const char *path, const char *mode) {
  if (path[0] != '/') return File();
  const std::string p = place(path);
  const bool writing = mode && (mode[0] == 'w' || mode[0] == 'a');
  const bool append = mode && mode[0] == 'a';

  if (!writing) {
    auto it = files_.find(p);
    if (it == files_.end()) {
      if (look_at(path, nullptr) <= 0) return File();
      dir_path_ = path;
      return File(this, p, true, nullptr, false);
    }
    if (it == files_.end() || refuses(p)) return File();
    return File(this, p, false, &it->second, false);
  }

  // Writing to a directory path fails, as it does on a real filesystem, and so does writing
  // under one that is not there.
  if (is_directory(p) || !has_directory(p) || refuses(p)) return File();
  if (mode[0] == 'w') files_[p].clear();
  return File(this, p, false, &files_[p], append);
}

bool FS::remove(const char *path) {
  if (std::exchange(fail_remove_, false) || !may_change()) return false;
  const std::string p = place(path);
  if (files_.erase(p)) return true;
  const auto dir = std::find(dirs_.begin(), dirs_.end(), p);
  if (dir == dirs_.end() || !children_of(p).empty()) return false;
  dirs_.erase(dir);
  return true;
}

bool FS::mkdir(const char *path) {
  const std::string p = place(path);
  const int there = look_at(path, nullptr);
  if (there >= 0) return there;
  if (files_.count(p) || !has_directory(p) || !may_change()) return false;
  dirs_.push_back(p);
  return true;
}

bool FS::rename(const char *from, const char *to) {
  const std::string a = place(from), b = place(to), name = place(to, true);
  const auto there = [&](const std::string &p) { return files_.count(p) != 0 || is_directory(p); };
  if (!there(a) || (a != b && there(b))) return false;
  if (!has_directory(b)) return false;
  if ((fail_rename_ && --fail_rename_ == 0) || !may_change()) return false;
  const auto moved = [&](const std::string &p) {
    return p == a || p.compare(0, a.size() + 1, a + "/") == 0 ? name + p.substr(a.size()) : p;
  };
  std::map<std::string, std::vector<uint8_t>> files;
  for (auto &kv : files_) files[moved(kv.first)] = std::move(kv.second);
  files_ = std::move(files);
  for (std::string &d : dirs_) d = moved(d);
  return true;
}

void FS::host_clear() {
  files_.clear();
  dirs_.clear();
  shorts_.clear();
  times_.clear();
  first_.clear();
  cached_path_.clear();
  capacity_ = SIZE_MAX;
  fail_close_ = false;
  fail_remove_ = false;
  fail_stat_ = false;
  host_refuse_open(false);
  fail_lookup_ = 0;
  fail_opendir_ = 0;
  fail_readdir_ = 0;
  fail_rename_ = 0;
  read_limit_ = SIZE_MAX;
  changes_left_ = SIZE_MAX;
  unmounted_ = false;
}

// ---------------------------------------------------------------- open() and what takes its result

static std::vector<FS *> &mounted() {
  static std::vector<FS *> list;
  return list;
}

const char *FS::mountpoint() {
  if (unmounted_) return nullptr;
  if (mountpoint_.empty()) {
    mountpoint_ = "/host-fs-" + std::to_string(mounted().size());
    mounted().push_back(this);
  }
  return mountpoint_.c_str();
}

int FS::host_open(const std::string &path, int flags) {
  const std::string p = place(path.c_str());
  if (refuses(p)) return -1;
  if (is_directory(p) || (!files_.count(p) && !((flags & O_CREAT) && has_directory(p)))) return -1;
  if (((flags & O_TRUNC) || !files_.count(p)) && !may_change()) return -1;
  if (flags & O_TRUNC) files_[p].clear();
  files_[p];
  handles_.push_back({p, true, 0, (flags & O_APPEND) != 0});
  return handles_.size() - 1;
}

int FS::host_stat(const std::string &path, struct stat *st) {
  // One that is no name needs nothing of the card.
  const bool fails = fail_lookup_ && !place(path.c_str()).empty() && --fail_lookup_in_ == 0;
  const int error = fails ? std::exchange(fail_lookup_, 0) : 0;
  if (!error) return look_at(path, st);
  errno = error;
  return -1;
}

int FS::host_readdir_error() {
  if (readdir_us_) host_clock_set_us(esp_timer_get_time() + readdir_us_);
  return std::exchange(fail_readdir_, 0);
}

bool FS::host_opendir(const std::string &path, std::vector<std::string> *names) {
  const std::string p = place(path.c_str());
  const int error = std::exchange(fail_opendir_, 0);
  if (error || !is_directory(p)) {
    errno = error ? error : p.empty() ? EINVAL : ENOENT;
    return false;
  }
  dir_path_ = path;
  dirs_read_++;
  *names = children_of(p);
  return true;
}

void FS::host_written_by_a_pc(const std::string &path, const std::string &short_name, const std::string &text, time_t at) {
  const std::string p = path.substr(0, path.find_last_not_of('/') + 1);
  if (p == path) files_[p].assign(text.begin(), text.end());
  else dirs_.push_back(p);
  shorts_[p] = short_name;
  times_[p] = at;
}

std::string FS::host_text(const std::string &path) const {
  const auto it = files_.find(path);
  return it == files_.end() ? "none" : std::string(it->second.begin(), it->second.end());
}

size_t FS::host_open_files() const {
  return std::count_if(handles_.begin(), handles_.end(), [](const Handle &h) { return h.open; });
}

long FS::host_read(int fd, void *data, size_t len, size_t at) {
  const std::vector<uint8_t> &file = files_[handles_[fd].path];
  const size_t n = std::min({len, file.size() - std::min(at, file.size()), std::exchange(read_limit_, SIZE_MAX)});
  if (n) memcpy(data, file.data() + at, n);
  return n;
}

// Only ever shorter here.
int FS::host_truncate(int fd, size_t len) {
  std::vector<uint8_t> &file = files_[handles_[fd].path];
  if (len > file.size() || !may_change()) return -1;
  file.resize(len);
  return 0;
}

// Takes at most 4 KB at a time and says so, which write() may do.
long FS::host_write(int fd, const void *data, size_t len) {
  if (!handles_[fd].open) return -1;
  host_most_at_once = std::max(host_most_at_once, len);
  size_t used = 0;
  for (const auto &kv : files_) used += kv.second.size();
  Handle &h = handles_[fd];
  std::vector<uint8_t> &file = files_[h.path];
  const size_t at = h.append ? file.size() : h.at;
  // What is written over needs no room.
  const size_t room = file.size() - at + capacity_ - std::min(used, capacity_);
  const size_t n = std::min({len, size_t{4096}, room});
  if ((n == 0 && len != 0) || !may_change()) return -1;
  if (at + n > file.size()) file.resize(at + n);
  if (n) memcpy(file.data() + at, data, n);
  h.at = at + n;
  return n;
}

int FS::host_close(int fd) {
  if (!handles_[fd].open) return -1;
  handles_[fd].open = false;
  const bool failed = fail_close_;
  fail_close_ = false;
  return failed ? -1 : 0;
}

}  // namespace fs

// A descriptor of a stub filesystem says which one and which of its handles. Everything
// else goes on to the real calls.
static const int kFirstFd = 1 << 24, kFdsEach = 1 << 20;

static fs::FS *stub_of(int fd) {
  return fd < kFirstFd ? nullptr : fs::mounted()[(fd - kFirstFd) / kFdsEach];
}

// Which stub filesystem a path is on, or -1. *rest is the path there.
static int stub_at(const char *path, std::string *rest) {
  const std::vector<fs::FS *> &list = fs::mounted();
  for (size_t i = 0; i < list.size(); i++) {
    if (!list[i]->mountpoint()) continue;
    const std::string mount = list[i]->mountpoint();
    if (strncmp(path, (mount + "/").c_str(), mount.size() + 1) != 0) continue;
    *rest = path + mount.size();
    return i;
  }
  return -1;
}

// For opendir() and what takes its result: an open directory of a stub filesystem.
struct OpenDir {
  fs::FS *stub;
  std::vector<std::string> names;
  size_t next;
};
static std::set<DIR *> &open_dirs() {
  static std::set<DIR *> all;
  return all;
}

extern "C" {
uint32_t ff_wtoupper(uint32_t c) {
  static const locale_t kUnicode = newlocale(LC_CTYPE_MASK, "C.UTF-8", nullptr);
  if (!kUnicode) abort();
  const uint32_t upper = towupper_l(c, kUnicode);
  return upper > 0xFFFF || (upper < 0x80 && c >= 0x80) ? c : upper;
}

WCHAR ff_uni2oem(uint32_t c, uint16_t code_page) {
  if (c < 0x80) return c;
  const size_t at = code_page == FF_CODE_PAGE && c < 0x10000 ? std::u16string(fs::kCodePage).find(static_cast<char16_t>(c)) : std::string::npos;
  return at == std::string::npos ? 0 : 0x80 + at;
}

DIR *__real_opendir(const char *path);
int __real_readdir_r(DIR *dir, struct dirent *entry, struct dirent **next);
int __real_closedir(DIR *dir);

DIR *__wrap_opendir(const char *path) {
  std::string rest;
  const int stub = stub_at(path, &rest);
  if (stub < 0) return __real_opendir(path);
  OpenDir *dir = new OpenDir{fs::mounted()[stub], {}, 0};
  if (!dir->stub->host_opendir(rest, &dir->names)) {
    delete dir;
    return nullptr;
  }
  return *open_dirs().insert(reinterpret_cast<DIR *>(dir)).first;
}

int __wrap_readdir_r(DIR *d, struct dirent *entry, struct dirent **next) {
  if (!open_dirs().count(d)) return __real_readdir_r(d, entry, next);
  OpenDir *dir = reinterpret_cast<OpenDir *>(d);
  *next = nullptr;
  if (const int error = dir->stub->host_readdir_error()) return error;
  if (dir->next == dir->names.size()) return 0;
  const std::string name = dir->names[dir->next++];
  snprintf(entry->d_name, sizeof(entry->d_name), "%s", name.c_str() + name.rfind('/') + 1);
  *next = entry;
  return 0;
}

int __wrap_closedir(DIR *d) {
  if (!open_dirs().erase(d)) return __real_closedir(d);
  delete reinterpret_cast<OpenDir *>(d);
  return 0;
}

int __real_open(const char *path, int flags, ...);
int __real_stat(const char *path, struct stat *st);
ssize_t __real_write(int fd, const void *data, size_t len);
int __real_close(int fd);
ssize_t __real_pread(int fd, void *data, size_t len, off_t at);
int __real_fstat(int fd, struct stat *st);
int __real_ftruncate(int fd, off_t len);

int __wrap_open(const char *path, int flags, ...) {
  std::string rest;
  const int stub = stub_at(path, &rest);
  if (stub >= 0) {
    const int fd = fs::mounted()[stub]->host_open(rest, flags);
    return fd < 0 ? -1 : kFirstFd + stub * kFdsEach + fd;
  }
  va_list args;
  va_start(args, flags);
  const int mode = flags & O_CREAT ? va_arg(args, int) : 0;
  va_end(args);
  return __real_open(path, flags, mode);
}

int __wrap_stat(const char *path, struct stat *st) {
  std::string rest;
  const int stub = stub_at(path, &rest);
  return stub < 0 ? __real_stat(path, st) : fs::mounted()[stub]->host_stat(rest, st);
}

ssize_t __wrap_write(int fd, const void *data, size_t len) {
  fs::FS *stub = stub_of(fd);
  return stub ? stub->host_write((fd - kFirstFd) % kFdsEach, data, len) : __real_write(fd, data, len);
}

int __wrap_close(int fd) {
  fs::FS *stub = stub_of(fd);
  return stub ? stub->host_close((fd - kFirstFd) % kFdsEach) : __real_close(fd);
}

ssize_t __wrap_pread(int fd, void *data, size_t len, off_t at) {
  fs::FS *stub = stub_of(fd);
  return stub ? stub->host_read((fd - kFirstFd) % kFdsEach, data, len, at) : __real_pread(fd, data, len, at);
}

int __wrap_fstat(int fd, struct stat *st) {
  fs::FS *stub = stub_of(fd);
  if (!stub) return __real_fstat(fd, st);
  *st = {};
  st->st_mode = S_IFREG;
  st->st_size = stub->host_size((fd - kFirstFd) % kFdsEach);
  return st->st_size < 0 ? -1 : 0;
}

int __wrap_ftruncate(int fd, off_t len) {
  fs::FS *stub = stub_of(fd);
  return stub ? stub->host_truncate((fd - kFirstFd) % kFdsEach, len) : __real_ftruncate(fd, len);
}
}
