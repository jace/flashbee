#pragma once
#include <Arduino.h>

namespace settings {

// AS3935 chip knobs. Setters apply side effects to the live AS3935 register
// AND persist to NVS only when explicitly committed via save().
//
// AFE_GB is deliberately NOT in here — it has a pre-existing NVS key
// (NVS_KEY_AFE) and a setAfeMode() helper that the UI button already
// uses. The new 'afe in|out' CLI command goes through setAfeMode() too.
// Keeping one source of truth avoids a key collision in the 'flashbee'
// namespace.
struct ChipKnobs {
  uint8_t  nf;       // 0..7
  uint8_t  wd;       // 0..15 (calibrated 0..10)
  uint8_t  sr;       // 0..15 (calibrated 0..11)
  uint8_t  mnl;      // MIN_NUM_LIGH index 0..3 → 1/5/9/16
  bool     mask;     // MASK_DIST
  uint8_t  tuncap;   // 0..15
  uint16_t wdt_sec;  // software watchdog re-init period
  bool     pin;      // freeze auto-tighten/loosen
};

// Defaults from the AS3935 datasheet + our floor decisions. Used by reset().
extern const ChipKnobs DATASHEET_DEFAULTS;

// In-memory live values. Read by main.ino's existing globals; setters
// keep both in sync.
extern ChipKnobs live;

// Boot path: load all values from NVS, applying datasheet defaults for
// missing keys. Does NOT touch hardware (caller pushes them after AS3935
// init).
void load();

// Push the in-memory live values into the AS3935 registers via the
// existing applyWatchdogSpike(), setAfeMode(), etc. helpers defined in
// main.ino. Declared as a callback so settings.cpp stays free of chip
// code.
using ApplyToChipFn = void (*)(const ChipKnobs&);
void registerApplyToChip(ApplyToChipFn fn);

// Setters: update live, apply to chip (via the registered callback), do
// NOT touch NVS. Use save() to persist.
void setNf(uint8_t v);
void setWd(uint8_t v);
void setSr(uint8_t v);
void setMnl(uint8_t v);
void setMask(bool v);
void setTuncap(uint8_t v);
void setWdtSec(uint16_t v);
void setPin(bool v);

// Persist current live values into NVS as the new defaults.
void save();

// Restore datasheet defaults to live + chip; does NOT touch NVS.
void reset();

// Net knobs (string-typed; empty = disabled). Persistence is immediate —
// these are typed by the user once and expected to survive reboot.
String getWifiSsid();
void   setWifiSsid(const String& v);
String getWifiPw();
void   setWifiPw(const String& v);
String getOtaPw();
void   setOtaPw(const String& v);
String getMqttHost();
void   setMqttHost(const String& v);
uint16_t getMqttPort();
void     setMqttPort(uint16_t v);
String getMqttUser();
void   setMqttUser(const String& v);
String getMqttPw();
void   setMqttPw(const String& v);
String getMqttPfx();           // returns default "flashbee/<id>" if unset
void   setMqttPfx(const String& v);
bool   getHaDisc();
void   setHaDisc(bool v);
// Operating-profile mode: 0=AUTO, 1=STATION, 2=PORTABLE, 3=STORMCHASE.
// Default AUTO. The profiles module owns the meaning; settings just stores it.
uint8_t getProfileMode();
void    setProfileMode(uint8_t v);
// Power-source gating (Phase B): VBAT (mV) below which AUTO forces Portable.
// Chemistry-dependent; persisted immediately. See setter for clamp range.
uint16_t getVbatPortableMv();
void     setVbatPortableMv(uint16_t mv);

// Device id: lowercase hex of last 3 bytes of WiFi STA MAC, no separator.
// Computed once at boot from WiFi.macAddress(); cached.
const char* deviceId();

}  // namespace settings
