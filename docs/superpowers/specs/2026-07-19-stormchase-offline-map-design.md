# Storm-Chase Offline Map & GPS Track — Design (Phase F)

**Date:** 2026-07-19
**Status:** DRAFT — stretch goal, the most hardware-intensive yet. Feature-flagged.
**Depends on:** Phase C (SD storage) and Phase E (GNSS position/time). A
STORMCHASE-profile feature.

## Goal

In storm-chase mode, log a GPS breadcrumb **track** and render an **offline
OpenStreetMap** on the touch display, showing **where the unit was when each
strike was detected** — pan and zoom with touch. All map data lives on the SD
card; no network needed in the field.

## Non-goals

- Routing / navigation / search. This is situational awareness, not a satnav.
- Vector maps or live tile download in the field (offline raster tiles only).
- Smooth 60 fps panning. The target is *usable* map interaction on a 240×240
  round display driven by a single-core MCU over a shared SPI bus (see
  Performance).

## Background & dependencies

- **Position/track** come from Phase E's GNSS. Storm-chase differs from Phase E's
  one-shot model: here GNSS runs **continuously** for tracking (the unit is
  vehicle/mains powered, so the power constraint relaxes).
- **Tiles + track** live on the SD card (Phase C). SD and the LCD **share the SPI
  bus** — the central performance constraint (below).
- Gated to the **STORMCHASE** profile; irrelevant/off in Station/Portable.

## Architecture

### Tile storage & format

- Standard **slippy-map XYZ raster tiles**, 256×256, laid out on SD as
  `/tiles/{z}/{x}/{y}` (Web Mercator, EPSG:3857).
- **Format: pre-converted RGB565** (`.565`, 256×256×2 = 128 KB/tile), *not* PNG.
  Rationale: the MCU can **blit RGB565 with zero decode**, whereas PNG decode on
  the C3 is ~100–500 ms/tile — untenable for 4 tiles/redraw. Storage is the
  tradeoff (SD has the room); a **desktop prep tool** converts a chosen
  bounding-box × zoom-range of OSM tiles to `.565` and copies them over.
- **OSM tile policy:** bulk-pulling `tile.openstreetmap.org` violates their usage
  policy — the prep tool must use a permitted/self-hosted/self-rendered source.

### Coordinate & tile math

Standard Web-Mercator slippy math: `(lat, lon, z) → (tile_x, tile_y)` +
sub-tile pixel offset for the viewport centre; inverse for touch→coordinate.
Small, well-known, pure integer/float.

### Rendering pipeline (RAM-aware)

The key trick keeps RAM sane on the C3: **stream tiles straight into the existing
240×240 sprite, don't buffer whole tiles.**

1. Compute the tiles overlapping the viewport (up to 3×3 around centre).
2. For each, read from SD and **blit only the visible pixels** into the sprite
   framebuffer (115 KB, already used by the UI) — a few-KB row buffer, not a full
   128 KB tile in RAM.
3. Overlay the **track polyline**, **strike markers** (lightning icon at each
   strike's lat/lon), and a **centre/position crosshair**.
4. Apply the **circular clip** (240×240 round display; tile corners fall outside).
5. Push the sprite to the LCD once.

Per redraw ≈ (read the visible parts of ≤9 tiles over SPI) + (one sprite push).
See Performance for the number.

### Interaction (single-touch)

- **Pan:** drag; redraw on drag-end (not continuously — see Performance).
- **Zoom:** on-screen `+`/`−` buttons and/or **double-tap to zoom in** (the CHSC6X
  is single-touch, so **no pinch**). Zoom snaps to integer tile zoom levels
  present on the SD.
- **Markers:** tap a strike marker → centre + show its time/distance/energy;
  a "last strike" shortcut recentres on the most recent.
- Controls as overlays near the bottom chord (round display clips corners).

### GPS track logging

- Breadcrumb to SD as **GPX** (interop) or CSV: periodic `(ts, lat, lon)` plus a
  point/waypoint per strike (`ts, lat, lon, dist_km, energy`). Timestamps from
  Phase E. Daily/rotating files.

## Performance & memory (the honest part)

This is the crux, and it argues for specific choices:

- **RAM:** the 115 KB sprite dominates. Streaming tiles (above) avoids holding
  128 KB tiles, so the incremental cost is small buffers + track/marker arrays.
  Feasible on the **C3 only with WiFi off** (BLE-only/offline frees the WiFi
  heap); **comfortable on the C6** (512 KB). **Recommend the C6** for this
  feature.
- **SPI contention:** SD reads and the LCD push share one bus, so a redraw
  serializes them. Reading the visible parts of ~4–9 RGB565 tiles is on the order
  of a few hundred KB over SPI (~0.3–0.8 s), plus the sprite push. So expect a
  **redraw on the order of ~0.5–1 s** → **pan/zoom redraw on gesture-end, not
  live-drag.** This is the realistic UX; set expectations accordingly.
- **No PNG decode** (chosen above) is what makes even that possible.

## Phasing (de-risk)

1. **v1 — static strike-context map.** On a strike (or via a "map" screen), render
   the area around that strike with the recent track and markers; recenter
   buttons; **no live pan/zoom**. Proves tiles + coordinate math + rendering +
   SPI budget with a fixed frame.
2. **v2 — interactive pan/zoom** on top of v1 once the redraw budget is measured.

## Feature flags

- `FEATURE_MAP` (implies `HW_SD_LOG` + `HW_GNSS`; **recommends C6**).
- `MAP_TILE_ROOT`, default `/tiles`.
- `FEATURE_MAP_INTERACTIVE` (v2 pan/zoom; v1 static without it).

## Risks & open questions

1. **C3 RAM headroom** with sprite + SD + (BLE?) — needs measurement; C6 is the
   safe target. (Can't measure now — build toolchain unavailable.)
2. **SPI redraw latency** — confirm the ~0.5–1 s estimate on hardware; it sets the
   whole interaction model.
3. **OSM tile sourcing/policy** and the desktop prep tool (bbox × zoom → `.565`).
4. **Storage sizing** — region × zoom levels in 128 KB/tile; the prep tool should
   estimate before copying.
5. **Circular display** clipping of square tiles + control placement.
6. **Continuous GNSS in storm-chase** vs Phase E's power-gating — different mode,
   confirm the module/power path supports always-on here.
7. **Track file growth** and flush cadence vs SD wear.

## Acceptance criteria (when buildable, C6 recommended)

1. Prep tool produces `/tiles/{z}/{x}/{y}.565` for a bbox × zoom range; device
   lists/loads them.
2. v1: on a strike, the display shows the surrounding OSM map with the recent
   track and a lightning marker at the strike's location, correctly georeferenced
   (crosshair matches known coordinates).
3. Track logs to GPX/CSV with per-strike waypoints, timestamped from Phase E.
4. v2: drag pans and `+`/`−`/double-tap zooms, redrawing within the measured
   budget, staying within RAM (no OOM) on the C6.
5. Runs only in STORMCHASE; leaves Station/Portable behavior untouched.
