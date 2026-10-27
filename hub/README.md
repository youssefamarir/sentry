# SENTRY Hub — Raspberry Pi

Central hub for the SENTRY environmental / network monitoring nodes.

- **Mosquitto** broker — nodes publish here
- **Touchscreen app** (PyQt5) — native fullscreen dashboard on the Pi's display
- **Web dashboard** (Flask) — remote access at `http://<pi-ip>:8080`
- **SQLite** — 30 days of history + an event log, auto-pruned

Works with one node today; the second node appears automatically when it starts
publishing. No hub config change needed.

---

## 1. Copy to the Pi

From your PC:

```bash
scp -r sentry-hub environmentalhub@<pi-ip>:/home/environmentalhub/
```

Or clone/copy the folder to `/home/environmentalhub/sentry-hub`.

## 2. Install

On the Pi:

```bash
cd /home/environmentalhub/sentry-hub
chmod +x install.sh
./install.sh
```

This installs Mosquitto, sets up a venv, and enables both services to start on
boot. It prints the Pi's IP at the end — **you need that for the nodes**.

## 3. Point the nodes at the hub

In the ESP32 firmware (`main.c`), set the broker to the Pi's IP:

```c
#define NODE_ID     "closet1"                      // "closet2" on the second node
#define MQTT_BROKER "mqtt://192.168.10.177:1883"   // <-- your Pi
```

Rebuild and flash. Within a few seconds the node appears on the hub.

---

## Using it

**Touchscreen** — starts automatically on boot, fullscreen.

- **Overview** — one card per node. Tap a card for detail.
- **Detail** — gauges (°F / % / inHg / AQI), prediction banner, network + switch
  + WiFi panels, 24 h temperature history.
- **Events** — online / offline / predictive-alert log.
- **Nodes** — add a new node, edit its name / location / Ethernet IP / WiFi IP,
  or remove it. A node you add before it exists shows as **PENDING** until it
  first connects, then merges with its live data.

`Esc` leaves fullscreen while you're working on it.

**Web** — `http://<pi-ip>:8080`, same data, plus a JSON API:

| Endpoint | Purpose |
|---|---|
| `GET /api/nodes` | live state of every node |
| `GET /api/node/<id>` | one node |
| `GET /api/history/<id>?hours=24` | stored history |
| `GET /api/events` | event log |
| `POST /api/nodes` | add a node (`{"node","name","location","eth_ip","wifi_ip"}`) |
| `PUT /api/node/<id>` | edit a node |
| `DELETE /api/node/<id>` | remove a node + its history |

---

## Service control

```bash
sudo systemctl status sentry-hub      # touchscreen app
sudo systemctl status sentry-web      # web dashboard
sudo systemctl restart sentry-hub
journalctl -u sentry-hub -f           # live logs
```

## Run manually (for debugging)

```bash
cd /home/environmentalhub/sentry-hub
sudo systemctl stop sentry-hub
./venv/bin/python hub_app.py --windowed     # windowed, not fullscreen
```

---

## How a node reaches the hub

Each node publishes:

| Topic | Payload |
|---|---|
| `sentry/<id>/data` | full JSON state, every ~3 s |
| `sentry/<id>/status` | `online` / `offline` (retained, Last Will) |

The hub subscribes with wildcards (`sentry/+/data`), so **any** node that starts
publishing is picked up automatically — that's why closet2 needs no hub-side
setup.

A node is marked **offline** two ways: its Last Will fires (clean detection when
it drops), or it stops publishing for 20 s (catches a hard power loss).

## Storage

`sentry.db` (SQLite, WAL mode so both apps can use it at once).

- `history` — one row per node every 15 min, pruned past 30 days
- `events` — online / offline / predictive alerts
- `nodes` — your custom closet names

## Troubleshooting

**Node never appears** — check the broker is reachable from the node's network:
```bash
mosquitto_sub -h <pi-ip> -t 'sentry/#' -v
```
If you see nothing, the node isn't publishing (check `MQTT_BROKER` in the
firmware and that the Pi's IP is right).

**Touchscreen app doesn't start on boot** — it needs a display. Check
`journalctl -u sentry-hub -n 50`. If it complains about `DISPLAY`, confirm the
Pi boots to desktop, not console.

---

## Adding a node

Two ways, both work:

**Just flash it.** Set `NODE_ID` in the firmware, point it at the hub, power it
on. It shows up on its own — no hub-side setup. It'll use its node ID as the
display name until you rename it.

**Or register it first** (Nodes tab, on the touchscreen or the web):

| Field | Notes |
|---|---|
| **Node ID** | **Must match `NODE_ID` in that ESP32's firmware.** This is the topic it publishes under. |
| Display name | e.g. "MDF 2 — Building B" |
| Location | optional |
| Ethernet IP | optional |
| WiFi IP | optional |

It appears as **PENDING** until the node actually connects, then merges with the
live data and keeps the name you gave it.

### Why the hub asks for IPs but doesn't need them

The node opens the connection *to* the hub over MQTT, so the hub receives data
without ever knowing the node's address. The IPs are stored so that:

- the hub can **link straight to each node's own web dashboard** (click the IP
  chip on a node card), and
- a technician can see **both addresses** (wired and wireless) at a glance.

Each node reports its live Ethernet and WiFi IPs in its telemetry anyway, so the
hub shows those and falls back to whatever you registered.
