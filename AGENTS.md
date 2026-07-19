# AGENTS.md

Guidance for AI coding agents working on this repository. Read this before
building, flashing, or changing firmware.

## What this is

Flash Bee — a handheld AS3935 lightning detector. Single-file-ish Arduino
firmware for a **Seeed XIAO ESP32-C3/C6** driving a **Seeed Round Display
v1.1** (GC9A01, 240×240, capacitive touch) and an **AS3935** lightning
sensor over I²C.

This is a personal fork of `haklein/flashbee` (remote `upstream`). It
diverges to use a **DFRobot Gravity SEN0290** AS3935 module instead of the
Seeed Grove sensor the upstream assumes, plus mechanical/case changes. See
the "Alternative sensor" section of `README.md`.

## Layout

```
platformio.ini      board envs, libs, build_flags (BOARD_SCREEN_COMBO=501)
src/main.ino        core firmware: AS3935 driver, UI, power mgmt, tune
src/cli.{h,cpp}     serial command parser (the real control surface)
src/settings.{h,cpp} NVS-backed config (Preferences)
src/profiles.{h,cpp} operating profiles: auto/station/portable/stormchase
src/net/            headless networking (all configured via serial CLI):
  wifi.*  mqtt.*  ota.*  ha_discovery.*  remote_log.*
docs/superpowers/   design specs & plans (remote-ops, operating-profiles)
tools/bee_monitor.py
```

The AS3935 driver is **register-level over I²C at address `0x03`** — no
vendor library — so it is hardware-agnostic across AS3935 modules. Register
map and datasheet section refs are at the top of `main.ino`.

## Build & flash

Requires PlatformIO Core. Two envs; pick the board you have:

```bash
pio run -e seeed_xiao_esp32c3               # compile (C3)
pio run -e seeed_xiao_esp32c3 -t upload --upload-port /dev/cu.usbmodemXXXX
pio run -e seeed_xiao_esp32c6               # C6 (via pioarduino platform)
```

**Gotcha — `intelhex` / esptool:** if a build fails at the `bootloader.bin`
step with `ModuleNotFoundError: No module named 'intelhex'`, PlatformIO is
running esptool under an interpreter that lacks it (common when `pio` is a
Homebrew install, separate from `~/.platformio/penv`). Find the interpreter
with `pio system info | grep "Python Executable"` and
`<that-python> -m pip install intelhex`. Installing into `penv` does nothing
if Homebrew's Python is the one in use.

## Driving the device over serial (how we test)

There is no unit-test suite; verification is done live over the USB serial
CLI. Key facts:

- **Opening the USB-CDC port resets the ESP32-C3** and re-enumerates USB, so
  each connection starts from boot. Set DTR/RTS false on open to avoid extra
  reset weirdness.
- **Boot has a ~5 s antenna-tune window** (`pollForTuneCmd`) that swallows
  input while it watches for `tune`. Wait it out (~9 s) before sending other
  commands, or you'll lose them.
- Prefer **scripted, one-shot serial** (open → wait for boot → send command →
  capture reply → close) over an interactive monitor. A helper pattern:
  open at 115200, drain boot output, then for each command write `cmd + "\n"`
  and read for ~1.5 s. The CLI reader dispatches on `\n` (`\r` ignored).

Useful CLI commands for diagnosis:
- `scan` — I²C bus scan (added in this fork). Confirms the AS3935 address.
- `stat` — dump AS3935 registers + live settings.
- `checkint` — route LCO to the INT pin and count edges; validates the
  IRQ→D2 wire and antenna resonance **without** touching NVS.
- `tune` — full `TUN_CAP` sweep (boot window only); persists best to NVS.
- `nf/wd/sr/mnl/mask/tuncap/afe/wdt/pin`, `profile`, `simstrike N`,
  `wifi/mqtt/ota_pw/ha_disc`, `save`, `reset`, `id`.

## Hardware conventions & gotchas

- **Pins use XIAO silkscreen labels** (`D2`, `D4`, `D5`, `D6`, …). These map
  to different GPIOs on C3 vs C6 but resolve per-variant via the Arduino
  core. `SDA=D4`, `SCL=D5`, AS3935 `INT`→`D2`, backlight `D6`, battery ADC
  `A0`, touch INT `D7`.
- **Antenna `TUN_CAP` is per-physical-board.** Never reuse a tune value
  across boards; re-run `tune`. Verified on this fork's DFRobot board:
  `TUN_CAP=10` (~3905 Hz). Upstream's Grove sample landed elsewhere.
- **DIP-switch labels are counterintuitive on this build.** The DFRobot
  address DIP reads `0x03` with **both switches OFF** (factory default) —
  do not move them; verify with `scan`. Historically the Round Display KE
  switch caused similar confusion — validate with observed behavior, not the
  silkscreen.
- **`noiseFault` gate** (`main.ino`, `keepOn = noiseFault`): when the AS3935
  noise floor maxes out (electrically noisy bench), the firmware keeps the
  screen on showing `ENV TOO NOISY` and treats noise strikes as activity.
  This masks the normal idle backlight-off. A noisy breadboard also produces
  **false strikes** (spurious `INT_L`) that fire the SHELTER alert — expected
  off-bench, reduced by a proper tune + shielded enclosure.
- Bus scan will show `0x51` (PCF8563 RTC on the Round Display) — benign. The
  touch controller (`0x2E`, CHSC6X) is INT-driven and does **not** ACK a
  passive scan; confirm touch via live `[touch]` log lines instead.

## Networking

WiFi/MQTT/OTA/Home-Assistant are fully implemented but **headless** — set
over serial, stored in NVS, no touch-UI screen. Device advertises mDNS as
`flashbee-<id>.local` where `<id>` = last 3 MAC bytes (`settings::deviceId`).
The OTA env in `platformio.ini` hardcodes a hostname — update it to your
board's `flashbee-<id>.local` before wireless OTA.

## Development workflow (docs/superpowers)

Non-trivial features follow a **spec → plan → implement** flow; the artifacts
live under `docs/superpowers/`:

- **`specs/*`** — approved design specs. **Authoritative** for topic/JSON
  conventions, knob ranges, and **acceptance criteria**. They're grounded in
  the AS3935 datasheet *and* dated field experiments (e.g. the 2026-05-27
  false-positive storm that motivated the Station profile's
  `MIN_NUM_LIGHTNING`). **Read the relevant spec before changing filters,
  profiles, or the net control surface** — the knob values encode hard-won
  lessons, not arbitrary defaults.
- **`plans/*`** — task-by-task implementation plans that *reference* the spec
  (they don't restate it). Steps use `- [ ]` checkboxes grouped into
  dependency-ordered "waves"; each task names the **observable behavior to
  confirm before committing**. Per each plan's header, work them with the
  `superpowers:subagent-driven-development` (preferred) or
  `superpowers:executing-plans` sub-skill.

**Verification is hardware-in-the-loop** — there is no native test harness.
For each task/wave: build the env(s), flash the board, and confirm the plan's
stated observable behavior over the serial CLI and/or `mosquitto_sub`/`_pub`
*before* committing. Commit per verified unit, not in one big drop.

**Running records:**
- `progress.md` — dated engineering journal; append a short entry when a
  wave/feature lands (matches the existing `progress:` commits).
- `critical-issues.md` — the datasheet-vs-firmware safety review log.

## Working style

- Match the surrounding code: named register symbols (no magic `0x0x`),
  existing comment density, XIAO pin macros overridable via `build_flags`.
- Datasheet-correctness matters here (see README "Safety-critical fixes").
  Cite AS3935 datasheet rev 1.07 §8.10–8.11 when touching the driver.
- Keep `upstream`-mergeable fixes as their own commits (e.g. the MQTT
  flood fix) so they can be offered back to `haklein/flashbee`.
