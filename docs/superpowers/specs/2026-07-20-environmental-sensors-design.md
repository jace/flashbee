# Environmental Sensors — Year-Round Utility (Phase G)

**Date:** 2026-07-20
**Status:** DRAFT — capstone. Gives the device daily off-season value so it
earns desk space when there's no lightning. Feature-flagged per sensor.
**Depends on:** Phase C (ADS1115 for analog sensors) for the analog options; the
I²C options need only the existing bus.

## Goal

Lightning is seasonal; without daily utility this device lives in a drawer.
Add **weather + air-quality sensing** that (a) is genuinely useful year-round,
and (b) **reinforces the lightning/weather identity** — barometric pressure
trends *precede* storms, so the environmental data and the detector tell one
story. Station mode (USB, desk) runs sensors continuously; portable trips read
them on a slow cadence.

## Sensor prioritisation (the core question)

Ranked by utility-per-cost (space, power, bus, price), given a handheld with a
shared I²C bus and **two spare ADS1115 analog channels** (AIN2/AIN3 from Phase C):

### Tier 1 — the anchor (do this first)
- **BME280** (I²C, 0x76/0x77): **temperature + humidity + barometric pressure**
  in one tiny µA-class chip. Pressure is directly storm-relevant (a rapid drop =
  weather incoming), and T/RH/P is the weather-station core. This single part
  justifies the whole phase. *Not* the BMP280 (no humidity); *maybe* the BME680
  if you want a VOC gas channel in the same package.

### Tier 2 — high value, pick per use
- **CO₂ — Sensirion SCD41** (I²C, 0x62): the highest *daily-engagement* metric
  for a desk station — people check CO₂ to know when to ventilate. Cost: a few
  mA average + larger footprint + price → **justified in station/USB mode**, a
  poor fit for battery. Needs ASC/manual calibration.
- **UV — LTR390** (I²C, 0x53): UV index **and** ambient light. Outdoor/portable
  utility (sun exposure), on-theme, low power, and the ambient-light channel can
  **auto-dim the backlight** (a real UX bonus). Reads ~0 indoors, so it's a
  portable-mode sensor.

### Tier 3 — situational
- **VOC air-quality — SGP40** (I²C, 0x59): small, low-power air-quality *index*.
  Cheaper/smaller than CO₂ but the VOC index is less intuitive than ppm.
- **Analog rain sensor** (ADS1115 AIN2): thematically perfect for a storm device,
  but resistive boards corrode and need exposure — marginal in a sealed handheld.

### Skip / relegate
- **DHT11/DHT22:** strictly worse than the BME280 (slower, less accurate, no
  pressure) **and** it's a digital 1-wire part — it can't use the ADS1115 analog
  channels and needs a GPIO we don't have. No reason to include it.
- **PM2.5 (SPS30/PMS5003/SEN5x):** genuinely useful (smoke, pollution) but
  **fan-based** — physically large and ~80 mA when sampling. Doesn't fit the
  handheld; offer only as an **external, station-only** add over the I²C header.

### The one you might've missed (creative, on-theme, but hard)
- **Microphone for flash-to-bang ranging:** time the *thunder* after a detected
  strike to get an **independent acoustic distance** that cross-checks the
  AS3935's EM estimate — the automated "count the seconds" trick, unique to a
  device that already knows the flash time. Caveat: audio needs fast sampling
  (I²S/ADC), so it's **not ADS1115-compatible** (860 SPS is far too slow), and
  thunder is noisy/short-range (<~15 km). A stretch-within-a-stretch, but the
  most *thematically* interesting option.

## Interface allocation

| Interface | Sensors |
|-----------|---------|
| Shared I²C (D4/D5) | BME280, SCD41, LTR390, SGP40 — distinct addresses, no clash with 0x03/0x2E/0x48/0x51 |
| ADS1115 analog (AIN2/AIN3) | analog UV (GUVA-S12SD), rain, or an analog gas cell |

## Power & mode gating (ties Phase B + the battery-cutoff switch)

- **Station (USB):** all sensors continuous. This is where CO₂/heavier sensors
  live. Crucially, the **battery-cutoff slide switch** lets the unit run on USB
  **without holding the Li-ion at 100 % float** (which degrades it over months) —
  so year-round desk operation doesn't cook the cell. Flip the switch on + top up
  only before a field trip. Phase B's power-source logic already reads this as a
  no-discharge / mains state.
- **Portable (battery):** read on a slow cadence (e.g. 30–60 s), keep the power
  hogs (CO₂) off, let the CPU sleep between reads.

## Telemetry & UI

- A **sensor screen** (swipe): T/RH/P, plus whatever's fitted (CO₂/UV/AQ), with
  the pressure *trend* arrow (storm hint).
- Publish readings over **MQTT** (Phase A) and **BTHome** (Phase D) — BTHome has
  native objects for temperature/humidity/pressure/CO₂/illuminance/PM, so a
  Home-Assistant station gets a full environmental sensor for free.

## Feature flags

Per-sensor (`HW_BME280`, `HW_SCD41`, `HW_LTR390`, `HW_SGP40`, `HW_RAIN_ANALOG`, …)
so each build fits its hardware. `HW_BME280` is the expected default once fitted.

## Risks & open questions

1. **Self-heating — the big one.** A T/RH sensor next to the ESP32, the display
   backlight, and the regulator will read **several °C high**. Mount the BME280
   away from heat (edge of the board / on a short pigtail), and/or apply a
   modeled offset. Humidity is derived from temperature, so this skews RH too.
   Real limiter on absolute accuracy in a compact handheld.
2. **CO₂/PM power & size** vs the handheld — station-only, ideally external.
3. **Calibration/drift:** SCD41 needs ASC or forced calibration; SGP40 VOC is a
   relative index; document expectations.
4. **I²C bus loading** — more devices + longer wiring vs AS3935 timing.
5. **Analog sensor ratiometry** on the ADS1115 (reference/PGA) if used.

## Acceptance criteria (when buildable)

1. `HW_BME280`: T/RH/P on the sensor screen and in MQTT/BTHome; pressure-trend
   arrow tracks a real pressure change; documented self-heating offset applied.
2. Each additional fitted sensor appears on-screen and in telemetry behind its
   flag; unfitted sensors compile out cleanly.
3. Station runs sensors continuously on USB with the battery switch off (no float
   charging); portable reads on the slow cadence and still sleeps.
4. No regression to detection, profiles, or UI when sensors are disabled.
