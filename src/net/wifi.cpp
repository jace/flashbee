#include "wifi.h"
#include "../settings.h"
#include <WiFi.h>
#include <ESPmDNS.h>

namespace netwifi {

static State    s_state = State::Disabled;
static uint32_t s_nextTryMs = 0;
static uint32_t s_backoffMs = 1000;
static String   s_host;

static void buildHostname() {
  s_host = "flashbee-";
  s_host += settings::deviceId();
}

static void startConnect() {
  String ssid = settings::getWifiSsid();
  String pw   = settings::getWifiPw();
  if (ssid.length() == 0) { s_state = State::Disabled; return; }
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(s_host.c_str());
  WiFi.begin(ssid.c_str(), pw.c_str());
  s_state = State::Connecting;
}

void begin() {
  buildHostname();
  startConnect();
}

void applyCreds() {
  WiFi.disconnect(true, true);
  s_backoffMs = 1000;
  startConnect();
}

void loop() {
  uint32_t now = millis();
  switch (s_state) {
    case State::Disabled:
      return;
    case State::Connecting:
      if (WiFi.status() == WL_CONNECTED) {
        s_state = State::Connected;
        s_backoffMs = 1000;
        MDNS.begin(s_host.c_str());
      } else if ((int32_t)(now - s_nextTryMs) > 30000) {
        // 30 s timeout per attempt
        WiFi.disconnect(true, false);
        s_nextTryMs = now + s_backoffMs;
        s_backoffMs = min<uint32_t>(s_backoffMs * 2, 60000);
        s_state = State::Backoff;
      }
      return;
    case State::Connected:
      if (WiFi.status() != WL_CONNECTED) {
        MDNS.end();
        s_state = State::Backoff;
        s_nextTryMs = now + 1000;
      }
      return;
    case State::Backoff:
      if ((int32_t)(now - s_nextTryMs) >= 0) startConnect();
      return;
  }
}

State  state()    { return s_state; }
String ip()       { return s_state == State::Connected ? WiFi.localIP().toString() : String(); }
int    rssi()     { return s_state == State::Connected ? WiFi.RSSI() : 0; }
String hostname() { return s_host; }

}  // namespace netwifi
