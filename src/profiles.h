#pragma once
#include <Arduino.h>

// Power-source detection tunables. These are **chemistry-fixed hardware
// constants**, not runtime settings: set once per build for the cell type and
// never changed in the field. Override at build time only.
//   Li-ion / LiPo (default): 3900     LiFePO4: ~3000
#ifndef VBAT_PORTABLE_MV
#define VBAT_PORTABLE_MV 3900   // VBAT (mV) below which AUTO forces Portable
#endif
#ifndef VBAT_HYST_MV
#define VBAT_HYST_MV 100        // deadband above the threshold (anti-flap)
#endif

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
