# Flashbee Roadmap

Index of the design phases and their dependencies. Each phase has a spec
(authoritative for conventions/acceptance) and, once scheduled, a plan.
Phases A–B are built; C–G are exploratory DRAFTs forming a **portable /
year-round device** roadmap on top of the shipped detector.

## Phases

| Phase | Title | Goal (one line) | Depends on | Status | Docs |
|-------|-------|-----------------|-----------|--------|------|
| A | Remote ops | WiFi + OTA + MQTT/HA + runtime-tunable knobs | — | **built** | [spec](specs/2026-05-19-remote-ops-design.md) · [plan](plans/2026-05-22-remote-ops.md) |
| A′ | Operating profiles | Auto/Station/Portable/Stormchase + two-stage alert | A | **built** | [spec](specs/2026-05-27-operating-profiles-design.md) · [plan](plans/2026-05-27-operating-profiles.md) |
| B | Power-source gating | AUTO keys on VBAT (not just WiFi); hysteresis | A′ | **built** (Tasks 1–3 + UI; verified) | [spec](specs/2026-07-19-power-source-profiles-design.md) · [plan](plans/2026-07-19-power-source-profiles.md) |
| C | Expanded I/O | Free D2 for SD (INT→D0) + ADS1115 (battery/VBUS/spare) | — (HW variant) | DRAFT | [spec](specs/2026-07-19-expanded-io-ads1115-sd-design.md) |
| D | BLE BTHome beacon | Config-free HA alerting over BLE; WiFi-optional | — | DRAFT | [spec](specs/2026-07-19-ble-bthome-beacon-design.md) |
| E | Time & location | RTC set from GNSS/NTP/BLE/USB; on-strike geo | C (SD), GNSS | DRAFT | [spec](specs/2026-07-19-time-and-location-design.md) |
| F | Storm-chase map | Offline OSM tiles + GPS track, touch pan/zoom | C, E | DRAFT | [spec](specs/2026-07-19-stormchase-offline-map-design.md) |
| G | Environmental sensors | Year-round daily utility (BME280 + AQ/UV) | C (analog) | DRAFT | [spec](specs/2026-07-20-environmental-sensors-design.md) |

## Dependency graph

```
A ─ A′ ─ B  (built)
          
C (expanded I/O) ─┬─ E (time & loc) ─ F (storm-chase map)
                  └─ G (env sensors)
D (BLE BTHome) ── relates to B (BLE-only ⇒ power-source is the primary signal)
```

- **C supersedes B's signal, not its machinery:** on the ADS1115 variant, VBUS
  gives a clean two-sided power-source read; B's VBAT-threshold stays the stock
  default. Same profiles/hysteresis.
- **E** uses the GNSS module's battery-backed RTC as the timekeeper (the
  un-backable PCF8563's substitute) and feeds **F** and the SD logger.
- **G** rides the shared I²C bus (digital sensors) + C's spare ADS1115 analog
  channels; anchored by the BME280 (pressure ↔ storms).

## Hardware variants (feature-flagged)

The firmware must build for **stock** (all flags off: INT on D2, battery on A0,
VBAT-threshold power source, no SD/GNSS/sensors) and **expanded** builds. The
convenience bundle `HW_EXPANDED` turns on the C-variant wiring; individual
`HW_*` / `FEATURE_*` flags compose the rest. **The C6 is the preferred target**
for the expanded/map work (D0/D8/D9 aren't strapping pins as they are on the C3;
more RAM for the map).

## Build/target status

- **C3:** the verified build+flash target for Phase B.
- **C6:** env exists (upstream), but compile-verification is currently blocked by
  a full-disk/toolchain issue on the dev machine — recovers on reboot (reclaims
  phantom Time Machine space) + toolchain reinstall.
