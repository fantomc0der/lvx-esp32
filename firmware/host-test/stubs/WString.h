// WString.h — Arduino's String, reduced to what bindings_wifi.cpp and jsvm_app.cpp ask
// of one.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <utility>

class String {
 public:
  String(const char *s = "") : s_(s) {}
  const char *c_str() const { return s_.c_str(); }
  unsigned int length() const { return s_.size(); }
  bool isEmpty() const { return s_.empty(); }
  bool concat(char c) { return grow(std::string(1, c)); }
  bool concat(const String &other) { return grow(other.s_); }
  bool startsWith(const char *prefix) const { return s_.rfind(prefix, 0) == 0; }
  bool endsWith(const String &end) const {
    return s_.size() >= end.s_.size() && s_.compare(s_.size() - end.s_.size(), end.s_.size(), end.s_) == 0;
  }
  int lastIndexOf(char c) const { return static_cast<int>(s_.rfind(c)); }
  String substring(unsigned int from) const { return from < s_.size() ? String(s_.substr(from)) : String(); }
  void remove(unsigned int from) { if (from < s_.size()) s_.erase(from); }
  bool operator==(const char *other) const { return s_ == other; }

  // The longest one that there is memory for. A concat() past it changes nothing.
  static inline size_t host_longest = SIZE_MAX;

 private:
  explicit String(std::string s) : s_(std::move(s)) {}
  bool grow(const std::string &more) {
    if (s_.size() + more.size() > host_longest) return false;
    s_ += more;
    return true;
  }

  std::string s_;
};
