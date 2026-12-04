#pragma once
#include <Arduino.h>

// Raw-I2C driver for the DHT20 temperature/humidity sensor.
namespace dht20 {

void init();   // datasheet init sequence (call >= 100 ms after power-up)

// Returns true if the read worked. rh is NAN if the humidity channel is saturated
// (raw 0xFFFFF = sensor maximum, i.e. wet/faulty, not a real 100 %).
bool read(float& tempC, float& rh);

void powerCycle();   // cut and restore the sensor's GPIO supply, then re-init

}  // namespace dht20
