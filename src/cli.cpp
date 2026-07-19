#include "cli.h"
#include <Wire.h>
#include "settings.h"
#include "net/wifi.h"
#include "profiles.h"

// These are defined in main.ino in the global namespace. Declared here
// so cli.cpp can call them without a header churn. strikeCount is `int`
// in main.ino — match it here (extern type mismatch links but reads
// wrong bytes).
extern void runIntPinCheck();
extern void reportBattery(Print& out, uint16_t secs);
extern bool i2cRead(uint8_t reg, uint8_t& v);
extern void setAfeMode(uint8_t gbValue);
extern void simulateStrike(uint8_t distKm);
extern int  strikeCount;
extern bool outdoorMode;
extern uint16_t batteryMv;

namespace cli {

static bool argInt(const String& line, size_t prefixLen, long& out) {
  String tail = line.substring(prefixLen);
  tail.trim();
  if (!tail.length()) return false;
  out = tail.toInt();
  return true;
}

static bool argOnOff(const String& line, size_t prefixLen, bool& out) {
  String tail = line.substring(prefixLen);
  tail.trim();
  if (tail.equalsIgnoreCase("on"))  { out = true;  return true; }
  if (tail.equalsIgnoreCase("off")) { out = false; return true; }
  if (tail.equalsIgnoreCase("in"))  { out = true;  return true; }
  if (tail.equalsIgnoreCase("out")) { out = false; return true; }
  return false;
}

static void cmdStat(Print& out) {
  uint8_t r0=0, r1=0, r2=0, r3=0, r7=0, r8=0;
  i2cRead(0x00, r0); i2cRead(0x01, r1); i2cRead(0x02, r2);
  i2cRead(0x03, r3); i2cRead(0x07, r7); i2cRead(0x08, r8);
  out.printf("[stat] AFE=0x%02X NF_WDG=0x%02X CLSTAT_SREJ=0x%02X "
             "LCO_INT=0x%02X DIST=0x%02X TUN=0x%02X\r\n",
             r0, r1, r2, r3, r7, r8);
  const auto& k = settings::live;
  out.printf("[stat] NF=%u WD=%u SR=%u MNL=%u MASK=%u TUN=%u "
             "WDT=%us AFE=%s PIN=%u strikes=%ld\r\n",
             k.nf, k.wd, k.sr, k.mnl, k.mask ? 1 : 0, k.tuncap,
             k.wdt_sec, outdoorMode ? "OUT" : "IN", k.pin ? 1 : 0,
             (long)strikeCount);
  out.printf("[stat] vbat_lo=%u mV vbat_mv=%u mV profile=%s eff=%s\r\n",
             settings::getVbatPortableMv(), batteryMv,
             profiles::modeName(profiles::mode()),
             profiles::effectiveName(profiles::effective()));
}

// Walk the I2C bus and report which addresses ACK. Used to discover
// where the AS3935 actually sits — the DFRobot SEN0290 selects its
// address (0x01/0x02/0x03) via an ADDR DIP switch whose default
// position is not guaranteed to match the Seeed Grove board's 0x03.
// Note on 0x00: with both DFRobot DIP switches OFF the part lands on
// 0x00, which is the I2C general-call address and can't be probed
// unambiguously here — if the AS3935 doesn't appear at 0x01..0x03,
// flip one DIP switch to move it onto a real address and re-scan.
static void cmdScan(Print& out) {
  out.println(F("[scan] probing I2C 0x01..0x7F ..."));
  uint8_t found = 0;
  for (uint8_t addr = 0x01; addr < 0x78; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      const char* note = "";
      if (addr == 0x01 || addr == 0x02 || addr == 0x03) note = " <- AS3935?";
      else if (addr == 0x2E)                            note = " <- touch (CHSC6X)";
      out.printf("[scan]   0x%02X ACK%s\r\n", addr, note);
      found++;
    }
  }
  out.printf("[scan] done, %u device(s). Firmware talks to AS3935 at 0x03.\r\n",
             found);
}

bool parseAndExec(const String& raw, Print& out) {
  String line = raw; line.trim();
  if (!line.length()) return false;

  // -- AS3935 probes / status --
  if (line.equalsIgnoreCase("checkint") || line.equalsIgnoreCase("i")) {
    runIntPinCheck(); return true;
  }
  if (line.equalsIgnoreCase("stat")) { cmdStat(out); return true; }
  if (line.equalsIgnoreCase("scan")) { cmdScan(out); return true; }
  if (line.equalsIgnoreCase("bat") || line.startsWith("bat ")) {
    long s = 0; argInt(line, 4, s);
    reportBattery(out, (uint16_t)s); return true;
  }
  if (line.equalsIgnoreCase("help")) { printHelp(out); return true; }

  // -- chip knobs --
  if (line.equalsIgnoreCase("maskoff")) {
    settings::setMask(false);
    out.println(F("[cmd] MASK_DIST=0 — disturbers will now print"));
    return true;
  }
  if (line.equalsIgnoreCase("maskon")) {
    settings::setMask(true);
    out.println(F("[cmd] MASK_DIST=1 — disturbers suppressed"));
    return true;
  }
  long v;
  if (line.startsWith("wd ") || line.startsWith("WD ")) {
    if (argInt(line, 3, v) && v >= 0 && v <= 15) {
      settings::setWd((uint8_t)v);
      out.printf("[cmd] WDTH=%ld\r\n", v); return true;
    }
    out.println(F("[cmd] wd: 0..15")); return true;
  }
  if (line.startsWith("sr ") || line.startsWith("SR ")) {
    if (argInt(line, 3, v) && v >= 0 && v <= 15) {
      settings::setSr((uint8_t)v);
      out.printf("[cmd] SREJ=%ld\r\n", v); return true;
    }
    out.println(F("[cmd] sr: 0..15")); return true;
  }
  if (line.startsWith("nf ")) {
    if (argInt(line, 3, v) && v >= 0 && v <= 7) {
      settings::setNf((uint8_t)v);
      out.printf("[cmd] NF=%ld\r\n", v); return true;
    }
    out.println(F("[cmd] nf: 0..7")); return true;
  }
  if (line.startsWith("mnl ")) {
    if (argInt(line, 4, v) && v >= 0 && v <= 3) {
      settings::setMnl((uint8_t)v);
      out.printf("[cmd] MNL=%ld\r\n", v); return true;
    }
    out.println(F("[cmd] mnl: 0..3 (1/5/9/16 strikes)")); return true;
  }
  if (line.startsWith("afe ")) {
    // setAfeMode() is the existing single source of truth for AFE_GB —
    // it persists via NVS_KEY_AFE and prints "[afe] mode -> ..." itself.
    // Raw register values (datasheet §8.10): 0x24 = INDOOR, 0x1C = OUTDOOR.
    bool on;
    if (argOnOff(line, 4, on)) {
      setAfeMode(on ? 0x24 : 0x1C);
      return true;
    }
    out.println(F("[cmd] afe: in|out")); return true;
  }
  if (line.startsWith("tuncap ")) {
    if (argInt(line, 7, v) && v >= 0 && v <= 15) {
      settings::setTuncap((uint8_t)v);
      out.printf("[cmd] TUNCAP=%ld\r\n", v); return true;
    }
    out.println(F("[cmd] tuncap: 0..15")); return true;
  }
  if (line.startsWith("wdt ")) {
    if (argInt(line, 4, v) && v >= 60 && v <= 3600) {
      settings::setWdtSec((uint16_t)v);
      out.printf("[cmd] WDT=%lds\r\n", v); return true;
    }
    out.println(F("[cmd] wdt: 60..3600 (seconds)")); return true;
  }
  if (line.startsWith("vbatlo ")) {
    if (argInt(line, 7, v)) {
      settings::setVbatPortableMv((uint16_t)v);
      out.printf("[cmd] vbat_lo=%u mV\r\n", settings::getVbatPortableMv());
      return true;
    }
    out.println(F("[cmd] vbatlo: 2500..4100 (mV)")); return true;
  }
  if (line.startsWith("pin ")) {
    bool on;
    if (argOnOff(line, 4, on)) {
      settings::setPin(on);
      out.printf("[cmd] PIN=%s\r\n", on ? "on" : "off"); return true;
    }
    out.println(F("[cmd] pin: on|off")); return true;
  }
  if (line.equalsIgnoreCase("save")) {
    settings::save(); out.println(F("[cmd] saved")); return true;
  }
  if (line.equalsIgnoreCase("reset")) {
    settings::reset();
    out.println(F("[cmd] defaults restored (not yet saved)")); return true;
  }
  if (line.equalsIgnoreCase("id")) {
    out.printf("[id] %s  host=%s.local  ip=%s  rssi=%d  state=%d\r\n",
               settings::deviceId(), netwifi::hostname().c_str(),
               netwifi::ip().c_str(), netwifi::rssi(), (int)netwifi::state());
    return true;
  }
  if (line.equalsIgnoreCase("wifi off")) {
    settings::setWifiSsid("");
    settings::setWifiPw("");
    out.println(F("[cmd] wifi creds cleared — rebooting"));
    delay(200); ESP.restart();
    return true;
  }
  if (line.startsWith("wifi ")) {
    // expected: "wifi SSID PASS"  (PASS may contain spaces — take rest of line)
    String tail = line.substring(5);
    int sp = tail.indexOf(' ');
    if (sp <= 0) { out.println(F("[cmd] wifi <ssid> <pass>")); return true; }
    String ssid = tail.substring(0, sp);
    String pw   = tail.substring(sp + 1);
    ssid.trim(); pw.trim();
    settings::setWifiSsid(ssid);
    settings::setWifiPw(pw);
    out.printf("[cmd] wifi creds saved (ssid=%s) — reconnecting\r\n", ssid.c_str());
    netwifi::applyCreds();
    return true;
  }
  // "off" check must precede the generic "ota_pw " prefix, else `ota_pw off`
  // would be read as a password literally equal to "off".
  if (line.equalsIgnoreCase("ota_pw off")) {
    settings::setOtaPw("");
    out.println(F("[cmd] OTA disabled — reboot to apply")); return true;
  }
  if (line.startsWith("ota_pw ")) {
    String pw = line.substring(7); pw.trim();
    settings::setOtaPw(pw);
    out.printf("[cmd] OTA pw set (%u chars) — reboot to apply\r\n",
               pw.length());
    return true;
  }
  if (line.equalsIgnoreCase("mqtt off")) {
    settings::setMqttHost("");
    out.println(F("[cmd] MQTT disabled — reboot to apply"));
    return true;
  }
  if (line.startsWith("mqtt ")) {
    // mqtt HOST [PORT] [USER] [PASS]
    String tail = line.substring(5); tail.trim();
    int sp = tail.indexOf(' ');
    String host = (sp < 0) ? tail : tail.substring(0, sp);
    String rest = (sp < 0) ? String() : tail.substring(sp + 1);
    String port_s, user, pw;
    if (rest.length()) {
      sp = rest.indexOf(' ');
      port_s = (sp < 0) ? rest : rest.substring(0, sp);
      rest   = (sp < 0) ? String() : rest.substring(sp + 1);
    }
    if (rest.length()) {
      sp = rest.indexOf(' ');
      user = (sp < 0) ? rest : rest.substring(0, sp);
      pw   = (sp < 0) ? String() : rest.substring(sp + 1);
    }
    uint16_t port = port_s.length() ? (uint16_t)port_s.toInt() : 1883;
    settings::setMqttHost(host);
    settings::setMqttPort(port);
    settings::setMqttUser(user);
    settings::setMqttPw(pw);
    out.printf("[cmd] MQTT cfg saved (host=%s port=%u user=%s) — reboot to apply\r\n",
               host.c_str(), port, user.c_str());
    return true;
  }
  if (line.startsWith("ha_disc ")) {
    bool on;
    if (argOnOff(line, 8, on)) {
      settings::setHaDisc(on);
      out.printf("[cmd] ha_disc=%s — reconnect MQTT to publish\r\n", on ? "on" : "off");
      return true;
    }
    out.println(F("[cmd] ha_disc: on|off")); return true;
  }

  if (line.equalsIgnoreCase("profile")) {
    out.printf("[profile] mode=%s effective=%s\r\n",
               profiles::modeName(profiles::mode()),
               profiles::effectiveName(profiles::effective()));
    return true;
  }
  if (line.startsWith("profile ")) {
    profiles::Mode m;
    if (profiles::parseMode(line.substring(8), m)) {
      profiles::setMode(m);
      out.printf("[cmd] profile=%s applied\r\n", profiles::modeName(m));
    } else {
      out.println(F("[cmd] profile: auto|station|portable|stormchase"));
    }
    return true;
  }
  if (line.startsWith("simstrike ")) {
    int km = line.substring(10).toInt();
    simulateStrike((uint8_t)km);
    out.printf("[cmd] simulated strike d=%d km\r\n", km);
    return true;
  }

  out.print(F("[cmd] unknown: ")); out.println(line);
  printHelp(out);
  return false;
}

void printHelp(Print& out) {
  out.println(F("[cmd] try: checkint | maskoff | maskon | wd N | sr N | "
                "nf N | mnl N | afe in|out | tuncap N | wdt N | vbatlo N | pin on|off | "
                "save | reset | stat | scan | bat | wifi SSID PASS | wifi off | id | "
                "ota_pw PW | ota_pw off | mqtt HOST [PORT] [USER] [PASS] | "
                "mqtt off | ha_disc on|off | profile auto|station|portable|stormchase"
                " | simstrike N"));
}

}  // namespace cli
