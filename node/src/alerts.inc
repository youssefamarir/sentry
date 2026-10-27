// ================= WARNINGS ENGINE =================
// Included from main.c (before the UI). Watches the readings and the node's own health,
// keeps a time-stamped event log (NVS), works out recurring problems for preventive
// maintenance, and hands new issues to the screen (toast), MQTT and e-mail.
//
// Each issue type has: raise condition + debounce, clear condition + debounce, severity,
// and plain-language "what to check / how to fix / when to step in" text.

enum { SEV_INFO = 0, SEV_WARN, SEV_CRIT };
static const char *SEV_NAME[3] = { "INFO", "WARNING", "CRITICAL" };
typedef enum {
    EV_NONE = 0, EV_TEMP_HIGH, EV_TEMP_LOW, EV_TEMP_SPIKE, EV_WARM_LONG, EV_HUM_HIGH, EV_HUM_LOW, EV_HUM_SPIKE,
    EV_AIR_POOR, EV_SMOKE, EV_SMOKE_RISING, EV_BME_LOST, EV_MQ2_LOST, EV_WIFI_DOWN, EV_HUB_DOWN,
    EV_PRES_DROP, EV_REBOOT, EV_LOW_MEM, EV_COUNT
} ev_type_t;

typedef struct {
    const char *key;      // short id for MQTT / web
    const char *title;
    const char *check;    // what to look at
    const char *fix;      // how to fix it
    const char *when;     // when a person should step in
    uint8_t low_worse;    // peak = lowest value instead of highest
    uint8_t oneshot;      // momentary event (auto-clears after 10 min)
} ev_info_t;

static const ev_info_t EVI[EV_COUNT] = {
    [EV_NONE] = { "none", "", "", "", "", 0, 0 },
    [EV_TEMP_HIGH] = { "temp_high", "High temperature",
        "Is the AC / HVAC running? Closet door shut, vents blocked, equipment fans spinning? Anything new and hot in the room?",
        "Restore airflow or cooling: open the vent path, clean the AC filter, add an exhaust fan, move heat-producing gear.",
        "Above 86 F for 30+ min, or 3+ times in a week. Above 95 F: go now - electronics start throttling or failing.", 0, 0 },
    [EV_TEMP_LOW] = { "temp_low", "Low temperature",
        "HVAC set too cold, a door/window open to outside, or the AC short-cycling.",
        "Raise the setpoint and seal drafts. Below 41 F condensation can form on equipment when it warms up.",
        "Below 41 F for 30+ min, or every night (schedule problem).", 1, 0 },
    [EV_TEMP_SPIKE] = { "temp_spike", "Temperature spike",
        "Something changed at that moment: AC stopped, an equipment fan failed, the door was opened, sun hitting the unit.",
        "Find what happened at the logged time. Spikes at the same hour every day point to a schedule (HVAC setback, sun, backup job).",
        "3+ spikes in a day, or a spike followed by High temperature.", 0, 1 },
    [EV_WARM_LONG] = { "warm_long", "Running warm for hours",
        "Room has stayed above the fan-on temperature (82 F) for 3+ hours: cooling is barely keeping up.",
        "Check the fan actually spins and moves air, clean dust from intakes, and consider more cooling before summer peaks.",
        "Several days in a row - book a cooling check before it becomes a High temperature alarm.", 0, 0 },
    [EV_HUM_HIGH] = { "hum_high", "High humidity",
        "Leaks, a wet floor, the AC drain line, condensation on pipes or walls.",
        "Fix the water source, run a dehumidifier, improve ventilation. Above 70% for days means mold and corrosion risk.",
        "Above 70% for an hour, or above 80% at any time.", 0, 0 },
    [EV_HUM_LOW] = { "hum_low", "Low humidity",
        "Heating drying the air (common in winter).",
        "Add a humidifier or reduce heating. Below 20% static discharge can damage electronics - ground yourself before touching gear.",
        "Below 20% for most of a day.", 1, 0 },
    [EV_HUM_SPIKE] = { "hum_spike", "Humidity spike",
        "Water leak, AC switched off, a door opened to humid air, someone cleaning with water.",
        "Check the floor and ceiling near the sensor, then the AC drain.",
        "Any spike with no obvious cause - look for a leak the same day.", 0, 1 },
    [EV_AIR_POOR] = { "air_poor", "Poor air quality",
        "Cleaning chemicals, paint, solvents, or a burning smell from overheating electronics. Poor ventilation.",
        "Ventilate and remove the source. A burning / hot-plastic smell: power down the hot equipment and inspect it.",
        "Poor air for an hour, or any time with a burning smell.", 1, 0 },
    [EV_SMOKE] = { "smoke", "SMOKE DETECTED",
        "Look for smoke or fire NOW. Smell of burning plastic, scorched or very hot equipment.",
        "If real: get out and call 911. If false: clean the MQ-2 mesh, check its 5 V supply, or lower smoke sensitivity in Settings.",
        "Immediately, every time.", 0, 0 },
    [EV_SMOKE_RISING] = { "smoke_rising", "Smoke level rising",
        "Early sign before the smoke alarm: dust, cooking smoke, solvents, or something starting to overheat.",
        "Check the room and equipment temperatures by hand. Repeated with no cause: clean the MQ-2 and recalibrate (power-cycle in clean air).",
        "Rising twice in a day, or rising together with temperature.", 0, 0 },
    [EV_BME_LOST] = { "bme_lost", "Climate sensor offline",
        "BME688 wiring: I2C mux channel 1, loose header pins, the 0x77 address solder joint.",
        "Reseat the sensor board, reflow the solder joints, then run Tools > I2C scan (expect 76 or 77 on ch1).",
        "Right away - temperature, humidity and air quality are blind while it is offline.", 0, 0 },
    [EV_MQ2_LOST] = { "mq2_lost", "Smoke sensor offline",
        "MQ-2 connector, and that the 5 V rail is powered (the MQ-2 heater needs 5 V).",
        "Reseat the connector, measure 5 V at the sensor. It needs ~3 min to warm up after power returns.",
        "Right away - smoke detection is off while it is offline.", 0, 0 },
    [EV_WIFI_DOWN] = { "wifi_down", "Wi-Fi down",
        "Is the router / access point up? Signal weaker than -75 dBm? Password changed? Crowded channel?",
        "Run Tools > Wi-Fi scan for signal and channel crowding, move the node or the AP, re-enter the password on the Wi-Fi page.",
        "Down 3+ times a day or for more than an hour - alerts and e-mails cannot leave the node.", 0, 0 },
    [EV_HUB_DOWN] = { "hub_down", "Hub offline",
        "Is the Raspberry Pi powered and on the network? Is Mosquitto running? Did the Pi get a new IP address?",
        "On the Pi: sudo systemctl restart mosquitto. Give the Pi a DHCP reservation so its IP never changes. Tools > Ping tests the path.",
        "Offline for more than 30 min - the hub stops recording data.", 0, 0 },
    [EV_PRES_DROP] = { "pressure_drop", "Pressure falling fast",
        "Barometric pressure dropped 0.06+ inHg in 3 hours: a storm front is likely.",
        "Make sure UPS batteries are charged and equipment is surge protected. Expect possible power cuts.",
        "Information only - prepare, no repair needed.", 1, 1 },
    [EV_REBOOT] = { "reboot", "Unexpected restart",
        "Brownout = the supply dipped (weak 3.3 V / 5 V adapter, loose or thin cable). Crash / watchdog = firmware fault.",
        "Use a solid 5 V 2 A supply with short cables and feed 5 V to the 5 V rail. If crashes repeat, capture the serial log and report it.",
        "2+ unexpected restarts in a week.", 0, 1 },
    [EV_LOW_MEM] = { "low_memory", "Low memory",
        "Free internal RAM fell below 20 KB.",
        "Restart the node from Settings. If it comes back, report it (likely a firmware leak).",
        "Every time it happens more than once.", 1, 0 },
};

// ---- event log ----
typedef struct { uint32_t t, t_clr; float val, peak; uint8_t type, sev, flags, pad; } ev_t;
#define EVF_SYNC    0x01   // t is a real clock time (else seconds since boot)
#define EVF_CLEARED 0x02
#define EVF_CSYNC   0x04   // t_clr is a real clock time
#define EVF_MAILED  0x08
#define EV_LOG_N 40
#define EV_REC_N 10
static ev_t ev_log[EV_LOG_N];
static int ev_head = 0, ev_n = 0;                    // ev_head = next slot to write
static volatile uint32_t ev_ver = 1;                 // bumps on every change
static uint32_t ev_rec[EV_COUNT][EV_REC_N];          // last occurrence times per type (clock time), for maintenance
static uint16_t ev_total[EV_COUNT];
static uint32_t cal_ts = 0;                          // when the sensors were last calibrated (clock time)
typedef struct { int8_t on; int8_t slot; int64_t cond_since, clr_since, raised_ms; } ev_act_t;
static ev_act_t ev_act[EV_COUNT];
static int64_t ev_last_mail_ms[EV_COUNT];
static bool ev_dirty = false;
static int64_t ev_dirty_ms = 0;

static void ui_ev_notify(int slot);                  // UI: toast (defined in ui_v6.inc)
static bool email_enqueue(const char *subj, const char *body);
static bool email_ready(void);
static bool email_on_for(int sev);
static bool email_resolved_on(void);
static esp_mqtt_client_handle_t mqtt_client;

static bool clock_ok(void) { return time(NULL) > 1700000000; }
static int64_t ev_ms(void) { return esp_timer_get_time() / 1000; }
static uint32_t ev_now(uint8_t *sync) { if (clock_ok()) { *sync = 1; return (uint32_t)time(NULL); } *sync = 0; return (uint32_t)(ev_ms() / 1000); }

static void ev_save(void)
{
    nvs_handle_t h;
    if (nvs_open("ev", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "log", ev_log, sizeof(ev_log));
    nvs_set_i32(h, "head", ev_head);
    nvs_set_i32(h, "n", ev_n);
    nvs_set_blob(h, "rec", ev_rec, sizeof(ev_rec));
    nvs_set_blob(h, "tot", ev_total, sizeof(ev_total));
    nvs_set_u32(h, "cal", cal_ts);
    nvs_commit(h); nvs_close(h);
    ev_dirty = false;
}
static void ev_mark(bool now) { ev_ver++; ev_dirty = true; if (!ev_dirty_ms) ev_dirty_ms = ev_ms(); if (now) ev_save(); }
static void ev_load(void)
{
    nvs_handle_t h;
    if (nvs_open("ev", NVS_READONLY, &h) != ESP_OK) return;
    size_t sz = sizeof(ev_log); int32_t a = 0, b = 0;
    if (nvs_get_blob(h, "log", ev_log, &sz) == ESP_OK && sz == sizeof(ev_log) &&
        nvs_get_i32(h, "head", &a) == ESP_OK && nvs_get_i32(h, "n", &b) == ESP_OK && a >= 0 && a < EV_LOG_N && b >= 0 && b <= EV_LOG_N) {
        ev_head = a; ev_n = b;
    } else { memset(ev_log, 0, sizeof(ev_log)); ev_head = ev_n = 0; }
    sz = sizeof(ev_rec); if (nvs_get_blob(h, "rec", ev_rec, &sz) != ESP_OK || sz != sizeof(ev_rec)) memset(ev_rec, 0, sizeof(ev_rec));
    sz = sizeof(ev_total); if (nvs_get_blob(h, "tot", ev_total, &sz) != ESP_OK || sz != sizeof(ev_total)) memset(ev_total, 0, sizeof(ev_total));
    nvs_get_u32(h, "cal", &cal_ts);
    nvs_close(h);
    // anything still "active" from before the restart is closed now (it will be raised again if still true)
    for (int i = 0; i < ev_n; i++) {
        ev_t *e = &ev_log[(ev_head - 1 - i + EV_LOG_N) % EV_LOG_N];
        if (!(e->flags & EVF_CLEARED)) { e->flags |= EVF_CLEARED; e->t_clr = 0; }
    }
    for (int i = 0; i < EV_COUNT; i++) ev_act[i].slot = -1;
}
static void ev_clear_log(void)
{
    memset(ev_log, 0, sizeof(ev_log)); ev_head = ev_n = 0;
    memset(ev_rec, 0, sizeof(ev_rec)); memset(ev_total, 0, sizeof(ev_total));
    for (int i = 0; i < EV_COUNT; i++) { ev_act[i].on = 0; ev_act[i].slot = -1; }
    ev_mark(true);
}
static ev_t *ev_get(int k) { return k >= 0 && k < ev_n ? &ev_log[(ev_head - 1 - k + EV_LOG_N) % EV_LOG_N] : NULL; }   // 0 = newest
static ev_t *ev_slot(int slot) { return slot >= 0 && slot < EV_LOG_N ? &ev_log[slot] : NULL; }

// how many times this type happened in the last `secs` seconds (clock-timed events only)
static int ev_recent(int ty, uint32_t secs)
{
    if (!clock_ok()) return 0;
    uint32_t now = (uint32_t)time(NULL); int n = 0;
    for (int i = 0; i < EV_REC_N; i++) if (ev_rec[ty][i] && now - ev_rec[ty][i] <= secs) n++;
    return n;
}
// hour of day this type usually happens at (-1 if no pattern): 3+ of the recent ones within the same 2-hour window
static int ev_usual_hour(int ty)
{
    int cnt[24] = { 0 }, best = -1, bn = 0;
    for (int i = 0; i < EV_REC_N; i++) {
        if (!ev_rec[ty][i]) continue;
        time_t t = ev_rec[ty][i]; struct tm tm; localtime_r(&t, &tm);
        cnt[tm.tm_hour]++;
    }
    for (int h = 0; h < 24; h++) { int n = cnt[h] + cnt[(h + 1) % 24]; if (n > bn) { bn = n; best = h; } }
    return bn >= 3 ? best : -1;
}

// ---- formatting ----
static void ev_fmt_time(uint32_t t, bool sync, char *b, size_t n)
{
    if (!t) { snprintf(b, n, "before restart"); return; }
    if (!sync) { snprintf(b, n, "%lum after boot", (unsigned long)(t / 60)); return; }
    time_t tt = t, now = time(NULL); struct tm tm, tn; localtime_r(&tt, &tm); localtime_r(&now, &tn);
    if (tm.tm_yday == tn.tm_yday && tm.tm_year == tn.tm_year) strftime(b, n, "%I:%M %p", &tm);
    else strftime(b, n, "%b %d %I:%M %p", &tm);
    if (b[0] == '0') memmove(b, b + 1, strlen(b));                  // 02:41 PM -> 2:41 PM
    char *z = strstr(b, " 0"); if (z && z[2] >= '1' && z[2] <= '9' && z[3] == ':') memmove(z + 1, z + 2, strlen(z + 1));
}
static const char *reset_reason_str(int r)
{
    switch (r) {
    case ESP_RST_BROWNOUT: return "brownout (power dipped)";
    case ESP_RST_PANIC: return "crash (panic)";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "watchdog (froze)";
    default: return "unknown";
    }
}
static const char *wifi_reason_text(int r)
{
    switch (r) {
    case 0: return "none";
    case 2: case 3: return "Kicked by AP";
    case 4: return "Idle timeout";
    case 8: return "Left network";
    case 15: case 204: return "Handshake failed";
    case 200: return "Signal lost";
    case 201: return "Network not found";
    case 202: return "Wrong password";
    case 203: return "Assoc. failed";
    default: { static char b[16]; snprintf(b, sizeof(b), "code %d", r); return b; }
    }
}
static void ev_fmt_val(const ev_t *e, float v, char *b, size_t n)
{
    bool c = cfg.units_c;
    switch (e->type) {
    case EV_TEMP_HIGH: case EV_TEMP_LOW: case EV_WARM_LONG:
        snprintf(b, n, "%.1f°%s", c ? (v - 32) * 5 / 9 : v, c ? "C" : "F"); break;
    case EV_TEMP_SPIKE: snprintf(b, n, "%+.1f°%s in 5 min", c ? v * 5 / 9 : v, c ? "C" : "F"); break;
    case EV_HUM_HIGH: case EV_HUM_LOW: snprintf(b, n, "%.0f%% RH", v); break;
    case EV_HUM_SPIKE: snprintf(b, n, "%+.0f%% RH in 5 min", v); break;
    case EV_AIR_POOR: snprintf(b, n, "IAQ %.0f", v); break;
    case EV_SMOKE: case EV_SMOKE_RISING: snprintf(b, n, "smoke detected"); break;
    case EV_WIFI_DOWN: snprintf(b, n, "%s", wifi_reason_text((int)v)); break;
    case EV_PRES_DROP: snprintf(b, n, "-%.2f inHg in 3 h", v); break;
    case EV_REBOOT: snprintf(b, n, "%s", reset_reason_str((int)v)); break;
    case EV_LOW_MEM: snprintf(b, n, "%.0f KB free", v); break;
    default: b[0] = 0; break;
    }
}

// ---- e-mail text ----
static void ev_readings_line(char *b, size_t n)
{
    if (s_valid) snprintf(b, n, "%.1f F, %.0f%% RH, %.2f inHg, air %s, smoke %s", C2F(s_temp), s_hum, hpa2inHg(s_pres),
                          smoke_state == SMOKE_OK && smoke_alarm ? "POOR (smoke)" : (s_gas_valid && !s_aq_cal ? "ok" : "calibrating"), smoke_state == SMOKE_OK ? (smoke_alarm ? "ALARM" : "ok") : "offline");
    else snprintf(b, n, "climate sensor offline");
}
static void ev_email(const ev_t *e, bool resolved)
{
    if (!email_ready()) return;
    char *body = malloc(1600); if (!body) return;
    char subj[100], tm[32], tc[32], v[48], pk[48], rd[120];
    const ev_info_t *I = &EVI[e->type];
    ev_fmt_time(e->t, e->flags & EVF_SYNC, tm, sizeof(tm));
    ev_fmt_val(e, e->val, v, sizeof(v));
    ev_fmt_val(e, e->peak, pk, sizeof(pk));
    ev_readings_line(rd, sizeof(rd));
    int other = 0;
    for (int i = 1; i < EV_COUNT; i++) if (ev_act[i].on && i != e->type) other++;
    if (resolved) {
        ev_fmt_time(e->t_clr, e->flags & EVF_CSYNC, tc, sizeof(tc));
        snprintf(subj, sizeof(subj), "[SENTRY %s] RESOLVED: %s", NODE_ID, I->title);
        snprintf(body, 1600,
                 "SENTRY %s - RESOLVED\r\n\r\n%s\r\nStarted:  %s\r\nCleared:  %s\r\nWorst:    %s\r\n\r\n"
                 "Readings now: %s\r\nOther active issues: %d\r\n\r\n-- SENTRY environmental node, fw %s\r\n",
                 NODE_ID, I->title, tm, tc, pk, rd, other, FW_VERSION);
    } else {
        snprintf(subj, sizeof(subj), "[SENTRY %s] %s: %s", NODE_ID, SEV_NAME[e->sev], I->title);
        int r24 = ev_recent(e->type, 86400), r7 = ev_recent(e->type, 7 * 86400);
        snprintf(body, 1600,
                 "SENTRY %s - %s\r\n\r\n%s\r\nWhen:   %s\r\nValue:  %s\r\n"
                 "Seen:   %d time%s in 24 h, %d in 7 days\r\n\r\n"
                 "What to check:\r\n  %s\r\n\r\nHow to fix:\r\n  %s\r\n\r\nWhen to step in:\r\n  %s\r\n\r\n"
                 "Readings now: %s\r\nOther active issues: %d\r\nDashboard: http://%s/\r\n\r\n-- SENTRY environmental node, fw %s\r\n",
                 NODE_ID, SEV_NAME[e->sev], I->title, tm, v[0] ? v : "-", r24, r24 == 1 ? "" : "s", r7,
                 I->check, I->fix, I->when, rd, other, wifi_ip, FW_VERSION);
    }
    email_enqueue(subj, body);
    free(body);
}
static void ev_email_test(void)
{
    char *body = malloc(1200); if (!body) return;
    char rd[120]; ev_readings_line(rd, sizeof(rd));
    int act = 0; for (int i = 1; i < EV_COUNT; i++) if (ev_act[i].on) act++;
    snprintf(body, 1200,
             "This is a test from SENTRY %s.\r\n\r\nIf you can read this, e-mail alerts work.\r\n\r\n"
             "Readings now: %s\r\nActive issues: %d\r\nWi-Fi: %s (%d dBm)\r\nDashboard: http://%s/\r\n\r\n-- SENTRY environmental node, fw %s\r\n",
             NODE_ID, rd, act, wifi_ssid, wifi_rssi, wifi_ip, FW_VERSION);
    char subj[64]; snprintf(subj, sizeof(subj), "[SENTRY %s] Test e-mail", NODE_ID);
    email_enqueue(subj, body);
    free(body);
}
static void ev_mqtt(const ev_t *e, const char *state)
{
    if (!mqtt_client || !mqtt_conn) return;
    char j[200];
    snprintf(j, sizeof(j), "{\"node\":\"%s\",\"type\":\"%s\",\"sev\":\"%s\",\"state\":\"%s\",\"value\":%.2f,\"peak\":%.2f,\"t\":%lu}",
             NODE_ID, EVI[e->type].key, SEV_NAME[e->sev], state, e->val, e->peak, (unsigned long)e->t);
    esp_mqtt_client_publish(mqtt_client, "sentry/" NODE_ID "/event", j, 0, 1, 0);
}

// ---- raise / clear ----
static int ev_raise_at(int ty, int sev, float val, uint32_t t, bool sync)
{
    int slot = ev_head;
    ev_t *e = &ev_log[slot];
    memset(e, 0, sizeof(*e));
    e->type = ty; e->sev = sev; e->val = val; e->peak = val; e->t = t; e->flags = sync ? EVF_SYNC : 0;
    ev_head = (ev_head + 1) % EV_LOG_N;
    if (ev_n < EV_LOG_N) ev_n++;
    ev_act[ty].on = 1; ev_act[ty].slot = slot; ev_act[ty].raised_ms = ev_ms(); ev_act[ty].clr_since = 0;
    if (sync) { memmove(&ev_rec[ty][1], &ev_rec[ty][0], sizeof(uint32_t) * (EV_REC_N - 1)); ev_rec[ty][0] = t; }
    ev_total[ty]++;
    ev_mark(sev >= SEV_CRIT);
    ESP_LOGW(TAG, "EVENT %s: %s", SEV_NAME[sev], EVI[ty].title);
    ui_ev_notify(slot);
    ev_mqtt(e, "active");
    if (sev >= SEV_WARN && email_on_for(sev) && (ev_last_mail_ms[ty] == 0 || ev_ms() - ev_last_mail_ms[ty] > 15 * 60000)) {
        ev_last_mail_ms[ty] = ev_ms();
        e->flags |= EVF_MAILED;
        ev_email(e, false);
    }
    return slot;
}
static int ev_raise(int ty, int sev, float val) { uint8_t s; uint32_t t = ev_now(&s); return ev_raise_at(ty, sev, val, t, s); }
static void ev_clear(int ty)
{
    ev_act_t *a = &ev_act[ty];
    if (!a->on) return;
    a->on = 0; a->cond_since = 0; a->clr_since = 0;
    ev_t *e = ev_slot(a->slot);
    a->slot = -1;
    if (!e || e->type != ty || (e->flags & EVF_CLEARED)) return;
    uint8_t s; e->t_clr = ev_now(&s);
    e->flags |= EVF_CLEARED | (s ? EVF_CSYNC : 0);
    ev_mark(false);
    ev_mqtt(e, "cleared");
    if ((e->flags & EVF_MAILED) && email_resolved_on()) ev_email(e, true);
}
// condition with debounce; sev may rise while active (e.g. 86 F warning -> 95 F critical)
static void ev_cond(int ty, bool cond, bool clear_cond, float val, int raise_ms, int clear_ms, int sev)
{
    ev_act_t *a = &ev_act[ty];
    int64_t now = ev_ms();
    if (!a->on) {
        if (cond) { if (!a->cond_since) a->cond_since = now; if (now - a->cond_since >= raise_ms) ev_raise(ty, sev, val); }
        else a->cond_since = 0;
        return;
    }
    ev_t *e = ev_slot(a->slot);
    if (e && e->type == ty) {
        float pk = EVI[ty].low_worse ? fminf(e->peak, val) : fmaxf(e->peak, val);
        if (pk != e->peak) { e->peak = pk; ev_ver++; }
        if (sev > e->sev && cond) {                          // escalation: treat like a new alert
            e->sev = sev; ev_mark(true);
            ui_ev_notify(a->slot);
            if (email_on_for(sev)) { e->flags |= EVF_MAILED; ev_last_mail_ms[ty] = now; ev_email(e, false); }
        }
    }
    if (clear_cond) { if (!a->clr_since) a->clr_since = now; if (now - a->clr_since >= clear_ms) ev_clear(ty); }
    else a->clr_since = 0;
}
// momentary event with a cool-down so it does not repeat every sample
static void ev_oneshot(int ty, int sev, float val, int cooldown_ms)
{
    ev_act_t *a = &ev_act[ty];
    if (a->on || (a->raised_ms && ev_ms() - a->raised_ms < cooldown_ms)) return;
    ev_raise(ty, sev, val);
}
static int ev_active_count(int min_sev)
{
    int n = 0;
    for (int i = 1; i < EV_COUNT; i++) {
        if (!ev_act[i].on) continue;
        ev_t *e = ev_slot(ev_act[i].slot);
        if (e && e->sev >= min_sev) n++;
    }
    return n;
}
static int ev_worst_active(void)
{
    int w = -1;
    for (int i = 1; i < EV_COUNT; i++) if (ev_act[i].on) { ev_t *e = ev_slot(ev_act[i].slot); if (e && e->sev > w) w = e->sev; }
    return w;
}

// ---- the watcher (called every 500 ms from the main loop) ----
static int boot_reason = -1;
static void alerts_eval(void)
{
    int64_t now = ev_ms();
    uint32_t up = (uint32_t)(now / 1000);
    if (up < 20) return;                                  // let everything settle after boot

    // unexpected restart: logged once the clock is known (or after 90 s), stamped with the boot time
    if (boot_reason < 0) {
        int r = esp_reset_reason();
        boot_reason = (r == ESP_RST_BROWNOUT || r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT) ? r : 0;
    }
    if (boot_reason > 0 && (clock_ok() || up > 90)) {
        uint8_t s; uint32_t t = ev_now(&s);
        ev_raise_at(EV_REBOOT, SEV_WARN, (float)boot_reason, s ? t - up : 0, s);
        boot_reason = 0;
    }

    if (s_valid) {
        float f = C2F(s_temp), h = s_hum;
        ev_cond(EV_TEMP_HIGH, f > 86, f < 85, f, 60000, 120000, f > 95 ? SEV_CRIT : SEV_WARN);
        ev_cond(EV_TEMP_LOW, f < 41, f > 42, f, 60000, 120000, f < 35 ? SEV_CRIT : SEV_WARN);
        ev_cond(EV_WARM_LONG, f > 82, f < 80, f, 3 * 3600000, 600000, SEV_WARN);
        ev_cond(EV_HUM_HIGH, h > 70, h < 68, h, 60000, 120000, h > 80 ? SEV_CRIT : SEV_WARN);
        ev_cond(EV_HUM_LOW, h < 20, h > 22, h, 60000, 120000, SEV_WARN);
        // spikes: compare with 5 minutes ago (one sample every 30 s)
        static float st[11], sh[11];
        static int sn = 0;
        static int64_t last = 0;
        if (now - last >= 30000) {
            last = now;
            if (sn == 11) { memmove(st, st + 1, sizeof(float) * 10); memmove(sh, sh + 1, sizeof(float) * 10); sn = 10; }
            st[sn] = f; sh[sn] = h; sn++;
            if (sn == 11) {
                float dT = st[10] - st[0], dH = sh[10] - sh[0];
                if (fabsf(dT) >= 3.0f) ev_oneshot(EV_TEMP_SPIKE, SEV_WARN, dT, 15 * 60000);
                if (fabsf(dH) >= 10.0f) ev_oneshot(EV_HUM_SPIKE, SEV_WARN, dH, 15 * 60000);
            }
        }
        // storm watch: pressure every 15 min, compare with 3 h ago
        static float sp[13];
        static int pn = 0;
        static int64_t plast = 0;
        if (plast == 0 || now - plast >= 15 * 60000) {
            plast = now;
            if (pn == 13) { memmove(sp, sp + 1, sizeof(float) * 12); pn = 12; }
            sp[pn++] = hpa2inHg(s_pres);
            if (pn == 13 && sp[0] - sp[12] >= 0.06f) ev_oneshot(EV_PRES_DROP, SEV_INFO, sp[0] - sp[12], 6 * 3600000);
        }
    }
    if (s_valid && s_gas_valid && !s_aq_cal)
        ev_cond(EV_AIR_POOR, s_iaq > 200, s_iaq < 180, s_iaq, 60000, 120000, s_iaq > 300 ? SEV_CRIT : SEV_WARN);
    bool smoke_on = smoke_state == SMOKE_OK && smoke_alarm;
    ev_cond(EV_SMOKE, smoke_on, !smoke_alarm, (float)smoke_pct, 0, 60000, SEV_CRIT);
    int lvl = smoke_alarm_level();
    (void)lvl;   // smoke is yes / no now - any detection is the alarm itself, no separate "rising" warning
    ev_cond(EV_SMOKE_RISING, false, true, 0, 20000, 60000, SEV_WARN);
    // the node's own health
    ev_cond(EV_BME_LOST, bme_state == BME_LOST || (bme_state == BME_NOT_FOUND && up > 60), bme_state == BME_OK, 0, 30000, 10000, SEV_WARN);
    static bool mq_seen = false;
    if (smoke_state != SMOKE_NOT_CONNECTED) mq_seen = true;
    ev_cond(EV_MQ2_LOST, mq_seen && smoke_state == SMOKE_NOT_CONNECTED, smoke_state != SMOKE_NOT_CONNECTED, 0, 30000, 10000, SEV_WARN);
    static bool wf_seen = false;
    if (wifi_conn) wf_seen = true;
    ev_cond(EV_WIFI_DOWN, !wifi_conn && (wf_seen || up > 120), wifi_conn, (float)wifi_reason, 60000, 10000, SEV_WARN);
    ev_cond(EV_HUB_DOWN, mqtt_uri[0] && wifi_conn && !mqtt_conn && up > 60, mqtt_conn || !mqtt_uri[0], 0, 120000, 10000, SEV_WARN);
    float kb = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024.0f;
    ev_cond(EV_LOW_MEM, kb < 20, kb > 30, kb, 30000, 60000, SEV_WARN);
    // momentary events close themselves after 10 minutes
    for (int i = 1; i < EV_COUNT; i++) if (EVI[i].oneshot && ev_act[i].on && now - ev_act[i].raised_ms > 600000) ev_clear(i);
    // write the log out at most once a minute (flash wear)
    if (ev_dirty && now - ev_dirty_ms > 60000) { ev_dirty_ms = 0; ev_save(); }
}

// ---- preventive maintenance ----
typedef struct { int type, n24, n7, urgency, hour; } maint_t;   // urgency 2 = step in now, 1 = this week
static int maint_list(maint_t *out, int max)
{
    int n = 0;
    for (int ty = 1; ty < EV_COUNT && n < max; ty++) {
        if (ty == EV_PRES_DROP) continue;                       // weather, not a fault
        int n24 = ev_recent(ty, 86400), n7 = ev_recent(ty, 7 * 86400);
        bool crit_now = ev_act[ty].on && ev_slot(ev_act[ty].slot) && ev_slot(ev_act[ty].slot)->sev >= SEV_CRIT;
        int u = 0;
        if (crit_now || n24 >= 3 || (ty == EV_SMOKE && n7 >= 1)) u = 2;
        else if (n7 >= 3 || n24 >= 2 || (ty == EV_REBOOT && n7 >= 2)) u = 1;
        if (!u) continue;
        out[n].type = ty; out[n].n24 = n24; out[n].n7 = n7; out[n].urgency = u; out[n].hour = ev_usual_hour(ty);
        n++;
    }
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) if (out[j].urgency > out[i].urgency) { maint_t t = out[i]; out[i] = out[j]; out[j] = t; }
    return n;
}
