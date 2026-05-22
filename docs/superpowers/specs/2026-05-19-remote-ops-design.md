# Flashbee Remote Ops — design

Status: approved 2026-05-19, ready for implementation plan.

Targets: `seeed_xiao_esp32c3` and `seeed_xiao_esp32c6` (both XIAO variants).

## Goal

Make Flashbee deployable for unattended storm sessions: power it up out by
a window or under a roof and tune / diagnose it remotely. Avoid the
flash-and-watch-serial cycle that ate most of the 2026-05-18 storm window.

Concretely:
- WiFi station mode, NVS-stored credentials.
- ArduinoOTA firmware updates (no USB after first flash).
- Optional MQTT publish (Home Assistant discovery + LWT).
- MQTT-based remote log and remote command channel (the "OTA debug method").
- **Every AS3935-relevant knob** adjustable at runtime, persistable to NVS.

## Non-goals (for this iteration)

- Captive portal / web UI for first-time provisioning.
- TLS / certificate plumbing to the broker.
- BLE provisioning.
- Power management while WiFi is up — device assumed USB-powered when deployed.
- New on-device UI screens for the network features. The display stays as
  it is; status overlays are stretch.

## Architecture

A small command pipeline with the existing AS3935 driver plus a settings
registry, accessible via two ingress paths and surfacing through two log
egress paths.

```
   ┌─ Serial CLI ──┐
   │               ├──► Command parser ──► AS3935 / Settings / Net actions
   └─ MQTT cmd/────┘                              │
                                                  ▼
   ┌─ Serial out ──┐◄── Log mux ◄── Ring buf ◄── printf / Serial writes
   └─ MQTT log/────┘
```

One command parser, one log mux. No code duplication between serial and MQTT.

## Module breakdown

Carved out of the 1600-line `src/main.ino`. Headers in `include/`, sources
in `src/`. Module-private helpers stay `static` inside their .cpp.

| Module              | Responsibility                                                      |
|---------------------|---------------------------------------------------------------------|
| `cfg/settings`      | Typed NVS-backed registry of all persistable knobs                  |
| `cli/parser`        | Existing serial parser, extracted; consumed by serial + MQTT cmd    |
| `net/wifi`          | Station connect, retry/backoff, NVS creds                           |
| `net/ota`           | ArduinoOTA bring-up, password from settings                         |
| `net/mqtt`          | PubSubClient wrapper, HA discovery, LWT, cmd subscription           |
| `net/remote_log`    | `Print` subclass: tee Serial + ring buffer + MQTT log topic         |
| `as3935/`           | Existing chip code (refactor into its own TU, no behaviour change)  |
| `ui/`               | Existing display + touch code (no behaviour change)                 |
| `main.ino`          | Orchestration only — setup() / loop() wiring                        |

Module dependencies are one-way: `main` → everything; `net/*` → `cfg/settings`
and `cli/parser`; `cli/parser` → `cfg/settings` and `as3935`. No cycles.

## Settings registry (`cfg/settings`)

Single source of truth for all persistable state. Backed by Preferences
(NVS). Each key has a typed getter/setter that also pushes to the relevant
hardware register (for chip knobs) or notifies the relevant module (for
net knobs).

NVS namespace: `flashbee`.

### Chip knobs (writable, mirrored to AS3935 regs)

| Key       | Type   | Range / values    | Register / bits                                  |
|-----------|--------|-------------------|--------------------------------------------------|
| `afe`     | u8     | 0=OUT, 1=IN       | reg 0x00 bits 5:1 (AFE_GB)                       |
| `nf`      | u8     | 0..7              | reg 0x01 bits 6:4 (NF_LEV)                       |
| `wd`      | u8     | 0..15 (cal 0..10) | reg 0x01 bits 3:0 (WDTH)                         |
| `sr`      | u8     | 0..15 (cal 0..11) | reg 0x02 bits 3:0 (SREJ)                         |
| `mnl`     | u8     | 0..3 → 1/5/9/16   | reg 0x02 bits 5:4 (MIN_NUM_LIGH)                 |
| `mask`    | bool   | 0/1               | reg 0x03 bit 5 (MASK_DIST)                       |
| `tuncap`  | u8     | 0..15             | reg 0x08 bits 3:0 (TUN_CAP)                      |
| `wdt_sec` | u16    | 60..3600          | software watchdog re-init period (current: 600)  |
| `pin`     | bool   | 0/1               | software: freeze auto-tighten/loosen when set    |

The `pin` flag resolves the progress.md follow-up: when set, `tightenFilters()`
and `loosenFilters()` are no-ops so user-set `wd`/`sr` persist across `[D]`
events. The 10-min software-watchdog re-init also honours pin: when `pin=1`
it re-applies the **current settings-module values** (whatever the user last
chose) rather than the hardcoded datasheet defaults. `pin` is cleared only
by explicit `reset` or by power-cycle (default NVS value is 0).

### Net knobs

| Key         | Type    | Notes                                                    |
|-------------|---------|----------------------------------------------------------|
| `wifi_ssid` | string  | empty = stay offline                                     |
| `wifi_pw`   | string  | stored plain in NVS (acceptable; LAN, single user)       |
| `ota_pw`    | string  | mandatory if any creds present; empty disables OTA       |
| `mqtt_host` | string  | empty = MQTT disabled                                    |
| `mqtt_port` | u16     | default 1883                                             |
| `mqtt_user` | string  |                                                          |
| `mqtt_pw`   | string  |                                                          |
| `mqtt_pfx`  | string  | default `flashbee/<id>` (see below)                      |
| `ha_disc`   | bool    | default true; emit HA discovery on connect               |

**Device id format**: lowercase hex of the last 3 bytes of the WiFi STA
MAC, no separators (e.g. MAC `98:A3:16:8F:9A:50` → id `8f9a50`). Used in
topic prefix (`flashbee/8f9a50/…`), mDNS hostname (`flashbee-8f9a50.local`),
HA discovery object ids (`flashbee_8f9a50_strikes`).

## Command parser (`cli/parser`)

The existing serial parser becomes a function `parseAndExec(const char* line,
Print& out)` that takes one CRLF-stripped line and writes its response to
`out`. Serial path passes `Serial`; MQTT cmd path passes a wrapper that
publishes to the log topic.

### Command set (additive — keeps current commands)

| Command            | Effect                                                       |
|--------------------|--------------------------------------------------------------|
| (existing)         | `checkint`, `maskoff`, `maskon`, `wd N`, `sr N`, `stat`      |
| `nf N`             | Set NF_LEV                                                   |
| `mnl N`            | Set MIN_NUM_LIGH (0..3)                                      |
| `afe in\|out`      | Set AFE_GB                                                   |
| `tuncap N`         | Set TUN_CAP (0..15)                                          |
| `wdt N`            | Set software-watchdog re-init period in seconds              |
| `pin on\|off`      | Freeze/unfreeze tighten/loosen filter ratchet                |
| `save`             | Persist current chip values as new NVS defaults              |
| `reset`            | Restore datasheet defaults (NF=2 WD=2 SR=2 MNL=0 ...)        |
| `wifi SSID PASS`   | Set creds and reboot                                         |
| `wifi off`         | Clear creds and reboot offline                               |
| `ota_pw PASS`      | Set OTA password                                             |
| `mqtt HOST [PORT] [USER] [PASS]` | Set broker config                              |
| `mqtt off`         | Disable MQTT                                                 |
| `id`               | Print device id (MAC suffix), IP, RSSI, firmware version     |
| `help`             | List commands                                                |

Parser owns no state; settings module owns all state. Parser calls
`settings.set_*()` which both writes NVS and applies the side effect.

## Network layer

### `net/wifi`

- On boot, read `wifi_ssid`/`wifi_pw`. If both present, attempt STA connect
  with retries (max 5 over ~30 s).
- On disconnect: exponential backoff reconnect (1s, 2s, 4s, ... capped 60s).
- Never block `loop()` — connection state lives on a small state machine
  ticked from `loop()`. No `WiFi.waitForConnectResult()` style waits.
- If no creds: stay offline; existing behaviour preserved bit-for-bit.

### `net/ota`

- ArduinoOTA hostname `flashbee-<id>`, port 3232.
- Password from `ota_pw`. If empty: **OTA disabled**, log a warning.
- During OTA upload: suspend MQTT, suspend display redraws, blink an LED
  if available. Re-init AS3935 watchdog after OTA so it doesn't false-fire.
- Build env: add `seeed_xiao_esp32c6_ota` and `seeed_xiao_esp32c3_ota` that
  set `upload_protocol = espota` and `upload_port = flashbee-<id>.local`.
  Initial flash still goes over USB.

### `net/mqtt`

PubSubClient (Nick O'Leary). One TCP connection, no TLS.

- LWT: topic `<pfx>/availability`, payload `offline`, retained.
- On connect: publish `<pfx>/availability` = `online`, publish full state,
  publish HA discovery (if enabled), subscribe to `<pfx>/cmd`.
- Telemetry pacing:
  - `<pfx>/state` retained, every 10 s and on any state-change event
  - `<pfx>/event` not retained, per AS3935 event (L / D / NH)
  - `<pfx>/log` not retained, rate-limited (max 20 lines/sec, drop with a
    `[log overflow]` marker if exceeded)
- Commands: incoming MQTT message on `<pfx>/cmd` → `parseAndExec()` →
  response published to `<pfx>/log` (and tee'd to Serial).

#### Topic payloads (JSON unless noted)

`<pfx>/state` (retained):
```json
{
  "uptime_s": 1234,
  "rssi": -62,
  "ip": "192.168.1.42",
  "fw": "2026-05-19",
  "afe": "OUT", "nf": 2, "wd": 2, "sr": 2, "mnl": 0, "mask": true,
  "tuncap": 9, "pin": false,
  "strikes": 2, "last_strike_s": 90, "last_dist_km": 6, "last_e": 167823,
  "noise_fault": false
}
```

`<pfx>/event`:
```json
{ "kind": "L", "dist_km": 6, "energy": 167823, "uptime_s": 1234 }
```
`kind` is one of `L`, `D`, `NH`.

`<pfx>/log` (text, one line per message): the raw Serial line, ANSI stripped.

`<pfx>/cmd` (text, one line per message): exactly what you'd type on Serial.

### `net/remote_log`

A class deriving from `Print`. `setup()` replaces uses of `Serial.print*`
indirectly by exposing a global `LOG` that callers use; existing
`Serial.print*` sites are migrated module-by-module.

Internally:
1. Writes to `Serial` (preserves USB-CDC behaviour).
2. Appends to a fixed-size ring buffer (e.g. 16 KB) used for "last N lines"
   replay on MQTT (re)connect.
3. If MQTT is connected, publishes line to `<pfx>/log` with rate limit.

ANSI escapes stripped at the boundary going into MQTT (already strip-able —
we strip them in tonight's tail). Serial keeps the colours.

## HA discovery (`ha_disc = true`)

Published once per MQTT reconnect, retained, to:
- `homeassistant/sensor/flashbee_<id>_strikes/config`
- `homeassistant/sensor/flashbee_<id>_distance/config`
- `homeassistant/sensor/flashbee_<id>_energy/config`
- `homeassistant/sensor/flashbee_<id>_rssi/config`
- `homeassistant/binary_sensor/flashbee_<id>_noise_fault/config`

Each references `<pfx>/state` as `state_topic` with a JSON value template.
LWT-aware via `availability_topic`.

**Stretch (not in v1):** HA `number` / `select` entities for `nf`, `wd`,
`sr`, `mnl`, `afe`, `tuncap` so the dashboard can drive them. Easy follow-up
because the cmd topic already accepts everything; only the discovery
payloads grow.

## PlatformIO changes

```ini
[env]
; ...existing...
board_build.partitions = min_spiffs.csv
lib_deps =
    ; ...existing...
    knolleary/PubSubClient @ ^2.8

; New OTA-flavoured envs inherit everything from the base and only flip
; the upload protocol.
[env:seeed_xiao_esp32c6_ota]
extends = env:seeed_xiao_esp32c6
upload_protocol = espota
upload_port = flashbee-<id>.local  ; user-overridden per device

[env:seeed_xiao_esp32c3_ota]
extends = env:seeed_xiao_esp32c3
upload_protocol = espota
upload_port = flashbee-<id>.local
```

Partition scheme `min_spiffs.csv` gives 1.9 MB / 1.9 MB OTA slots plus
~190 KB SPIFFS. Current firmware is ~237 KB; with WiFi + PubSubClient +
ArduinoOTA expect ~700–900 KB. Plenty of headroom on both C3 and C6 (both
have 4 MB flash).

## Failure modes / robustness

- **Broker down** → MQTT module retries with backoff, chip + serial CLI
  unaffected.
- **WiFi down** → as above; ArduinoOTA unreachable but USB upload still
  works.
- **Cmd flood** → MQTT cmd handler executes synchronously in MQTT loop
  context; one command per inbound message; long commands (`save` etc.)
  must complete in <100 ms (they do).
- **Bad command** → `[cmd] unknown:` line goes to `LOG`, surfaces in both
  Serial and MQTT log topic. Same as today.
- **OTA mid-storm** → spec choice: drop the AS3935 IRQ count during OTA,
  log it, re-init chip after reboot. Don't try to be clever.

## Open / deferred

- HA `number`/`select` entities for live knob control from the dashboard
  (v1.1).
- Captive portal for first-time WiFi setup (only if the serial-CLI approach
  proves painful — currently expected to be fine).
- Optional UDP syslog egress for log lines (only if MQTT log proves
  insufficient).
- TLS to broker (only if used outside trusted LAN).

## Acceptance criteria

A user can:
1. USB-flash the C3 or C6 once.
2. Over serial: `wifi <ssid> <pass>`; `ota_pw <pw>`; `mqtt <host>`; reboot.
3. From a laptop on the same LAN, watch `mosquitto_sub -t 'flashbee/+/+'`
   and see state / events / logs live.
4. From the same laptop, `mosquitto_pub -t 'flashbee/<id>/cmd' -m 'wd 1'`
   and see the change reflected in the next state publish.
5. From PlatformIO: `pio run -e seeed_xiao_esp32c6_ota -t upload` updates
   the firmware over WiFi.
6. Home Assistant auto-discovers the strike count, distance, energy, RSSI,
   and noise-fault sensors.

All AS3935 knobs in the table above are reachable via the cmd topic; no
re-flash required to retune any of them.
