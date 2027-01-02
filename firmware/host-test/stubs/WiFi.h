// WiFi.h — a radio that joins whatever it is told to at once, until host_refuse() says why it
// cannot, and hears one network.
#pragma once

#include <stdint.h>

#include "Arduino.h"
#include "WString.h"
#include "freertos_stub.h"

enum { WL_IDLE_STATUS = 0, WL_CONNECTED = 3 };
enum { WIFI_STA = 1 };
enum { WIFI_AUTH_OPEN = 0 };
enum { WIFI_SCAN_RUNNING = -1 };
enum { WIFI_REASON_AUTH_EXPIRE = 2, WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT = 15, WIFI_REASON_BEACON_TIMEOUT = 200,
       WIFI_REASON_NO_AP_FOUND = 201, WIFI_REASON_AUTH_FAIL = 202, WIFI_REASON_ASSOC_FAIL = 203 };

enum WiFiEvent_t { ARDUINO_EVENT_WIFI_STA_DISCONNECTED, ARDUINO_EVENT_WIFI_STA_GOT_IP };
struct WiFiEventInfo_t { struct { uint8_t reason; } wifi_sta_disconnected; };

struct IPAddress { String toString() const { return String("10.0.0.2"); } };

class HostWiFi {
 public:
  int status() const { return joined_ ? WL_CONNECTED : WL_IDLE_STATUS; }
  // No network has an empty name, which the core refuses.
  void begin(const char *ssid, const char *) { ssid_ = String(ssid); joined_ = *ssid != 0 && !refused_; }
  void reconnect() { joined_ = !refused_; }
  void disconnect() { joined_ = false; }
  void mode(int) {}
  void onEvent(void (*fn)(WiFiEvent_t, WiFiEventInfo_t)) { heard_ = fn; }
  IPAddress localIP() const { return {}; }
  String SSID() const { return ssid_; }
  String SSID(int) const { return String("host"); }
  int32_t RSSI(int = 0) const { return -50; }
  int encryptionType(int) const { return WIFI_AUTH_OPEN; }
  int16_t scanNetworks(bool) { return WIFI_SCAN_RUNNING; }
  int16_t scanComplete() const { return host_networks; }
  void scanDelete() {}

  int16_t host_networks = 1;  // how many a scan finds

  // Drops the connection for this reason, and takes no other until it is called with 0.
  void host_refuse(uint8_t reason) {
    refused_ = reason != 0;
    if (!refused_) return;
    joined_ = false;
    if (heard_) heard_(ARDUINO_EVENT_WIFI_STA_DISCONNECTED, {{reason}});
  }

 private:
  bool joined_ = false, refused_ = false;
  void (*heard_)(WiFiEvent_t, WiFiEventInfo_t) = nullptr;
  String ssid_;
};
inline HostWiFi WiFi;
