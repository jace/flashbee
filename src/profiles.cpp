#include "profiles.h"
#include "settings.h"
#include "net/wifi.h"
#include "net/remote_log.h"

// From main.ino (global scope):
extern void          setAfeMode(uint8_t gbValue);   // sets AFE_GB + outdoorMode
extern const uint8_t AFE_OUTDOOR_GB;
extern uint16_t      batteryMv;                      // non-blocking battery read

namespace profiles {

// Preset per effective profile. nf stays 2 (adaptive) for all.
struct Preset { uint8_t wd, sr, mnl; bool mask, pin; };
//                                wd sr mnl mask  pin
static const Preset STATION_P   = { 2, 2,  1, true,  false }; // mnl idx 1 = 5 strikes/15min
static const Preset PORTABLE_P  = { 2, 2,  0, true,  false }; // mnl idx 0 = every strike
static const Preset STORM_P     = { 1, 0,  0, false, true  }; // max sensitivity, frozen, maskoff

static Mode      s_mode = Mode::Auto;
static Effective s_eff  = Effective::Portable;   // meaningful only after begin()

// AUTO debounce / boot-transient state
static uint32_t  s_bootMs = 0;
static bool      s_bootPending = false;     // optimistic-Station window open
static uint32_t  s_wifiChangeMs = 0;        // when association last changed
static bool      s_lastAssoc = false;

static const Preset& presetFor(Effective e) {
  switch (e) {
    case Effective::Station:    return STATION_P;
    case Effective::Stormchase: return STORM_P;
    case Effective::Portable:
    default:                    return PORTABLE_P;
  }
}

static void apply(Effective e) {
  const Preset& p = presetFor(e);
  // settings setters update live AND push to the chip via the registered
  // applyChipKnobs callback. We do NOT save() here (avoid flash wear on every
  // auto-switch); the mode is persisted separately and re-applied at boot.
  settings::setNf(2);
  settings::setWd(p.wd);
  settings::setSr(p.sr);
  settings::setMnl(p.mnl);
  settings::setMask(p.mask);
  settings::setPin(p.pin);
  setAfeMode(AFE_OUTDOOR_GB);
  s_eff = e;
  netlog::LOG.printf("[profile] applied %s (wd=%u sr=%u mnl=%u mask=%u pin=%u)\r\n",
                     effectiveName(e), p.wd, p.sr, p.mnl, p.mask ? 1 : 0, p.pin ? 1 : 0);
}

static bool assocNow() { return netwifi::state() == netwifi::State::Connected; }

// Power-source gating (Phase B): below the configurable VBAT threshold a cell
// is discharging -> Portable (a mains station physically can't be here); above
// threshold+hysteresis -> the WiFi heuristic; inside the deadband, hold the
// last decision so a cell resting at the boundary can't flap. batteryMv is
// main.ino's non-blocking reading (0 = implausible / KE off).
#ifndef VBAT_HYST_MV
#define VBAT_HYST_MV 100
#endif
static Effective s_srcLatch = Effective::Portable;   // fail-safe default
static Effective resolveAuto(bool assoc) {
  Effective wifiPick = assoc ? Effective::Station : Effective::Portable;
  if (batteryMv == 0) return wifiPick;               // KE off / implausible A0
  uint16_t lo = settings::getVbatPortableMv();        // cached in settings; cheap
  if      (batteryMv < lo)                s_srcLatch = Effective::Portable;
  else if (batteryMv > lo + VBAT_HYST_MV) s_srcLatch = wifiPick;
  return s_srcLatch;                                  // deadband: hold latch
}

void begin() {
  uint8_t raw = settings::getProfileMode();
  s_mode = (raw <= (uint8_t)Mode::Stormchase) ? (Mode)raw : Mode::Auto;  // guard corrupt/future NVS
  bool assoc = assocNow();
  s_bootMs = millis();
  s_lastAssoc = assoc;
  s_wifiChangeMs = s_bootMs;
  if (s_mode == Mode::Auto) {
    // Optimistic: if creds exist, assume Station during the boot connect window.
    bool haveCreds = settings::getWifiSsid().length() > 0;
    s_bootPending = haveCreds && !assoc;
    apply((haveCreds || assoc) ? Effective::Station : Effective::Portable);
  } else {
    apply(s_mode == Mode::Station    ? Effective::Station :
          s_mode == Mode::Stormchase ? Effective::Stormchase : Effective::Portable);
  }
}

void tick() {
  if (s_mode != Mode::Auto) return;
  uint32_t now = millis();
  bool assoc = assocNow();

  // Boot transient: optimistic Station; fall to Portable if not associated
  // within 60 s of boot.
  if (s_bootPending) {
    if (assoc) { s_bootPending = false; }
    else if ((int32_t)(now - s_bootMs) > 60000) {
      s_bootPending = false;
      if (s_eff != Effective::Portable) apply(Effective::Portable);
    }
    return;
  }

  // Debounced association tracking (30 s stable before switching).
  if (assoc != s_lastAssoc) { s_lastAssoc = assoc; s_wifiChangeMs = now; return; }
  if ((int32_t)(now - s_wifiChangeMs) < 30000) return;
  Effective want = resolveAuto(assoc);
  if (want != s_eff) apply(want);
}

void setMode(Mode m) {
  s_mode = m;
  settings::setProfileMode((uint8_t)m);
  s_bootPending = false;
  if (m == Mode::Auto) {
    // Effective profile keys on actual association, not creds presence —
    // a device with home creds taken off-network resolves to Portable. (The
    // optimistic-Station carve-out is boot-only, in begin().) tick() handles
    // any later transition, debounced.
    bool assoc = assocNow();
    apply(resolveAuto(assoc));
    s_lastAssoc = assoc; s_wifiChangeMs = millis();
  } else {
    apply(m == Mode::Station    ? Effective::Station :
          m == Mode::Stormchase ? Effective::Stormchase : Effective::Portable);
  }
}

Mode mode() { return s_mode; }
Effective effective() { return s_eff; }

const char* modeName(Mode m) {
  switch (m) { case Mode::Auto: return "auto"; case Mode::Station: return "station";
               case Mode::Portable: return "portable"; default: return "stormchase"; }
}
const char* effectiveName(Effective e) {
  switch (e) { case Effective::Station: return "station";
               case Effective::Stormchase: return "stormchase"; default: return "portable"; }
}
bool parseMode(const String& s, Mode& out) {
  String t = s; t.trim(); t.toLowerCase();
  if (t == "auto")       { out = Mode::Auto; return true; }
  if (t == "station")    { out = Mode::Station; return true; }
  if (t == "portable")   { out = Mode::Portable; return true; }
  if (t == "stormchase") { out = Mode::Stormchase; return true; }
  return false;
}

}  // namespace profiles
