#include "ota.h"
#include "wifi.h"
#include "../settings.h"
#include <ArduinoOTA.h>

namespace netota {

static bool s_started = false;
static bool s_disabled = false;   // no pw this boot — don't re-attempt every loop
static bool s_in_progress = false;

static void startServer() {
  String pw = settings::getOtaPw();
  if (pw.length() == 0) {
    Serial.println(F("[ota] no password set — OTA disabled"));
    s_disabled = true;   // decision is per-boot; `ota_pw` says "reboot to apply"
    return;
  }
  ArduinoOTA.setHostname(netwifi::hostname().c_str());
  ArduinoOTA.setPassword(pw.c_str());
  ArduinoOTA.onStart([]() {
    s_in_progress = true;
    Serial.println(F("[ota] starting"));
  });
  ArduinoOTA.onEnd([]() {
    Serial.println(F("[ota] complete — rebooting"));
  });
  ArduinoOTA.onError([](ota_error_t e) {
    s_in_progress = false;
    Serial.printf("[ota] error %u\r\n", (unsigned)e);
  });
  ArduinoOTA.onProgress([](unsigned cur, unsigned tot) {
    static unsigned lastPct = 255;
    unsigned pct = (cur * 100UL) / tot;
    if (pct != lastPct && (pct % 10) == 0) {
      Serial.printf("[ota] %u%%\r\n", pct);
      lastPct = pct;
    }
  });
  ArduinoOTA.begin();
  s_started = true;
  Serial.printf("[ota] listening on %s.local:3232\r\n",
                netwifi::hostname().c_str());
}

void begin() { /* lazy — wait until WiFi up in loop() */ }

void loop() {
  if (s_started) { ArduinoOTA.handle(); return; }
  if (s_disabled) return;   // no pw this boot; don't spin on startServer()
  if (netwifi::state() == netwifi::State::Connected) startServer();
}

bool inProgress() { return s_in_progress; }

}  // namespace netota
