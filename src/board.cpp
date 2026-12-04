#include "board.h"
#include <Arduino.h>
#include <Wire.h>
#include "config.h"

namespace board {

void begin() {
  pinMode(pins::TRIG, OUTPUT);
  digitalWrite(pins::TRIG, LOW);
  pinMode(pins::ECHO, INPUT);
  pinMode(pins::PIR, INPUT);

  // The DHT20 is powered from a GPIO (an annoying breadboard thing).
  pinMode(pins::DHT_PWR, OUTPUT);
  digitalWrite(pins::DHT_PWR, HIGH);

  if (cfg::ATECC_POWERED_BY_GPIO) {
    pinMode(pins::ATECC_PWR, OUTPUT);
    digitalWrite(pins::ATECC_PWR, HIGH);
  } else {
    pinMode(pins::ATECC_PWR, INPUT);   // leave the pin floating
  }
  delay(150);   // DHT20 needs >= 100 ms after power-up

  Wire.begin(pins::I2C_SDA, pins::I2C_SCL);
  Wire.setClock(100000);   // the ATECC608A wake-up pulse relies on 100 kHz
  Wire.setTimeOut(50);
  delay(50);
}

}  // namespace board
