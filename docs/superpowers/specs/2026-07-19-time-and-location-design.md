# Time & Location Acquisition — Design (Phase E)

**Date:** 2026-07-19
**Status:** DRAFT — exploratory. Enables SD-log timestamps and strike geolocation.
Feature-flagged (GNSS is optional hardware).

## Goal

Give the device **real wall-clock time** (for SD-log timestamps, Phase C) and,
when a strike is reported, an **optional location fix** — using whatever source
is available for the way the unit is deployed, from multiple fallbacks, without
mandatory user config. A **battery-backed RTC** is the persistent hub; every
source's job is to *set it*, and it then serves the logger. Two RTC candidates:
the Round Display's **PCF8563**, or — better for this build — the **GNSS
module's own battery-backed RTC** (see below), since the bench PCF8563 can't be
backed with the cell type it wants.

## Non-goals

- Sub-second/PPS time discipline. RTC ±seconds is fine for strike logging.
- Continuous positioning / tracking. Location is one-shot on demand.
- A UART GNSS wiring path — **no UART pins are free** (D6=backlight, D7=touch),
  so GNSS must be **I²C**.

## Background

- **RTC persistence.** The PCF8563 keeps time only while powered unless backed,
  and this bench unit can't back it (no matching cell). **The L89HA GNSS module,
  however, carries its own RTC + backup battery** (kept alive to retain
  time/ephemeris for warm starts) — so it can be the persistent timekeeper *and*
  make the PCF8563 optional. The module also exposes **both UART and I²C
  headers**, so the I²C-GNSS path is confirmed viable.
- **Pin budget is saturated** (see prior specs), so GNSS rides the shared I²C
  bus (D4/D5) alongside AS3935 (0x03), touch (0x2E), RTC (0x51), and any ADS1115
  (0x48). No spare GPIO for a GNSS power-enable line — see the power section.
- Time and location are **different power profiles:** time is a one-shot at boot;
  location is a rare on-strike event. GNSS is power-hungry, so it stays **off**
  except for those two moments.

## Time acquisition

The RTC is set from the best available source; priority is **context/power-aware**:

1. **RTC already valid** → use it, acquire nothing. (Plausibility check: year ≥
   2024 and the RTC's own "voltage-low/oscillator-stopped" flag clear.)
2. **NTP over WiFi** (`FEATURE_NTP`, when WiFi associated — the Station case):
   - Prefer the **DHCP-provided NTP server** (option 42) if the lease offered one.
   - Else a **configurable** server (`ntpserver <host>` over USB CLI), default
     `pool.ntp.org`.
   - Cheapest when WiFi is already up; no extra hardware/power.
3. **GNSS module RTC / time** (`HW_GNSS`, when no WiFi — the Portable case). The
   module's battery-backed RTC is this build's **persistent time store** (in
   place of an unbacked PCF8563), so ordinarily boot #1 acquires and every later
   boot reads the module's retained time. Briefly power the module and:
   - **Best case:** read its **backup-RTC time directly** — no satellite fix
     needed, so it works indoors. (Whether the L89HA reports RTC time before a
     fix — e.g. NMEA time field populated with position status `V` — is the key
     verify item; MediaTek modules often do.)
   - **Else:** wait for a quick satellite time-sync (faster than a position fix),
     which needs sky view.
   Then set the working clock and **power the module back down**.
4. **BLE time push** (`FEATURE_BLE_TIME`): accept time from a connected central
   via the standard **Current Time Service (CTS)** or a future companion app.
   Note: **BTHome (Phase D) is broadcast-only and cannot receive time** — this
   needs a GATT connection, so it's a separate capability from the beacon.
5. **USB manual** (always available): `settime <epoch|ISO8601>` sets the RTC
   directly. Last resort and the bench/dev path.

Re-sync cadence: re-acquire (NTP or GNSS-time) opportunistically to correct RTC
drift — e.g. daily, or on WiFi (re)connect. Store/serve time in **UTC**; format
locally only for display.

## Location acquisition (on strike report)

Only fetched when a strike is logged/reported, to bound GNSS power:

1. **GNSS fix** (`HW_GNSS`): power up on the strike, obtain a position fix,
   attach lat/lon (and fix quality) to the log row/report, power down.
   - **TTFF caveat:** a cold start can take 30 s+; a handheld barely moves in
     that time, so "position shortly after the strike" is acceptable for a
     storm locator. Option: keep GNSS warm during an *active* storm window
     (recent close strikes) to cut latency, trading power — a tunable.
   - **AGPS assist** (`FEATURE_AGPS`, if WiFi + GNSS): fetch ephemeris/assistance
     over WiFi to shorten TTFF.
2. **Network location** (no GNSS, WiFi present): a **geolocation API** — WiFi-AP
   scan → positioning service, or coarse IP-geolocation — gives an approximate
   location without GNSS. Requires WiFi + a provider (API key, `FEATURE_NETLOC`);
   accuracy is coarse (note it in the log).
3. **None**: log the strike without location.

## GNSS power management (the crux)

GNSS is the power hog; the whole design keeps it off except boot-time (time) and
on-strike (location). **But power-gating needs a control line, and no GPIO is
free.** Options for the spec to resolve:
- **Software standby over I²C** — command the module into backup/standby between
  uses (best if the L89HA supports it). No GPIO needed.
- **Power-enable via an I²C GPIO expander** (or the ADS1115 variant's spare pins,
  Phase C) — a hardware control line without a XIAO GPIO.
- **Accept always-on** — simplest, but defeats the portable power goal; only for
  mains/Station builds.

## Feature flags

- `HW_GNSS` — I²C GNSS present (time-at-boot + location-on-strike).
- `FEATURE_NTP` — NTP sync (needs WiFi); DHCP opt-42 aware, configurable server.
- `FEATURE_BLE_TIME` — accept CTS/companion-app time (needs a BLE GATT link).
- `FEATURE_AGPS` / `FEATURE_NETLOC` — WiFi-assisted fix / network geolocation.
- CLI always: `settime`, `ntpserver`.

## Interaction with other specs

- **SD logging (Phase C)** is the consumer — timestamps + optional lat/lon per row.
- **Power-source/profiles (Phase B)** picks the time source by deployment:
  Station/WiFi → NTP; Portable/no-WiFi → GNSS one-shot. GNSS power-gating shares
  the portable power concern.
- **BLE (Phase D)** can *push* time only via a GATT/CTS connection, not BTHome;
  and a companion app is the natural home for `FEATURE_BLE_TIME`.
- The **ADS1115/expanded-I/O variant (Phase C)** may supply the GNSS power-enable
  line its spare channels/expander can drive.

## Risks & open questions

1. ~~L89HA I²C support~~ **Resolved** — the module has both UART and I²C headers.
   The new key verify item is **whether it reports its backup-RTC time *before* a
   satellite fix** (so cold-boot indoors still gets time). Test: power it, no sky
   view, check if the NMEA time field is populated (status `V`) or a proprietary
   RTC-time query works. If time only comes with a fix, indoor cold boots fall
   back to NTP/USB.
2. **GNSS I²C address** vs the existing bus (0x03/0x2E/0x48/0x51) — confirm no
   clash; u-blox DDC defaults 0x42.
3. **GNSS power-gating without a spare GPIO** (see power section) — the other
   make-or-break item.
4. **RTC choice** — this build uses the **GNSS module's battery-backed RTC** as
   the timekeeper (the PCF8563 can't be backed here). Depends on #1 (reading RTC
   time without a fix) and on the module's backup battery being fitted/charged.
   The PCF8563 stays a fallback if ever backed.
5. **RTC drift** and re-sync cadence.
6. **AGPS/geolocation provider** — which service, API key handling, ToS, accuracy.
7. TTFF vs the momentary strike — how stale a fix is acceptable; warm-window policy.

## Acceptance criteria (when buildable)

1. RTC-valid path: boot with a set RTC → no acquisition, logger timestamps are
   correct.
2. `FEATURE_NTP` + WiFi: RTC sets from NTP within a few seconds of associate;
   honors DHCP opt-42 when offered, else the configured/default server.
3. `HW_GNSS`, no WiFi: RTC sets from GNSS time at boot, then the module returns to
   standby (verified draw drop).
4. On a strike with `HW_GNSS`: a lat/lon is attached to the log row; module powers
   down afterward.
5. `settime`/`ntpserver` CLI set and persist (RTC / NVS).
6. Everything degrades gracefully: no source → UTC-unknown logs timestamped from
   uptime, clearly flagged, never a crash.
