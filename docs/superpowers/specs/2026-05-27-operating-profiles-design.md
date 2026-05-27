# Operating Profiles — Design Spec (Phase A)

**Date:** 2026-05-27
**Status:** approved for planning
**Scope:** Phase A — profile framework, auto-selection, two-stage portable
alerting, and the CLI/MQTT/HA/UI control surface. Phase B (VBUS-gated power
saving) is a separate spec.

## Goal

Replace the misleading indoor/outdoor "mode" with **operating profiles** that
encode how the device is deployed, give it a **reliable long-term default that
cannot drift into the false-positive state we hit on 2026-05-27**, and make the
two typical deployments work without fiddling:

- **Fixed weather-station sensor** (mains, home WiFi, MQTT/HA): trustworthy,
  low false-alarm, runs for months.
- **Portable detector** (hunting / mountain, battery, no WiFi): personal-safety
  warning with graduated alerts.

## Background — datasheet vs. our experiments

Grounding for the knob values (AS3935 datasheet v1-04, ScioSense; read in full
2026-05-27):

- **AFE_GB** is a *gain* knob (Indoor `10010` = high gain, Outdoor `01110` =
  low gain), default Indoor. The datasheet's "indoor=indoors" guidance assumes a
  quiet RF room; the NF_LEV table shows the Indoor noise threshold is ~14× lower
  (62 vs 860 µVrms at NF=2), so in a noisy modern home Indoor saturates. Our
  experiments confirm: **Outdoor is the only usable gain here, regardless of
  physical location.** Indoor/outdoor is therefore retired as a user-facing mode;
  all profiles use **Outdoor**.
- **WDTH** (default 2) and **SREJ** (default 2): higher = more disturber-robust,
  less sensitive to distant storms (datasheet Figs 40/42). Our storm-catch
  config used WD=1/SR=0 (max sensitivity).
- **MIN_NUM_LIGHTNING** (REG0x02[5:4], default `00`=1; options 1/5/9/16 over the
  **last 15 min**): the false-alarm lever we never used. Requiring ≥5
  lightning-classified events before raising `INT_L` would have suppressed the
  463 isolated "overhead" phantoms on 2026-05-27 while still firing on a real
  storm (dozens of strikes). **Cornerstone of the Station profile.**
- **Distance** is statistical, to the storm's leading edge; isolated uncorrelated
  noise lands in the `0x01` (overhead) bin — the false-positive fingerprint we
  saw.
- **Power**: AS3935 listening mode = ~60 µA. The sensor is essentially free; the
  battery cost is the ESP32 + TFT. Power saving = sleep the MCU/display, wake on
  the AS3935 IRQ. (Phase B.)

## Profile model

Three profiles, plus an `AUTO` selector. Stored in NVS as a single
`profileMode` enum: `AUTO | STATION | PORTABLE | STORMCHASE`. Default `AUTO`.

The **effective** profile (what's applied to the chip) is resolved from the mode:

- `AUTO` → `STATION` when WiFi is associated, `PORTABLE` otherwise (see
  Selection logic).
- `STATION`/`PORTABLE`/`STORMCHASE` (forced) → that profile, regardless of WiFi.

**STORMCHASE is never produced by AUTO** — it is attended-only (it intentionally
floods) and must be selected explicitly.

### Preset values

All profiles: **AFE=Outdoor**, NF adaptive from default (`NF_LEV=2`),
`tuncap` preserved (antenna cal). `MASK_DIST` and `pin` vary per profile (below).
`MIN_NUM_LIGH` is the `mnl` field index (0→1, 1→5, 2→9, 3→16 strikes/15 min).

| Profile | WDTH | SREJ | MIN_NUM_LIGH | MASK_DIST | `pin` (freeze adapt) | Alerting |
|---|---|---|---|---|---|---|
| STATION | 2 | 2 | **5** (mnl=1) | 1 | off | normal display + MQTT/HA |
| PORTABLE | 2 | 2 | **1** (mnl=0) | 1 | off | **two-stage** (below) |
| STORMCHASE | 1 | 0 | 1 (mnl=0) | **0** (maskoff, live `[D]`) | **on** | normal display |

Rationale for the two MNL uses: Station gates false strikes **in hardware**
(chip won't raise `INT_L` for isolated noise → HA stays clean). Portable keeps
chip `MNL=1` so firmware sees *every* validated strike (needed for the Stage-1
indicator) and does its own confirmation in firmware.

`STORMCHASE` is exactly the 2026-05-27 storm-catch config, now a named,
deliberate, revertible state.

### Applying a profile

Applying a profile (on auto-switch or explicit set) writes the preset into
`settings::live`, calls `setAfeMode(OUTDOOR)`, sets `MASK_DIST` and `pin`, and
pushes to the chip via the existing `applyChipKnobs(settings::live)` path — the
same path `initAS3935()` and the 10-min watchdog re-init already use, so a
profile survives reboots and re-inits. The active `profileMode` is persisted to
NVS.

**Consequence (the 2026-05-27 fix, automated):** leaving `STORMCHASE` (switching
to `AUTO`/`STATION`/`PORTABLE`) re-applies a safe preset, so the device cannot
stay stuck in the flooding config. A home device in `AUTO` resolves to `STATION`
and self-heals.

Raw `wd`/`sr`/`nf`/`afe`/`pin`/`mask` commands remain for fine-tuning; they
override individual live knobs on top of the applied profile. Phase A does not
track a "customized" sub-state — the reported profile reflects the last applied
profile/mode (known minor limitation; acceptable).

## Selection logic (AUTO)

- Effective profile keys on **WiFi association** (`netwifi::state() == Connected`),
  not on creds presence — so a device with saved home creds taken to the mountain
  (creds present, not associated) correctly resolves to `PORTABLE`.
- **Boot transient:** if WiFi creds are present, start optimistically in
  `STATION` ("pending"); if not associated within **60 s**, fall to `PORTABLE`.
  Avoids a noisy station→portable→station flip during the boot connect.
- **Debounce:** after boot, only switch on a WiFi association change that is
  stable for **30 s**, so a brief home-WiFi dropout doesn't flip the device into
  portable behavior.
- Switching profiles re-applies the preset (above). Profile changes are logged
  via `LOG` (so they appear on serial and the MQTT `log` topic).

## Two-stage portable alerting

Active only in the `PORTABLE` effective profile. Chip `MNL=1` (every validated
`[L]` reported). Firmware keeps a rolling count of validated strikes over the
**last 15 minutes** (datasheet's window; ring of timestamps or decaying counter).

- **Idle:** no strikes in the window. Normal/quiet display.
- **Stage 1 — Activity:** on the first validated strike out of idle, show a quiet
  on-screen indicator (`⚡ ACTIVITY  N km`) with the latest distance. No alarm,
  no sound.
- **Stage 2 — Shelter:** escalate to the existing loud SHELTER alarm / danger
  overlay when **either** a close strike occurs (existing `CLOSE_STRIKE_KM` /
  overhead logic) **or** the 15-min strike count reaches **≥5** (firmware
  mirror of MIN_NUM_LIGHTNING confirmation).
- **Reset:** when the window empties (no strikes for 15 min), return to Idle.

`STATION` keeps the current display behavior and relies on MQTT/HA; two-stage is
not used there.

## Control surface

- **CLI:** `profile` (print current mode + resolved effective profile + key
  knobs); `profile auto|station|portable|stormchase` (set mode). Raw tuning
  commands unchanged. `printHelp` updated.
- **MQTT:** reachable over the existing `cmd` topic for free
  (`mqtt .../cmd -m 'profile portable'`). The retained `state` JSON gains
  `"profile_mode":"<mode>"` and `"profile":"<effective>"`.
- **Home Assistant:** add a `select` discovery entity
  (`homeassistant/select/flashbee_<id>_profile/config`) with options
  `auto/station/portable/stormchase`, `command_topic` = the device `cmd` topic,
  `command_template` `"profile {{ value }}"`, and `value_template` reading
  `profile_mode` from `state`. Grouped under the existing "Flashbee <id>" device.
- **TFT UI:** the existing indoor/outdoor settings button is **repurposed into a
  profile selector** (cycles `auto → station → portable → stormchase` or a small
  menu). Required for on-device control when off-WiFi (portable). The
  indoor/outdoor toggle is removed from the UI; raw `afe in|out` remains for
  advanced/debug use.

## Components / files

- **New `src/profiles.{h,cpp}`** — profile enum, preset table, `applyProfile()`,
  `resolveAuto()` (WiFi → effective), `setMode()`, debounce/boot-transient state,
  and `tick()` called from `loop()`. Reads `netwifi::state()`, writes
  `settings::live` + `applyChipKnobs`.
- **Modify `src/settings.{h,cpp}`** — `profileMode` NVS key + getter/setter.
- **Modify `src/main.ino`** — call `profiles::tick()` in `loop()`; two-stage
  portable alert state machine + display (near the strike handler / UI); replace
  the indoor/outdoor button with the profile selector; a debug `simstrike <km>`
  command hook (see Testing).
- **Modify `src/cli.cpp`** — `profile` command + help.
- **Modify `src/net/mqtt.cpp`** — add `profile`/`profile_mode` to `state` JSON.
- **Modify `src/net/ha_discovery.cpp`** — add the `select` discovery payload.

## Error handling / edge cases

- WiFi flap → debounce (30 s) prevents profile thrash; boot transient handled
  (60 s optimistic Station).
- Profile apply is idempotent; re-applying the same effective profile is a no-op
  beyond pushing knobs (safe).
- STORMCHASE never auto-entered; leaving it always re-applies a safe preset.
- Two-stage window counter must survive across the sensor-down/`initAS3935`
  re-init (it lives in firmware, not the chip) — re-init must not clear it.
- HA `select`: publishing an invalid option is rejected by `parseAndExec`'s
  `profile` handler (prints usage), no state change.

## Testing (hardware-in-the-loop)

No native test harness; verify on the C6 over serial + MQTT:

1. **Auto-select:** with creds set, boot → resolves Station within 60 s
   (`stat`/`profile` shows WD2/SR2/MNL=5). `wifi off`-style disconnect (or move
   out of range) → after 30 s debounce, resolves Portable (`MNL=1`). Reconnect →
   back to Station.
2. **Presets applied:** `profile station|portable|stormchase` each set the
   documented WD/SR/MNL/pin/mask (verify via `stat`).
3. **Storm-chase revert:** `profile stormchase` (frozen, maskoff), then
   `profile auto` → knobs return to a safe preset (the 2026-05-27 bug cannot
   recur).
4. **Two-stage:** with no real storm, use a debug `simstrike <km>` command that
   injects synthetic validated-strike events into the firmware two-stage state
   machine. Verify: 1st strike → Activity indicator; a close (`simstrike 1`) or
   the 5th strike within the window → Shelter alarm; window expiry → Idle.
5. **MQTT/HA:** `state` shows `profile`/`profile_mode`; the HA `select` entity
   appears and `mqtt .../cmd -m 'profile portable'` flips it (next `state`
   reflects it).
6. **UI:** the TFT profile button cycles modes and applies them on-device with
   no WiFi.

## Out of scope (Phase B and later)

- **VBUS-gated power saving** (Phase B): sense USB/VBUS presence; on battery,
  re-enable Tier-3 light sleep + display dim/off, wake on AS3935 IRQ. **Open
  question to resolve first:** whether the XIAO ESP32-C6 can sense VBUS/charge
  state in firmware (sense pin / PMIC status) or needs a hardware tap or a
  fallback signal. Riskiest piece (reactivates the currently-disabled Tier-3
  path); separate spec.
- HA `number` entities to adjust raw WD/SR/NF from the dashboard (deferred to a
  later v1.x per the remote-ops spec).
- Auto-tuning a profile's thresholds to the measured ambient noise floor.
- Captive-portal provisioning; broker TLS.

## Acceptance criteria

- Fresh device in `AUTO`: no WiFi → Portable; provisioned + connected → Station,
  within the documented debounce/boot windows.
- Station never raises `INT_L` for isolated noise (chip `MNL=5`); a multi-strike
  storm still reports normally to MQTT/HA.
- Portable shows the Activity→Shelter escalation per the two-stage rules.
- `profile` is settable from CLI, MQTT `cmd`, and the TFT button; visible in the
  `state` JSON and as an HA `select`.
- Leaving STORMCHASE restores a safe preset automatically.
- Both `seeed_xiao_esp32c3` and `seeed_xiao_esp32c6` build clean.
