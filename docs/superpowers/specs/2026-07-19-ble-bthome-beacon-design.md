# BLE BTHome Beacon — Config-Free Alerting (Phase D)

**Date:** 2026-07-19
**Status:** DRAFT — exploratory. Alternative telemetry path to WiFi/MQTT.
Feature-flagged; does not remove the WiFi/MQTT stack.

## Goal

Broadcast lightning state as **unencrypted BTHome v2 BLE advertisements** so any
Home Assistant with a Bluetooth adapter/proxy **in range picks it up with zero
configuration** — no WiFi credentials, no MQTT broker, no HA discovery topic.
This makes the unit *truly portable*: power it on in the field and a nearby HA
just sees it. It substitutes the remote-ops telemetry path (Phase A/B MQTT),
not the detector.

## Why BTHome

BTHome v2 is an open, HA-native BLE advertisement format. Unencrypted BTHome is
**auto-discovered** by HA's BTHome integration — the lowest-config telemetry
available. Lightning alerts aren't sensitive, so unencrypted is an acceptable
default; encrypted BTHome (bind key) is an opt-in for privacy at the cost of a
one-time key entry.

## Host targets (important — read first)

BLE is the native radio on **both** candidate hosts, but the porting cost
differs enormously:

- **ESP32-C3 / C6 (existing hardware) — primary target.** These already have
  BLE 5; a BTHome beacon can be **added with no port**, alongside or instead of
  WiFi. This is where Phase D should land first.
- **XIAO nRF52840 — future "WiFi-less" variant.** BLE-only, no WiFi at all. It
  would give the cleanest low-power portable device, **but requires the full
  port** flagged earlier: no WiFi/MQTT/OTA/HA, and rewriting the ESP-specific
  layers (`esp_light_sleep`, NVS/Preferences, ADC, Arduino-ESP32 core). Treated
  here as a **separate, later effort** — this spec targets the ESP32 first so
  BTHome is proven on hardware we can already build.

## Non-goals

- Removing WiFi/MQTT. Phase D is an *additional* telemetry backend, selected by
  flag; a unit can do both, either, or neither.
- The nRF port itself (its own spec if pursued).
- Bi-directional control over BLE (this is broadcast-only telemetry; commands
  stay on Serial/MQTT).
- OTA over BLE.

## What to broadcast (BTHome v2 objects)

BTHome has no native "lightning" type, so map onto standard objects (multiple
per advertisement, within the ~31-byte adv + scan-response budget):

| Signal | BTHome object | Notes |
|--------|---------------|-------|
| Last-strike distance | `distance (m)` (0x41) | `dist_km × 1000`; `0` when unknown/out-of-range |
| Strike count | `count` (0x09, uint16/32) | running total (session) |
| **Shelter alert** | `binary: generic` (0x0F) | true during the danger window / portable Shelter stage |
| Activity (early) | `binary: motion`/generic | optional second binary for the Activity stage |
| Battery | `battery %` (0x01) | from the Phase B/ADS1115 battery read |
| Strike event | BTHome **event** (0x3A button-style) or a bumped `count` | signals a discrete strike so HA can automate on it |

Device name in the adv (e.g. `flashbee-<id>`) so HA labels it. Firmware version
in a text/`fw` field if space allows.

## Architecture

- **Telemetry backend abstraction.** Introduce a small "telemetry sink"
  interface; MQTT (Phase A) and BTHome (Phase D) are implementations. The
  detector calls `sink.onStrike()/onState()`; the flag(s) select which sinks are
  active. Keeps `main.ino` unaware of the transport.
- **Advertising cadence.** Periodic state broadcast (default ~2 s) with current
  distance/count/alert/battery; an **immediate re-advertise burst on a strike**
  so latency to HA is low. BLE advertising is inherently low-power (no
  connection).
- **BTHome packet build.** Minimal encoder (house style: no heavyweight lib) —
  assemble the BTHome service-data payload by hand; well-documented format.
- **Radio coexistence (ESP32).** BLE + WiFi share the 2.4 GHz radio and are
  time-multiplexed by the ESP-IDF coexistence layer. A **BLE-only mode** (WiFi
  off) is the low-power portable default; BLE+WiFi is supported but costs power
  and airtime. Feature flags gate this.

## Interaction with existing work

- **Supersedes MQTT for the portable persona.** In a BLE-only build there's no
  WiFi, so Phase B's AUTO-by-WiFi signal is gone — the device is inherently
  Portable. Phase B's **power-source (VBAT/VBUS) detection still applies** and
  becomes the *primary* profile signal (WiFi is simply absent). BTHome + Phase B
  power-source = a coherent, config-free portable design.
- The Phase C ADS1115 battery/VBUS read feeds the BTHome `battery %` and the
  charging state directly.
- Serial CLI remains the config/diagnostic surface (BLE is broadcast-only).

## Feature flags (compile-time)

- `FEATURE_BLE_BTHOME` — enable the BTHome beacon sink.
- `FEATURE_WIFI` (implicit today; make explicit) — allow BLE-only builds to drop
  the WiFi/MQTT/OTA stack for flash/RAM/power (the C3 BLE stack is memory-heavy;
  dropping WiFi buys headroom).
- `BTHOME_ENCRYPT` (opt-in) — encrypted BTHome with an NVS-stored bind key.
- `BTHOME_ADV_MS` — advertising interval.

## Risks & open questions

1. **ESP32-C3 memory.** BLE + WiFi + Seeed_GFX + the detector may exceed RAM on
   the C3. A BLE-only build (WiFi dropped) likely fits; BLE+WiFi needs
   measurement. (Can't measure now — build toolchain unavailable; see note.)
2. **Adv size budget** — how many BTHome objects fit in adv + scan response; may
   need to rotate fields across advertisements.
3. **HA reception** requires a Bluetooth proxy/adapter in BLE range of the unit
   (range ~10–30 m indoors). Document as a deployment requirement.
4. **Strike-event semantics** — event vs incrementing count for HA automations;
   pick one and document.
5. **Unencrypted privacy** — anyone in range reads the alerts; acceptable for
   lightning, but note it; offer `BTHOME_ENCRYPT`.
6. **nRF port** (if pursued) is a large separate effort — see host-targets.

## Acceptance criteria (ESP32 target, when buildable)

1. `FEATURE_BLE_BTHOME` on a C3/C6: HA's BTHome integration **auto-discovers**
   the device with no WiFi/MQTT config; distance, count, battery, and the
   shelter binary sensor appear and update.
2. A strike updates HA within the advertising latency (event/count fires an
   automation).
3. BLE-only build (WiFi dropped) fits in flash/RAM and runs the detector + UI
   without regression; power draw ≤ the WiFi-idle baseline.
4. Optional: `BTHOME_ENCRYPT` build pairs with a bind key and HA decrypts.
