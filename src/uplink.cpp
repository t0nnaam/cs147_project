#include "uplink.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <time.h>
#include "ca_certs.h"
#include "config.h"
#include "credentials.h"
#include "util.h"

namespace uplink {
namespace {

WiFiClientSecure tlsClient;          // TLS socket
PubSubClient     mqtt(tlsClient);    // MQTT running on top of the TLS socket

String         id;                   // "iot-T01-<chip id>", unique per board
bool           wrongCa = false;
bool           caConfigured = false; // false while a PEM in ca_certs.h is still a placeholder
ConnectHandler connectHandler = nullptr;

uint32_t backoffMs     = cfg::BACKOFF_START_MS;
uint32_t lastMqttTry   = 0;
uint32_t reconnectCount = 0;

const char* mqttStateName(int s) {
  switch (s) {
    case MQTT_CONNECTION_TIMEOUT:      return "-4 CONNECTION_TIMEOUT (no answer: host/port/firewall?)";
    case MQTT_CONNECTION_LOST:         return "-3 CONNECTION_LOST (network dropped)";
    case MQTT_CONNECT_FAILED:          return "-2 CONNECT_FAILED (TCP/TLS failed: see the TLS error line)";
    case MQTT_DISCONNECTED:            return "-1 DISCONNECTED";
    case MQTT_CONNECTED:               return "0 CONNECTED";
    case MQTT_CONNECT_BAD_PROTOCOL:    return "1 BAD_PROTOCOL";
    case MQTT_CONNECT_BAD_CLIENT_ID:   return "2 BAD_CLIENT_ID";
    case MQTT_CONNECT_UNAVAILABLE:     return "3 UNAVAILABLE (broker busy)";
    case MQTT_CONNECT_BAD_CREDENTIALS: return "4 BAD_CREDENTIALS (username/password)";
    case MQTT_CONNECT_UNAUTHORIZED:    return "5 UNAUTHORIZED (credential lacks permission)";
    default:                           return "unknown";
  }
}

// ---------------- TLS ----------------

bool isPlaceholder(const char* pem) { return strstr(pem, "PASTE") != nullptr; }

// net.setCACert() makes mbedTLS check the chain up to this root AND that the certificate
// name matches the MQTT host. There is deliberately no setInsecure() fallback.
void configureTls() {
  const char* pem = wrongCa ? WRONG_CA_PEM : ROOT_CA_PEM;
  caConfigured = !isPlaceholder(pem);
  if (!caConfigured) {
    Serial.println("TLS: CA certificate in include/ca_certs.h is still a placeholder. Will not connect.");
    return;
  }
  tlsClient.setCACert(pem);
  Serial.println(wrongCa ? "TLS: verifying the broker with the WRONG CA: expect a failure"
                         : "TLS: verifying the broker with the configured root CA");
}

// ---------------- Wi-Fi + NTP ----------------

void maintainWiFi() {
  static uint32_t lastBegin = 0;
  static bool started = false, wasUp = false, ntpStarted = false;

  const bool up = (WiFi.status() == WL_CONNECTED);
  if (up && !wasUp) {
    Serial.print("Wi-Fi: connected, IP "); Serial.println(WiFi.localIP());
    if (!ntpStarted) {
      configTime(0, 0, cfg::NTP_SERVER_1, cfg::NTP_SERVER_2);
      ntpStarted = true;
    }
  }
  if (!up && wasUp) Serial.println("Wi-Fi: connection lost");
  wasUp = up;

  if (!up && (!started || millis() - lastBegin >= cfg::WIFI_RETRY_MS)) {
    started = true;
    lastBegin = millis();
    const Credentials& c = credentials::current();
    Serial.print("Wi-Fi: connecting to "); Serial.println(c.wifiSsid);
    WiFi.begin(c.wifiSsid.c_str(), c.wifiPass.c_str());
  }
}

// ---------------- MQTT ----------------

// Wi-Fi up, a real CA loaded, and a synced clock (certificate dates are checked against it).
bool readyToConnect() {
  static uint32_t lastNote = 0;
  if (WiFi.status() != WL_CONNECTED) return false;
  if (!caConfigured) {
    if (every(10000, lastNote)) Serial.println("MQTT: waiting for a real CA certificate in include/ca_certs.h");
    return false;
  }
  if (!clockSynced()) {
    if (every(10000, lastNote)) Serial.println("MQTT: waiting for NTP time (needed to validate certificate dates)");
    return false;
  }
  return true;
}

// One connection attempt, with a Last Will. Returns true when connected and "online" published.
bool connectOnce() {
  const Credentials& c = credentials::current();
  Serial.print("MQTT: connecting to "); Serial.print(c.mqttHost);
  Serial.print(":"); Serial.print(cfg::MQTT_PORT);
  Serial.print(" as "); Serial.println(id);

  const bool ok = mqtt.connect(id.c_str(), c.mqttUser.c_str(), c.mqttPass.c_str(),
                               TOPIC_STATUS, 1, true, "offline");
  if (!ok) {
    // Why did TLS fail? With the wrong CA this prints an X509 verification error.
    char err[128];
    const int code = tlsClient.lastError(err, sizeof err);
    if (code != 0) {
      Serial.print("TLS error "); Serial.print(code); Serial.print(": "); Serial.println(err);
    }
    return false;
  }

  // Retained "online", so a dashboard that starts later still sees the current state.
  if (!mqtt.publish(TOPIC_STATUS, "online", true)) return false;
  if (connectHandler) connectHandler();
  return true;
}

void maintainMqtt() {
  if (mqtt.connected() || !readyToConnect()) return;
  if (millis() - lastMqttTry < backoffMs) return;     // do NOT block while waiting
  lastMqttTry = millis();

  if (connectOnce()) {
    Serial.println("MQTT: connected over TLS, broker certificate verified");
    backoffMs = cfg::BACKOFF_START_MS;
    reconnectCount++;
    return;
  }

  Serial.print("MQTT: failed, state "); Serial.println(mqttStateName(mqtt.state()));
  uint32_t next = backoffMs * 2;
  if (next > cfg::BACKOFF_MAX_MS) next = cfg::BACKOFF_MAX_MS;
  backoffMs = next + (millis() % 500);                // jitter so devices don't retry in lockstep
  Serial.print("MQTT: next retry in "); Serial.print(backoffMs); Serial.println(" ms");
}

}  // namespace

void begin() {
  char idbuf[32];
  const uint64_t chip = ESP.getEfuseMac();
  snprintf(idbuf, sizeof idbuf, "iot-%s-%08lX", TEAM_ID, (unsigned long)(chip & 0xFFFFFFFF));
  id = idbuf;

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  configureTls();

  // PubSubClient keeps the POINTER to the host string: credentials::current() must stay put.
  mqtt.setServer(credentials::current().mqttHost.c_str(), cfg::MQTT_PORT);
  mqtt.setKeepAlive(cfg::MQTT_KEEPALIVE_S);
  mqtt.setSocketTimeout(5);
  mqtt.setBufferSize(cfg::MQTT_BUFFER_BYTES);
}

void update() {
  maintainWiFi();
  maintainMqtt();
  mqtt.loop();   // EVERY pass: sends keepalive pings, reads incoming packets
}

void onConnect(ConnectHandler handler) { connectHandler = handler; }

bool connected() { return mqtt.connected(); }

bool publish(const char* topic, const char* payload, bool retained) {
  return mqtt.publish(topic, payload, retained);
}

void disconnectCleanly() {
  if (!mqtt.connected()) return;
  mqtt.publish(TOPIC_STATUS, "offline", true);
  mqtt.disconnect();
}

void useWrongCa(bool wrong) {
  wrongCa = wrong;
  disconnectCleanly();
  tlsClient.stop();
  configureTls();
  backoffMs = cfg::BACKOFF_START_MS;
  lastMqttTry = millis() - backoffMs;   // try again right away
}

bool usingWrongCa() { return wrongCa; }

bool        wifiUp()        { return WiFi.status() == WL_CONNECTED; }
int         rssi()          { return wifiUp() ? (int)WiFi.RSSI() : 0; }
const char* mqttStateText() { return mqttStateName(mqtt.state()); }
const char* clientId()      { return id.c_str(); }
uint32_t    reconnects()    { return reconnectCount; }

}  // namespace uplink
