# RestRoomates

Bathroom occupancy node for shared housing. An ESP32 senses whether the bathroom is
free (door position, motion, shower activity) and publishes it over **Wi-Fi + MQTT/TLS**
to a **EMQX Cloud** broker, where a **Node-RED** dashboard shows it. Same architecture
as Lab 5, with different sensors.

```
PIR + HC-SR04 + DHT20 --> ESP32 --(Wi-Fi, TLS, MQTT :8883)--> EMQX Cloud --> Node-RED dashboard
```

## Hardware

- ESP32 DevKit V1 (course kit)
- DHT20 temperature/humidity (I2C)
- HC-SR04 ultrasonic distance sensor (door)
- PIR motion sensor (VIN, GND, OUT pins)
- ATECC608A secure element (I2C, signs every reading)
- USB power

## Wiring

| Part | Pin | ESP32 |
|---|---|---|
| DHT20 | VDD | GPIO13 (powered from a GPIO) |
| | GND | GND |
| | SDA | GPIO32 |
| | SCL | GPIO33 |
| HC-SR04 | VCC | VIN (5 V) |
| | GND | GND |
| | TRIG | GPIO25 |
| | ECHO | GPIO26 **through a divider** (5 V -> 3.3 V, e.g. 1 kΩ + 2 kΩ to GND) |
| Motion | VIN | VIN (5 V) |
| | GND | GND |
| | OUT | GPIO27 |
| ATECC608A | SDA / SCL | shares the DHT20's I2C bus (GPIO32 / GPIO33), address 0x60. **TODO(verify)** |
| | power | 3.3 V. If you power it from GPIO14 instead, set `ATECC_POWERED_BY_GPIO = true` in `include/config.h` |

## Build and run (PlatformIO, VS Code)

1. **Fill in the root CA(s) in `include/ca_certs.h`** (see the comments there). Until you do, the
   firmware refuses to connect rather than falling back to an unverified link.
   Open this folder, build, upload, open the Serial Monitor at **115200**.
2. First boot asks for credentials over Serial and stores them in NVS flash:
   Wi-Fi SSID/password, EMQX host, MQTT username/password. **Nothing secret is in the code.**
3. Type `PROVISION` within 3 s of boot to re-enter them, or `FORGET` to erase them
   (do this before returning the kit).

Serial commands while running: `HELP`, `STATUS`, `PUB` (publish now), `SENSORS`
(print current readings), `DEBUG` (toggle a reading every 2 s), `PUBKEY` (device public key),
`CA WRONG` / `CA GOOD` (Security Review demo: the TLS handshake must fail with the wrong CA),
`PROVISION`, `FORGET`.

### Calibrate the door
Type `DEBUG` and watch `dist=` with the door open and closed. Set
`DOOR_CLOSED_MAX_CM` in `include/config.h` between the two readings.

## MQTT interface (for the dashboard)

Broker: EMQX Cloud, port 8883 (TLS, certificate verified). Team ID `T01` (change `TEAM_ID` in `include/config.h`).

| Topic | Payload | Notes |
|---|---|---|
| `iot/T01/telemetry` | JSON (below) | every 10 s **and** immediately on a state change; QoS 0, not retained |
| `iot/T01/telemetry/sig` | `{"seq":42,"alg":"ES256","sig":"<128 hex>"}` | ECDSA P-256 signature (r\|\|s) over the **exact bytes** of the telemetry payload with the same `seq` |
| `iot/T01/pubkey` | 128 hex chars (X\|\|Y) | retained; public key of ATECC608A slot 0, republished on every connect |
| `iot/T01/status` | `online` / `offline` | retained; `offline` is the Last Will sent by the broker |

```json
{"seq":42,"ts":1731456000,"state":"occupied","door_closed":true,"door_dist_cm":4.8,
 "motion":true,"motion_recent_s":3,"temp_c":24.60,"humidity_pct":null,
 "rssi":-58,"uptime_s":420,"reset_reason":"poweron","buffered":false}
```

| Field | Meaning |
|---|---|
| `state` | `vacant`, `occupied`, `uncertain` (door closed, no motion for 5 min), `showering` |
| `door_closed`, `door_dist_cm` | debounced door state and raw distance (`null` = no echo) |
| `motion`, `motion_recent_s` | PIR now; seconds since last motion (`-1` = none yet) |
| `temp_c`, `humidity_pct` | `null` if the sensor read failed. **Humidity is currently `null`: our DHT20's humidity channel is saturated/faulty.** |
| `seq` | increments per message; gaps = lost messages |
| `ts` | UTC epoch seconds (`0` until NTP syncs) |
| `buffered` | `true` if the message was not delivered live (queued offline, sent after reconnecting). Its signature is created when the reading is taken, not when it is sent |
| `rssi`, `uptime_s`, `reset_reason` | diagnostics for the 72-hour test |

Dashboard ideas: a big occupancy tile from `state`, temperature chart, door/motion
indicators, and an "offline" alert from `iot/T01/status`.

## How state is decided

- Door open -> **vacant**.
- Door closed + humidity (or temperature, if humidity is faulty) rising over a slow baseline -> **showering**.
- Door closed + motion seen *after* the door closed -> **occupied**.
- Door closed + no motion for 5 minutes -> **uncertain**.
- Door just closed and nothing seen yet -> keep the previous state.

Every state change is published immediately.

## Reliability features (72-hour test)

- Hardware watchdog (30 s), automatic Wi-Fi retry, MQTT reconnect with exponential backoff + jitter.
- Last Will "offline" so the broker reports a dead device.
- Offline buffer: last 60 messages (~10 min) are sent after reconnecting, signatures included.
  It is RAM only, so a reboot loses it; `reset_reason` says why it rebooted.
- MQTT waits for NTP before the first TLS handshake (certificate dates are checked against the clock).
- DHT20 is power-cycled after 5 consecutive failed reads.

## Security

- **TLS with a verified broker**: `setCACert()` checks the chain up to the root in `ca_certs.h` and that
  the certificate name matches the MQTT host. There is no `setInsecure()` path.
- **Credentials** only in NVS flash, typed over Serial. Nothing secret in the repository.
- **Signed readings**: the ATECC608A signs each payload (SHA-256 + ECDSA P-256, key never leaves the chip).
  The firmware only *reads* the chip's configuration: it never writes or locks anything. An unprovisioned
  chip is reported and the node publishes unsigned.
- **No inbound command path**: the device subscribes to nothing. The serial console needs physical access.

## Known limits

- PubSubClient publishes at QoS 0 only.
- The signature proves origin and integrity of a payload, not freshness: a verifier must check `seq`
  (and `ts`) to reject replays.
- No signed firmware updates (no OTA at all): updates need a USB cable.
- Humidity sensor fault: shower detection falls back to temperature.
- `nodered/flows.json` is still the Lab 5 template (team T00, no signature verification).
