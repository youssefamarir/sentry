# SENTRY | Communications Closet Environmental Monitor

**Skills shown:** ESP32-S3 firmware in C (ESP-IDF), I2C and SPI drivers, Ethernet and Wi-Fi, LLDP/CDP parsing, MQTT, LVGL touchscreen UI, PCB design, Python back end on a Raspberry Pi.

I built SENTRY to answer two questions when a communications closet heats up. How quickly is the temperature changing, and which switch is the sensor connected to?

I designed and prototyped the hardware, wrote the ESP32-S3 firmware and LVGL touchscreen interface, and built the Raspberry Pi software for data collection, storage and display. This is my personal build.

## Hardware in operation

> **Privacy note** — Black boxes hide Wi-Fi and device names, network addresses, connection settings and administrator status for privacy. The sensor readings are unchanged.

[![SENTRY central hub and sensor node beside a reference display](docs/photos/hub-and-node.png)](docs/photos/hub-and-node.png)

The Raspberry Pi hub (top) and ESP32-S3 node (bottom) both show **80.2 °F and 54% relative humidity**. The separate meter in front shows the same values.

| Inside the sensor node | Humidity warning |
| --- | --- |
| [![Open enclosure showing the powered PCB and display wiring](docs/photos/inside-node.png)](docs/photos/inside-node.png) | [![Node showing a high-humidity forecast next to a separate meter](docs/photos/humidity-warning.png)](docs/photos/humidity-warning.png) |
| The open enclosure shows the custom PCB, battery holder, Ethernet connector and wiring to the front panel. | The node displays 79.1 °F and 62% RH, alongside a forecast of high humidity in about nine minutes. The meter reads 79.1 °F and 61% RH. |

These side-by-side readings are spot checks. They do not establish sensor accuracy across the full operating range.

[![SENTRY touchscreen displaying a critical smoke alert](docs/photos/smoke-alert.png)](docs/photos/smoke-alert.png)

During the demonstration, the touchscreen displayed **CRITICAL – SMOKE DETECTED**. SENTRY is an environmental monitoring project and does not replace a certified smoke alarm.


## Web dashboard

The images below show the [node web app](node/web/app.html) running offline with sample data. They illustrate the interface and do not represent measurements from a live installation.

![Overview with temperature, humidity, air quality, smoke, pressure and Wi-Fi cards](overview.png)

The Network tab puts connection details beside the Wi-Fi selector and diagnostic controls.

![Network screen with demonstration connection details](network.png)

## Touchscreen

The [LVGL implementation](node/src/ui_v6.inc) defines 16 pages on the device.

| Task | Pages |
| --- | --- |
| Check room status | Home, Warnings |
| Inspect sensor readings | Temperature, Humidity, Pressure, Air quality, Smoke |
| Trace a connection | Ethernet, Switch, Wi-Fi, Hub |
| Configure and maintain the node | Email alerts, Tools, Settings, Calibration, System |

[Portfolio](https://youssefamarir.github.io/#sentry) · [Firmware](node/) · [Hub software](hub/) · [PCB files](hardware/main-board/)

## How it works

- **Node** (`node/`) — ESP32-S3 firmware in C on ESP-IDF, LVGL touchscreen UI.
  Reads temperature/humidity/pressure/raw gas resistance from a BME688, runs Ethernet
  (W5500) and Wi-Fi at once, discovers the switch and port over LLDP/CDP/FDP, keeps
  30 days of history, serves a local web dashboard, and publishes to the hub over MQTT.
  This build adds a camera and on-device face unlock.
- **Hub** (`hub/`) — Raspberry Pi: a Mosquitto broker, a Python ingest service, a
  SQLite store, a PyQt5 touchscreen dashboard, and a Flask web dashboard. New nodes
  appear automatically when they start publishing.

## Build history

| Version | When | Hardware | What it proved |
| --- | --- | --- | --- |
| Prototype | Jan 2026 | Waveshare ESP32-S3-ETH, 1.28" GC9A01 round touchscreen (CST816S touch), external BME688 | Sensor readings, W5500 Ethernet and Wi-Fi together, LLDP/CDP switch discovery and MQTT to the hub |
| Current | 2026 | Custom main board (ESP32-S3-WROOM-1), 4" ST7796S display with XPT2046 touch, BME688, MQ-2 smoke sensor, PoE and battery power | The full node: 16-page UI, smoke sensing, alerts, 30-day history and the web dashboard |

The prototype board was later reused for [Net Ghost](https://github.com/youssefamarir/net-ghost), a handheld network tester built on the same firmware base.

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
