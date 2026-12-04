#pragma once

namespace board {

// Configure every GPIO, power the DHT20 (and the ATECC608A if it is GPIO-powered) and
// start the shared I2C bus at 100 kHz. Call once, first thing in setup(): the sensor
// drivers and the secure element assume the bus is already running.
void begin();

}  // namespace board
