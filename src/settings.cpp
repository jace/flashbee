#include "settings.h"
#include <Preferences.h>
#include <esp_mac.h>

namespace settings {

const ChipKnobs DATASHEET_DEFAULTS = {
  .nf = 2, .wd = 2, .sr = 2,
  .mnl = 0,        // single-strike
  .mask = true,    // MASK_DIST = 1 by default per progress.md
  .tuncap = 0,     // user must tune; init runs antenna calibration anyway
  .wdt_sec = 600,
  .pin = false,
};

ChipKnobs live = DATASHEET_DEFAULTS;

static ApplyToChipFn s_apply = nullptr;
static Preferences   s_prefs;
static char          s_id[7] = {0};  // 6 hex chars + NUL

void registerApplyToChip(ApplyToChipFn fn) { s_apply = fn; }

static void openRO()  { s_prefs.begin("flashbee", true);  }
static void openRW()  { s_prefs.begin("flashbee", false); }
static void close_()  { s_prefs.end(); }

void load() {
  openRO();
  // Existing NVS_KEY_TUNCAP ("tuncap") is already in main.ino; the value
  // semantics (uint8_t 0..15) match, so we reuse the same key. AFE stays
  // owned by setAfeMode() under its own NVS_KEY_AFE.
  live.nf      = s_prefs.getUChar("nf",      DATASHEET_DEFAULTS.nf);
  live.wd      = s_prefs.getUChar("wd",      DATASHEET_DEFAULTS.wd);
  live.sr      = s_prefs.getUChar("sr",      DATASHEET_DEFAULTS.sr);
  live.mnl     = s_prefs.getUChar("mnl",     DATASHEET_DEFAULTS.mnl);
  live.mask    = s_prefs.getBool ("mask",    DATASHEET_DEFAULTS.mask);
  live.tuncap  = s_prefs.getUChar("tuncap",  DATASHEET_DEFAULTS.tuncap);
  live.wdt_sec = s_prefs.getUShort("wdt_sec", DATASHEET_DEFAULTS.wdt_sec);
  live.pin     = s_prefs.getBool ("pin",     DATASHEET_DEFAULTS.pin);
  close_();
}

static void applyNow() { if (s_apply) s_apply(live); }

void setNf    (uint8_t v) { live.nf     = v & 0x07; applyNow(); }
void setWd    (uint8_t v) { live.wd     = v & 0x0F; applyNow(); }
void setSr    (uint8_t v) { live.sr     = v & 0x0F; applyNow(); }
void setMnl   (uint8_t v) { live.mnl    = v & 0x03; applyNow(); }
void setMask  (bool    v) { live.mask   = v;        applyNow(); }
void setTuncap(uint8_t v) { live.tuncap = v & 0x0F; applyNow(); }
void setWdtSec(uint16_t v){ live.wdt_sec= v;        applyNow(); }
void setPin   (bool    v) { live.pin    = v;        applyNow(); }

void save() {
  openRW();
  s_prefs.putUChar("nf",      live.nf);
  s_prefs.putUChar("wd",      live.wd);
  s_prefs.putUChar("sr",      live.sr);
  s_prefs.putUChar("mnl",     live.mnl);
  s_prefs.putBool ("mask",    live.mask);
  s_prefs.putUChar("tuncap",  live.tuncap);
  s_prefs.putUShort("wdt_sec",live.wdt_sec);
  s_prefs.putBool ("pin",     live.pin);
  close_();
}

void reset() {
  // Preserve tuncap — it's antenna calibration, not a behavioural knob.
  // Resetting it would silently discard a saved tune.
  uint8_t keepTuncap = live.tuncap;
  live = DATASHEET_DEFAULTS;
  live.tuncap = keepTuncap;
  applyNow();
}

// -- net knobs --------------------------------------------------------

static String getS(const char* k) {
  openRO();
  String v = s_prefs.getString(k, "");
  close_();
  return v;
}
static void setS(const char* k, const String& v) {
  openRW();
  if (v.length() == 0) s_prefs.remove(k);
  else                 s_prefs.putString(k, v);
  close_();
}

String getWifiSsid()              { return getS("wifi_ssid"); }
void   setWifiSsid(const String& v){ setS("wifi_ssid", v); }
String getWifiPw()                { return getS("wifi_pw"); }
void   setWifiPw(const String& v) { setS("wifi_pw", v); }
String getOtaPw()                 { return getS("ota_pw"); }
void   setOtaPw(const String& v)  { setS("ota_pw", v); }
String getMqttHost()              { return getS("mqtt_host"); }
void   setMqttHost(const String& v){ setS("mqtt_host", v); }
uint16_t getMqttPort() {
  openRO(); uint16_t v = s_prefs.getUShort("mqtt_port", 1883); close_(); return v;
}
void setMqttPort(uint16_t v) {
  openRW(); s_prefs.putUShort("mqtt_port", v); close_();
}
String getMqttUser()              { return getS("mqtt_user"); }
void   setMqttUser(const String& v){ setS("mqtt_user", v); }
String getMqttPw()                { return getS("mqtt_pw"); }
void   setMqttPw(const String& v) { setS("mqtt_pw", v); }
String getMqttPfx() {
  String v = getS("mqtt_pfx");
  if (v.length()) return v;
  String d = "flashbee/"; d += deviceId(); return d;
}
void   setMqttPfx(const String& v){ setS("mqtt_pfx", v); }
bool   getHaDisc() {
  openRO(); bool v = s_prefs.getBool("ha_disc", true); close_(); return v;
}
void   setHaDisc(bool v) {
  openRW(); s_prefs.putBool("ha_disc", v); close_();
}
uint8_t getProfileMode() {
  openRO(); uint8_t v = s_prefs.getUChar("profile_mode", 0); close_(); return v;
}
void setProfileMode(uint8_t v) {
  openRW(); s_prefs.putUChar("profile_mode", v); close_();
}

// Power-source (Phase B): VBAT below this (mV) forces Portable in AUTO.
// Chemistry-dependent — default Li-ion; LFP builds set ~3000. Overridable
// at build time with -DVBAT_PORTABLE_MV=<mv>.
#ifndef VBAT_PORTABLE_MV
#define VBAT_PORTABLE_MV 3900
#endif
static uint16_t s_vbatLo = 0;       // cached (0 = not yet loaded from NVS)
uint16_t getVbatPortableMv() {
  if (s_vbatLo == 0) {
    openRO(); s_vbatLo = s_prefs.getUShort("vbat_lo", VBAT_PORTABLE_MV); close_();
  }
  return s_vbatLo;                  // cheap after first load; safe to call per-tick
}
void setVbatPortableMv(uint16_t mv) {
  if (mv < 2500) mv = 2500;         // clamp to a plausible single-cell window
  if (mv > 4100) mv = 4100;
  s_vbatLo = mv;                    // update cache first -> takes effect immediately
  openRW(); s_prefs.putUShort("vbat_lo", mv); close_();
}

const char* deviceId() {
  if (s_id[0]) return s_id;
  uint8_t mac[6] = {0};
  // ESP_MAC_WIFI_STA = same MAC WiFi.macAddress() would return; reading
  // it via esp-idf avoids pulling WiFi.h into this TU (the LDF in
  // pioarduino doesn't chase WiFi -> Network reliably).
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
  snprintf(s_id, sizeof(s_id), "%02x%02x%02x", mac[3], mac[4], mac[5]);
  return s_id;
}

}  // namespace settings
