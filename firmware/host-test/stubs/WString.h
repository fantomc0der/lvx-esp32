// WString.h — Arduino's String, reduced to what bindings_wifi.cpp asks of one.
#pragma once

#include <string>

class String {
 public:
  String(const char *s = "") : s_(s) {}
  const char *c_str() const { return s_.c_str(); }
  unsigned int length() const { return s_.size(); }
  bool isEmpty() const { return s_.empty(); }

 private:
  std::string s_;
};
