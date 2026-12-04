#include "secure_element.h"
#include <Wire.h>
#include <SparkFun_ATECCX08a_Arduino_Library.h>
#include <mbedtls/md.h>
#include "config.h"
#include "util.h"

namespace secure_element {
namespace {

ATECCX08A atecc;
bool signingReady = false;      // true only if the chip is locked (provisioned) and we read the key
uint8_t pubKey[64];             // X||Y of the slot 0 key
char serialHex[2 * SERIAL_NUMBER_SIZE + 1] = "";
bool cfgLocked = false, dataLocked = false, slot0Locked = false;

}  // namespace

bool begin() {
  // The library wants a debug stream; Serial2 is never started, so its chatter goes nowhere.
  if (!atecc.begin(cfg::ATECC_I2C_ADDR, Wire, Serial2)) {
    Serial.println("ATECC608A not found on the I2C bus (check wiring/address). Continuing without signing.");
    return false;
  }

  // Reading the configuration zone changes nothing on the chip.
  if (!atecc.readConfigZone(false)) {
    Serial.println("ATECC608A: could not read the configuration zone. Continuing without signing.");
    return false;
  }

  toHex(atecc.serialNumber, SERIAL_NUMBER_SIZE, serialHex);
  cfgLocked   = atecc.configLockStatus;
  dataLocked  = atecc.dataOTPLockStatus;
  slot0Locked = atecc.slot0LockStatus;

  if (!cfgLocked || !dataLocked) {
    printInfo();
    Serial.println("ATECC608A NOT PROVISIONED: ask a TA (do not lock it yourself). Publishing unsigned.");
    return false;
  }

  // GenKey in public mode only computes the public half of the slot 0 key.
  if (!atecc.generatePublicKey(0, false)) {
    Serial.println("ATECC608A: could not read the slot 0 public key. Continuing without signing.");
    return false;
  }
  memcpy(pubKey, atecc.publicKey64Bytes, sizeof pubKey);

  signingReady = true;
  printInfo();
  return true;
}

bool available() { return signingReady; }

void publicKeyHex(char* out) { toHex(pubKey, sizeof pubKey, out); }

bool sign(const char* payload, char* sigHex) {
  if (!signingReady) return false;

  uint8_t digest[32];
  const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (info == nullptr) return false;
  if (mbedtls_md(info, (const unsigned char*)payload, strlen(payload), digest) != 0) return false;

  if (!atecc.createSignature(digest, 0)) return false;   // atecc.signature = r||s
  toHex(atecc.signature, 64, sigHex);
  return true;
}

void printInfo() {
  Serial.print("ATECC608A serial ");      Serial.println(serialHex);
  Serial.print("  config zone locked: "); Serial.println(cfgLocked   ? "yes" : "no");
  Serial.print("  data/OTP locked   : "); Serial.println(dataLocked  ? "yes" : "no");
  Serial.print("  slot 0 locked     : "); Serial.println(slot0Locked ? "yes" : "no");
  if (signingReady) {
    char hex[2 * sizeof pubKey + 1];
    publicKeyHex(hex);
    Serial.println("Device public key (P-256, X||Y, slot 0):");
    Serial.println(hex);
  }
}

}  // namespace secure_element
