# Expanded-I/O Hardware Variant — SD Logging + ADS1115 Sensing (Phase C)

**Date:** 2026-07-19
**Status:** DRAFT — stretch goal, exploratory. Not scheduled. Hardware change;
everything below is gated behind compile-time feature flags so the firmware
still builds and runs on the stock board.

## Goal

The stock XIAO + Round Display pins are fully saturated (see the Phase B
background and the SD/INT investigation): you can have the AS3935 hardware INT
*or* the SD card, not both, and there's no free pin for a real power-source
sense. This variant reconfigures the wiring and adds one I²C part to lift all
three limits at once:

1. **SD data logger** — free D2 for the SD card's chip-select.
2. **Clean power-source detection** — measure USB VBUS directly (supersedes the
   Phase B VBAT-threshold heuristic on this variant).
3. **Expansion headroom** — a 4-channel ADC with two spare inputs.

## Non-goals

- Changing stock-board behavior. Default builds keep AS3935 INT on D2 (no SD),
  battery on A0, and the Phase B VBAT-threshold power-source rule.
- A custom PCB. This targets the existing board + hand-wired mods + an ADS1115
  breakout on the I²C bus.
- Cloud/remote log sync of the SD data (local logging only for now).

## Background — the pin wall this breaks

Stock allocation consumes all 11 XIAO pins; the AS3935 INT borrows D2 (= SD
CS), so SD and the INT contend, and D7 sharing with touch is electrically
impossible (opposite-polarity push-pull + the tune LCO). No pin is free for a
VBUS sense either. The only slack is A0/D0, held by the battery divider via the
KE switch. **This variant frees A0/D0 by moving battery measurement off-chip to
an ADS1115, then uses D0 for the INT and returns D2 to the SD card.**

## Hardware changes

1. **KE switch, A0 pole OFF** (leave the D6/backlight pole ON) — disconnects the
   onboard battery divider from A0, freeing **D0/A0** as a plain GPIO.
2. **AS3935 `INT`: D2 → D0.** Move the flylead. (Overridable today via
   `-DAS3935_INT_PIN`.)
3. **D2 → SD card CS** — its native Round-Display function; SD now usable
   (D2 CS, D8 SCK, D9 MISO, D10 MOSI; D8/D10 shared with the LCD SPI).
4. **ADS1115** (16-bit, 4-ch I²C ADC) on the existing bus (SDA D4 / SCL D5):
   - **AIN0** = VBAT via divider (÷2, ≤~2.1 V) — battery voltage.
   - **AIN1** = USB **VBUS (5 V pin)** via divider (÷2, ≤~2.5 V) — power source.
   - **AIN2 / AIN3** = spare (future sensors).
   - Powered from XIAO `3V3`; address **0x48** (ADDR→GND). Bus check: existing
     devices are 0x03 (AS3935), 0x2E (touch), 0x51 (RTC) — **0x48 is free.**

## Feature flags (compile-time)

Composable, with a convenience bundle. Default = all off (stock board).

- `HW_ADS1115` — battery + VBUS sensing via ADS1115 (else A0).
- `HW_SD_LOG` — SD data logging (implies `AS3935_INT_PIN=D0`; guards a build-
  time assert that INT ≠ D2 when SD is enabled).
- `HW_EXPANDED` — convenience: sets `HW_ADS1115` + `HW_SD_LOG` +
  `AS3935_INT_PIN=D0` + disables the A0 battery backend.

The firmware must compile and run on both stock and expanded configs; no
runtime probing required (the flags assert the wiring).

## Architecture

### Sensing abstraction (two backends)

Introduce a thin power/battery sensor interface with two implementations:
- **Stock:** `analogReadMilliVolts(A0)` (today's `updateBattery`), power source
  inferred by the Phase B VBAT threshold.
- **ADS1115:** read AIN0 (battery) and AIN1 (VBUS). Minimal register-level
  driver to match the house style (no vendor lib); single-shot mode, ~4–8 SPS
  is plenty for battery/VBUS. `batteryMv` is populated from AIN0 so the rest of
  the firmware (gauge, Phase B) is unchanged.

### Power-source detection via VBUS (supersedes the VBAT heuristic)

With AIN1 we get the signal Phase B couldn't: **VBUS present ⇒ mains/USB ⇒
Station-capable; VBUS absent ⇒ battery ⇒ Portable.** This is two-sided and
unambiguous (unlike the one-sided VBAT threshold), and combined with AIN0 it
distinguishes *charging* (VBUS present + VBAT rising) from *full* (VBUS present
+ VBAT high-stable) from *discharging* (no VBUS + VBAT falling).

Integration with Phase B: `profiles::resolveAuto()` gains a signal source
selected by flag — VBUS (when `HW_ADS1115`) else the VBAT threshold. The
hysteresis/debounce machinery is reused; VBUS just replaces the `batteryMv < lo`
test with a clean `!vbusPresent` test. The Phase B spec's rule remains the
documented stock behavior.

### SD data logging

- **Timestamps from the RTC.** The board's PCF8563 (0x51) is currently unused;
  the logger reads it for real wall-clock timestamps (needs one-time RTC set,
  e.g. over CLI/MQTT or NTP when WiFi is up).
- **Content:** strike events (ts, dist_km, energy, profile), profile/power
  transitions, periodic battery/VBUS/env snapshots. CSV lines.
- **Files:** daily rotation (`/flashbee-YYYYMMDD.csv`); append-on-event with
  bounded flush cadence to limit card wear.
- **Shared SPI:** the LCD and SD share the SPI bus (D8/D10). Access must be
  serialized — the display driver (Seeed_GFX) and the SD driver cannot touch the
  bus concurrently. This is the primary integration risk (see below).

## Interaction with the current Phase B work

Phase B (VBAT-threshold power-source gating) ships as the **stock default and
remains authoritative when `HW_ADS1115` is off**. This variant *replaces the
signal, not the machinery*: same profiles, same hysteresis/debounce, cleaner
input. No rework of Phase B is required to land it first.

## Risks & open questions

1. **D0 = GPIO2 is an ESP32-C3 strapping pin.** The AS3935 INT is push-pull and
   idles **low**; holding GPIO2 low at reset may interfere with boot. (The stock
   battery use of A0 is a high-impedance divider, so it doesn't force the pin —
   the INT would.) **Must be verified empirically**, with mitigations on the
   table: confirm it boots as-is; a series R + pull-up (may not win against
   push-pull low); or gate AS3935 power via a GPIO/load-switch so INT is
   high-Z at boot. This is the make-or-break unknown.
2. **Shared SPI (LCD + SD)** serialization and its effect on UI frame rate
   during logging.
3. **D8/D9 are also strapping pins** (GPIO8/9); SD MISO/SCK there is standard but
   worth confirming at boot with a card inserted.
4. **RTC bring-up** — needs a set-time path; drift without NTP.
5. **ADS1115 divider values / PGA range** and whether to power it at 3.3 V
   (dividers required) vs 5 V.
6. Second I²C-bus load (ADS1115 + longer wiring) vs the AS3935's I²C timing.

## Acceptance criteria (per flag, when built)

1. Stock build (all flags off): byte-identical behavior to pre-variant — INT on
   D2, battery on A0, Phase B VBAT rule. Regression gate.
2. `HW_ADS1115`: `bat`/`stat` show battery from AIN0 within ~2 % of the A0
   reading; AIN1 reads ~2.5 V on USB and ~0 V on battery; AUTO resolves Station
   on VBUS-present, Portable on VBUS-absent (no threshold involved).
3. `HW_SD_LOG`: AS3935 INT on D0 boots reliably (risk #1 closed); a strike
   appends a timestamped CSV row; card removal/insert doesn't hang the UI.
4. `HW_EXPANDED`: all of the above together; shared-SPI logging doesn't stall
   the display beyond an agreed frame-time budget.
