#!/usr/bin/env python3
"""
SENTRY Hub - touchscreen application (PyQt5) for 800x480 displays.
Reflects v8.0 firmware updates:
- Qualitative Smoke: CLEAR vs SMOKE indicator.
- Air Quality during Smoke: Suppresses IAQ numbers and displays POOR.
- Pressure in inHg (2 decimal places).
- Dynamic Hub IP badge positioned in the top header between brand and clock.
- Complete WiFi management and Overview widgets.
"""
import sys
import time
import os
import glob
import socket
import subprocess

from PyQt5.QtCore import Qt, QTimer, QRectF, pyqtSignal, QEvent
from PyQt5.QtGui import QPainter, QColor, QFont, QPen, QPainterPath
from PyQt5.QtWidgets import (QApplication, QWidget, QLabel, QPushButton, QScroller,
                             QVBoxLayout, QHBoxLayout, QGridLayout, QStackedWidget,
                             QScrollArea, QLineEdit, QFrame, QButtonGroup, QProgressBar)

DARK_THEME = {
    "BLACK": "#0A0A0B", "PANEL": "#141414", "PANEL_HI": "#1C1C1E",
    "GOLD": "#C8A24B", "GOLD_HI": "#E6C478", "GOLD_DK": "#8A7538",
    "TEXT": "#ECECEC", "MUTED": "#8A8A8F", "FAINT": "#5A5A5F",
    "LINE": "#2A2A2C", "OK": "#5BB87A", "WARN": "#D9A441",
    "ALERT": "#D45B43", "C_TEMP": "#E0913A", "C_HUM": "#57A9C9",
    "C_PRES": "#5BB87A", "C_AQI": "#C8A24B", "C_SMOKE": "#E05353"
}

LIGHT_THEME = {
    "BLACK": "#F4F4F6", "PANEL": "#E5E5EA", "PANEL_HI": "#D1D1D6",
    "GOLD": "#8A6D2B", "GOLD_HI": "#6A531C", "GOLD_DK": "#B38F3B",
    "TEXT": "#1C1C1E", "MUTED": "#636366", "FAINT": "#8E8E93",
    "LINE": "#C7C7CC", "OK": "#2E7D32", "WARN": "#B26A00",
    "ALERT": "#C62828", "C_TEMP": "#D84315", "C_HUM": "#0277BD",
    "C_PRES": "#2E7D32", "C_AQI": "#B38F3B", "C_SMOKE": "#C62828"
}

current_theme = dict(DARK_THEME)

FONT = "DejaVu Sans"
SERIF = "DejaVu Serif"
SW, SH = 800, 480

USE_FAHRENHEIT = True


def get_hub_local_ip():
    try:
        res = subprocess.run(["ip", "route", "get", "1.1.1.1"], capture_output=True, text=True, timeout=1.5)
        if res.returncode == 0:
            tokens = res.stdout.strip().split()
            if "src" in tokens:
                return tokens[tokens.index("src") + 1]
    except Exception:
        pass

    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.settimeout(0.5)
        s.connect(("8.8.8.8", 80))
        ip = s.getsockname()[0]
        s.close()
        return ip
    except Exception:
        pass

    return "Not connected"


def enable_touch_scroll(scroll_area):
    QScroller.grabGesture(scroll_area.viewport(), QScroller.LeftMouseButtonGesture)
    scroll_area.verticalScrollBar().setStyleSheet("QScrollBar:vertical{width:14px;}")


def fmt_age(ts):
    if not ts:
        return "never"
    d = int(time.time() - ts)
    if d < 60:
        return f"{d}s ago"
    if d < 3600:
        return f"{d // 60}m ago"
    return f"{d // 3600}h ago"


def num(d, k):
    v = d.get(k)
    try:
        return float(v)
    except (TypeError, ValueError):
        return None


def convert_temp(val_f):
    if val_f is None:
        return None
    return val_f if USE_FAHRENHEIT else (val_f - 32.0) * (5.0 / 9.0)


def set_backlight(pct):
    paths = glob.glob("/sys/class/backlight/*/brightness")
    max_paths = glob.glob("/sys/class/backlight/*/max_brightness")
    if paths and max_paths:
        try:
            with open(max_paths[0], "r") as f:
                max_b = int(f.read().strip())
            target = max(10, int(max_b * (pct / 100.0)))
            with open(paths[0], "w") as f:
                f.write(str(target))
        except Exception:
            pass


def get_active_wifi_ssid():
    try:
        res = subprocess.run(
            ["sudo", "nmcli", "-t", "-f", "NAME,DEVICE,TYPE", "connection", "show", "--active"],
            capture_output=True, text=True, timeout=5
        )
        for line in res.stdout.strip().split("\n"):
            parts = line.split(":")
            if (len(parts) >= 3 and "wireless" in parts[2]) or (len(parts) >= 2 and parts[1] == "wlan0"):
                return parts[0].strip()
    except Exception:
        pass
    return None


def scan_wifi_networks():
    try:
        active_ssid = get_active_wifi_ssid()
        res = subprocess.run(
            ["sudo", "nmcli", "-t", "-f", "SSID,SIGNAL,SECURITY", "device", "wifi", "list"],
            capture_output=True, text=True, timeout=8
        )
        if res.returncode != 0:
            return []

        networks = []
        seen = set()
        for line in res.stdout.strip().split("\n"):
            if not line:
                continue
            parts = line.split(":")
            if len(parts) < 3:
                continue
            ssid, signal, security = parts[0].strip(), parts[1].strip(), parts[2].strip()
            if not ssid or ssid in seen:
                continue
            seen.add(ssid)
            networks.append({
                "ssid": ssid, "signal": signal,
                "security": security if security else "Open",
                "in_use": (ssid == active_ssid)
            })
        networks.sort(key=lambda x: (not x["in_use"], -int(x["signal"]) if x["signal"].isdigit() else 0))
        return networks
    except Exception as e:
        print("[wifi] Scan error:", e)
        return []


def connect_to_wifi(ssid, password=None):
    try:
        cmd = ["sudo", "nmcli", "device", "wifi", "connect", ssid]
        if password:
            cmd.extend(["password", password])
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=25)
        return (res.returncode == 0), (res.stderr.strip() or res.stdout.strip() or "Connected successfully!")
    except Exception as e:
        return False, str(e)


def forget_wifi(ssid):
    try:
        res = subprocess.run(["sudo", "nmcli", "connection", "delete", ssid],
                             capture_output=True, text=True, timeout=10)
        return (res.returncode == 0), f"Removed {ssid}"
    except Exception as e:
        return False, str(e)


# ============================================================ Virtual Keyboard
class VirtualKeyboard(QFrame):
    closed = pyqtSignal()
    enter_pressed = pyqtSignal()

    LAYOUT_LOWER = [
        ["1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "-", "="],
        ["q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "[", "]"],
        ["a", "s", "d", "f", "g", "h", "j", "k", "l", ";", "'"],
        ["Shift", "z", "x", "c", "v", "b", "n", "m", ",", ".", "/", "Bksp"],
        ["?123", "Space", "Done"]
    ]

    LAYOUT_UPPER = [
        ["!", "@", "#", "$", "%", "^", "&", "*", "(", ")", "_", "+"],
        ["Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "{", "}"],
        ["A", "S", "D", "F", "G", "H", "J", "K", "L", ":", '"'],
        ["Shift", "Z", "X", "C", "V", "B", "N", "M", "<", ">", "?", "Bksp"],
        ["?123", "Space", "Done"]
    ]

    LAYOUT_SYM = [
        ["1", "2", "3", "4", "5", "6", "7", "8", "9", "0"],
        ["~", "`", "!", "@", "#", "$", "%", "^", "&", "*"],
        ["(", ")", "-", "_", "=", "+", "[", "]", "{", "}"],
        ["ABC", "\\", "|", ";", ":", "'", '"', ",", ".", "Bksp"],
        ["Space", "Done"]
    ]

    def __init__(self, parent=None):
        super().__init__(parent)
        self.target_field = None
        self.shifted = False
        self.symbols = False
        self.setFixedHeight(195)
        self.root_layout = QVBoxLayout(self)
        self.root_layout.setContentsMargins(4, 4, 4, 4)
        self.root_layout.setSpacing(3)
        self.build_keys()

    def set_target(self, field):
        self.target_field = field

    def build_keys(self):
        while self.root_layout.count():
            item = self.root_layout.takeAt(0)
            if item.widget():
                item.widget().deleteLater()
            elif item.layout():
                sub = item.layout()
                while sub.count():
                    sw = sub.takeAt(0).widget()
                    if sw:
                        sw.deleteLater()

        layout = self.LAYOUT_SYM if self.symbols else (self.LAYOUT_UPPER if self.shifted else self.LAYOUT_LOWER)

        for row in layout:
            row_layout = QHBoxLayout()
            row_layout.setSpacing(3)
            row_layout.setContentsMargins(0, 0, 0, 0)
            for key in row:
                btn = QPushButton(key)
                btn.setFixedHeight(33)
                if key in ("Shift", "Bksp", "?123", "ABC"):
                    btn.setObjectName("action")
                    btn.setMinimumWidth(60)
                elif key == "Space":
                    btn.setMinimumWidth(220)
                elif key == "Done":
                    btn.setObjectName("done")
                    btn.setMinimumWidth(80)
                btn.clicked.connect(lambda _, k=key: self._on_key(k))
                row_layout.addWidget(btn)
            self.root_layout.addLayout(row_layout)

    def _on_key(self, key):
        if key == "Done":
            if self.target_field:
                self.target_field.returnPressed.emit()
            self.enter_pressed.emit()
            self.hide()
            self.closed.emit()
            return
        elif key == "Shift":
            self.shifted = not self.shifted
            self.build_keys()
            return
        elif key in ("?123", "ABC"):
            self.symbols = (key == "?123")
            self.shifted = False
            self.build_keys()
            return

        if not self.target_field:
            return

        if key == "Bksp":
            self.target_field.backspace()
        elif key == "Space":
            self.target_field.insert(" ")
        else:
            self.target_field.insert(key)
            if self.shifted:
                self.shifted = False
                self.build_keys()


# ============================================================ Widgets
class Gauge(QWidget):
    def __init__(self, label, unit, vmin, vmax, color_key, decimals=1, is_text=False):
        super().__init__()
        self.label, self.unit = label, unit
        self.vmin, self.vmax = vmin, vmax
        self.color_key = color_key
        self.decimals = decimals
        self.is_text = is_text
        self.value = None
        self.text_override = None
        self.alert = False
        self.setMinimumSize(100, 115)

    def set_value(self, v, alert=False):
        self.value, self.alert = v, alert
        self.text_override = None
        self.update()

    def set_text(self, txt, alert=False):
        self.text_override = txt
        self.alert = alert
        self.update()

    def set_unit_range(self, unit, vmin, vmax):
        self.unit = unit
        self.vmin = vmin
        self.vmax = vmax
        self.update()

    def paintEvent(self, e):
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)
        w, h = self.width(), self.height()
        label_h = 18
        side = min(w, h - label_h) - 14
        rect = QRectF((w - side) / 2, label_h + (h - label_h - side) / 2, side, side)

        pen = QPen(QColor(current_theme["LINE"]))
        pen.setWidth(max(6, int(side * 0.07)))
        pen.setCapStyle(Qt.RoundCap)
        p.setPen(pen)
        p.drawArc(rect, 225 * 16, -270 * 16)

        if self.text_override is not None:
            pen.setColor(QColor(current_theme["ALERT"]) if self.alert else QColor(current_theme["OK"]))
            p.setPen(pen)
            p.drawArc(rect, 225 * 16, int(-270 * 16) if self.alert else 0)
        elif self.value is not None:
            frac = max(0.0, min(1.0, (self.value - self.vmin) / max(1e-6, self.vmax - self.vmin)))
            pen.setColor(QColor(current_theme["ALERT"]) if self.alert else QColor(current_theme[self.color_key]))
            p.setPen(pen)
            p.drawArc(rect, 225 * 16, int(-270 * frac * 16))

        p.setPen(QColor(current_theme["ALERT"]) if self.alert else QColor(current_theme["TEXT"]))
        if self.text_override:
            font_size = int(side * 0.16) if len(self.text_override) > 4 else int(side * 0.18)
            p.setFont(QFont(FONT, font_size, QFont.Bold))
            p.drawText(rect, Qt.AlignCenter, self.text_override)
        else:
            p.setFont(QFont(FONT, int(side * 0.18), QFont.Bold))
            txt = "--" if self.value is None else f"{self.value:.{self.decimals}f}"
            p.drawText(rect, Qt.AlignCenter, txt)

        p.setPen(QColor(current_theme["MUTED"]))
        p.setFont(QFont(FONT, max(8, int(side * 0.08))))
        p.drawText(QRectF(rect.x(), rect.y() + side * 0.60, side, side * 0.16), Qt.AlignCenter, self.unit)

        p.setPen(QColor(current_theme["ALERT"]) if self.alert else QColor(current_theme[self.color_key]))
        p.setFont(QFont(FONT, 9, QFont.Bold))
        p.drawText(QRectF(0, 0, w, label_h), Qt.AlignCenter, self.label.upper())


class Spark(QWidget):
    def __init__(self, color_key):
        super().__init__()
        self.color_key = color_key
        self.points = []
        self.setMinimumHeight(65)

    def set_points(self, pts):
        self.points = [x for x in pts if x is not None]
        self.update()

    def paintEvent(self, e):
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)
        w, h = self.width(), self.height()
        p.fillRect(0, 0, w, h, QColor(current_theme["PANEL_HI"]))
        if len(self.points) < 2:
            p.setPen(QColor(current_theme["FAINT"]))
            p.setFont(QFont(FONT, 9))
            p.drawText(self.rect(), Qt.AlignCenter, "collecting history\u2026")
            return
        lo, hi = min(self.points), max(self.points)
        if hi - lo < 1e-6:
            hi = lo + 1
        pad = 6
        path = QPainterPath()
        n = len(self.points)
        for i, v in enumerate(self.points):
            x = pad + (w - 2 * pad) * i / (n - 1)
            y = h - pad - (h - 2 * pad) * (v - lo) / (hi - lo)
            path.moveTo(x, y) if i == 0 else path.lineTo(x, y)
        pen = QPen(QColor(current_theme[self.color_key]))
        pen.setWidth(2)
        p.setPen(pen)
        p.drawPath(path)


def wordmark(small=False):
    box = QVBoxLayout()
    box.setSpacing(0)
    w1 = QLabel("SENTRY")
    w1.setStyleSheet(f"color:{current_theme['GOLD_HI']}; font-family:'{SERIF}'; "
                     f"font-size:{16 if small else 20}px; font-weight:bold; letter-spacing:3px;")
    w2 = QLabel("CENTRAL HUB")
    w2.setStyleSheet(f"color:{current_theme['GOLD_DK']}; font-size:{8 if small else 9}px; letter-spacing:3px;")
    box.addWidget(w1)
    box.addWidget(w2)
    return box


# ============================================================ Overview
class NodeRow(QFrame):
    clicked = pyqtSignal(str)
    edit = pyqtSignal(str)

    def __init__(self, node_id):
        super().__init__()
        self.node_id = node_id
        self.setObjectName("row")
        self.setFixedHeight(118)
        self.setCursor(Qt.PointingHandCursor)

        outer = QVBoxLayout(self)
        outer.setContentsMargins(16, 10, 14, 10)
        outer.setSpacing(6)

        top = QHBoxLayout()
        top.setSpacing(8)
        namecol = QVBoxLayout()
        namecol.setSpacing(1)
        self.name = QLabel(node_id)
        self.name.setStyleSheet(f"color:{current_theme['GOLD_HI']}; font-size:18px; font-weight:bold;")
        self.status = QLabel("--")
        self.status.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:12px;")
        namecol.addWidget(self.name)
        namecol.addWidget(self.status)
        top.addLayout(namecol, 2)

        self.vals = {}
        self.unit_labels = {}
        for key, unit, ckey in (("temp", "\u00B0F", "C_TEMP"), ("hum", "%", "C_HUM"),
                                 ("pres", "inHg", "C_PRES"), ("gas", "IAQ", "C_AQI"),
                                 ("smoke", "Status", "C_SMOKE")):
            col = QVBoxLayout()
            col.setSpacing(0)
            v = QLabel("--")
            v.setStyleSheet(f"color:{current_theme[ckey]}; font-size:18px; font-weight:bold;")
            v.setAlignment(Qt.AlignCenter)
            u = QLabel(unit)
            u.setStyleSheet(f"color:{current_theme['FAINT']}; font-size:9px;")
            u.setAlignment(Qt.AlignCenter)
            col.addWidget(v)
            col.addWidget(u)
            self.vals[key] = v
            self.unit_labels[key] = u
            top.addLayout(col, 1)

        self.editbtn = QPushButton("\u270E")
        self.editbtn.setObjectName("pencil")
        self.editbtn.setFixedSize(36, 36)
        self.editbtn.setCursor(Qt.PointingHandCursor)
        self.editbtn.clicked.connect(lambda: self.edit.emit(self.node_id))
        top.addWidget(self.editbtn)
        outer.addLayout(top)

        self.netline = QLabel("")
        self.netline.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:11px;")
        outer.addWidget(self.netline)

    def mousePressEvent(self, e):
        self.clicked.emit(self.node_id)

    def refresh(self, d):
        self.name.setText(d.get("name", self.node_id))
        self.unit_labels["temp"].setText("\u00B0F" if USE_FAHRENHEIT else "\u00B0C")

        hub_lat = d.get("hub_lat_ms")
        node_lat = d.get("latency_ms")
        lats = []
        if hub_lat is not None:
            lats.append(f"Hub: {hub_lat}ms")
        if node_lat is not None:
            lats.append(f"Node: {node_lat}ms")
        lat_tag = f"  ({', '.join(lats)})" if lats else ""

        smoke_active = d.get("smoke_detected", False)

        if not d.get("seen_ever"):
            self.status.setText("\u25CB pending \u2014 not yet connected")
            self.status.setStyleSheet(f"color:{current_theme['WARN']}; font-size:12px;")
            self._border(current_theme["WARN"], dashed=True)
        elif smoke_active:
            self.status.setText("\u25CF ALARM: SMOKE DETECTED")
            self.status.setStyleSheet(f"color:{current_theme['ALERT']}; font-size:12px; font-weight:bold;")
            self._border(current_theme["ALERT"])
        elif d.get("online"):
            loc = d.get("location") or ""
            self.status.setText(f"\u25CF online   {loc}{lat_tag}".strip())
            self.status.setStyleSheet(f"color:{current_theme['OK']}; font-size:12px;")
            self._border(current_theme["LINE"])
        else:
            self.status.setText(f"\u25CF offline   {fmt_age(d.get('last_seen'))}")
            self.status.setStyleSheet(f"color:{current_theme['ALERT']}; font-size:12px;")
            self._border(current_theme["ALERT"])

        def s(val, fmt):
            return "--" if val is None else f"{val:{fmt}}"

        raw_t = num(d, "temp")
        t_conv = convert_temp(raw_t)
        self.vals["temp"].setText(s(t_conv, ".1f"))
        self.vals["hum"].setText(s(num(d, "hum"), ".0f"))
        self.vals["pres"].setText(s(num(d, "pres"), ".2f"))

        if smoke_active:
            self.vals["gas"].setText("POOR")
            self.vals["gas"].setStyleSheet(f"color:{current_theme['ALERT']}; font-size:18px; font-weight:bold;")
            self.vals["smoke"].setText("SMOKE")
            self.vals["smoke"].setStyleSheet(f"color:{current_theme['ALERT']}; font-size:18px; font-weight:bold;")
        else:
            air_val = num(d, "iaq") if num(d, "iaq") is not None else num(d, "gas")
            self.vals["gas"].setText(s(air_val, ".0f"))
            self.vals["gas"].setStyleSheet(f"color:{current_theme['C_AQI']}; font-size:18px; font-weight:bold;")
            self.vals["smoke"].setText("CLEAR")
            self.vals["smoke"].setStyleSheet(f"color:{current_theme['OK']}; font-size:18px; font-weight:bold;")

        parts = []
        if d.get("sw_found"):
            sw = d.get("sw_name", "?")
            vlan = d.get("sw_vlan", "")
            parts.append(f"SW: {sw}" + (f"  VLAN {vlan}" if vlan and vlan != "---" else ""))
        else:
            parts.append("SW: --")
        if d.get("wifi"):
            ssid = d.get("wssid", "?")
            rssi = d.get("wrssi", "")
            parts.append(f"AP: {ssid}" + (f"  {rssi} dBm" if rssi != "" else ""))
        elif d.get("eth_ip"):
            parts.append("AP: Ethernet only")
        self.netline.setText("      ".join(parts))

    def _border(self, color, dashed=False):
        style = "dashed" if dashed else "solid"
        self.setStyleSheet(
            f"#row{{background:{current_theme['PANEL']}; border:1px {style} {color}; border-radius:12px;}}")


class Overview(QWidget):
    open_node = pyqtSignal(str)
    edit_node = pyqtSignal(str)

    def __init__(self):
        super().__init__()
        self.rows = {}
        root = QVBoxLayout(self)
        root.setContentsMargins(16, 10, 16, 12)
        root.setSpacing(8)

        title = QLabel("MONITORED NODES")
        title.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:12px; letter-spacing:3px;")
        root.addWidget(title)

        self.box = QVBoxLayout()
        self.box.setSpacing(10)
        self.box.addStretch()
        holder = QWidget()
        holder.setLayout(self.box)
        sc = QScrollArea()
        sc.setWidgetResizable(True)
        enable_touch_scroll(sc)
        sc.setWidget(holder)
        sc.setStyleSheet("border:none; background:transparent;")
        sc.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        root.addWidget(sc, 1)

        self.empty = QLabel("Waiting for nodes to report\u2026")
        self.empty.setAlignment(Qt.AlignCenter)
        self.empty.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:15px; padding:40px;")
        root.addWidget(self.empty)

    def refresh(self, nodes):
        self.empty.setVisible(not nodes)
        for d in nodes:
            nid = d["node"]
            row = self.rows.get(nid)
            if row is None:
                row = NodeRow(nid)
                row.clicked.connect(self.open_node.emit)
                row.edit.connect(self.edit_node.emit)
                self.rows[nid] = row
                self.box.insertWidget(self.box.count() - 1, row)
            row.refresh(d)


# ============================================================ Detail
class Detail(QWidget):
    back = pyqtSignal()

    def __init__(self):
        super().__init__()
        self.node_id = None
        self.chart_mode = 0
        root = QVBoxLayout(self)
        root.setContentsMargins(14, 8, 14, 10)
        root.setSpacing(8)

        head = QHBoxLayout()
        b = QPushButton("\u2039")
        b.setObjectName("iconbtn")
        b.setFixedSize(46, 40)
        b.clicked.connect(self.back.emit)
        self.title = QLabel("")
        self.title.setStyleSheet(f"color:{current_theme['GOLD_HI']}; font-size:18px; font-weight:bold;")
        self.state = QLabel("")
        self.state.setAlignment(Qt.AlignRight | Qt.AlignVCenter)
        head.addWidget(b)
        head.addSpacing(6)
        head.addWidget(self.title)
        head.addStretch()
        head.addWidget(self.state)
        root.addLayout(head)

        body = QVBoxLayout()
        body.setSpacing(10)

        # 5 Gauges
        g = QHBoxLayout()
        g.setSpacing(5)
        self.g_temp  = Gauge("Temp", "\u00B0F", 32, 122, "C_TEMP", 1)
        self.g_hum   = Gauge("Humidity", "%", 0, 100, "C_HUM", 0)
        self.g_pres  = Gauge("Pressure", "inHg", 28, 31, "C_PRES", 2)
        self.g_aqi   = Gauge("Air", "IAQ", 0, 500, "C_AQI", 0)
        self.g_smoke = Gauge("Smoke", "", 0, 1, "C_SMOKE", is_text=True)
        for w in (self.g_temp, self.g_hum, self.g_pres, self.g_aqi, self.g_smoke):
            w.setFixedHeight(122)
            g.addWidget(w)
        body.addLayout(g)

        self.pred = QLabel("")
        self.pred.setWordWrap(True)
        self.pred.setStyleSheet(
            f"color:{current_theme['ALERT']}; background:rgba(212,91,67,0.15); "
            f"border:1px solid {current_theme['ALERT']}; border-radius:8px; padding:10px; font-size:13px; font-weight:bold;")
        self.pred.hide()
        body.addWidget(self.pred)

        tabbar = QHBoxLayout()
        tabbar.setSpacing(6)
        self.tabs = QButtonGroup(self)
        self.tabs.setExclusive(True)
        for i, name in enumerate(("Network", "Switch", "WiFi")):
            t = QPushButton(name)
            t.setObjectName("subtab")
            t.setCheckable(True)
            t.setFixedHeight(34)
            if i == 0:
                t.setChecked(True)
            t.clicked.connect(self._render_panel)
            self.tabs.addButton(t, i)
            tabbar.addWidget(t)
        tabbar.addStretch()
        body.addLayout(tabbar)

        self.panel = QLabel("")
        self.panel.setWordWrap(True)
        self.panel.setAlignment(Qt.AlignTop | Qt.AlignLeft)
        self.panel.setStyleSheet(
            f"color:{current_theme['TEXT']}; background:{current_theme['PANEL']}; border:1px solid {current_theme['LINE']}; "
            f"border-radius:10px; padding:14px; font-size:14px;")
        self.panel.setMinimumHeight(135)
        body.addWidget(self.panel)

        chart_toggle_row = QHBoxLayout()
        chart_toggle_row.setSpacing(8)
        lbl_c = QLabel("HISTORICAL CHARTS")
        lbl_c.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:12px; font-weight:bold; letter-spacing:2px;")
        chart_toggle_row.addWidget(lbl_c)
        chart_toggle_row.addStretch()

        self.btn_mode_10m = QPushButton("10 Min (Node View)")
        self.btn_mode_10m.setObjectName("subtab")
        self.btn_mode_10m.setCheckable(True)
        self.btn_mode_10m.setChecked(True)
        self.btn_mode_10m.setFixedHeight(30)
        self.btn_mode_10m.clicked.connect(lambda: self._set_chart_mode(0))

        self.btn_mode_24h = QPushButton("24 Hours")
        self.btn_mode_24h.setObjectName("subtab")
        self.btn_mode_24h.setCheckable(True)
        self.btn_mode_24h.setFixedHeight(30)
        self.btn_mode_24h.clicked.connect(lambda: self._set_chart_mode(1))

        self.chart_mode_group = QButtonGroup(self)
        self.chart_mode_group.setExclusive(True)
        self.chart_mode_group.addButton(self.btn_mode_10m, 0)
        self.chart_mode_group.addButton(self.btn_mode_24h, 1)

        chart_toggle_row.addWidget(self.btn_mode_10m)
        chart_toggle_row.addWidget(self.btn_mode_24h)
        body.addLayout(chart_toggle_row)

        self.chart_blocks = {}
        for metric, title, ckey in (
            ("temp", "TEMPERATURE", "C_TEMP"),
            ("hum", "HUMIDITY", "C_HUM"),
            ("pres", "PRESSURE", "C_PRES"),
            ("iaq", "AIR QUALITY (IAQ)", "C_AQI"),
            ("smoke", "SMOKE EVENTS", "C_SMOKE"),
        ):
            header = QLabel(title)
            header.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:11px; letter-spacing:2px; margin-top:4px;")
            stats = QLabel("")
            stats.setStyleSheet(f"color:{current_theme['GOLD_HI']}; font-size:11px; font-weight:bold;")
            sp = Spark(ckey)
            body.addWidget(header)
            body.addWidget(stats)
            body.addWidget(sp)
            self.chart_blocks[metric] = {"header": header, "stats": stats, "spark": sp, "title": title}

        body.addStretch()

        holder = QWidget()
        holder.setLayout(body)
        sc = QScrollArea()
        sc.setWidgetResizable(True)
        enable_touch_scroll(sc)
        sc.setWidget(holder)
        sc.setStyleSheet("border:none; background:transparent;")
        sc.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        root.addWidget(sc, 1)

    def _set_chart_mode(self, mode):
        self.chart_mode = mode
        self.refresh()

    def show_node(self, node_id):
        self.node_id = node_id
        self.refresh()

    def _render_panel(self):
        from store import store
        d = store.get_node(self.node_id) if self.node_id else None
        if not d:
            return
        idx = self.tabs.checkedId()
        if idx == 0:
            hub_lat = d.get("hub_lat_ms")
            hub_lat_str = f"{hub_lat} ms" if hub_lat is not None else "--"
            node_lat = d.get("latency_ms")
            node_lat_str = f"{node_lat} ms" if node_lat is not None else "--"
            self.panel.setText(
                f"Ethernet IP:   {d.get('eth_ip') or '--'}\n"
                f"WiFi IP:       {d.get('wifi_ip') or 'not connected'}\n"
                f"Subnet Mask:   {d.get('mask','--')}\n"
                f"Gateway:       {d.get('gw','--')}\n"
                f"DNS:           {d.get('dns','--')}\n"
                f"MAC:           {d.get('mac','--')}\n"
                f"Hub Latency:   {hub_lat_str}\n"
                f"Node Latency:  {node_lat_str}")
        elif idx == 1:
            if d.get("sw_found"):
                self.panel.setText(
                    f"Protocol:   {d.get('sw_proto','--')}\n"
                    f"Switch:     {d.get('sw_name','--')}\n"
                    f"Port:       {d.get('sw_port','--')}\n"
                    f"VLAN:       {d.get('sw_vlan','--')}\n"
                    f"Mode:       {d.get('sw_mode','--')}\n"
                    f"Mgmt IP:    {d.get('sw_mgmt','--')}")
            else:
                self.panel.setText("No switch discovery data yet.\n\nWaiting for LLDP / CDP / FDP frames.")
        else:
            if d.get("wifi"):
                self.panel.setText(
                    f"SSID:      {d.get('wssid','--')}\n"
                    f"Signal:    {d.get('wrssi','--')} dBm\n"
                    f"Channel:   {d.get('wchan','--')}\n"
                    f"Security:  {d.get('wauth','--')}\n"
                    f"WiFi IP:   {d.get('wip','--')}\n"
                    f"BSSID:     {d.get('wbssid','--')}")
            else:
                self.panel.setText("WiFi not connected.\n\nThis node is on Ethernet only.")

    def refresh(self):
        if not self.node_id:
            return
        from store import store
        d = store.get_node(self.node_id)
        if not d:
            return

        smoke_active = d.get("smoke_detected", False)
        nm = d.get("name", self.node_id)
        self.title.setText(f"{nm}")

        if smoke_active:
            self.state.setText("\u25CF SMOKE ALARM")
            self.state.setStyleSheet(f"color:{current_theme['ALERT']}; font-size:13px; font-weight:bold;")
        elif d.get("online"):
            self.state.setText("\u25CF ONLINE")
            self.state.setStyleSheet(f"color:{current_theme['OK']}; font-size:13px; font-weight:bold;")
        elif not d.get("seen_ever"):
            self.state.setText("\u25CB PENDING")
            self.state.setStyleSheet(f"color:{current_theme['WARN']}; font-size:13px; font-weight:bold;")
        else:
            self.state.setText("\u25CF OFFLINE")
            self.state.setStyleSheet(f"color:{current_theme['ALERT']}; font-size:13px; font-weight:bold;")

        raw_t = num(d, "temp")
        t_conv = convert_temp(raw_t)
        h, p = num(d, "hum"), num(d, "pres")

        if USE_FAHRENHEIT:
            self.g_temp.set_unit_range("\u00B0F", 32, 122)
            self.g_temp.set_value(t_conv, alert=(t_conv is not None and (t_conv > 86 or t_conv < 41)))
        else:
            self.g_temp.set_unit_range("\u00B0C", 0, 50)
            self.g_temp.set_value(t_conv, alert=(t_conv is not None and (t_conv > 30 or t_conv < 5)))

        self.g_hum.set_value(h, alert=(h is not None and (h > 70 or h < 20)))
        self.g_pres.set_value(p, alert=(p is not None and (p < 29.50 or p > 30.50)))

        # Clean Air vs Smoke State Handling
        if smoke_active:
            self.g_smoke.set_text("SMOKE", alert=True)
            self.g_aqi.set_text("POOR", alert=True)
            self.pred.setText("\u26A0 CRITICAL: SMOKE DETECTED — Air quality IAQ paused.")
            self.pred.show()
        else:
            self.g_smoke.set_text("CLEAR", alert=False)
            a = num(d, "iaq") if num(d, "iaq") is not None else num(d, "gas")
            self.g_aqi.set_value(a, alert=(a is not None and a > 150))
            pred = d.get("predict") or ""
            if pred:
                self.pred.setText("\u26A0  " + pred)
                self.pred.show()
            else:
                self.pred.hide()

        self._render_panel()

        if self.chart_mode == 0:
            for metric in ("temp", "hum", "pres", "iaq", "smoke"):
                info = store.get_10m_stats(self.node_id, metric)
                blk = self.chart_blocks.get(metric)
                if not blk:
                    continue

                raw_pts = info.get("pts", [])
                if metric == "smoke":
                    blk["header"].setText(f"{blk['title']} — LAST 10 MIN (TIMELINE)")
                    has_smoke = any(x is not None and x > 0 for x in raw_pts)
                    cur_st = "SMOKE" if smoke_active else "CLEAR"
                    ten_min = "Seen" if has_smoke else "Clear"
                    blk["stats"].setText(f"NOW: {cur_st}   |   10 MIN: {ten_min}")
                    blk["spark"].set_points([1 if (x is not None and x > 0) else 0 for x in raw_pts])
                    continue

                if metric == "iaq" and smoke_active:
                    blk["header"].setText("AIR QUALITY (IAQ) — PAUSED DURING SMOKE")
                    blk["stats"].setText("STATUS: POOR · Smoke in area")
                    blk["spark"].set_points([x for x in raw_pts if x is not None])
                    continue

                blk["header"].setText(f"{blk['title']} — LAST 10 MIN (60 SAMPLES)")
                if metric == "temp":
                    pts = [convert_temp(x) for x in raw_pts if x is not None]
                    mi = convert_temp(info.get("min"))
                    av = convert_temp(info.get("avg"))
                    ma = convert_temp(info.get("max"))
                    fmt, u = ".1f", ""
                elif metric == "pres":
                    pts = [x for x in raw_pts if x is not None]
                    mi, av, ma = info.get("min"), info.get("avg"), info.get("max")
                    fmt, u = ".2f", " inHg"
                else:
                    pts = [x for x in raw_pts if x is not None]
                    mi = int(round(info.get("min"))) if info.get("min") is not None else None
                    av = int(round(info.get("avg"))) if info.get("avg") is not None else None
                    ma = int(round(info.get("max"))) if info.get("max") is not None else None
                    fmt, u = "d", ""

                if mi is not None and av is not None and ma is not None:
                    blk["stats"].setText(f"MIN: {mi:{fmt}}{u}   AVG: {av:{fmt}}{u}   MAX: {ma:{fmt}}{u}")
                else:
                    blk["stats"].setText("Collecting history\u2026")
                blk["spark"].set_points(pts)
        else:
            hist = store.history(self.node_id, 24) or []
            data_map = {
                "temp": [convert_temp(r.get("temp")) for r in hist if r.get("temp") is not None],
                "hum": [r.get("hum") for r in hist if r.get("hum") is not None],
                "pres": [r.get("pres") for r in hist if r.get("pres") is not None],
                "iaq": [r.get("aqi") for r in hist if r.get("aqi") is not None],
                "smoke": [1 if (r.get("smoke") is not None and r.get("smoke") > 0) else 0 for r in hist]
            }
            for metric in ("temp", "hum", "pres", "iaq", "smoke"):
                blk = self.chart_blocks.get(metric)
                if not blk:
                    continue
                blk["header"].setText(f"{blk['title']} — LAST 24 HOURS")
                blk["stats"].setText("")
                blk["spark"].set_points(data_map.get(metric, []))


# ============================================================ Settings Page
class Settings(QWidget):
    back = pyqtSignal()
    theme_changed = pyqtSignal()
    units_changed = pyqtSignal()

    def __init__(self):
        super().__init__()
        self.brightness_pct = 100
        self.sleep_mode_idx = 0
        self.sleep_modes = [0, 5, 15, 30]
        self.restart_hold_timer = QTimer(self)
        self.restart_hold_timer.setInterval(100)
        self.restart_hold_timer.timeout.connect(self._restart_progress_step)
        self.hold_progress = 0

        root = QVBoxLayout(self)
        root.setContentsMargins(16, 8, 16, 12)
        root.setSpacing(10)

        head = QHBoxLayout()
        b = QPushButton("\u2039")
        b.setObjectName("iconbtn")
        b.setFixedSize(46, 40)
        b.clicked.connect(self.back.emit)
        t = QLabel("Hub Settings")
        t.setStyleSheet(f"color:{current_theme['GOLD_HI']}; font-size:18px; font-weight:bold;")
        head.addWidget(b)
        head.addSpacing(8)
        head.addWidget(t)
        head.addStretch()
        root.addLayout(head)

        grid = QGridLayout()
        grid.setSpacing(12)

        self.btn_bright = QPushButton("Brightness: 100%")
        self.btn_bright.setObjectName("setting_btn")
        self.btn_bright.setFixedHeight(50)
        self.btn_bright.clicked.connect(self._cycle_brightness)
        grid.addWidget(self.btn_bright, 0, 0)

        self.btn_units = QPushButton("Units: \u00B0F")
        self.btn_units.setObjectName("setting_btn")
        self.btn_units.setFixedHeight(50)
        self.btn_units.clicked.connect(self._toggle_units)
        grid.addWidget(self.btn_units, 0, 1)

        self.btn_sleep = QPushButton("Sleep: Never")
        self.btn_sleep.setObjectName("setting_btn")
        self.btn_sleep.setFixedHeight(50)
        self.btn_sleep.clicked.connect(self._cycle_sleep)
        grid.addWidget(self.btn_sleep, 1, 0)

        self.btn_color = QPushButton("Colors: Normal")
        self.btn_color.setObjectName("setting_btn")
        self.btn_color.setFixedHeight(50)
        self.btn_color.clicked.connect(self._toggle_color_scheme)
        grid.addWidget(self.btn_color, 1, 1)

        root.addLayout(grid)
        root.addStretch()

        restart_box = QVBoxLayout()
        restart_box.setSpacing(6)
        lbl_hint = QLabel("Press and hold the button below for 2 seconds to restart the hub software")
        lbl_hint.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:11px;")
        lbl_hint.setAlignment(Qt.AlignCenter)
        restart_box.addWidget(lbl_hint)

        self.prog_bar = QProgressBar()
        self.prog_bar.setFixedHeight(8)
        self.prog_bar.setTextVisible(False)
        self.prog_bar.setRange(0, 20)
        self.prog_bar.setValue(0)
        self.prog_bar.setStyleSheet(f"QProgressBar{{background:{current_theme['PANEL_HI']}; border:none; border-radius:4px;}} "
                                    f"QProgressBar::chunk{{background:{current_theme['GOLD']}; border-radius:4px;}}")
        restart_box.addWidget(self.prog_bar)

        self.btn_restart = QPushButton("Hold to Restart Application")
        self.btn_restart.setObjectName("danger")
        self.btn_restart.setFixedHeight(48)
        self.btn_restart.pressed.connect(self._restart_pressed)
        self.btn_restart.released.connect(self._restart_released)
        restart_box.addWidget(self.btn_restart)
        root.addLayout(restart_box)

    def _cycle_brightness(self):
        levels = [100, 75, 50, 25]
        curr_idx = levels.index(self.brightness_pct) if self.brightness_pct in levels else 0
        self.brightness_pct = levels[(curr_idx + 1) % len(levels)]
        self.btn_bright.setText(f"Brightness: {self.brightness_pct}%")
        set_backlight(self.brightness_pct)

    def _toggle_units(self):
        global USE_FAHRENHEIT
        USE_FAHRENHEIT = not USE_FAHRENHEIT
        self.btn_units.setText("Units: \u00B0F" if USE_FAHRENHEIT else "Units: \u00B0C")
        self.units_changed.emit()

    def _cycle_sleep(self):
        self.sleep_mode_idx = (self.sleep_mode_idx + 1) % len(self.sleep_modes)
        mins = self.sleep_modes[self.sleep_mode_idx]
        self.btn_sleep.setText("Sleep: Never" if mins == 0 else f"Sleep: {mins} min")

    def _toggle_color_scheme(self):
        global current_theme
        if current_theme["BLACK"] == DARK_THEME["BLACK"]:
            current_theme = dict(LIGHT_THEME)
            self.btn_color.setText("Colors: Inverted")
        else:
            current_theme = dict(DARK_THEME)
            self.btn_color.setText("Colors: Normal")
        self.theme_changed.emit()

    def _restart_pressed(self):
        self.hold_progress = 0
        self.prog_bar.setValue(0)
        self.restart_hold_timer.start()

    def _restart_released(self):
        self.restart_hold_timer.stop()
        self.hold_progress = 0
        self.prog_bar.setValue(0)

    def _restart_progress_step(self):
        self.hold_progress += 1
        self.prog_bar.setValue(self.hold_progress)
        if self.hold_progress >= 20:
            self.restart_hold_timer.stop()
            self.btn_restart.setText("Restarting...")
            QApplication.processEvents()
            subprocess.run(["sudo", "systemctl", "restart", "sentry-hub.service"])


# ============================================================ Events
class Events(QWidget):
    back = pyqtSignal()

    def __init__(self):
        super().__init__()
        root = QVBoxLayout(self)
        root.setContentsMargins(16, 8, 16, 10)
        root.setSpacing(8)
        head = QHBoxLayout()
        b = QPushButton("\u2039")
        b.setObjectName("iconbtn")
        b.setFixedSize(46, 40)
        b.clicked.connect(self.back.emit)
        t = QLabel("Event Log")
        t.setStyleSheet(f"color:{current_theme['GOLD_HI']}; font-size:18px; font-weight:bold;")
        head.addWidget(b)
        head.addSpacing(6)
        head.addWidget(t)
        head.addStretch()
        root.addLayout(head)

        self.list = QLabel("")
        self.list.setStyleSheet(f"color:{current_theme['TEXT']}; font-size:13px;")
        self.list.setAlignment(Qt.AlignTop)
        self.list.setWordWrap(True)
        sc = QScrollArea()
        sc.setWidgetResizable(True)
        enable_touch_scroll(sc)
        sc.setWidget(self.list)
        sc.setStyleSheet(f"border:1px solid {current_theme['LINE']}; border-radius:10px; background:{current_theme['PANEL']};")
        sc.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        root.addWidget(sc, 1)

    def refresh(self):
        from store import store
        rows = store.events(60)
        if not rows:
            self.list.setText("  No events yet.")
            return
        out = []
        for r in rows:
            ts = time.strftime("%m/%d  %H:%M", time.localtime(r["ts"]))
            c = {"offline": current_theme["ALERT"], "online": current_theme["OK"],
                 "smoke": current_theme["ALERT"], "predict": current_theme["WARN"],
                 "added": current_theme["GOLD_HI"]}.get(r["kind"], current_theme["MUTED"])
            out.append(
                f'<div style="padding:9px 12px; border-bottom:1px solid {current_theme["LINE"]};">'
                f'<span style="color:{current_theme["MUTED"]};">{ts}</span> &nbsp; '
                f'<b style="color:{c};">{r["kind"].upper()}</b> &nbsp; '
                f'<span style="color:{current_theme["TEXT"]};">{r["message"]}</span></div>')
        self.list.setText("".join(out))


# ============================================================ Node Manager
class NodeManager(QWidget):
    back = pyqtSignal()

    def __init__(self):
        super().__init__()
        self.rows = {}
        root = QVBoxLayout(self)
        root.setContentsMargins(16, 10, 16, 12)
        root.setSpacing(8)

        head = QHBoxLayout()
        b = QPushButton("\u2039")
        b.setObjectName("iconbtn")
        b.setFixedSize(46, 40)
        b.clicked.connect(self.back.emit)
        t = QLabel("Registered Nodes")
        t.setStyleSheet(f"color:{current_theme['GOLD_HI']}; font-size:18px; font-weight:bold;")
        head.addWidget(b)
        head.addSpacing(8)
        head.addWidget(t)
        head.addStretch()

        self.msg = QLabel("")
        self.msg.setStyleSheet(f"color:{current_theme['OK']}; font-size:13px;")
        head.addWidget(self.msg)
        root.addLayout(head)

        holder = QWidget()
        self.listbox = QVBoxLayout(holder)
        self.listbox.setSpacing(10)
        self.listbox.setContentsMargins(0, 0, 0, 0)
        self.listbox.addStretch()

        sc = QScrollArea()
        sc.setWidgetResizable(True)
        enable_touch_scroll(sc)
        sc.setWidget(holder)
        sc.setStyleSheet("border:none; background:transparent;")
        sc.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        root.addWidget(sc, 1)

    def _field(self, ph):
        e = QLineEdit()
        e.setPlaceholderText(ph)
        e.setMinimumHeight(42)
        e.setStyleSheet(
            f"background:{current_theme['PANEL_HI']}; color:{current_theme['TEXT']}; border:1px solid {current_theme['LINE']}; "
            f"border-radius:8px; padding:10px; font-size:13px;")
        return e

    def _flash(self, text, ok=True):
        self.msg.setStyleSheet(f"color:{current_theme['OK'] if ok else current_theme['ALERT']}; font-size:13px;")
        self.msg.setText(text)
        QTimer.singleShot(4000, lambda: self.msg.setText(""))

    def _save(self, nid):
        from store import store
        e = self.rows[nid]
        ok, msg = store.update_node(nid, display_name=e["name"].text(),
                                    location=e["loc"].text(), eth_ip=e["eth"].text(),
                                    wifi_ip=e["wifi"].text())
        self._flash(msg, ok)

    def _remove(self, nid):
        from store import store
        store.remove_node(nid)
        self._flash(f"Removed {nid}")
        self.refresh(force=True)

    def refresh(self, force=False):
        from store import store
        nodes = store.all_nodes()
        if force:
            while self.listbox.count() > 1:
                w = self.listbox.takeAt(0).widget()
                if w:
                    w.deleteLater()
            self.rows.clear()

        for d in nodes:
            nid = d["node"]
            if nid in self.rows:
                self._update_state(nid, d)
                continue

            row = QFrame()
            row.setObjectName("card")
            row.setStyleSheet(f"#card{{background:{current_theme['PANEL']}; border:1px solid {current_theme['LINE']}; border-radius:10px;}}")
            rl = QVBoxLayout(row)
            rl.setContentsMargins(14, 12, 14, 12)
            rl.setSpacing(8)

            top = QHBoxLayout()
            idl = QLabel(nid)
            idl.setStyleSheet(f"color:{current_theme['GOLD']}; font-size:14px; font-weight:bold;")
            st = QLabel("")
            st.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:12px;")
            top.addWidget(idl)
            top.addSpacing(10)
            top.addWidget(st)
            top.addStretch()

            rm = QPushButton("Remove")
            rm.setObjectName("danger")
            rm.setFixedHeight(34)
            rm.clicked.connect(lambda _, n=nid: self._remove(n))
            top.addWidget(rm)
            rl.addLayout(top)

            g = QHBoxLayout()
            g.setSpacing(8)
            en = self._field("Name")
            en.setText(d.get("name") or "")
            el = self._field("Location")
            el.setText(d.get("location") or "")
            ee = self._field("Ethernet IP")
            ee.setText(d.get("eth_ip") or "")
            ew = self._field("WiFi IP")
            ew.setText(d.get("wifi_ip") or "")

            sv = QPushButton("Save")
            sv.setObjectName("nav")
            sv.setFixedHeight(42)
            sv.setFixedWidth(70)
            sv.clicked.connect(lambda _, n=nid: self._save(n))

            for w in (en, el, ee, ew):
                g.addWidget(w)
            g.addWidget(sv)
            rl.addLayout(g)

            self.listbox.insertWidget(max(0, self.listbox.count() - 1), row)
            self.rows[nid] = {"name": en, "loc": el, "eth": ee, "wifi": ew, "state": st}
            self._update_state(nid, d)

    def _update_state(self, nid, d):
        st = self.rows[nid]["state"]
        if not d.get("seen_ever"):
            st.setText("\u25CB pending")
            st.setStyleSheet(f"color:{current_theme['WARN']}; font-size:12px;")
        elif d.get("online"):
            st.setText("\u25CF online")
            st.setStyleSheet(f"color:{current_theme['OK']}; font-size:12px;")
        else:
            st.setText("\u25CF offline")
            st.setStyleSheet(f"color:{current_theme['ALERT']}; font-size:12px;")


# ============================================================ Wi-Fi Manager
class WifiPasswordDialog(QWidget):
    submitted = pyqtSignal(str, str)
    cancelled = pyqtSignal()

    def __init__(self):
        super().__init__()
        self.ssid = ""
        root = QVBoxLayout(self)
        root.setContentsMargins(40, 10, 40, 10)
        root.setSpacing(8)

        self.title = QLabel("Connect to Wi-Fi")
        self.title.setStyleSheet(f"color:{current_theme['GOLD_HI']}; font-size:18px; font-weight:bold;")
        self.title.setAlignment(Qt.AlignCenter)
        root.addWidget(self.title)

        self.hint = QLabel("Enter the security key or passphrase")
        self.hint.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:12px;")
        self.hint.setAlignment(Qt.AlignCenter)
        root.addWidget(self.hint)

        inp_row = QHBoxLayout()
        inp_row.setSpacing(6)
        self.field = QLineEdit()
        self.field.setEchoMode(QLineEdit.Password)
        self.field.setPlaceholderText("Enter password")
        self.field.setStyleSheet(
            f"background:{current_theme['PANEL_HI']}; color:{current_theme['TEXT']}; border:1px solid {current_theme['GOLD_DK']}; "
            f"border-radius:8px; padding:6px 10px; font-size:15px;")
        self.field.setFixedHeight(38)
        self.field.returnPressed.connect(self._on_submit)
        inp_row.addWidget(self.field)

        self.show_pass_btn = QPushButton("Show")
        self.show_pass_btn.setObjectName("nav")
        self.show_pass_btn.setFixedSize(60, 38)
        self.show_pass_btn.clicked.connect(self._toggle_echo)
        inp_row.addWidget(self.show_pass_btn)
        root.addLayout(inp_row)

        btns = QHBoxLayout()
        btns.setSpacing(14)
        cancel = QPushButton("Cancel")
        cancel.setObjectName("nav")
        cancel.setFixedHeight(40)
        cancel.clicked.connect(self.cancelled.emit)

        connect_btn = QPushButton("Connect \u2713")
        connect_btn.setObjectName("gold")
        connect_btn.setFixedHeight(40)
        connect_btn.clicked.connect(self._on_submit)

        btns.addWidget(cancel, 1)
        btns.addWidget(connect_btn, 1)
        root.addLayout(btns)
        root.addStretch()

    def _toggle_echo(self):
        if self.field.echoMode() == QLineEdit.Password:
            self.field.setEchoMode(QLineEdit.Normal)
            self.show_pass_btn.setText("Hide")
        else:
            self.field.setEchoMode(QLineEdit.Password)
            self.show_pass_btn.setText("Show")

    def prompt(self, ssid):
        self.ssid = ssid
        self.title.setText(f"Connect to {ssid}")
        self.field.clear()
        self.field.setEchoMode(QLineEdit.Password)
        self.show_pass_btn.setText("Show")
        self.field.setFocus()

    def _on_submit(self):
        self.submitted.emit(self.ssid, self.field.text().strip())


class WifiRow(QFrame):
    connect_requested = pyqtSignal(dict)
    forget_requested = pyqtSignal(str)

    def __init__(self, net):
        super().__init__()
        self.net = net
        self.setObjectName("row")
        self.setFixedHeight(62)
        self.setStyleSheet(f"#row{{background:{current_theme['PANEL']}; border:1px solid {current_theme['LINE']}; border-radius:10px;}}")

        layout = QHBoxLayout(self)
        layout.setContentsMargins(14, 8, 14, 8)
        layout.setSpacing(10)

        text_col = QVBoxLayout()
        text_col.setSpacing(2)
        ssid_lbl = QLabel(net["ssid"])
        ssid_lbl.setStyleSheet(f"color:{current_theme['GOLD_HI'] if not net['in_use'] else current_theme['OK']}; font-size:16px; font-weight:bold;")
        sec_lbl = QLabel(f"Security: {net['security']}  \u00B7  Signal: {net['signal']}%")
        sec_lbl.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:11px;")
        text_col.addWidget(ssid_lbl)
        text_col.addWidget(sec_lbl)
        layout.addLayout(text_col, 1)

        if net["in_use"]:
            badge = QLabel("\u25CF Connected")
            badge.setStyleSheet(f"color:{current_theme['OK']}; font-size:12px; font-weight:bold; margin-right:6px;")
            layout.addWidget(badge)

            forget_btn = QPushButton("Forget")
            forget_btn.setObjectName("danger")
            forget_btn.setFixedSize(80, 38)
            forget_btn.setCursor(Qt.PointingHandCursor)
            forget_btn.clicked.connect(lambda: self.forget_requested.emit(self.net["ssid"]))
            layout.addWidget(forget_btn)
        else:
            btn = QPushButton("Connect")
            btn.setObjectName("nav")
            btn.setFixedSize(90, 40)
            btn.setCursor(Qt.PointingHandCursor)
            btn.clicked.connect(lambda: self.connect_requested.emit(self.net))
            layout.addWidget(btn)


class WifiManager(QWidget):
    back = pyqtSignal()
    prompt_password = pyqtSignal(str)

    def __init__(self):
        super().__init__()
        root = QVBoxLayout(self)
        root.setContentsMargins(16, 8, 16, 10)
        root.setSpacing(8)

        head = QHBoxLayout()
        b = QPushButton("\u2039")
        b.setObjectName("iconbtn")
        b.setFixedSize(46, 40)
        b.clicked.connect(self.back.emit)
        t = QLabel("Wi-Fi Settings")
        t.setStyleSheet(f"color:{current_theme['GOLD_HI']}; font-size:18px; font-weight:bold;")
        head.addWidget(b)
        head.addSpacing(6)
        head.addWidget(t)
        head.addStretch()

        self.scan_btn = QPushButton("Scan")
        self.scan_btn.setObjectName("nav")
        self.scan_btn.setFixedSize(80, 40)
        self.scan_btn.clicked.connect(self.refresh)
        head.addWidget(self.scan_btn)
        root.addLayout(head)

        self.msg = QLabel("")
        self.msg.setAlignment(Qt.AlignCenter)
        self.msg.setStyleSheet(f"color:{current_theme['GOLD_HI']}; font-size:13px;")
        root.addWidget(self.msg)

        self.box = QVBoxLayout()
        self.box.setSpacing(8)
        self.box.addStretch()

        holder = QWidget()
        holder.setLayout(self.box)
        sc = QScrollArea()
        sc.setWidgetResizable(True)
        enable_touch_scroll(sc)
        sc.setWidget(holder)
        sc.setStyleSheet("border:none; background:transparent;")
        sc.setHorizontalScrollBarPolicy(Qt.ScrollBarAlwaysOff)
        root.addWidget(sc, 1)

    def _flash(self, text, ok=True):
        self.msg.setStyleSheet(f"color:{current_theme['OK'] if ok else current_theme['ALERT']}; font-size:13px;")
        self.msg.setText(text)
        QTimer.singleShot(5000, lambda: self.msg.setText(""))

    def refresh(self):
        self.msg.setText("Scanning for networks...")
        QApplication.processEvents()

        while self.box.count() > 1:
            w = self.box.takeAt(0).widget()
            if w:
                w.deleteLater()

        networks = scan_wifi_networks()
        if not networks:
            self.msg.setText("No networks found or Wi-Fi adapter busy.")
            return

        self.msg.setText("")
        for net in networks:
            row = WifiRow(net)
            row.connect_requested.connect(self._handle_connect_req)
            row.forget_requested.connect(self.execute_forget)
            self.box.insertWidget(self.box.count() - 1, row)

    def _handle_connect_req(self, net):
        sec = net["security"].upper()
        if "WPA" in sec or "WEP" in sec or "802.1X" in sec:
            self.prompt_password.emit(net["ssid"])
        else:
            self.execute_connect(net["ssid"], None)

    def execute_connect(self, ssid, password):
        self._flash(f"Connecting to {ssid}...", ok=True)
        QApplication.processEvents()
        ok, message = connect_to_wifi(ssid, password)
        self._flash(message, ok=ok)
        if ok:
            QTimer.singleShot(2500, self.refresh)

    def execute_forget(self, ssid):
        self._flash(f"Forgetting {ssid}...", ok=True)
        QApplication.processEvents()
        ok, message = forget_wifi(ssid)
        self._flash(message, ok=ok)
        QTimer.singleShot(1500, self.refresh)


# ============================================================ Shell & Home
class WeatherIcon(QWidget):
    def __init__(self, size=54):
        super().__init__()
        self.kind = "cloud"
        self.setFixedSize(size, size)

    def set_kind(self, kind):
        self.kind = kind
        self.update()

    def paintEvent(self, e):
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)
        w, h = self.width(), self.height()
        cx, cy = w / 2, h / 2
        sun = QColor("#E6C478")
        cloud = QColor("#C7CDD6")
        rain = QColor("#57A9C9")
        if self.kind == "sun":
            p.setBrush(sun)
            p.setPen(Qt.NoPen)
            r = w * 0.28
            p.drawEllipse(QRectF(cx - r, cy - r, 2 * r, 2 * r))
            pen = QPen(sun)
            pen.setWidth(2)
            p.setPen(pen)
            import math
            for i in range(8):
                a = i * math.pi / 4
                x1 = cx + math.cos(a) * r * 1.4
                y1 = cy + math.sin(a) * r * 1.4
                x2 = cx + math.cos(a) * r * 1.85
                y2 = cy + math.sin(a) * r * 1.85
                p.drawLine(int(x1), int(y1), int(x2), int(y2))
        else:
            p.setBrush(cloud)
            p.setPen(Qt.NoPen)
            p.drawEllipse(QRectF(cx - w * 0.32, cy - h * 0.10, w * 0.34, h * 0.30))
            p.drawEllipse(QRectF(cx - w * 0.10, cy - h * 0.22, w * 0.38, h * 0.36))
            p.drawEllipse(QRectF(cx + w * 0.04, cy - h * 0.06, w * 0.30, h * 0.28))
            p.drawRect(QRectF(cx - w * 0.28, cy + h * 0.06, w * 0.58, h * 0.10))
            if self.kind in ("rain", "storm"):
                pen = QPen(QColor("#E6C478") if self.kind == "storm" else rain)
                pen.setWidth(3)
                p.setPen(pen)
                for i in range(3):
                    x = cx - w * 0.16 + i * w * 0.16
                    p.drawLine(int(x), int(cy + h * 0.20), int(x - w * 0.04), int(cy + h * 0.34))


class HomeScreen(QWidget):
    enter = pyqtSignal()

    def __init__(self):
        super().__init__()
        import weather
        self.weather = weather
        root = QVBoxLayout(self)
        root.setContentsMargins(30, 20, 30, 20)
        root.setSpacing(6)
        root.addStretch()

        self.greet = QLabel("Good day")
        self.greet.setAlignment(Qt.AlignCenter)
        self.greet.setStyleSheet(f"color:{current_theme['GOLD_HI']}; font-size:28px; font-weight:bold;")
        root.addWidget(self.greet)

        self.date = QLabel("")
        self.date.setAlignment(Qt.AlignCenter)
        self.date.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:13px; letter-spacing:2px;")
        root.addWidget(self.date)

        root.addSpacing(10)
        self.clock = QLabel("--:--")
        self.clock.setAlignment(Qt.AlignCenter)
        self.clock.setStyleSheet(f"color:{current_theme['TEXT']}; font-size:58px; font-weight:bold;")
        root.addWidget(self.clock)

        root.addSpacing(10)
        wrow = QHBoxLayout()
        wrow.setSpacing(14)
        wrow.addStretch()
        self.wicon = WeatherIcon(52)
        wrow.addWidget(self.wicon)
        wtext = QVBoxLayout()
        wtext.setSpacing(0)
        self.wtemp = QLabel("--\u00B0")
        self.wtemp.setStyleSheet(f"color:{current_theme['TEXT']}; font-size:30px; font-weight:bold;")
        self.wcond = QLabel("")
        self.wcond.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:13px;")
        wtext.addWidget(self.wtemp)
        wtext.addWidget(self.wcond)
        wrow.addLayout(wtext)
        wrow.addStretch()
        root.addLayout(wrow)

        self.wextra = QLabel("")
        self.wextra.setAlignment(Qt.AlignCenter)
        self.wextra.setStyleSheet(f"color:{current_theme['FAINT']}; font-size:12px;")
        root.addWidget(self.wextra)

        root.addSpacing(12)
        self.summary = QLabel("")
        self.summary.setAlignment(Qt.AlignCenter)
        self.summary.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:13px;")
        root.addWidget(self.summary)

        root.addSpacing(14)
        tapbtn = QPushButton("View Nodes  \u203A")
        tapbtn.setObjectName("gold")
        tapbtn.setFixedHeight(46)
        tapbtn.setFixedWidth(220)
        tapbtn.clicked.connect(self.enter.emit)
        brow = QHBoxLayout()
        brow.addStretch()
        brow.addWidget(tapbtn)
        brow.addStretch()
        root.addLayout(brow)

        root.addStretch()

    def refresh(self):
        from store import store
        self.greet.setText(self.weather.greeting())
        self.date.setText(time.strftime("%A, %B %d").upper())
        self.clock.setText(time.strftime("%I:%M").lstrip("0") + time.strftime(" %p"))

        w = self.weather.get()
        if w["ok"]:
            self.wicon.set_kind(self.weather.icon_for(w["cond"]))
            raw_t = w["temp"]
            t_disp = raw_t if USE_FAHRENHEIT else round((raw_t - 32) * (5.0 / 9.0))
            u_str = "\u00B0F" if USE_FAHRENHEIT else "\u00B0C"
            self.wtemp.setText(f"{t_disp}{u_str}")
            self.wcond.setText(w["desc"].title() if w["desc"] else w["cond"])
            extra = []
            if w.get("hi") is not None:
                hi_c = w["hi"] if USE_FAHRENHEIT else round((w["hi"] - 32) * (5.0 / 9.0))
                lo_c = w["lo"] if USE_FAHRENHEIT else round((w["lo"] - 32) * (5.0 / 9.0))
                extra.append(f"H {hi_c}\u00B0  L {lo_c}\u00B0")
            if w.get("humidity") is not None:
                extra.append(f"Humidity {w['humidity']}%")
            if w.get("wind") is not None:
                extra.append(f"Wind {w['wind']} mph")
            self.wextra.setText("     ".join(extra) + f"     {w['city']}")
        else:
            self.wtemp.setText("--\u00B0")
            self.wcond.setText("weather unavailable")

        nodes = store.all_nodes()
        online = sum(1 for n in nodes if n.get("online"))
        total = len(nodes)
        smoke_nodes = sum(1 for n in nodes if n.get("smoke_detected"))

        if smoke_nodes > 0:
            self.summary.setText(f"\u26A0 ALARM: Smoke detected on {smoke_nodes} node(s)!")
            self.summary.setStyleSheet(f"color:{current_theme['ALERT']}; font-size:14px; font-weight:bold;")
        else:
            self.summary.setText("No nodes connected yet." if total == 0 else f"{online} of {total} node{'s' if total != 1 else ''} online")
            self.summary.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:13px;")


class RenameDialog(QWidget):
    saved = pyqtSignal()
    cancelled = pyqtSignal()

    def __init__(self):
        super().__init__()
        self.node_id = None
        root = QVBoxLayout(self)
        root.setContentsMargins(40, 20, 40, 20)
        root.setSpacing(10)

        self.title = QLabel("Rename Node")
        self.title.setStyleSheet(f"color:{current_theme['GOLD_HI']}; font-size:20px; font-weight:bold;")
        self.title.setAlignment(Qt.AlignCenter)
        root.addWidget(self.title)

        hint = QLabel("Give this closet an easy name (e.g. IDF 1, Water Park IDF)")
        hint.setStyleSheet(f"color:{current_theme['MUTED']}; font-size:13px;")
        hint.setAlignment(Qt.AlignCenter)
        root.addWidget(hint)

        self.field = QLineEdit()
        self.field.setStyleSheet(
            f"background:{current_theme['PANEL_HI']}; color:{current_theme['TEXT']}; border:1px solid {current_theme['GOLD_DK']}; "
            f"border-radius:10px; padding:10px; font-size:18px;")
        self.field.setMinimumHeight(46)
        self.field.setAlignment(Qt.AlignCenter)
        root.addWidget(self.field)

        self.loc = QLineEdit()
        self.loc.setPlaceholderText("Location (optional)")
        self.loc.setStyleSheet(
            f"background:{current_theme['PANEL_HI']}; color:{current_theme['TEXT']}; border:1px solid {current_theme['LINE']}; "
            f"border-radius:10px; padding:10px; font-size:14px;")
        self.loc.setMinimumHeight(40)
        self.loc.setAlignment(Qt.AlignCenter)
        root.addWidget(self.loc)

        btns = QHBoxLayout()
        btns.setSpacing(12)
        cancel = QPushButton("Cancel")
        cancel.setObjectName("nav")
        cancel.setFixedHeight(44)
        cancel.clicked.connect(self.cancelled.emit)
        save = QPushButton("Save")
        save.setObjectName("gold")
        save.setFixedHeight(44)
        save.clicked.connect(self._save)
        btns.addWidget(cancel)
        btns.addWidget(save)
        root.addLayout(btns)
        root.addStretch()

    def show_for(self, node_id):
        from store import store
        d = store.get_node(node_id) or {}
        self.node_id = node_id
        self.title.setText(f"Rename \u2014 {node_id}")
        self.field.setText(d.get("name", node_id))
        self.loc.setText(d.get("location", ""))
        self.field.setFocus()
        self.field.selectAll()

    def _save(self):
        from store import store
        if self.node_id:
            store.update_node(self.node_id, display_name=self.field.text(), location=self.loc.text())
        self.saved.emit()


# ============================================================ Main Hub Window
class Hub(QWidget):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("SENTRY Hub")
        self.setFixedSize(SW, SH)

        self.root_layout = QVBoxLayout(self)
        self.root_layout.setContentsMargins(0, 0, 0, 0)
        self.root_layout.setSpacing(0)

        # Header Bar Layout
        bar = QHBoxLayout()
        bar.setContentsMargins(16, 6, 12, 6)
        bar.addLayout(wordmark(small=True))
        bar.addSpacing(14)

        # Dynamic Hub IP Badge
        self.hub_ip_badge = QLabel("IP: ---")
        self.hub_ip_badge.setObjectName("hub_ip_badge")
        self.hub_ip_badge.setStyleSheet(
            f"#hub_ip_badge {{ color:{current_theme['GOLD_HI']}; background:{current_theme['PANEL']}; "
            f"border:1px solid {current_theme['LINE']}; border-radius:6px; "
            f"padding:3px 10px; font-size:11px; font-weight:bold; letter-spacing:1px; }}"
        )
        bar.addWidget(self.hub_ip_badge)
        bar.addStretch()

        self.clock = QLabel("--:--")
        self.clock.setStyleSheet(f"color:{current_theme['TEXT']}; font-size:15px; font-weight:bold;")
        bar.addWidget(self.clock)
        bar.addSpacing(10)

        for txt, fn in (("Home", self.show_home), ("Events", self.show_events),
                        ("Nodes", self.show_nodes), ("WiFi", self.show_wifi),
                        ("Settings", self.show_settings)):
            btn = QPushButton(txt)
            btn.setObjectName("tab")
            btn.clicked.connect(fn)
            bar.addWidget(btn)
        self.root_layout.addLayout(bar)

        self.rule = QFrame()
        self.rule.setFixedHeight(2)
        self.rule.setStyleSheet(f"background:{current_theme['GOLD']};")
        self.root_layout.addWidget(self.rule)

        import weather
        weather.start()

        self.stack = QStackedWidget()
        self.home = HomeScreen()
        self.overview = Overview()
        self.detail = Detail()
        self.events = Events()
        self.nodemgr = NodeManager()
        self.rename = RenameDialog()
        self.wifi = WifiManager()
        self.wifi_pass = WifiPasswordDialog()
        self.settings = Settings()

        self.home.enter.connect(self.show_overview)
        self.overview.open_node.connect(self.show_detail)
        self.overview.edit_node.connect(self.show_rename)
        self.rename.saved.connect(self._rename_done)
        self.rename.cancelled.connect(self.show_overview)

        self.wifi.back.connect(self.show_overview)
        self.wifi.prompt_password.connect(self._prompt_wifi_password)
        self.wifi_pass.submitted.connect(self._on_wifi_password_submitted)
        self.wifi_pass.cancelled.connect(self.show_wifi)
        self.settings.back.connect(self.show_overview)
        self.settings.theme_changed.connect(self._apply_theme)
        self.settings.units_changed.connect(self.refresh)

        for w in (self.detail, self.events, self.nodemgr):
            w.back.connect(self.show_overview)

        for w in (self.home, self.overview, self.detail, self.events,
                  self.nodemgr, self.rename, self.wifi, self.wifi_pass, self.settings):
            self.stack.addWidget(w)
        self.root_layout.addWidget(self.stack, 1)

        self.keyboard = VirtualKeyboard(self)
        self.keyboard.hide()
        self.root_layout.addWidget(self.keyboard)

        QApplication.instance().installEventFilter(self)
        self._apply_theme()

        self.timer = QTimer(self)
        self.timer.timeout.connect(self.refresh)
        self.timer.start(1000)
        self.stack.setCurrentWidget(self.home)
        self.refresh()

    def _apply_theme(self):
        c = current_theme
        self.setStyleSheet(f"""
            QWidget {{ background:{c['BLACK']}; color:{c['TEXT']}; font-family:'{FONT}'; }}
            QPushButton#iconbtn {{ background:{c['PANEL_HI']}; color:{c['GOLD']}; border:1px solid {c['LINE']};
                border-radius:9px; font-size:22px; }}
            QPushButton#iconbtn:pressed {{ background:{c['GOLD']}; color:{c['BLACK']}; }}
            QPushButton#tab {{ background:transparent; color:{c['MUTED']}; border:none;
                padding:8px 12px; font-size:13px; }}
            QPushButton#tab:pressed {{ color:{c['GOLD_HI']}; }}
            QPushButton#subtab {{ background:{c['PANEL']}; color:{c['MUTED']}; border:1px solid {c['LINE']};
                border-radius:8px; padding:6px 16px; font-size:13px; }}
            QPushButton#subtab:checked {{ background:{c['GOLD']}; color:{c['BLACK']}; font-weight:bold; border:none; }}
            QPushButton#setting_btn {{ background:{c['PANEL']}; color:{c['TEXT']}; border:1px solid {c['LINE']};
                border-radius:10px; font-size:14px; font-weight:bold; }}
            QPushButton#setting_btn:pressed {{ background:{c['GOLD']}; color:{c['BLACK']}; }}
            QPushButton#gold {{ background:{c['GOLD']}; color:{c['BLACK']}; border:none;
                border-radius:9px; font-size:15px; font-weight:bold; }}
            QPushButton#gold:pressed {{ background:{c['GOLD_HI']}; }}
            QPushButton#nav {{ background:{c['PANEL_HI']}; color:{c['GOLD']}; border:1px solid {c['LINE']};
                border-radius:8px; padding:8px 16px; font-size:13px; }}
            QPushButton#nav:pressed {{ background:{c['GOLD']}; color:{c['BLACK']}; }}
            QPushButton#danger {{ background:transparent; color:{c['ALERT']}; border:1px solid {c['ALERT']};
                border-radius:8px; padding:5px 12px; font-size:12px; }}
            QPushButton#danger:pressed {{ background:{c['ALERT']}; color:{c['BLACK']}; }}
            QPushButton#pencil {{ background:{c['PANEL_HI']}; color:{c['GOLD']}; border:1px solid {c['LINE']};
                border-radius:8px; font-size:16px; }}
            QPushButton#pencil:pressed {{ background:{c['GOLD']}; color:{c['BLACK']}; }}
            QScrollBar:vertical {{ background:{c['BLACK']}; width:8px; margin:0; }}
            QScrollBar::handle:vertical {{ background:{c['LINE']}; border-radius:4px; min-height:30px; }}
            QScrollBar::add-line, QScrollBar::sub-line {{ height:0; }}
        """)
        self.rule.setStyleSheet(f"background:{c['GOLD']};")
        self.refresh()

    def eventFilter(self, obj, event):
        if isinstance(obj, QLineEdit):
            if event.type() in (QEvent.FocusIn, QEvent.MouseButtonPress):
                self.keyboard.set_target(obj)
                self.keyboard.show()
        return super().eventFilter(obj, event)

    def show_home(self):
        self.keyboard.hide()
        self.home.refresh()
        self.stack.setCurrentWidget(self.home)

    def show_rename(self, nid):
        self.keyboard.hide()
        self.rename.show_for(nid)
        self.stack.setCurrentWidget(self.rename)

    def _rename_done(self):
        self.keyboard.hide()
        self.show_overview()

    def show_overview(self):
        self.keyboard.hide()
        self.stack.setCurrentWidget(self.overview)

    def show_detail(self, nid):
        self.keyboard.hide()
        self.detail.show_node(nid)
        self.stack.setCurrentWidget(self.detail)

    def show_events(self):
        self.keyboard.hide()
        self.events.refresh()
        self.stack.setCurrentWidget(self.events)

    def show_nodes(self):
        self.keyboard.hide()
        self.nodemgr.refresh()
        self.stack.setCurrentWidget(self.nodemgr)

    def show_wifi(self):
        self.keyboard.hide()
        self.stack.setCurrentWidget(self.wifi)
        self.wifi.refresh()

    def show_settings(self):
        self.keyboard.hide()
        self.stack.setCurrentWidget(self.settings)

    def _prompt_wifi_password(self, ssid):
        self.wifi_pass.prompt(ssid)
        self.stack.setCurrentWidget(self.wifi_pass)
        self.keyboard.set_target(self.wifi_pass.field)
        self.keyboard.show()

    def _on_wifi_password_submitted(self, ssid, password):
        self.keyboard.hide()
        self.stack.setCurrentWidget(self.wifi)
        self.wifi.execute_connect(ssid, password)

    def refresh(self):
        self.clock.setText(time.strftime("%I:%M %p").lstrip("0"))
        
        active_ip = get_hub_local_ip()
        self.hub_ip_badge.setText(f"IP: {active_ip}")
        if active_ip == "Not connected":
            self.hub_ip_badge.setStyleSheet(
                f"#hub_ip_badge {{ color:{current_theme['ALERT']}; background:{current_theme['PANEL']}; "
                f"border:1px solid {current_theme['ALERT']}; border-radius:6px; "
                f"padding:3px 10px; font-size:11px; font-weight:bold; letter-spacing:1px; }}"
            )
        else:
            self.hub_ip_badge.setStyleSheet(
                f"#hub_ip_badge {{ color:{current_theme['GOLD_HI']}; background:{current_theme['PANEL']}; "
                f"border:1px solid {current_theme['LINE']}; border-radius:6px; "
                f"padding:3px 10px; font-size:11px; font-weight:bold; letter-spacing:1px; }}"
            )

        from store import store
        nodes = store.all_nodes()
        self.overview.refresh(nodes)
        cur = self.stack.currentWidget()
        if cur is self.home:
            self.home.refresh()
        elif cur is self.detail:
            self.detail.refresh()
        elif cur is self.events:
            self.events.refresh()
        elif cur is self.nodemgr:
            self.nodemgr.refresh()

    def keyPressEvent(self, e):
        if e.key() == Qt.Key_Escape:
            self.showNormal() if self.isFullScreen() else self.close()


def main():
    import mqtt_ingest
    mqtt_ingest.start()
    app = QApplication(sys.argv)
    hub = Hub()
    if "--windowed" in sys.argv:
        hub.show()
    else:
        hub.showFullScreen()
    sys.exit(app.exec_())


if __name__ == "__main__":
    main()