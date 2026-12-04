// RestRoomates: bathroom occupancy node
//
//   PIR + HC-SR04 + DHT20 --> ESP32 --(Wi-Fi, MQTT over TLS)--> EMQX Cloud --> Node-RED dashboard
//
// Every message is signed by the ATECC608A so the server can prove it came from this device.
// Wi-Fi and MQTT passwords are typed once over Serial and kept in flash (NVS), never in the code.
//
// The file reads top to bottom:
//   1. Globals   2. Helpers   3. Credentials   4. Sensors   5. Occupancy decision
//   6. Signing   7. Wi-Fi + MQTT   8. Telemetry   9. setup() and loop()

#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <esp_task_wdt.h>
#include <esp_system.h>
#include <mbedtls/md.h>
#include <SparkFun_ATECCX08a_Arduino_Library.h>
#include <time.h>
#include "config.h"
#include "ca_certs.h"

// ============================================================
// 1. Globals
// ============================================================

WiFiClientSecure tlsClient;      // encrypted socket
PubSubClient mqtt(tlsClient);    // MQTT runs on top of it
Preferences prefs;               // flash storage for credentials
ATECCX08A atecc;                 // secure element

String wifiSsid, wifiPass, mqttHost, mqttUser, mqttPass;
char clientId[32];
bool caReady = false;            // false while ca_certs.h still holds the placeholder

// Occupancy
enum State { VACANT, OCCUPIED, UNCERTAIN, SHOWERING };
const char* STATE_NAMES[] = {"vacant", "occupied", "uncertain", "showering"};  // TODO showering?
State state = VACANT;
bool stateChanged = false;       // set when the state changes, so loop() publishes at once

// Door (HC-SR04)
float distCm = -1;               // -1 = no echo
bool doorClosed = false;         // debounced
bool doorCandidate = false;
unsigned long doorCandidateSince = 0, doorChangedMs = 0;

// Motion (PIR)
bool pirNow = false;
bool motionSinceClose = false;
unsigned long lastMotionMs = 0;

// Temperature / humidity (DHT20)
bool tempValid = false, humValid = false;
float tempC = 0, humPct = 0;
int dhtFails = 0;
struct Baseline { bool ready; float average; bool rising; };   // slow average + "well above it" flag
Baseline humBase = {false, 0, false}, tempBase = {false, 0, false};
bool showerFlag = false;

// Telemetry
unsigned long seqNo = 0;         // a gap in seq means a lost message
struct Message {
  char payload[MSG_MAX];
  char sig[129];                 // signature as 128 hex characters
  unsigned long seq;
  bool hasSig;
};
Message outbox[OUTBOX_SLOTS];    // messages waiting for the network (ring buffer)
int outHead = 0, outCount = 0;

// Secure element
bool chipReady = false;
char pubKeyHex[129];

// ============================================================
// 2. Helpers
// ============================================================

// Read one line from Serial. timeoutMs = 0 waits forever.
String readLine(unsigned long timeoutMs) {
  String s;
  unsigned long start = millis();
  while (timeoutMs == 0 || millis() - start < timeoutMs) {
    while (Serial.available()) {
      char c = Serial.read();
      if (c == '\r') continue;
      if (c == '\n') { s.trim(); return s; }
      s += c;
    }
    delay(5);
  }
  s.trim();
  return s;
}

String ask(const char* prompt) {
  Serial.println(prompt);
  return readLine(0);
}

String askRequired(const char* prompt) {   // keeps asking until the answer is not empty
  String answer = ask(prompt);
  while (answer.length() == 0) answer = ask(prompt);
  return answer;
}

// "mqtts://abc.emqxsl.com:8883/x" -> "abc.emqxsl.com"
String cleanHost(String h) {
  int i = h.indexOf("://");
  if (i >= 0) h = h.substring(i + 3);
  i = h.indexOf('/');
  if (i >= 0) h = h.substring(0, i);
  i = h.indexOf(':');
  if (i >= 0) h = h.substring(0, i);
  return h;
}

void bytesToHex(const uint8_t* data, int len, char* out) {   // out needs 2*len+1 chars
  const char* digits = "0123456789abcdef";
  for (int i = 0; i < len; i++) {
    out[2 * i] = digits[data[i] >> 4];
    out[2 * i + 1] = digits[data[i] & 0x0F];
  }
  out[2 * len] = 0;
}

const char* resetReason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:  return "poweron";
    case ESP_RST_SW:       return "software";
    case ESP_RST_PANIC:    return "panic";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:      return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    default:               return "other";
  }
}

bool clockSynced() { return time(nullptr) > (time_t)MIN_VALID_EPOCH; }

// ============================================================
// 3. Credentials (saved in flash, typed over Serial)
// ============================================================

bool loadCredentials() {
  prefs.begin("iot-proj", true);   // true = read-only
  wifiSsid = prefs.getString("wifi_ssid", "");
  wifiPass = prefs.getString("wifi_pass", "");
  mqttHost = prefs.getString("mqtt_host", "");
  mqttUser = prefs.getString("mqtt_user", "");
  mqttPass = prefs.getString("mqtt_pass", "");
  prefs.end();
  return wifiSsid.length() > 0 && mqttHost.length() > 0 && mqttUser.length() > 0;
}

void provision() {
  Serial.println("=== Credentials Provisioning: ===");
  wifiSsid = askRequired("Wi-Fi SSID:");
  wifiPass = ask("Wi-Fi password (empty for an open network):");
  mqttHost = cleanHost(askRequired("MQTT host (EMQX address):"));
  mqttUser = askRequired("MQTT username:");
  mqttPass = ask("MQTT password:");

  prefs.begin("iot-proj", false);
  prefs.putString("wifi_ssid", wifiSsid);
  prefs.putString("wifi_pass", wifiPass);
  prefs.putString("mqtt_host", mqttHost);
  prefs.putString("mqtt_user", mqttUser);
  prefs.putString("mqtt_pass", mqttPass);
  prefs.end();
  Serial.println("Saved.");
}

// 3-second window at startup: PROVISION re-enters credentials, FORGET erases them.
void loadOrProvision() {
  Serial.println("Type PROVISION (new credentials) or FORGET (erase) within 3 s...");
  String cmd = readLine(3000);
  cmd.toUpperCase();

  if (cmd == "FORGET") {
    prefs.begin("iot-proj", false);
    prefs.clear();
    prefs.end();
    Serial.println("Credentials erased.");
  }
  bool haveCredentials = loadCredentials();
  if (cmd == "PROVISION" || !haveCredentials) provision();
  Serial.print("Wi-Fi: "); Serial.print(wifiSsid);
  Serial.print("   MQTT: "); Serial.println(mqttHost);
}

// ============================================================
// 4. Sensors
// ============================================================

// ---- DHT20 temperature / humidity over I2C ----

uint8_t dhtCrc(const uint8_t* d, int len) {
  uint8_t crc = 0xFF;
  for (int i = 0; i < len; i++) {
    crc ^= d[i];
    for (int b = 0; b < 8; b++) crc = (crc & 0x80) ? (crc << 1) ^ 0x31 : (crc << 1);
  }
  return crc;
}

void dhtResetRegister(uint8_t reg) {   // part of the datasheet's init sequence
  uint8_t b[3] = {0, 0, 0};
  Wire.beginTransmission(DHT20_ADDR);
  Wire.write(reg); Wire.write(0x00); Wire.write(0x00);
  Wire.endTransmission();
  delay(5);
  Wire.requestFrom((uint8_t)DHT20_ADDR, (uint8_t)3);
  for (int i = 0; i < 3; i++) b[i] = Wire.read();
  delay(10);
  Wire.beginTransmission(DHT20_ADDR);
  Wire.write(0xB0 | reg); Wire.write(b[1]); Wire.write(b[2]);
  Wire.endTransmission();
}

void dhtInit() {
  Wire.beginTransmission(DHT20_ADDR);
  Wire.write(0x71);
  Wire.endTransmission();
  Wire.requestFrom((uint8_t)DHT20_ADDR, (uint8_t)1);
  uint8_t status = Wire.available() ? Wire.read() : 0xFF;
  if ((status & 0x18) != 0x18) {   // not calibrated yet
    dhtResetRegister(0x1B);
    dhtResetRegister(0x1C);
    dhtResetRegister(0x1E);
    delay(10);
  }
}

// true if the read worked. h is NAN if the humidity channel is saturated (wet/faulty sensor).
bool dhtRead(float &t, float &h) {
  Wire.beginTransmission(DHT20_ADDR);
  Wire.write(0xAC); Wire.write(0x33); Wire.write(0x00);
  if (Wire.endTransmission() != 0) return false;
  delay(80);   // measurement time

  uint8_t b[7];
  if (Wire.requestFrom((uint8_t)DHT20_ADDR, (uint8_t)7) != 7) return false;
  for (int i = 0; i < 7; i++) b[i] = Wire.read();
  if ((b[0] & 0x80) || dhtCrc(b, 6) != b[6]) return false;   // busy or corrupted

  uint32_t rawH = ((uint32_t)b[1] << 12) | ((uint32_t)b[2] << 4) | (b[3] >> 4);
  uint32_t rawT = ((uint32_t)(b[3] & 0x0F) << 16) | ((uint32_t)b[4] << 8) | b[5];
  h = (rawH >= 0xFFFF0) ? NAN : rawH * 100.0 / 1048576.0;
  t = rawT * 200.0 / 1048576.0 - 50.0;
  return true;
}

void dhtPowerCycle() {
  Serial.println("DHT20: power-cycling");
  digitalWrite(PIN_DHT_PWR, LOW);
  delay(300);
  digitalWrite(PIN_DHT_PWR, HIGH);
  delay(150);
  dhtInit();
}

// Keeps a slow average of a value; "rising" turns on when the value is well above that average.
// The average only follows the value while it is NOT rising, so a long shower doesn't become "normal".
void updateBaseline(Baseline &b, float value, float enter, float exit, float alpha) {
  if (!b.ready) { b.average = value; b.ready = true; }
  float rise = value - b.average;
  if (!b.rising && rise > enter) b.rising = true;
  else if (b.rising && rise < exit) b.rising = false;
  if (!b.rising) b.average += alpha * (value - b.average);
}

void readEnvironment() {
  float t, h;
  if (dhtRead(t, h)) {
    dhtFails = 0;
    tempValid = true;  tempC = t;
    humValid = !isnan(h);  humPct = humValid ? h : 0;
    if (humValid) updateBaseline(humBase, h, HUM_RISE_ENTER, HUM_RISE_EXIT, HUM_ALPHA);
    updateBaseline(tempBase, t, TEMP_RISE_ENTER, TEMP_RISE_EXIT, TEMP_ALPHA);
    showerFlag = humValid ? humBase.rising : tempBase.rising;   // humidity first, temperature as backup
  } else {
    tempValid = false;
    humValid = false;
    dhtFails++;
    if (dhtFails >= DHT_MAX_FAILS) { dhtFails = 0; dhtPowerCycle(); }
  }
}

// ---- HC-SR04 ultrasonic distance (the door) ----

float readDistanceOnce() {   // -1 = no echo
  digitalWrite(PIN_TRIG, LOW);  delayMicroseconds(3);
  digitalWrite(PIN_TRIG, HIGH); delayMicroseconds(10);
  digitalWrite(PIN_TRIG, LOW);
  unsigned long us = pulseIn(PIN_ECHO, HIGH, 25000UL);
  return us == 0 ? -1.0 : us * 0.0343 / 2.0;
}

float median3(float a, float b, float c) {
  if (a > b) { float t = a; a = b; b = t; }   // now a <= b
  if (b > c) b = c;                           // b = min(b, c)
  return a > b ? a : b;                       // max(a, b) is the median
}

void readDoor() {
  float d[3];
  for (int i = 0; i < 3; i++) {
    d[i] = readDistanceOnce();
    if (d[i] < 0) d[i] = 999;   // no echo counts as "far away"
    delay(60);
  }
  float m = median3(d[0], d[1], d[2]);   // the median ignores one bad reading
  distCm = (m >= 999) ? -1 : m;

  // Debounce: the door only changes state after the reading has been stable for a while.
  unsigned long now = millis();
  bool rawClosed = (distCm > DOOR_CLOSED_MAX_CM);
  if (rawClosed != doorCandidate) { doorCandidate = rawClosed; doorCandidateSince = now; }
  if (doorCandidate != doorClosed && now - doorCandidateSince >= DOOR_DEBOUNCE_MS) {
    doorClosed = doorCandidate;
    doorChangedMs = now;
    motionSinceClose = false;   // start fresh on every door event
    Serial.println(doorClosed ? "DOOR: closed" : "DOOR: open");
  }
}

// ---- PIR motion ----

void readPir() {
  unsigned long now = millis();
  pirNow = digitalRead(PIN_PIR) && now > PIR_WARMUP_MS;
  if (pirNow && doorClosed && now - doorChangedMs > MOTION_IGNORE_AFTER_CLOSE_MS) {
    lastMotionMs = now;
    motionSinceClose = true;
  }
}

// ============================================================
// 5. Occupancy decision
// ============================================================
//   Door open                                  -> vacant
//   Door closed + humidity/temp rising         -> showering
//   Door closed + motion since it closed       -> occupied (until STALE_MOTION_MS of silence)
//   Door closed + silence for STALE_MOTION_MS  -> uncertain (someone may be sitting still)
//   Door just closed, nothing seen yet         -> keep the previous state

void updateState() {
  unsigned long now = millis();
  State next = state;

  if (!doorClosed) {
    next = VACANT;
  } else if (showerFlag) {
    next = SHOWERING;
  } else {
    unsigned long quietSince = motionSinceClose ? lastMotionMs : doorChangedMs;
    if (motionSinceClose && now - lastMotionMs < STALE_MOTION_MS) next = OCCUPIED;
    else if (now - quietSince >= STALE_MOTION_MS) next = UNCERTAIN;
  }

  if (next != state) {
    Serial.print("STATE: "); Serial.print(STATE_NAMES[state]);
    Serial.print(" -> "); Serial.println(STATE_NAMES[next]);
    state = next;
    stateChanged = true;
  }
}

// ============================================================
// 6. Signing with the ATECC608A (private key never leaves the chip)
// ============================================================

void setupChip() {
  // Serial2 is never started, so the library's debug output goes nowhere.
  if (!atecc.begin(ATECC_ADDR, Wire, Serial2)) {
    Serial.println("ATECC608A not found: messages will be unsigned");
    return;
  }
  // Only READ the chip's configuration; never write or lock anything here.
  if (!atecc.readConfigZone(false) || !atecc.configLockStatus || !atecc.dataOTPLockStatus) {
    Serial.println("ATECC608A not provisioned (ask a TA): messages will be unsigned");
    return;
  }
  if (!atecc.generatePublicKey(0, false)) {   // public half of the slot 0 key only
    Serial.println("ATECC608A: could not read the public key: messages will be unsigned");
    return;
  }
  bytesToHex(atecc.publicKey64Bytes, 64, pubKeyHex);
  chipReady = true;
  Serial.print("ATECC608A ready. Public key: "); Serial.println(pubKeyHex);
}

// Signs the exact bytes of the payload. sigHex needs 129 chars. Returns false on failure.
bool signPayload(const char* payload, char* sigHex) {
  uint8_t digest[32];
  const mbedtls_md_info_t* sha256 = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (mbedtls_md(sha256, (const unsigned char*)payload, strlen(payload), digest) != 0) return false;
  if (!atecc.createSignature(digest, 0)) return false;   // signature = r || s, 64 bytes
  bytesToHex(atecc.signature, 64, sigHex);
  return true;
}

// ============================================================
// 7. Wi-Fi + MQTT over TLS
// ============================================================

void maintainWiFi() {
  static bool started = false, ntpStarted = false;
  static unsigned long lastTry = 0;

  if (WiFi.status() == WL_CONNECTED) {
    if (!ntpStarted) {   // TLS checks certificate dates, so we need the real time
      configTime(0, 0, "pool.ntp.org", "time.nist.gov");
      ntpStarted = true;
    }
    return;
  }
  if (!started || millis() - lastTry >= WIFI_RETRY_MS) {
    started = true;
    lastTry = millis();
    Serial.print("Wi-Fi: connecting to "); Serial.println(wifiSsid);
    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
  }
}

void connectMqtt() {
  Serial.print("MQTT: connecting to "); Serial.println(mqttHost);
  // The last two arguments before "offline" make it the Last Will: the broker publishes it
  // if we disappear without saying goodbye.
  bool ok = mqtt.connect(clientId, mqttUser.c_str(), mqttPass.c_str(), TOPIC_STATUS, 1, true, "offline");
  if (!ok) {
    char err[100];
    int code = tlsClient.lastError(err, sizeof(err));   // non-zero if the certificate check failed
    if (code != 0) { Serial.print("TLS error: "); Serial.println(err); }
    Serial.print("MQTT: failed, state "); Serial.println(mqtt.state());
    return;
  }
  Serial.println("MQTT: connected, broker certificate verified");
  mqtt.publish(TOPIC_STATUS, "online", true);                     // retained
  if (chipReady) mqtt.publish(TOPIC_PUBKEY, pubKeyHex, true);     // retained: verifiers can find the key
}

// Reconnects without ever blocking: waits 1 s, then 2 s, 4 s ... up to 30 s between attempts.
void maintainMqtt() {
  static unsigned long lastTry = 0;
  static unsigned long backoff = BACKOFF_START_MS;

  if (mqtt.connected()) { backoff = BACKOFF_START_MS; return; }
  if (!caReady || WiFi.status() != WL_CONNECTED || !clockSynced()) return;
  if (millis() - lastTry < backoff) return;

  lastTry = millis();
  connectMqtt();
  if (!mqtt.connected()) {
    backoff = backoff * 2;
    if (backoff > BACKOFF_MAX_MS) backoff = BACKOFF_MAX_MS;
  }
}

// ============================================================
// 8. Telemetry
// ============================================================

// Fills m.payload with the JSON message. Missing sensor values become JSON null.
void buildPayload(Message &m, bool buffered) {
  unsigned long now = millis();
  char tempStr[16] = "null", humStr[16] = "null", distStr[16] = "null";
  if (tempValid)  snprintf(tempStr, sizeof(tempStr), "%.2f", tempC);
  if (humValid)   snprintf(humStr, sizeof(humStr), "%.1f", humPct);
  if (distCm >= 0) snprintf(distStr, sizeof(distStr), "%.1f", distCm);

  long motionAgeS = lastMotionMs ? (long)((now - lastMotionMs) / 1000) : -1;
  unsigned long ts = clockSynced() ? (unsigned long)time(nullptr) : 0;
  int rssi = (WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : 0;

  m.seq = ++seqNo;
  snprintf(m.payload, sizeof(m.payload),
    "{\"seq\":%lu,\"ts\":%lu,\"state\":\"%s\",\"door_closed\":%s,\"door_dist_cm\":%s,"
    "\"motion\":%s,\"motion_recent_s\":%ld,\"temp_c\":%s,\"humidity_pct\":%s,"
    "\"rssi\":%d,\"uptime_s\":%lu,\"reset_reason\":\"%s\",\"buffered\":%s}",
    m.seq, ts, STATE_NAMES[state], doorClosed ? "true" : "false", distStr,
    pirNow ? "true" : "false", motionAgeS, tempStr, humStr,
    rssi, now / 1000, resetReason(), buffered ? "true" : "false");
}

// Sends the payload, then its signature. Returns true only if both went out.
bool sendMessage(const Message &m) {
  if (!mqtt.publish(TOPIC_TELEMETRY, m.payload)) return false;
  if (!m.hasSig) return true;
  char sigMsg[200];
  snprintf(sigMsg, sizeof(sigMsg), "{\"seq\":%lu,\"alg\":\"ES256\",\"sig\":\"%s\"}", m.seq, m.sig);
  return mqtt.publish(TOPIC_SIG, sigMsg);
}

void pushOutbox(const Message &m) {
  if (outCount == OUTBOX_SLOTS) {          // full: drop the oldest message
    outHead = (outHead + 1) % OUTBOX_SLOTS;
    outCount--;
  }
  outbox[(outHead + outCount) % OUTBOX_SLOTS] = m;
  outCount++;
}

// Take a reading, sign it, and send it (or store it if the network is down).
void publishReading() {
  Message m = {};
  bool live = mqtt.connected() && outCount == 0;   // keep order: only send live if nothing is waiting
  buildPayload(m, !live);
  Serial.println(m.payload);

  if (chipReady) m.hasSig = signPayload(m.payload, m.sig);   // sign BEFORE storing, so stored messages stay signed
  if (live && sendMessage(m)) return;
  pushOutbox(m);
}

// After a reconnect, send stored messages oldest first (one per loop pass).
void sendOutbox() {
  if (outCount == 0 || !mqtt.connected()) return;
  if (sendMessage(outbox[outHead])) {
    outHead = (outHead + 1) % OUTBOX_SLOTS;
    outCount--;
  }
}

// ============================================================
// 9. setup() and loop()
// ============================================================

void startWatchdog() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  esp_task_wdt_config_t cfg = { .timeout_ms = WDT_TIMEOUT_S * 1000, .idle_core_mask = 0, .trigger_panic = true };
  esp_task_wdt_reconfigure(&cfg);
#else
  esp_task_wdt_init(WDT_TIMEOUT_S, true);
#endif
  esp_task_wdt_add(NULL);   // reboot if loop() ever stops running
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.print("=== RestRoomates, team "); Serial.print(TEAM_ID);
  Serial.print(", reset reason: "); Serial.println(resetReason());

  // Pins
  pinMode(PIN_TRIG, OUTPUT);
  digitalWrite(PIN_TRIG, LOW);
  pinMode(PIN_ECHO, INPUT);
  pinMode(PIN_PIR, INPUT);
  
  pinMode(PIN_DHT_PWR, OUTPUT);
  digitalWrite(PIN_DHT_PWR, HIGH);   // the DHT20 is powered from this pin
  delay(150);                        // DHT20 needs 100 ms after power-up
  
  // ATECC608A power from GPIO14 (D14 rail)
  pinMode(14, OUTPUT);
  digitalWrite(14, HIGH);
  // small delay to let the chip power up
  delay(10);

  // I2C bus shared by the DHT20 and the ATECC608A
  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(100000);             // the ATECC608A needs the slow 100 kHz bus
  Wire.setTimeOut(50);
  
  dhtInit();
  setupChip();                       // never stops the boot: unsigned data beats no data

  loadOrProvision();

  // Unique client id per board
  snprintf(clientId, sizeof(clientId), "iot-%s-%08lX", TEAM_ID, (unsigned long)(ESP.getEfuseMac() & 0xFFFFFFFF));

  // TLS: verify the broker against our root CA. There is no "insecure" fallback.
  if (strstr(ROOT_CA_PEM, "PASTE") != NULL) {
    Serial.println("TLS: put the root CA in include/ca_certs.h. Will not connect without it.");
  } else {
    tlsClient.setCACert(ROOT_CA_PEM);
    caReady = true;
  }

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  mqtt.setServer(mqttHost.c_str(), MQTT_PORT);   // keeps a pointer to mqttHost: don't modify it later
  mqtt.setKeepAlive(15);
  mqtt.setSocketTimeout(5);
  mqtt.setBufferSize(512);

  startWatchdog();                   // after provisioning, which waits for the keyboard
  Serial.println("PIR warming up (60 s)...");
}

void loop() {
  esp_task_wdt_reset();

  // Network housekeeping, EVERY pass: keeps Wi-Fi, TLS and the MQTT keepalive alive
  maintainWiFi();
  maintainMqtt();
  mqtt.loop();

  // Sensors
  static unsigned long lastDoor = 0, lastEnv = 0, lastPublish = 0;
  readPir();
  if (millis() - lastDoor >= DOOR_SAMPLE_MS) { lastDoor = millis(); readDoor(); }
  if (millis() - lastEnv >= ENV_SAMPLE_MS)   { lastEnv = millis();  readEnvironment(); }
  updateState();

  // Publish: immediately on a state change, otherwise every PUBLISH_PERIOD_MS
  sendOutbox();
  if (stateChanged || millis() - lastPublish >= PUBLISH_PERIOD_MS) {
    stateChanged = false;
    lastPublish = millis();
    publishReading();
  }

  delay(5);
}
