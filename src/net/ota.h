#pragma once
#include <Arduino.h>

namespace netota {

void begin();   // call once from setup AFTER netwifi::begin()
void loop();    // call every loop iteration; no-op when not connected

bool inProgress();   // true between OTA start and end/abort
}
