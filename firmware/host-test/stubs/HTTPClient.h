// HTTPClient.h — answers every request with 200 and the URL that was asked for, so
// a test can tell which one it was. Only the host "down" gives no answer.
#pragma once

#include <string.h>

#include "NetworkClientSecure.h"
#include "WString.h"

class HTTPClient {
 public:
  // The core takes these two protocols. What "large" answers is more than fetch() takes.
  bool begin(const char *url) {
    const std::string s(url);
    url_ = String(s == "http://large/" ? std::string(128 * 1024 + 1, 'x').c_str() : url);
    return s.rfind("http:", 0) == 0 || s.rfind("https:", 0) == 0;
  }
  bool begin(NetworkClientSecure &, const char *url) { return begin(url); }
  void setTimeout(uint16_t) {}
  int GET() { return strncmp(url_.c_str(), "http://down/", 12) == 0 ? -1 : 200; }
  String getString() const { return url_; }
  void end() {}

 private:
  String url_;
};
