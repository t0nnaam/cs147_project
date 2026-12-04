#include "console.h"
#include <Arduino.h>
#include <esp_task_wdt.h>
#include "config.h"
#include "credentials.h"
#include "occupancy.h"
#include "secure_element.h"
#include "telemetry.h"
#include "uplink.h"
#include "util.h"

namespace console {
namespace {

bool debugOn = false;

void printStatus() {
  Serial.print("Team "); Serial.print(TEAM_ID); Serial.print("  client id "); Serial.println(uplink::clientId());
  credentials::print();
  Serial.print("  Wi-Fi  : "); Serial.println(uplink::wifiUp() ? "connected" : "down");
  Serial.print("  clock  : "); Serial.println(clockSynced() ? "synced (NTP)" : "not synced");
  Serial.print("  MQTT   : "); Serial.println(uplink::mqttStateText());
  Serial.print("  TLS CA : "); Serial.println(uplink::usingWrongCa() ? "WRONG CA (demo)" : "configured root CA");
  Serial.print("  signing: "); Serial.println(secure_element::available() ? "ATECC608A slot 0" : "off");
  telemetry::printStats();
  Serial.print("  reconnects: "); Serial.print(uplink::reconnects());
  Serial.print("  period: ");     Serial.print(cfg::PERIOD_MS); Serial.println(" ms");
  occupancy::print();
}

// PROVISION / FORGET end in a reboot. Leave the watchdog first: provisioning waits for typing
// and would otherwise be reset after WDT_TIMEOUT_S.
void rebootAfter(void (*action)()) {
  esp_task_wdt_delete(NULL);
  uplink::disconnectCleanly();
  action();
  Serial.println("Rebooting...");
  ESP.restart();
}

void handleCommand(String line) {
  line.trim();
  line.toUpperCase();
  if (line.length() == 0) return;

  if (line == "HELP")    { printHelp(); }
  else if (line == "STATUS")  { printStatus(); }
  else if (line == "SENSORS") { occupancy::print(); }
  else if (line == "DEBUG")   { debugOn = !debugOn; Serial.println(debugOn ? "debug ON" : "debug OFF"); }
  else if (line == "PUB")     { telemetry::emit(); }
  else if (line == "PUBKEY") {
    if (!secure_element::available()) { Serial.println("ERR no device key (chip missing or not provisioned)"); return; }
    char hex[2 * 64 + 1];
    secure_element::publicKeyHex(hex);
    Serial.println(hex);
  }
  else if (line == "CA GOOD" || line == "CA WRONG") {
    uplink::useWrongCa(line == "CA WRONG");
    Serial.println("OK reconnecting with the selected CA");
  }
  else if (line == "FORGET")    { rebootAfter(credentials::forget); }
  else if (line == "PROVISION") { rebootAfter(credentials::provision); }
  else Serial.println("ERR unknown command. Type HELP");
}

void pollSerial() {
  static String buf;
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') { handleCommand(buf); buf = ""; continue; }
    if (buf.length() < 60) buf += c;
  }
}

}  // namespace

void printHelp() {
  Serial.println("Commands: HELP | STATUS | PUB (publish now) | SENSORS | DEBUG (toggle) | PUBKEY | "
                 "CA GOOD | CA WRONG | PROVISION | FORGET");
}

void update() {
  static uint32_t lastDebug = 0;
  pollSerial();
  if (debugOn && every(cfg::DEBUG_PRINT_MS, lastDebug)) occupancy::print();
}

}  // namespace console
