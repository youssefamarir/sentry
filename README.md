# SENTRY — Smart Environmental & Network Threat Monitoring

SENTRY watches the network closets (IDF/MDF rooms) that a building's switches and
servers live in — rooms that are usually hot, closed, and unmonitored. An ESP32-S3
sensor node sits in the rack, tracks the environment, works out which switch and port
it is plugged into, and reports to a Raspberry Pi hub. A technician sees a problem
before the equipment fails.

Built for **UCF Senior Design (EEL 4914, Group 2)**. This is the complete system on
the team's custom PCB — the successor to the earlier solo prototype.

## How it works

- **Node** (`node/`) — ESP32-S3 firmware in C on ESP-IDF, LVGL touchscreen UI.
  Reads temperature/humidity/pressure/air-quality from a BME688, runs Ethernet
  (W5500) and Wi-Fi at once, discovers the switch and port over LLDP/CDP/FDP, keeps
  30 days of history, serves a local web dashboard, and publishes to the hub over MQTT.
  This build adds a camera and on-device face unlock.
- **Hub** (`hub/`) — Raspberry Pi: a Mosquitto broker, a Python ingest service, a
  SQLite store, a PyQt5 touchscreen dashboard, and a Flask web dashboard. New nodes
  appear automatically when they start publishing.

## Repo layout

| Folder | What it is |
|---|---|
| `node/` | ESP32-S3 sensor-node firmware (C / ESP-IDF / LVGL) — see `node/README.md` |
| `hub/`  | Raspberry Pi hub (Python / Mosquitto / SQLite) — see `hub/README.md` |

## Credentials

Nothing secret is committed. The node reads Wi-Fi, MQTT and the weather key from
`node/src/secrets.h` (copy `secrets.example.h`), and the hub reads the weather key
from the `OWM_API_KEY` environment variable. Both are git-ignored / default to off.

## My role

I developed the sensor-node firmware and the LVGL touchscreen interface, and built the
Raspberry Pi hub software (ingest, storage, and both dashboards). SENTRY is a UCF
Senior Design Group 2 project; hardware and PCB work was shared with the team.
