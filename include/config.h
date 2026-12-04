#pragma once
#include <Arduino.h>

// ============================================================================
// Project-wide settings. Nothing secret lives here: credentials are stored in
// NVS flash (see credentials.h) and CA certificates in ca_certs.h.
// Items marked TODO(verify) depend on your physical setup: check them.
// ============================================================================

#define TEAM_ID "T01"   // your team number from Canvas

// MQTT topics: iot/<TEAM_ID>/...
constexpr const char* TOPIC_TELEMETRY = "iot/" TEAM_ID "/telemetry";      // signed JSON payload
constexpr const char* TOPIC_SIG       = "iot/" TEAM_ID "/telemetry/sig";  // signature of the payload
constexpr const char* TOPIC_PUBKEY    = "iot/" TEAM_ID "/pubkey";         // retained device public key
constexpr const char* TOPIC_STATUS    = "iot/" TEAM_ID "/status";         // retained online/offline

namespace pins {
constexpr uint8_t I2C_SDA   = 32;   // DHT20 + ATECC608A share this bus
constexpr uint8_t I2C_SCL   = 33;
constexpr uint8_t DHT_PWR   = 13;   // GPIO used as the DHT20's 3.3 V supply
constexpr uint8_t ATECC_PWR = 14;   // only driven if cfg::ATECC_POWERED_BY_GPIO
constexpr uint8_t TRIG      = 25;   // HC-SR04 TRIG
constexpr uint8_t ECHO      = 26;   // HC-SR04 ECHO (through the 5 V -> 3.3 V divider!)
constexpr uint8_t PIR       = 27;   // motion sensor OUT
}  // namespace pins

namespace cfg {

// ---------------- Connectivity ----------------
constexpr uint16_t MQTT_PORT         = 8883;    // MQTT over TLS
constexpr uint16_t MQTT_KEEPALIVE_S  = 15;      // broker declares us dead after ~1.5 x this
constexpr uint16_t MQTT_BUFFER_BYTES = 512;     // telemetry JSON, or a 128-char signature message
constexpr uint32_t WIFI_RETRY_MS     = 20000;   // call WiFi.begin() again if still down
constexpr uint32_t BACKOFF_START_MS  = 1000;    // first MQTT retry after 1 s ...
constexpr uint32_t BACKOFF_MAX_MS    = 30000;   // ... doubling up to 30 s

// TLS certificate validity dates are checked against the clock, so the clock must be
// synced (NTP) BEFORE the first TLS handshake. Anything before this epoch = not synced.
constexpr const char* NTP_SERVER_1   = "pool.ntp.org";
constexpr const char* NTP_SERVER_2   = "time.nist.gov";
constexpr uint32_t    MIN_VALID_EPOCH = 1700000000UL;   // Nov 2023

// Publish period (heartbeat). Every state CHANGE is also published immediately.
//   86,400,000 / 10,000 = 8,640 messages/day, 25,920 over the 72 h reliability test.
constexpr uint32_t PERIOD_MS = 10000;

// ---------------- Secure element (ATECC608A) ----------------
constexpr uint8_t ATECC_I2C_ADDR        = 0x60;   // TODO(verify): default ATECC608A address
constexpr bool    ATECC_POWERED_BY_GPIO = false;  // TODO(verify): true if its VCC is on pins::ATECC_PWR

// ---------------- Sensing / occupancy ----------------
constexpr uint8_t  DHT20_ADDR      = 0x38;
constexpr uint32_t DOOR_SAMPLE_MS  = 250;
constexpr uint32_t ENV_SAMPLE_MS   = 5000;     // temp/humidity
constexpr uint32_t PIR_WARMUP_MS   = 60000;    // ignore the PIR while it warms up
constexpr uint32_t DEBUG_PRINT_MS  = 2000;

// Door counts as CLOSED when the distance is between 1 cm and this value.
// TODO(verify): type SENSORS (or DEBUG) and read dist with the door open and closed.
constexpr float    DOOR_CLOSED_MAX_CM = 15.0f;
constexpr uint32_t DOOR_DEBOUNCE_MS   = 1000;

// Motion right after the door closes is ignored (person leaving / door moving).
constexpr uint32_t MOTION_IGNORE_AFTER_CLOSE_MS = 4000;
// Door closed and no motion for this long -> "uncertain" (someone may be sitting still).
constexpr uint32_t STALE_MOTION_MS = 5UL * 60UL * 1000UL;

// Shower detection: a rise over a slow baseline. Humidity is preferred; if the humidity
// sensor is saturated/faulty (reads NaN), fall back to a temperature rise.
constexpr float HUM_RISE_ENTER    = 8.0f;     // %RH above baseline
constexpr float HUM_RISE_EXIT     = 4.0f;
constexpr float HUM_ALPHA         = 0.0025f;  // per 5 s sample: ~30 min time constant
constexpr bool  USE_TEMP_FALLBACK = true;
constexpr float TEMP_RISE_ENTER   = 2.0f;     // deg C above baseline
constexpr float TEMP_RISE_EXIT    = 1.0f;
constexpr float TEMP_ALPHA        = 0.0025f;

// ---------------- Reliability ----------------
constexpr int     WDT_TIMEOUT_S          = 30;
constexpr uint8_t DHT_FAILS_BEFORE_RESET = 5;    // consecutive failures -> power-cycle the DHT20
constexpr uint8_t OUTBOX_SLOTS           = 60;   // offline buffer: last 60 messages (~10 min)
constexpr size_t  MSG_MAX                = 320;  // max telemetry JSON length

// ---------------- Storage ----------------
constexpr const char* NVS_NAMESPACE = "iot-proj";   // max 15 characters

}  // namespace cfg
