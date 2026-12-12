# SENTRY — Smart Environmental & Network Threat Monitoring

SENTRY watches the network closets (IDF/MDF rooms) that a building's switches and
servers live in — rooms that are usually hot, closed, and unmonitored. An ESP32-S3
sensor node sits in the rack, tracks the environment, works out which switch and port
it is plugged into, and reports to a Raspberry Pi hub. A technician sees a problem
before the equipment fails.

Built for **UCF Senior Design (EEL 4914, Group 2)**. The repository includes the
sensor-node firmware, Raspberry Pi hub software and the team's custom PCB design
assets, following the earlier solo prototype.

## How it works

- **Node** (`node/`) — ESP32-S3 firmware in C on ESP-IDF, LVGL touchscreen UI.
  Reads temperature/humidity/pressure/raw gas resistance from a BME688, runs Ethernet
  (W5500) and Wi-Fi at once, discovers the switch and port over LLDP/CDP/FDP, keeps
  30 days of history, serves a local web dashboard, and publishes to the hub over MQTT.
  This build adds a camera and on-device face unlock.
- **Hub** (`hub/`) — Raspberry Pi: a Mosquitto broker, a Python ingest service, a
  SQLite store, a PyQt5 touchscreen dashboard, and a Flask web dashboard. New nodes
  appear automatically when they start publishing.

## Custom main-board PCB

![SENTRY main-board routing overview](hardware/main-board/images/routing-overview.svg)

The supplied Fusion Electronics board revision is now included as its original
`.fbrd` archive and the unmodified EAGLE 9.7 XML board stored inside it. It has
**97 placed components, 98 signals, 132 vias and a 160 × 135.56 mm outline**.
The design includes an ESP32-S3-WROOM-1-N16R8, W5500 Ethernet, TCA9548A I2C mux,
MCP23017 expander, a Silvertel PoE module footprint, battery-holder footprint,
and sensor/display/camera connections.

The overview is generated from the board coordinates and footprints; copper
pours and exact pad stacks should be inspected in the native CAD. The original
Fusion thumbnail is included too. This upload documents the supplied revision;
it does not claim a new DRC/ERC pass or a newly manufactured/validated board.

See [hardware files, inventory and opening instructions](hardware/main-board/README.md).

## Repo layout

| Folder | What it is |
|---|---|
| `node/` | ESP32-S3 sensor-node firmware (C / ESP-IDF / LVGL) — see `node/README.md` |
| `hub/`  | Raspberry Pi hub (Python / Mosquitto / SQLite) — see `hub/README.md` |
| `hardware/main-board/` | Original Fusion archive, extracted board, preview, inventory and net connections |
| `tools/board_assets.py` | Reproduce and verify the derived PCB documentation |

## Credentials

Nothing secret is committed. The node reads Wi-Fi, MQTT and the weather key from
`node/src/secrets.h` (copy `secrets.example.h`), and the hub reads the weather key
from the `OWM_API_KEY` environment variable. Both are git-ignored / default to off.

## My role

I developed the sensor-node firmware and the LVGL touchscreen interface, and built the
Raspberry Pi hub software (ingest, storage, and both dashboards). SENTRY is a UCF
Senior Design Group 2 project; hardware and PCB work was shared with the team.
