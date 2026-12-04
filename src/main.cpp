#include <Arduino.h>
#include <esp_task_wdt.h>
#include "board.h"
#include "config.h"
#include "console.h"
#include "credentials.h"
#include "occupancy.h"
#include "secure_element.h"
#include "telemetry.h"
#include "uplink.h"
#include "util.h"

// RestRoomates: bathroom occupancy node
//
//   PIR + HC-SR04 + DHT20 --> ESP32 --(Wi-Fi, TLS 1.2 verified against a pinned root CA,
//                                      MQTT, port 8883)--> EMQX Cloud --> Node-RED dashboard
//
//   Every telemetry payload is signed by the ATECC608A (ECDSA P-256), so the server can
//   prove it came from this device. Secrets (Wi-Fi/MQTT passwords) are never in the code:
//   they are typed once over Serial and kept in NVS flash.
//
// Module map:
//   board.*          GPIO + I2C bring-up           occupancy.* / dht20.*  sensors + the decision
//   credentials.*    NVS credentials + provisioning uplink.*               Wi-Fi, NTP, MQTT/TLS
//   secure_element.* ATECC608A signing             telemetry.*            JSON, signing, outbox
//   console.*        serial commands               config.h / ca_certs.h  settings and trust roots
//
// Serial commands at startup: PROVISION (re-enter credentials), FORGET (erase them).
// While running: type HELP.

namespace {

void enableWatchdog() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t wdt = { .timeout_ms = cfg::WDT_TIMEOUT_S * 1000, .idle_core_mask = 0, .trigger_panic = true };
  esp_task_wdt_reconfigure(&wdt);
#else
  esp_task_wdt_init(cfg::WDT_TIMEOUT_S, true);
#endif
  esp_task_wdt_add(NULL);   // hardware watchdog: reboot if loop() ever hangs
}

// Startup window: 3 s to type PROVISION or FORGET. Provisions automatically if NVS is empty.
void loadOrProvisionCredentials() {
  Serial.println("Type PROVISION (new credentials) or FORGET (erase) within 3 s...");
  String cmd = readLineTimeout(3000);
  cmd.toUpperCase();
  if (cmd == "FORGET") credentials::forget();

  const bool haveCreds = credentials::load();
  if (cmd == "PROVISION" || !haveCreds) {
    if (!haveCreds) Serial.println("No credentials in NVS yet.");
    credentials::provision();
  } else {
    Serial.println("Credentials loaded from NVS:");
    credentials::print();
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println();
  Serial.printf("=== RestRoomates (team %s) reset=%s ===\n", TEAM_ID, resetReasonStr());

  board::begin();            // GPIO + I2C first: the drivers below share the bus
  occupancy::begin();
  secure_element::begin();   // reports, never fails the boot: unsigned data beats no data

  loadOrProvisionCredentials();

  uplink::onConnect(telemetry::publishPublicKey);
  uplink::begin();
  console::printHelp();

  enableWatchdog();          // after provisioning, which blocks on the keyboard
  Serial.println("PIR warming up (60 s)...");
}

void loop() {
  esp_task_wdt_reset();
  console::update();
  uplink::update();          // EVERY pass: keeps Wi-Fi, TLS session and MQTT keepalive alive
  occupancy::update(millis());
  telemetry::flush();

  static uint32_t lastPub = 0;
  if (occupancy::takeStateChange()) { lastPub = millis(); telemetry::emit(); }   // publish changes at once
  else if (every(cfg::PERIOD_MS, lastPub)) telemetry::emit();                      // heartbeat

  delay(5);
}
