#pragma once
#include <Arduino.h>

namespace netwifi {

enum class State : uint8_t {
  Disabled,     // no creds in NVS — stay offline
  Connecting,   // attempting STA connect
  Connected,    // got IP
  Backoff,      // waiting before next retry after a failure
};

void begin();   // call from setup(); reads creds from settings, kicks STA
void loop();    // call every iteration of main loop(); non-blocking

State state();
String ip();    // empty when not Connected
int    rssi();  // 0 when not Connected
String hostname();  // "flashbee-<id>"

// Force reconnect after credentials change; safe to call any time.
void applyCreds();

}  // namespace netwifi
