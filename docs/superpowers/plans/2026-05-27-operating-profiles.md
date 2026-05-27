# Operating Profiles (Phase A) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the indoor/outdoor mode with auto-selected operating profiles (Station / Portable / Storm-chase) that give a reliable long-term default and a two-stage portable safety alert.

**Architecture:** A new `profiles` module owns a profile enum + preset table and applies presets through the existing `settings::` setters (which already push to the AS3935 via the registered `applyChipKnobs` callback). `AUTO` mode resolves to Station when WiFi is associated, Portable otherwise, with boot-transient and debounce handling. Portable adds a firmware two-stage alert (Activity → Shelter). The profile is exposed over CLI, the MQTT `cmd`/`state` topics, an HA `select`, and the TFT button (which replaces indoor/outdoor).

**Tech Stack:** Arduino-ESP32 (PlatformIO), AS3935 over I²C, PubSubClient MQTT, Seeed_GFX TFT. No native test harness — verification is hardware-in-the-loop (build + flash + observe serial/MQTT), matching the remote-ops plan.

**Spec:** `docs/superpowers/specs/2026-05-27-operating-profiles-design.md`

**Testing model:** Each task ends by building both envs and, where it changes runtime behavior, flashing the C6 (USB `pio run -e seeed_xiao_esp32c6 -t upload --upload-port /dev/ttyACM0`, or OTA `PLATFORMIO_UPLOAD_FLAGS=--auth=<pw> pio run -e seeed_xiao_esp32c6_ota -t upload`) and confirming the documented observable behaviour over serial / `mosquitto_sub`.

---

## File Structure

| File | Responsibility | Task |
|------|----------------|------|
| `src/settings.h` / `src/settings.cpp` | NVS `profile_mode` key + getter/setter | 1 |
| `src/profiles.h` | Profile/Mode enums + module API | 2 |
| `src/profiles.cpp` | Preset table, apply, AUTO resolve + debounce | 2 |
| `src/main.ino` | wire `profiles::begin/tick`; expose `AFE_OUTDOOR_GB`; two-stage alert + display; `simstrike`; replace indoor/outdoor button | 3,4,7 |
| `src/cli.cpp` | `profile` command + help | 3 |
| `src/net/mqtt.cpp` | `profile`/`profile_mode` in `state` JSON | 5 |
| `src/net/ha_discovery.cpp` | profile `select` discovery payload | 6 |

---

## Task 1: settings — `profile_mode` NVS key

**Files:**
- Modify: `src/settings.h`
- Modify: `src/settings.cpp`

- [ ] **Step 1: Declare getter/setter in `settings.h`**

In the `settings` namespace, near the other net getters (after `getHaDisc`/`setHaDisc`), add:

```cpp
// Operating-profile mode: 0=AUTO, 1=STATION, 2=PORTABLE, 3=STORMCHASE.
// Default AUTO. The profiles module owns the meaning; settings just stores it.
uint8_t getProfileMode();
void    setProfileMode(uint8_t v);
```

- [ ] **Step 2: Implement in `settings.cpp`**

Near the other net getters/setters, add (matching the file's existing `openRO/openRW` helper style — copy the pattern used by `getMqttPort`/`setMqttPort` which store a numeric):

```cpp
uint8_t getProfileMode() {
  openRO(); uint8_t v = s_prefs.getUChar("profile_mode", 0); close_(); return v;
}
void setProfileMode(uint8_t v) {
  openRW(); s_prefs.putUChar("profile_mode", v); close_();
}
```

- [ ] **Step 3: Build both envs**

```bash
pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 3
pio run -e seeed_xiao_esp32c3 2>&1 | tail -n 3
```

Expected: both SUCCESS.

- [ ] **Step 4: Commit**

```bash
git add src/settings.h src/settings.cpp
git commit -m "settings: add profile_mode NVS key (default AUTO)"
```

---

## Task 2: profiles module (no callers yet)

**Files:**
- Create: `src/profiles.h`
- Create: `src/profiles.cpp`
- Modify: `src/main.ino` (expose `AFE_OUTDOOR_GB`)

- [ ] **Step 1: Expose the outdoor AFE byte from `main.ino`**

`AFE_GB_OUTDOOR` is a `#define` (main.ino:46) and not visible to other translation units. Near the existing AFE globals (`activeAfeGb`, main.ino:225), add a linkable constant:

```cpp
const uint8_t AFE_OUTDOOR_GB = AFE_GB_OUTDOOR;   // for profiles.cpp (extern)
```

- [ ] **Step 2: `src/profiles.h`**

```cpp
#pragma once
#include <Arduino.h>

namespace profiles {

enum class Mode      : uint8_t { Auto = 0, Station = 1, Portable = 2, Stormchase = 3 };
enum class Effective : uint8_t { Station, Portable, Stormchase };

void begin();              // after settings::load() + netwifi::begin()
void tick();               // every loop(); AUTO resolve + debounce + boot transient
void setMode(Mode m);      // explicit (CLI/MQTT/UI): persist NVS + apply
Mode mode();               // configured mode
Effective effective();     // currently applied profile

const char* modeName(Mode m);
const char* effectiveName(Effective e);
bool parseMode(const String& s, Mode& out);   // "auto|station|portable|stormchase"

}  // namespace profiles
```

- [ ] **Step 3: `src/profiles.cpp`**

```cpp
#include "profiles.h"
#include "settings.h"
#include "net/wifi.h"
#include "net/remote_log.h"

// From main.ino (global scope):
extern void          setAfeMode(uint8_t gbValue);   // sets AFE_GB + outdoorMode
extern const uint8_t AFE_OUTDOOR_GB;

namespace profiles {

// Preset per effective profile. nf stays 2 (adaptive) for all.
struct Preset { uint8_t wd, sr, mnl; bool mask, pin; };
//                                wd sr mnl mask  pin
static const Preset STATION_P   = { 2, 2,  1, true,  false }; // mnl idx 1 = 5 strikes/15min
static const Preset PORTABLE_P  = { 2, 2,  0, true,  false }; // mnl idx 0 = every strike
static const Preset STORM_P     = { 1, 0,  0, false, true  }; // max sensitivity, frozen, maskoff

static Mode      s_mode = Mode::Auto;
static Effective s_eff  = Effective::Portable;
static bool      s_applied = false;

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
  s_applied = true;
  netlog::LOG.printf("[profile] applied %s (wd=%u sr=%u mnl=%u mask=%u pin=%u)\r\n",
                     effectiveName(e), p.wd, p.sr, p.mnl, p.mask ? 1 : 0, p.pin ? 1 : 0);
}

static bool assocNow() { return netwifi::state() == netwifi::State::Connected; }

void begin() {
  s_mode  = (Mode)settings::getProfileMode();
  s_bootMs = millis();
  s_lastAssoc = assocNow();
  s_wifiChangeMs = s_bootMs;
  if (s_mode == Mode::Auto) {
    // Optimistic: if creds exist, assume Station during the boot connect window.
    bool haveCreds = settings::getWifiSsid().length() > 0;
    s_bootPending = haveCreds && !assocNow();
    apply((haveCreds || assocNow()) ? Effective::Station : Effective::Portable);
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
  Effective want = assoc ? Effective::Station : Effective::Portable;
  if (want != s_eff) apply(want);
}

void setMode(Mode m) {
  s_mode = m;
  settings::setProfileMode((uint8_t)m);
  s_bootPending = false;
  if (m == Mode::Auto) {
    apply(assocNow() || settings::getWifiSsid().length() > 0
            ? Effective::Station : Effective::Portable);
    s_lastAssoc = assocNow(); s_wifiChangeMs = millis();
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
```

- [ ] **Step 4: Build both envs**

```bash
pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 3
pio run -e seeed_xiao_esp32c3 2>&1 | tail -n 3
```

Expected: both SUCCESS. (If the linker complains about `setMnl`/`setMask`/`setPin`, confirm the exact setter names in `settings.h` and match them.)

- [ ] **Step 5: Commit**

```bash
git add src/profiles.h src/profiles.cpp src/main.ino
git commit -m "profiles: module with Station/Portable/Stormchase presets + AUTO resolve

No callers yet. Applies presets via settings:: setters (which push to the
chip); AUTO resolves Station when WiFi associated, Portable otherwise, with
a 60s boot-transient and 30s debounce."
```

---

## Task 3: wire profiles into main + `profile` CLI command

**Files:**
- Modify: `src/main.ino`
- Modify: `src/cli.cpp`

- [ ] **Step 1: Include + wire setup/loop in `main.ino`**

Add with the other local includes (after `#include "net/mqtt.h"`):

```cpp
#include "profiles.h"
```

In `setup()`, AFTER `netmqtt::begin();` (so settings + wifi are up), add:

```cpp
profiles::begin();   // resolves & applies the operating profile (overrides loaded knobs)
```

In `loop()`, AFTER `netmqtt::loop();`, add:

```cpp
profiles::tick();    // AUTO: re-resolve Station/Portable on WiFi change (debounced)
```

- [ ] **Step 2: Add `profile` command to `cli.cpp`**

Add `#include "profiles.h"` at the top of `cli.cpp` (after `#include "net/wifi.h"`).

In `parseAndExec`, before the unknown-command fall-through (after the `ha_disc` handler), add:

```cpp
if (line.equalsIgnoreCase("profile")) {
  out.printf("[profile] mode=%s effective=%s\r\n",
             profiles::modeName(profiles::mode()),
             profiles::effectiveName(profiles::effective()));
  return true;
}
if (line.startsWith("profile ")) {
  profiles::Mode m;
  if (profiles::parseMode(line.substring(8), m)) {
    profiles::setMode(m);
    out.printf("[cmd] profile=%s applied\r\n", profiles::modeName(m));
  } else {
    out.println(F("[cmd] profile: auto|station|portable|stormchase"));
  }
  return true;
}
```

Update `printHelp` to append `| profile auto|station|portable|stormchase`.

- [ ] **Step 3: Build, flash C6**

```bash
pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 3
pio run -e seeed_xiao_esp32c6 -t upload --upload-port /dev/ttyACM0 2>&1 | tail -n 3
```

- [ ] **Step 4: Verify on device (serial)**

With WiFi creds provisioned and associated, after boot:
- `profile` → `mode=auto effective=station` (within 60 s of boot).
- `stat` → `WD=2 SR=2 MNL=1 MASK=1 PIN=0 AFE=OUT` (Station preset; note `[profile] applied station` in the log).
- `profile portable` → `[cmd] profile=portable applied`; `stat` → `MNL=0 MASK=1 PIN=0`.
- `profile stormchase` → `stat` → `WD=1 SR=0 MNL=0 MASK=0 PIN=1`.
- `profile auto` → reverts to Station preset automatically (the 2026-05-27 false-positive drift is now impossible in normal use).

To exercise AUTO switching: `wifi off` clears creds + reboots → AUTO resolves Portable after the boot window; re-provision → back to Station.

- [ ] **Step 5: Commit**

```bash
git add src/main.ino src/cli.cpp
git commit -m "profiles: wire begin/tick into main, add 'profile' CLI command"
```

---

## Task 4: two-stage portable alerting + `simstrike`

**Files:**
- Modify: `src/main.ino`

Read first: the strike handler at `src/main.ino` ~1506–1529 (the `reason == INT_L` branch where `strike #N` is logged and `close` is computed), and the UI/draw code (`drawUI`, the danger/SHELTER overlay added in commit `a04e201`).

- [ ] **Step 1: Add the two-stage state + 15-min window near the other globals**

Near the strike globals (`lastDistRaw`, `lastEnergy`, ~main.ino:212–217):

```cpp
// Two-stage portable alert (only active when profiles::effective()==Portable).
enum class AlertStage : uint8_t { Idle, Activity, Shelter };
AlertStage alertStage = AlertStage::Idle;
static const uint32_t ALERT_WINDOW_MS = 15UL * 60UL * 1000UL;  // datasheet 15 min
static const uint8_t  ALERT_CONFIRM_N = 5;                      // strikes → Shelter
static uint32_t alertStrikeTimes[ALERT_CONFIRM_N];              // ring of recent strike ms
static uint8_t  alertStrikeHead = 0;
static uint8_t  alertStrikeCount = 0;                           // valid entries in window
```

- [ ] **Step 2: Add a helper to register a strike into the window + advance the stage**

Add near the strike handling helpers (above `loop()`), include `profiles.h` already added in Task 3:

```cpp
// Returns nothing; updates alertStage based on this strike. `close` is the
// same close-strike flag computed in the IRQ handler.
static void alertOnStrike(uint32_t now, bool close) {
  if (profiles::effective() != profiles::Effective::Portable) return;
  // prune expired entries
  uint8_t kept = 0;
  for (uint8_t i = 0; i < alertStrikeCount; i++) {
    uint8_t idx = (alertStrikeHead + ALERT_CONFIRM_N - alertStrikeCount + i) % ALERT_CONFIRM_N;
    if ((int32_t)(now - alertStrikeTimes[idx]) <= (int32_t)ALERT_WINDOW_MS) kept++;
  }
  alertStrikeCount = kept;
  // record this strike
  alertStrikeTimes[alertStrikeHead] = now;
  alertStrikeHead = (alertStrikeHead + 1) % ALERT_CONFIRM_N;
  if (alertStrikeCount < ALERT_CONFIRM_N) alertStrikeCount++;

  if (close || alertStrikeCount >= ALERT_CONFIRM_N) {
    alertStage = AlertStage::Shelter;
  } else if (alertStage == AlertStage::Idle) {
    alertStage = AlertStage::Activity;
  }
  netlog::LOG.printf("[alert] stage=%s n=%u\r\n",
                     alertStage == AlertStage::Shelter ? "SHELTER" :
                     alertStage == AlertStage::Activity ? "ACTIVITY" : "IDLE",
                     alertStrikeCount);
}
```

- [ ] **Step 3: Call it from the strike handler**

In the `reason == INT_L` branch, right after the existing `LOG.printf("strike #...")` / `netmqtt::publishEvent("L", d, e)` lines, add:

```cpp
alertOnStrike(now, close);
```

- [ ] **Step 4: Decay to Idle in `loop()`**

Near the existing decay timers in `loop()` (the `senseLastAdj`/`nfLastDecay` block), add a window-expiry check:

```cpp
if (alertStage != AlertStage::Idle && alertStrikeCount > 0) {
  // if the most recent strike is older than the window, reset
  uint8_t lastIdx = (alertStrikeHead + ALERT_CONFIRM_N - 1) % ALERT_CONFIRM_N;
  if ((int32_t)(now - alertStrikeTimes[lastIdx]) > (int32_t)ALERT_WINDOW_MS) {
    alertStage = AlertStage::Idle;
    alertStrikeCount = 0;
  }
}
```

- [ ] **Step 5: Render the stage in the UI**

In `drawUI` (Portable-relevant path), gate the visual on `profiles::effective()==Portable` and `alertStage`:
- `Activity`: draw a quiet banner `⚡ ACTIVITY  <lastDistRaw> km` (reuse the existing small-text style; no flashing/inverse).
- `Shelter`: reuse the existing SHELTER danger overlay (the one triggered today by `lastCloseStrikeMs`) — drive it from `alertStage == AlertStage::Shelter` in addition to the existing close-strike trigger.

(Exact draw calls follow the existing `spr.drawString` / overlay code — match its style; do not invent a new layout.)

- [ ] **Step 6: Add a `simstrike <km>` debug command (test affordance)**

In `cli.cpp` `parseAndExec` (needs an extern hook), add:

```cpp
if (line.startsWith("simstrike ")) {
  int km = line.substring(10).toInt();
  extern void simulateStrike(uint8_t distKm);
  simulateStrike((uint8_t)km);
  out.printf("[cmd] simulated strike d=%d km\r\n", km);
  return true;
}
```

And in `main.ino`, define:

```cpp
void simulateStrike(uint8_t distKm) {
  uint32_t now = millis();
  bool close = (distKm == DIST_OVERHEAD) || (distKm >= 5 && distKm <= CLOSE_STRIKE_KM);
  lastDistRaw = distKm; lastEnergy = 1000; lastStrikeMs = now; strikeCount++;
  LOG.printf("strike #%d d=0x%02X e=%lu%s (sim)\r\n", strikeCount, distKm,
             (unsigned long)lastEnergy, close ? " [CLOSE]" : "");
  alertOnStrike(now, close);
}
```

Update `printHelp` to append `| simstrike N`.

- [ ] **Step 7: Build, flash C6**

```bash
pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 3
pio run -e seeed_xiao_esp32c6 -t upload --upload-port /dev/ttyACM0 2>&1 | tail -n 3
```

- [ ] **Step 8: Verify (serial + screen)**

```
profile portable
simstrike 20      # → [alert] stage=ACTIVITY n=1 ; screen shows ⚡ ACTIVITY 20 km
simstrike 20
simstrike 20
simstrike 20      # 5th within window → [alert] stage=SHELTER ; danger overlay
profile station
simstrike 20      # no alert stage change (two-stage inactive in Station)
profile portable
simstrike 1       # close → immediate [alert] stage=SHELTER
```

- [ ] **Step 9: Commit**

```bash
git add src/main.ino src/cli.cpp
git commit -m "alert: two-stage portable warning (Activity -> Shelter) + simstrike

Portable profile: quiet activity indicator on early strikes, escalate to the
shelter overlay on a close strike or >=5 strikes/15min. simstrike injects
synthetic strikes for HIL testing without a real storm."
```

---

## Task 5: profile in MQTT `state`

**Files:**
- Modify: `src/net/mqtt.cpp`

- [ ] **Step 1: Include + add fields**

Add `#include "../profiles.h"` near the other includes in `mqtt.cpp`.

In `publishStateNow()`, extend the JSON. Add two keys to the format string (before the closing `}`), e.g. after `"noise_fault":%s`:

```cpp
    // ... existing format string ...
    ",\"profile\":\"%s\",\"profile_mode\":\"%s\"}",
```

and append the two args at the end of the `snprintf` arg list:

```cpp
    profiles::effectiveName(profiles::effective()),
    profiles::modeName(profiles::mode())
```

(Adjust the existing trailing `}` in the format string into the new fragment so the JSON stays valid; bump `buf[384]` to `buf[448]` to be safe.)

- [ ] **Step 2: Build, OTA-flash, verify**

```bash
pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 3
PLATFORMIO_UPLOAD_FLAGS=--auth=<otapw> pio run -e seeed_xiao_esp32c6_ota -t upload 2>&1 | tail -n 3
mosquitto_sub -h <broker> -t 'flashbee/+/state' -C 1 -v
```

Expected: the `state` JSON includes `"profile":"station","profile_mode":"auto"` (valid JSON).

- [ ] **Step 3: Commit**

```bash
git add src/net/mqtt.cpp
git commit -m "mqtt: publish profile + profile_mode in state JSON"
```

---

## Task 6: HA `select` discovery for profile

**Files:**
- Modify: `src/net/ha_discovery.cpp`

- [ ] **Step 1: Add a select payload in `publishAll`**

After the 5 existing `one(...)` calls in `publishAll`, add a dedicated select publish (the generic `one()` helper is for sensors; a select needs `command_topic`/`options`/`command_template`, so write it inline):

```cpp
  {
    char topic[160];
    snprintf(topic, sizeof(topic),
             "homeassistant/select/flashbee_%s_profile/config", id);
    char payload[640];
    snprintf(payload, sizeof(payload),
      "{\"name\":\"Flashbee profile\","
      "\"uniq_id\":\"flashbee_%s_profile\","
      "\"stat_t\":\"%s/state\","
      "\"avty_t\":\"%s/availability\","
      "\"val_tpl\":\"{{ value_json.profile_mode }}\","
      "\"cmd_t\":\"%s/cmd\","
      "\"cmd_tpl\":\"profile {{ value }}\","
      "\"options\":[\"auto\",\"station\",\"portable\",\"stormchase\"],"
      "\"dev\":{\"ids\":[\"flashbee_%s\"],\"name\":\"Flashbee %s\","
      "\"mf\":\"hklein\",\"mdl\":\"AS3935\"}}",
      id, pfx.c_str(), pfx.c_str(), pfx.c_str(), id, id);
    mq.publish(topic, payload, true);
  }
```

- [ ] **Step 2: Build, OTA-flash, verify**

```bash
pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 3
PLATFORMIO_UPLOAD_FLAGS=--auth=<otapw> pio run -e seeed_xiao_esp32c6_ota -t upload 2>&1 | tail -n 3
# ensure ha_disc on; reboot to re-publish discovery, then:
mosquitto_sub -h <broker> -t 'homeassistant/select/flashbee_+/config' -v | head
```

Expected: the profile select config appears (valid JSON, `cmd_tpl` = `profile {{ value }}`). In HA, a "Flashbee profile" select with the 4 options appears under the device; choosing one publishes `profile <x>` to `cmd` and flips `profile_mode` in the next `state`.

- [ ] **Step 3: Commit**

```bash
git add src/net/ha_discovery.cpp
git commit -m "ha: profile select discovery entity (auto/station/portable/stormchase)"
```

---

## Task 7: replace the indoor/outdoor TFT button with a profile selector

**Files:**
- Modify: `src/main.ino`

Read first: the button enum (`BTN_INDOOR`/`BTN_OUTDOOR`, ~main.ino:245) and everything that references those two enumerators — the settings-screen render (labels/positions) and the touch hit-test/dispatch that calls `setAfeMode(...)`.

- [ ] **Step 1: Replace the two AFE buttons with one profile button**

In the button enum, replace `BTN_INDOOR`/`BTN_OUTDOOR` with a single `BTN_PROFILE`. Update the render to draw one button labelled with the current mode (`profiles::modeName(profiles::mode())`, upper-cased). Update the touch dispatch: tapping `BTN_PROFILE` cycles `auto → station → portable → stormchase → auto` via `profiles::setMode(...)`. Remove the now-dead `setAfeMode` calls from the UI (the raw `afe in|out` CLI command stays for advanced use).

- [ ] **Step 2: Update any AFE/mode label on the main screen**

The main screen shows `OUT`/`IN` (main.ino:556). Replace or supplement with the effective profile name (`profiles::effectiveName(profiles::effective())`), so the user sees the active profile rather than the retired indoor/outdoor label.

- [ ] **Step 3: Build, flash C6**

```bash
pio run -e seeed_xiao_esp32c6 2>&1 | tail -n 3
pio run -e seeed_xiao_esp32c3 2>&1 | tail -n 3
pio run -e seeed_xiao_esp32c6 -t upload --upload-port /dev/ttyACM0 2>&1 | tail -n 3
```

Expected: both build SUCCESS.

- [ ] **Step 4: Verify on device**

Tap the profile button → it cycles auto/station/portable/stormchase; `profile` over serial reflects the change; `stat` shows the matching preset. With WiFi off, the button still works (on-device control for portable use).

- [ ] **Step 5: Commit**

```bash
git add src/main.ino
git commit -m "ui: replace indoor/outdoor button with profile selector"
```

---

## Task 8: acceptance + progress.md

**Files:**
- Modify: `progress.md`

- [ ] **Step 1: Run the acceptance checklist** (from the spec)
  - Fresh `AUTO`: no creds → Portable; provisioned+associated → Station within the boot/debounce windows.
  - Station chip `MNL=1`(=5 strikes) gates isolated noise; `profile stormchase` then `profile auto` auto-restores a safe preset.
  - Portable two-stage via `simstrike` (Activity → Shelter on close or 5/15min).
  - `profile` settable via CLI, MQTT `cmd`, TFT button; visible in `state` and as an HA select.
  - Both `seeed_xiao_esp32c3` and `seeed_xiao_esp32c6` build clean.

- [ ] **Step 2: Append a note to `progress.md`**

One paragraph: profiles (Station/Portable/Stormchase) auto-selected by WiFi, MIN_NUM_LIGHTNING-based false-alarm control, two-stage portable alert, profile select over CLI/MQTT/HA/TFT, indoor/outdoor retired from the UI. Note Phase B (VBUS power-saving) still pending.

- [ ] **Step 3: Commit**

```bash
git add progress.md
git commit -m "progress: record operating-profiles (Phase A) completion"
```

---

## Out of scope (Phase B)

VBUS-gated power saving (sense USB presence; on battery re-enable Tier-3 light sleep + display dim/off, wake on AS3935 IRQ). Resolve the XIAO-C6 VBUS-sense feasibility first. Separate plan.
