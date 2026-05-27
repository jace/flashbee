#pragma once
#include <Arduino.h>

namespace netmqtt {

void begin();  // call from setup after netwifi::begin()
void loop();   // call every loop iteration; non-blocking

// Per-event payload. kind is "L" | "D" | "NH".
void publishEvent(const char* kind, uint8_t dist_km, uint32_t energy);

// Force a state publish now (caller modified a knob, e.g.).
void publishStateNow();

bool connected();

}  // namespace netmqtt
