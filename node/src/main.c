// SENTRY sensor node - firmware for the SENTRY custom PCB (ESP32-S3-WROOM-1-N16R8).
//
// Display  (SPI3): SCLK=4 MOSI=5 CS=6 DC=7, RST/BL on MCP23017 GPA2/GPA1     ST7796S 480x320
// Touch    (bit-bang SPI): DIN=47 CLK=48 DO=15, CS on MCP GPA0                XPT2046
// Root I2C (I2C0): SDA=1 SCL=2 -> TCA9548A -> ch0 MCP23017 @0x20, ch1 BME688 @0x77/0x76
// Ethernet (SPI2): SCLK=13 MISO=12 MOSI=11 CS=14 INT=10 RST=9                W5500
// Analog:          MQ-2 AO on GPIO8, battery divider on GPIO3
// Expander:        buzzer GPA4, fan GPA3, POE/USB/BAT LEDs GPA5-7, MQ-2 heater GPB1
//
// Every peripheral is optional: if one is missing the UI still runs and the page
// for that peripheral shows a red fault message instead of data.

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_eth.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/dhcp.h"
#include "esp_netif_net_stack.h"
#include "ping/ping_sock.h"
#include "esp_tls.h"
#include "esp_crt_bundle.h"
#include "mbedtls/base64.h"
#include <fcntl.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "mqtt_client.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "lvgl.h"
#include "bme68x.h"
#include "esp_http_server.h"
#include "esp_sntp.h"
#include "esp_http_client.h"
#include <time.h>
#include <math.h>
#include "web_app.h"            // gzipped single-page web app (built from web/app.html by tools/make_web.py)
#include "board.h"
#include "board_io.h"

static const char *TAG = "node";
#define FW_VERSION "8.6"

// ---- Wi-Fi / MQTT broker / weather API key (src/secrets.h, not in git) ----
#include "secrets.h"

// ---- MQTT / hub config ----
// NODE_ID must be unique per node (use "closet2" on the second one).
#define NODE_ID     "closet1"
#define MQTT_TOPIC  "sentry/" NODE_ID "/data"
#define MQTT_STATUS "sentry/" NODE_ID "/status"

// ---- theme (black + gold) ----
#define COL_BG       0x0A0A0B
#define COL_GOLD     0xE0B54F
#define COL_GOLD_HI  0xFFD98A
#define COL_TEXT     0xF4F7FA
#define COL_MUTED    0xB2B8C2
#define COL_TRACK    0x22252B
#define COL_OK       0x5CE08E
#define COL_WARN     0xFFB020
#define COL_BAD      0xFF3030

// ---- display ----
#define H_RES 480
#define V_RES 320
static spi_device_handle_t spi;

// ---- touch ----
typedef struct { uint16_t ax, ay, bx, by; uint8_t swap, rot, valid; } tcal_t;
static tcal_t tcal = { 0 };
static int cal_step = -1;                   // -1 = not calibrating
static volatile bool touch_ok = false;
static volatile uint32_t touch_count = 0;

// ---- BME688 ----
typedef enum { BME_SEARCHING = 0, BME_OK, BME_NOT_FOUND, BME_LOST } bme_state_t;
static i2c_master_dev_handle_t bme_dev;
static struct bme68x_dev bme;
static struct bme68x_conf bme_conf;
static struct bme68x_heatr_conf bme_heat;
static volatile bool sensor_ok = false;
static volatile bme_state_t bme_state = BME_SEARCHING;
static char bme_diag[32] = "starting";
static uint8_t bme_addr = 0;
static int bme_channel = -1;

// shared sensor values (written by sensor task, read by UI)
static volatile float s_temp = 0, s_hum = 0, s_pres = 0, s_gas = 0;
static volatile float s_temp_raw = 0, s_hum_raw = 0, s_pres_raw = 0;   // straight from the BME688, no offsets
static volatile float s_iaq_raw = 0;                   // IAQ before the user's offset
static volatile bool s_valid = false, s_gas_valid = false;
static volatile int s_aq = 0;               // 0-100 air score, 100 = clean (kept for the hub; = 100 - IAQ/3)
static volatile bool s_aq_cal = true;       // still learning the clean-air baseline (air alerts held off)
// Bosch BSEC 2: Indoor Air Quality index from gas resistance + temperature + humidity.
// IAQ 0-500, lower = cleaner. eCO2 / bVOC are estimates from the gas reading, not real CO2 / VOC sensors.
static volatile float s_iaq = 0, s_siaq = 0, s_eco2 = 0, s_bvoc = 0;
static volatile int s_iaq_acc = 0;          // BSEC accuracy: 0 stabilising, 1 learning, 2 calibrating, 3 calibrated
static volatile bool s_bsec = false;        // true = IAQ from BSEC; false = fallback score from the old method
static char bsec_ver[16] = "";
static volatile uint32_t s_seq = 0;         // increments on every new BME reading
static volatile int64_t s_sample_ms = 0;    // when the last BME reading was taken
// ---- latency statistics ----
// hub: node publishes a reading (QoS 1) -> broker on the Pi acknowledges it (PUBACK)
// web: browser pings the node over the live WebSocket and reports the round trip back
#define LAT_N 60
typedef struct { uint32_t last, min, max, n, lost; uint16_t ring[LAT_N]; int ri, rn; } lat_t;
static lat_t lat_hub = { .min = UINT32_MAX }, lat_web = { .min = UINT32_MAX };
static portMUX_TYPE lat_mux = portMUX_INITIALIZER_UNLOCKED;
static void lat_add(lat_t *l, uint32_t ms)
{
    taskENTER_CRITICAL(&lat_mux);
    l->last = ms; l->n++;
    if (ms < l->min) l->min = ms;
    if (ms > l->max) l->max = ms;
    l->ring[l->ri] = ms > 65535 ? 65535 : ms; l->ri = (l->ri + 1) % LAT_N;
    if (l->rn < LAT_N) l->rn++;
    taskEXIT_CRITICAL(&lat_mux);
}
static uint32_t lat_avg(const lat_t *l)          // average of the last 60 samples
{
    if (!l->rn) return 0;
    uint32_t sum = 0;
    for (int i = 0; i < l->rn; i++) sum += l->ring[i];
    return sum / l->rn;
}
static int lat_ring_json(const lat_t *l, char *o, size_t n)   // oldest -> newest
{
    int k = snprintf(o, n, "[");
    for (int i = 0; i < l->rn && k < (int)n - 8; i++) k += snprintf(o + k, n - k, "%s%u", i ? "," : "", l->ring[(l->ri - l->rn + i + LAT_N) % LAT_N]);
    k += snprintf(o + k, n - k, "]");
    return k;
}

// ---- smoke (MQ-2) + battery ----
typedef enum { SMOKE_NOT_CONNECTED = 0, SMOKE_WARMING, SMOKE_OK } smoke_state_t;
static volatile smoke_state_t smoke_state = SMOKE_NOT_CONNECTED;
static volatile int smoke_mv = 0, smoke_pct = 0, batt_mv = -1;   // smoke_pct = % rise over clean air
static volatile bool smoke_alarm = false;
static volatile int64_t smoke_last_ms = 0;   // last time smoke was detected (for "seen in the last 10 min")

// ---- buzzer codes (on, off, on, off ... in ms) ----
static const uint16_t TUNE_BOOT[]   = { 70, 60, 70, 60, 260 };                  // short-short-long: powered up
static const uint16_t TUNE_UNMUTE[] = { 60, 60, 140 };
static const uint16_t BEEP_SMOKE[]  = { 500, 500, 500, 500, 500 };              // 3 long = smoke (fire-alarm T3 pattern)
static const uint16_t BEEP_TEMP[]   = { 400, 250, 400 };                        // 2 long = temperature
static const uint16_t BEEP_HUM[]    = { 600, 200, 120 };                        // long + short = humidity
static const uint16_t BEEP_AIR[]    = { 120, 120, 120, 120, 120 };              // 3 short = air quality
static const uint16_t BEEP_MULTI[]  = { 80, 80, 80, 80, 80, 80, 80, 80, 80 };   // 5 rapid = 2+ problems at once
static const uint16_t BEEP_WARN[]   = { 60 };                                   // 1 chirp = early warning
#define PLAY(seq, force) board_play(seq, sizeof(seq) / sizeof(seq[0]), force)
static char alarm_msg[48] = "";

// ---- US unit helpers ----
static inline float C2F(float c) { return c * 9.0f / 5.0f + 32.0f; }
static inline float hpa2inHg(float h) { return h * 0.0295299830714f; }
static int air_index(float kohm);

// ---- history ring buffer: 2880 samples (5 min -> 10 days, 15 min -> 30 days) ----
#define HIST_SAMPLES 2880
#define HIST_MINUTES 5          // TESTING: one sample every 5 min (set back to 15 for 30 days of history)
#define HIST_INTERVAL_MS (HIST_MINUTES * 60 * 1000)
typedef struct { int16_t t, h, p, a; } hist_pt;
EXT_RAM_BSS_ATTR static hist_pt hist[HIST_SAMPLES];   // 23 KB, lives in PSRAM
EXT_RAM_BSS_ATTR static int16_t hist_s[HIST_SAMPLES];  // smoke per sample: 100 = detected, 0 = clear, -1 = no reading
static int hist_head = 0, hist_count = 0;
static int64_t last_hist_ms = 0;

// ---- trend detection ----
#define TREND_WIN 30   // 30 readings x 2 s = 1 minute window
static float trend_temp[TREND_WIN], trend_hum[TREND_WIN], trend_pres[TREND_WIN];
static int trend_idx = 0, trend_n = 0;
static char predict_msg[64] = "";

// ---- ethernet (W5500) ----
typedef enum { ETH_STARTING = 0, ETH_NO_CHIP, ETH_NO_CABLE, ETH_NO_IP, ETH_UP } eth_state_t;
static volatile eth_state_t eth_state = ETH_STARTING;
static esp_netif_t *eth_netif = NULL;
static esp_eth_handle_t g_eth = NULL;
static char net_ip[20] = "---", net_mask[20] = "---", net_gw[20] = "---";
static char net_mac[20] = "---", net_dns[20] = "---";
static volatile bool net_link = false, net_gotip = false;
static volatile int eth_speed = 0;          // 10 / 100
static volatile bool eth_full_duplex = false;
static volatile uint32_t eth_rx_frames = 0, eth_disc_frames = 0, eth_link_changes = 0;

// ---- wifi state ----
static esp_netif_t *wifi_netif = NULL, *ap_netif = NULL;
// Built-in hotspot: campus / guest Wi-Fi (client isolation) blocks phones from reaching the node,
// so the node also runs its own access point. Join it and open http://192.168.4.1
#define AP_SSID "SENTRY-" NODE_ID
#define AP_PASS "sentry1234"
#define AP_IP   "192.168.4.1"
static uint8_t ap_on = 1;
static volatile int ap_clients = 0;
static volatile bool wifi_conn = false;
static volatile int wifi_reason = 0;
static char wifi_ssid[40] = "---", wifi_bssid[20] = "---", wifi_ip[20] = "---", wifi_auth[16] = "---";
// extra link details for the Wi-Fi page
static char wifi_mask[20] = "--", wifi_gw[20] = "--", wifi_dns1[20] = "--", wifi_dns2[20] = "--", wifi_mac[20] = "--", wifi_phy[16] = "--";
static volatile int wifi_drops = 0, wifi_last_drop = 0;
static volatile int64_t wifi_since = 0;          // ms when the current link got its IP
static int wifi_rssi = 0, wifi_chan = 0;

// ---- switch discovery (LLDP / CDP / FDP) ----
static char sw_proto[12] = "---", sw_name[40] = "Listening...", sw_port[40] = "---";
static char sw_vlan[16] = "---", sw_vmode[24] = "---", sw_mgmt[20] = "---";
static int sw_vlan_count = 0;
static volatile bool sw_found = false;

// ---- web server ----
static httpd_handle_t g_httpd = NULL;
static int g_ws_fd = -1;
static int64_t g_boot_us = 0;

// ---- weather (Orlando) ----
#define OWM_LAT "28.54"
#define OWM_LON "-81.38"
static char owm_key[48] = "";
static char wx_cond[16] = "";
static int wx_temp = -999;
static int wx_pres_hpa = 0;                 // sea-level pressure from the weather report (for calibration)
static volatile bool wx_valid = false, wx_refetch = false;
static char wx_msg[24] = "Weather...";

// ---- UI objects ----
static lv_obj_t *home_clock = NULL;
static lv_obj_t *wx_icon = NULL, *wx_temp_lbl = NULL, *wx_cond_lbl = NULL;
static lv_obj_t *g_tv = NULL, *g_home_tile = NULL, *g_set_tile = NULL;
static lv_obj_t *dim_ov = NULL;
static volatile bool settings_dirty = false;   // set by web handler, applied in the LVGL loop
static bool screen_asleep = false;

// ---- user settings (NVS namespace "cfg") ----
typedef struct {
    uint8_t ver;
    uint8_t buzzer_on;     // 1 = sounds, 0 = muted
    uint8_t bright;        // 25..100 %
    uint8_t units_c;       // 0 = F, 1 = C
    uint8_t smoke_sens;    // 0 low, 1 medium, 2 high
    uint8_t fan_mode;      // 0 auto, 1 on, 2 off
    uint8_t sleep_min;     // 0 = never
    int8_t  toffs_x2;      // (v3, unused - replaced by toffs_x10)
    uint8_t lcd_inv;       // 1 = invert colours
    uint8_t rot180;        // 1 = screen upside down
    int16_t toffs_x10;     // temperature offset, 0.1 F steps
    int8_t  hoffs;         // humidity offset, % RH
    int16_t poffs_x100;    // pressure offset, 0.01 inHg steps (v6)
    int16_t iaq_offs;      // IAQ offset, index points (v6)
} settings_t;
#define SET_VER 6
#define SET_V4_BYTES 13    // ver .. hoffs = the whole v4 layout (14 bytes with padding)
_Static_assert(sizeof(settings_t) == 18, "settings layout changed - add a migration");
// Factory sensor offsets: matched to a Taylor reference (75.3 F / 51 %) on the bench.
// BME688 reads warm from self-heating + the ESP32 next to it.
#define TOFFS_DEFAULT_X10 (-23)
#define HOFFS_DEFAULT     (-2)
static settings_t cfg = { SET_VER, 1, 100, 0, 1, 1, 0, 0, 0, 0, TOFFS_DEFAULT_X10, HOFFS_DEFAULT, 0, 0 };   // fan defaults to ON
static char mqtt_uri[96] = "", mqtt_user[40] = "", mqtt_pass[48] = "";
static volatile bool mqtt_restart = false;
static const int SMOKE_ALARM_RISE[3] = { 15, 10, 6 };     // % rise over clean air that counts as smoke (Low / Medium / High)
static const char *SENS_NAME[3] = { "Low", "Medium", "High" };
static const char *FAN_NAME[3] = { "Auto", "On", "Off" };

static void settings_save(void)
{
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "set", &cfg, sizeof(cfg));
    nvs_set_str(h, "mqtt", mqtt_uri);
    nvs_set_str(h, "muser", mqtt_user);
    nvs_set_str(h, "mpass", mqtt_pass);
    nvs_commit(h);
    nvs_close(h);
}
static void settings_load(void)
{
    strncpy(mqtt_uri, MQTT_BROKER, sizeof(mqtt_uri) - 1);
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READONLY, &h) != ESP_OK) return;
    settings_t tmp; size_t sz = sizeof(tmp);
    if (nvs_get_blob(h, "set", &tmp, &sz) == ESP_OK) {
        if (sz == sizeof(tmp) && tmp.ver == SET_VER) cfg = tmp;
        else if ((sz == 14 && tmp.ver == 4) || (sz == 16 && tmp.ver == 5)) {   // v7.5 (v4) or the mmHg test build (v5)
            memcpy(&cfg, &tmp, SET_V4_BYTES);
            cfg.poffs_x100 = 0; cfg.iaq_offs = 0;
            if (tmp.ver == 5) {                          // v5 kept a pressure offset in 0.1 mmHg at byte 14
                int16_t mm10; memcpy(&mm10, (uint8_t *)&tmp + 14, 2);
                cfg.poffs_x100 = (int16_t)lroundf(mm10 / 10.0f / 25.4f * 100.0f);
            }
            cfg.ver = SET_VER;
        }
        else if (sz == 10 && tmp.ver == 3) {             // v3 -> v4: keep the user's choices, add sensor offsets
            memcpy(&cfg, &tmp, 7);                       // ver..sleep_min
            cfg.lcd_inv = ((uint8_t *)&tmp)[8]; cfg.rot180 = ((uint8_t *)&tmp)[9];
            cfg.ver = SET_VER; cfg.bright = 100;
        }
    }
    sz = sizeof(mqtt_uri);  nvs_get_str(h, "mqtt", mqtt_uri, &sz);
    sz = sizeof(mqtt_user); nvs_get_str(h, "muser", mqtt_user, &sz);
    sz = sizeof(mqtt_pass); nvs_get_str(h, "mpass", mqtt_pass, &sz);
    nvs_close(h);
    if (cfg.bright < 25 || cfg.bright > 100) cfg.bright = 100;
    if (cfg.smoke_sens > 2) cfg.smoke_sens = 1;
    if (cfg.fan_mode > 2) cfg.fan_mode = 0;
}
static inline float temp_offset_f(void) { return cfg.toffs_x10 * 0.1f; }
static inline float hum_offset(void) { return cfg.hoffs; }
static inline float pres_offset_inhg(void) { return cfg.poffs_x100 * 0.01f; }
static inline int iaq_offset(void) { return cfg.iaq_offs; }
static inline int smoke_alarm_level(void) { return SMOKE_ALARM_RISE[cfg.smoke_sens]; }

static void lv_tick_task(void *a) { (void)a; lv_tick_inc(1); }

// style setters that only touch the object when the value really changes (fewer redraws)
static void set_col(lv_obj_t *o, uint32_t c)
{
    lv_color_t n = lv_color_hex(c);
    if (lv_obj_get_style_text_color(o, 0).full != n.full) lv_obj_set_style_text_color(o, n, 0);
}
static void set_arc_col(lv_obj_t *o, uint32_t c)
{
    lv_color_t n = lv_color_hex(c);
    if (lv_obj_get_style_arc_color(o, LV_PART_INDICATOR).full != n.full) lv_obj_set_style_arc_color(o, n, LV_PART_INDICATOR);
}
static void set_bg_col(lv_obj_t *o, uint32_t c)
{
    lv_color_t n = lv_color_hex(c);
    if (lv_obj_get_style_bg_color(o, 0).full != n.full) {
        lv_obj_set_style_bg_color(o, n, 0);
        lv_obj_set_style_shadow_color(o, n, 0);
    }
}

static void set_text(lv_obj_t *l, const char *s)
{
    if (!l) return;
    const char *cur = lv_label_get_text(l);
    if (cur && strcmp(cur, s) == 0) return;    // avoid needless redraws
    lv_label_set_text(l, s);
}

// ================= DISPLAY =================
static spi_transaction_t lcd_trans;
static bool lcd_dma_pending = false;
static void lcd_drain(void)              // wait for the last background pixel transfer
{
    if (!lcd_dma_pending) return;
    spi_transaction_t *r;
    spi_device_get_trans_result(spi, &r, portMAX_DELAY);
    gpio_set_level(LCD_CS, 1);
    lcd_dma_pending = false;
}
// CS and DC must never change while a pixel transfer is still running
static void cs(int l) { lcd_drain(); gpio_set_level(LCD_CS, l); }
static void dc(int l) { lcd_drain(); gpio_set_level(LCD_DC, l); }
static void spi_send(const uint8_t *d, int n)
{
    if (!n) return;
    spi_transaction_t t = { 0 };
    t.length = n * 8; t.tx_buffer = d;
    spi_device_polling_transmit(spi, &t);
}
static void wr_cmd(uint8_t c) { dc(0); cs(0); spi_send(&c, 1); cs(1); }
static void wr_data(uint8_t d) { dc(1); cs(0); spi_send(&d, 1); cs(1); }
static void wr_cmd_data(uint8_t c, const uint8_t *d, int n) { wr_cmd(c); for (int i = 0; i < n; i++) wr_data(d[i]); }
static void apply_lcd_mode(void)
{
    // landscape: MV|BGR = 0x28, upside down: MY|MX|MV|BGR = 0xE8
    uint8_t mad = cfg.rot180 ? 0xE8 : 0x28;
    wr_cmd_data(0x36, &mad, 1);
    wr_cmd(cfg.lcd_inv ? 0x21 : 0x20);
}
static void init_reg(void)   // ST7796S
{
    wr_cmd(0x01); vTaskDelay(pdMS_TO_TICKS(120));            // software reset
    wr_cmd(0x11); vTaskDelay(pdMS_TO_TICKS(120));            // sleep out
    wr_cmd_data(0xF0, (const uint8_t[]){ 0xC3 }, 1);          // command set 2 enable
    wr_cmd_data(0xF0, (const uint8_t[]){ 0x96 }, 1);
    wr_cmd_data(0x3A, (const uint8_t[]){ 0x55 }, 1);          // 16-bit colour
    wr_cmd_data(0xB4, (const uint8_t[]){ 0x01 }, 1);
    wr_cmd_data(0xB6, (const uint8_t[]){ 0x80, 0x02, 0x3B }, 3);
    wr_cmd_data(0xE8, (const uint8_t[]){ 0x40, 0x8A, 0x00, 0x00, 0x29, 0x19, 0xA5, 0x33 }, 8);
    wr_cmd_data(0xC1, (const uint8_t[]){ 0x06 }, 1);
    wr_cmd_data(0xC2, (const uint8_t[]){ 0xA7 }, 1);
    wr_cmd_data(0xC5, (const uint8_t[]){ 0x18 }, 1);
    vTaskDelay(pdMS_TO_TICKS(120));
    wr_cmd_data(0xE0, (const uint8_t[]){ 0xF0, 0x09, 0x0B, 0x06, 0x04, 0x15, 0x2F, 0x54, 0x42, 0x3C, 0x17, 0x14, 0x18, 0x1B }, 14);
    wr_cmd_data(0xE1, (const uint8_t[]){ 0xE0, 0x09, 0x0B, 0x06, 0x04, 0x03, 0x2B, 0x43, 0x42, 0x3B, 0x16, 0x14, 0x17, 0x1B }, 14);
    vTaskDelay(pdMS_TO_TICKS(120));
    wr_cmd_data(0xF0, (const uint8_t[]){ 0x3C }, 1);          // command set 2 disable
    wr_cmd_data(0xF0, (const uint8_t[]){ 0x69 }, 1);
    apply_lcd_mode();
    wr_cmd(0x29); vTaskDelay(pdMS_TO_TICKS(20));             // display on
}
static void set_window(int x0, int y0, int x1, int y1)
{
    wr_cmd(0x2A); wr_data(x0 >> 8); wr_data(x0); wr_data(x1 >> 8); wr_data(x1);
    wr_cmd(0x2B); wr_data(y0 >> 8); wr_data(y0); wr_data(y1 >> 8); wr_data(y1);
    wr_cmd(0x2C);
}
static lv_disp_draw_buf_t draw_buf;
#define BUF_LINES 16     // 2 x 15 KB DMA band buffers in internal RAM (was 24 lines = 2 x 23 KB)
static lv_color_t buf1[H_RES * BUF_LINES];
static lv_color_t buf2[H_RES * BUF_LINES];
// Pixels go out by DMA in the background while LVGL renders the next chunk into the other buffer.
static void flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *cp)
{
    set_window(area->x1, area->y1, area->x2, area->y2);      // drains the previous transfer first
    int n = (area->x2 - area->x1 + 1) * (area->y2 - area->y1 + 1);
    dc(1); cs(0);                                            // (both wait for any running transfer)
    memset(&lcd_trans, 0, sizeof(lcd_trans));
    lcd_trans.length = n * 16;
    lcd_trans.tx_buffer = cp;
    if (spi_device_queue_trans(spi, &lcd_trans, portMAX_DELAY) == ESP_OK) lcd_dma_pending = true;
    else cs(1);
    lv_disp_flush_ready(drv);
}
static void lcd_fill(uint16_t rgb565)
{
    static uint16_t line[H_RES];
    uint16_t sw = (rgb565 >> 8) | (rgb565 << 8);
    for (int i = 0; i < H_RES; i++) line[i] = sw;
    set_window(0, 0, H_RES - 1, V_RES - 1);
    dc(1); cs(0);
    for (int y = 0; y < V_RES; y++) spi_send((const uint8_t *)line, sizeof(line));
    cs(1);
}

// ================= TOUCH (XPT2046, bit-banged SPI) =================
// The three data wires can be auto-detected in any order (header SDA / SCL / MISO).
static const uint8_t TP_PERM[6][3] = {      // { DIN, CLK, DO }
    { TP_DIN, TP_CLK, TP_DO }, { TP_CLK, TP_DIN, TP_DO }, { TP_DIN, TP_DO, TP_CLK },
    { TP_DO, TP_DIN, TP_CLK }, { TP_CLK, TP_DO, TP_DIN }, { TP_DO, TP_CLK, TP_DIN },
};
static int tp_perm = 0, tp_din = TP_DIN, tp_clk = TP_CLK, tp_do = TP_DO;
static bool tp_perm_locked = false;
static void tp_apply_pins(int perm)
{
    tp_perm = perm;
    tp_din = TP_PERM[perm][0]; tp_clk = TP_PERM[perm][1]; tp_do = TP_PERM[perm][2];
    gpio_config_t o = { .mode = GPIO_MODE_OUTPUT, .pin_bit_mask = (1ULL << tp_din) | (1ULL << tp_clk) };
    gpio_config(&o);
    gpio_config_t in = { .mode = GPIO_MODE_INPUT, .pin_bit_mask = 1ULL << tp_do, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&in);
    gpio_set_level(tp_clk, 0);
    gpio_set_level(tp_din, 0);
}
static uint16_t xpt_cmd(uint8_t cmd)
{
    for (int i = 7; i >= 0; i--) {
        gpio_set_level(tp_din, (cmd >> i) & 1);
        esp_rom_delay_us(2);
        gpio_set_level(tp_clk, 1); esp_rom_delay_us(2);
        gpio_set_level(tp_clk, 0);
    }
    gpio_set_level(tp_din, 0);
    uint16_t v = 0;
    for (int i = 0; i < 16; i++) {
        esp_rom_delay_us(2);
        gpio_set_level(tp_clk, 1); esp_rom_delay_us(2);
        v = (v << 1) | gpio_get_level(tp_do);
        gpio_set_level(tp_clk, 0);
    }
    return (v >> 3) & 0x0FFF;
}
static int cmp_u16(const void *a, const void *b) { return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b; }
// live diagnostics shown on the calibration screen
static volatile int tp_dbg_irq = -1, tp_dbg_z1 = 0, tp_dbg_z2 = 0, tp_dbg_x = 0, tp_dbg_y = 0;
static void tp_cs(bool active) { board_mcp_set_a(MCP_A_TP_RST, active ? 0 : 1); }
// Raw touch read. Returns true while pressed; rx/ry are 12-bit panel values.
static bool xpt_read_raw(uint16_t *rx, uint16_t *ry)
{
    // 1) pen-down check on T_IRQ (MCP GPB6, low while touched)
    uint8_t gpb = 0xFF;
    bool irq_ok = board_mcp_read_b(&gpb) == ESP_OK;
    tp_dbg_irq = irq_ok ? ((gpb >> MCP_B_TP_INT) & 1) : -1;
    if (irq_ok && tp_dbg_irq == 1) return false;            // not touched: no SPI traffic at all
    // 2) read pressure + position with T_CS low
    tp_cs(true);
    int z1 = xpt_cmd(0xB1), z2 = xpt_cmd(0xC1);
    uint16_t xs[7], ys[7];
    xpt_cmd(0xD1);                                          // first conversion after a mux change is noisy
    for (int i = 0; i < 7; i++) { xs[i] = xpt_cmd(0xD1); ys[i] = xpt_cmd(0x91); }
    xpt_cmd(0x90);                                          // PD=00: power down, re-arm T_IRQ
    tp_cs(false);
    qsort(xs, 7, sizeof(uint16_t), cmp_u16);
    qsort(ys, 7, sizeof(uint16_t), cmp_u16);
    tp_dbg_z1 = z1; tp_dbg_z2 = z2; tp_dbg_x = xs[3]; tp_dbg_y = ys[3];
    bool dead = (z1 == 0 && z2 == 0 && xs[3] == 0) || (z1 == 4095 && z2 == 4095 && xs[3] == 4095);
    if (irq_ok && tp_dbg_irq == 0 && dead && !tp_perm_locked) {
        tp_apply_pins((tp_perm + 1) % 6);                   // finger is down but no data: try another wire order
        ESP_LOGW(TAG, "touch: no data, trying DIN=%d CLK=%d DO=%d", tp_din, tp_clk, tp_do);
        return false;
    }
    if (!dead && irq_ok && tp_dbg_irq == 0 && !tp_perm_locked && z1 > 20 && z1 < 4075) {
        tp_perm_locked = true;                              // found a working order: keep it
        nvs_handle_t h;
        if (nvs_open("cfg", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "tpperm", (uint8_t)tp_perm); nvs_commit(h); nvs_close(h); }
        ESP_LOGI(TAG, "touch: wires found DIN=%d CLK=%d DO=%d", tp_din, tp_clk, tp_do);
    }
    // 3) reject a dead bus (all 0s or all 1s) and weak presses
    if (z1 < 20 || z1 > 4075 || z2 < 20 || z2 > 4085) return false;
    if (xs[3] < 50 || xs[3] > 4050 || ys[3] < 50 || ys[3] > 4050) return false;
    if (4095 + z1 - z2 < TP_Z_THRESHOLD) return false;
    *rx = xs[3]; *ry = ys[3];
    return true;
}
static bool touch_map(uint16_t rx, uint16_t ry, int *sx, int *sy)
{
    if (!tcal.valid) return false;
    int u = tcal.swap ? ry : rx, v = tcal.swap ? rx : ry;
    int uA = tcal.swap ? tcal.ay : tcal.ax, uB = tcal.swap ? tcal.by : tcal.bx;
    int vA = tcal.swap ? tcal.ax : tcal.ay, vB = tcal.swap ? tcal.bx : tcal.by;
    if (uB == uA || vB == vA) return false;
    int x = 40 + (u - uA) * (H_RES - 80) / (uB - uA);
    int y = 40 + (v - vA) * (V_RES - 80) / (vB - vA);
    if (cfg.rot180 != tcal.rot) { x = H_RES - 1 - x; y = V_RES - 1 - y; }
    if (x < 0) x = 0;
    if (x >= H_RES) x = H_RES - 1;
    if (y < 0) y = 0;
    if (y >= V_RES) y = V_RES - 1;
    *sx = x; *sy = y;
    return true;
}
static void tcal_save(void)
{
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "tcal", &tcal, sizeof(tcal));
    nvs_commit(h); nvs_close(h);
}
static void tcal_load(void)
{
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READONLY, &h) != ESP_OK) return;
    size_t sz = sizeof(tcal);
    if (nvs_get_blob(h, "tcal", &tcal, &sz) != ESP_OK || sz != sizeof(tcal)) memset(&tcal, 0, sizeof(tcal));
    nvs_close(h);
}
static bool tcal_saved = false;
static void touch_init(void)
{
    uint8_t perm = 0;
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "tpperm", &perm) == ESP_OK && perm < 6) tp_perm_locked = true; else perm = 0;
        nvs_close(h);
    }
    tp_apply_pins(perm);
    tp_cs(true);
    xpt_cmd(0x90);                          // PD=00: power-down between conversions, T_IRQ enabled
    tp_cs(false);
    tcal_load();
    tcal_saved = tcal.valid;
    if (!tcal.valid) {                      // never calibrated: typical 4" XPT2046 landscape values (not saved)
        tcal.ax = 3700; tcal.ay = 300; tcal.bx = 400; tcal.by = 3750; tcal.swap = 1; tcal.rot = cfg.rot180; tcal.valid = 1;
    }
    ESP_LOGI(TAG, "touch XPT2046 ready, calibration %s", tcal_saved ? "loaded" : "not saved yet -> calibrating");
}
// Debounced touch: a press must be seen twice, a release three times; the point is smoothed
// and single-sample jumps (resistive-panel noise) are dropped.
// Flick detection: once the finger has moved SWIPE_PX sideways (and clearly more sideways than
// up/down) a page change is requested; the main loop performs it.
#define SWIPE_PX 36
static volatile int swipe_req = 0;          // +1 next page, -1 previous
static void touch_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    (void)drv;
    static int lx = 0, ly = 0, on_cnt = 0, off_cnt = 0, sx0 = 0, sy0 = 0;
    static bool down = false, swiped = false;
    uint16_t rx, ry;
    int x, y;
    bool raw = cal_step < 0 && xpt_read_raw(&rx, &ry) && touch_map(rx, ry, &x, &y);
    if (raw) {
        off_cnt = 0;
        if (!down) {
            if (++on_cnt >= 2) { down = true; lx = x; ly = y; sx0 = x; sy0 = y; swiped = false; touch_ok = true; touch_count++; }
        } else {
            int dx = x - lx, dy = y - ly;
            if (dx * dx + dy * dy < 90 * 90) {           // ignore wild single-sample jumps
                lx = (lx + x * 3) / 4;                    // light smoothing, still follows swipes
                ly = (ly + y * 3) / 4;
            }
            int mx = lx - sx0, my = ly - sy0;
            static int64_t last_swipe = 0;
            int64_t tnow = esp_timer_get_time() / 1000;
            if (!swiped && abs(mx) >= SWIPE_PX && abs(mx) * 2 > abs(my) * 3) {
                swiped = true;                           // one page per touch, however long the drag
                if (tnow - last_swipe > 350) {           // ignore bounces right after a page change
                    last_swipe = tnow;
                    swipe_req = mx < 0 ? 1 : -1;         // finger moved left -> next page
                }
            }
        }
    } else {
        on_cnt = 0;
        if (down && ++off_cnt >= 3) down = false;
    }
    data->point.x = lx; data->point.y = ly;
    data->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

// ================= BME688 =================
static BME68X_INTF_RET_TYPE bme_rd(uint8_t reg, uint8_t *d, uint32_t len, void *p)
{
    (void)p;
    board_i2c_lock();
    esp_err_t e = i2c_master_transmit_receive(bme_dev, &reg, 1, d, len, 200);
    board_i2c_unlock();
    return e == ESP_OK ? 0 : -1;
}
static BME68X_INTF_RET_TYPE bme_wr(uint8_t reg, const uint8_t *d, uint32_t len, void *p)
{
    (void)p;
    uint8_t b[64];
    if (len + 1 > sizeof(b)) return -1;
    b[0] = reg; memcpy(&b[1], d, len);
    board_i2c_lock();
    esp_err_t e = i2c_master_transmit(bme_dev, b, len + 1, 200);
    board_i2c_unlock();
    return e == ESP_OK ? 0 : -1;
}
static void bme_us(uint32_t pe, void *p) { (void)p; esp_rom_delay_us(pe); }

static bool bme_try_init(void)
{
    uint8_t addr; int ch;
    if (!board_bme_locate(&addr, &ch, bme_diag, sizeof(bme_diag))) {
        bme_state = (bme_state == BME_OK || bme_state == BME_LOST) ? BME_LOST : BME_NOT_FOUND;
        return false;
    }
    if (bme_dev) { i2c_master_bus_rm_device(bme_dev); bme_dev = NULL; }
    i2c_device_config_t sd = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = I2C_ROOT_HZ };
    if (i2c_master_bus_add_device(board_root_bus(), &sd, &bme_dev) != ESP_OK) return false;
    memset(&bme, 0, sizeof(bme));
    bme.intf = BME68X_I2C_INTF; bme.read = bme_rd; bme.write = bme_wr; bme.delay_us = bme_us; bme.amb_temp = 25;
    int8_t r = bme68x_init(&bme);
    if (r != BME68X_OK) {
        snprintf(bme_diag, sizeof(bme_diag), "Init err %d", r);
        ESP_LOGW(TAG, "BME688 at 0x%02X answered but Bosch init failed (%d)", addr, r);
        bme_state = BME_NOT_FOUND;
        return false;
    }
    bme_conf.os_hum = BME68X_OS_2X; bme_conf.os_pres = BME68X_OS_4X; bme_conf.os_temp = BME68X_OS_8X;
    bme_conf.filter = BME68X_FILTER_SIZE_3; bme_conf.odr = BME68X_ODR_NONE;
    bme68x_set_conf(&bme_conf, &bme);
    bme_heat.enable = BME68X_ENABLE; bme_heat.heatr_temp = 320; bme_heat.heatr_dur = 150;
    bme68x_set_heatr_conf(BME68X_FORCED_MODE, &bme_heat, &bme);
    bme_addr = addr; bme_channel = ch;
    bme_state = BME_OK;
    sensor_ok = true;
    ESP_LOGI(TAG, "BME688 ready at 0x%02X (%s)", addr, bme_diag);
    return true;
}

// ================= BSEC (Bosch IAQ) =================
static float sat_vp(float tc) { return 6.112f * expf(17.62f * tc / (243.12f + tc)); }
#include "bsec_interface.h"
#include "camera.h"
#include "bsec_config_iaq.h"
#define BSEC_CHECK_INPUT(x, shift) ((x) & (1 << ((shift) - 1)))
EXT_RAM_BSS_ATTR static uint8_t bsec_work[BSEC_MAX_WORKBUFFER_SIZE];
static bsec_bme_settings_t bsec_set;
static int64_t bsec_saved_ms = 0;          // when the learned state was last written to flash
static int bsec_saved_acc = -1;

static void bsec_state_save(void)
{
    uint8_t st[BSEC_MAX_STATE_BLOB_SIZE]; uint32_t n = 0;
    if (bsec_get_state(0, st, sizeof(st), bsec_work, sizeof(bsec_work), &n) != BSEC_OK || n == 0) return;
    nvs_handle_t h;
    if (nvs_open("bsec", NVS_READWRITE, &h) != ESP_OK) return;
    esp_err_t e = nvs_set_blob(h, "state", st, n);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "BSEC state saved (%u bytes, accuracy %d): %s", (unsigned)n, s_iaq_acc, esp_err_to_name(e));
}
static void bsec_state_load(void)
{
    uint8_t st[BSEC_MAX_STATE_BLOB_SIZE]; size_t n = sizeof(st);
    nvs_handle_t h;
    if (nvs_open("bsec", NVS_READONLY, &h) != ESP_OK) return;
    esp_err_t e = nvs_get_blob(h, "state", st, &n);
    nvs_close(h);
    if (e != ESP_OK || n == 0) return;
    bsec_library_return_t r = bsec_set_state(st, n, bsec_work, sizeof(bsec_work));
    ESP_LOGI(TAG, "BSEC state restored (%u bytes): %d", (unsigned)n, r);
}
static void bsec_state_clear(void)            // forget the learned baseline (node moved to a new room)
{
    nvs_handle_t h;
    if (nvs_open("bsec", NVS_READWRITE, &h) == ESP_OK) { nvs_erase_key(h, "state"); nvs_commit(h); nvs_close(h); }
}
static bool bsec_start(void)
{
    bsec_version_t v;
    bsec_library_return_t r = bsec_init();
    if (r != BSEC_OK) { ESP_LOGE(TAG, "BSEC init failed %d - using the basic air score", r); return false; }
    bsec_get_version(&v);
    snprintf(bsec_ver, sizeof(bsec_ver), "%d.%d.%d.%d", v.major, v.minor, v.major_bugfix, v.minor_bugfix);
    r = bsec_set_configuration(bsec_config_iaq, sizeof(bsec_config_iaq), bsec_work, sizeof(bsec_work));
    if (r != BSEC_OK) { ESP_LOGE(TAG, "BSEC config rejected %d - using the basic air score", r); return false; }
    bsec_state_load();
    static const uint8_t ids[] = { BSEC_OUTPUT_IAQ, BSEC_OUTPUT_STATIC_IAQ, BSEC_OUTPUT_CO2_EQUIVALENT,
                                   BSEC_OUTPUT_BREATH_VOC_EQUIVALENT, BSEC_OUTPUT_STABILIZATION_STATUS,
                                   BSEC_OUTPUT_RUN_IN_STATUS };
    bsec_sensor_configuration_t req[sizeof(ids)], need[BSEC_MAX_PHYSICAL_SENSOR];
    for (int i = 0; i < (int)sizeof(ids); i++) { req[i].sensor_id = ids[i]; req[i].sample_rate = BSEC_SAMPLE_RATE_LP; }
    uint8_t n_need = BSEC_MAX_PHYSICAL_SENSOR;
    r = bsec_update_subscription(req, sizeof(ids), need, &n_need);
    if (r != BSEC_OK) { ESP_LOGE(TAG, "BSEC subscription failed %d - using the basic air score", r); return false; }
    memset(&bsec_set, 0, sizeof(bsec_set));
    ESP_LOGI(TAG, "BSEC %s running: IAQ every 3 s (low-power mode)", bsec_ver);
    return true;
}
static inline float iaq_adjust(float raw) { float v = raw + iaq_offset(); return v < 0 ? 0 : (v > 500 ? 500 : v); }
static inline int iaq_to_score(float iaq) { int s = (int)(100.0f - iaq / 3.0f + 0.5f); return s < 0 ? 0 : (s > 100 ? 100 : s); }
// Store T / RH / P from one reading, with the user's calibration offsets (same as before BSEC)
static void bme_store_tph(const struct bme68x_data *d)
{
    float tc = d->temperature;
    float tc2 = tc + temp_offset_f() * 5.0f / 9.0f;
    s_temp_raw = tc; s_hum_raw = d->humidity;
    float rh = d->humidity * sat_vp(tc) / sat_vp(tc2) + hum_offset();   // keep dew point, then trim
    if (rh > 100) rh = 100;
    if (rh < 0) rh = 0;
    s_pres_raw = d->pressure / 100.0f;
    s_temp = tc2; s_hum = rh; s_pres = s_pres_raw + pres_offset_inhg() / 0.0295299830714f;   // user offset (inHg -> hPa)
    s_sample_ms = esp_timer_get_time() / 1000;
    bme.amb_temp = (int8_t)tc;
}
// One BSEC step: run the measurement BSEC asks for and feed the result back. false = sensor did not answer.
static bool bsec_step(void)
{
    int64_t ts = esp_timer_get_time() * 1000LL;        // BSEC wants nanoseconds
    bsec_library_return_t r = bsec_sensor_control(ts, &bsec_set);
    if (r < 0) { ESP_LOGW(TAG, "BSEC sensor_control %d", r); return true; }
    if (!bsec_set.trigger_measurement || bsec_set.op_mode != BME68X_FORCED_MODE) return true;
    // BSEC only switches on the channels it needs (the IAQ solution does not use pressure, so it asks for
    // pressure "off" and the BME688 then returns a stuck value). The node shows all three, so keep them on.
    bme_conf.os_hum = bsec_set.humidity_oversampling ? bsec_set.humidity_oversampling : BME68X_OS_2X;
    bme_conf.os_temp = bsec_set.temperature_oversampling ? bsec_set.temperature_oversampling : BME68X_OS_8X;
    bme_conf.os_pres = bsec_set.pressure_oversampling ? bsec_set.pressure_oversampling : BME68X_OS_4X;
    if (bme68x_set_conf(&bme_conf, &bme) != BME68X_OK) return false;
    bme_heat.enable = bsec_set.run_gas ? BME68X_ENABLE : BME68X_DISABLE;
    bme_heat.heatr_temp = bsec_set.heater_temperature;
    bme_heat.heatr_dur = bsec_set.heater_duration;
    if (bme68x_set_heatr_conf(BME68X_FORCED_MODE, &bme_heat, &bme) != BME68X_OK) return false;
    if (bme68x_set_op_mode(BME68X_FORCED_MODE, &bme) != BME68X_OK) return false;
    uint32_t del = bme68x_get_meas_dur(BME68X_FORCED_MODE, &bme_conf, &bme) + bme_heat.heatr_dur * 1000;
    vTaskDelay(pdMS_TO_TICKS(del / 1000 + 2));
    struct bme68x_data d; uint8_t n = 0;
    if (bme68x_get_data(BME68X_FORCED_MODE, &d, &n, &bme) != BME68X_OK || n == 0) return false;
    bme_store_tph(&d);
    if (d.status & BME68X_GASM_VALID_MSK) {
        bsec_input_t in[5]; uint8_t k = 0;
        #define BSEC_IN(id, v) do { in[k].sensor_id = (id); in[k].signal = (v); in[k].time_stamp = ts; in[k].signal_dimensions = 1; k++; } while (0)
        if (BSEC_CHECK_INPUT(bsec_set.process_data, BSEC_INPUT_HEATSOURCE)) BSEC_IN(BSEC_INPUT_HEATSOURCE, 0.0f);
        if (BSEC_CHECK_INPUT(bsec_set.process_data, BSEC_INPUT_TEMPERATURE)) BSEC_IN(BSEC_INPUT_TEMPERATURE, d.temperature);
        if (BSEC_CHECK_INPUT(bsec_set.process_data, BSEC_INPUT_HUMIDITY)) BSEC_IN(BSEC_INPUT_HUMIDITY, d.humidity);
        if (BSEC_CHECK_INPUT(bsec_set.process_data, BSEC_INPUT_PRESSURE)) BSEC_IN(BSEC_INPUT_PRESSURE, d.pressure / 100.0f);
        if (BSEC_CHECK_INPUT(bsec_set.process_data, BSEC_INPUT_GASRESISTOR)) BSEC_IN(BSEC_INPUT_GASRESISTOR, d.gas_resistance);
        #undef BSEC_IN
        bsec_output_t out[BSEC_NUMBER_OUTPUTS]; uint8_t no = BSEC_NUMBER_OUTPUTS;
        r = bsec_do_steps(in, k, out, &no);
        if (r < 0) ESP_LOGW(TAG, "BSEC do_steps %d", r);
        bool got = false;
        for (int i = 0; i < no; i++) {
            switch (out[i].sensor_id) {
            case BSEC_OUTPUT_IAQ: s_iaq_raw = out[i].signal; s_iaq = iaq_adjust(s_iaq_raw); s_iaq_acc = out[i].accuracy; got = true; break;
            case BSEC_OUTPUT_STATIC_IAQ: s_siaq = out[i].signal; break;
            case BSEC_OUTPUT_CO2_EQUIVALENT: s_eco2 = out[i].signal; break;
            case BSEC_OUTPUT_BREATH_VOC_EQUIVALENT: s_bvoc = out[i].signal; break;
            }
        }
        s_gas = d.gas_resistance / 1000.0f;
        if (got) {
            s_aq = iaq_to_score(s_iaq);
            s_aq_cal = s_iaq_acc < 1;               // accuracy 0 = still stabilising (first ~5 min)
            s_gas_valid = true;
            // keep what BSEC learned: when it first reaches each accuracy level, then every 4 h
            int64_t now = esp_timer_get_time() / 1000;
            if ((s_iaq_acc >= 2 && s_iaq_acc > bsec_saved_acc) || (s_iaq_acc >= 1 && now - bsec_saved_ms > 4 * 3600000LL)) {
                bsec_state_save(); bsec_saved_ms = now; bsec_saved_acc = s_iaq_acc;
            }
        }
    }
    s_seq++;
    s_valid = true;
    return true;
}

static void smoke_update(void)
{
    static float base = -1, acc = 0;
    static int accn = 0, over = 0, ring[3], rn = 0;
    int raw = board_mq2_mv();
    if (raw < 0) { smoke_state = SMOKE_NOT_CONNECTED; smoke_alarm = false; return; }
    ring[rn++ % 3] = raw;                       // median of the last 3 samples kills ADC spikes, still reacts fast
    int n = rn < 3 ? rn : 3, s[3];
    memcpy(s, ring, sizeof(int) * n);
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && s[j] < s[j - 1]; j--) { int x = s[j]; s[j] = s[j - 1]; s[j - 1] = x; }
    int mv = s[n / 2];
    smoke_mv = mv;
    if (mv < MQ2_PRESENT_MV) {
        smoke_state = SMOKE_NOT_CONNECTED; smoke_pct = 0; smoke_alarm = false;
        base = -1; acc = 0; accn = 0; over = 0;
        return;
    }
    int up_s = (int)((esp_timer_get_time() - g_boot_us) / 1000000);
    if (up_s < MQ2_WARMUP_S + 15) {
        smoke_state = SMOKE_WARMING; smoke_pct = 0;
        if (up_s > MQ2_WARMUP_S - 15) { acc += mv; accn++; }   // clean-air baseline = last 30 s of warm-up
        return;
    }
    if (base < 0) base = accn ? acc / accn : mv;
    float rise = (mv - base) / base * 100.0f;
    int lvl = smoke_alarm_level();
    // follow slow sensor drift only while clearly clean (well under the alarm level), so smoke is never learned
    if (!smoke_alarm && rise < lvl * 0.4f) base += (mv - base) * (mv < base ? 0.05f : 0.002f);
    if (rise < 0) rise = 0;
    if (rise > 200) rise = 200;
    smoke_pct = (int)rise;
    // Qualitative: smoke yes / no. On after 2 readings (~4 s) above the level - any real rise trips it.
    // Off only after 5 readings (~10 s) back under half the level, so it does not flicker.
    static int under = 0;
    if (!smoke_alarm) { over = (rise >= lvl) ? over + 1 : 0; if (over >= 2) { smoke_alarm = true; under = 0; } }
    else { under = (rise < lvl * 0.5f) ? under + 1 : 0; if (under >= 5) { smoke_alarm = false; over = 0; } }
    if (smoke_alarm) smoke_last_ms = esp_timer_get_time() / 1000;
    smoke_state = SMOKE_OK;
}

// Old air score (no BSEC): gas resistance vs. the cleanest air seen (75 %) + humidity comfort (25 %).
// Only used if the BSEC library fails to start.
static bool basic_step(void)
{
    static int cycle = 0;
    static bool heat_on = true;
    bool do_gas = (cycle++ % 3) == 0;              // heater only every 3rd reading, so it does not warm the sensor
    if (do_gas != heat_on) {
        bme_heat.enable = do_gas ? BME68X_ENABLE : BME68X_DISABLE;
        bme_heat.heatr_temp = 320; bme_heat.heatr_dur = 150;
        bme68x_set_heatr_conf(BME68X_FORCED_MODE, &bme_heat, &bme);
        heat_on = do_gas;
    }
    if (bme68x_set_op_mode(BME68X_FORCED_MODE, &bme) != BME68X_OK) return false;
    uint32_t del = bme68x_get_meas_dur(BME68X_FORCED_MODE, &bme_conf, &bme) + (do_gas ? bme_heat.heatr_dur * 1000 : 0);
    vTaskDelay(pdMS_TO_TICKS(del / 1000 + 2));
    struct bme68x_data data; uint8_t n = 0;
    if (bme68x_get_data(BME68X_FORCED_MODE, &data, &n, &bme) != BME68X_OK || n == 0) return false;
    bme_store_tph(&data);
    if (do_gas && (data.status & BME68X_GASM_VALID_MSK) && (data.status & BME68X_HEAT_STAB_MSK)) {
        static float gas_base = 0;
        static int gas_n = 0;
        float g = data.gas_resistance / 1000.0f;
        s_gas = g;
        gas_n++;
        if (g > gas_base) gas_base = g;
        else gas_base -= gas_base * 0.0002f;           // slow decay follows sensor ageing
        float gs = gas_base > 0 ? g / gas_base : 0;
        if (gs > 1) gs = 1;
        float h = s_hum, hs;
        if (h >= 38 && h <= 42) hs = 1;
        else if (h < 38) hs = h / 38.0f;
        else hs = (100.0f - h) / 58.0f;
        if (hs < 0) hs = 0;
        s_aq = (int)(gs * 75.0f + hs * 25.0f + 0.5f);
        s_iaq_raw = (100 - s_aq) * 3.0f;                // same 0-500 scale as BSEC, so alerts and charts match
        s_iaq = iaq_adjust(s_iaq_raw);
        s_aq = iaq_to_score(s_iaq);
        s_iaq_acc = gas_n < 30 ? 0 : 1;
        s_aq_cal = gas_n < 30;                          // ~3 min burn-in
        s_gas_valid = true;
    }
    s_seq++;
    s_valid = true;
    return true;
}

static void sensor_task(void *arg)
{
    (void)arg;
    int fails = 0;
    int64_t next_probe = 0, next_house = 0, next_basic = 0;
    s_bsec = bsec_start();
    while (1) {
        int64_t now = esp_timer_get_time() / 1000;
        int64_t wake = now + 2000;
        if (!sensor_ok) {
            if (now >= next_probe) {
                if (bme_try_init() && s_bsec) memset(&bsec_set, 0, sizeof(bsec_set));   // measure right away
                next_probe = now + 5000;          // hot-plug: retry every 5 s
            }
        } else {
            bool ran = false, ok = true;
            if (s_bsec) {
                if (now * 1000000LL >= bsec_set.next_call) { ran = true; ok = bsec_step(); }
                int64_t nc = bsec_set.next_call / 1000000LL;
                if (nc < wake) wake = nc;
            } else if (now >= next_basic) {
                ran = true; ok = basic_step(); next_basic = now + 2000;
            }
            if (ran) {
                if (ok) fails = 0;
                else if (++fails >= 3) {
                    ESP_LOGW(TAG, "BME688 stopped answering - searching again");
                    sensor_ok = false; s_valid = false; s_gas_valid = false;
                    bme_state = BME_LOST;
                    snprintf(bme_diag, sizeof(bme_diag), "Lost");
                    board_i2c_recover();
                    fails = 0;
                }
            }
        }
        now = esp_timer_get_time() / 1000;
        if (now >= next_house) {                  // smoke sensor, battery and fan: every 2 s
            next_house = now + 2000;
            int up_s = (int)((esp_timer_get_time() - g_boot_us) / 1000000);
            static bool heater_on = false;
            if (!heater_on && up_s >= 15) { board_mq2_heater(true); heater_on = true; }   // after Wi-Fi has connected
            smoke_update();
            batt_mv = board_bat_mv();
            if (up_s < 10) board_fan(false);           // no fan inrush while booting
            else if (cfg.fan_mode == 1) board_fan(true);
            else if (cfg.fan_mode == 2) board_fan(false);
            else if (s_valid) {                       // auto, with hysteresis
                float f = C2F(s_temp);
                if (f >= FAN_ON_F) board_fan(true);
                else if (f <= FAN_OFF_F) board_fan(false);
            } else board_fan(false);
        }
        if (next_house < wake) wake = next_house;
        if (!sensor_ok && next_probe < wake) wake = next_probe;
        int64_t ms = wake - esp_timer_get_time() / 1000;
        vTaskDelay(pdMS_TO_TICKS(ms < 5 ? 5 : (ms > 2000 ? 2000 : ms)));
    }
}

// ================= ETHERNET =================
static void str_copy(char *dst, size_t cap, const uint8_t *src, int len)
{
    if (len < 0) len = 0;
    if ((size_t)len > cap - 1) len = cap - 1;
    memcpy(dst, src, len); dst[len] = 0;
}
static bool parse_lldp(const uint8_t *p, int len)
{
    int i = 0; bool got = false;
    char sysname[40] = "", portid[40] = "", mgmt[20] = "";
    int pvid = -1, vlan_names = 0, first_named_vlan = -1;
    while (i + 2 <= len) {
        uint16_t hdr = (p[i] << 8) | p[i + 1];
        int type = hdr >> 9, tlen = hdr & 0x1FF;
        i += 2;
        if (type == 0) break;
        if (i + tlen > len) break;
        const uint8_t *v = &p[i];
        if (type == 5) { str_copy(sysname, sizeof(sysname), v, tlen); got = true; }
        else if (type == 2) { if (tlen > 1) str_copy(portid, sizeof(portid), v + 1, tlen - 1); got = true; }
        else if (type == 8) { if (tlen >= 6 && v[1] == 1) snprintf(mgmt, sizeof(mgmt), "%d.%d.%d.%d", v[2], v[3], v[4], v[5]); }
        else if (type == 127) {
            if (tlen >= 4 && v[0] == 0x00 && v[1] == 0x80 && v[2] == 0xC2) {
                uint8_t sub = v[3];
                if (sub == 1 && tlen >= 6) pvid = (v[4] << 8) | v[5];
                else if (sub == 3 && tlen >= 7) { int vid = (v[4] << 8) | v[5]; vlan_names++; if (first_named_vlan < 0) first_named_vlan = vid; }
            }
        }
        i += tlen;
    }
    if (got) {
        strcpy(sw_proto, "LLDP");
        if (sysname[0]) strncpy(sw_name, sysname, sizeof(sw_name) - 1);
        if (portid[0]) strncpy(sw_port, portid, sizeof(sw_port) - 1);
        if (mgmt[0]) strncpy(sw_mgmt, mgmt, sizeof(sw_mgmt) - 1);
        int show_vlan = (pvid >= 0) ? pvid : first_named_vlan;
        if (show_vlan >= 0) snprintf(sw_vlan, sizeof(sw_vlan), "%d", show_vlan);
        if (vlan_names > 1) strcpy(sw_vmode, "Trunk (tagged)");
        else if (pvid >= 0) strcpy(sw_vmode, "Access (untagged)");
        else if (first_named_vlan >= 0) strcpy(sw_vmode, "Tagged");
        sw_vlan_count = vlan_names;
        sw_found = true;
    }
    return got;
}
static bool parse_cdp(const uint8_t *p, int len, const char *proto)
{
    if (len < 4) return false;
    int i = 4; bool got = false;
    char devid[40] = "", portid[40] = "", mgmt[20] = "";
    int vlan = -1;
    while (i + 4 <= len) {
        uint16_t type = (p[i] << 8) | p[i + 1];
        uint16_t tlen = (p[i + 2] << 8) | p[i + 3];
        if (tlen < 4 || i + tlen > len) break;
        const uint8_t *v = &p[i + 4]; int vl = tlen - 4;
        if (type == 0x0001) { str_copy(devid, sizeof(devid), v, vl); got = true; }
        else if (type == 0x0003) { str_copy(portid, sizeof(portid), v, vl); got = true; }
        else if (type == 0x000A && vl >= 2) vlan = (v[0] << 8) | v[1];
        else if (type == 0x0002 && vl >= 13) snprintf(mgmt, sizeof(mgmt), "%d.%d.%d.%d", v[9], v[10], v[11], v[12]);
        i += tlen;
    }
    if (got) {
        strncpy(sw_proto, proto, sizeof(sw_proto) - 1);
        if (devid[0]) strncpy(sw_name, devid, sizeof(sw_name) - 1);
        if (portid[0]) strncpy(sw_port, portid, sizeof(sw_port) - 1);
        if (mgmt[0]) strncpy(sw_mgmt, mgmt, sizeof(sw_mgmt) - 1);
        if (vlan >= 0) { snprintf(sw_vlan, sizeof(sw_vlan), "%d", vlan); strcpy(sw_vmode, "Native VLAN"); }
        sw_found = true;
    }
    return got;
}
static esp_err_t eth_input_hook(esp_eth_handle_t eth, uint8_t *buf, uint32_t len, void *priv)
{
    (void)eth;
    eth_rx_frames++;
    if (len >= 14) {
        uint16_t et = (buf[12] << 8) | buf[13];
        if (et == 0x88CC) { if (parse_lldp(buf + 14, len - 14)) eth_disc_frames++; }
        else if (len >= 22 && et <= 1500 && buf[14] == 0xAA && buf[15] == 0xAA && buf[16] == 0x03) {
            uint32_t oui = (buf[17] << 16) | (buf[18] << 8) | buf[19];
            uint16_t pid = (buf[20] << 8) | buf[21];
            const uint8_t *pl = buf + 22; int pll = len - 22;
            if (oui == 0x00000C && pid == 0x2000) { if (parse_cdp(pl, pll, "CDP")) eth_disc_frames++; }
            else if (oui == 0x00E052 && pid == 0x2000) { if (parse_cdp(pl, pll, "FDP")) eth_disc_frames++; }
        }
    }
    return esp_netif_receive(eth_netif, buf, len, priv);
}
static void eth_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)data;
    if (id == ETHERNET_EVENT_CONNECTED) {
        net_link = true; eth_link_changes++;
        eth_state = net_gotip ? ETH_UP : ETH_NO_IP;
        eth_speed_t sp; eth_duplex_t dp;
        if (esp_eth_ioctl(g_eth, ETH_CMD_G_SPEED, &sp) == ESP_OK) eth_speed = (sp == ETH_SPEED_100M) ? 100 : 10;
        if (esp_eth_ioctl(g_eth, ETH_CMD_G_DUPLEX_MODE, &dp) == ESP_OK) eth_full_duplex = (dp == ETH_DUPLEX_FULL);
        ESP_LOGI(TAG, "Ethernet link up %d Mbps %s", eth_speed, eth_full_duplex ? "full" : "half");
    } else if (id == ETHERNET_EVENT_DISCONNECTED) {
        net_link = false; net_gotip = false; eth_link_changes++;
        eth_state = ETH_NO_CABLE;
        strcpy(net_ip, "---"); strcpy(net_mask, "---"); strcpy(net_gw, "---"); strcpy(net_dns, "---");
        ESP_LOGI(TAG, "Ethernet link down (cable unplugged)");
    }
}
static void got_ip_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id;
    ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
    const esp_netif_ip_info_t *ip = &e->ip_info;
    snprintf(net_ip, sizeof(net_ip), IPSTR, IP2STR(&ip->ip));
    snprintf(net_mask, sizeof(net_mask), IPSTR, IP2STR(&ip->netmask));
    snprintf(net_gw, sizeof(net_gw), IPSTR, IP2STR(&ip->gw));
    esp_netif_dns_info_t dns;
    if (esp_netif_get_dns_info(eth_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK)
        snprintf(net_dns, sizeof(net_dns), IPSTR, IP2STR(&dns.ip.u_addr.ip4));
    net_gotip = true;
    eth_state = ETH_UP;
    ESP_LOGI(TAG, "Ethernet IP %s", net_ip);
}
static void eth_start(void)
{
    gpio_install_isr_service(0);
    gpio_config_t rst = { .mode = GPIO_MODE_OUTPUT, .pin_bit_mask = 1ULL << ETH_RST };
    gpio_config(&rst);
    gpio_set_level(ETH_RST, 0); vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(ETH_RST, 1); vTaskDelay(pdMS_TO_TICKS(50));

    spi_bus_config_t b = { .mosi_io_num = ETH_MOSI, .miso_io_num = ETH_MISO, .sclk_io_num = ETH_CLK, .quadwp_io_num = -1, .quadhd_io_num = -1 };
    if (spi_bus_initialize(SPI2_HOST, &b, SPI_DMA_CH_AUTO) != ESP_OK) { eth_state = ETH_NO_CHIP; return; }
    spi_device_interface_config_t d = { .mode = 0, .clock_speed_hz = 12 * 1000 * 1000, .spics_io_num = ETH_CS, .queue_size = 20 };
    eth_w5500_config_t w5500 = ETH_W5500_DEFAULT_CONFIG(SPI2_HOST, &d);
    w5500.int_gpio_num = ETH_INT;
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    esp_eth_mac_t *mac = esp_eth_mac_new_w5500(&w5500, &mac_cfg);
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG(); phy_cfg.reset_gpio_num = -1;
    esp_eth_phy_t *phy = esp_eth_phy_new_w5500(&phy_cfg);
    esp_eth_handle_t eth = NULL;
    if (!mac || !phy) goto fail;
    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    if (esp_eth_driver_install(&eth_cfg, &eth) != ESP_OK) goto fail;
    g_eth = eth;
    bool promisc = true;
    esp_eth_ioctl(eth, ETH_CMD_S_PROMISCUOUS, &promisc);
    uint8_t macaddr[6]; esp_read_mac(macaddr, ESP_MAC_ETH);
    esp_eth_ioctl(eth, ETH_CMD_S_MAC_ADDR, macaddr);
    snprintf(net_mac, sizeof(net_mac), "%02X:%02X:%02X:%02X:%02X:%02X",
             macaddr[0], macaddr[1], macaddr[2], macaddr[3], macaddr[4], macaddr[5]);
    esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_ETH();
    eth_netif = esp_netif_new(&ncfg);
    esp_netif_attach(eth_netif, esp_eth_new_netif_glue(eth));
    esp_eth_update_input_path(eth, eth_input_hook, NULL);
    esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, eth_event_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, got_ip_handler, NULL);
    eth_state = ETH_NO_CABLE;           // until the link-up event arrives
    esp_eth_start(eth);
    ESP_LOGI(TAG, "W5500 OK, MAC %s", net_mac);
    return;
fail:
    ESP_LOGE(TAG, "W5500 not detected - Ethernet disabled, everything else keeps running");
    if (mac) mac->del(mac);
    if (phy) phy->del(phy);
    spi_bus_free(SPI2_HOST);
    eth_state = ETH_NO_CHIP;
}

// ================= WIFI =================
static const char *auth_str(wifi_auth_mode_t m)
{
    switch (m) {
    case WIFI_AUTH_OPEN: return "Open";
    case WIFI_AUTH_WEP: return "WEP";
    case WIFI_AUTH_WPA_PSK: return "WPA";
    case WIFI_AUTH_WPA2_PSK: return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/2";
    case WIFI_AUTH_WPA3_PSK: return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/3";
    default: return "?";
    }
}
static void wifi_update_info(void)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        strncpy(wifi_ssid, (char *)ap.ssid, sizeof(wifi_ssid) - 1);
        snprintf(wifi_bssid, sizeof(wifi_bssid), "%02X:%02X:%02X:%02X:%02X:%02X",
                 ap.bssid[0], ap.bssid[1], ap.bssid[2], ap.bssid[3], ap.bssid[4], ap.bssid[5]);
        wifi_rssi = ap.rssi; wifi_chan = ap.primary;
        strncpy(wifi_auth, auth_str(ap.authmode), sizeof(wifi_auth) - 1);
        snprintf(wifi_phy, sizeof(wifi_phy), "802.11%s%s%s%s", ap.phy_11b ? "b" : "", ap.phy_11g ? "g" : "",
                 ap.phy_11n ? "n" : "", ap.phy_11ax ? "ax" : "");
    }
    if (wifi_netif) {
        esp_netif_ip_info_t ip;
        if (esp_netif_get_ip_info(wifi_netif, &ip) == ESP_OK) {
            snprintf(wifi_mask, sizeof(wifi_mask), IPSTR, IP2STR(&ip.netmask));
            snprintf(wifi_gw, sizeof(wifi_gw), IPSTR, IP2STR(&ip.gw));
        }
        esp_netif_dns_info_t d;
        if (esp_netif_get_dns_info(wifi_netif, ESP_NETIF_DNS_MAIN, &d) == ESP_OK) snprintf(wifi_dns1, sizeof(wifi_dns1), IPSTR, IP2STR(&d.ip.u_addr.ip4));
        if (esp_netif_get_dns_info(wifi_netif, ESP_NETIF_DNS_BACKUP, &d) == ESP_OK) snprintf(wifi_dns2, sizeof(wifi_dns2), IPSTR, IP2STR(&d.ip.u_addr.ip4));
        uint8_t m[6];
        if (esp_wifi_get_mac(WIFI_IF_STA, m) == ESP_OK)
            snprintf(wifi_mac, sizeof(wifi_mac), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
    }
}
static char wifi_cfg_ssid[33] = WIFI_SSID, wifi_cfg_pass[65] = WIFI_PASS;
static char wifi_prev_ssid[33], wifi_prev_pass[65];
static volatile bool wifi_scanning = false, wifi_scan_done = false;
static volatile int wifi_try = 0;             // 0 idle, 1 trying new network, 2 joined, 3 failed (reverted)
static int64_t wifi_try_t0 = 0;
static void wifi_creds_load(void)
{
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READONLY, &h) != ESP_OK) return;
    size_t a = sizeof(wifi_cfg_ssid), b = sizeof(wifi_cfg_pass);
    char s[33], p[65];
    if (nvs_get_str(h, "wssid", s, &a) == ESP_OK && s[0] && nvs_get_str(h, "wpass", p, &b) == ESP_OK) {
        strcpy(wifi_cfg_ssid, s); strcpy(wifi_cfg_pass, p);
    }
    nvs_close(h);
}
static void wifi_creds_save(void)
{
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "wssid", wifi_cfg_ssid); nvs_set_str(h, "wpass", wifi_cfg_pass);
    nvs_commit(h); nvs_close(h);
}
// Reconnects are scheduled from the main loop (not fired straight from the event handler):
// a station stuck "connecting" to a missing network refuses every scan, which is why the
// picker used to come back empty.
static volatile int64_t wifi_reconnect_at = 0;     // ms, 0 = none pending
static volatile int wifi_scan_phase = 0;           // 0 idle, 1 waiting for the radio, 2 scanning
static int64_t wifi_scan_t0 = 0;
static int wifi_scan_tries = 0;
static int64_t ms_now(void) { return esp_timer_get_time() / 1000; }
static void wifi_apply(void)
{
    wifi_config_t wc = { 0 };
    strncpy((char *)wc.sta.ssid, wifi_cfg_ssid, sizeof(wc.sta.ssid) - 1);
    strncpy((char *)wc.sta.password, wifi_cfg_pass, sizeof(wc.sta.password) - 1);
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;          // pick the strongest AP with that name
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    wifi_reconnect_at = ms_now() + 300;
}
// called from the UI: try a new network, keep the old one if it does not work within 20 s
static void wifi_try_connect(const char *ssid, const char *pass)
{
    strcpy(wifi_prev_ssid, wifi_cfg_ssid); strcpy(wifi_prev_pass, wifi_cfg_pass);
    strncpy(wifi_cfg_ssid, ssid, sizeof(wifi_cfg_ssid) - 1); wifi_cfg_ssid[32] = 0;
    strncpy(wifi_cfg_pass, pass, sizeof(wifi_cfg_pass) - 1); wifi_cfg_pass[64] = 0;
    wifi_try = 1; wifi_try_t0 = ms_now();
    wifi_conn = false; wifi_reason = 0;
    wifi_scan_phase = 0;
    wifi_apply();
    ESP_LOGI(TAG, "Wi-Fi: trying %s", wifi_cfg_ssid);
}
static void wifi_scan_start(void)
{
    if (wifi_scan_phase) return;
    wifi_scan_done = false;
    wifi_scanning = true;
    wifi_scan_phase = 1; wifi_scan_tries = 0; wifi_scan_t0 = ms_now();
    wifi_reconnect_at = 0;                               // hold reconnects until the scan is done
}
// main loop: reconnect timer, scan state machine, "try new network" timeout
static void wifi_try_poll(void)
{
    int64_t now = ms_now();
    if (wifi_scan_phase == 1 && now >= wifi_scan_t0) {
        wifi_scan_config_t sc = { .show_hidden = false, .scan_type = WIFI_SCAN_TYPE_ACTIVE,
                                  .scan_time.active = { .min = 80, .max = 160 } };
        esp_err_t e = esp_wifi_scan_start(&sc, false);
        if (e == ESP_OK) { wifi_scan_phase = 2; wifi_scan_t0 = now; }
        else if (++wifi_scan_tries < 12) {               // radio busy connecting: stop that, retry shortly
            if (!wifi_conn) esp_wifi_disconnect();
            wifi_scan_t0 = now + 250;
        } else {
            ESP_LOGW(TAG, "Wi-Fi scan could not start (%s)", esp_err_to_name(e));
            wifi_scan_phase = 0; wifi_scanning = false; wifi_scan_done = true;
            if (!wifi_conn) wifi_reconnect_at = now + 500;
        }
    } else if (wifi_scan_phase == 2 && now - wifi_scan_t0 > 10000) {   // lost SCAN_DONE
        esp_wifi_scan_stop();
        wifi_scan_phase = 0; wifi_scanning = false; wifi_scan_done = true;
        if (!wifi_conn) wifi_reconnect_at = now + 500;
    }
    if (!wifi_scan_phase && !wifi_conn && wifi_reconnect_at && now >= wifi_reconnect_at) {
        wifi_reconnect_at = 0;
        esp_wifi_connect();
    }
    if (wifi_try == 1 && now - wifi_try_t0 > 20000) {
        ESP_LOGW(TAG, "Wi-Fi: %s failed (reason %d), back to %s", wifi_cfg_ssid, wifi_reason, wifi_prev_ssid);
        strcpy(wifi_cfg_ssid, wifi_prev_ssid); strcpy(wifi_cfg_pass, wifi_prev_pass);
        wifi_try = 3;
        wifi_apply();
    }
}
static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base != WIFI_EVENT) return;
    if (id == WIFI_EVENT_STA_START) wifi_reconnect_at = ms_now() + 100;
    else if (id == WIFI_EVENT_AP_STACONNECTED) ap_clients++;
    else if (id == WIFI_EVENT_AP_STADISCONNECTED) { if (ap_clients > 0) ap_clients--; }
    else if (id == WIFI_EVENT_SCAN_DONE) {
        wifi_scan_phase = 0; wifi_scanning = false; wifi_scan_done = true;
        if (!wifi_conn) wifi_reconnect_at = ms_now() + 200;
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
        wifi_reason = d ? d->reason : 0;
        if (wifi_conn) { wifi_drops++; wifi_last_drop = wifi_reason; }
        wifi_conn = false;
        if (!wifi_scan_phase) wifi_reconnect_at = ms_now() + (wifi_try == 1 ? 500 : 4000);   // gap leaves room to scan
    }
}
static void wifi_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id;
    ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
    snprintf(wifi_ip, sizeof(wifi_ip), IPSTR, IP2STR(&e->ip_info.ip));
    wifi_conn = true; wifi_reason = 0; wifi_since = esp_timer_get_time() / 1000;
    if (wifi_try == 1) { wifi_try = 2; wifi_creds_save(); ESP_LOGI(TAG, "Wi-Fi: joined %s, saved", wifi_cfg_ssid); }
    wifi_update_info();
    ESP_LOGI(TAG, "Wi-Fi IP %s  -> dashboard: http://%s/", wifi_ip, wifi_ip);
}
static void wifi_start(void)
{
    wifi_netif = esp_netif_create_default_wifi_sta();
    {   nvs_handle_t h; uint8_t v;
        if (nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) { if (nvs_get_u8(h, "ap_on", &v) == ESP_OK) ap_on = v ? 1 : 0; nvs_close(h); } }
    if (ap_on) ap_netif = esp_netif_create_default_wifi_ap();
    esp_netif_set_hostname(wifi_netif, "sentry-" NODE_ID);
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&cfg) != ESP_OK) { ESP_LOGE(TAG, "Wi-Fi init failed"); return; }
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_got_ip, NULL);
    wifi_creds_load();
    wifi_config_t wc = { 0 };
    strncpy((char *)wc.sta.ssid, wifi_cfg_ssid, sizeof(wc.sta.ssid) - 1);
    strncpy((char *)wc.sta.password, wifi_cfg_pass, sizeof(wc.sta.password) - 1);
    esp_wifi_set_mode(ap_on ? WIFI_MODE_APSTA : WIFI_MODE_STA);
    if (ap_on) {
        wifi_config_t ac = { 0 };
        strcpy((char *)ac.ap.ssid, AP_SSID);
        ac.ap.ssid_len = strlen(AP_SSID);
        strcpy((char *)ac.ap.password, AP_PASS);
        ac.ap.authmode = WIFI_AUTH_WPA2_PSK;
        ac.ap.max_connection = 4;
        ac.ap.channel = 1;                       // follows the router's channel once the station connects
        ac.ap.pmf_cfg.required = false;
        esp_wifi_set_config(WIFI_IF_AP, &ac);
    }
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);       // lower average current
    esp_wifi_start();
    esp_wifi_set_max_tx_power(60);             // 15 dBm (from 20): smaller current spikes, plenty for -42 dBm
    ESP_LOGI(TAG, "Wi-Fi started, connecting to %s", wifi_cfg_ssid);
}

// ================= HISTORY (NVS) =================
static void hist_save(void)
{
    nvs_handle_t h;
    if (nvs_open("hist", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "head", hist_head);
    nvs_set_i32(h, "count", hist_count);
    nvs_set_blob(h, "data", hist, sizeof(hist));
    nvs_commit(h);
    nvs_close(h);
}
static void hist_load(void)
{
    nvs_handle_t h;
    if (nvs_open("hist", NVS_READONLY, &h) != ESP_OK) return;
    int32_t v;
    if (nvs_get_i32(h, "head", &v) == ESP_OK && v >= 0 && v < HIST_SAMPLES) hist_head = v;
    if (nvs_get_i32(h, "count", &v) == ESP_OK && v >= 0 && v <= HIST_SAMPLES) hist_count = v;
    size_t sz = sizeof(hist);
    // only trust head/count when the sample data itself came back, otherwise the charts show zeros
    if (nvs_get_blob(h, "data", hist, &sz) != ESP_OK || sz != sizeof(hist)) { hist_head = 0; hist_count = 0; }
    nvs_close(h);
}
static void hist_add(float tF, float hum, float pInHg, int aqi, int smoke)
{
    hist_s[hist_head] = (int16_t)smoke;
    hist[hist_head].t = (int16_t)(tF * 10);
    hist[hist_head].h = (int16_t)hum;
    hist[hist_head].p = (int16_t)(pInHg * 100);
    hist[hist_head].a = (int16_t)aqi;
    hist_head = (hist_head + 1) % HIST_SAMPLES;
    if (hist_count < HIST_SAMPLES) hist_count++;
    hist_save();
}

// ================= TREND / PREDICTION =================
static float slope(float *arr, int n, int idx)
{
    if (n < 3) return 0;
    float sx = 0, sy = 0, sxy = 0, sxx = 0;
    for (int i = 0; i < n; i++) {
        int j = (idx - n + i + TREND_WIN) % TREND_WIN;
        float x = i, y = arr[j];
        sx += x; sy += y; sxy += x * y; sxx += x * x;
    }
    float d = n * sxx - sx * sx;
    return d == 0 ? 0 : (n * sxy - sx * sy) / d;
}
static void trend_push(float tF, float hum, float pInHg)
{
    trend_temp[trend_idx] = tF; trend_hum[trend_idx] = hum; trend_pres[trend_idx] = pInHg;
    trend_idx = (trend_idx + 1) % TREND_WIN;
    if (trend_n < TREND_WIN) trend_n++;
}
// Early-warning system: looks at where readings are heading and warns before an alarm.
static void predict_update(void)
{
    predict_msg[0] = 0;
    if (smoke_state == SMOKE_OK && !smoke_alarm && smoke_pct >= smoke_alarm_level() / 2) {
        snprintf(predict_msg, sizeof(predict_msg), "Smoke rising - check area"); return;
    }
    if (!s_valid) return;
    float curT = C2F(s_temp), curH = s_hum;
    float dT = 0, dH = 0, dP = 0;
    if (trend_n >= 10) {                       // samples are ~2 s apart -> x30 = per minute
        dT = slope(trend_temp, trend_n, trend_idx) * 30.0f;
        dH = slope(trend_hum, trend_n, trend_idx) * 30.0f;
        dP = slope(trend_pres, trend_n, trend_idx) * 30.0f;
    }
    if (curT < 86 && dT > 0.15f && (86 - curT) / dT < 30) { snprintf(predict_msg, sizeof(predict_msg), "Temp HIGH in ~%d min", (int)((86 - curT) / dT) + 1); return; }
    if (curT > 41 && dT < -0.15f && (curT - 41) / -dT < 30) { snprintf(predict_msg, sizeof(predict_msg), "Temp LOW in ~%d min", (int)((curT - 41) / -dT) + 1); return; }
    if (curT >= 84 && curT <= 86) { snprintf(predict_msg, sizeof(predict_msg), "Temp near HIGH limit"); return; }
    if (curH < 70 && dH > 0.4f && (70 - curH) / dH < 30) { snprintf(predict_msg, sizeof(predict_msg), "Humidity HIGH in ~%d min", (int)((70 - curH) / dH) + 1); return; }
    if (curH >= 65 && curH <= 70) { snprintf(predict_msg, sizeof(predict_msg), "Humidity near HIGH limit"); return; }
    if (curH >= 20 && curH <= 25) { snprintf(predict_msg, sizeof(predict_msg), "Humidity near LOW limit"); return; }
    if (s_gas_valid && !s_aq_cal && s_iaq > 150 && s_iaq <= 200) { snprintf(predict_msg, sizeof(predict_msg), "Air quality dropping"); return; }
    if (dP < -0.02f) snprintf(predict_msg, sizeof(predict_msg), "Pressure dropping fast");
}

// variables defined further down (MQTT section), declared here for the UI
static volatile bool mqtt_conn;
static volatile uint32_t mqtt_pub_count;
static volatile time_t mqtt_last_pub;
static char hub_found[6][20];
static volatile int hub_found_n, hub_scan_state, hub_scan_progress;

// ================= NETWORK TESTS (Tools page) =================
// One background task runs the selected test and writes a report the UI shows live.
enum { NT_DHCP = 1, NT_DNS, NT_PING, NT_NET };
EXT_RAM_BSS_ATTR static char nt_out[900];
static volatile uint32_t nt_ver = 0;
static volatile bool nt_busy = false;
static int nt_len = 0;
static portMUX_TYPE nt_mux = portMUX_INITIALIZER_UNLOCKED;
static void nt_clear(void) { taskENTER_CRITICAL(&nt_mux); nt_out[0] = 0; nt_len = 0; taskEXIT_CRITICAL(&nt_mux); nt_ver++; }
static void nt_add(const char *fmt, ...)
{
    char b[160];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
    taskENTER_CRITICAL(&nt_mux);
    int room = (int)sizeof(nt_out) - nt_len - 1;
    if (room > 0) { int l = strlen(b); if (l > room) l = room; memcpy(nt_out + nt_len, b, l); nt_len += l; nt_out[nt_len] = 0; }
    taskEXIT_CRITICAL(&nt_mux);
    nt_ver++;
}
static void nt_copy(char *dst, size_t n) { taskENTER_CRITICAL(&nt_mux); strncpy(dst, nt_out, n - 1); dst[n - 1] = 0; taskEXIT_CRITICAL(&nt_mux); }
static bool nt_have_ip(void) { if (wifi_conn) return true; nt_add("Not connected to Wi-Fi.\n"); return false; }

// --- DHCP: show the lease, then release/renew and time how long the server takes ---
static void nt_dhcp(void)
{
    if (!nt_have_ip()) return;
    struct netif *nif = esp_netif_get_netif_impl(wifi_netif);
    struct dhcp *dh = nif ? netif_dhcp_data(nif) : NULL;
    esp_netif_ip_info_t ip; esp_netif_get_ip_info(wifi_netif, &ip);
    nt_add("Address   " IPSTR " / " IPSTR "\n", IP2STR(&ip.ip), IP2STR(&ip.netmask));
    nt_add("Gateway   " IPSTR "\n", IP2STR(&ip.gw));
    if (dh) {
        nt_add("Server    %s\n", ip4addr_ntoa(ip_2_ip4(&dh->server_ip_addr)));
        nt_add("Lease     %lu min  (renew at %lu min)\n", (unsigned long)dh->offered_t0_lease / 60, (unsigned long)dh->offered_t1_renew / 60);
    }
    nt_add("DNS       %s  %s\n", wifi_dns1, wifi_dns2);
    nt_add("\nRenewing lease...\n");
    int64_t t0 = esp_timer_get_time();
    esp_netif_dhcpc_stop(wifi_netif);
    wifi_conn = false;                                   // got_ip will set it again
    esp_netif_dhcpc_start(wifi_netif);
    while (!wifi_conn && esp_timer_get_time() - t0 < 15000000) vTaskDelay(pdMS_TO_TICKS(20));
    if (wifi_conn) {
        esp_netif_get_ip_info(wifi_netif, &ip);
        nt_add("PASS  new lease " IPSTR " in %d ms\n", IP2STR(&ip.ip), (int)((esp_timer_get_time() - t0) / 1000));
    } else nt_add("FAIL  no DHCP answer within 15 s\n");
}

// --- DNS: resolve a few well-known names through the configured server ---
static void nt_dns(void)
{
    if (!nt_have_ip()) return;
    nt_add("Server %s\n\n", wifi_dns1);
    static const char *names[] = { "google.com", "cloudflare.com", "ucf.edu", "pool.ntp.org", "api.openweathermap.org" };
    int ok = 0, total_ms = 0;
    for (int i = 0; i < 5; i++) {
        struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res = NULL;
        int64_t t0 = esp_timer_get_time();
        int e = getaddrinfo(names[i], NULL, &hints, &res);
        int ms = (int)((esp_timer_get_time() - t0) / 1000);
        if (e == 0 && res) {
            struct in_addr a = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
            nt_add("OK    %-22s %-15s %d ms\n", names[i], inet_ntoa(a), ms);
            ok++; total_ms += ms;
            freeaddrinfo(res);
        } else nt_add("FAIL  %-22s (error %d) %d ms\n", names[i], e, ms);
    }
    nt_add("\n%s  %d/5 resolved", ok == 5 ? "PASS" : (ok ? "WARN" : "FAIL"), ok);
    if (ok) nt_add(", avg %d ms", total_ms / ok);
    nt_add("\n");
}

// --- Ping: gateway, then two public resolvers ---
typedef struct { int sent, recv; uint32_t min, max, sum; SemaphoreHandle_t done; } ping_res_t;
static void ping_ok(esp_ping_handle_t h, void *a)
{
    ping_res_t *r = a; uint32_t t; esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &t, sizeof(t));
    r->recv++; r->sum += t; if (t < r->min) r->min = t; if (t > r->max) r->max = t;
}
static void ping_to(esp_ping_handle_t h, void *a) { (void)h; (void)a; }
static void ping_end(esp_ping_handle_t h, void *a) { (void)h; xSemaphoreGive(((ping_res_t *)a)->done); }
static void nt_ping_one(const char *label, const char *addr)
{
    ping_res_t r = { 0, 0, 0xFFFFFFFF, 0, 0, xSemaphoreCreateBinary() };
    esp_ping_config_t pc = ESP_PING_DEFAULT_CONFIG();
    ipaddr_aton(addr, &pc.target_addr);
    pc.count = 5; pc.interval_ms = 300; pc.timeout_ms = 1000;
    esp_ping_callbacks_t cb = { .cb_args = &r, .on_ping_success = ping_ok, .on_ping_timeout = ping_to, .on_ping_end = ping_end };
    esp_ping_handle_t h;
    if (esp_ping_new_session(&pc, &cb, &h) != ESP_OK) { nt_add("%-9s %-15s could not start\n", label, addr); vSemaphoreDelete(r.done); return; }
    esp_ping_start(h);
    xSemaphoreTake(r.done, pdMS_TO_TICKS(15000));
    esp_ping_stop(h);
    esp_ping_delete_session(h);
    vSemaphoreDelete(r.done);
    if (r.recv) nt_add("%-9s %-15s %d/5  %lu/%lu/%lu ms\n", label, addr, r.recv,
                       (unsigned long)r.min, (unsigned long)(r.sum / r.recv), (unsigned long)r.max);
    else nt_add("%-9s %-15s 0/5  no reply\n", label, addr);
}
static void nt_ping(void)
{
    if (!nt_have_ip()) return;
    nt_add("target    address         rx   min/avg/max\n");
    nt_ping_one("Gateway", wifi_gw);
    nt_ping_one("Cloudflr", "1.1.1.1");
    nt_ping_one("Google", "8.8.8.8");
    if (mqtt_uri[0]) {                                   // the hub, when one is set (strip mqtt:// and :port)
        char h[64]; const char *u = strstr(mqtt_uri, "://"); strncpy(h, u ? u + 3 : mqtt_uri, sizeof(h) - 1); h[63] = 0;
        char *c = strchr(h, ':'); if (c) *c = 0;
        ip_addr_t t; if (ipaddr_aton(h, &t)) nt_ping_one("Hub", h);
    }
}

// --- Internet: captive-portal style check + clock sync ---
static void nt_net(void)
{
    if (!nt_have_ip()) return;
    esp_http_client_config_t c = { .url = "http://connectivitycheck.gstatic.com/generate_204", .timeout_ms = 6000 };
    esp_http_client_handle_t h = esp_http_client_init(&c);
    int64_t t0 = esp_timer_get_time();
    esp_err_t e = esp_http_client_perform(h);
    int ms = (int)((esp_timer_get_time() - t0) / 1000);
    int code = e == ESP_OK ? esp_http_client_get_status_code(h) : 0;
    esp_http_client_cleanup(h);
    if (code == 204) nt_add("PASS  internet reachable (%d ms)\n", ms);
    else if (code) nt_add("WARN  got HTTP %d instead of 204\n      -> captive portal / sign-in page?\n", code);
    else nt_add("FAIL  no answer (%s)\n", esp_err_to_name(e));
    time_t now = time(NULL);
    nt_add("%s  clock (NTP) %s\n", now > 1700000000 ? "PASS" : "WAIT", now > 1700000000 ? "synced" : "not synced yet");
    nt_add("      Wi-Fi %d dBm on ch %d, %s\n", wifi_rssi, wifi_chan, wifi_phy);
}
static void nt_task(void *a)
{
    int which = (int)(intptr_t)a;
    nt_clear();
    switch (which) {
    case NT_DHCP: nt_dhcp(); break;
    case NT_DNS:  nt_dns(); break;
    case NT_PING: nt_ping(); break;
    case NT_NET:  nt_net(); break;
    }
    nt_add("\nDone.");
    nt_busy = false;
    vTaskDelete(NULL);
}
static void net_test_start(int which)
{
    if (nt_busy) return;
    nt_busy = true;
    if (xTaskCreatePinnedToCore(nt_task, "nettest", 6144, (void *)(intptr_t)which, 3, NULL, 1) != pdPASS) nt_busy = false;
}
#define UI_BIG_ALLOC(n) heap_caps_malloc((n), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

// ================= E-MAIL ALERTS (SMTP over TLS, port 465 - Gmail by default) =================
// Gmail needs an App Password (Google Account > Security > 2-Step Verification > App passwords),
// not the normal account password. Jobs are queued and sent by a background task with retries.
typedef struct { uint8_t on, level, resolved, ver; } em_cfg_t;     // level 1 = warnings + critical, 2 = critical only
static em_cfg_t em_cfg = { 1, 1, 1, 1 };
static char em_user[64] = "", em_pass[40] = "", em_to[64] = "", em_host[48] = "smtp.gmail.com";
static int em_port = 465;
static volatile int em_state = 0;                     // 0 idle, 1 sending, 2 last ok, 3 last failed
static char em_last_err[72] = "", em_last_subj[100] = "";
static volatile uint32_t em_sent = 0, em_failed = 0;
static volatile uint32_t em_last_time = 0;
static int em_day = -1, em_day_n = 0;
#define EM_DAY_MAX 30
typedef struct { char subj[100]; char body[1600]; } em_job_t;
static QueueHandle_t em_q = NULL;
static bool email_ready(void) { return em_user[0] && em_pass[0] && em_to[0]; }
static bool email_on_for(int sev) { return em_cfg.on && email_ready() && sev >= em_cfg.level; }
static bool email_resolved_on(void) { return em_cfg.on && em_cfg.resolved && email_ready(); }
static void email_load(void)
{
    nvs_handle_t h;
    if (nvs_open("email", NVS_READONLY, &h) != ESP_OK) return;
    size_t sz = sizeof(em_cfg); em_cfg_t t;
    if (nvs_get_blob(h, "cfg", &t, &sz) == ESP_OK && sz == sizeof(t)) em_cfg = t;
    sz = sizeof(em_user); nvs_get_str(h, "user", em_user, &sz);
    sz = sizeof(em_pass); nvs_get_str(h, "pass", em_pass, &sz);
    sz = sizeof(em_to);   nvs_get_str(h, "to", em_to, &sz);
    sz = sizeof(em_host); nvs_get_str(h, "host", em_host, &sz);
    int32_t port = 465; if (nvs_get_i32(h, "port", &port) == ESP_OK && port > 0) em_port = port;
    nvs_get_u32(h, "sent", (uint32_t *)&em_sent);
    nvs_close(h);
}
static void email_save(void)
{
    nvs_handle_t h;
    if (nvs_open("email", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "cfg", &em_cfg, sizeof(em_cfg));
    nvs_set_str(h, "user", em_user); nvs_set_str(h, "pass", em_pass); nvs_set_str(h, "to", em_to);
    nvs_set_str(h, "host", em_host); nvs_set_i32(h, "port", em_port);
    nvs_set_u32(h, "sent", em_sent);
    nvs_commit(h); nvs_close(h);
}
// app passwords are shown as "abcd efgh ijkl mnop": keep only the letters
static void email_set_pass(const char *p)
{
    int o = 0;
    for (; *p && o < (int)sizeof(em_pass) - 1; p++) if (*p != ' ') em_pass[o++] = *p;
    em_pass[o] = 0;
}
static bool email_enqueue(const char *subj, const char *body)
{
    if (!em_q || !email_ready()) return false;
    time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm);
    if (tm.tm_yday != em_day) { em_day = tm.tm_yday; em_day_n = 0; }
    if (em_day_n >= EM_DAY_MAX) { ESP_LOGW(TAG, "e-mail daily limit reached, dropped: %s", subj); return false; }
    em_job_t *j = malloc(sizeof(em_job_t));
    if (!j) return false;
    strncpy(j->subj, subj, sizeof(j->subj) - 1); j->subj[sizeof(j->subj) - 1] = 0;
    strncpy(j->body, body, sizeof(j->body) - 1); j->body[sizeof(j->body) - 1] = 0;
    if (xQueueSend(em_q, &j, 0) != pdTRUE) { free(j); return false; }
    em_day_n++;
    return true;
}
static char smtp_buf[600];
static int smtp_reply(esp_tls_t *t)                      // returns the final 3-digit code, -1 on error
{
    int len = 0;
    while (1) {
        int r = esp_tls_conn_read(t, smtp_buf + len, sizeof(smtp_buf) - 1 - len);
        if (r == ESP_TLS_ERR_SSL_WANT_READ || r == ESP_TLS_ERR_SSL_WANT_WRITE) continue;
        if (r <= 0) return -1;
        len += r; smtp_buf[len] = 0;
        char *line = smtp_buf, *eol;
        while ((eol = strstr(line, "\r\n"))) {
            if (eol - line >= 3 && (eol - line == 3 || line[3] == ' ')) return atoi(line);
            line = eol + 2;
        }
        int keep = len - (int)(line - smtp_buf);           // keep the unfinished line
        memmove(smtp_buf, line, keep); len = keep; smtp_buf[len] = 0;
        if (len >= (int)sizeof(smtp_buf) - 1) len = 0;
    }
}
static bool smtp_write(esp_tls_t *t, const char *d, int n)
{
    while (n > 0) {
        int w = esp_tls_conn_write(t, d, n);
        if (w == ESP_TLS_ERR_SSL_WANT_READ || w == ESP_TLS_ERR_SSL_WANT_WRITE) continue;
        if (w <= 0) return false;
        d += w; n -= w;
    }
    return true;
}
static int smtp_cmd(esp_tls_t *t, const char *fmt, ...)
{
    char b[200]; va_list ap; va_start(ap, fmt); int n = vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
    if (n < 0 || n >= (int)sizeof(b) || !smtp_write(t, b, n)) return -1;
    return smtp_reply(t);
}
static void b64(const char *in, char *out, size_t n)
{
    size_t ol = 0;
    if (mbedtls_base64_encode((unsigned char *)out, n, &ol, (const unsigned char *)in, strlen(in)) != 0) ol = 0;
    out[ol] = 0;
}
static bool smtp_send(const em_job_t *j)
{
    esp_tls_cfg_t tc = { .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 15000 };
    esp_tls_t *t = esp_tls_init();
    if (!t) { snprintf(em_last_err, sizeof(em_last_err), "out of memory"); return false; }
    bool ok = false;
    char a[160], d[40];
    int c;
    if (esp_tls_conn_new_sync(em_host, strlen(em_host), em_port, &tc, t) != 1) { snprintf(em_last_err, sizeof(em_last_err), "cannot reach %s:%d", em_host, em_port); goto out; }
    if ((c = smtp_reply(t)) != 220) { snprintf(em_last_err, sizeof(em_last_err), "server greeting %d", c); goto out; }
    if ((c = smtp_cmd(t, "EHLO sentry-%s\r\n", NODE_ID)) != 250) { snprintf(em_last_err, sizeof(em_last_err), "EHLO %d", c); goto out; }
    if ((c = smtp_cmd(t, "AUTH LOGIN\r\n")) != 334) { snprintf(em_last_err, sizeof(em_last_err), "AUTH %d", c); goto out; }
    b64(em_user, a, sizeof(a));
    if ((c = smtp_cmd(t, "%s\r\n", a)) != 334) { snprintf(em_last_err, sizeof(em_last_err), "user rejected (%d)", c); goto out; }
    b64(em_pass, a, sizeof(a));
    if ((c = smtp_cmd(t, "%s\r\n", a)) != 235) {
        snprintf(em_last_err, sizeof(em_last_err), c == 535 || c == 534 ? "login refused - use a Gmail App Password" : "login failed (%d)", c);
        goto out;
    }
    if ((c = smtp_cmd(t, "MAIL FROM:<%s>\r\n", em_user)) != 250) { snprintf(em_last_err, sizeof(em_last_err), "MAIL FROM %d", c); goto out; }
    if ((c = smtp_cmd(t, "RCPT TO:<%s>\r\n", em_to)) != 250 && c != 251) { snprintf(em_last_err, sizeof(em_last_err), "recipient refused (%d)", c); goto out; }
    if ((c = smtp_cmd(t, "DATA\r\n")) != 354) { snprintf(em_last_err, sizeof(em_last_err), "DATA %d", c); goto out; }
    {
        time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm);
        strftime(d, sizeof(d), "%a, %d %b %Y %H:%M:%S %z", &tm);
        char hdr[420];
        int n = snprintf(hdr, sizeof(hdr),
                         "From: \"SENTRY %s\" <%s>\r\nTo: <%s>\r\nSubject: %s\r\nDate: %s\r\n"
                         "MIME-Version: 1.0\r\nContent-Type: text/plain; charset=UTF-8\r\nX-Priority: %s\r\n\r\n",
                         NODE_ID, em_user, em_to, j->subj, d, strstr(j->subj, "CRITICAL") ? "1" : "3");
        if (!smtp_write(t, hdr, n)) { snprintf(em_last_err, sizeof(em_last_err), "send failed"); goto out; }
        // body: SMTP needs a leading '.' on any line that starts with '.'
        const char *p = j->body;
        while (*p) {
            const char *e = strstr(p, "\r\n");
            int l = e ? (int)(e - p) + 2 : (int)strlen(p);
            if (*p == '.' && !smtp_write(t, ".", 1)) goto out;
            if (!smtp_write(t, p, l)) goto out;
            p += l;
        }
    }
    if ((c = smtp_cmd(t, "\r\n.\r\n")) != 250) { snprintf(em_last_err, sizeof(em_last_err), "message refused (%d)", c); goto out; }
    smtp_cmd(t, "QUIT\r\n");
    ok = true;
    em_last_err[0] = 0;
out:
    esp_tls_conn_destroy(t);
    return ok;
}
static void email_task(void *a)
{
    (void)a;
    em_job_t *j;
    for (;;) {
        if (xQueueReceive(em_q, &j, portMAX_DELAY) != pdTRUE) continue;
        bool ok = false;
        for (int attempt = 0; attempt < 4 && !ok; attempt++) {
            for (int w = 0; !wifi_conn && w < 600; w++) vTaskDelay(pdMS_TO_TICKS(1000));   // wait for Wi-Fi (10 min)
            em_state = 1;
            ok = smtp_send(j);
            if (!ok) {
                ESP_LOGW(TAG, "e-mail attempt %d failed: %s", attempt + 1, em_last_err);
                if (strstr(em_last_err, "App Password") || strstr(em_last_err, "refused")) break;   // retrying will not help
                vTaskDelay(pdMS_TO_TICKS(30000 * (attempt + 1)));
            }
        }
        strncpy(em_last_subj, j->subj, sizeof(em_last_subj) - 1);
        em_last_time = (uint32_t)time(NULL);
        if (ok) { em_sent++; em_state = 2; ESP_LOGI(TAG, "e-mail sent: %s", j->subj); email_save(); }
        else { em_failed++; em_state = 3; }
        free(j);
    }
}
static void email_start(void)
{
    email_load();
    em_q = xQueueCreate(8, sizeof(em_job_t *));
    xTaskCreatePinnedToCore(email_task, "email", 8192, NULL, 2, NULL, 0);
}
#include "alerts.inc"
// I2C scan for the Tools page (runs in its own task, the bus scan takes ~1 s)
static char i2c_scan_out[512];
static volatile bool i2c_scan_busy = false, i2c_scan_ready = false;
static void i2c_scan_task(void *a) { (void)a; board_scan(i2c_scan_out, sizeof(i2c_scan_out)); i2c_scan_ready = true; i2c_scan_busy = false; vTaskDelete(NULL); }
static void i2c_scan_start(void)
{
    if (i2c_scan_busy) return;
    i2c_scan_busy = true; i2c_scan_ready = false;
    if (xTaskCreatePinnedToCore(i2c_scan_task, "i2cscan", 4096, NULL, 3, NULL, 1) != pdPASS) i2c_scan_busy = false;
}
#include "ui_v6.inc"
#include "lock_ui.inc"

// ---- touch calibration: tap two gold crosses (top-left, bottom-right) ----
static lv_obj_t *cal_ov = NULL, *cal_cross = NULL, *cal_msg = NULL, *cal_dbg = NULL;
static int64_t cal_t0 = 0;
static uint16_t cal_raw[2][2];
static const int CAL_PT[2][2] = { { 40, 40 }, { H_RES - 40, V_RES - 40 } };
static void cal_place_cross(void)
{
    lv_obj_set_pos(cal_cross, CAL_PT[cal_step][0] - 15, CAL_PT[cal_step][1] - 15);
}
static void start_calibration(void)
{
    if (cal_ov) return;
    cal_ov = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(cal_ov);
    lv_obj_set_size(cal_ov, H_RES, V_RES);
    lv_obj_set_style_bg_color(cal_ov, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(cal_ov, LV_OPA_COVER, 0);
    cal_msg = lv_label_create(cal_ov);
    lv_obj_set_style_text_font(cal_msg, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(cal_msg, lv_color_hex(COL_GOLD_HI), 0);
    lv_obj_set_style_text_align(cal_msg, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(cal_msg, "TOUCH CALIBRATION\nPress and hold the gold cross,\nthen let go");
    lv_obj_center(cal_msg);
    cal_dbg = lv_label_create(cal_ov);
    lv_obj_set_style_text_font(cal_dbg, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(cal_dbg, lv_color_hex(COL_MUTED), 0);
    lv_label_set_text(cal_dbg, "");
    lv_obj_align(cal_dbg, LV_ALIGN_BOTTOM_MID, 0, -10);
    cal_t0 = esp_timer_get_time() / 1000;
    cal_cross = lv_obj_create(cal_ov);
    lv_obj_remove_style_all(cal_cross);
    lv_obj_set_size(cal_cross, 30, 30);
    lv_obj_t *h = lv_obj_create(cal_cross); lv_obj_remove_style_all(h);
    lv_obj_set_size(h, 30, 4); lv_obj_center(h);
    lv_obj_set_style_bg_color(h, lv_color_hex(COL_GOLD), 0); lv_obj_set_style_bg_opa(h, LV_OPA_COVER, 0);
    lv_obj_t *v = lv_obj_create(cal_cross); lv_obj_remove_style_all(v);
    lv_obj_set_size(v, 4, 30); lv_obj_center(v);
    lv_obj_set_style_bg_color(v, lv_color_hex(COL_GOLD), 0); lv_obj_set_style_bg_opa(v, LV_OPA_COVER, 0);
    cal_step = 0;
    cal_place_cross();
    lv_disp_trig_activity(NULL);
}
// called from the main loop while calibrating
static void cal_poll(void)
{
    static uint32_t sx = 0, sy = 0, n = 0;
    static bool down = false;
    static int64_t last_dbg = 0;
    uint16_t rx, ry;
    bool pressed = xpt_read_raw(&rx, &ry);
    int64_t now = esp_timer_get_time() / 1000;
    if (now - last_dbg > 250) {
        last_dbg = now;
        char b[120];
        snprintf(b, sizeof(b), "IRQ=%s Z1=%d Z2=%d X=%d Y=%d  pins %d/%d/%d%s %s",
                 tp_dbg_irq < 0 ? "?" : (tp_dbg_irq ? "1" : "0"), tp_dbg_z1, tp_dbg_z2, tp_dbg_x, tp_dbg_y,
                 tp_din, tp_clk, tp_do, tp_perm_locked ? " OK" : "", pressed ? "PRESSED" : "");
        lv_label_set_text(cal_dbg, b);
        ESP_LOGI(TAG, "touch raw: %s", b);
    }
    if (n == 0 && !down && now - cal_t0 > (tp_perm_locked ? 60000 : 120000)) {           // nobody managed to calibrate: don't trap the UI
        ESP_LOGW(TAG, "touch calibration timed out - check T_CS/T_DO/T_DIN/T_CLK/T_IRQ wiring");
        if (!tcal.valid) {                                   // typical 4\" XPT2046 landscape values (not saved)
            tcal.ax = 3700; tcal.ay = 300; tcal.bx = 400; tcal.by = 3750; tcal.swap = 1; tcal.rot = cfg.rot180; tcal.valid = 1;
        }
        cal_step = -1;
        lv_obj_del(cal_ov); cal_ov = NULL;
        return;
    }
    if (pressed) {
        if (n < 64) { sx += rx; sy += ry; n++; }
        down = true;
        return;
    }
    if (!down) return;
    down = false;
    if (n < 5) { sx = sy = n = 0; return; }          // too short, ignore
    cal_raw[cal_step][0] = sx / n; cal_raw[cal_step][1] = sy / n;
    sx = sy = n = 0;
    board_beep_force(1, 40, 0);
    if (++cal_step < 2) { cal_place_cross(); return; }
    // the raw axis that moves more between the two points is the screen's long (x) axis
    int dx = abs((int)cal_raw[1][0] - (int)cal_raw[0][0]);
    int dy = abs((int)cal_raw[1][1] - (int)cal_raw[0][1]);
    tcal.ax = cal_raw[0][0]; tcal.ay = cal_raw[0][1];
    tcal.bx = cal_raw[1][0]; tcal.by = cal_raw[1][1];
    tcal.swap = dy > dx;
    tcal.rot = cfg.rot180;
    tcal.valid = (dx > 200 || dy > 200);
    ESP_LOGI(TAG, "touch cal A=(%u,%u) B=(%u,%u) swap=%d valid=%d", tcal.ax, tcal.ay, tcal.bx, tcal.by, tcal.swap, tcal.valid);
    if (!tcal.valid) {                                  // both taps landed in the same place: start over
        cal_step = 0; cal_place_cross();
        lv_label_set_text(cal_msg, "Try again:\npress the cross exactly");
        return;
    }
    tcal_save();
    cal_step = -1;
    lv_obj_del(cal_ov); cal_ov = NULL;
    PLAY(TUNE_UNMUTE, true);
}

// ================= STATUS TEXT HELPERS =================
static const char *temp_status(float c)
{
    if (c < 5) return "Cold";
    if (c < 18) return "Cool";
    if (c < 25) return "Comfortable";
    if (c < 30) return "Warm";
    return "Hot";
}
static const char *hum_status(float h)
{
    if (h < 20) return "Very Dry";
    if (h < 30) return "Dry";
    if (h < 60) return "Comfortable";
    if (h < 70) return "Humid";
    return "Very Humid";
}
static const char *pres_status(float hpa)
{
    if (hpa < 1000) return "Low / Stormy";
    if (hpa < 1013) return "Slightly Low";
    if (hpa < 1023) return "Normal";
    return "High / Clear";
}
static int air_index(float kohm) { (void)kohm; return s_aq; }   // calibrated score from the sensor task
// Bosch IAQ bands (0-500, lower = cleaner)
static const char *iaq_status(float iaq)
{
    if (iaq <= 50) return "Excellent";
    if (iaq <= 100) return "Good";
    if (iaq <= 150) return "Light pollution";
    if (iaq <= 200) return "Moderate pollution";
    if (iaq <= 250) return "Heavy pollution";
    if (iaq <= 350) return "Severe pollution";
    return "Extreme pollution";
}
static const char *iaq_acc_str(int a)
{
    static const char *t[] = { "Stabilising", "Learning", "Calibrating", "Calibrated" };
    return t[a < 0 ? 0 : (a > 3 ? 3 : a)];
}
static const char *bme_state_str(void)
{
    switch (bme_state) {
    case BME_OK: return "ok";
    case BME_LOST: return "lost";
    case BME_NOT_FOUND: return "not found";
    default: return "searching";
    }
}
static const char *eth_state_str(void)
{
    switch (eth_state) {
    case ETH_NO_CHIP: return "W5500 not found";
    case ETH_NO_CABLE: return "Cable unplugged";
    case ETH_NO_IP: return "Link up, no IP";
    case ETH_UP: return "Connected";
    default: return "Starting";
    }
}
static const char *smoke_state_str(void)
{
    switch (smoke_state) {
    case SMOKE_WARMING: return "Warming up";
    case SMOKE_OK: return smoke_alarm ? "SMOKE DETECTED" : "Clear";     // qualitative: yes / no
    default: return "Not connected";
    }
}

// ================= WEB SERVER (HTTP + WebSocket) =================
static void build_json(char *out, size_t cap, bool for_hub)
{
    time_t now = time(NULL);
    long up = (long)((esp_timer_get_time() - g_boot_us) / 1000000);
    int o = snprintf(out, cap, "{\"node\":\"" NODE_ID "\",\"fw\":\"" FW_VERSION "\",");
    // Dashboard: missing readings are left out. Hub: keys always present (null when missing).
    if (s_valid)
        o += snprintf(out + o, cap - o, "\"temp\":%.1f,\"hum\":%.0f,\"pres\":%.2f,", C2F(s_temp), s_hum, hpa2inHg(s_pres));
    else if (for_hub) o += snprintf(out + o, cap - o, "\"temp\":null,\"hum\":null,\"pres\":null,");
    bool smoke_now = smoke_state == SMOKE_OK && smoke_alarm;
    if (smoke_now) o += snprintf(out + o, cap - o,                 // smoke: air is poor, no IAQ number
        "\"gas\":null,\"iaq\":null,\"iaq_acc\":null,\"eco2\":null,\"bvoc\":null,\"air\":\"poor_smoke\",");
    else if (s_valid && s_gas_valid) o += snprintf(out + o, cap - o,
        "\"gas\":%d,\"iaq\":%.0f,\"iaq_raw\":%.0f,\"iaq_acc\":%d,\"siaq\":%.0f,\"eco2\":%.0f,\"bvoc\":%.2f,\"gas_kohm\":%.1f,",
        air_index(s_gas), s_iaq, s_iaq_raw, s_iaq_acc, s_bsec ? s_siaq : s_iaq, s_bsec ? s_eco2 : -1.0f, s_bsec ? s_bvoc : -1.0f, s_gas);
    else if (for_hub) o += snprintf(out + o, cap - o, "\"gas\":null,\"iaq\":null,\"iaq_acc\":null,\"eco2\":null,\"bvoc\":null,");
    o += snprintf(out + o, cap - o, "\"bsec\":%s,", s_bsec ? "true" : "false");
    if (smoke_state == SMOKE_OK) o += snprintf(out + o, cap - o, "\"smoke\":%d,", smoke_pct);
    else if (for_hub) o += snprintf(out + o, cap - o, "\"smoke\":null,");
    o += snprintf(out + o, cap - o, "\"smoke_seen_s\":%ld,", smoke_last_ms ? (long)((esp_timer_get_time() / 1000 - smoke_last_ms) / 1000) : -1L);
    o += snprintf(out + o, cap - o, "\"smoke_alarm\":%s,\"muted\":%s,\"hub\":\"%s\",",
                  smoke_alarm ? "true" : "false", cfg.buzzer_on ? "false" : "true", mqtt_state_str());
    o += snprintf(out + o, cap - o,
        "\"bme\":\"%s\",\"bme_diag\":\"%s\",\"smoke_state\":\"%s\",\"smoke_mv\":%d,\"batt_mv\":%d,"
        "\"fan\":%s,\"touch\":%s,\"mux\":%s,\"mcp\":%s,\"eth\":\"%s\",\"predict\":\"%s\","
        "\"link\":%s,\"ip\":\"%s\",\"mask\":\"%s\",\"gw\":\"%s\",\"dns\":\"%s\",\"mac\":\"%s\","
        "\"sw_found\":%s,\"sw_proto\":\"%s\",\"sw_name\":\"%s\",\"sw_port\":\"%s\","
        "\"sw_vlan\":\"%s\",\"sw_mode\":\"%s\",\"sw_mgmt\":\"%s\","
        "\"wifi\":%s,\"wssid\":\"%s\",\"wrssi\":%d,\"wchan\":%d,\"wauth\":\"%s\",\"wip\":\"%s\",\"wbssid\":\"%s\","
        "\"epoch\":%ld,\"uptime\":%ld,\"age_ms\":%ld,\"hub_lat_ms\":%lu,\"web_rtt_ms\":%lu}",
        bme_state_str(), bme_diag, smoke_state_str(), smoke_mv, batt_mv,
        board_fan_state() ? "true" : "false", touch_ok ? "true" : "false",
        board_mux_ok() ? "true" : "false", board_mcp_ok() ? "true" : "false", eth_state_str(), predict_msg,
        net_link ? "true" : "false", net_ip, net_mask, net_gw, net_dns, net_mac,
        sw_found ? "true" : "false", sw_proto, sw_name, sw_port, sw_vlan, sw_vmode, sw_mgmt,
        wifi_conn ? "true" : "false", wifi_ssid, wifi_rssi, wifi_chan, wifi_auth, wifi_ip, wifi_bssid,
        (long)now, up, s_sample_ms ? (long)(esp_timer_get_time() / 1000 - s_sample_ms) : -1L,
        (unsigned long)lat_avg(&lat_hub), (unsigned long)lat_avg(&lat_web));
}
static esp_err_t root_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, (const char *)WEB_APP_GZ, sizeof(WEB_APP_GZ));
}
static esp_err_t status_handler(httpd_req_t *req)
{
    EXT_RAM_BSS_ATTR static char json[2304];
    build_json(json, sizeof(json), false);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, json);
}
static esp_err_t buzz_handler(httpd_req_t *req)
{
    board_beep_force(2, 150, 120);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}
static void owm_key_save(const char *k)
{
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READWRITE, &h) == ESP_OK) { nvs_set_str(h, "owm", k); nvs_commit(h); nvs_close(h); }
}
static void owm_key_load(void)
{
    strncpy(owm_key, OWM_API_KEY, sizeof(owm_key) - 1);
    nvs_handle_t h;
    if (nvs_open("cfg", NVS_READONLY, &h) == ESP_OK) {
        size_t sz = sizeof(owm_key);
        char tmp[48];
        if (nvs_get_str(h, "owm", tmp, &sz) == ESP_OK && tmp[0]) strncpy(owm_key, tmp, sizeof(owm_key) - 1);
        nvs_close(h);
    }
}
static bool owm_key_valid(void)
{
    int n = strlen(owm_key);
    if (n < 16) return false;
    for (int i = 0; i < n; i++) if (!((owm_key[i] >= '0' && owm_key[i] <= '9') || (owm_key[i] >= 'a' && owm_key[i] <= 'f') || (owm_key[i] >= 'A' && owm_key[i] <= 'F'))) return false;
    return true;
}
static esp_err_t owm_handler(httpd_req_t *req)
{
    char q[96], key[48] = "";
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) httpd_query_key_value(q, "key", key, sizeof(key));
    char old[48]; strncpy(old, owm_key, sizeof(old));
    strncpy(owm_key, key, sizeof(owm_key) - 1);
    if (!owm_key_valid()) {
        strncpy(owm_key, old, sizeof(owm_key));
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    }
    owm_key_save(owm_key);
    wx_refetch = true;
    ESP_LOGI(TAG, "OpenWeatherMap key saved from web page");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}
static esp_err_t settings_get_handler(httpd_req_t *req)
{
    char j[512];
    snprintf(j, sizeof(j),
             "{\"buzzer\":%d,\"bright\":%d,\"units\":%d,\"smoke\":%d,\"fan\":%d,\"sleep\":%d,\"toffs\":%.1f,\"hoffs\":%d,\"poffs\":%.2f,\"iaqoffs\":%d,"
             "\"mqtt\":\"%s\",\"muser\":\"%s\",\"hub\":\"%s\",\"node\":\"" NODE_ID "\"}",
             cfg.buzzer_on, cfg.bright, cfg.units_c, cfg.smoke_sens, cfg.fan_mode, cfg.sleep_min, temp_offset_f(), cfg.hoffs,
             pres_offset_inhg(), iaq_offset(), mqtt_uri, mqtt_user, mqtt_state_str());
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, j);
}
static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++, o++) {
        if (*s == '+') *o = ' ';
        else if (*s == '%' && s[1] && s[2]) { char h[3] = { s[1], s[2], 0 }; *o = (char)strtol(h, NULL, 16); s += 2; }
        else *o = *s;
    }
    *o = 0;
}
static esp_err_t settings_set_handler(httpd_req_t *req)
{
    char q[400], v[100];
    bool hub_changed = false;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "buzzer", v, sizeof(v)) == ESP_OK) cfg.buzzer_on = atoi(v) ? 1 : 0;
        if (httpd_query_key_value(q, "bright", v, sizeof(v)) == ESP_OK) { int b = atoi(v); cfg.bright = b < 25 ? 25 : (b > 100 ? 100 : b); }
        if (httpd_query_key_value(q, "units", v, sizeof(v)) == ESP_OK) cfg.units_c = atoi(v) ? 1 : 0;
        if (httpd_query_key_value(q, "smoke", v, sizeof(v)) == ESP_OK) { int s = atoi(v); cfg.smoke_sens = s < 0 ? 0 : (s > 2 ? 2 : s); }
        if (httpd_query_key_value(q, "fan", v, sizeof(v)) == ESP_OK) { int f = atoi(v); cfg.fan_mode = f < 0 ? 0 : (f > 2 ? 2 : f); }
        if (httpd_query_key_value(q, "sleep", v, sizeof(v)) == ESP_OK) { int s = atoi(v); cfg.sleep_min = s < 0 ? 0 : (s > 60 ? 60 : s); }
        if (httpd_query_key_value(q, "toffs", v, sizeof(v)) == ESP_OK) { int x = (int)lroundf(strtof(v, NULL) * 10); cfg.toffs_x10 = x < -150 ? -150 : (x > 150 ? 150 : x); }
        if (httpd_query_key_value(q, "ap", v, sizeof(v)) == ESP_OK) {
            ap_on = atoi(v) ? 1 : 0;
            nvs_handle_t h; if (nvs_open("cfg", NVS_READWRITE, &h) == ESP_OK) { nvs_set_u8(h, "ap_on", ap_on); nvs_commit(h); nvs_close(h); }
        }
        if (httpd_query_key_value(q, "hoffs", v, sizeof(v)) == ESP_OK) { int x = atoi(v); cfg.hoffs = x < -20 ? -20 : (x > 20 ? 20 : x); }
        if (httpd_query_key_value(q, "poffs", v, sizeof(v)) == ESP_OK) { int x = (int)lroundf(strtof(v, NULL) * 100); cfg.poffs_x100 = x < -150 ? -150 : (x > 150 ? 150 : x); }
        if (httpd_query_key_value(q, "iaqoffs", v, sizeof(v)) == ESP_OK) { int x = atoi(v); cfg.iaq_offs = x < -200 ? -200 : (x > 200 ? 200 : x); }
        if (httpd_query_key_value(q, "mqtt", v, sizeof(v)) == ESP_OK) { url_decode(v); strncpy(mqtt_uri, v, sizeof(mqtt_uri) - 1); hub_changed = true; }
        if (httpd_query_key_value(q, "muser", v, sizeof(v)) == ESP_OK) { url_decode(v); strncpy(mqtt_user, v, sizeof(mqtt_user) - 1); hub_changed = true; }
        if (httpd_query_key_value(q, "mpass", v, sizeof(v)) == ESP_OK && v[0]) { url_decode(v); strncpy(mqtt_pass, v, sizeof(mqtt_pass) - 1); hub_changed = true; }
    }
    settings_save();
    settings_dirty = true;
    if (hub_changed) mqtt_restart = true;
    return settings_get_handler(req);
}
// browser sends "p <id> <last_rtt_ms>" every 2 s; the node answers {"pong":id} straight away
static esp_err_t ws_handler(httpd_req_t *req)
{
    if (req->method == HTTP_GET) { g_ws_fd = httpd_req_to_sockfd(req); return ESP_OK; }
    httpd_ws_frame_t f; memset(&f, 0, sizeof(f));
    f.type = HTTPD_WS_TYPE_TEXT;
    if (httpd_ws_recv_frame(req, &f, 0) != ESP_OK) return ESP_OK;
    if (f.len == 0 || f.len > 60) return ESP_OK;
    uint8_t buf[64];
    f.payload = buf;
    if (httpd_ws_recv_frame(req, &f, f.len) != ESP_OK) return ESP_OK;
    buf[f.len] = 0;
    g_ws_fd = httpd_req_to_sockfd(req);                 // the page that is talking gets the live pushes
    if (buf[0] == 'p') {
        unsigned id = 0, last = 0;
        sscanf((char *)buf + 1, "%u %u", &id, &last);
        if (last && last < 60000) lat_add(&lat_web, last);
        char o[40]; int n = snprintf(o, sizeof(o), "{\"pong\":%u}", id);
        httpd_ws_frame_t a = { .type = HTTPD_WS_TYPE_TEXT, .payload = (uint8_t *)o, .len = n };
        httpd_ws_send_frame(req, &a);
    }
    return ESP_OK;
}
static void ws_push(void)
{
    if (!g_httpd || g_ws_fd < 0) return;
    EXT_RAM_BSS_ATTR static char json[2304];
    build_json(json, sizeof(json), false);
    httpd_ws_frame_t f; memset(&f, 0, sizeof(f));
    f.type = HTTPD_WS_TYPE_TEXT; f.payload = (uint8_t *)json; f.len = strlen(json);
    if (httpd_ws_send_frame_async(g_httpd, g_ws_fd, &f) != ESP_OK) g_ws_fd = -1;
}
static void ws_push_work(void *a) { (void)a; ws_push(); }
// queue the push onto the web server task: frames are never sent from two tasks at once
static void ws_timer_cb(void *a) { (void)a; if (g_httpd && g_ws_fd >= 0) httpd_queue_work(g_httpd, ws_push_work, NULL); }
static esp_err_t history_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr_chunk(req, "{\"t\":[");
    char num[32];
    int n = hist_count, start = (hist_head - hist_count + HIST_SAMPLES) % HIST_SAMPLES;
    for (int i = 0; i < n; i++) { int j = (start + i) % HIST_SAMPLES; snprintf(num, sizeof(num), "%s%.1f", i ? "," : "", hist[j].t / 10.0f); httpd_resp_sendstr_chunk(req, num); }
    httpd_resp_sendstr_chunk(req, "],\"h\":[");
    for (int i = 0; i < n; i++) { int j = (start + i) % HIST_SAMPLES; snprintf(num, sizeof(num), "%s%d", i ? "," : "", hist[j].h); httpd_resp_sendstr_chunk(req, num); }
    httpd_resp_sendstr_chunk(req, "],\"p\":[");
    for (int i = 0; i < n; i++) { int j = (start + i) % HIST_SAMPLES; snprintf(num, sizeof(num), "%s%.2f", i ? "," : "", hist[j].p / 100.0f); httpd_resp_sendstr_chunk(req, num); }
    httpd_resp_sendstr_chunk(req, "],\"a\":[");
    for (int i = 0; i < n; i++) {
        int j = (start + i) % HIST_SAMPLES;
        if (hist[j].a < 0) snprintf(num, sizeof(num), "%snull", i ? "," : "");    // no IAQ while smoke was present
        else snprintf(num, sizeof(num), "%s%d", i ? "," : "", hist[j].a);
        httpd_resp_sendstr_chunk(req, num);
    }
    httpd_resp_sendstr_chunk(req, "],\"s\":[");
    for (int i = 0; i < n; i++) {
        int j = (start + i) % HIST_SAMPLES;
        if (hist_s[j] < 0) snprintf(num, sizeof(num), "%snull", i ? "," : "");
        else snprintf(num, sizeof(num), "%s%d", i ? "," : "", hist_s[j]);
        httpd_resp_sendstr_chunk(req, num);
    }
    snprintf(num, sizeof(num), "],\"aq\":\"iaq\",\"interval\":%d}", HIST_MINUTES);
    httpd_resp_sendstr_chunk(req, num);
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}
// /api/email            -> status
// /api/email?user=&pass=&to=&on=1&level=1&resolved=1&host=&port=&test=1  -> change settings / send a test
static esp_err_t email_handler(httpd_req_t *req)
{
    char q[400], v[100];
    bool test = false;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "user", v, sizeof(v)) == ESP_OK) { url_decode(v); strncpy(em_user, v, sizeof(em_user) - 1); }
        if (httpd_query_key_value(q, "pass", v, sizeof(v)) == ESP_OK && v[0]) { url_decode(v); email_set_pass(v); }
        if (httpd_query_key_value(q, "to", v, sizeof(v)) == ESP_OK) { url_decode(v); strncpy(em_to, v, sizeof(em_to) - 1); }
        if (httpd_query_key_value(q, "host", v, sizeof(v)) == ESP_OK && v[0]) { url_decode(v); strncpy(em_host, v, sizeof(em_host) - 1); }
        if (httpd_query_key_value(q, "port", v, sizeof(v)) == ESP_OK) { int p = atoi(v); if (p > 0) em_port = p; }
        if (httpd_query_key_value(q, "on", v, sizeof(v)) == ESP_OK) em_cfg.on = atoi(v) ? 1 : 0;
        if (httpd_query_key_value(q, "level", v, sizeof(v)) == ESP_OK) em_cfg.level = atoi(v) >= 2 ? 2 : 1;
        if (httpd_query_key_value(q, "resolved", v, sizeof(v)) == ESP_OK) em_cfg.resolved = atoi(v) ? 1 : 0;
        if (httpd_query_key_value(q, "test", v, sizeof(v)) == ESP_OK) test = true;
        email_save();
    }
    if (test) ev_email_test();
    char j[700];
    snprintf(j, sizeof(j), "{\"ready\":%s,\"on\":%d,\"level\":%d,\"resolved\":%d,\"user\":\"%s\",\"to\":\"%s\",\"host\":\"%s\",\"port\":%d,"
             "\"sent\":%lu,\"failed\":%lu,\"last\":\"%s\",\"error\":\"%s\"}",
             email_ready() ? "true" : "false", em_cfg.on, em_cfg.level, em_cfg.resolved, em_user, em_to, em_host, em_port,
             (unsigned long)em_sent, (unsigned long)em_failed, em_last_subj, em_last_err);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, j);
}
// ---------- web app APIs ----------
// requests from the web page that must run in the main (LVGL) loop
static volatile int web_cmd = 0;                 // 1 clear warnings log, 2 restart, 3 join Wi-Fi, 4 touch calibration
static char web_join_ssid[33], web_join_pass[65];
static int json_esc(char *o, size_t n, const char *s)   // JSON string body (no quotes)
{
    size_t k = 0;
    for (; *s && k + 7 < n; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { o[k++] = '\\'; o[k++] = c; }
        else if (c == '\n') { o[k++] = '\\'; o[k++] = 'n'; }
        else if (c == '\r') continue;
        else if (c < 0x20) k += snprintf(o + k, n - k, "\\u%04x", c);
        else o[k++] = c;
    }
    o[k] = 0;
    return (int)k;
}
static void send_json(httpd_req_t *req, const char *j) { httpd_resp_set_type(req, "application/json"); httpd_resp_set_hdr(req, "Cache-Control", "no-store"); httpd_resp_sendstr(req, j); }
// everything the dashboard needs beyond /api/status
static esp_err_t info_handler(httpd_req_t *req)
{
    EXT_RAM_BSS_ATTR static char j[4096];
    EXT_RAM_BSS_ATTR static char rh[420];
    EXT_RAM_BSS_ATTR static char rw[420];
    lat_ring_json(&lat_hub, rh, sizeof(rh)); lat_ring_json(&lat_web, rw, sizeof(rw));
    char ss[80], cs[80], du[140], dt[140], le[150], ls[220], uri[200];
    json_esc(ss, sizeof(ss), wifi_ssid); json_esc(cs, sizeof(cs), wifi_cfg_ssid);
    json_esc(du, sizeof(du), em_user); json_esc(dt, sizeof(dt), em_to);
    json_esc(le, sizeof(le), em_last_err); json_esc(ls, sizeof(ls), em_last_subj); json_esc(uri, sizeof(uri), mqtt_uri);
    long since = wifi_conn ? (long)((esp_timer_get_time() / 1000 - wifi_since) / 1000) : 0;
    char admins[40] = "";                         // "Admin 1, Admin 3"
    for (int s = 0; s < FACE_SLOTS; s++) if (face_slot_used(s)) { size_t l = strlen(admins); snprintf(admins + l, sizeof(admins) - l, "%s%s", l ? ", " : "", face_slot_name(s)); }
    snprintf(j, sizeof(j),
        "{\"wifi\":{\"conn\":%s,\"ssid\":\"%s\",\"saved\":\"%s\",\"rssi\":%d,\"chan\":%d,\"auth\":\"%s\",\"phy\":\"%s\",\"ip\":\"%s\","
        "\"mask\":\"%s\",\"gw\":\"%s\",\"dns1\":\"%s\",\"dns2\":\"%s\",\"bssid\":\"%s\",\"mac\":\"%s\",\"since\":%ld,\"drops\":%d,\"last_drop\":\"%s\",\"reason\":\"%s\"},"
        "\"sys\":{\"node\":\"" NODE_ID "\",\"fw\":\"" FW_VERSION "\",\"uptime\":%ld,\"heap\":%u,\"heap_min\":%u,\"psram\":%u,\"reset\":\"%s\","
        "\"touch\":%s,\"taps\":%lu,\"mux\":%s,\"mcp\":%s,\"bme\":\"%s\",\"bme_diag\":\"%s\",\"cal_ts\":%lu,\"toffs\":%.1f,\"hoffs\":%d,\"poffs\":%.2f,\"iaqoffs\":%d,\"wx_pres\":%.2f,"
        "\"clock\":%s,\"epoch\":%ld,\"units_c\":%d,\"fan\":%s,\"batt_mv\":%d,\"bsec\":\"%s\",\"iaq_acc\":%d,\"cam\":\"%s\",\"face\":%d,\"locked\":%d,\"admins\":\"%s\",\"unlock_by\":\"%s\",\"unlock_ago\":%ld},"
        "\"email\":{\"ready\":%s,\"on\":%d,\"level\":%d,\"resolved\":%d,\"user\":\"%s\",\"to\":\"%s\",\"host\":\"%s\",\"port\":%d,"
        "\"sent\":%lu,\"failed\":%lu,\"state\":%d,\"last\":\"%s\",\"last_t\":%lu,\"error\":\"%s\"},"
        "\"hub\":{\"uri\":\"%s\",\"conn\":%s,\"pubs\":%lu,\"last\":%ld},"
        "\"lat\":{\"hub\":{\"last\":%lu,\"avg\":%lu,\"min\":%lu,\"max\":%lu,\"n\":%lu,\"lost\":%lu,\"ring\":%s},"
        "\"web\":{\"last\":%lu,\"avg\":%lu,\"min\":%lu,\"max\":%lu,\"n\":%lu,\"ring\":%s},\"age_ms\":%ld},"
        "\"ap\":{\"on\":%d,\"ssid\":\"" AP_SSID "\",\"pass\":\"" AP_PASS "\",\"ip\":\"" AP_IP "\",\"clients\":%d},"
        "\"active\":%d,\"worst\":%d}",
        wifi_conn ? "true" : "false", ss, cs, wifi_rssi, wifi_chan, wifi_auth, wifi_phy, wifi_ip,
        wifi_mask, wifi_gw, wifi_dns1, wifi_dns2, wifi_bssid, wifi_mac, since, wifi_drops,
        wifi_drops ? wifi_reason_text(wifi_last_drop) : "none", wifi_reason ? wifi_reason_text(wifi_reason) : "",
        (long)((esp_timer_get_time() - g_boot_us) / 1000000), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        reset_reason_str(esp_reset_reason()),
        touch_ok ? "true" : "false", (unsigned long)touch_count, board_mux_ok() ? "true" : "false", board_mcp_ok() ? "true" : "false",
        bme_state_str(), bme_diag, (unsigned long)cal_ts, temp_offset_f(), cfg.hoffs,
        pres_offset_inhg(), iaq_offset(), wx_pres_hpa > 0 ? hpa2inHg(wx_pres_hpa) : -1.0f,
        clock_ok() ? "true" : "false", (long)time(NULL), cfg.units_c, board_fan_state() ? "true" : "false", batt_mv,
        s_bsec ? bsec_ver : "", s_iaq_acc, camera_state_str(), face_enrolled(), g_locked ? 1 : 0, admins,
        g_unlock_who >= 0 ? face_slot_name(g_unlock_who) : "", g_unlock_ms ? (long)((esp_timer_get_time() / 1000 - g_unlock_ms) / 1000) : -1L,
        email_ready() ? "true" : "false", em_cfg.on, em_cfg.level, em_cfg.resolved, du, dt, em_host, em_port,
        (unsigned long)em_sent, (unsigned long)em_failed, em_state, ls, (unsigned long)em_last_time, le,
        uri, mqtt_conn ? "true" : "false", (unsigned long)mqtt_pub_count, (long)mqtt_last_pub,
        (unsigned long)lat_hub.last, (unsigned long)lat_avg(&lat_hub), (unsigned long)(lat_hub.n ? lat_hub.min : 0), (unsigned long)lat_hub.max,
        (unsigned long)lat_hub.n, (unsigned long)lat_hub.lost, rh,
        (unsigned long)lat_web.last, (unsigned long)lat_avg(&lat_web), (unsigned long)(lat_web.n ? lat_web.min : 0), (unsigned long)lat_web.max,
        (unsigned long)lat_web.n, rw, s_sample_ms ? (long)(esp_timer_get_time() / 1000 - s_sample_ms) : -1L,
        ap_on, ap_clients, ev_active_count(SEV_INFO), ev_worst_active());
    send_json(req, j);
    return ESP_OK;
}
// warning log + maintenance analysis
static esp_err_t events_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    char b[300];
    snprintf(b, sizeof(b), "{\"now\":%ld,\"clock\":%s,\"uptime\":%ld,\"events\":[", (long)time(NULL), clock_ok() ? "true" : "false",
             (long)((esp_timer_get_time() - g_boot_us) / 1000000));
    httpd_resp_sendstr_chunk(req, b);
    for (int k = 0; k < ev_n; k++) {
        ev_t *e = ev_get(k);
        int slot = (ev_head - 1 - k + EV_LOG_N) % EV_LOG_N;
        bool active = !(e->flags & EVF_CLEARED) && ev_act[e->type].on && ev_act[e->type].slot == slot;
        snprintf(b, sizeof(b), "%s{\"ty\":%d,\"key\":\"%s\",\"sev\":%d,\"t\":%lu,\"sync\":%d,\"tc\":%lu,\"csync\":%d,\"cleared\":%d,\"active\":%d,\"val\":%.2f,\"peak\":%.2f,\"mailed\":%d}",
                 k ? "," : "", e->type, EVI[e->type].key, e->sev, (unsigned long)e->t, e->flags & EVF_SYNC ? 1 : 0, (unsigned long)e->t_clr,
                 e->flags & EVF_CSYNC ? 1 : 0, e->flags & EVF_CLEARED ? 1 : 0, active ? 1 : 0, e->val, e->peak, e->flags & EVF_MAILED ? 1 : 0);
        httpd_resp_sendstr_chunk(req, b);
    }
    httpd_resp_sendstr_chunk(req, "],\"maint\":[");
    maint_t m[EV_COUNT];
    int n = maint_list(m, EV_COUNT);
    for (int i = 0; i < n; i++) {
        snprintf(b, sizeof(b), "%s{\"ty\":%d,\"n24\":%d,\"n7\":%d,\"urgency\":%d,\"hour\":%d}", i ? "," : "", m[i].type, m[i].n24, m[i].n7, m[i].urgency, m[i].hour);
        httpd_resp_sendstr_chunk(req, b);
    }
    snprintf(b, sizeof(b), "],\"totals\":[");
    httpd_resp_sendstr_chunk(req, b);
    for (int i = 0; i < EV_COUNT; i++) { snprintf(b, sizeof(b), "%s%u", i ? "," : "", ev_total[i]); httpd_resp_sendstr_chunk(req, b); }
    snprintf(b, sizeof(b), "],\"wifi7\":%d,\"reboot7\":%d,\"cal_ts\":%lu}", ev_recent(EV_WIFI_DOWN, 7 * 86400), ev_recent(EV_REBOOT, 7 * 86400), (unsigned long)cal_ts);
    httpd_resp_sendstr_chunk(req, b);
    return httpd_resp_sendstr_chunk(req, NULL);
}
// the static text for every warning type (what to check / fix / when to step in)
static esp_err_t evinfo_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr_chunk(req, "[");
    EXT_RAM_BSS_ATTR static char b[1200];
    for (int i = 0; i < EV_COUNT; i++) {
        snprintf(b, sizeof(b), "%s{\"key\":\"%s\",\"title\":\"%s\",\"check\":\"%s\",\"fix\":\"%s\",\"when\":\"%s\"}",
                 i ? "," : "", EVI[i].key, EVI[i].title, EVI[i].check, EVI[i].fix, EVI[i].when);
        httpd_resp_sendstr_chunk(req, b);
    }
    httpd_resp_sendstr_chunk(req, "]");
    return httpd_resp_sendstr_chunk(req, NULL);
}
// /api/net?run=dhcp|dns|ping|net  -> start a test;  /api/net -> progress + report
static esp_err_t net_handler(httpd_req_t *req)
{
    char q[64], v[16];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, "run", v, sizeof(v)) == ESP_OK) {
        int w = !strcmp(v, "dhcp") ? NT_DHCP : !strcmp(v, "dns") ? NT_DNS : !strcmp(v, "ping") ? NT_PING : !strcmp(v, "net") ? NT_NET : 0;
        if (w) net_test_start(w);
    }
    EXT_RAM_BSS_ATTR static char out[900];
    EXT_RAM_BSS_ATTR static char esc[1200];
    EXT_RAM_BSS_ATTR static char j[1300];
    nt_copy(out, sizeof(out));
    json_esc(esc, sizeof(esc), out);
    snprintf(j, sizeof(j), "{\"busy\":%s,\"ver\":%lu,\"out\":\"%s\"}", nt_busy ? "true" : "false", (unsigned long)nt_ver, esc);
    send_json(req, j);
    return ESP_OK;
}
// /api/scan?start=1 -> Wi-Fi scan;  /api/scan -> results
static esp_err_t scan_handler(httpd_req_t *req)
{
    char q[32], v[8];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, "start", v, sizeof(v)) == ESP_OK) wifi_scan_start();
    httpd_resp_set_type(req, "application/json");
    char b[160], ss[80];
    snprintf(b, sizeof(b), "{\"busy\":%s,\"gen\":%lu,\"list\":[", wifi_scan_phase ? "true" : "false", (unsigned long)scan_gen);
    httpd_resp_sendstr_chunk(req, b);
    for (int i = 0; i < scan_n; i++) {
        json_esc(ss, sizeof(ss), (char *)scan_recs[i].ssid);
        snprintf(b, sizeof(b), "%s{\"ssid\":\"%s\",\"rssi\":%d,\"ch\":%d,\"auth\":\"%s\"}", i ? "," : "", ss, scan_recs[i].rssi,
                 scan_recs[i].primary, auth_str(scan_recs[i].authmode));
        httpd_resp_sendstr_chunk(req, b);
    }
    httpd_resp_sendstr_chunk(req, "]}");
    return httpd_resp_sendstr_chunk(req, NULL);
}
// /api/i2c?start=1 -> bus scan;  /api/i2c -> result
static esp_err_t i2c_handler(httpd_req_t *req)
{
    char q[32], v[8];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, "start", v, sizeof(v)) == ESP_OK) { i2c_scan_ready = false; i2c_scan_start(); }
    EXT_RAM_BSS_ATTR static char esc[800];
    EXT_RAM_BSS_ATTR static char j[900];
    json_esc(esc, sizeof(esc), i2c_scan_out);
    snprintf(j, sizeof(j), "{\"busy\":%s,\"out\":\"%s\"}", i2c_scan_busy ? "true" : "false", esc);
    send_json(req, j);
    return ESP_OK;
}
// /api/cmd?do=clear_events|restart|iaq_reset|touchcal|join&ssid=&pass=
static esp_err_t cmd_handler(httpd_req_t *req)
{
    char q[240], v[100];
    const char *res = "{\"ok\":false}";
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, "do", v, sizeof(v)) == ESP_OK) {
        if (!strcmp(v, "clear_events")) { web_cmd = 1; res = "{\"ok\":true}"; }
        else if (!strcmp(v, "restart")) { web_cmd = 2; res = "{\"ok\":true}"; }
        else if (!strcmp(v, "iaq_reset")) { bsec_state_clear(); web_cmd = 2; res = "{\"ok\":true}"; }   // relearn air baseline, restart
        else if (!strcmp(v, "touchcal")) { web_cmd = 4; res = "{\"ok\":true}"; }
        else if (!strcmp(v, "join") && httpd_query_key_value(q, "ssid", v, sizeof(v)) == ESP_OK) {
            url_decode(v); strncpy(web_join_ssid, v, sizeof(web_join_ssid) - 1); web_join_ssid[32] = 0;
            web_join_pass[0] = 0;
            if (httpd_query_key_value(q, "pass", v, sizeof(v)) == ESP_OK) { url_decode(v); strncpy(web_join_pass, v, sizeof(web_join_pass) - 1); web_join_pass[64] = 0; }
            web_cmd = 3; res = "{\"ok\":true}";
        }
    }
    send_json(req, res);
    return ESP_OK;
}
// /cam.jpg            -> one JPEG frame from the OV5640 (?q=10-95, default 80)
static esp_err_t cam_jpg_handler(httpd_req_t *req)
{
    char q[32], v[8]; int qual = 80;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK && httpd_query_key_value(q, "q", v, sizeof(v)) == ESP_OK) qual = atoi(v);
    uint8_t *jpg = NULL; size_t len = 0;
    esp_err_t e = camera_jpeg(&jpg, &len, qual);
    if (e != ESP_OK) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "text/plain");
        char b[400]; snprintf(b, sizeof(b), "camera %s: %s", camera_state_str(), camera_detail());
        return httpd_resp_sendstr(req, b);
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t r = httpd_resp_send(req, (const char *)jpg, len);
    free(jpg);
    return r;
}
// /api/cam            -> status;  ?mirror=0|1&flip=0|1 changes orientation (testing, not saved)
static esp_err_t cam_api_handler(httpd_req_t *req)
{
    char q[48], v[4];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        if (httpd_query_key_value(q, "mirror", v, sizeof(v)) == ESP_OK) camera_set_mirror(atoi(v));
        if (httpd_query_key_value(q, "flip", v, sizeof(v)) == ESP_OK) camera_set_flip(atoi(v));
        if (httpd_query_key_value(q, "retry", v, sizeof(v)) == ESP_OK) camera_retry();
        if (httpd_query_key_value(q, "start", v, sizeof(v)) == ESP_OK) camera_start_async();
    }
    EXT_RAM_BSS_ATTR static char j[800];
    EXT_RAM_BSS_ATTR static char d[640];
    json_esc(d, sizeof(d), camera_detail());
    snprintf(j, sizeof(j), "{\"state\":\"%s\",\"detail\":\"%s\",\"frames\":%lu,\"mirror\":%d,\"flip\":%d,\"w\":%d,\"h\":%d}",
             camera_state_str(), d, (unsigned long)camera_frames(), camera_mirror(), camera_flip(), CAM_W, CAM_H);
    send_json(req, j);
    return ESP_OK;
}
static void start_webserver(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.lru_purge_enable = true;
    cfg.max_uri_handlers = 24;
    cfg.stack_size = 6144;
    if (httpd_start(&g_httpd, &cfg) != ESP_OK) { ESP_LOGW(TAG, "web server failed to start"); return; }
    httpd_uri_t u[] = {
        { .uri = "/", .method = HTTP_GET, .handler = root_handler },
        { .uri = "/ws", .method = HTTP_GET, .handler = ws_handler, .is_websocket = true },
        { .uri = "/history", .method = HTTP_GET, .handler = history_handler },
        { .uri = "/api/status", .method = HTTP_GET, .handler = status_handler },
        { .uri = "/api/buzz", .method = HTTP_GET, .handler = buzz_handler },
        { .uri = "/api/owm", .method = HTTP_GET, .handler = owm_handler },
        { .uri = "/api/settings", .method = HTTP_GET, .handler = settings_get_handler },
        { .uri = "/api/set", .method = HTTP_GET, .handler = settings_set_handler },
        { .uri = "/api/email", .method = HTTP_GET, .handler = email_handler },
        { .uri = "/api/events", .method = HTTP_GET, .handler = events_handler },
        { .uri = "/api/evinfo", .method = HTTP_GET, .handler = evinfo_handler },
        { .uri = "/api/info", .method = HTTP_GET, .handler = info_handler },
        { .uri = "/api/net", .method = HTTP_GET, .handler = net_handler },
        { .uri = "/api/scan", .method = HTTP_GET, .handler = scan_handler },
        { .uri = "/api/i2c", .method = HTTP_GET, .handler = i2c_handler },
        { .uri = "/api/cmd", .method = HTTP_GET, .handler = cmd_handler },
        { .uri = "/cam.jpg", .method = HTTP_GET, .handler = cam_jpg_handler },
        { .uri = "/api/cam", .method = HTTP_GET, .handler = cam_api_handler },
    };
    for (size_t i = 0; i < sizeof(u) / sizeof(u[0]); i++) httpd_register_uri_handler(g_httpd, &u[i]);
    const esp_timer_create_args_t ta = { .callback = &ws_timer_cb, .name = "ws_push" };
    esp_timer_handle_t wt; esp_timer_create(&ta, &wt); esp_timer_start_periodic(wt, 500000);
    ESP_LOGI(TAG, "web server started");
}
static void start_time_sync(void)
{
    setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1);
    tzset();
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_init();
}

// ================= WEATHER =================
static bool json_num(const char *js, const char *key, int *out)
{
    const char *p = strstr(js, key); if (!p) return false;
    p += strlen(key);
    while (*p && (*p == ':' || *p == ' ' || *p == '"')) p++;
    *out = (int)strtol(p, NULL, 10); return true;
}
static bool json_str(const char *js, const char *key, char *out, size_t cap)
{
    const char *p = strstr(js, key); if (!p) return false;
    p += strlen(key);
    while (*p && (*p == ':' || *p == ' ')) p++;
    if (*p != '"') return false;
    p++;
    size_t i = 0; while (*p && *p != '"' && i < cap - 1) out[i++] = *p++;
    out[i] = 0; return true;
}
EXT_RAM_BSS_ATTR static char wx_buf[1536];
static int wx_len = 0;
static esp_err_t wx_http_evt(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_DATA) {
        int n = e->data_len;
        if (wx_len + n < (int)sizeof(wx_buf) - 1) { memcpy(wx_buf + wx_len, e->data, n); wx_len += n; wx_buf[wx_len] = 0; }
    }
    return ESP_OK;
}
static void weather_fetch_once(void)
{
    if (!owm_key_valid()) { strcpy(wx_msg, "No weather API key"); wx_valid = false; return; }
    if (!wifi_conn && eth_state != ETH_UP) { strcpy(wx_msg, "Weather: offline"); return; }
    wx_len = 0; wx_buf[0] = 0;
    char url[256];
    snprintf(url, sizeof(url), "http://api.openweathermap.org/data/2.5/weather?lat=%s&lon=%s&units=imperial&appid=%s",
             OWM_LAT, OWM_LON, owm_key);
    esp_http_client_config_t cfg = { .url = url, .event_handler = wx_http_evt, .timeout_ms = 8000 };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    esp_err_t err = esp_http_client_perform(c);
    int status = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    if (err == ESP_OK && status == 200 && wx_len > 0) {
        int t; char cond[16];
        const char *mp = strstr(wx_buf, "\"main\":{");
        if (mp && json_num(mp, "\"temp\"", &t)) wx_temp = t;
        int pr;
        if (mp && json_num(mp, "\"pressure\"", &pr) && pr > 850 && pr < 1100) wx_pres_hpa = pr;
        const char *wp = strstr(wx_buf, "\"weather\":[");
        if (wp && json_str(wp, "\"main\"", cond, sizeof(cond))) strncpy(wx_cond, cond, sizeof(wx_cond) - 1);
        wx_valid = true;
        ESP_LOGI(TAG, "weather: %s %dF", wx_cond, wx_temp);
    } else {
        if (status == 401) strcpy(wx_msg, "Bad weather API key");
        else strcpy(wx_msg, "Weather unavailable");
        ESP_LOGW(TAG, "weather fetch failed err=%s status=%d", esp_err_to_name(err), status);
    }
}
static void weather_task(void *a)
{
    (void)a;
    vTaskDelay(pdMS_TO_TICKS(8000));
    while (1) {
        weather_fetch_once();
        // every 10 min, sooner while it has never succeeded or a new key was entered
        int wait = wx_valid ? 600 : 60;
        for (int i = 0; i < wait && !wx_refetch; i++) vTaskDelay(pdMS_TO_TICKS(1000));
        wx_refetch = false;
    }
}

// ================= MQTT (report to hub) =================
static esp_mqtt_client_handle_t mqtt_client;
static volatile bool mqtt_conn = false;
static volatile uint32_t mqtt_pub_count = 0;
static volatile time_t mqtt_last_pub = 0;
static const char *mqtt_state_str(void) { return !mqtt_uri[0] ? "off" : (mqtt_conn ? "OK" : "..."); }
static const char *mqtt_state_rc(void) __attribute__((unused));
static const char *mqtt_state_rc(void) { return !mqtt_uri[0] ? "#8A8F98 " : (mqtt_conn ? "#4FB477 " : "#FFB020 "); }
static void build_json(char *out, size_t cap, bool for_hub);
typedef struct { int id; int64_t t; } mq_pend_t;
static mq_pend_t mq_pend[12];
static void mqtt_event_handler(void *args, esp_event_base_t base, int32_t id, void *data)
{
    (void)args; (void)base;
    if (id == MQTT_EVENT_PUBLISHED && data) {           // broker acknowledged one of our readings
        int mid = ((esp_mqtt_event_handle_t)data)->msg_id;
        int64_t now = esp_timer_get_time();
        for (int i = 0; i < 12; i++) if (mq_pend[i].id == mid && mq_pend[i].t) {
            lat_add(&lat_hub, (uint32_t)((now - mq_pend[i].t) / 1000));
            mq_pend[i].id = 0; mq_pend[i].t = 0;
            mqtt_pub_count++; mqtt_last_pub = time(NULL);
            break;
        }
        return;
    }
    if (id == MQTT_EVENT_CONNECTED) {
        mqtt_conn = true;
        ESP_LOGI(TAG, "MQTT connected to hub %s", mqtt_uri);
        esp_mqtt_client_publish(mqtt_client, MQTT_STATUS, "online", 0, 1, 1);
    } else if (id == MQTT_EVENT_DISCONNECTED) mqtt_conn = false;
}
static void mqtt_stop(void)
{
    if (!mqtt_client) return;
    if (mqtt_conn) esp_mqtt_client_publish(mqtt_client, MQTT_STATUS, "offline", 0, 1, 1);
    esp_mqtt_client_stop(mqtt_client);
    esp_mqtt_client_destroy(mqtt_client);
    mqtt_client = NULL; mqtt_conn = false;
}
static void mqtt_start(void)
{
    static char uri[110];
    if (!mqtt_uri[0]) { ESP_LOGI(TAG, "hub (MQTT) not set - enter the Pi address on the web dashboard"); return; }
    if (strstr(mqtt_uri, "://")) snprintf(uri, sizeof(uri), "%s", mqtt_uri);
    else snprintf(uri, sizeof(uri), "mqtt://%s", mqtt_uri);            // "192.168.1.50" or "192.168.1.50:1883"
    esp_mqtt_client_config_t c = {
        .broker.address.uri = uri,
        .session.keepalive = 15,
        .session.last_will = { .topic = MQTT_STATUS, .msg = "offline", .msg_len = 7, .qos = 1, .retain = 1 },
        .network.reconnect_timeout_ms = 5000,
        .credentials.client_id = "sentry-" NODE_ID,
    };
    if (mqtt_user[0]) { c.credentials.username = mqtt_user; c.credentials.authentication.password = mqtt_pass; }
    mqtt_client = esp_mqtt_client_init(&c);
    if (!mqtt_client) { ESP_LOGW(TAG, "MQTT init failed for %s", uri); return; }
    esp_mqtt_client_register_event(mqtt_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_mqtt_client_start(mqtt_client);
    ESP_LOGI(TAG, "MQTT client started -> %s", uri);
}
static void mqtt_timer_cb(void *a)
{
    (void)a;
    if (!mqtt_conn || !mqtt_client) return;
    EXT_RAM_BSS_ATTR static char json[2304];
    build_json(json, sizeof(json), true);
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < 12; i++)                        // no PUBACK within 10 s = lost
        if (mq_pend[i].t && now - mq_pend[i].t > 10000000) { mq_pend[i].t = 0; mq_pend[i].id = 0; lat_hub.lost++; }
    // QoS 1 so the broker acknowledges every reading; queued, so the timer task never blocks on the network
    int mid = esp_mqtt_client_enqueue(mqtt_client, MQTT_TOPIC, json, 0, 1, 0, true);
    if (mid > 0) {
        int slot = 0;
        for (int i = 0; i < 12; i++) { if (!mq_pend[i].t) { slot = i; break; } if (mq_pend[i].t < mq_pend[slot].t) slot = i; }
        if (mq_pend[slot].t) lat_hub.lost++;
        mq_pend[slot].id = mid; mq_pend[slot].t = esp_timer_get_time();
    }
}

// ---- hub finder: look for an open MQTT port (1883) on this Wi-Fi subnet ----
static char hub_found[6][20];
static volatile int hub_found_n = 0, hub_scan_state = 0, hub_scan_progress = 0;   // state 0 idle 1 busy 2 done
static void hub_find_task(void *a)
{
    (void)a;
    esp_netif_ip_info_t ip;
    hub_found_n = 0; hub_scan_progress = 0;
    if (!wifi_netif || esp_netif_get_ip_info(wifi_netif, &ip) != ESP_OK || ip.ip.addr == 0) { hub_scan_state = 2; vTaskDelete(NULL); }
    uint32_t me = ntohl(ip.ip.addr), base = me & 0xFFFFFF00u;
    for (int host = 1; host <= 254 && hub_found_n < 6; host += 8) {
        int fds[8], hosts[8], n = 0;
        for (int k = 0; k < 8 && host + k <= 254; k++) {
            uint32_t addr = base | (uint32_t)(host + k);
            if (addr == me) continue;
            int s = socket(AF_INET, SOCK_STREAM, 0);
            if (s < 0) continue;
            fcntl(s, F_SETFL, O_NONBLOCK);
            struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(1883) };
            sa.sin_addr.s_addr = htonl(addr);
            connect(s, (struct sockaddr *)&sa, sizeof(sa));
            fds[n] = s; hosts[n] = host + k; n++;
        }
        fd_set wset; FD_ZERO(&wset);
        int maxfd = -1;
        for (int k = 0; k < n; k++) { FD_SET(fds[k], &wset); if (fds[k] > maxfd) maxfd = fds[k]; }
        struct timeval tv = { .tv_sec = 0, .tv_usec = 350000 };
        if (n && select(maxfd + 1, NULL, &wset, NULL, &tv) > 0) {
            for (int k = 0; k < n; k++) {
                if (!FD_ISSET(fds[k], &wset)) continue;
                int err = 1; socklen_t l = sizeof(err);
                getsockopt(fds[k], SOL_SOCKET, SO_ERROR, &err, &l);
                if (err == 0 && hub_found_n < 6) {
                    uint32_t addr = base | (uint32_t)hosts[k];
                    snprintf(hub_found[hub_found_n++], 20, "%lu.%lu.%lu.%lu", (unsigned long)(addr >> 24), (unsigned long)((addr >> 16) & 255),
                             (unsigned long)((addr >> 8) & 255), (unsigned long)(addr & 255));
                }
            }
        }
        for (int k = 0; k < n; k++) close(fds[k]);
        hub_scan_progress = host * 100 / 254;
    }
    hub_scan_progress = 100;
    hub_scan_state = 2;
    ESP_LOGI(TAG, "hub finder: %d MQTT broker(s) found", hub_found_n);
    vTaskDelete(NULL);
}
static void hub_find_start(void)
{
    if (hub_scan_state == 1) return;
    hub_scan_state = 1;
    xTaskCreatePinnedToCore(hub_find_task, "hubfind", 4096, NULL, 2, NULL, 0);
}

// ================= ALERTS -> BUZZER =================
static void alert_check(void)
{
    static int64_t last_alarm = 0, last_warn = 0;
    static int last_code = 0;
    static char last_pred[64] = "";
    int64_t now = esp_timer_get_time() / 1000;
    bool t_bad = false, h_bad = false, a_bad = false;
    if (s_valid) {
        float f = C2F(s_temp);
        t_bad = f > 86 || f < 41;
        h_bad = s_hum > 70 || s_hum < 20;
        a_bad = s_gas_valid && !s_aq_cal && s_iaq > 200;
    }
    bool smoke = smoke_state == SMOKE_OK && smoke_alarm;
    int n = t_bad + h_bad + a_bad;
    int code = smoke ? 1 : (n >= 2 ? 2 : (t_bad ? 3 : (h_bad ? 4 : (a_bad ? 5 : 0))));
    static const char *names[] = { "", "ALARM: SMOKE", "ALARM: MULTIPLE", "ALARM: TEMPERATURE", "ALARM: HUMIDITY", "ALARM: AIR QUALITY" };
    snprintf(alarm_msg, sizeof(alarm_msg), "%s", names[code]);
    if (code) {
        lv_disp_trig_activity(NULL);                            // wake the screen
        int64_t every = code == 1 ? 5000 : 60000;               // smoke repeats every 5 s, others every minute
        if (code != last_code || now - last_alarm >= every) {
            switch (code) {
            case 1: PLAY(BEEP_SMOKE, false); break;
            case 2: PLAY(BEEP_MULTI, false); break;
            case 3: PLAY(BEEP_TEMP, false); break;
            case 4: PLAY(BEEP_HUM, false); break;
            case 5: PLAY(BEEP_AIR, false); break;
            }
            last_alarm = now;
        }
    } else if (predict_msg[0]) {                                // early warning: one chirp, again every 10 min
        if (strcmp(predict_msg, last_pred) != 0 || now - last_warn >= 600000) {
            PLAY(BEEP_WARN, false);
            last_warn = now;
            strncpy(last_pred, predict_msg, sizeof(last_pred) - 1);
        }
    } else last_pred[0] = 0;
    last_code = code;
}

// ================= MAIN =================
static void ui_refresh(void)
{
    if (s_valid) {
        static uint32_t last_seq = 0;
        if (s_seq != last_seq) { last_seq = s_seq; trend_push(C2F(s_temp), s_hum, hpa2inHg(s_pres)); }
    }
    predict_update();
    alert_check();
    alerts_eval();
    ui_refresh_pages();
}

void app_main(void)
{
    g_boot_us = esp_timer_get_time();
    ESP_LOGI(TAG, "SENTRY node " NODE_ID " fw " FW_VERSION " - reset reason %d", esp_reset_reason());
    if (esp_reset_reason() == ESP_RST_BROWNOUT) ESP_LOGW(TAG, "previous reset was a BROWNOUT - check the 3.3 V supply");
    esp_log_level_set("i2c.master", ESP_LOG_NONE);   // probes for missing devices are expected

    esp_netif_init();
    esp_event_loop_create_default();
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) { nvs_flash_erase(); nvs_flash_init(); }
    for (int i = 0; i < HIST_SAMPLES; i++) hist_s[i] = -1;   // samples from before v7.0 have no smoke
    hist_load();
    owm_key_load();
    settings_load();

    // 1) I2C root bus -> mux -> expander (LCD reset + backlight live on the expander)
    board_i2c_init();
    board_mcp_init();
    board_scan(NULL, 0);
    board_io_start();
    board_set_mute(!cfg.buzzer_on);
    PLAY(TUNE_BOOT, false);                // startup tune (silent when muted)

    // 2) display
    gpio_config_t io = { .mode = GPIO_MODE_OUTPUT, .pin_bit_mask = (1ULL << LCD_CS) | (1ULL << LCD_DC) };
    gpio_config(&io); cs(1);
    spi_bus_config_t bus = { .sclk_io_num = LCD_SCLK, .mosi_io_num = LCD_MOSI, .miso_io_num = -1,
                             .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = H_RES * BUF_LINES * 2 + 64 };
    spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO);
    spi_device_interface_config_t dev = { .clock_speed_hz = LCD_SPI_HZ, .mode = 0, .spics_io_num = -1, .queue_size = 2 };
    spi_bus_add_device(SPI3_HOST, &dev, &spi);
    board_backlight(false);
    board_lcd_reset();
    init_reg();
    lcd_fill(0x0000);
    board_backlight(true);

    // 3) LVGL
    lv_init();
    const esp_timer_create_args_t targs = { .callback = &lv_tick_task, .name = "lv_tick" };
    esp_timer_handle_t th; esp_timer_create(&targs, &th); esp_timer_start_periodic(th, 1000);
    lv_disp_draw_buf_init(&draw_buf, buf1, buf2, H_RES * BUF_LINES);
    static lv_disp_drv_t ddrv; lv_disp_drv_init(&ddrv);
    ddrv.hor_res = H_RES; ddrv.ver_res = V_RES; ddrv.flush_cb = flush_cb; ddrv.draw_buf = &draw_buf;
    lv_disp_drv_register(&ddrv);

    // 4) touch (XPT2046 on the reused header pins)
    touch_init();
    gpio_config_t bt = { .mode = GPIO_MODE_INPUT, .pin_bit_mask = 1ULL << GPIO_NUM_0, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&bt);
    static lv_indev_drv_t idrv; lv_indev_drv_init(&idrv);
    idrv.type = LV_INDEV_TYPE_POINTER; idrv.read_cb = touch_cb;
    lv_indev_drv_register(&idrv);

    // 5) UI: home dashboard, 5 sensor pages, ethernet, switch, wi-fi, hub, settings, system
    ev_load();
    email_start();
    ui_build();                                  // knight splash, then the dashboard
    lock_init();                                 // face unlock: locks at power-up once a face is enrolled
    if (!tcal_saved) start_calibration();         // only when no calibration is stored (fresh flash / erased NVS)
    lv_timer_handler();

    // 6) sensors, network, services
    board_adc_init();
    xTaskCreatePinnedToCore(sensor_task, "sensor", 8192, NULL, 4, NULL, 1);
    wifi_start();
    eth_start();
    start_time_sync();
    start_webserver();
    mqtt_start();
    const esp_timer_create_args_t mta = { .callback = &mqtt_timer_cb, .name = "mqtt_pub" };
    esp_timer_handle_t mt; esp_timer_create(&mta, &mt); esp_timer_start_periodic(mt, 3000000);
    xTaskCreatePinnedToCore(weather_task, "weather", 6144, NULL, 3, NULL, 1);

    ESP_LOGI(TAG, "[BRINGUP] mux=%s mcp=%s touch=%s eth=%s internal_heap=%u psram=%u",
             board_mux_ok() ? "OK" : "FAIL", board_mcp_ok() ? "OK" : "FAIL", touch_ok ? "OK" : "wait",
             eth_state_str(), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_total_size(MALLOC_CAP_SPIRAM));

    int64_t lastui = 0, lastlog = 0;
    while (1) {
        lv_timer_handler();
        int64_t now = esp_timer_get_time() / 1000;
        if (settings_dirty) {                       // change came from the web page
            settings_dirty = false;
            apply_units();
            settings_ui_sync();
        }
        if (mqtt_restart) { mqtt_restart = false; mqtt_stop(); mqtt_start(); }
        if (web_cmd) {                              // requests from the web app
            int c = web_cmd; web_cmd = 0;
            if (c == 1) ev_clear_log();
            else if (c == 2) { vTaskDelay(pdMS_TO_TICKS(300)); esp_restart(); }
            else if (c == 3) wifi_try_connect(web_join_ssid, web_join_pass);
            else if (c == 4) start_calibration();
        }
        if (swipe_req) { int d = swipe_req; swipe_req = 0; ui_swipe(d); lv_disp_trig_activity(NULL); }
        if (cal_step >= 0) { static int64_t lc = 0; if (now - lc >= 20) { lc = now; cal_poll(); } }
        {   // hold the BOOT button 3 s: touch calibration (rescue if touch is ever badly off)
            static int64_t boot_t0 = 0;
            if (gpio_get_level(GPIO_NUM_0) == 0) {
                if (!boot_t0) boot_t0 = now;
                else if (now - boot_t0 > 3000 && cal_step < 0) { boot_t0 = now + 600000; start_calibration(); }
            } else boot_t0 = 0;
        }
        wifi_try_poll();
        wifi_picker_poll();
        // screen sleep: backlight off after inactivity, any touch (or an alarm) wakes it
        uint32_t idle = lv_disp_get_inactive_time(NULL);
        if (cfg.sleep_min && !screen_asleep && idle > (uint32_t)cfg.sleep_min * 60000u) { board_backlight(false); screen_asleep = true; }
        else if (screen_asleep && (idle < 1000 || !cfg.sleep_min)) { board_backlight(true); screen_asleep = false; }
        if (now - lastui > 500) { lastui = now; ui_refresh(); }
        static int64_t lastlock = 0;
        if (now - lastlock > 100) { lastlock = now; lock_tick(); }
        if (now - lastlog > 10000) {
            lastlog = now;
            ESP_LOGI(TAG, "[ALIVE] bme=%s(%s) T=%.1fF H=%.0f%% smoke=%s(%dmV) wifi=%s eth=%s touch=%s taps=%lu batt=%dmV heap=%lu",
                     bme_state_str(), bme_diag, s_valid ? C2F(s_temp) : 0.0f, s_valid ? s_hum : 0.0f,
                     smoke_state_str(), smoke_mv, wifi_conn ? wifi_ip : "connecting", eth_state_str(),
                     touch_ok ? "ok" : "--", (unsigned long)touch_count, batt_mv, (unsigned long)esp_get_free_heap_size());
        }
        vTaskDelay(pdMS_TO_TICKS(3));
    }
}
