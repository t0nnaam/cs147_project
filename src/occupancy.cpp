#include "occupancy.h"
#include <algorithm>
#include <math.h>
#include "config.h"
#include "dht20.h"
#include "util.h"

const char* stateName(OccupancyState s) {
  switch (s) {
    case OccupancyState::Vacant:    return "vacant";
    case OccupancyState::Occupied:  return "occupied";
    case OccupancyState::Uncertain: return "uncertain";
    case OccupancyState::Showering: return "showering";
  }
  return "unknown";
}

namespace occupancy {
namespace {

// A slow-moving average of a signal; "flag" is raised while it sits well above the baseline.
struct Baseline { bool init = false; float base = 0; bool flag = false; };

OccupancyState state = OccupancyState::Vacant;
bool stateChanged = false;

// door
float    distCm = -1;
bool     doorClosed = false;      // debounced
bool     doorCandidate = false;
uint32_t doorCandidateSince = 0, doorChangedMs = 0;
// motion
bool     pirNow = false;
uint32_t lastMotionMs = 0;
bool     motionSinceClose = false;
// environment
bool     tempValid = false, humValid = false;
float    tempC = 0, humPct = 0;
uint8_t  dhtFails = 0;
Baseline humBase, tempBase;
bool     showerFlag = false;

// ---------------- Environment (DHT20) ----------------

void trackBaseline(Baseline& b, float v, float enter, float exit, float alpha) {
  if (!b.init) { b.base = v; b.init = true; }
  const float rise = v - b.base;
  if (!b.flag && rise > enter) b.flag = true;
  else if (b.flag && rise < exit) b.flag = false;
  if (!b.flag) b.base += alpha * (v - b.base);   // baseline only follows when not showering
}

void sampleEnv() {
  float t, h;
  if (dht20::read(t, h)) {
    dhtFails = 0;
    tempValid = true; tempC = t;
    humValid = !isnan(h); humPct = humValid ? h : 0;
    if (humValid) trackBaseline(humBase, h, cfg::HUM_RISE_ENTER, cfg::HUM_RISE_EXIT, cfg::HUM_ALPHA);
    trackBaseline(tempBase, t, cfg::TEMP_RISE_ENTER, cfg::TEMP_RISE_EXIT, cfg::TEMP_ALPHA);
    showerFlag = humValid ? humBase.flag : (cfg::USE_TEMP_FALLBACK && tempBase.flag);
  } else {
    tempValid = false; humValid = false;
    if (++dhtFails >= cfg::DHT_FAILS_BEFORE_RESET) { dhtFails = 0; dht20::powerCycle(); }
  }
}

// ---------------- Door (HC-SR04) ----------------

float readDistanceOnceCm() {   // -1 = no echo
  digitalWrite(pins::TRIG, LOW);  delayMicroseconds(3);
  digitalWrite(pins::TRIG, HIGH); delayMicroseconds(10);
  digitalWrite(pins::TRIG, LOW);
  const unsigned long us = pulseIn(pins::ECHO, HIGH, 25000UL);
  return us == 0 ? -1.0f : us * 0.0343f / 2.0f;
}

float readDistanceCm() {   // median of 3; no echo counts as far away
  constexpr float NO_ECHO = 999.0f;
  float v[3];
  for (float& d : v) {
    const float once = readDistanceOnceCm();
    d = (once < 0) ? NO_ECHO : once;
    delay(10);
  }
  std::sort(v, v + 3);
  return (v[1] >= NO_ECHO) ? -1.0f : v[1];
}

void sampleDoor(uint32_t now) {
  distCm = readDistanceCm();
  const bool rawClosed = (distCm > 1.0f && distCm < cfg::DOOR_CLOSED_MAX_CM);
  if (rawClosed != doorCandidate) { doorCandidate = rawClosed; doorCandidateSince = now; }
  if (doorCandidate != doorClosed && (now - doorCandidateSince) >= cfg::DOOR_DEBOUNCE_MS) {
    doorClosed = doorCandidate;
    doorChangedMs = now;
    motionSinceClose = false;   // fresh start on every door event
    Serial.printf("DOOR: %s\n", doorClosed ? "CLOSED" : "OPEN");
  }
}

// ---------------- Motion (PIR) ----------------

void samplePir(uint32_t now) {
  pirNow = digitalRead(pins::PIR) && now > cfg::PIR_WARMUP_MS;
  if (pirNow && doorClosed && (now - doorChangedMs) > cfg::MOTION_IGNORE_AFTER_CLOSE_MS) {
    lastMotionMs = now;
    motionSinceClose = true;
  }
}

// ---------------- Decision ----------------

//  Door open                                   -> vacant
//  Door closed + humidity/temperature rising   -> showering
//  Door closed + motion since it closed        -> occupied, until STALE_MOTION_MS of silence
//  Door closed + silence for STALE_MOTION_MS   -> uncertain (someone may be sitting still)
//  Door just closed, nothing seen yet          -> keep the previous state
OccupancyState decideState(uint32_t now) {
  if (!doorClosed) return OccupancyState::Vacant;
  if (showerFlag)  return OccupancyState::Showering;

  const uint32_t quietSince = motionSinceClose ? lastMotionMs : doorChangedMs;
  if (motionSinceClose && (now - lastMotionMs) < cfg::STALE_MOTION_MS) return OccupancyState::Occupied;
  if ((now - quietSince) >= cfg::STALE_MOTION_MS) return OccupancyState::Uncertain;
  return state;
}

void updateState(uint32_t now) {
  const OccupancyState next = decideState(now);
  if (next == state) return;
  Serial.printf("STATE: %s -> %s\n", stateName(state), stateName(next));
  state = next;
  stateChanged = true;
}

}  // namespace

void begin() { dht20::init(); }

void update(uint32_t now) {
  static uint32_t lastDoor = 0, lastEnv = 0;
  samplePir(now);
  if (every(cfg::DOOR_SAMPLE_MS, lastDoor)) sampleDoor(now);
  if (every(cfg::ENV_SAMPLE_MS, lastEnv))   sampleEnv();
  updateState(now);
}

Reading reading(uint32_t now) {
  Reading r;
  r.state      = state;
  r.doorClosed = doorClosed;
  r.doorDistCm = distCm;
  r.motion     = pirNow;
  r.motionAgeS = lastMotionMs ? (long)((now - lastMotionMs) / 1000UL) : -1;
  r.tempValid  = tempValid;
  r.tempC      = tempC;
  r.humValid   = humValid;
  r.humPct     = humPct;
  r.showerFlag = showerFlag;
  return r;
}

bool takeStateChange() {
  const bool changed = stateChanged;
  stateChanged = false;
  return changed;
}

void print() {
  Serial.printf("SENSORS: state=%s door=%s dist=%.1f cm pir=%d (raw %d) temp=",
                stateName(state), doorClosed ? "closed" : "open", distCm, pirNow, digitalRead(pins::PIR));
  if (tempValid) Serial.printf("%.2f C", tempC); else Serial.print("n/a");
  Serial.print(" hum=");
  if (humValid) Serial.printf("%.1f %%", humPct); else Serial.print("n/a (sensor saturated/failed)");
  Serial.printf(" shower=%d%s\n", showerFlag, millis() <= cfg::PIR_WARMUP_MS ? " (PIR warming up)" : "");
}

}  // namespace occupancy
