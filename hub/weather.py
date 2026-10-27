"""
SENTRY Hub - weather.
Fetches current conditions for Orlando from OpenWeatherMap in a background
thread and caches them. Used by the touchscreen home screen and the web
dashboard. Fails quietly if offline - the UI just shows a dash.
"""
import threading
import time
import json
import os
import urllib.request

# same key / location the node uses
OWM_API_KEY = os.environ.get("OWM_API_KEY", "")  # set your own key, or export OWM_API_KEY
OWM_LAT = "28.54"
OWM_LON = "-81.38"
CITY = "Orlando, FL"

_state = {
    "ok": False,
    "temp": None,      # deg F
    "cond": "",        # Clear / Clouds / Rain ...
    "desc": "",        # "broken clouds"
    "hi": None,
    "lo": None,
    "humidity": None,
    "wind": None,
    "city": CITY,
    "updated": 0,
}
_lock = threading.Lock()


def get():
    with _lock:
        return dict(_state)


def _fetch_once():
    url = ("https://api.openweathermap.org/data/2.5/weather"
           f"?lat={OWM_LAT}&lon={OWM_LON}&units=imperial&appid={OWM_API_KEY}")
    try:
        with urllib.request.urlopen(url, timeout=8) as r:
            d = json.loads(r.read().decode())
        with _lock:
            _state["temp"] = round(d["main"]["temp"])
            _state["hi"] = round(d["main"]["temp_max"])
            _state["lo"] = round(d["main"]["temp_min"])
            _state["humidity"] = d["main"]["humidity"]
            _state["wind"] = round(d.get("wind", {}).get("speed", 0))
            w = (d.get("weather") or [{}])[0]
            _state["cond"] = w.get("main", "")
            _state["desc"] = w.get("description", "")
            _state["ok"] = True
            _state["updated"] = time.time()
    except Exception as e:
        print("[weather] fetch failed:", e)


def _loop():
    time.sleep(4)
    while True:
        _fetch_once()
        time.sleep(10 * 60)   # refresh every 10 min


def start():
    threading.Thread(target=_loop, daemon=True).start()


def greeting(now=None):
    """Time-of-day greeting."""
    h = time.localtime(now).tm_hour if now else time.localtime().tm_hour
    if h < 12:
        return "Good morning"
    if h < 17:
        return "Good afternoon"
    if h < 21:
        return "Good evening"
    return "Good evening"


def icon_for(cond):
    """A simple emoji-free glyph name the UI can map to a drawn icon."""
    c = (cond or "").lower()
    if "clear" in c:
        return "sun"
    if "cloud" in c:
        return "cloud"
    if "rain" in c or "drizzle" in c:
        return "rain"
    if "thunder" in c:
        return "storm"
    if "snow" in c:
        return "snow"
    if "fog" in c or "mist" in c or "haze" in c:
        return "fog"
    return "cloud"
