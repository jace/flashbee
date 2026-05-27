#pragma once
#include <Arduino.h>

namespace profiles {

enum class Mode      : uint8_t { Auto = 0, Station = 1, Portable = 2, Stormchase = 3 };
enum class Effective : uint8_t { Station, Portable, Stormchase };

void begin();              // after settings::load() + netwifi::begin()
void tick();               // every loop(); AUTO resolve + debounce + boot transient
void setMode(Mode m);      // explicit (CLI/MQTT/UI): persist NVS + apply
Mode mode();               // configured mode
Effective effective();     // currently applied profile (valid only after begin())

const char* modeName(Mode m);
const char* effectiveName(Effective e);
bool parseMode(const String& s, Mode& out);   // "auto|station|portable|stormchase"

}  // namespace profiles
