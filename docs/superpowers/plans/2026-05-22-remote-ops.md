# Remote Ops Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make Flashbee deployable for unattended storm sessions — WiFi + ArduinoOTA + optional MQTT (HA discovery) + remote log + every AS3935 knob runtime-tunable, without re-flashing.

**Architecture:** Six dependency-ordered waves. Each wave builds and flashes on its own and is verified against real hardware before commit. The first wave extracts a settings registry and a command parser from the existing 1600-line `src/main.ino`; subsequent waves layer WiFi → OTA → log mux → MQTT → HA discovery on top. The single `parseAndExec()` command path is reused by Serial and (later) by MQTT cmd topic.

**Tech Stack:** PlatformIO + Arduino-ESP32 (pioarduino fork for C6). ESP32-C3 and ESP32-C6 XIAO. Existing libs: Seeed_GFX, Preferences (NVS). Added: `knolleary/PubSubClient @ ^2.8`. No new build-system pieces.

**Spec:** [`docs/superpowers/specs/2026-05-19-remote-ops-design.md`](../specs/2026-05-19-remote-ops-design.md) is authoritative for topic conventions, JSON payloads, knob ranges, and acceptance criteria. The plan references the spec rather than restating it.

**Testing model:** Embedded firmware, no native test harness in-tree. Verification is hardware-in-the-loop: build, flash to the C6 unit on `/dev/ttyACM0`, exercise via Serial CLI and (from Wave 4 onward) `mosquitto_sub`/`mosquitto_pub`. Each task lists explicit observable behaviour to confirm before committing.

---

## File Structure

New files created across the plan:

| File                          | Responsibility                                         | First introduced in |
|-------------------------------|--------------------------------------------------------|---------------------|
| `src/settings.h`              | Typed registry surface (declarations)                  | Wave 0              |
| `src/settings.cpp`            | NVS-backed storage + side-effect application           | Wave 0              |
| `src/cli.h`                   | `parseAndExec(line, out)` entry point                  | Wave 0              |
| `src/cli.cpp`                 | Command parser + dispatch table                        | Wave 0              |
| `src/net/wifi.h`              | WiFi state machine API                                 | Wave 1              |
| `src/net/wifi.cpp`            | Non-blocking STA connect / reconnect / mDNS            | Wave 1              |
| `src/net/ota.h`               | ArduinoOTA wrapper API                                 | Wave 2              |
| `src/net/ota.cpp`             | OTA bring-up, password gating, mid-update display      | Wave 2              |
| `src/net/remote_log.h`        | `LOG` global (`Print` subclass)                        | Wave 3              |
| `src/net/remote_log.cpp`      | Tee Serial + ring buffer + MQTT publish hook           | Wave 3              |
| `src/net/mqtt.h`              | MQTT module API                                        | Wave 4              |
| `src/net/mqtt.cpp`            | PubSubClient wrapper, LWT, telemetry, cmd subscription | Wave 4              |
| `src/net/ha_discovery.h`      | HA discovery payload builder API                       | Wave 5              |
| `src/net/ha_discovery.cpp`    | HA discovery payload builder                           | Wave 5              |

Modified files (across all waves):
- `src/main.ino` — orchestration only by end of plan; existing UI/AS3935 code stays put. Touched in every wave but in small, targeted edits.
- `platformio.ini` — partition scheme, lib deps, two new OTA-flavoured envs.
- `progress.md` — append "what's done" note at end of each wave.

**Refactor scope discipline:** existing UI/display, antenna tune, battery, touch, AS3935 register helpers stay in `main.ino`. The plan only extracts what's needed for the new code paths to be clean (settings registry, command parser). No speculative module splits.

---

## Wave 0 — Settings registry + command parser extraction

Goal: every existing CLI command keeps working, all new knobs from the spec become live-tunable, settings persist across reboot, and the `tightenFilters` ratchet can be pinned. No network code yet.

### Task 0.1: Inventory existing NVS keys and CLI handlers

**Files:**
- Read: `src/main.ino`

- [ ] **Step 1: Confirm current NVS usage**

Run: `grep -n 'NVS_KEY\|prefs\.\|Preferences' src/main.ino`

Expected: keys `tuncap`, `tunhz`, `afe`, `tmout`, `sleep` under namespace `flashbee`. These stay — the new registry adds keys, it does not replace existing reads/writes.

- [ ] **Step 2: Confirm existing CLI commands**

Run: `grep -n 'equalsIgnoreCase\|startsWith.*\"' src/main.ino`

Expected list of commands handled in `pollSerialCmd()`: `checkint` / `i`, `maskoff`, `maskon`, `wd ` (prefix), `sr ` (prefix), `stat`. These also stay, but their bodies move into the new `parseAndExec()`.

- [ ] **Step 3: No commit**

Inventory only; nothing changed.

### Task 0.2: Create `src/settings.h` skeleton

**Files:**
- Create: `src/settings.h`

- [ ] **Step 1: Write the header**

```cpp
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

// Device id: lowercase hex of last 3 bytes of WiFi STA MAC, no separator.
// Computed once at boot from WiFi.macAddress(); cached.
const char* deviceId();

}  // namespace settings
```

- [ ] **Step 2: Build, ensure header compiles**

Run: `pio run -e seeed_xiao_esp32c6` (the build will still link without settings.cpp because nothing references the header yet)

Expected: build succeeds.

- [ ] **Step 3: Commit**

```bash
git add src/settings.h
git commit -m "settings: add registry header (no implementation yet)

First step of the remote-ops refactor: declare the API surface
for the NVS-backed settings registry per the
2026-05-19-remote-ops design. No callers wired up yet."
```

### Task 0.3: Implement `src/settings.cpp`

**Files:**
- Create: `src/settings.cpp`
- Modify: `platformio.ini` (no change yet — but next task will)

- [ ] **Step 1: Write the implementation**

```cpp
#include "settings.h"
#include <Preferences.h>
#include <WiFi.h>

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
  // Existing NVS_KEY_AFE ("afe") and NVS_KEY_TUNCAP ("tuncap") are
  // already in use by main.ino. tuncap collides by name; the value
  // semantics (uint8_t 0..15) match, so we reuse the same key here.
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

void reset() { live = DATASHEET_DEFAULTS; applyNow(); }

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

const char* deviceId() {
  if (s_id[0]) return s_id;
  uint8_t mac[6];
  WiFi.macAddress(mac);
  snprintf(s_id, sizeof(s_id), "%02x%02x%02x", mac[3], mac[4], mac[5]);
  return s_id;
}

}  // namespace settings
```

- [ ] **Step 2: Build**

Run: `pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 10`

Expected: `SUCCESS`. The new TU links but has no callers yet.

- [ ] **Step 3: Commit**

```bash
git add src/settings.cpp
git commit -m "settings: implement NVS-backed registry

All chip knobs plus net knobs land in NVS under the existing
'flashbee' namespace. Chip-knob setters apply via a registered
callback so settings.cpp stays free of AS3935 register code."
```

### Task 0.4: Extract command parser into `src/cli.{h,cpp}`

**Files:**
- Create: `src/cli.h`
- Create: `src/cli.cpp`
- Modify: `src/main.ino` — replace body of `pollSerialCmd()` with a call into the new parser

- [ ] **Step 1: Write `src/cli.h`**

```cpp
#pragma once
#include <Arduino.h>

namespace cli {

// Execute one CRLF-stripped command line. Writes any response (success
// confirmations, errors, multi-line dumps) to `out`. Returns true if the
// command was recognised, false otherwise (caller may print a "try:"
// help line).
bool parseAndExec(const String& line, Print& out);

// Print the standard "try:" help line listing all known commands.
void printHelp(Print& out);

}  // namespace cli
```

- [ ] **Step 2: Write `src/cli.cpp`**

```cpp
#include "cli.h"
#include "settings.h"

// These are defined in main.ino. Declared here so cli.cpp can call them
// without a header churn. strikeCount is `int` in main.ino — match it
// here (extern type mismatch links but reads wrong bytes).
extern void  runIntPinCheck();
extern bool  i2cRead(uint8_t reg, uint8_t& v);
extern int   strikeCount;

namespace cli {

static bool argInt(const String& line, size_t prefixLen, long& out) {
  String tail = line.substring(prefixLen);
  tail.trim();
  if (!tail.length()) return false;
  out = tail.toInt();
  return true;
}

static bool argOnOff(const String& line, size_t prefixLen, bool& out) {
  String tail = line.substring(prefixLen);
  tail.trim();
  if (tail.equalsIgnoreCase("on"))  { out = true;  return true; }
  if (tail.equalsIgnoreCase("off")) { out = false; return true; }
  if (tail.equalsIgnoreCase("in"))  { out = true;  return true; }
  if (tail.equalsIgnoreCase("out")) { out = false; return true; }
  return false;
}

static void cmdStat(Print& out) {
  uint8_t r0=0,r1=0,r2=0,r3=0,r7=0,r8=0;
  i2cRead(0x00,r0); i2cRead(0x01,r1); i2cRead(0x02,r2);
  i2cRead(0x03,r3); i2cRead(0x07,r7); i2cRead(0x08,r8);
  out.printf("[stat] AFE=0x%02X NF_WDG=0x%02X CLSTAT_SREJ=0x%02X "
             "LCO_INT=0x%02X DIST=0x%02X TUN=0x%02X\r\n",
             r0,r1,r2,r3,r7,r8);
  const auto& k = settings::live;
  extern bool outdoorMode;
  out.printf("[stat] NF=%u WD=%u SR=%u MNL=%u MASK=%u TUN=%u "
             "WDT=%us AFE=%s PIN=%u strikes=%lu\r\n",
             k.nf,k.wd,k.sr,k.mnl,k.mask?1:0,k.tuncap,k.wdt_sec,
             outdoorMode?"OUT":"IN", k.pin?1:0,
             (unsigned long)strikeCount);
}

bool parseAndExec(const String& raw, Print& out) {
  String line = raw; line.trim();
  if (!line.length()) return false;

  // -- AS3935 probes / status --
  if (line.equalsIgnoreCase("checkint") || line.equalsIgnoreCase("i")) {
    runIntPinCheck(); return true;
  }
  if (line.equalsIgnoreCase("stat")) { cmdStat(out); return true; }
  if (line.equalsIgnoreCase("help")) { printHelp(out); return true; }

  // -- chip knobs --
  if (line.equalsIgnoreCase("maskoff")) {
    settings::setMask(false);
    out.println(F("[cmd] MASK_DIST=0 — disturbers will now print"));
    return true;
  }
  if (line.equalsIgnoreCase("maskon")) {
    settings::setMask(true);
    out.println(F("[cmd] MASK_DIST=1 — disturbers suppressed"));
    return true;
  }
  long v;
  if (line.startsWith("wd ") || line.startsWith("WD ")) {
    if (argInt(line, 3, v) && v >= 0 && v <= 15) {
      settings::setWd((uint8_t)v); out.printf("[cmd] WDTH=%ld\r\n", v); return true;
    }
    out.println(F("[cmd] wd: 0..15")); return true;
  }
  if (line.startsWith("sr ") || line.startsWith("SR ")) {
    if (argInt(line, 3, v) && v >= 0 && v <= 15) {
      settings::setSr((uint8_t)v); out.printf("[cmd] SREJ=%ld\r\n", v); return true;
    }
    out.println(F("[cmd] sr: 0..15")); return true;
  }
  if (line.startsWith("nf ")) {
    if (argInt(line, 3, v) && v >= 0 && v <= 7) {
      settings::setNf((uint8_t)v); out.printf("[cmd] NF=%ld\r\n", v); return true;
    }
    out.println(F("[cmd] nf: 0..7")); return true;
  }
  if (line.startsWith("mnl ")) {
    if (argInt(line, 4, v) && v >= 0 && v <= 3) {
      settings::setMnl((uint8_t)v); out.printf("[cmd] MNL=%ld\r\n", v); return true;
    }
    out.println(F("[cmd] mnl: 0..3 (1/5/9/16 strikes)")); return true;
  }
  if (line.startsWith("afe ")) {
    // setAfeMode() is the existing single source of truth for AFE_GB —
    // it persists via NVS_KEY_AFE and prints "[afe] mode -> ..." itself.
    // Raw register values (datasheet §8.10): 0x24 = INDOOR, 0x1C = OUTDOOR.
    extern void setAfeMode(uint8_t gbValue);
    bool on;
    if (argOnOff(line, 4, on)) {
      setAfeMode(on ? 0x24 : 0x1C);
      return true;
    }
    out.println(F("[cmd] afe: in|out")); return true;
  }
  if (line.startsWith("tuncap ")) {
    if (argInt(line, 7, v) && v >= 0 && v <= 15) {
      settings::setTuncap((uint8_t)v);
      out.printf("[cmd] TUNCAP=%ld\r\n", v); return true;
    }
    out.println(F("[cmd] tuncap: 0..15")); return true;
  }
  if (line.startsWith("wdt ")) {
    if (argInt(line, 4, v) && v >= 60 && v <= 3600) {
      settings::setWdtSec((uint16_t)v);
      out.printf("[cmd] WDT=%lds\r\n", v); return true;
    }
    out.println(F("[cmd] wdt: 60..3600 (seconds)")); return true;
  }
  if (line.startsWith("pin ")) {
    bool on;
    if (argOnOff(line, 4, on)) {
      settings::setPin(on);
      out.printf("[cmd] PIN=%s\r\n", on ? "on" : "off"); return true;
    }
    out.println(F("[cmd] pin: on|off")); return true;
  }
  if (line.equalsIgnoreCase("save")) {
    settings::save(); out.println(F("[cmd] saved")); return true;
  }
  if (line.equalsIgnoreCase("reset")) {
    settings::reset(); out.println(F("[cmd] defaults restored (not yet saved)")); return true;
  }

  out.print(F("[cmd] unknown: ")); out.println(line);
  printHelp(out);
  return false;
}

void printHelp(Print& out) {
  out.println(F("[cmd] try: checkint | maskoff | maskon | wd N | sr N | "
                "nf N | mnl N | afe in|out | tuncap N | wdt N | pin on|off | "
                "save | reset | stat"));
}

}  // namespace cli
```

- [ ] **Step 3: Replace body of `pollSerialCmd()` in `src/main.ino`**

Find the existing function (around line 887) and replace its body so it accumulates a line and hands off to `cli::parseAndExec(line, Serial)`. The static `String buf` accumulator stays; only the dispatch chain changes.

Replace lines from the start of the `while (Serial.available())` loop body down through the final `[cmd] try: ...` fallback with:

```cpp
void pollSerialCmd() {
  static String buf;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      cli::parseAndExec(buf, Serial);
      buf = "";
    } else if (buf.length() < 96) {
      buf += c;
    }
  }
}
```

Add `#include "cli.h"` near the other local includes at the top of `main.ino`.

- [ ] **Step 4: Build**

Run: `pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 10`

Expected: SUCCESS. Linker errors at this stage mean one of the `extern` declarations in `cli.cpp` doesn't match `main.ino`'s definition — fix by matching signatures.

- [ ] **Step 5: Flash and exercise**

Run: `pio run -e seeed_xiao_esp32c6 -t upload --upload-port /dev/ttyACM0`

In a second terminal (or your existing background tail): send each existing command and confirm equivalent output.

```bash
printf '\r\n' > /dev/ttyACM0
printf 'stat\r\n' > /dev/ttyACM0
printf 'wd 1\r\n' > /dev/ttyACM0
printf 'sr 0\r\n' > /dev/ttyACM0
printf 'maskoff\r\n' > /dev/ttyACM0
printf 'maskon\r\n' > /dev/ttyACM0
printf 'i\r\n' > /dev/ttyACM0
```

Expected: each command prints its existing `[cmd] …` confirmation; `stat` now also prints `MNL`, `MASK`, `TUN`, `WDT`, `PIN` columns. `checkint` still runs the LCO→INT routing.

- [ ] **Step 6: Commit**

```bash
git add src/cli.h src/cli.cpp src/main.ino
git commit -m "cli: extract serial parser into reusable parseAndExec

Body of pollSerialCmd() moves into cli::parseAndExec(line, Print&).
Existing commands behave identically; new commands (nf, mnl, afe,
tuncap, wdt, pin, save, reset) wired up via the settings registry.
MQTT cmd channel will reuse parseAndExec() in wave 4."
```

### Task 0.5: Wire settings into AS3935 init + watchdog re-init

**Files:**
- Modify: `src/main.ino`

- [ ] **Step 1: Add settings::apply-to-chip glue near initAS3935()**

Locate `initAS3935()` (search `noiseFloor = 2;` around line 392) and the watchdog re-init block (around line 1132). Both currently hardcode `noiseFloor=2; watchdogLvl=2; spikeRej=2;` then write the regs.

Add a helper near the AS3935 driver section:

```cpp
static void applyChipKnobs(const settings::ChipKnobs& k) {
  noiseFloor   = k.nf;
  watchdogLvl  = k.wd;
  spikeRej     = k.sr;
  writeReg(REG_NF_WDG, (noiseFloor << 4) | (watchdogLvl & WDTH_MASK));
  maskWrite(REG_CLSTAT_SREJ, MIN_NUM_LIGH_MASK | SREJ_MASK,
            (k.mnl << 4) | (k.sr & SREJ_MASK));
  maskWrite(REG_LCO_INT, MASK_DIST_BIT, k.mask ? MASK_DIST_BIT : 0);
  maskWrite(REG_TUN_CAP, TUN_CAP_MASK, k.tuncap & TUN_CAP_MASK);
  // AFE is owned by setAfeMode() — not touched here.
}
```

`TUN_CAP_MASK` and `MASK_DIST_BIT` already exist (around lines 70 and 53 of main.ino respectively).

- [ ] **Step 2: Register and wire in setup()**

In `setup()`, after Serial.begin and `Wire.begin()` but before `initAS3935()`:

```cpp
settings::load();
settings::registerApplyToChip(applyChipKnobs);
```

Inside `initAS3935()`, replace the hardcoded `noiseFloor = 2; watchdogLvl = 2; spikeRej = 2;` block with `applyChipKnobs(settings::live);`.

In the watchdog re-init block (the SENSOR_WDT_MS path around line 1132), also replace the hardcoded NF/WD/SR=2 writes with `applyChipKnobs(settings::live);` — same line saved.

- [ ] **Step 3: Honour `pin` in tightenFilters/loosenFilters**

Edit `tightenFilters()` and `loosenFilters()` (lines 330–339) so the first statement of each function returns early if pinned:

```cpp
void tightenFilters() {
  if (settings::live.pin) return;
  // ... rest unchanged ...
}
void loosenFilters() {
  if (settings::live.pin) return;
  // ... rest unchanged ...
}
```

Same for `raiseNoiseFloor()` / `lowerNoiseFloor()` (lines 340–360):

```cpp
void raiseNoiseFloor() {
  if (settings::live.pin) return;
  // ... rest unchanged ...
}
void lowerNoiseFloor() {
  if (settings::live.pin) return;
  // ... rest unchanged ...
}
```

- [ ] **Step 4: Make SENSOR_WDT_MS configurable**

Find the `static const uint32_t SENSOR_WDT_MS = 600000;` (or the `#define SENSOR_WDT_MS 600000UL` around line 126). Replace its use sites with `(settings::live.wdt_sec * 1000UL)`.

Search: `grep -n SENSOR_WDT_MS src/main.ino`
Replace each call-site with the dynamic expression.

- [ ] **Step 5: Build, flash, verify**

```bash
pio run -e seeed_xiao_esp32c6 -t upload --upload-port /dev/ttyACM0
```

Then over serial:

```
stat                  # NF=2 WD=2 SR=2 MNL=0 MASK=1 PIN=0 (defaults)
wd 1
pin on
maskoff
# wait for a [D] event (or fire one with another command interaction)
stat                  # should still show WD=1, PIN=1, MASK=0
save
# power-cycle (yank USB / press reset)
stat                  # NF=2 WD=1 SR=0 MNL=0 MASK=0 PIN=1 (persisted)
reset
stat                  # back to datasheet defaults (live only; not saved)
```

Expected: `pin` actually keeps `wd 1` from being bumped by `tightenFilters` after a `[D]`. The `save` survives reboot. `reset` restores in-memory values without persisting.

- [ ] **Step 6: Commit**

```bash
git add src/main.ino
git commit -m "as3935: drive chip from settings registry; honour pin flag

initAS3935() and the 10-min watchdog re-init both apply
settings::live via applyChipKnobs(). tightenFilters/loosenFilters
and raise/lowerNoiseFloor short-circuit when pin=1, resolving the
progress.md ratchet-undoes-user-tuning issue surfaced 2026-05-18.
SENSOR_WDT_MS becomes settings::live.wdt_sec * 1000."
```

### Task 0.6: Wave 0 acceptance + progress.md note

**Files:**
- Modify: `progress.md`

- [ ] **Step 1: Run the wave-0 acceptance checklist**

All on the C6, USB-flashed, no network code yet:

```
stat                     # all knob columns present
wd 1; sr 0; nf 2; mnl 0; afe out; tuncap 9; wdt 600; pin on
save
# reboot
stat                     # values preserved
reset                    # back to defaults in memory
maskoff
# trigger a [D] (any storm or RFI source) → wd should NOT bump (pin on)
maskon
```

- [ ] **Step 2: Append wave-0 note to progress.md**

Add a brief "Wave 0 done" entry under the 2026-05-18 section noting the new `pin`, `nf`, `mnl`, `afe`, `tuncap`, `wdt`, `save`, `reset` commands and that the registry + parser are now standalone.

- [ ] **Step 3: Commit**

```bash
git add progress.md
git commit -m "progress: record wave-0 (settings registry) completion"
```

Wave 0 done. The firmware behaves identically to today plus the new live-tunables.

---

## Wave 1 — WiFi

Goal: device joins a saved WiFi network non-blockingly; existing UI/sensor loop is unaffected when WiFi is down or no creds are set. Adds the `wifi`, `wifi off`, and `id` CLI commands.

### Task 1.1: Switch partition scheme + add WiFi headers to build

**Files:**
- Modify: `platformio.ini`

- [ ] **Step 1: Edit `platformio.ini`**

Under the shared `[env]` section, add:

```ini
board_build.partitions = min_spiffs.csv
```

`min_spiffs.csv` ships with the ESP32 Arduino core and gives 1.9 MB / 1.9 MB OTA app slots plus ~190 KB SPIFFS. No `lib_deps` change in this task (`WiFi.h` ships with the core).

- [ ] **Step 2: Build both envs**

```bash
pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 5
pio run -e seeed_xiao_esp32c3 2>&1 | tail -n 5
```

Expected: both SUCCESS. Linker / partition-too-small failures here mean an unusually fat lib pulled in elsewhere — investigate before continuing.

- [ ] **Step 3: Flash to C6 and confirm boot is unaffected**

```bash
pio run -e seeed_xiao_esp32c6 -t upload --upload-port /dev/ttyACM0
```

Wait for boot. The UI should come up exactly as before. Serial `stat` still works.

- [ ] **Step 4: Commit**

```bash
git add platformio.ini
git commit -m "build: switch to min_spiffs partition scheme for OTA headroom

1.9 MB/1.9 MB OTA slots + 190 KB SPIFFS. Required for the
ArduinoOTA path landing in wave 2; harmless until then."
```

### Task 1.2: Add `src/net/wifi.{h,cpp}`

**Files:**
- Create: `src/net/wifi.h`
- Create: `src/net/wifi.cpp`

- [ ] **Step 1: `src/net/wifi.h`**

```cpp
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
```

- [ ] **Step 2: `src/net/wifi.cpp`**

```cpp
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
```

- [ ] **Step 3: Build**

`pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 5`

Expected: SUCCESS.

- [ ] **Step 4: Commit**

```bash
git add src/net/wifi.h src/net/wifi.cpp
git commit -m "wifi: non-blocking STA state machine + mDNS

Reads creds from settings::, exponential backoff up to 60 s on
failure, mDNS hostname flashbee-<id>.local on connect. No callers
wired up yet."
```

### Task 1.3: Wire WiFi into setup/loop + add CLI commands

**Files:**
- Modify: `src/main.ino`
- Modify: `src/cli.cpp`

- [ ] **Step 1: Wire setup/loop**

In `main.ino`:

Add at the top with other local includes:
```cpp
#include "net/wifi.h"
```

In `setup()`, after `settings::load();`:
```cpp
netwifi::begin();
```

In `loop()`, near the top before the touch poll:
```cpp
netwifi::loop();
```

- [ ] **Step 2: Add `wifi` / `id` commands to `cli.cpp`**

In `parseAndExec`, after the `reset` handler and before the unknown-command fall-through:

```cpp
if (line.equalsIgnoreCase("id")) {
  out.printf("[id] %s  host=%s.local  ip=%s  rssi=%d  state=%d\r\n",
             settings::deviceId(), netwifi::hostname().c_str(),
             netwifi::ip().c_str(), netwifi::rssi(), (int)netwifi::state());
  return true;
}
if (line.equalsIgnoreCase("wifi off")) {
  settings::setWifiSsid("");
  settings::setWifiPw("");
  out.println(F("[cmd] wifi creds cleared — rebooting"));
  delay(200); ESP.restart();
  return true;
}
if (line.startsWith("wifi ")) {
  // expected: "wifi SSID PASS"  (PASS may contain spaces — take rest of line)
  String tail = line.substring(5);
  int sp = tail.indexOf(' ');
  if (sp <= 0) { out.println(F("[cmd] wifi <ssid> <pass>")); return true; }
  String ssid = tail.substring(0, sp);
  String pw   = tail.substring(sp + 1);
  ssid.trim(); pw.trim();
  settings::setWifiSsid(ssid);
  settings::setWifiPw(pw);
  out.printf("[cmd] wifi creds saved (ssid=%s) — reconnecting\r\n", ssid.c_str());
  netwifi::applyCreds();
  return true;
}
```

Add `#include "net/wifi.h"` at the top of `cli.cpp`.

Update `printHelp` to include `wifi SSID PASS | wifi off | id`.

- [ ] **Step 3: Build, flash**

```bash
pio run -e seeed_xiao_esp32c6 -t upload --upload-port /dev/ttyACM0
```

- [ ] **Step 4: Provision a network and verify**

Substitute your own SSID / pass:

```
wifi MyHomeAP correcthorsebatterystaple
# wait ~5 s
id
```

Expected: `[id]` line shows `host=flashbee-<id>.local`, an IP from the network, RSSI in dBm, `state=2` (Connected). From another machine on the LAN: `ping flashbee-<id>.local` succeeds.

Try `wifi off` and confirm the device reboots without joining anything. Then re-provision.

- [ ] **Step 5: Commit**

```bash
git add src/main.ino src/cli.cpp
git commit -m "wifi: wire into setup/loop, add wifi/id CLI commands

Device joins a saved network on boot, surfaces state via 'id'.
'wifi SSID PASS' persists creds and triggers reconnect."
```

### Task 1.4: Wave 1 acceptance + progress.md

**Files:**
- Modify: `progress.md`

- [ ] **Step 1: Run acceptance**

- `wifi <ssid> <pass>` joins; `id` confirms IP + RSSI.
- Reboot device → re-joins automatically.
- Power down AP for 30 s → `id` shows `state=3` (Backoff); bring AP back → reconnects within ~60 s.
- `wifi off` clears creds and reboots offline. UI still functional.

- [ ] **Step 2: Append wave-1 note to progress.md**

One paragraph noting WiFi/mDNS works on both C3 and C6, hostnames, the `wifi`/`id` commands.

- [ ] **Step 3: Commit**

```bash
git add progress.md
git commit -m "progress: record wave-1 (WiFi) completion"
```

---

## Wave 2 — ArduinoOTA

Goal: flash the device over WiFi from PlatformIO. Adds `ota_pw` CLI command and OTA-flavoured PIO envs.

### Task 2.1: Add `src/net/ota.{h,cpp}`

**Files:**
- Create: `src/net/ota.h`
- Create: `src/net/ota.cpp`

- [ ] **Step 1: `src/net/ota.h`**

```cpp
#pragma once
#include <Arduino.h>

namespace netota {

void begin();   // call once from setup AFTER netwifi::begin()
void loop();    // call every loop iteration; no-op when not connected

bool inProgress();   // true between OTA start and end/abort
}
```

- [ ] **Step 2: `src/net/ota.cpp`**

```cpp
#include "ota.h"
#include "wifi.h"
#include "../settings.h"
#include <ArduinoOTA.h>

namespace netota {

static bool s_started = false;
static bool s_in_progress = false;

static void startServer() {
  String pw = settings::getOtaPw();
  if (pw.length() == 0) {
    Serial.println(F("[ota] no password set — OTA disabled"));
    return;
  }
  ArduinoOTA.setHostname(netwifi::hostname().c_str());
  ArduinoOTA.setPassword(pw.c_str());
  ArduinoOTA.onStart([]() {
    s_in_progress = true;
    Serial.println(F("[ota] starting"));
  });
  ArduinoOTA.onEnd([]() {
    Serial.println(F("[ota] complete — rebooting"));
  });
  ArduinoOTA.onError([](ota_error_t e) {
    s_in_progress = false;
    Serial.printf("[ota] error %u\r\n", (unsigned)e);
  });
  ArduinoOTA.onProgress([](unsigned cur, unsigned tot) {
    static unsigned lastPct = 255;
    unsigned pct = (cur * 100UL) / tot;
    if (pct != lastPct && (pct % 10) == 0) {
      Serial.printf("[ota] %u%%\r\n", pct);
      lastPct = pct;
    }
  });
  ArduinoOTA.begin();
  s_started = true;
  Serial.printf("[ota] listening on %s.local:3232\r\n",
                netwifi::hostname().c_str());
}

void begin() { /* lazy — wait until WiFi up in loop() */ }

void loop() {
  if (!s_started) {
    if (netwifi::state() == netwifi::State::Connected) startServer();
    return;
  }
  ArduinoOTA.handle();
}

bool inProgress() { return s_in_progress; }

}  // namespace netota
```

- [ ] **Step 3: Wire into main.ino**

Add `#include "net/ota.h"` near the other local includes. In `setup()`, after `netwifi::begin();`, add `netota::begin();`. In `loop()`, after `netwifi::loop();`, add `netota::loop();`.

- [ ] **Step 4: Add `ota_pw` to `cli.cpp`**

In `parseAndExec`, after the `wifi` handlers:

```cpp
if (line.startsWith("ota_pw ")) {
  String pw = line.substring(7); pw.trim();
  settings::setOtaPw(pw);
  out.printf("[cmd] OTA pw set (%u chars) — reboot to apply\r\n",
             pw.length());
  return true;
}
if (line.equalsIgnoreCase("ota_pw off")) {
  settings::setOtaPw("");
  out.println(F("[cmd] OTA disabled — reboot to apply")); return true;
}
```

Update `printHelp` to include `ota_pw PW | ota_pw off`.

- [ ] **Step 5: Build, USB-flash, set password, reboot**

```bash
pio run -e seeed_xiao_esp32c6 -t upload --upload-port /dev/ttyACM0
# over serial:
#   ota_pw secrettest
#   then reset the device (yank/replug or send: 'ESP.restart' equivalent —
#   simplest is a physical reset)
```

After reboot, serial should print `[ota] listening on flashbee-<id>.local:3232`.

- [ ] **Step 6: Commit**

```bash
git add src/net/ota.h src/net/ota.cpp src/main.ino src/cli.cpp
git commit -m "ota: ArduinoOTA server gated by NVS-stored password

OTA listens on flashbee-<id>.local:3232 once WiFi is up and a
password is set via 'ota_pw'. Empty password = OTA disabled
(logged at boot)."
```

### Task 2.2: Add OTA-upload PIO envs

**Files:**
- Modify: `platformio.ini`

- [ ] **Step 1: Append OTA envs**

```ini
[env:seeed_xiao_esp32c6_ota]
extends = env:seeed_xiao_esp32c6
upload_protocol = espota
; Override on the command line: --upload-port flashbee-<id>.local
upload_port = flashbee-DEVICE.local
upload_flags =
    --auth=YOUR_OTA_PASSWORD

[env:seeed_xiao_esp32c3_ota]
extends = env:seeed_xiao_esp32c3
upload_protocol = espota
upload_port = flashbee-DEVICE.local
upload_flags =
    --auth=YOUR_OTA_PASSWORD
```

These are templates; the user overrides `--upload-port` and `--upload-flags` per device on the command line.

- [ ] **Step 2: OTA upload from another machine on the LAN**

```bash
pio run -e seeed_xiao_esp32c6_ota -t upload \
  --upload-port flashbee-<id>.local \
  --upload-flags="--auth=secrettest"
```

Watch the device serial: expect `[ota] starting` → progress lines → `[ota] complete — rebooting` → fresh boot.

- [ ] **Step 3: Commit**

```bash
git add platformio.ini
git commit -m "build: add _ota envs for both C3 and C6 targets"
```

### Task 2.3: Wave 2 acceptance + progress.md

- [ ] **Step 1: Run acceptance**
  - OTA upload completes end-to-end.
  - Empty `ota_pw` disables OTA (boot log says so).
  - Wrong password on the uploader fails with "Authentication Failed".

- [ ] **Step 2: Append wave-2 note to progress.md**

- [ ] **Step 3: Commit**

```bash
git add progress.md
git commit -m "progress: record wave-2 (OTA) completion"
```

---

## Wave 3 — Log multiplexer

Goal: a global `LOG` object that tees to Serial and to an in-memory ring buffer. MQTT publish hook is registered later in Wave 4. After this wave, all serial output we care about replaying remotely flows through `LOG`.

### Task 3.1: Add `src/net/remote_log.{h,cpp}`

**Files:**
- Create: `src/net/remote_log.h`
- Create: `src/net/remote_log.cpp`

- [ ] **Step 1: `src/net/remote_log.h`**

```cpp
#pragma once
#include <Arduino.h>

namespace netlog {

class Logger : public Print {
public:
  size_t write(uint8_t c) override;
  size_t write(const uint8_t* buf, size_t n) override;

  // Iterate the ring buffer content as discrete CR/LF-stripped lines,
  // oldest first. Used by mqtt module on (re)connect to replay history.
  using LineCb = void (*)(const char* line, size_t len, void* ud);
  void replay(LineCb cb, void* ud) const;

  // Hook invoked once per complete line (LF terminator stripped).
  // Set by mqtt module to publish to the log topic.
  using PublishCb = void (*)(const char* line, size_t len);
  void setPublishCb(PublishCb cb);
};

extern Logger LOG;

}  // namespace netlog
```

- [ ] **Step 2: `src/net/remote_log.cpp`**

```cpp
#include "remote_log.h"

namespace netlog {

static constexpr size_t RING_SZ   = 16 * 1024;
static constexpr size_t LINE_MAX  = 256;

static char     s_ring[RING_SZ];
static size_t   s_ringHead = 0;        // next write index
static bool     s_ringWrap = false;

static char     s_lineBuf[LINE_MAX];
static size_t   s_lineLen = 0;

static Logger::PublishCb s_pub = nullptr;

Logger LOG;

static void ringWrite(char c) {
  s_ring[s_ringHead++] = c;
  if (s_ringHead == RING_SZ) { s_ringHead = 0; s_ringWrap = true; }
}

static void flushLine() {
  s_lineBuf[s_lineLen] = '\0';
  if (s_pub) s_pub(s_lineBuf, s_lineLen);
  s_lineLen = 0;
}

size_t Logger::write(uint8_t c) {
  Serial.write(c);
  ringWrite((char)c);
  if (c == '\n') {
    flushLine();
  } else if (c != '\r' && s_lineLen < LINE_MAX - 1) {
    s_lineBuf[s_lineLen++] = (char)c;
  }
  return 1;
}

size_t Logger::write(const uint8_t* buf, size_t n) {
  size_t w = 0;
  for (size_t i = 0; i < n; i++) w += write(buf[i]);
  return w;
}

void Logger::replay(LineCb cb, void* ud) const {
  // Walk the ring oldest → newest and emit each line.
  size_t start = s_ringWrap ? s_ringHead : 0;
  size_t end   = s_ringWrap ? s_ringHead : s_ringHead;
  char   line[LINE_MAX]; size_t li = 0;
  size_t i = start;
  bool first = true;
  while (first || i != end) {
    first = false;
    char c = s_ring[i];
    if (c == '\n') {
      line[li] = '\0';
      if (li > 0) cb(line, li, ud);
      li = 0;
    } else if (c != '\r' && li < LINE_MAX - 1) {
      line[li++] = c;
    }
    i = (i + 1) % RING_SZ;
  }
}

void Logger::setPublishCb(PublishCb cb) { s_pub = cb; }

}  // namespace netlog
```

- [ ] **Step 3: Build**

`pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 5`

Expected: SUCCESS.

- [ ] **Step 4: Commit**

```bash
git add src/net/remote_log.h src/net/remote_log.cpp
git commit -m "remote_log: Print tee with ring buffer + publish hook

Writes go to Serial AND a 16 KB ring buffer; per-line publish hook
will be wired to MQTT in wave 4. Replay walks the ring oldest →
newest for connect-time history."
```

### Task 3.2: Migrate the chip-event print sites to `LOG`

**Files:**
- Modify: `src/main.ino`

Scope discipline: only migrate Serial.print* sites that emit data we want to see remotely (strikes, disturbers, NH events, watchdog re-init, AS3935 commands). Leave UI/touch debug prints on Serial-only — those flood the bus and aren't useful over MQTT.

- [ ] **Step 1: Add include**

At the top of `main.ino`:
```cpp
#include "net/remote_log.h"
using netlog::LOG;
```

- [ ] **Step 2: Replace event print sites**

Search and replace, conservatively (do these as targeted edits, not blind replace_all):

- The `[L]` strike print site (around the `strike #N` line in the IRQ handler): `Serial.printf` → `LOG.printf`.
- The `[D] disturber` print: `Serial.println` → `LOG.println`.
- The `[NH] noise floor too high` print: `Serial.println` → `LOG.println`.
- The `[WDT] no IRQ in watchdog window — re-init` print: `Serial.println` → `LOG.println`.
- The `[afe] mode -> …` print in `setAfeMode`: `Serial.printf` → `LOG.printf`.
- Inside `cli.cpp::parseAndExec`, change the `Print& out` calls to also flow through `LOG` when invoked from MQTT — DO NOT change the function signature; the MQTT entry path in wave 4 will pass `LOG` as `out`, the Serial path keeps passing `Serial`.

Leave alone: `[touch]`, `[sleep-cfg]`, `[bl]`, `[blank]`, `[wake]`, `[stat]` (since it's already routed through `out`), and any I2C error spew from `[esp32-hal-i2c-ng.c]` (those are coming from the SDK, not us).

- [ ] **Step 3: Build, flash, verify**

```bash
pio run -e seeed_xiao_esp32c6 -t upload --upload-port /dev/ttyACM0
```

Serial-watch a few minutes: strikes / `[D]` / `[NH]` / `[WDT]` lines still appear identically on Serial (because `LOG` tees there). The ring buffer is now collecting them silently — verification of MQTT delivery comes in wave 4.

- [ ] **Step 4: Commit**

```bash
git add src/main.ino
git commit -m "log: route chip-event prints through LOG (tee Serial + ring)

Strikes, disturbers, noise-floor events, watchdog re-inits, AFE
mode changes now flow through the netlog::LOG mux so they can be
republished over MQTT in the next wave. UI/touch debug stays on
Serial-only — noisy and not useful remotely."
```

### Task 3.3: Wave 3 acceptance + progress.md

- [ ] **Step 1: Acceptance** — Serial output unchanged for relevant lines; build stays under partition cap.

- [ ] **Step 2: Append wave-3 note to progress.md**

- [ ] **Step 3: Commit**

```bash
git add progress.md
git commit -m "progress: record wave-3 (log mux) completion"
```

---

## Wave 4 — MQTT

Goal: optional MQTT publish (state, events, log) and command subscription. After this wave, every CLI command is reachable from `mosquitto_pub` and every log line is visible in `mosquitto_sub`.

### Task 4.1: Add PubSubClient dependency

**Files:**
- Modify: `platformio.ini`

- [ ] **Step 1: Add lib dependency**

Under the shared `[env]` block's `lib_deps =`, append:

```ini
    knolleary/PubSubClient @ ^2.8
```

- [ ] **Step 2: Build both envs**

```bash
pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 5
pio run -e seeed_xiao_esp32c3 2>&1 | tail -n 5
```

Expected: both SUCCESS. App size grows by ~50 KB.

- [ ] **Step 3: Commit**

```bash
git add platformio.ini
git commit -m "build: add PubSubClient lib dep"
```

### Task 4.2: Add `src/net/mqtt.{h,cpp}` — connect, LWT, telemetry

**Files:**
- Create: `src/net/mqtt.h`
- Create: `src/net/mqtt.cpp`
- Modify: `src/main.ino` to wire setup/loop and emit per-event publishes

- [ ] **Step 1: `src/net/mqtt.h`**

```cpp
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
```

- [ ] **Step 2: `src/net/mqtt.cpp` (connection + LWT + state publish)**

```cpp
#include "mqtt.h"
#include "wifi.h"
#include "remote_log.h"
#include "../settings.h"
#include "../cli.h"
#include <WiFi.h>
#include <PubSubClient.h>

namespace netmqtt {

static WiFiClient    s_tcp;
static PubSubClient  s_mq(s_tcp);
static uint32_t      s_nextTryMs = 0;
static uint32_t      s_backoffMs = 1000;
static uint32_t      s_lastStateMs = 0;
static String        s_pfx;
static bool          s_connected = false;

static String topic(const char* leaf) { String t = s_pfx; t += "/"; t += leaf; return t; }

static void publishAvail(bool online) {
  s_mq.publish(topic("availability").c_str(), online ? "online" : "offline", true);
}

static void publishLog(const char* line, size_t /*len*/) {
  if (!s_connected) return;
  // Rate limit: PubSubClient internal limit is 256 bytes by default; truncate.
  s_mq.publish(topic("log").c_str(), line);
}

void publishEvent(const char* kind, uint8_t dist_km, uint32_t energy) {
  if (!s_connected) return;
  char buf[160];
  snprintf(buf, sizeof(buf),
           "{\"kind\":\"%s\",\"dist_km\":%u,\"energy\":%lu,\"uptime_s\":%lu}",
           kind, dist_km, (unsigned long)energy, (unsigned long)(millis() / 1000));
  s_mq.publish(topic("event").c_str(), buf);
}

// All defined in main.ino. lastStrikeMs / lastEnergy already exist
// (lines ~210–212); strikeCount is `int` there; lastDistanceKm is new
// and gets added in Step 3 below. outdoorMode is the existing AFE
// state global (line ~219).
extern int      strikeCount;
extern uint32_t lastStrikeMs;
extern uint8_t  lastDistanceKm;
extern uint32_t lastEnergy;
extern bool     noiseFault;
extern bool     outdoorMode;

void publishStateNow() {
  if (!s_connected) return;
  const auto& k = settings::live;
  char buf[384];
  snprintf(buf, sizeof(buf),
    "{\"uptime_s\":%lu,\"rssi\":%d,\"ip\":\"%s\",\"fw\":\"" __DATE__ "\","
    "\"afe\":\"%s\",\"nf\":%u,\"wd\":%u,\"sr\":%u,\"mnl\":%u,\"mask\":%s,"
    "\"tuncap\":%u,\"pin\":%s,"
    "\"strikes\":%lu,\"last_strike_s\":%lu,\"last_dist_km\":%u,\"last_e\":%lu,"
    "\"noise_fault\":%s}",
    (unsigned long)(millis() / 1000),
    netwifi::rssi(),
    netwifi::ip().c_str(),
    outdoorMode ? "OUT" : "IN",
    k.nf, k.wd, k.sr, k.mnl, k.mask ? "true" : "false",
    k.tuncap, k.pin ? "true" : "false",
    (unsigned long)strikeCount,
    lastStrikeMs ? (unsigned long)((millis() - lastStrikeMs) / 1000) : 0UL,
    lastDistanceKm,
    (unsigned long)lastEnergy,
    noiseFault ? "true" : "false");
  s_mq.publish(topic("state").c_str(), buf, true);
  s_lastStateMs = millis();
}

static void onMessage(char* topicC, byte* payload, unsigned len) {
  // We only subscribed to one topic (cmd), so no dispatch by topic.
  String line; line.reserve(len);
  for (unsigned i = 0; i < len; i++) line += (char)payload[i];
  netlog::LOG.print("[mqtt] cmd: "); netlog::LOG.println(line);
  cli::parseAndExec(line, netlog::LOG);
}

static void tryConnect() {
  if (netwifi::state() != netwifi::State::Connected) return;
  String host = settings::getMqttHost();
  if (host.length() == 0) return;
  uint16_t port = settings::getMqttPort();
  String user  = settings::getMqttUser();
  String pw    = settings::getMqttPw();
  s_pfx        = settings::getMqttPfx();

  s_mq.setServer(host.c_str(), port);
  s_mq.setCallback(onMessage);
  s_mq.setBufferSize(512);
  String cid = "flashbee-"; cid += settings::deviceId();
  bool ok;
  if (user.length()) {
    ok = s_mq.connect(cid.c_str(), user.c_str(), pw.c_str(),
                      topic("availability").c_str(), 0, true, "offline");
  } else {
    ok = s_mq.connect(cid.c_str(),
                      topic("availability").c_str(), 0, true, "offline");
  }
  if (ok) {
    s_connected = true;
    s_backoffMs = 1000;
    publishAvail(true);
    publishStateNow();
    s_mq.subscribe(topic("cmd").c_str());
    netlog::LOG.setPublishCb(publishLog);
    netlog::LOG.replay([](const char* line, size_t, void*) {
      s_mq.publish(topic("log").c_str(), line);
    }, nullptr);
  } else {
    s_nextTryMs = millis() + s_backoffMs;
    s_backoffMs = min<uint32_t>(s_backoffMs * 2, 60000);
  }
}

void begin() {
  // wait for WiFi inside loop()
}

void loop() {
  if (!s_connected) {
    if ((int32_t)(millis() - s_nextTryMs) >= 0) tryConnect();
    return;
  }
  if (!s_mq.connected()) {
    s_connected = false;
    netlog::LOG.setPublishCb(nullptr);
    s_nextTryMs = millis() + s_backoffMs;
    return;
  }
  s_mq.loop();
  if (millis() - s_lastStateMs > 10000) publishStateNow();
}

bool connected() { return s_connected; }

}  // namespace netmqtt
```

- [ ] **Step 3: Add state-tracking globals to `main.ino`**

`lastStrikeMs` and `lastEnergy` already exist in main.ino (around lines
210–212) and are already assigned in the strike handler. Only
`lastDistanceKm` is new — add it next to them:

```cpp
uint8_t  lastDistanceKm = 0;
```

In the strike-handling code (where `strike #N d=... e=...` is logged),
the existing assignments to `lastStrikeMs` and `lastEnergy` stay; add
the distance capture and the MQTT publish:

```cpp
lastDistanceKm = dist_km;   // the variable already computed in scope
netmqtt::publishEvent("L", dist_km, energy);
```

Where `[D]` and `[NH]` are emitted, also call:

```cpp
netmqtt::publishEvent("D",  0, 0);   // for disturbers
netmqtt::publishEvent("NH", 0, 0);   // for noise-high
```

Wire `netmqtt::begin()` after `netota::begin();` in setup, and `netmqtt::loop();` after `netota::loop();` in loop.

Add `#include "net/mqtt.h"` near the other includes.

- [ ] **Step 4: Add `mqtt` / `mqtt off` to `cli.cpp`**

In `parseAndExec`, before the fall-through:

```cpp
if (line.equalsIgnoreCase("mqtt off")) {
  settings::setMqttHost("");
  out.println(F("[cmd] MQTT disabled — reboot to apply"));
  return true;
}
if (line.startsWith("mqtt ")) {
  // mqtt HOST [PORT] [USER] [PASS]
  String tail = line.substring(5); tail.trim();
  int sp = tail.indexOf(' ');
  String host = (sp < 0) ? tail : tail.substring(0, sp);
  String rest = (sp < 0) ? String() : tail.substring(sp + 1);
  String port_s, user, pw;
  if (rest.length()) {
    sp = rest.indexOf(' ');
    port_s = (sp < 0) ? rest : rest.substring(0, sp);
    rest   = (sp < 0) ? String() : rest.substring(sp + 1);
  }
  if (rest.length()) {
    sp = rest.indexOf(' ');
    user = (sp < 0) ? rest : rest.substring(0, sp);
    pw   = (sp < 0) ? String() : rest.substring(sp + 1);
  }
  uint16_t port = port_s.length() ? (uint16_t)port_s.toInt() : 1883;
  settings::setMqttHost(host);
  settings::setMqttPort(port);
  settings::setMqttUser(user);
  settings::setMqttPw(pw);
  out.printf("[cmd] MQTT cfg saved (host=%s port=%u user=%s) — reboot to apply\r\n",
             host.c_str(), port, user.c_str());
  return true;
}
```

Update `printHelp` to include `mqtt HOST [PORT] [USER] [PASS] | mqtt off`.

- [ ] **Step 5: Build, OTA-flash**

```bash
pio run -e seeed_xiao_esp32c6_ota -t upload \
  --upload-port flashbee-<id>.local \
  --upload-flags="--auth=<otapass>"
```

- [ ] **Step 6: Configure broker over serial / over OTA cmd**

```
mqtt 192.168.1.10 1883 flashbee s3cret
# reboot
```

On the broker side (laptop):

```bash
mosquitto_sub -h 192.168.1.10 -t 'flashbee/+/+' -v
```

Expected: `flashbee/<id>/availability online`, `flashbee/<id>/state {…}` every 10 s, `flashbee/<id>/log <line>` for each event line.

- [ ] **Step 7: Exercise cmd channel**

```bash
mosquitto_pub -h 192.168.1.10 -t 'flashbee/<id>/cmd' -m 'wd 1'
mosquitto_pub -h 192.168.1.10 -t 'flashbee/<id>/cmd' -m 'stat'
```

Expected: `[cmd] WDTH=1` shows up on the `log` topic; subsequent `state` retains `wd:1`; `stat` dump appears on the `log` topic.

- [ ] **Step 8: Commit**

```bash
git add src/net/mqtt.h src/net/mqtt.cpp src/main.ino src/cli.cpp
git commit -m "mqtt: telemetry + cmd channel via PubSubClient

availability LWT, retained state every 10 s, per-strike events,
log topic mirroring netlog::LOG, cmd topic feeding cli::parseAndExec.
Configurable via 'mqtt HOST [PORT] [USER] [PASS]'."
```

### Task 4.3: Wave 4 acceptance + progress.md

- [ ] **Step 1: Acceptance**

- `mosquitto_sub -t 'flashbee/+/+' -v` shows availability, state, events, log.
- `mosquitto_pub -t 'flashbee/<id>/cmd' -m 'pin on'` flips pin; next `state` shows it.
- Kill broker for 30 s → state stops; bring it back → device reconnects within ~60 s; LWT marks `offline` while down.

- [ ] **Step 2: Append wave-4 note to progress.md**

- [ ] **Step 3: Commit**

```bash
git add progress.md
git commit -m "progress: record wave-4 (MQTT) completion"
```

---

## Wave 5 — Home Assistant discovery

Goal: HA auto-discovers strike count, last distance, last energy, RSSI, and noise-fault sensors. Bidirectional control of chip knobs is deferred to v1.1 per the spec.

### Task 5.1: Add `src/net/ha_discovery.{h,cpp}`

**Files:**
- Create: `src/net/ha_discovery.h`
- Create: `src/net/ha_discovery.cpp`

- [ ] **Step 1: `src/net/ha_discovery.h`**

```cpp
#pragma once
#include <Arduino.h>
class PubSubClient;

namespace ha {

// Publishes all 5 sensor discovery payloads (retained). state_topic
// references mqtt_pfx + "/state"; availability_topic references
// mqtt_pfx + "/availability".
void publishAll(PubSubClient& mq, const String& mqtt_pfx);

}
```

- [ ] **Step 2: `src/net/ha_discovery.cpp`**

```cpp
#include "ha_discovery.h"
#include "../settings.h"
#include <PubSubClient.h>

namespace ha {

static void one(PubSubClient& mq, const char* component, const char* obj_id,
                const char* name, const char* unit, const char* val_tpl,
                const char* device_class, const String& pfx) {
  char topic[160];
  snprintf(topic, sizeof(topic), "homeassistant/%s/%s/config", component, obj_id);
  char payload[640];
  snprintf(payload, sizeof(payload),
    "{\"name\":\"%s\","
    "\"uniq_id\":\"%s\","
    "\"stat_t\":\"%s/state\","
    "\"avty_t\":\"%s/availability\","
    "\"val_tpl\":\"%s\","
    "%s%s%s"
    "%s%s%s"
    "\"dev\":{\"ids\":[\"flashbee_%s\"],\"name\":\"Flashbee %s\","
    "\"mf\":\"hklein\",\"mdl\":\"AS3935\"}}",
    name, obj_id,
    pfx.c_str(), pfx.c_str(),
    val_tpl,
    unit ? "\"unit_of_meas\":\"" : "", unit ? unit : "", unit ? "\"," : "",
    device_class ? "\"dev_cla\":\"" : "", device_class ? device_class : "", device_class ? "\"," : "",
    settings::deviceId(), settings::deviceId());
  mq.publish(topic, payload, true);
}

void publishAll(PubSubClient& mq, const String& pfx) {
  const char* id = settings::deviceId();
  char obj[48];

  snprintf(obj, sizeof(obj), "flashbee_%s_strikes", id);
  one(mq, "sensor", obj, "Flashbee strikes", nullptr, "{{ value_json.strikes }}", nullptr, pfx);

  snprintf(obj, sizeof(obj), "flashbee_%s_distance", id);
  one(mq, "sensor", obj, "Flashbee last distance", "km", "{{ value_json.last_dist_km }}", "distance", pfx);

  snprintf(obj, sizeof(obj), "flashbee_%s_energy", id);
  one(mq, "sensor", obj, "Flashbee last energy", nullptr, "{{ value_json.last_e }}", nullptr, pfx);

  snprintf(obj, sizeof(obj), "flashbee_%s_rssi", id);
  one(mq, "sensor", obj, "Flashbee RSSI", "dBm", "{{ value_json.rssi }}", "signal_strength", pfx);

  snprintf(obj, sizeof(obj), "flashbee_%s_noise_fault", id);
  one(mq, "binary_sensor", obj, "Flashbee noise fault", nullptr,
      "{{ 'ON' if value_json.noise_fault else 'OFF' }}", "problem", pfx);
}

}  // namespace ha
```

- [ ] **Step 3: Hook into mqtt connect**

In `src/net/mqtt.cpp` `tryConnect()`, after the `s_mq.subscribe(topic("cmd")...)` line:

```cpp
if (settings::getHaDisc()) ha::publishAll(s_mq, s_pfx);
```

Add `#include "ha_discovery.h"` at the top of `mqtt.cpp`.

- [ ] **Step 4: Add `ha_disc on|off` to cli.cpp**

```cpp
if (line.startsWith("ha_disc ")) {
  bool on;
  if (argOnOff(line, 8, on)) {
    settings::setHaDisc(on);
    out.printf("[cmd] ha_disc=%s — reconnect MQTT to publish\r\n", on?"on":"off");
    return true;
  }
  out.println(F("[cmd] ha_disc: on|off")); return true;
}
```

Update `printHelp`.

- [ ] **Step 5: Build, OTA-flash, verify**

OTA-flash. With HA running and the device connected to the same broker, expect five new entities to appear under the auto-discovered "Flashbee <id>" device. Strike counter ticks on each `[L]`.

- [ ] **Step 6: Commit**

```bash
git add src/net/ha_discovery.h src/net/ha_discovery.cpp src/net/mqtt.cpp src/cli.cpp
git commit -m "ha: auto-discovery for strikes, distance, energy, RSSI, noise_fault

5 retained discovery payloads under homeassistant/sensor and
homeassistant/binary_sensor; references mqtt_pfx for state and
availability topics; 'ha_disc on|off' to gate."
```

### Task 5.2: Wave 5 acceptance + final progress.md

- [ ] **Step 1: Acceptance**

Per the spec's acceptance criteria section, exercise all six points end-to-end:
1. USB-flash once (already done at this point).
2. `wifi`, `ota_pw`, `mqtt`, reboot.
3. `mosquitto_sub -t 'flashbee/+/+'` shows state/event/log/availability.
4. `mosquitto_pub -t 'flashbee/<id>/cmd' -m 'wd 1'` reflects in next state.
5. `pio run -e seeed_xiao_esp32c6_ota -t upload --upload-port ... --upload-flags=--auth=...` updates over WiFi.
6. HA shows the 5 auto-discovered sensors under one device.

- [ ] **Step 2: Append wave-5 note + final summary to progress.md**

- [ ] **Step 3: Commit**

```bash
git add progress.md
git commit -m "progress: remote-ops feature complete (waves 0-5)"
```

---

## Self-review notes (post-write, for the implementer)

**Spec coverage:** every spec section maps to a task. Module breakdown (spec §"Module breakdown") splits across waves 0–5. Settings registry (§"Settings registry") = Task 0.2–0.3. Command parser (§"Command parser") = Task 0.4. Net layer modules = waves 1, 2, 4. Log multiplexer = wave 3. HA discovery = wave 5. PIO changes (§"PlatformIO changes") = tasks 1.1, 2.2, 4.1.

**Type consistency:** `settings::live` is a single instance read by `cli.cpp` and `mqtt.cpp`. Setter naming is `setX(v)` everywhere. `netwifi::State` is the only enum exposed. `netmqtt::publishEvent` is the only entrypoint main.ino uses for per-event publishing.

**Known follow-ups (deliberately not in this plan):**
- HA `number` / `select` entities to make all knobs adjustable from the dashboard (spec stretch, marked v1.1).
- Captive portal for first-time provisioning (spec defers).
- TLS to broker (spec defers).
- Audit + migration of remaining `Serial.print*` sites to `LOG` if any chip-event ones were missed in Task 3.2.

**Where the plan deliberately leaves edits to engineer judgement:**
- The exact line numbers in `main.ino` for replacements drift as the file is touched across waves — the plan describes locations by surrounding context ("the `[L]` strike print site", "the IRQ handler") rather than fixed line numbers. Use `grep` to find them.
- The `applyChipKnobs()` helper placement in Task 0.5 — anywhere near the existing AS3935 helpers (around line 326) is fine.

**Estimated build sizes after wave 5:** ~900–1100 KB. Well inside `min_spiffs.csv`'s 1.9 MB per slot on both 4 MB targets.
