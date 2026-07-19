# Power-Source Profile Gating — Design Spec (Phase B)

**Date:** 2026-07-19
**Status:** approved 2026-07-19, ready for implementation plan (battery-present
validation complete; remaining defaults finalized in the plan)
**Scope:** Phase B — make AUTO profile selection account for the device's
actual power state, so a battery/handheld unit is not misclassified as a
fixed Station. Depends on Phase A
([`2026-05-27-operating-profiles-design.md`](2026-05-27-operating-profiles-design.md)).

## Goal

Phase A's AUTO resolves **Station when WiFi is associated, Portable
otherwise**, using WiFi as a proxy for "fixed install." That proxy misfires
for a battery unit that happens to reach WiFi: it selects Station
(trustworthy, `MNL=1`) and skips the two-stage personal-safety alert and
power saving. This project keeps the **portable use case** (the round display
is wasted otherwise), so AUTO must detect when the device is actually running
on a **discharging battery** and force **Portable**.

This is a **one-sided refinement layered on Phase A's AUTO**, not a
replacement — it can only *pull toward Portable*, and defers to the existing
WiFi heuristic otherwise.

| Power | WiFi | Phase A | Phase B (this spec) |
|-------|------|---------|---------------------|
| Mains/USB (no cell) | yes | Station | Station |
| Mains/USB (no cell) | no  | **Portable ✗** | Station† |
| Battery, discharging | yes | **Station ✗** | **Portable ✓** (VBAT rule) |
| Battery, discharging | no  | Portable | Portable |
| Battery, full/charging (>threshold) | any | per WiFi | per WiFi (ambiguous, see Limits) |

† still resolved via the WiFi heuristic; a no-WiFi mains station reads Portable
unless manually set. Out of scope to fix here (needs a power-source pin we
don't have — see Background).

## Non-goals

- A hardware VBUS-sense pin. The pin budget is saturated (see Background);
  adding one costs SD or the AS3935 INT. Rejected in favor of the pin-free
  VBAT rule.
- State-of-charge / fuel-gauge accuracy. VBAT is used only as a coarse
  above/below-threshold signal.
- Power management while on mains (assumed unlimited — matches remote-ops).
- Changes to STORMCHASE (stays manual-only, auto-restores safe preset on exit).
- SD-card support itself (this spec merely avoids blocking it).

## Background — hardware investigation (2026-07-19, XIAO ESP32-C3 + Round Display v1.1 + DFRobot AS3935)

Measured on the bench (via the `bat` serial diagnostic added during this
investigation):

- **Battery-absence is invisible by voltage.** With no cell, the ETA4054
  charger holds the VBAT node at its **~4.12 V float** (60 s trace:
  min 4026 / mean 4122 / max 4202 mV, spread 176 mV). It reads as a *full
  battery* (`batteryMv≈4088`, "100 %"). Absolute-voltage and ripple detection
  are therefore **both ruled out** — a phantom node is indistinguishable from
  a full cell.
- **But the floor is firm:** a battery-less station never dropped below
  **4026 mV** over 60 s under WiFi-TX load. So **VBAT below ~4 V can only mean
  a real battery is discharging** — a station physically cannot produce it.
  This one-sided fact is the whole basis of the rule below.
- **Pin budget is saturated.** The display consumes D0–D10; the AS3935 INT
  already borrows D2 (the SD chip-select). SD support and the INT wire already
  contend, so there is no free GPIO for a VBUS sense without sacrificing SD or
  interrupt-driven detection + antenna auto-tune. Hence a **pin-free** signal.
- **Charger:** ETA4054; its `/CHG` status drives only the red LED (not routed
  to a GPIO) and de-asserts at charge-complete, so it is not a usable signal.
- **Battery-present measured (LiPo):** on USB (charging) VBAT read 4.19 V, but
  dropped to **3.90 V (≈55 % SoC) the instant USB was removed** — surface
  charge dissipating. So the **charging-state voltage overstates SoC and must
  be ignored**; only battery-only (resting/loaded) VBAT is meaningful. At
  3.90 V the reading jittered 3.88–3.91 V — *straddling* a 3.9 V threshold, and
  with jitter comparable to the no-battery phantom. Two consequences:
  (a) a single threshold needs **hysteresis**, not just a time-debounce,
  because a flat-curve LiPo lingers in the 3.7–3.9 V band; (b) the
  ripple/stability signal is **rejected** — battery-only jitter ≈ phantom
  jitter, so impedance is not a usable discriminator.

### Power switch (SW1) — orthogonal to detection

Per the v1.1 schematic, the display's slide switch **SW1 gates `VSY5 → DC-DC`,
downstream of the A0 sense node** — it does not sit between the battery and
VBAT/A0. So A0 reads VBAT regardless of SW1, and SW1 can only open a series
path, never pull VBAT low. With USB present the reading stays charger-held and
high (above threshold → defers to WiFi); on battery with no USB, SW1-off just
powers the device down. **SW1 cannot produce a false Portable** and needs no
special handling.

## Architecture

### Signal — reuse the existing non-blocking battery read

Detection **must not** sample synchronously. (Lesson from the investigation:
a 60 s blocking `bat` sample froze the UI — the C3 is single-core, so any
synchronous sample stalls `loop()`, the display, WiFi, and sensor servicing.)
Instead, the profile logic reads the already-maintained `batteryMv`, which
`updateBattery()` refreshes every `BAT_READ_MS` (2 s) from an 8-sample
average inside the normal loop. No new sampling in the profile path.

Requires the **KE switch ON** (A0 → battery divider) — already a firmware
requirement for the battery gauge. If A0 is implausible (`batteryMv==0`,
KE off / no divider), the VBAT rule is inert and AUTO falls back to WiFi.

### AUTO resolution rule

```
resolveAuto():          # hysteresis band = [lo, lo + VBAT_HYST_MV]
  if batteryMv == 0:                       # KE off / no divider
      -> Phase A WiFi heuristic
  if batteryMv < vbat_portable_mv:         # below lo edge (debounced)
      latched = Portable                   # discharging cell; a station can't be here
  elif batteryMv > vbat_portable_mv + VBAT_HYST_MV:   # above hi edge
      latched = WiFi_heuristic()           # Station if associated, else Portable
  # inside the deadband: hold `latched` (no flap)
  -> latched
```

- The threshold is a **configuration option**, not a hardcoded constant — it
  is chemistry-dependent (see below). NVS-backed setting `vbat_portable_mv`,
  runtime-settable via a `vbatlo <mv>` CLI command (and the MQTT `cmd` topic,
  per remote-ops), published in the `state` JSON, with a build-time default
  `-DVBAT_PORTABLE_MV` (default **3900**, Li-ion/LiPo). Range-check on set
  (e.g. 2500–4100 mV).
- **Hysteresis (required, not optional).** Measured: a mid-charge LiPo rests
  right at ~3.90 V and jitters ±15 mV across a 3.9 V line, and its flat curve
  lingers in the 3.7–3.9 V band. A bare threshold would flap. Use a deadband
  `VBAT_HYST_MV` (default **100 mV**): drop to Portable below `lo`, only return
  to the WiFi heuristic above `lo + VBAT_HYST_MV`, hold last decision inside
  the band.
- **Debounce:** on top of hysteresis, require an edge crossing to hold across
  ≥3 consecutive `updateBattery()` cycles (~6 s), and keep Phase A's 30 s
  post-switch debounce, so a transient dip under a WiFi-TX spike can't switch
  the profile.
- Boot transient: keep Phase A's 60 s guard (battery reading settles; charger
  state stabilizes) resolving to Portable (fail-safe) until valid.
- WiFi association no longer *selects* on its own in the low-VBAT case; it
  still governs connectivity (MQTT/HA/OTA) independently and still decides the
  ambiguous ≥-threshold case.

### Cell chemistry (why the threshold is configurable)

The one-sided rule assumes the charger *floats a topped-up cell above the
threshold*, so only genuine discharge crosses it. That float voltage — and the
discharge curve — are chemistry-specific:

| Chemistry | Full / float | Discharge plateau | Suggested `vbat_portable_mv` |
|-----------|-------------|-------------------|------------------------------|
| Li-ion / LiPo (this board) | ~4.2 / ~4.12 V | ~3.5–3.9 V | **3900** (default) |
| LiFePO₄ (LFP) | ~3.6 / ~3.4–3.6 V | ~3.2–3.3 V (flat) | ~3000 |

A topped-up **LFP station backup** floats at ~3.4–3.6 V — *below* the 3.9 V
Li-ion default — so without a configurable threshold it would be permanently
misread as Portable. Setting `vbat_portable_mv≈3000` keeps a floating LFP
reading Station and only trips Portable on a deep-outage discharge; this suits
the always-topped station-with-backup case (LFP tolerates float far better
than Li-ion). Note the flat LFP curve makes voltage a *weak* signal for an LFP
**portable** cell (it sits ~3.2 V for most of its capacity), so LFP is best
matched to the station-backup role, not handheld.

**Hardware caveat:** the on-board **ETA4054 is a 4.2 V Li-ion charger** — it
will overcharge and endanger an LFP cell. Actual LFP support requires
different charge hardware (≤3.65 V CC/CV). This config option is
**future-proofing the firmware**, not a claim that this board runs LFP safely.

### Power-management gating (payoff)

- **Portable (VBAT rule fired):** full power-saving stack active
  (backlight-off + light-sleep), plus the two-stage safety alert (Phase A).
- **Station:** Tier-3 light sleep disabled (stay responsive for MQTT/OTA);
  see open decision on the backlight timeout.

## Limitations (documented, accepted)

- **One-sided.** A freshly-charged portable (VBAT > threshold) on WiFi still
  reads Station until its cell drains below ~3.9 V — then it correctly
  fail-safes to Portable. The window that matters (actively discharging) is
  covered; a LiPo spends most of its life < 3.9 V.
- A no-WiFi mains Station still reads Portable via the WiFi fallback
  (unchanged from Phase A). Use a manual `profile station` + save.
- Depends on KE ON and a plausible A0 reading.

## Acceptance criteria

Verified hardware-in-the-loop (`stat`/state JSON + observed behavior). The
battery-present cases require a cell attached:

1. No battery, on USB, WiFi associated: AUTO stays **Station** (VBAT ~4.1 V,
   rule inert); `bat` shows floor ≥ ~4.0 V. No flapping.
2. Battery discharging < 3.9 V, WiFi associated: AUTO resolves **Portable**
   within the debounce window; light-sleep tier becomes active; two-stage
   alert armed. (Was Station under Phase A — the bug fixed.)
3. A cell **parked at the threshold** (~3.90 V, ±15 mV jitter) does **not
   flap** — it latches on first crossing and holds through the deadband. Return
   to the WiFi heuristic requires rising above `lo + VBAT_HYST_MV`. Charging
   voltage (surface charge, e.g. 4.19 V on USB) does not by itself flip it back.
4. Profile detection adds **no** perceptible UI stall (reads `batteryMv`, never
   samples synchronously) — display stays animated throughout.
5. MQTT/HA publish continues in both profiles whenever WiFi is associated.
6. STORMCHASE stays until manually left, regardless of VBAT.

## Open decisions (resolve before planning)

1. **Default threshold `vbat_portable_mv`** — 3900 mV proposed for the Li-ion
   default (126 mV margin); confirm after a battery-present `bat` trace. The
   value is a runtime config option (see Architecture); this decision is only
   the shipped default.
4. **Config surface** — confirm the `vbatlo` CLI name and whether to expose it
   over MQTT/HA `select`/number, or CLI + NVS only.
2. **Station backlight policy** — force always-on, or keep the user's
   SCREEN timeout even on mains? (Light-sleep disabled either way.)
3. **Battery-present validation** — attach a cell and re-run `bat` to confirm
   the discharging signature and finalize the threshold before approval.
