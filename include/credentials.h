#pragma once
#include <Arduino.h>

// Wi-Fi and MQTT credentials. They live in NVS flash, typed once over Serial,
// and never appear in the source code or the repository.
struct Credentials {
  String wifiSsid, wifiPass;   // network
  String mqttHost;             // EMQX deployment address (no "mqtts://", no port)
  String mqttUser, mqttPass;   // EMQX client credential (Access Control -> Authentication)
};

namespace credentials {

const Credentials& current();   // stable reference: PubSubClient keeps a pointer into mqttHost

bool load();                    // true if the mandatory fields are present
void forget();                  // erase from NVS and memory
void print();                   // passwords are masked
void provision();               // interactive prompts over Serial, then saves to NVS

}  // namespace credentials
