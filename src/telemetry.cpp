#include "telemetry.h"
#include "config.h"
#include "occupancy.h"
#include "secure_element.h"
#include "uplink.h"
#include "util.h"

namespace telemetry {
namespace {

constexpr size_t SIG_MSG_MAX = 200;

// One message plus the state needed to resume a half-finished delivery.
struct Entry {
  char     payload[cfg::MSG_MAX];
  char     sigHex[secure_element::SIG_HEX_LEN + 1];
  uint32_t seq;
  bool     signedOk;       // sigHex is valid
  bool     payloadSent;    // telemetry went out, only the signature is still pending
};

// Fixed-size ring buffer; when full, the oldest message is dropped.
class Outbox {
 public:
  bool   empty() const { return count_ == 0; }
  size_t size()  const { return count_; }
  Entry& front()       { return slots_[head_]; }

  void pop() {
    head_ = (head_ + 1) % cfg::OUTBOX_SLOTS;
    count_--;
  }

  void push(const Entry& e) {
    if (count_ == cfg::OUTBOX_SLOTS) pop();
    slots_[(head_ + count_) % cfg::OUTBOX_SLOTS] = e;
    count_++;
  }

 private:
  Entry   slots_[cfg::OUTBOX_SLOTS];
  uint8_t head_ = 0;
  uint8_t count_ = 0;
};

Outbox   outbox;
uint32_t seqNo = 0;                       // gaps in seq = lost messages
uint32_t delivered = 0, queued = 0, sigOk = 0, sigFail = 0;

// Temp/humidity/distance are JSON null when invalid. "buffered" tells the dashboard that the
// message is NOT being delivered live (it is signed, so it is decided before signing).
void buildPayload(Entry& e, bool buffered) {
  const uint32_t now = millis();
  const Reading r = occupancy::reading(now);

  char tb[16] = "null", hb[16] = "null", db[16] = "null";
  if (r.tempValid)        snprintf(tb, sizeof tb, "%.2f", r.tempC);
  if (r.humValid)         snprintf(hb, sizeof hb, "%.1f", r.humPct);
  if (r.doorDistCm >= 0)  snprintf(db, sizeof db, "%.1f", r.doorDistCm);

  e.seq = ++seqNo;
  snprintf(e.payload, sizeof e.payload,
    "{\"seq\":%lu,\"ts\":%lu,\"state\":\"%s\",\"door_closed\":%s,\"door_dist_cm\":%s,"
    "\"motion\":%s,\"motion_recent_s\":%ld,\"temp_c\":%s,\"humidity_pct\":%s,"
    "\"rssi\":%d,\"uptime_s\":%lu,\"reset_reason\":\"%s\",\"buffered\":%s}",
    (unsigned long)e.seq, (unsigned long)epochOrZero(), stateName(r.state),
    r.doorClosed ? "true" : "false", db,
    r.motion ? "true" : "false", r.motionAgeS, tb, hb,
    uplink::rssi(), (unsigned long)(now / 1000UL), resetReasonStr(), buffered ? "true" : "false");
}

// Sign the exact bytes that will be published. Without a usable chip the message stays unsigned.
void signEntry(Entry& e) {
  if (!secure_element::available()) return;
  if (secure_element::sign(e.payload, e.sigHex)) {
    e.signedOk = true;
    sigOk++;
    Serial.print("SIG "); Serial.println(e.sigHex);
  } else {
    sigFail++;
    Serial.println("SIG FAILED (ATECC608A did not sign)");
  }
}

// Telemetry first, then its signature. If the signature fails after the payload went out,
// the entry remembers that, so a retry never publishes the payload twice.
bool send(Entry& e) {
  if (!e.payloadSent) {
    if (!uplink::publish(TOPIC_TELEMETRY, e.payload, false)) return false;
    e.payloadSent = true;
  }
  if (e.signedOk) {
    char msg[SIG_MSG_MAX];
    snprintf(msg, sizeof msg, "{\"seq\":%lu,\"alg\":\"ES256\",\"sig\":\"%s\"}",
             (unsigned long)e.seq, e.sigHex);
    if (!uplink::publish(TOPIC_SIG, msg, false)) return false;
  }
  return true;
}

}  // namespace

void emit() {
  Entry e = {};
  const bool live = uplink::connected() && outbox.empty();   // keep ordering: live only if outbox is empty
  buildPayload(e, !live);
  Serial.print("PUB "); Serial.println(TOPIC_TELEMETRY);
  Serial.println(e.payload);
  signEntry(e);

  if (live && send(e)) { delivered++; return; }
  queued++;
  outbox.push(e);
}

// After a reconnect, send stored messages oldest first (one per loop pass).
void flush() {
  if (outbox.empty() || !uplink::connected()) return;
  if (send(outbox.front())) {
    outbox.pop();
    delivered++;
  }
}

void publishPublicKey() {
  if (!secure_element::available()) return;
  char hex[2 * 64 + 1];
  secure_element::publicKeyHex(hex);
  uplink::publish(TOPIC_PUBKEY, hex, true);   // retained, so a verifier can find it any time
}

size_t queuedCount() { return outbox.size(); }

void printStats() {
  Serial.print("  delivered/queued: "); Serial.print(delivered); Serial.print("/"); Serial.print(queued);
  Serial.print("  outbox now: ");       Serial.print(outbox.size());
  Serial.print("  signed ok/failed: "); Serial.print(sigOk); Serial.print("/"); Serial.println(sigFail);
}

}  // namespace telemetry
