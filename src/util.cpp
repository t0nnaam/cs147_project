#include "util.h"
#include <time.h>
#include <esp_system.h>
#include "config.h"

bool every(uint32_t periodMs, uint32_t& last) {
  const uint32_t now = millis();
  if (now - last >= periodMs) { last = now; return true; }
  return false;
}

String readLineTimeout(uint32_t ms) {
  String s;
  const uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    while (Serial.available()) {
      const char c = (char)Serial.read();
      if (c == '\r') continue;
      if (c == '\n') { s.trim(); return s; }
      s += c;
    }
    delay(5);
  }
  s.trim();
  return s;
}

String askLine(const char* prompt) {
  Serial.println(prompt);
  String s;
  while (true) {
    while (!Serial.available()) delay(10);
    const char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') { s.trim(); return s; }
    s += c;
  }
}

String cleanHost(String h) {
  h.trim();
  int i = h.indexOf("://");
  if (i >= 0) h = h.substring(i + 3);
  i = h.indexOf('/');
  if (i >= 0) h = h.substring(0, i);
  i = h.indexOf(':');
  if (i >= 0) h = h.substring(0, i);
  return h;
}

String masked(const String& s) {
  if (s.length() == 0) return String("(empty)");
  return String("******** (") + String((unsigned)s.length()) + " chars)";
}

void toHex(const uint8_t* data, size_t len, char* out) {
  static const char* digits = "0123456789abcdef";
  for (size_t i = 0; i < len; i++) {
    out[2 * i]     = digits[data[i] >> 4];
    out[2 * i + 1] = digits[data[i] & 0x0F];
  }
  out[2 * len] = '\0';
}

const char* resetReasonStr() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return "poweron";
    case ESP_RST_SW:        return "software";
    case ESP_RST_PANIC:     return "panic";
    case ESP_RST_INT_WDT:   return "int_wdt";
    case ESP_RST_TASK_WDT:  return "task_wdt";
    case ESP_RST_WDT:       return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT:  return "brownout";
    default:                return "other";
  }
}

bool clockSynced() { return time(nullptr) > (time_t)cfg::MIN_VALID_EPOCH; }

uint32_t epochOrZero() { return clockSynced() ? (uint32_t)time(nullptr) : 0; }
