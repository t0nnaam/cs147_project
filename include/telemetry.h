#pragma once
#include <Arduino.h>

// Builds, signs and delivers telemetry. Messages that cannot be delivered right now are
// kept in a RAM outbox (with their signatures) and sent oldest-first after reconnecting.
//
// Wire format (the signature covers the exact bytes of the telemetry payload):
//   TOPIC_TELEMETRY  JSON payload
//   TOPIC_SIG        {"seq":42,"alg":"ES256","sig":"<128 hex chars = r||s>"}
namespace telemetry {

void emit();                  // read sensors, build + sign one message, publish or queue it
void flush();                 // send one queued message (call every loop pass)
void publishPublicKey();      // retained device public key; run after every MQTT connect

size_t queuedCount();
void printStats();            // delivered / queued / signed counters

}  // namespace telemetry
