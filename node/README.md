# SENTRY Sensor Node

Firmware for the SENTRY sensor node, an ESP32-S3 device that sits in a network closet (IDF/MDF), watches the environment, identifies the switch port it is plugged into, and reports to a Raspberry Pi hub over MQTT.

Built for UCF Senior Design (EEL 4914, Group 2). Written in C on ESP-IDF with PlatformIO.

## What it does

- Reads temperature, humidity, pressure and gas resistance from a BME688 over I2C
- Touchscreen UI in LVGL: swipeable pages for each reading, network info, Wi-Fi info and switch info
- Ethernet (W5500 over SPI) and Wi-Fi running at the same time
- Switch discovery by parsing raw LLDP, CDP and FDP frames: switch name, port, VLAN, management IP
- Publishes a JSON payload to the hub over MQTT every 3 seconds, with a retained Last Will so the hub knows when a node drops
- 30 days of history (15-minute samples) kept in NVS
- Trend-based warnings, for example "Temp rising: ~12min to HIGH"
- Local web dashboard served from the node over HTTP + WebSocket
- Clock from SNTP and outside weather from OpenWeatherMap

## Hardware

SENTRY custom PCB (ESP32-S3-WROOM-1-N16R8), BME688, MQ-2 and W5500 Ethernet.
The firmware configuration below targets the ST7796S display and XPT2046 touch;
the original prototype used a GC9A01/CST816S round display. The supplied PCB
revision and its connector labels are documented separately in
[hardware/main-board](../hardware/main-board/README.md); confirm the selected
board/display revision against the pin table before assembly.

| Device | Bus | Pins / address |
|---|---|---|
| TCA9548A I2C mux | I2C0 root | SDA 1, SCL 2, 0x70-0x75 (auto-detected) |
| MCP23017 expander | mux ch0 | 0x20 |
| BME688 | mux ch1 | 0x77 or 0x76 (auto-detected; other channels searched as fallback) |
| ST7796S 4" 480x320 display | SPI3 | SCLK 4, MOSI 5, CS 6, DC 7, RST = MCP GPA2, LED = MCP GPA1 |
| XPT2046 touch | bit-bang SPI | T_DIN 47, T_CLK 48, T_DO 15, T_CS = MCP GPA0, T_IRQ = MCP GPB6 |
| W5500 Ethernet | SPI2 | SCLK 13, MISO 12, MOSI 11, CS 14, INT 10, RST 9 |
| MQ-2 smoke | ADC1 | AO on GPIO 8 (15k/10k divider), heater = MCP GPB1 |
| Battery | ADC1 | GPIO 3 (Vbat/2) |
| Buzzer / fan | MCP | GPA4 / GPA3 |
| POE / USB / BAT LEDs | MCP | GPA5 / GPA6 / GPA7, mirror STATUS1-3 on GPB4/GPB3/GPB5 |

Every peripheral is optional. A missing sensor, cable or chip shows a red message on its page and the rest keeps running.

Screen pages (swipe): Home, Temp, Humidity, Pressure, Air Quality, Smoke, Ethernet, Wi-Fi, Switch, System (diagnostics + buzzer test).

Web API: `/` dashboard, `/api/status` JSON, `/api/buzz` test buzzer, `/api/owm?key=...` save weather key, `/history`.

## Build and flash

1. Install VS Code with the PlatformIO extension.
2. Copy `src/secrets.example.h` to `src/secrets.h` and fill in your Wi-Fi, MQTT broker address and OpenWeatherMap key (the key can also be entered on the web dashboard).
3. Set `NODE_ID` in `src/main.c`. It must be unique per node (`closet1`, `closet2`, ...).
4. Build and upload:

```
pio run -t upload
pio device monitor
```

## MQTT topics

| Topic | Payload |
|---|---|
| `sentry/<node_id>/data` | JSON with sensor readings, link state, switch info, Wi-Fi info, uptime |
| `sentry/<node_id>/status` | `online` / `offline` (retained, offline is the Last Will) |

## Project layout

```
src/main.c            firmware (sensors, network, drivers)
src/ui_v6.inc         touchscreen UI (480x320)
src/board.h           pin and address map
src/board_io.c        I2C mux, GPIO expander, buzzer, ADC
src/web_page.h        dashboard page compiled into the firmware
src/web_index.html    source of that page
src/bme68x*           Bosch BME68x sensor API
partitions.csv        3 MB app partition
sdkconfig.defaults    ESP-IDF and LVGL settings
```
