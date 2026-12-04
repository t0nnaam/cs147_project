#include "dht20.h"
#include <Wire.h>
#include <math.h>
#include "config.h"

namespace dht20 {
namespace {

constexpr uint8_t ADDR = cfg::DHT20_ADDR;

uint8_t crc8(const uint8_t* d, uint8_t len) {
  uint8_t crc = 0xFF;
  for (uint8_t i = 0; i < len; i++) {
    crc ^= d[i];
    for (uint8_t b = 0; b < 8; b++) crc = (crc & 0x80) ? (crc << 1) ^ 0x31 : (crc << 1);
  }
  return crc;
}

uint8_t readStatus() {
  Wire.beginTransmission(ADDR);
  Wire.write(0x71);
  if (Wire.endTransmission() != 0) return 0xFF;
  if (Wire.requestFrom(ADDR, (uint8_t)1) != 1) return 0xFF;
  return Wire.read();
}

void resetRegister(uint8_t reg) {   // datasheet init sequence
  uint8_t b[3] = {0, 0, 0};
  Wire.beginTransmission(ADDR);
  Wire.write(reg); Wire.write(0x00); Wire.write(0x00);
  Wire.endTransmission();
  delay(5);
  Wire.requestFrom(ADDR, (uint8_t)3);
  for (uint8_t i = 0; i < 3; i++) b[i] = Wire.read();
  delay(10);
  Wire.beginTransmission(ADDR);
  Wire.write(0xB0 | reg); Wire.write(b[1]); Wire.write(b[2]);
  Wire.endTransmission();
}

}  // namespace

void init() {
  const uint8_t st = readStatus();
  Serial.printf("DHT20: status=0x%02X ", st);
  if ((st & 0x18) != 0x18) {
    Serial.println("(not calibrated, initialising registers)");
    resetRegister(0x1B);
    resetRegister(0x1C);
    resetRegister(0x1E);
    delay(10);
  } else {
    Serial.println("(calibrated)");
  }
}

bool read(float& tempC, float& rh) {
  Wire.beginTransmission(ADDR);
  Wire.write(0xAC); Wire.write(0x33); Wire.write(0x00);
  if (Wire.endTransmission() != 0) return false;
  delay(80);

  uint8_t b[7];
  if (Wire.requestFrom(ADDR, (uint8_t)7) != 7) return false;
  for (uint8_t i = 0; i < 7; i++) b[i] = Wire.read();
  if ((b[0] & 0x80) || crc8(b, 6) != b[6]) return false;   // busy or corrupted

  const uint32_t rawH = ((uint32_t)b[1] << 12) | ((uint32_t)b[2] << 4) | (b[3] >> 4);
  const uint32_t rawT = ((uint32_t)(b[3] & 0x0F) << 16) | ((uint32_t)b[4] << 8) | b[5];
  rh    = (rawH >= 0xFFFF0) ? NAN : rawH * 100.0f / 1048576.0f;
  tempC = rawT * 200.0f / 1048576.0f - 50.0f;
  return true;
}

void powerCycle() {
  Serial.println("DHT20: power-cycling sensor");
  digitalWrite(pins::DHT_PWR, LOW);
  delay(300);
  digitalWrite(pins::DHT_PWR, HIGH);
  delay(150);
  init();
}

}  // namespace dht20
