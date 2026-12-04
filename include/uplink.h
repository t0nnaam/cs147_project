#pragma once
#include <Arduino.h>

// Wi-Fi + NTP + MQTT over TLS with a VERIFIED broker certificate.
// Everything is non-blocking: call update() every loop pass.
namespace uplink {

using ConnectHandler = void (*)();

void begin();                           // needs credentials loaded; sets up Wi-Fi and TLS
void update();                          // Wi-Fi retry, NTP, MQTT reconnect with backoff, mqtt.loop()
void onConnect(ConnectHandler handler); // called after every successful MQTT (re)connect

bool connected();                       // MQTT session is up
bool publish(const char* topic, const char* payload, bool retained = false);
void disconnectCleanly();               // publishes "offline" first (a clean DISCONNECT skips the Last Will)

// "CA WRONG" demo: verify the broker against a root that did not sign its chain.
// The handshake must then fail. Pass false to go back to the real root.
void useWrongCa(bool wrong);
bool usingWrongCa();

// Diagnostics
bool        wifiUp();
int         rssi();                     // 0 when Wi-Fi is down
const char* mqttStateText();
const char* clientId();
uint32_t    reconnects();

}  // namespace uplink
