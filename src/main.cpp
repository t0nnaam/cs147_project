#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <Wire.h>
#include <time.h>
#include <math.h>
#include <esp_system.h>
#include <esp_task_wdt.h>

// RestRoomates: bathroom occupancy node
//
//   PIR + HC-SR04 + DHT20 --> ESP32 --(Wi-Fi, TLS, MQTT, port 8883)--> HiveMQ Cloud broker
//                                                                         |
//   Node-RED on your laptop  <-----------+  (subscribes to iot/<TEAM_ID>/#)
//
// Topics (same scheme as the lab):
//   iot/T01/telemetry  JSON, every PERIOD_MS and on every state change, QoS 0, not retained
//   iot/T01/status     "online" / "offline", retained. "offline" is the Last Will.
//
// Secrets (Wi-Fi password, MQTT password) are NOT in this file. They are typed once in the
// Serial Monitor and stored in NVS flash with the Preferences library (as in Lab 5).
//
// Serial commands at startup:  PROVISION (re-enter credentials), FORGET (erase them)
// Serial commands while running: HELP, STATUS, PUB, SENSORS, DEBUG, PROVISION, FORGET

// Team settings
#define TEAM_ID "T01"

constexpr uint16_t MQTT_PORT        = 8883;    // MQTT over TLS
constexpr uint16_t MQTT_KEEPALIVE_S = 15;      // broker declares us dead after ~1.5 x this
constexpr uint32_t WIFI_RETRY_MS    = 20000;   // call WiFi.begin() again if still down
constexpr uint32_t BACKOFF_START_MS = 1000;    // first MQTT retry after 1 s ...
constexpr uint32_t BACKOFF_MAX_MS   = 30000;   // ... doubling up to 30 s

// Publish period (heartbeat). Occupancy changes over minutes, and every state CHANGE is
// published immediately anyway, so a 10 s heartbeat is plenty for the live dashboard.
//   86,400,000 / 10,000 = 8,640 messages/day, 25,920 over the 72 h reliability test.
//   "Offline" detection does not depend on this: it depends on the keepalive (~22 s).
constexpr uint32_t PERIOD_MS = 10000;

// ---------------- Pins (see README wiring table) ----------------
constexpr uint8_t PIN_I2C_SDA   = 32;   // DHT20 SDA
constexpr uint8_t PIN_I2C_SCL   = 33;   // DHT20 SCL
constexpr uint8_t PIN_DHT_PWR   = 13;   // GPIO used as the DHT20's 3.3 V supply
constexpr uint8_t PIN_ATECC_PWR = 14;   // reserved for the ATECC608A
constexpr uint8_t PIN_TRIG      = 25;   // HC-SR04 TRIG
constexpr uint8_t PIN_ECHO      = 26;   // HC-SR04 ECHO (through the 5 V -> 3.3 V divider!)
constexpr uint8_t PIN_PIR       = 27;   // motion sensor OUT

// ---------------- Sensing / occupancy settings ----------------
constexpr uint32_t DOOR_SAMPLE_MS  = 250;
constexpr uint32_t ENV_SAMPLE_MS   = 5000;    // temp/humidity
constexpr uint32_t PIR_WARMUP_MS   = 60000;   // ignore the PIR while it warms up
constexpr uint32_t DEBUG_PRINT_MS  = 2000;

// Door counts as CLOSED when the distance is between 1 cm and this value.
// CALIBRATE: type SENSORS (or DEBUG) and read dist with the door open and closed.
constexpr float    DOOR_CLOSED_MAX_CM = 15.0f;
constexpr uint32_t DOOR_DEBOUNCE_MS   = 1000;

// Motion right after the door closes is ignored (person leaving / door moving).
constexpr uint32_t MOTION_IGNORE_AFTER_CLOSE_MS = 4000;
// Door closed and no motion for this long -> "uncertain" (someone may be sitting still).
constexpr uint32_t STALE_MOTION_MS = 5UL * 60UL * 1000UL;

// Shower detection: a rise over a slow baseline. Humidity is preferred; if the humidity
// sensor is saturated/faulty (reads NaN), fall back to a temperature rise.
constexpr float HUM_RISE_ENTER  = 8.0f;     // %RH above baseline
constexpr float HUM_RISE_EXIT   = 4.0f;
constexpr float HUM_ALPHA       = 0.0025f;  // per 5 s sample: ~30 min time constant
constexpr bool  USE_TEMP_FALLBACK = true;
constexpr float TEMP_RISE_ENTER = 2.0f;     // deg C above baseline
constexpr float TEMP_RISE_EXIT  = 1.0f;
constexpr float TEMP_ALPHA      = 0.0025f;

// Reliability
constexpr int      WDT_TIMEOUT_S          = 30;
constexpr uint8_t  DHT_FAILS_BEFORE_RESET = 5;   // consecutive failures -> power-cycle the DHT20
constexpr uint8_t  BUF_N                  = 60;  // offline buffer: last 60 messages (~10 min)
constexpr size_t   MSG_MAX                = 320;

// ---------------- Globals ----------------
struct Credentials {
  String wifiSsid, wifiPass;   // network
  String mqttHost;             // e.g. abc123.s1.eu.hivemq.cloud (no "mqtts://", no port)
  String mqttUser, mqttPass;   // HiveMQ Cloud credential (Access Management tab)
};
Credentials creds;

Preferences prefs;
constexpr const char* NVS_NAMESPACE = "iot-proj";   // max 15 characters

WiFiClientSecure net;          // TLS socket
PubSubClient mqtt(net);        // MQTT client running on top of the TLS socket

const String TOPIC_TELEMETRY = String("iot/") + TEAM_ID + "/telemetry";
const String TOPIC_STATUS    = String("iot/") + TEAM_ID + "/status";
String clientId;               // "iot-T01-<chip id>", unique per board

uint32_t backoffMs   = BACKOFF_START_MS;
uint32_t lastMqttTry = 0;
uint32_t seqNo       = 0;      // message counter: gaps in seq = lost messages
uint32_t pubOk = 0, pubFail = 0, reconnects = 0;
const char* bootReason = "unknown";
bool debugOn = false;
bool pubNow  = false;          // set on a state change: publish right away

// occupancy state
enum State { ST_VACANT, ST_OCCUPIED, ST_UNCERTAIN, ST_SHOWERING };
State state = ST_VACANT;
const char* stateName(State s) {
  switch (s) {
    case ST_VACANT:    return "vacant";
    case ST_OCCUPIED:  return "occupied";
    case ST_UNCERTAIN: return "uncertain";
    case ST_SHOWERING: return "showering";
  }
  return "unknown";
}

// door
float    distCm = -1;          // last distance reading, -1 = no echo
bool     doorClosed = false;   // debounced
bool     doorCandidate = false;
uint32_t doorCandidateSince = 0, doorChangedMs = 0;
// motion
bool     pirNow = false;
uint32_t lastMotionMs = 0;
bool     motionSinceClose = false;
// environment
bool     tempValid = false, humValid = false;
float    tempC = 0, humPct = 0;
uint8_t  dhtFails = 0;
struct Baseline { bool init = false; float base = 0; bool flag = false; };
Baseline humB, tempB;
bool     showerFlag = false;

// offline buffer (RAM only: lost on reboot, reset_reason tells you why)
char     msgBuf[BUF_N][MSG_MAX];
uint8_t  bufHead = 0, bufCount = 0;

// ============================================================================================
// Small helpers (self-contained; no course headers needed)
// ============================================================================================

bool every(uint32_t periodMs, uint32_t &last) {
  uint32_t now = millis();
  if (now - last >= periodMs) { last = now; return true; }
  return false;
}

String readLineTimeout(uint32_t ms) {
  String s;
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    while (Serial.available()) {
      char c = (char)Serial.read();
      if (c == '\r') continue;
      if (c == '\n') { s.trim(); return s; }
      s += c;
    }
    delay(5);
  }
  s.trim();
  return s;
}

String askLine(const char* prompt) {          // blocks until Enter
  Serial.println(prompt);
  String s;
  while (true) {
    while (!Serial.available()) delay(10);
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') { s.trim(); return s; }
    s += c;
  }
}

String cleanHost(String h) {                  // strip scheme, path and port
  h.trim();
  int i = h.indexOf("://");
  if (i >= 0) h = h.substring(i + 3);
  i = h.indexOf('/');
  if (i >= 0) h = h.substring(0, i);
  i = h.indexOf(':');
  if (i >= 0) h = h.substring(0, i);
  return h;
}

String masked(const String &s) {
  if (s.length() == 0) return String("(empty)");
  return String("******** (") + String((unsigned)s.length()) + " chars)";
}

const char* resetReasonStr() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return "poweron";
    case ESP_RST_SW:        return "software";
    case ESP_RST_PANIC:     return "panic";
    case ESP_RST_INT_WDT:   return "int_wdt";
    case ESP_RST_TASK_WDT:  return "task_wdt";
    case ESP_RST_WDT:       return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT:  return "brownout";
    default:                return "other";
  }
}

// ============================================================================================
// Part B: credentials in NVS (Preferences), as in Lab 5
// ============================================================================================

bool loadCredentials() {
  prefs.begin(NVS_NAMESPACE, true);
  creds.wifiSsid = prefs.getString("wifi_ssid", "");
  creds.wifiPass = prefs.getString("wifi_pass", "");
  creds.mqttHost = prefs.getString("mqtt_host", "");
  creds.mqttUser = prefs.getString("mqtt_user", "");
  creds.mqttPass = prefs.getString("mqtt_pass", "");
  prefs.end();
  // An open Wi-Fi network may have an empty password, so wifi_pass is not required.
  return creds.wifiSsid.length() > 0 && creds.mqttHost.length() > 0 && creds.mqttUser.length() > 0;
}

void saveCredentials() {
  prefs.begin(NVS_NAMESPACE, false);
  prefs.putString("wifi_ssid", creds.wifiSsid);
  prefs.putString("wifi_pass", creds.wifiPass);
  prefs.putString("mqtt_host", creds.mqttHost);
  prefs.putString("mqtt_user", creds.mqttUser);
  prefs.putString("mqtt_pass", creds.mqttPass);
  prefs.end();
}

void forgetCredentials() {
  prefs.begin(NVS_NAMESPACE, false);
  prefs.clear();
  prefs.end();
  creds = Credentials();
  Serial.println("Credentials erased from NVS.");
}

void printCredentials() {
  Serial.print("  Wi-Fi SSID    : "); Serial.println(creds.wifiSsid);
  Serial.print("  Wi-Fi password: "); Serial.println(masked(creds.wifiPass));
  Serial.print("  MQTT host     : "); Serial.println(creds.mqttHost);
  Serial.print("  MQTT username : "); Serial.println(creds.mqttUser);
  Serial.print("  MQTT password : "); Serial.println(masked(creds.mqttPass));
}

void runProvisioning() {
  Serial.println();
  Serial.println("=== Provisioning ===");
  Serial.println("Values are stored in this board's NVS flash, never in your source code.");
  Serial.println("Type each value and press Enter.");
  do {
    creds.wifiSsid = askLine("Wi-Fi SSID:");
  } while (creds.wifiSsid.length() == 0);
  creds.wifiPass = askLine("Wi-Fi password (leave empty for an open network):");
  do {
    creds.mqttHost = cleanHost(askLine("MQTT host (HiveMQ Cluster URL, e.g. abc123.s1.eu.hivemq.cloud):"));
  } while (creds.mqttHost.length() == 0);
  do {
    creds.mqttUser = askLine("MQTT username:");
  } while (creds.mqttUser.length() == 0);
  creds.mqttPass = askLine("MQTT password:");

  saveCredentials();
  Serial.println("Saved to NVS:");
  printCredentials();
  Serial.println("Tip: type FORGET at startup to erase them (do this before you return the kit).");
}

// ============================================================================================
// Sensors
// ============================================================================================

// ---- DHT20 (raw I2C, address 0x38) ----
uint8_t crc8(const uint8_t *d, uint8_t len) {
  uint8_t crc = 0xFF;
  for (uint8_t i = 0; i < len; i++) {
    crc ^= d[i];
    for (uint8_t b = 0; b < 8; b++) crc = (crc & 0x80) ? (crc << 1) ^ 0x31 : (crc << 1);
  }
  return crc;
}

uint8_t dht20Status() {
  Wire.beginTransmission(0x38);
  Wire.write(0x71);
  if (Wire.endTransmission() != 0) return 0xFF;
  if (Wire.requestFrom((uint8_t)0x38, (uint8_t)1) != 1) return 0xFF;
  return Wire.read();
}

void dht20ResetRegister(uint8_t reg) {          // datasheet init sequence
  uint8_t b[3];
  Wire.beginTransmission(0x38);
  Wire.write(reg); Wire.write(0x00); Wire.write(0x00);
  Wire.endTransmission();
  delay(5);
  Wire.requestFrom((uint8_t)0x38, (uint8_t)3);
  for (uint8_t i = 0; i < 3; i++) b[i] = Wire.read();
  delay(10);
  Wire.beginTransmission(0x38);
  Wire.write(0xB0 | reg); Wire.write(b[1]); Wire.write(b[2]);
  Wire.endTransmission();
}

void dht20Init() {                               // >=100 ms after power-up
  uint8_t st = dht20Status();
  Serial.printf("DHT20: status=0x%02X ", st);
  if ((st & 0x18) != 0x18) {
    Serial.println("(not calibrated, initialising registers)");
    dht20ResetRegister(0x1B);
    dht20ResetRegister(0x1C);
    dht20ResetRegister(0x1E);
    delay(10);
  } else {
    Serial.println("(calibrated)");
  }
}

// Returns true if the read worked. rh is NAN if the humidity channel is saturated
// (raw 0xFFFFF = sensor maximum, i.e. wet/faulty, not a real 100 %).
bool dht20Read(float &t, float &rh) {
  Wire.beginTransmission(0x38);
  Wire.write(0xAC); Wire.write(0x33); Wire.write(0x00);
  if (Wire.endTransmission() != 0) return false;
  delay(80);
  uint8_t b[7];
  if (Wire.requestFrom((uint8_t)0x38, (uint8_t)7) != 7) return false;
  for (uint8_t i = 0; i < 7; i++) b[i] = Wire.read();
  if ((b[0] & 0x80) || crc8(b, 6) != b[6]) return false;
  uint32_t rawH = ((uint32_t)b[1] << 12) | ((uint32_t)b[2] << 4) | (b[3] >> 4);
  uint32_t rawT = ((uint32_t)(b[3] & 0x0F) << 16) | ((uint32_t)b[4] << 8) | b[5];
  rh = (rawH >= 0xFFFF0) ? NAN : rawH * 100.0f / 1048576.0f;
  t  = rawT * 200.0f / 1048576.0f - 50.0f;
  return true;
}

void dhtPowerCycle() {
  Serial.println("DHT20: power-cycling sensor");
  digitalWrite(PIN_DHT_PWR, LOW);
  delay(300);
  digitalWrite(PIN_DHT_PWR, HIGH);
  delay(150);
  dht20Init();
}

void trackBaseline(Baseline &b, float v, float enter, float exit, float alpha) {
  if (!b.init) { b.base = v; b.init = true; }
  float rise = v - b.base;
  if (!b.flag && rise > enter) b.flag = true;
  else if (b.flag && rise < exit) b.flag = false;
  if (!b.flag) b.base += alpha * (v - b.base);   // baseline only follows when not showering
}

void sampleEnv() {
  float t, h;
  if (dht20Read(t, h)) {
    dhtFails = 0;
    tempValid = true; tempC = t;
    humValid = !isnan(h); humPct = humValid ? h : 0;
    if (humValid) trackBaseline(humB, h, HUM_RISE_ENTER, HUM_RISE_EXIT, HUM_ALPHA);
    trackBaseline(tempB, t, TEMP_RISE_ENTER, TEMP_RISE_EXIT, TEMP_ALPHA);
    showerFlag = humValid ? humB.flag : (USE_TEMP_FALLBACK && tempB.flag);
  } else {
    tempValid = false; humValid = false;
    if (++dhtFails >= DHT_FAILS_BEFORE_RESET) { dhtFails = 0; dhtPowerCycle(); }
  }
}

// ---- HC-SR04 ----
float readDistanceOnceCm() {                     // -1 = no echo
  digitalWrite(PIN_TRIG, LOW);  delayMicroseconds(3);
  digitalWrite(PIN_TRIG, HIGH); delayMicroseconds(10);
  digitalWrite(PIN_TRIG, LOW);
  unsigned long us = pulseIn(PIN_ECHO, HIGH, 25000UL);
  return us == 0 ? -1.0f : us * 0.0343f / 2.0f;
}

float readDistanceCm() {                         // median of 3; no echo counts as far away
  float v[3];
  for (int i = 0; i < 3; i++) {
    float d = readDistanceOnceCm();
    v[i] = (d < 0) ? 999.0f : d;
    delay(10);
  }
  if (v[0] > v[1]) { float t = v[0]; v[0] = v[1]; v[1] = t; }
  if (v[1] > v[2]) { float t = v[1]; v[1] = v[2]; v[2] = t; }
  if (v[0] > v[1]) { float t = v[0]; v[0] = v[1]; v[1] = t; }
  return (v[1] >= 999.0f) ? -1.0f : v[1];
}

void sampleDoor(uint32_t now) {
  distCm = readDistanceCm();
  bool rawClosed = (distCm > 1.0f && distCm < DOOR_CLOSED_MAX_CM);
  if (rawClosed != doorCandidate) { doorCandidate = rawClosed; doorCandidateSince = now; }
  if (doorCandidate != doorClosed && (now - doorCandidateSince) >= DOOR_DEBOUNCE_MS) {
    doorClosed = doorCandidate;
    doorChangedMs = now;
    motionSinceClose = false;                    // fresh start on every door event
    Serial.printf("DOOR: %s\n", doorClosed ? "CLOSED" : "OPEN");
  }
}

// ---- PIR ----
void samplePir(uint32_t now) {
  pirNow = digitalRead(PIN_PIR) && now > PIR_WARMUP_MS;
  if (pirNow && doorClosed && (now - doorChangedMs) > MOTION_IGNORE_AFTER_CLOSE_MS) {
    lastMotionMs = now;
    motionSinceClose = true;
  }
}

// ============================================================================================
// Part C: MQTT over TLS
// ============================================================================================

void configureMqtt() {
  /*
  [WARNING]
  The connection is encrypted, but we are NOT verifying the broker.
  Someone running a fake hotspot could pretend to be your broker and collect your MQTT
  password. This matches Lab 5. For the Security Review, replace setInsecure() with
  net.setCACert(<ISRG Root X1 PEM>) (HiveMQ Cloud uses Let's Encrypt) and make sure the
  clock is synced (NTP) before connecting.
  */
  net.setInsecure();

  mqtt.setServer(creds.mqttHost.c_str(), MQTT_PORT);   // PubSubClient keeps the POINTER
  mqtt.setKeepAlive(MQTT_KEEPALIVE_S);
  mqtt.setSocketTimeout(5);
  mqtt.setBufferSize(512);
}

const char* mqttStateText(int s) {
  switch (s) {
    case MQTT_CONNECTION_TIMEOUT:      return "-4 CONNECTION_TIMEOUT (no answer: host/port/firewall?)";
    case MQTT_CONNECTION_LOST:         return "-3 CONNECTION_LOST (network dropped)";
    case MQTT_CONNECT_FAILED:          return "-2 CONNECT_FAILED (TCP/TLS failed: host name? Wi-Fi blocks 8883?)";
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

// One connection attempt, with a Last Will. Returns true when connected and "online" published.
bool mqttConnect() {
  Serial.print("MQTT: connecting to ");
  Serial.print(creds.mqttHost);
  Serial.print(":");
  Serial.print(MQTT_PORT);
  Serial.print(" as ");
  Serial.println(clientId);

  if (!mqtt.connect(clientId.c_str(), creds.mqttUser.c_str(), creds.mqttPass.c_str(),
                    TOPIC_STATUS.c_str(), 1, true, "offline"))
    return false;

  // Retained "online", so a dashboard that starts later still sees the current state.
  if (!mqtt.publish(TOPIC_STATUS.c_str(), "online", true)) return false;
  Serial.println("MQTT: connected, published \"online\" (retained)");
  return true;
}

void maintainWiFi() {
  static uint32_t lastBegin = 0;
  static bool started = false, wasUp = false, ntpStarted = false;
  const bool up = (WiFi.status() == WL_CONNECTED);
  if (up && !wasUp) {
    Serial.print("Wi-Fi: connected, IP "); Serial.println(WiFi.localIP());
    if (!ntpStarted) { configTime(0, 0, "pool.ntp.org", "time.nist.gov"); ntpStarted = true; }
  }
  if (!up && wasUp) Serial.println("Wi-Fi: connection lost");
  wasUp = up;
  if (!up && (!started || millis() - lastBegin >= WIFI_RETRY_MS)) {
    started = true;
    lastBegin = millis();
    Serial.print("Wi-Fi: connecting to ");
    Serial.println(creds.wifiSsid);
    WiFi.begin(creds.wifiSsid.c_str(), creds.wifiPass.c_str());
  }
}

void maintainMqtt() {
  if (WiFi.status() != WL_CONNECTED || mqtt.connected()) return;
  if (millis() - lastMqttTry < backoffMs) return;     // do NOT block while waiting
  lastMqttTry = millis();

  if (mqttConnect()) {
    Serial.println("MQTT: connected");
    backoffMs = BACKOFF_START_MS;
    reconnects++;
  } else {
    Serial.print("MQTT: failed, state ");
    Serial.println(mqttStateText(mqtt.state()));
    uint32_t next = backoffMs * 2;
    if (next > BACKOFF_MAX_MS) next = BACKOFF_MAX_MS;
    backoffMs = next + (millis() % 500);              // jitter so devices don't retry in lockstep
    Serial.print("MQTT: next retry in ");
    Serial.print(backoffMs);
    Serial.println(" ms");
  }
}

// ============================================================================================
// Telemetry + offline buffer
// ============================================================================================

// Build one JSON message. temp/humidity/distance are JSON null when invalid.
void buildTelemetry(char *out, size_t n, bool buffered) {
  char tb[16] = "null", hb[16] = "null", db[16] = "null";
  if (tempValid) snprintf(tb, sizeof tb, "%.2f", tempC);
  if (humValid)  snprintf(hb, sizeof hb, "%.1f", humPct);
  if (distCm >= 0) snprintf(db, sizeof db, "%.1f", distCm);

  uint32_t now = millis();
  long motionAge = lastMotionMs ? (long)((now - lastMotionMs) / 1000UL) : -1;
  time_t t = time(nullptr);
  unsigned long ts = (t > 1700000000) ? (unsigned long)t : 0;   // 0 = clock not synced yet
  int rssi = (WiFi.status() == WL_CONNECTED) ? (int)WiFi.RSSI() : 0;

  snprintf(out, n,
    "{\"seq\":%lu,\"ts\":%lu,\"state\":\"%s\",\"door_closed\":%s,\"door_dist_cm\":%s,"
    "\"motion\":%s,\"motion_recent_s\":%ld,\"temp_c\":%s,\"humidity_pct\":%s,"
    "\"rssi\":%d,\"uptime_s\":%lu,\"reset_reason\":\"%s\",\"buffered\":%s}",
    (unsigned long)(++seqNo), ts, stateName(state), doorClosed ? "true" : "false", db,
    pirNow ? "true" : "false", motionAge, tb, hb,
    rssi, (unsigned long)(now / 1000UL), bootReason, buffered ? "true" : "false");
}

void bufPush(const char *msg) {
  if (bufCount == BUF_N) { bufHead = (bufHead + 1) % BUF_N; bufCount--; }   // full: drop oldest
  uint8_t idx = (bufHead + bufCount) % BUF_N;
  bufCount++;
  strncpy(msgBuf[idx], msg, MSG_MAX - 1);
  msgBuf[idx][MSG_MAX - 1] = 0;
}

// Publish the current reading, or store it if we are offline / the publish fails.
void emitTelemetry() {
  char msg[MSG_MAX];
  const bool online = mqtt.connected() && bufCount == 0;   // keep ordering: live only if buffer empty
  buildTelemetry(msg, sizeof msg, !mqtt.connected());
  Serial.print("PUB "); Serial.println(TOPIC_TELEMETRY);
  Serial.println(msg);
  if (online && mqtt.publish(TOPIC_TELEMETRY.c_str(), msg, false)) { pubOk++; return; }
  pubFail++;
  bufPush(msg);
}

// After a reconnect, send stored messages oldest first (one per loop pass).
void flushBuffer() {
  if (bufCount == 0 || !mqtt.connected()) return;
  if (mqtt.publish(TOPIC_TELEMETRY.c_str(), msgBuf[bufHead], false)) {
    bufHead = (bufHead + 1) % BUF_N;
    bufCount--;
    pubOk++;
  }
}

// ============================================================================================
// Serial console
// ============================================================================================

void printHelp() {
  Serial.println("Commands: HELP | STATUS | PUB (publish now) | SENSORS | DEBUG (toggle) | PROVISION | FORGET");
}

void printSensors() {
  Serial.printf("SENSORS: state=%s door=%s dist=%.1f cm pir=%d (raw %d) temp=",
                stateName(state), doorClosed ? "closed" : "open", distCm, pirNow, digitalRead(PIN_PIR));
  if (tempValid) Serial.printf("%.2f C", tempC); else Serial.print("n/a");
  Serial.print(" hum=");
  if (humValid) Serial.printf("%.1f %%", humPct); else Serial.print("n/a (sensor saturated/failed)");
  Serial.printf(" shower=%d buf=%u%s\n", showerFlag, bufCount, millis() <= PIR_WARMUP_MS ? " (PIR warming up)" : "");
}

void printStatus() {
  Serial.print("Team "); Serial.print(TEAM_ID); Serial.print("  client id "); Serial.println(clientId);
  printCredentials();
  Serial.print("  Wi-Fi: "); Serial.println(WiFi.status() == WL_CONNECTED ? "connected" : "down");
  Serial.print("  MQTT : "); Serial.println(mqttStateText(mqtt.state()));
  Serial.print("  published ok/failed: "); Serial.print(pubOk); Serial.print("/"); Serial.print(pubFail);
  Serial.print("  reconnects: "); Serial.print(reconnects);
  Serial.print("  buffered: "); Serial.println(bufCount);
  Serial.print("  period: "); Serial.print(PERIOD_MS); Serial.println(" ms");
  printSensors();
}

// A clean DISCONNECT tells the broker "I left on purpose", so it does NOT send the Last Will.
// That is why we publish "offline" ourselves before a planned disconnect.
void goOfflineCleanly() {
  if (mqtt.connected()) {
    mqtt.publish(TOPIC_STATUS.c_str(), "offline", true);
    mqtt.disconnect();
  }
}

void handleCommand(String line) {
  line.trim();
  line.toUpperCase();
  if (line.length() == 0) return;
  if (line == "HELP")    { printHelp(); return; }
  if (line == "STATUS")  { printStatus(); return; }
  if (line == "SENSORS") { printSensors(); return; }
  if (line == "DEBUG")   { debugOn = !debugOn; Serial.println(debugOn ? "debug ON" : "debug OFF"); return; }
  if (line == "PUB")     { emitTelemetry(); return; }
  if (line == "FORGET")  { goOfflineCleanly(); forgetCredentials(); Serial.println("Rebooting..."); ESP.restart(); return; }
  if (line == "PROVISION") { goOfflineCleanly(); runProvisioning(); Serial.println("Rebooting..."); ESP.restart(); return; }
  Serial.println("ERR unknown command. Type HELP");
}

void pollConsole() {
  static String buf;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') { handleCommand(buf); buf = ""; continue; }
    if (buf.length() < 60) buf += c;
  }
}

// ============================================================================================

void setup() {
  Serial.begin(115200);
  delay(300);
  bootReason = resetReasonStr();
  Serial.println();
  Serial.printf("=== RestRoomates (team %s) reset=%s ===\n", TEAM_ID, bootReason);

  pinMode(PIN_TRIG, OUTPUT); digitalWrite(PIN_TRIG, LOW);
  pinMode(PIN_ECHO, INPUT);
  pinMode(PIN_PIR, INPUT);
  pinMode(PIN_ATECC_PWR, INPUT); // reserved for ATECC608A
  pinMode(PIN_DHT_PWR, OUTPUT);
  digitalWrite(PIN_DHT_PWR, HIGH); // power the DHT20 from a GPIO (its an annoying breadboard thing)
  delay(150); // DHT20 needs >= 100 ms after power-up
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire.setTimeOut(50);
  delay(50);
  dht20Init();

  uint64_t chip = ESP.getEfuseMac();
  char idbuf[32];
  snprintf(idbuf, sizeof idbuf, "iot-%s-%08lX", TEAM_ID, (unsigned long)(chip & 0xFFFFFFFF));
  clientId = idbuf;

  // Startup window: 3 s to type PROVISION or FORGET.
  Serial.println("Type PROVISION (new credentials) or FORGET (erase) within 3 s...");
  String cmd = readLineTimeout(3000);
  cmd.toUpperCase();
  if (cmd == "FORGET") forgetCredentials();

  bool haveCreds = loadCredentials();
  if (cmd == "PROVISION" || !haveCreds) {
    if (!haveCreds) Serial.println("No credentials in NVS yet.");
    runProvisioning();
  } else {
    Serial.println("Credentials loaded from NVS:");
    printCredentials();
  }

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  configureMqtt();
  printHelp();

#if ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t wdt = { .timeout_ms = WDT_TIMEOUT_S * 1000, .idle_core_mask = 0, .trigger_panic = true };
  esp_task_wdt_reconfigure(&wdt);
#else
  esp_task_wdt_init(WDT_TIMEOUT_S, true);
#endif
  esp_task_wdt_add(NULL);                      // hardware watchdog: reboot if loop() ever hangs
  Serial.println("PIR warming up (60 s)...");
}

void loop() {
  esp_task_wdt_reset();
  pollConsole();
  maintainWiFi();
  maintainMqtt();
  mqtt.loop();   // EVERY pass: sends keepalive pings, reads incoming packets

  uint32_t now = millis();
  samplePir(now);

  static uint32_t lastDoor = 0, lastEnv = 0, lastPub = 0, lastDbg = 0;
  if (every(DOOR_SAMPLE_MS, lastDoor)) sampleDoor(now);
  if (every(ENV_SAMPLE_MS, lastEnv))   sampleEnv();

  flushBuffer();

  if (pubNow) { pubNow = false; lastPub = millis(); emitTelemetry(); }
  else if (every(PERIOD_MS, lastPub)) emitTelemetry();

  if (debugOn && every(DEBUG_PRINT_MS, lastDbg)) printSensors();
  delay(5);
}