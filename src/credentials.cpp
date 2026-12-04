#include "credentials.h"
#include <Preferences.h>
#include "config.h"
#include "util.h"

namespace credentials {
namespace {

Credentials creds;
Preferences prefs;

void save() {
  prefs.begin(cfg::NVS_NAMESPACE, false);
  prefs.putString("wifi_ssid", creds.wifiSsid);
  prefs.putString("wifi_pass", creds.wifiPass);
  prefs.putString("mqtt_host", creds.mqttHost);
  prefs.putString("mqtt_user", creds.mqttUser);
  prefs.putString("mqtt_pass", creds.mqttPass);
  prefs.end();
}

// Keep asking until the answer is non-empty.
String askRequired(const char* prompt) {
  String answer;
  do { answer = askLine(prompt); } while (answer.length() == 0);
  return answer;
}

}  // namespace

const Credentials& current() { return creds; }

bool load() {
  prefs.begin(cfg::NVS_NAMESPACE, true);   // read-only
  creds.wifiSsid = prefs.getString("wifi_ssid", "");
  creds.wifiPass = prefs.getString("wifi_pass", "");
  creds.mqttHost = prefs.getString("mqtt_host", "");
  creds.mqttUser = prefs.getString("mqtt_user", "");
  creds.mqttPass = prefs.getString("mqtt_pass", "");
  prefs.end();
  // An open Wi-Fi network may have an empty password, so wifi_pass is not required.
  return creds.wifiSsid.length() > 0 && creds.mqttHost.length() > 0 && creds.mqttUser.length() > 0;
}

void forget() {
  prefs.begin(cfg::NVS_NAMESPACE, false);
  prefs.clear();
  prefs.end();
  creds = Credentials();
  Serial.println("Credentials erased from NVS.");
}

void print() {
  Serial.print("  Wi-Fi SSID    : "); Serial.println(creds.wifiSsid);
  Serial.print("  Wi-Fi password: "); Serial.println(masked(creds.wifiPass));
  Serial.print("  MQTT host     : "); Serial.println(creds.mqttHost);
  Serial.print("  MQTT username : "); Serial.println(creds.mqttUser);
  Serial.print("  MQTT password : "); Serial.println(masked(creds.mqttPass));
}

void provision() {
  Serial.println();
  Serial.println("=== Provisioning ===");
  Serial.println("Values are stored in this board's NVS flash, never in your source code.");
  Serial.println("Type each value and press Enter.");

  creds.wifiSsid = askRequired("Wi-Fi SSID:");
  creds.wifiPass = askLine("Wi-Fi password (leave empty for an open network):");
  do {   // clean first: "https://" alone would otherwise count as a host
    creds.mqttHost = cleanHost(askLine("MQTT host (EMQX deployment address, e.g. abc123.ala.us-east-1.emqxsl.com):"));
  } while (creds.mqttHost.length() == 0);
  creds.mqttUser = askRequired("MQTT username:");
  creds.mqttPass = askLine("MQTT password:");

  save();
  Serial.println("Saved to NVS:");
  print();
  Serial.println("Tip: type FORGET at startup to erase them (do this before you return the kit).");
}

}  // namespace credentials
