// HTTPClient.h — answers every request with 200 and the URL that was asked for, so
// a test can tell which one it was.
#pragma once

#include "NetworkClientSecure.h"
#include "WString.h"

class HTTPClient {
 public:
  bool begin(const char *url) { url_ = String(url); return true; }
  bool begin(NetworkClientSecure &, const char *url) { return begin(url); }
  void setTimeout(uint16_t) {}
  int GET() { return 200; }
  String getString() const { return url_; }
  void end() {}

 private:
  String url_;
};
