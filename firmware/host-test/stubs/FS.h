// FS.h — the host stand-in for the Arduino filesystem interface.
//
// js_bindings.h includes <FS.h> unconditionally (jsvm_set_filesystem takes
// fs::FS* whether or not the fs bindings are compiled in), so this has to exist
// even for a JSVM_WITH_FS=0 build.
//
// Rather than an empty shell, it is a working in-memory filesystem: paths map
// to byte vectors, and a directory is there once it was made. That keeps the
// stub honest — the layer's own read/write/list/remove logic runs for real
// against it — and it is what lets host tests cover path resolution (the
// "flash:" prefix, the card-then-flash fallback) without a card.
//
// write_file.cpp writes with open(), write(), close() and what goes with them, so the linker
// sends those here (see CMakeLists.txt) and they act on the same files. They can be told to
// fail as a full card and a broken one do, a read can come up short, and the power can go
// between any two changes.
// Corruption, a re-mount and a card that is pulled mid-read are not modelled, and stay the
// board's business. So does a power cut in the middle of one change.
// stat() goes here too, for a file that is there and cannot be opened, and opendir() with what
// takes its result, for the names in a folder.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "WString.h"

// The real headers expose these as macros over an open mode.
#define FILE_READ "r"
#define FILE_WRITE "w"
#define FILE_APPEND "a"

namespace fs {

class FS;

// One open handle. Copyable and truthiness-testable, matching how the binding
// layer uses it (`File f = fs->open(...); if (!f) ...`).
class File {
 public:
  File() = default;
  File(FS *owner, std::string path, bool is_dir, std::vector<uint8_t> *data,
       bool append);

  operator bool() const { return valid_; }

  size_t read(uint8_t *buf, size_t len);
  size_t write(const uint8_t *buf, size_t len);
  size_t print(const String &s) { return write(reinterpret_cast<const uint8_t *>(s.c_str()), s.length()); }
  size_t size() const;
  bool isDirectory() const { return is_dir_; }
  const char *name() const { return name_.c_str(); }
  const char *path() const { return path_.c_str(); }
  void close() { valid_ = false; }

  // Directory iteration, as used by fs.list().
  File openNextFile();
  // The path of the next one, without opening it, or "" after the last. Moves on by itself,
  // as openNextFile() does.
  String getNextFileName(bool *is_dir);

 private:
  FS *owner_ = nullptr;
  std::string path_;
  std::string name_;
  bool is_dir_ = false;
  bool valid_ = false;
  std::vector<uint8_t> *data_ = nullptr;
  size_t pos_ = 0;
  size_t child_index_ = 0;
};

class FS {
 public:
  File open(const char *path, const char *mode = FILE_READ);
  // Opens what is there to find out, as the core's does.
  bool exists(const char *path) { return open(path); }
  // Takes a directory too, if it is empty.
  bool remove(const char *path);
  bool mkdir(const char *path);
  // As FAT does it: nothing is replaced, the directory it goes to has to be there, and a
  // directory takes what is in it along, even into itself.
  bool rename(const char *from, const char *to);
  const char *mountpoint();

  // Resets to an empty filesystem, so one test's files cannot leak into the next.
  // There is deliberately no host-side write helper: tests lay files down through
  // fs.write(), which exercises the binding on the way in rather than bypassing
  // the code under test.
  // Also takes back the ones below.
  void host_clear();
  // The most bytes that all files together can hold.
  void host_set_capacity(size_t bytes) { capacity_ = bytes; }
  // The next close() of a file that was written fails, as when the card is gone by then.
  void host_fail_close() { fail_close_ = true; }
  // The next remove() fails and changes nothing, and so does the n-th rename() from here.
  void host_fail_remove() { fail_remove_ = true; }
  void host_fail_rename(int nth = 1) { fail_rename_ = nth; }
  // The next read() of a file gets no more than this many bytes, as from a card with an error.
  void host_cut_read(size_t bytes) { read_limit_ = bytes; }
  // The next fstat() of a file fails.
  void host_fail_stat() { fail_stat_ = true; }
  // From now on no file can be opened, as with too many open already, or not the one with this
  // path, as with an error of the card. A directory can.
  void host_refuse_open(bool refuse = true) { refuse_open_ = refuse; refuse_path_.clear(); }
  void host_refuse_path(const std::string &path) { refuse_open_ = true; refuse_path_ = path; }
  // The n-th stat() of a path from here fails with this errno.
  void host_fail_lookup(int error, int nth = 1) { fail_lookup_ = error; fail_lookup_in_ = nth; }
  // Whether that one is still to come.
  bool host_lookup_will_fail() const { return fail_lookup_ != 0; }
  // And the next opendir() and the next readdir_r().
  void host_fail_opendir(int error) { fail_opendir_ = error; }
  void host_fail_readdir(int error) { fail_readdir_ = error; }
  // The time that readdir_r() takes for an entry.
  void host_readdir_takes(int64_t us) { readdir_us_ = us; }
  // How many folders opendir() has opened.
  size_t host_dirs_read() const { return dirs_read_; }
  // A file with a short name that FatFs would not have given it, 8 characters and 3, or a
  // folder if the path has a slash at its end. What the board writes has the time 0.
  void host_written_by_a_pc(const std::string &path, const std::string &short_name, const std::string &text, time_t at = 0);
  // What the file with this very name has in it, whatever FatFs finds first.
  std::string host_text(const std::string &path) const;
  // FatFs goes through a folder in the order that its entries have on the card. Here these
  // come first, in this order, and then the others in the alphabet's.
  void host_lists_first(const std::vector<std::string> &paths) { first_ = paths; }
  // The entries of a folder in that order.
  std::vector<std::string> host_listed(const std::string &path) const { return children_of(path); }
  // Only this many changes still happen, as when the power goes after them: a file made or
  // emptied, a piece of a text written, a file cut to a length, a file removed or renamed, a
  // directory made. Says how many were left.
  size_t host_cut_after(size_t changes) { std::swap(changes, changes_left_); return changes; }
  // mountpoint() is null, as before the core's begin() and after its end().
  void host_unmount() { unmounted_ = true; }

  // How many of the files that open() opened are not closed. The board has room for ten.
  size_t host_open_files() const;

  // Behind open(), stat(), pread(), fstat(), write(), ftruncate(), close(), opendir() and
  // readdir_r(). -1 or false for an error, as there. host_size() is what fstat() gives, or -1.
  int host_open(const std::string &path, int flags);
  int host_stat(const std::string &path, struct stat *st);
  bool host_opendir(const std::string &path, std::vector<std::string> *names);
  int host_readdir_error();
  long host_read(int fd, void *data, size_t len, size_t at);
  long host_size(int fd) { return std::exchange(fail_stat_, false) ? -1 : static_cast<long>(files_[handles_[fd].path].size()); }
  int host_truncate(int fd, size_t len);
  long host_write(int fd, const void *data, size_t len);
  size_t host_most_at_once = 0;  // the longest `len` that was given to it
  int host_close(int fd);

 private:
  friend class File;

  struct Handle {
    std::string path;
    bool open;
    size_t at;    // where the next write() goes
    bool append;  // or always to the end
  };
  std::vector<Handle> handles_;
  std::string mountpoint_;
  size_t capacity_ = SIZE_MAX;
  bool fail_close_ = false;
  bool fail_remove_ = false;
  bool fail_stat_ = false;
  bool refuse_open_ = false;
  std::string refuse_path_;  // empty for every file
  int fail_lookup_ = 0;  // 0 for none
  int fail_lookup_in_ = 0;
  int fail_opendir_ = 0;
  int fail_readdir_ = 0;
  size_t dirs_read_ = 0;
  int64_t readdir_us_ = 0;
  int fail_rename_ = 0;  // 0 for none
  size_t read_limit_ = SIZE_MAX;
  size_t changes_left_ = SIZE_MAX;
  bool unmounted_ = false;

  static constexpr size_t kMaxPath = 1024;

  // Path -> contents, and the directories but the root.
  std::map<std::string, std::vector<uint8_t>> files_;
  std::vector<std::string> dirs_;
  mutable std::map<std::string, std::string> shorts_;  // the short name of each
  std::map<std::string, time_t> times_;                // and the time of what a PC wrote
  std::vector<std::string> first_;
  const std::string &short_of(const std::string &path) const;

  // What ESP-IDF's vfs_fat.c keeps from the last readdir() of a File, and the folder that it was of.
  std::string cached_path_, dir_path_ = "/";
  bool cached_dir_ = false;
  void last_seen(const std::string &name, bool dir = false);  // "" after the last
  // stat() of a path. With no `st`, 1 for a folder and 0 for a file. -1 for an error.
  int look_at(const std::string &path, struct stat *st);

  // Where FAT finds the path: by its long names or its short ones, which are in both cases
  // the same in upper and lower case. A backslash is a slash,
  // several of them are one, and a dot or a space at the end of a name is no part of it. A
  // name keeps the case it was made with, or has the one in `raw` with `anew`. "" for a name
  // that no file can have. The path ends at a character below U+0020 and after kMaxPath bytes,
  // and what is left of it is looked up.
  std::string place(const char *raw, bool anew = false) const;
  bool may_change();
  bool refuses(const std::string &path) const { return refuse_open_ && (refuse_path_.empty() || refuse_path_ == path); }
  bool is_directory(const std::string &path) const;
  bool has_directory(const std::string &path) const;  // the one that the path is in
  std::vector<std::string> children_of(const std::string &path) const;
};

}  // namespace fs

// Sketches say `File` and `fs::FS` interchangeably; the real header does this too.
using fs::File;
