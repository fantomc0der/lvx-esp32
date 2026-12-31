// fs_stub.cpp — the in-memory filesystem behind FS.h.

#include "FS.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cstdarg>
#include <cstring>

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
  const size_t n = std::min(len, avail);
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
  if (child_index_ >= kids.size()) return File();
  const std::string &child = kids[child_index_++];
  const bool dir = owner_->is_directory(child);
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

// Normalizes to a leading slash and no trailing slash, so "/a/" and "a" agree.
static std::string normalize(const char *raw) {
  if (!raw) return "/";
  std::string p(raw);
  if (p.empty()) return "/";
  if (p[0] != '/') p.insert(p.begin(), '/');
  while (p.size() > 1 && p.back() == '/') p.pop_back();
  return p;
}

bool FS::is_directory(const std::string &path) const {
  if (path == "/") return true;
  if (std::find(dirs_.begin(), dirs_.end(), path) != dirs_.end()) return true;
  // Implied by any file living beneath it.
  const std::string prefix = path + "/";
  for (const auto &kv : files_) {
    if (kv.first.compare(0, prefix.size(), prefix) == 0) return true;
  }
  return false;
}

std::vector<std::string> FS::children_of(const std::string &path) const {
  const std::string prefix = (path == "/") ? "/" : path + "/";
  std::vector<std::string> out;
  for (const auto &kv : files_) {
    const std::string &f = kv.first;
    if (f.size() <= prefix.size()) continue;
    if (f.compare(0, prefix.size(), prefix) != 0) continue;
    // Direct children only: take the first segment after the prefix.
    const size_t slash = f.find('/', prefix.size());
    const std::string child =
        (slash == std::string::npos) ? f : f.substr(0, slash);
    if (std::find(out.begin(), out.end(), child) == out.end()) out.push_back(child);
  }
  for (const auto &d : dirs_) {
    if (d.size() <= prefix.size()) continue;
    if (d.compare(0, prefix.size(), prefix) != 0) continue;
    if (d.find('/', prefix.size()) != std::string::npos) continue;
    if (std::find(out.begin(), out.end(), d) == out.end()) out.push_back(d);
  }
  std::sort(out.begin(), out.end());
  return out;
}

File FS::open(const char *path, const char *mode) {
  if (path[0] != '/') return File();
  const std::string p = normalize(path);
  const bool writing = mode && (mode[0] == 'w' || mode[0] == 'a');
  const bool append = mode && mode[0] == 'a';

  if (!writing) {
    if (is_directory(p)) return File(this, p, true, nullptr, false);
    auto it = files_.find(p);
    if (it == files_.end()) return File();
    return File(this, p, false, &it->second, false);
  }

  // Writing to a directory path fails, as it does on a real filesystem.
  if (is_directory(p)) return File();
  if (mode[0] == 'w') files_[p].clear();
  return File(this, p, false, &files_[p], append);
}

bool FS::exists(const char *path) {
  const std::string p = normalize(path);
  return files_.count(p) != 0 || is_directory(p);
}

bool FS::remove(const char *path) {
  if (std::exchange(fail_remove_, false) || !may_change()) return false;
  const std::string p = normalize(path);
  if (files_.erase(p)) return true;
  const auto dir = std::find(dirs_.begin(), dirs_.end(), p);
  if (dir == dirs_.end() || !children_of(p).empty()) return false;
  dirs_.erase(dir);
  return true;
}

bool FS::mkdir(const char *path) {
  const std::string p = normalize(path);
  if (!may_change()) return false;
  if (std::find(dirs_.begin(), dirs_.end(), p) == dirs_.end()) dirs_.push_back(p);
  return true;
}

bool FS::rename(const char *from, const char *to) {
  const std::string a = normalize(from), b = normalize(to);
  if (!exists(from) || (a != b && exists(to))) return false;
  if (!is_directory(b.substr(0, std::max<size_t>(b.rfind('/'), 1)))) return false;
  if (std::exchange(fail_rename_, false) || !may_change()) return false;
  const auto moved = [&](const std::string &p) {
    return p == a || p.compare(0, a.size() + 1, a + "/") == 0 ? b + p.substr(a.size()) : p;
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
  capacity_ = SIZE_MAX;
  fail_close_ = false;
  fail_remove_ = false;
  fail_rename_ = false;
  changes_left_ = SIZE_MAX;
  unmounted_ = false;
}

// ---------------------------------------------------------------- open(), write(), close()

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
  const std::string p = normalize(path.c_str());
  if (is_directory(p) || (!files_.count(p) && !(flags & O_CREAT))) return -1;
  if (((flags & O_TRUNC) || !files_.count(p)) && !may_change()) return -1;
  if (flags & O_TRUNC) files_[p].clear();
  files_[p];
  handles_.push_back({p, true});
  return handles_.size() - 1;
}

// Takes at most 4 KB at a time and says so, which write() may do. Every file is written
// from its end on, since both ways of opening one here start there.
long FS::host_write(int fd, const void *data, size_t len) {
  if (!handles_[fd].open) return -1;
  size_t used = 0;
  for (const auto &kv : files_) used += kv.second.size();
  const size_t n = std::min({len, size_t{4096}, capacity_ - std::min(used, capacity_)});
  if ((n == 0 && len != 0) || !may_change()) return -1;
  const uint8_t *bytes = static_cast<const uint8_t *>(data);
  std::vector<uint8_t> &file = files_[handles_[fd].path];
  file.insert(file.end(), bytes, bytes + n);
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

extern "C" {
int __real_open(const char *path, int flags, ...);
ssize_t __real_write(int fd, const void *data, size_t len);
int __real_close(int fd);

int __wrap_open(const char *path, int flags, ...) {
  const std::vector<fs::FS *> &list = fs::mounted();
  for (size_t i = 0; i < list.size(); i++) {
    if (!list[i]->mountpoint()) continue;
    const std::string mount = list[i]->mountpoint();
    if (strncmp(path, (mount + "/").c_str(), mount.size() + 1) != 0) continue;
    const int fd = list[i]->host_open(path + mount.size(), flags);
    return fd < 0 ? -1 : kFirstFd + static_cast<int>(i) * kFdsEach + fd;
  }
  va_list args;
  va_start(args, flags);
  const int mode = flags & O_CREAT ? va_arg(args, int) : 0;
  va_end(args);
  return __real_open(path, flags, mode);
}

ssize_t __wrap_write(int fd, const void *data, size_t len) {
  fs::FS *stub = stub_of(fd);
  return stub ? stub->host_write((fd - kFirstFd) % kFdsEach, data, len) : __real_write(fd, data, len);
}

int __wrap_close(int fd) {
  fs::FS *stub = stub_of(fd);
  return stub ? stub->host_close((fd - kFirstFd) % kFdsEach) : __real_close(fd);
}
}
