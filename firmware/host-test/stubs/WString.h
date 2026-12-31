// WString.h — Arduino's String, reduced to what bindings_wifi.cpp and jsvm_app.cpp ask
// of one.
#pragma once

#include <string>

class String {
 public:
  String(const char *s = "") : s_(s) {}
  const char *c_str() const { return s_.c_str(); }
  unsigned int length() const { return s_.size(); }
  bool isEmpty() const { return s_.empty(); }
  bool concat(char c) { s_ += c; return true; }
  bool concat(const String &other) { s_ += other.s_; return true; }
  bool startsWith(const char *prefix) const { return s_.rfind(prefix, 0) == 0; }
  String substring(unsigned int from) const { return from < s_.size() ? String(s_.c_str() + from) : String(); }
  void remove(unsigned int from) { if (from < s_.size()) s_.erase(from); }
  bool operator==(const char *other) const { return s_ == other; }

 private:
  std::string s_;
};
