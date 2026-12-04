#pragma once
#include <Arduino.h>

// "Decide" stage: turns raw sensor readings (door distance, PIR, temperature/humidity)
// into one occupancy state for the bathroom.
enum class OccupancyState : uint8_t { Vacant, Occupied, Uncertain, Showering };

const char* stateName(OccupancyState s);

// Immutable copy of everything the telemetry message needs.
struct Reading {
  OccupancyState state = OccupancyState::Vacant;
  bool  doorClosed = false;
  float doorDistCm = -1;         // -1 = no echo
  bool  motion = false;          // PIR right now
  long  motionAgeS = -1;         // seconds since the last counted motion, -1 = none yet
  bool  tempValid = false, humValid = false;
  float tempC = 0, humPct = 0;
  bool  showerFlag = false;
};

namespace occupancy {

void begin();                       // DHT20 init (board::begin() must have run)
void update(uint32_t now);          // call every loop pass: samples sensors, decides the state
Reading reading(uint32_t now);
bool takeStateChange();             // true once after each state change (publish immediately)
void print();                       // one-line sensor dump for the serial console

}  // namespace occupancy
