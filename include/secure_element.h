#pragma once
#include <Arduino.h>

// ATECC608A: signs every telemetry payload with the device key in slot 0 (ECDSA P-256).
// The private key never leaves the chip. This module only READS the chip's configuration:
// it never writes the config zone and never locks anything. A chip that is not
// provisioned is reported, not "fixed", and the device keeps publishing unsigned.
namespace secure_element {

constexpr size_t SIG_HEX_LEN = 128;   // r||s = 64 bytes

bool begin();        // true if signing is available (needs board::begin() first)
bool available();

// Public key of slot 0 as 128 hex chars (X||Y); out needs 129 bytes.
void publicKeyHex(char* out);

// Sign the exact payload bytes (SHA-256, then ECDSA on the chip).
// sigHex needs SIG_HEX_LEN + 1 bytes. Returns false on any error.
bool sign(const char* payload, char* sigHex);

void printInfo();    // serial number, lock flags, public key

}  // namespace secure_element
