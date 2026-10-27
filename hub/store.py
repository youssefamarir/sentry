"""
SENTRY Hub - data store (v8.0 compatible).
Maintains live state, SQLite history, and rolling ring buffers.
Handles qualitative smoke detection, suppresses IAQ numerical data during smoke events,
and normalizes pressure readings to inHg (2 decimal places).
"""
import sqlite3
import threading
import time
import os
import subprocess

DB_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "sentry.db")
OFFLINE_TIMEOUT = 45
HISTORY_INTERVAL = 15 * 60
SHORT_SAMPLE_INTERVAL = 10
MAX_SHORT_POINTS = 60


def parse_pressure_inhg(payload):
    """Returns pressure normalized to inHg (2 decimal places)."""
    raw_p = payload.get("pres")
    if raw_p is not None:
        try:
            val = float(raw_p)
            return round(val / 25.4, 2) if val > 100.0 else round(val, 2)
        except (ValueError, TypeError):
            pass

    raw_mm = payload.get("pres_mmhg") or payload.get("mmhg")
    if raw_mm is not None:
        try:
            val = float(raw_mm)
            return round(val / 25.4, 2)
        except (ValueError, TypeError):
            pass

    return None


def is_smoke_active(payload):
    """Determines qualitative smoke status accurately without substring false alarms."""
    # 1. Explicit boolean flag
    alarm = payload.get("smoke_alarm")
    if alarm is True or str(alarm).lower() == "true":
        return True

    # 2. Explicit string checks
    state = str(payload.get("smoke_state", "")).strip().upper()
    if state in ("CLEAR", "NO SMOKE", "NO SMOKE DETECTED", "WARMING UP", "CLEAR OF SMOKE", "", "NONE", "NORMAL"):
        return False
    if "SMOKE DETECTED" in state or state == "SMOKE":
        return True

    # 3. Numeric check: 0 is clean air, > 0 is smoke event
    raw_smoke = payload.get("smoke")
    try:
        if raw_smoke is not None and float(raw_smoke) > 0:
            return True
    except (ValueError, TypeError):
        pass

    return False


class NodeState:
    def __init__(self, node_id):
        self.node_id = node_id
        self.display_name = node_id
        self.location = ""
        self.eth_ip = ""
        self.wifi_ip = ""
        self.notes = ""
        self.registered = False
        self.last_seen = 0
        self.online = False
        self.data = {}
        self.last_history_write = 0
        self.latency_ms = None

        self.last_slot = -1
        self.buf_10m = {
            "temp": [],
            "hum": [],
            "pres": [],
            "iaq": [],
            "aqi": [],
            "smoke": []
        }

    def update(self, payload):
        self.data = dict(payload)
        now = time.time()
        self.last_seen = now
        self.online = True

        smoke_active = is_smoke_active(payload)
        self.data["smoke_detected"] = smoke_active

        if smoke_active or payload.get("air") == "poor_smoke":
            self.data["iaq"] = None
            self.data["gas"] = None
            self.data["air_status"] = "POOR (Smoke)"
        else:
            self.data["iaq"] = payload.get("iaq") if payload.get("iaq") is not None else payload.get("gas")
            self.data["gas"] = self.data["iaq"]
            self.data["air_status"] = "Normal"

        current_slot = int(now // SHORT_SAMPLE_INTERVAL)
        if current_slot != self.last_slot:
            self.last_slot = current_slot
            t = payload.get("temp")
            h = payload.get("hum")
            p = parse_pressure_inhg(payload)

            a = None if smoke_active else self.data.get("iaq")
            s = 1.0 if smoke_active else 0.0

            for k, val in (("temp", t), ("hum", h), ("pres", p), ("iaq", a), ("aqi", a), ("smoke", s)):
                try:
                    fval = float(val) if val is not None else None
                except (ValueError, TypeError):
                    fval = None

                b = self.buf_10m[k]
                b.append(fval)
                if len(b) > MAX_SHORT_POINTS:
                    b.pop(0)

    def check_timeout(self):
        if self.online and (time.time() - self.last_seen) > OFFLINE_TIMEOUT:
            self.online = False
            self.latency_ms = None

    def live_eth_ip(self):
        return self.data.get("ip") or self.eth_ip or ""

    def live_wifi_ip(self):
        return self.data.get("wip") or self.wifi_ip or ""

    def get_10m_stats(self, key):
        pts = [x for x in self.buf_10m.get(key, []) if x is not None]
        if not pts:
            return {"min": None, "avg": None, "max": None, "pts": []}

        return {
            "min": min(pts),
            "avg": sum(pts) / len(pts),
            "max": max(pts),
            "pts": list(self.buf_10m.get(key, []))
        }

    def to_dict(self):
        d = dict(self.data)
        pres_inhg = parse_pressure_inhg(self.data)
        if pres_inhg is not None:
            d["pres"] = pres_inhg

        d.update({
            "node": self.node_id,
            "name": self.display_name,
            "location": self.location,
            "notes": self.notes,
            "registered": self.registered,
            "online": self.online,
            "last_seen": self.last_seen,
            "eth_ip": self.live_eth_ip(),
            "wifi_ip": self.live_wifi_ip(),
            "url_ip": self.live_eth_ip() or self.live_wifi_ip(),
            "seen_ever": bool(self.data),
            "latency_ms": self.latency_ms,
        })
        return d


class Store:
    def __init__(self):
        self.nodes = {}
        self.lock = threading.Lock()
        self._init_db()
        self._load_registered()
        self._start_ping_thread()

    def _init_db(self):
        con = sqlite3.connect(DB_PATH)
        con.execute("PRAGMA journal_mode=WAL")
        cur = con.cursor()
        cur.execute("""CREATE TABLE IF NOT EXISTS history (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            node TEXT NOT NULL, ts INTEGER NOT NULL,
            temp REAL, hum REAL, pres REAL, aqi INTEGER, smoke REAL)""")
        cur.execute("CREATE INDEX IF NOT EXISTS idx_hist ON history(node, ts)")
        cur.execute("""CREATE TABLE IF NOT EXISTS events (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            node TEXT NOT NULL, ts INTEGER NOT NULL,
            kind TEXT, message TEXT)""")
        cur.execute("""CREATE TABLE IF NOT EXISTS nodes (
            node       TEXT PRIMARY KEY,
            name       TEXT,
            location   TEXT,
            eth_ip     TEXT,
            wifi_ip    TEXT,
            notes      TEXT,
            registered INTEGER DEFAULT 0)""")
        con.commit()
        con.close()

    def _conn(self):
        con = sqlite3.connect(DB_PATH, timeout=5)
        con.execute("PRAGMA journal_mode=WAL")
        return con

    def _load_registered(self):
        con = self._conn()
        rows = con.execute("SELECT node, name, location, eth_ip, wifi_ip, notes, registered FROM nodes").fetchall()
        con.close()
        for node, name, loc, eth, wifi, notes, reg in rows:
            st = NodeState(node)
            st.display_name = name or node
            st.location = loc or ""
            st.eth_ip = eth or ""
            st.wifi_ip = wifi or ""
            st.notes = notes or ""
            st.registered = bool(reg)
            self.nodes[node] = st

    def _persist(self, st):
        con = self._conn()
        con.execute("""INSERT INTO nodes
            (node, name, location, eth_ip, wifi_ip, notes, registered)
            VALUES (?,?,?,?,?,?,?)
            ON CONFLICT(node) DO UPDATE SET
                name=excluded.name, location=excluded.location,
                eth_ip=excluded.eth_ip, wifi_ip=excluded.wifi_ip,
                notes=excluded.notes, registered=excluded.registered""",
            (st.node_id, st.display_name, st.location, st.eth_ip,
             st.wifi_ip, st.notes, 1 if st.registered else 0))
        con.commit()
        con.close()

    def _start_ping_thread(self):
        def _loop():
            time.sleep(2)
            while True:
                with self.lock:
                    node_list = list(self.nodes.values())

                for st in node_list:
                    if not st.online:
                        st.latency_ms = None
                        continue

                    target_ip = (st.data.get("wip") or st.data.get("ip") or st.wifi_ip or st.eth_ip or "").strip()
                    if target_ip and target_ip != "--":
                        try:
                            res = subprocess.run(
                                ["ping", "-c", "2", "-i", "0.2", "-W", "1", target_ip],
                                capture_output=True, text=True, timeout=4
                            )
                            if res.returncode == 0:
                                parsed = False
                                for line in res.stdout.splitlines():
                                    if "min/avg/max" in line and "=" in line:
                                        stats = line.split("=")[1].strip().split()[0]
                                        avg_ms = float(stats.split("/")[1])
                                        st.latency_ms = round(avg_ms, 1)
                                        parsed = True
                                        break
                                if not parsed:
                                    st.latency_ms = None
                            else:
                                st.latency_ms = None
                        except Exception:
                            st.latency_ms = None
                    else:
                        st.latency_ms = None

                time.sleep(4)

        threading.Thread(target=_loop, daemon=True).start()

    def add_node(self, node_id, name="", location="", eth_ip="", wifi_ip="", notes=""):
        node_id = (node_id or "").strip()
        if not node_id or " " in node_id or "/" in node_id:
            return False, "Invalid Node ID"

        with self.lock:
            existing = self.nodes.get(node_id)
            if existing and existing.registered:
                return False, f"'{node_id}' is already registered"
            st = existing or NodeState(node_id)
            st.display_name = (name or "").strip() or node_id
            st.location = (location or "").strip()
            st.eth_ip = (eth_ip or "").strip()
            st.wifi_ip = (wifi_ip or "").strip()
            st.notes = (notes or "").strip()
            st.registered = True
            self.nodes[node_id] = st
            self._persist(st)
            self._log_event(node_id, "added", f"Node '{st.display_name}' registered on the hub")
        return True, f"Added '{st.display_name}' ({node_id})"

    def update_node(self, node_id, **fields):
        with self.lock:
            st = self.nodes.get(node_id)
            if not st:
                return False, "Unknown node"
            for k in ("display_name", "location", "eth_ip", "wifi_ip", "notes"):
                if fields.get(k) is not None:
                    setattr(st, k, str(fields[k]).strip())
            if not st.display_name:
                st.display_name = node_id
            st.registered = True
            self._persist(st)
        return True, "Saved"

    def remove_node(self, node_id):
        with self.lock:
            self.nodes.pop(node_id, None)
            con = self._conn()
            con.execute("DELETE FROM nodes WHERE node=?", (node_id,))
            con.execute("DELETE FROM history WHERE node=?", (node_id,))
            con.execute("DELETE FROM events WHERE node=?", (node_id,))
            con.commit()
            con.close()
        return True, f"Removed {node_id}"

    def on_message(self, node_id, payload):
        with self.lock:
            st = self.nodes.get(node_id)
            if st is None:
                st = NodeState(node_id)
                self.nodes[node_id] = st
                self._persist(st)
                self._log_event(node_id, "discovered", f"New node '{node_id}' auto-discovered")
            was_offline = not st.online
            first_contact = not st.data
            st.update(payload)

            if first_contact and st.registered:
                self._log_event(node_id, "online", f"{st.display_name} connected for the first time")
            elif was_offline:
                self._log_event(node_id, "online", f"{st.display_name} came online")

            if is_smoke_active(payload):
                self._log_event(node_id, "smoke", f"CRITICAL: Smoke detected at {st.display_name}")

            now = time.time()
            if now - st.last_history_write >= HISTORY_INTERVAL:
                st.last_history_write = now
                self._write_history(node_id, payload)

    def on_status(self, node_id, status):
        with self.lock:
            st = self.nodes.setdefault(node_id, NodeState(node_id))
            if status == "offline" and st.online:
                st.online = False
                st.latency_ms = None
                self._log_event(node_id, "offline", f"{st.display_name} went offline (Last Will)")

    def _write_history(self, node_id, p):
        try:
            con = self._conn()
            smoke_active = is_smoke_active(p)
            air_score = None if smoke_active else (p.get("iaq") if p.get("iaq") is not None else p.get("gas"))
            pres_val = parse_pressure_inhg(p)
            smoke_val = 1.0 if smoke_active else 0.0

            con.execute("INSERT INTO history (node, ts, temp, hum, pres, aqi, smoke) VALUES (?,?,?,?,?,?,?)",
                        (node_id, int(time.time()), p.get("temp"), p.get("hum"), pres_val, air_score, smoke_val))
            cutoff = int(time.time()) - 30 * 86400
            con.execute("DELETE FROM history WHERE ts < ?", (cutoff,))
            con.commit()
            con.close()
        except Exception as e:
            print("history write failed:", e)

    def _log_event(self, node_id, kind, message):
        try:
            con = self._conn()
            con.execute("INSERT INTO events (node, ts, kind, message) VALUES (?,?,?,?)",
                        (node_id, int(time.time()), kind, message))
            con.commit()
            con.close()
        except Exception as e:
            print("event log failed:", e)

    def tick(self):
        with self.lock:
            for st in self.nodes.values():
                was = st.online
                st.check_timeout()
                if was and not st.online:
                    self._log_event(st.node_id, "offline", f"{st.display_name} timed out")

    def all_nodes(self):
        with self.lock:
            return [st.to_dict() for st in sorted(self.nodes.values(), key=lambda s: s.node_id)]

    def get_node(self, node_id):
        with self.lock:
            st = self.nodes.get(node_id)
            return st.to_dict() if st else None

    def get_node_10m_stats(self, node_id, key):
        with self.lock:
            st = self.nodes.get(node_id)
            if st:
                return st.get_10m_stats(key)
            return {"min": None, "avg": None, "max": None, "pts": []}

    def history(self, node_id, hours=24):
        cutoff = int(time.time()) - hours * 3600
        con = self._conn()
        rows = con.execute("SELECT ts, temp, hum, pres, aqi, smoke FROM history WHERE node=? AND ts>=? ORDER BY ts",
                           (node_id, cutoff)).fetchall()
        con.close()
        return [{"ts": r[0], "temp": r[1], "hum": r[2], "pres": r[3], "aqi": r[4], "smoke": r[5]} for r in rows]

    def events(self, limit=50):
        con = self._conn()
        rows = con.execute("SELECT node, ts, kind, message FROM events ORDER BY ts DESC LIMIT ?", (limit,)).fetchall()
        con.close()
        return [{"node": r[0], "ts": r[1], "kind": r[2], "message": r[3]} for r in rows]


store = Store()
store.get_10m_stats = store.get_node_10m_stats