#pragma once
#include <Arduino.h>

// Small, dependency-free helpers shared by all modules.

bool every(uint32_t periodMs, uint32_t& last);     // true once per period (non-blocking timer)

String readLineTimeout(uint32_t ms);               // one line from Serial, or "" on timeout
String askLine(const char* prompt);                // blocks until Enter
String cleanHost(String h);                        // strip scheme, path and port
String masked(const String& s);                    // "******** (12 chars)" for logging secrets

void toHex(const uint8_t* data, size_t len, char* out);   // out needs 2*len+1 chars
const char* resetReasonStr();

bool     clockSynced();                            // true once NTP has set the clock
uint32_t epochOrZero();                            // UTC epoch seconds, 0 if not synced
