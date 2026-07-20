# Power-Source Profile Gating (Phase B) — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make AUTO profile selection key on the device's actual power state so a
battery/handheld unit on WiFi is no longer misclassified as Station. Add a
one-sided VBAT threshold (below it ⇒ discharging cell ⇒ Portable) with
hysteresis + debounce, a chemistry-configurable threshold, and power-saving
gated on the resolved profile.

**Architecture:** No new module. The VBAT rule is injected into the existing
`profiles::tick()` AUTO resolve (which today returns `assoc ? Station :
Portable`). It reads the already-non-blocking `batteryMv` (from
`updateBattery()`), applies a hysteresis band around a configurable threshold,
and falls back to the WiFi heuristic in the ambiguous/above-band region. The
threshold is a **build constant** (`-DVBAT_PORTABLE_MV`, in `profiles.h`), not a
runtime knob — it's chemistry-fixed per build. Tier-3 light sleep is gated off in
Station.

> **Note (as-built):** an earlier draft of this plan made the threshold a runtime
> NVS setting with a `vbatlo` CLI command and an MQTT `state` field (Tasks 1/3/4).
> That was simplified — the threshold is a hardware constant, so it's a build flag
> only, `stat` shows it read-only, and **Task 4 (MQTT) is dropped.**

**Tech Stack:** Arduino-ESP32 (PlatformIO), AS3935 over I²C, PubSubClient MQTT,
Seeed_GFX TFT. No new libraries. No native test harness — verification is
hardware-in-the-loop.

**Spec:** [`docs/superpowers/specs/2026-07-19-power-source-profiles-design.md`](../specs/2026-07-19-power-source-profiles-design.md)
is authoritative for the rule, the measured evidence, and acceptance criteria.

**Resolved defaults** (spec "open decisions", settled here):
- `VBAT_PORTABLE_MV` default **3900** mV and `VBAT_HYST_MV` **100** mV — both
  build constants in `profiles.h` (data-backed: a 55% LiPo rests at ~3900).
- **Station power policy:** disable Tier-3 light sleep in Station (stay
  responsive for MQTT/OTA); **keep** the user's SCREEN backlight timeout in all
  profiles. Portable keeps the full power-saving stack.
- **Config surface:** build flag only — no NVS/CLI/MQTT (see Note above).

**Testing model:** Per task, build both envs and flash the C3
(`pio run -e seeed_xiao_esp32c3 -t upload --upload-port /dev/cu.usbmodem2101`).
The bench test cell rests at ~3.90 V (55%) — right at the default threshold, so
it's ideal for exercising the crossing and the no-flap deadband. Confirm the
listed observable behavior over the serial CLI (`stat`, `bat`, `profile`)
and/or `mosquitto_sub` before committing each task.

## File Structure

| File | Change | Task |
|------|--------|------|
| `src/settings.h` / `src/settings.cpp` | `vbat_portable_mv` NVS key + getter/setter | 1 |
| `src/profiles.cpp` | VBAT hysteresis resolve injected into AUTO `tick()` | 2 |
| `src/cli.cpp` | `vbatlo` command + `stat` line + help | 3 |
| `src/net/mqtt.cpp` | `vbat_lo` / `vbat_mv` in `state` JSON | 4 |
| `src/main.ino` | gate Tier-3 light sleep on effective profile | 5 |
| `src/net/ha_discovery.cpp` | (stretch) `number` entity for the threshold | 6 |

---

## Task 1: settings — `vbat_portable_mv` knob

**Files:** Modify `src/settings.h`, `src/settings.cpp`

- [ ] **Step 1:** In `settings.h`, near the other getters, declare
      `uint16_t getVbatPortableMv();` and `void setVbatPortableMv(uint16_t mv);`.
- [ ] **Step 2:** In `settings.cpp`, add build default
      `#ifndef VBAT_PORTABLE_MV_DEFAULT` → `3900`. Store under NVS key
      `"vbat_lo"`. Getter returns the stored value (default on miss). Setter
      **clamps to [2500, 4100]** before persisting.
- [ ] **Step 3:** Build both envs.

**Verify:** compiles clean; value observable once Task 3 lands (`stat`).

## Task 2: profiles — VBAT hysteresis in AUTO resolve

**Files:** Modify `src/profiles.cpp`

- [ ] **Step 1:** Add `#include "settings.h"`, `extern uint16_t batteryMv;`
      (defined in `main.ino`), and `#ifndef VBAT_HYST_MV` → `100`.
- [ ] **Step 2:** Add a latched helper:
      ```cpp
      static Effective s_srcLatch = Effective::Portable;   // fail-safe
      static Effective resolveAuto(bool assoc) {
        Effective wifiPick = assoc ? Effective::Station : Effective::Portable;
        if (batteryMv == 0) return wifiPick;               // KE off / no divider
        uint16_t lo = settings::getVbatPortableMv();
        if (batteryMv < lo)               s_srcLatch = Effective::Portable;
        else if (batteryMv > lo + VBAT_HYST_MV) s_srcLatch = wifiPick;
        // else: inside deadband -> hold s_srcLatch (no flap)
        return s_srcLatch;
      }
      ```
- [ ] **Step 3:** In `tick()`, replace `Effective want = assoc ? Effective::Station
      : Effective::Portable;` with `Effective want = resolveAuto(assoc);`. Keep
      the existing 30 s post-change debounce. Also use `resolveAuto(assoc)` in
      the `setMode(Auto)` immediate path (main.ino/cli set path) for consistency;
      leave `begin()`'s boot-optimistic Station as-is.
- [ ] **Step 4:** Build + flash.

**Verify (hardware-in-the-loop):**
- No battery + WiFi → **Station** (rule inert at ~4.1 V). `profile` / `stat`.
- Battery at ~3.90 V (< 3900) + WiFi → resolves **Portable** after debounce
  (was Station under Phase A — the bug fixed).
- Nudge `vbatlo` (Task 3) up to 3950 then down to 3850 to force crossings and
  confirm the deadband holds without flapping.

## Task 3: CLI — `vbatlo` + `stat`

**Files:** Modify `src/cli.cpp`

- [ ] **Step 1:** Add command: `vbatlo <mv>` → `settings::setVbatPortableMv`,
      echo the clamped value; bare `vbatlo` prints the range hint (2500–4100).
- [ ] **Step 2:** Add `vbat_lo=%u vbat_mv=%u` (threshold + live `batteryMv`) to
      `cmdStat`.
- [ ] **Step 3:** Add `vbatlo N` to `printHelp`.
- [ ] **Step 4:** Build + flash.

**Verify:** `vbatlo 3600` echoes 3600; `stat` shows it; `save` + reboot
persists; out-of-range input clamps.

## Task 4: MQTT — publish threshold + VBAT in state

**Files:** Modify `src/net/mqtt.cpp`

- [ ] **Step 1:** In `publishStateNow()` JSON add `"vbat_lo":%u,"vbat_mv":%u`
      (threshold + `batteryMv`). `profile`/`profile_mode` already present.
- [ ] **Step 2:** Build + flash.

**Verify:** `mosquitto_sub -t 'flashbee/<id>/state'` shows both fields; a
`vbatlo` change (CLI or `cmd` topic) republishes with the new value.

## Task 5: power gating — Station disables Tier-3 light sleep

**Files:** Modify `src/main.ino`

- [ ] **Step 1:** At the Tier-3 gate (`if (!displayOn && !keepOn && sensorOk &&
      sleepMs > 0 && idleMs > sleepMs)`), add
      `&& profiles::effective() != profiles::Effective::Station`. Station stays
      awake for MQTT/OTA; Portable/Stormchase keep light sleep. Tier-2 backlight
      timeout is unchanged (honored in all profiles).
- [ ] **Step 2:** Build + flash.

**Verify:** in Station (battery ≥ band or no battery + WiFi), no `[sleep]
entering` after the SLEEP window; backlight still cuts at the SCREEN window. In
Portable (battery < threshold), light sleep still occurs.

## Task 6 (stretch): HA `number` entity for the threshold

**Files:** Modify `src/net/ha_discovery.cpp`

- [ ] **Step 1:** Add a retained `number` discovery payload for
      `vbat_portable_mv` (min 2500, max 4100, step 10, unit mV), command topic
      routed through the existing `cmd` path (`vbatlo <mv>`).
- [ ] **Step 2:** Build + flash.

**Verify:** entity appears in HA; setting it updates NVS and the `state`
`vbat_lo`. Skip if HA is out of scope for this fork.

---

## Post-implementation

- [ ] Append a dated entry to `progress.md` summarizing Phase B.
- [ ] Update README's profile/power section to mention power-source gating and
      `vbatlo` (Li-ion vs LFP note).
- [ ] Consider whether the Station-disables-light-sleep behavior should also be
      offered back to `upstream` (independent of the DFRobot fork).
