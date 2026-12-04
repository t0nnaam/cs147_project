#pragma once

// All the numbers you might want to tune, in one place.
// Items marked TODO(verify) depend on your wiring: check them.

#define TEAM_ID "T01"   // your team number from Canvas

// MQTT topics
#define TOPIC_TELEMETRY "iot/" TEAM_ID "/telemetry"       // JSON payload
#define TOPIC_SIG       "iot/" TEAM_ID "/telemetry/sig"   // signature of that payload
#define TOPIC_PUBKEY    "iot/" TEAM_ID "/pubkey"          // retained device public key
#define TOPIC_STATUS    "iot/" TEAM_ID "/status"          // retained online/offline

// ---------------- Pins ----------------
const int PIN_SDA     = 32;   // I2C: DHT20 and ATECC608A share this bus
const int PIN_SCL     = 33;
const int PIN_DHT_PWR = 13;   // GPIO used as the DHT20's 3.3 V supply
const int PIN_TRIG    = 25;   // HC-SR04 TRIG
const int PIN_ECHO    = 26;   // HC-SR04 ECHO (through the 5 V -> 3.3 V divider!)
const int PIN_PIR     = 27;   // motion sensor OUT

const int DHT20_ADDR = 0x38;
const int ATECC_ADDR = 0x60;  // TODO(verify): also assumes the ATECC608A is powered from 3.3 V, not a GPIO

// ---------------- Network ----------------
const int MQTT_PORT = 8883;                          // MQTT over TLS
const unsigned long PUBLISH_PERIOD_MS = 10000;       // heartbeat (state changes publish at once)
const unsigned long WIFI_RETRY_MS     = 20000;       // call WiFi.begin() again if still down
const unsigned long BACKOFF_START_MS  = 1000;        // MQTT retry delay: 1 s, doubling ...
const unsigned long BACKOFF_MAX_MS    = 30000;       // ... up to 30 s
const unsigned long MIN_VALID_EPOCH   = 1700000000UL; // clock earlier than this = NTP not synced yet

// ---------------- Sensing ----------------
const unsigned long DOOR_SAMPLE_MS = 250;
const unsigned long ENV_SAMPLE_MS  = 5000;     // temperature / humidity
const unsigned long PIR_WARMUP_MS  = 60000;    // ignore the PIR while it warms up

// Door counts as CLOSED when the distance is between 1 cm and this value.
// TODO(verify): read the distance with the door open and closed, pick a value in between.
const float DOOR_CLOSED_MAX_CM = 15.0;
const unsigned long DOOR_DEBOUNCE_MS = 1000;

const unsigned long MOTION_IGNORE_AFTER_CLOSE_MS = 4000;      // door still moving / person leaving
const unsigned long STALE_MOTION_MS = 5UL * 60UL * 1000UL;    // no motion this long -> "uncertain"

// Shower detection: humidity (or temperature if humidity is faulty) rising over a slow average.
const float HUM_RISE_ENTER  = 8.0;    // %RH above the average
const float HUM_RISE_EXIT   = 4.0;
const float HUM_ALPHA       = 0.0025;
const float TEMP_RISE_ENTER = 2.0;    // deg C above the average
const float TEMP_RISE_EXIT  = 1.0;
const float TEMP_ALPHA      = 0.0025;

// ---------------- Reliability ----------------
const int WDT_TIMEOUT_S  = 30;     // reboot if loop() hangs this long
const int DHT_MAX_FAILS  = 5;      // consecutive failed reads -> power-cycle the DHT20
const int OUTBOX_SLOTS   = 60;     // offline buffer: last 60 messages (~10 min)
const int MSG_MAX        = 320;    // max length of one telemetry JSON
