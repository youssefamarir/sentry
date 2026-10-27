// SENTRY board support. See board_io.h.
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "board_io.h"

static const char *TAG = "board";

static i2c_master_bus_handle_t s_bus;
static SemaphoreHandle_t s_mtx;
static i2c_master_dev_handle_t s_tca, s_mcp;
static bool s_mux_ok, s_mcp_ok;
static uint8_t s_mux_addr = 0;
static uint8_t s_mask = 0;          // mask we want enabled
static uint8_t s_olat_a = 0x05;     // TP_RST=1, LCD_RST=1, everything else off
static uint8_t s_olat_b = 0x01;     // CAM_PWDN=1 (camera off), MQ2 heater off
static uint8_t s_gpio_b = 0xFF;
static bool s_fan;

#define I2C_TO_MS 50

// MCP23017 registers (BANK=0)
#define MCP_IODIRA 0x00
#define MCP_IODIRB 0x01
#define MCP_GPPUA  0x0C
#define MCP_GPPUB  0x0D
#define MCP_GPIOA  0x12
#define MCP_GPIOB  0x13
#define MCP_OLATA  0x14
#define MCP_OLATB  0x15

// ================= bus + lock =================
void board_i2c_lock(void)   { if (s_mtx) xSemaphoreTakeRecursive(s_mtx, portMAX_DELAY); }
void board_i2c_unlock(void) { if (s_mtx) xSemaphoreGiveRecursive(s_mtx); }
i2c_master_bus_handle_t board_root_bus(void) { return s_bus; }
bool board_mux_ok(void) { return s_mux_ok; }
bool board_mcp_ok(void) { return s_mcp_ok; }
uint8_t board_mux_addr(void) { return s_mux_addr; }
uint8_t board_mux_mask(void) { return s_mask; }

static esp_err_t tca_write(uint8_t mask)
{
    if (!s_tca) return ESP_ERR_INVALID_STATE;
    return i2c_master_transmit(s_tca, &mask, 1, I2C_TO_MS);
}

esp_err_t board_mux_set_mask(uint8_t mask)
{
    board_i2c_lock();
    s_mask = mask;
    esp_err_t e = tca_write(mask);
    if (e != ESP_OK) { i2c_master_bus_reset(s_bus); e = tca_write(mask); }
    board_i2c_unlock();
    return e;
}

// Camera SCCB lives on mux ch2. It is only switched on for the moment the camera is being talked to,
// so a fault on that channel can never take the MCP23017 / BME688 (and with them the board) down.
bool board_cam_i2c(bool open)
{
    if (!s_mux_ok) return false;
    board_i2c_lock();
    bool ok = true;
    if (open) {
        tca_write(s_mask | (1 << TCA_CH_CAM));
        uint8_t reg = MCP_IODIRB, v = 0;               // is the rest of the bus still alive with ch2 open?
        if (s_mcp && (i2c_master_transmit_receive(s_mcp, &reg, 1, &v, 1, I2C_TO_MS) != ESP_OK || v != 0xFC)) {
            ok = false;
            ESP_LOGE(TAG, "opening mux ch2 (camera) breaks the I2C bus - closing it again");
            i2c_master_bus_reset(s_bus);
            tca_write(s_mask);
        }
    } else {
        tca_write(s_mask);
    }
    board_i2c_unlock();
    return ok;
}

void board_i2c_recover(void)
{
    board_i2c_lock();
    i2c_master_bus_reset(s_bus);
    if (s_mux_ok) tca_write(s_mask);
    board_i2c_unlock();
}

// Verify a TCA9548A by writing two patterns and reading them back.
static bool tca_verify(uint8_t addr)
{
    i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = I2C_ROOT_HZ };
    i2c_master_dev_handle_t d;
    if (i2c_master_bus_add_device(s_bus, &dc, &d) != ESP_OK) return false;
    bool ok = true;
    const uint8_t pat[2] = { 0x03, 0x00 };
    for (int i = 0; i < 2 && ok; i++) {
        uint8_t w = pat[i], r = 0xAA;
        if (i2c_master_transmit(d, &w, 1, I2C_TO_MS) != ESP_OK) ok = false;
        else if (i2c_master_receive(d, &r, 1, I2C_TO_MS) != ESP_OK) ok = false;
        else if (r != w) ok = false;
    }
    if (ok) { s_tca = d; s_mux_addr = addr; }
    else i2c_master_bus_rm_device(d);
    return ok;
}

esp_err_t board_i2c_init(void)
{
    if (!s_mtx) s_mtx = xSemaphoreCreateRecursiveMutex();
    i2c_master_bus_config_t bc = {
        .clk_source = I2C_CLK_SRC_DEFAULT, .i2c_port = I2C_ROOT_PORT,
        .scl_io_num = I2C_ROOT_SCL, .sda_io_num = I2C_ROOT_SDA,
        .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true,
    };
    esp_err_t e = i2c_new_master_bus(&bc, &s_bus);
    if (e != ESP_OK) { ESP_LOGE(TAG, "root I2C init failed: %s", esp_err_to_name(e)); return e; }
    i2c_master_bus_reset(s_bus);       // clocks out a slave left mid-transfer by an MCU reset
    ESP_LOGI(TAG, "root I2C port%d SDA=%d SCL=%d @%d Hz", I2C_ROOT_PORT, I2C_ROOT_SDA, I2C_ROOT_SCL, I2C_ROOT_HZ);

    board_i2c_lock();
    // Mux at 0x70..0x75 first: 0x76/0x77 are also BME addresses.
    // Up to 3 tries with a bus reset in between: a device left mid-transfer by a restart can hold SDA.
    for (int tries = 0; tries < 3 && !s_mux_ok; tries++) {
        if (tries) { ESP_LOGW(TAG, "mux not found - resetting the bus and trying again"); vTaskDelay(pdMS_TO_TICKS(50)); i2c_master_bus_reset(s_bus); }
        for (uint8_t a = TCA_ADDR_MIN; a <= TCA_ADDR_MAX && !s_mux_ok; a++) {
            if (i2c_master_probe(s_bus, a, 20) == ESP_OK && tca_verify(a)) s_mux_ok = true;
        }
    }
    if (s_mux_ok) {
        s_mask = (1 << TCA_CH_MCP) | (1 << TCA_CH_BME);
        tca_write(s_mask);
        ESP_LOGI(TAG, "TCA9548A mux OK at 0x%02X", s_mux_addr);
        if (s_mux_addr >= 0x76)
            ESP_LOGW(TAG, "mux address 0x%02X is also a BME688 address - BME must use the other one", s_mux_addr);
    } else {
        ESP_LOGE(TAG, "TCA9548A NOT FOUND at 0x70-0x77: check 3.3V, RESET pin 3 high, IO1/IO2 pull-ups");
    }
    board_i2c_unlock();
    return s_mux_ok ? ESP_OK : ESP_ERR_NOT_FOUND;
}

// ================= MCP23017 =================
static esp_err_t mcp_wr(uint8_t reg, uint8_t v)
{
    if (!s_mcp) return ESP_ERR_INVALID_STATE;
    uint8_t b[2] = { reg, v };
    board_i2c_lock();
    esp_err_t e = i2c_master_transmit(s_mcp, b, 2, I2C_TO_MS);
    if (e != ESP_OK) {                 // mux may have lost its mask - restore and retry once
        i2c_master_bus_reset(s_bus);
        tca_write(s_mask);
        e = i2c_master_transmit(s_mcp, b, 2, I2C_TO_MS);
    }
    board_i2c_unlock();
    return e;
}
static esp_err_t mcp_rd(uint8_t reg, uint8_t *v)
{
    if (!s_mcp) return ESP_ERR_INVALID_STATE;
    board_i2c_lock();
    esp_err_t e = i2c_master_transmit_receive(s_mcp, &reg, 1, v, 1, I2C_TO_MS);
    if (e != ESP_OK) {
        i2c_master_bus_reset(s_bus);
        tca_write(s_mask);
        e = i2c_master_transmit_receive(s_mcp, &reg, 1, v, 1, I2C_TO_MS);
    }
    board_i2c_unlock();
    return e;
}

esp_err_t board_mcp_init(void)
{
    if (!s_bus) return ESP_ERR_INVALID_STATE;
    if (!s_mcp) {
        i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = MCP_ADDR, .scl_speed_hz = I2C_ROOT_HZ };
        if (i2c_master_bus_add_device(s_bus, &dc, &s_mcp) != ESP_OK) return ESP_FAIL;
    }
    esp_err_t e = ESP_OK;
    e |= mcp_wr(MCP_OLATA, s_olat_a);   // latch values first so outputs come up in a safe state
    e |= mcp_wr(MCP_OLATB, s_olat_b);
    e |= mcp_wr(MCP_IODIRA, 0x00);      // all port A outputs
    e |= mcp_wr(MCP_IODIRB, 0xFC);      // GPB0, GPB1 outputs; GPB2..7 inputs
    e |= mcp_wr(MCP_GPPUB, 0xFC);       // pull-ups on inputs
    uint8_t ra = 0xFF, rb = 0x00;
    e |= mcp_rd(MCP_IODIRA, &ra);
    e |= mcp_rd(MCP_IODIRB, &rb);
    s_mcp_ok = (e == ESP_OK && ra == 0x00 && rb == 0xFC);
    if (s_mcp_ok) ESP_LOGI(TAG, "MCP23017 OK at 0x%02X (behind mux ch%d)", MCP_ADDR, TCA_CH_MCP);
    else ESP_LOGE(TAG, "MCP23017 init failed (err=%s IODIRA=0x%02X IODIRB=0x%02X): check mux ch0, RESET pin 18 high",
                  esp_err_to_name(e), ra, rb);
    return s_mcp_ok ? ESP_OK : ESP_FAIL;
}

esp_err_t board_mcp_set_a(int bit, bool on)
{
    board_i2c_lock();
    s_olat_a = on ? (s_olat_a | (1 << bit)) : (s_olat_a & ~(1 << bit));
    esp_err_t e = mcp_wr(MCP_OLATA, s_olat_a);
    board_i2c_unlock();
    return e;
}
esp_err_t board_mcp_set_b(int bit, bool on)
{
    board_i2c_lock();
    s_olat_b = on ? (s_olat_b | (1 << bit)) : (s_olat_b & ~(1 << bit));
    esp_err_t e = mcp_wr(MCP_OLATB, s_olat_b);
    board_i2c_unlock();
    return e;
}
esp_err_t board_mcp_read_b(uint8_t *val) { return mcp_rd(MCP_GPIOB, val); }

void board_lcd_reset(void)
{
    board_mcp_set_a(MCP_A_LCD_RST, 1); vTaskDelay(pdMS_TO_TICKS(20));
    board_mcp_set_a(MCP_A_LCD_RST, 0); vTaskDelay(pdMS_TO_TICKS(50));
    board_mcp_set_a(MCP_A_LCD_RST, 1); vTaskDelay(pdMS_TO_TICKS(150));
}
void board_backlight(bool on) { board_mcp_set_a(MCP_A_LCD_BL, on); }
void board_touch_reset(void)
{
    board_mcp_set_a(MCP_A_TP_RST, 0); vTaskDelay(pdMS_TO_TICKS(20));
    board_mcp_set_a(MCP_A_TP_RST, 1); vTaskDelay(pdMS_TO_TICKS(100));
}
void board_fan(bool on) { if (on != s_fan) { s_fan = on; board_mcp_set_a(MCP_A_FAN, on); } }
bool board_fan_state(void) { return s_fan; }
void board_mq2_heater(bool on) { board_mcp_set_b(MCP_B_MQ2_HEAT, on); }
void board_leds(bool poe, bool usb, bool bat)
{
    board_i2c_lock();
    uint8_t v = s_olat_a & ~((1 << MCP_A_LED_POE) | (1 << MCP_A_LED_USB) | (1 << MCP_A_LED_BAT));
    if (poe) v |= 1 << MCP_A_LED_POE;
    if (usb) v |= 1 << MCP_A_LED_USB;
    if (bat) v |= 1 << MCP_A_LED_BAT;
    if (v != s_olat_a) { s_olat_a = v; mcp_wr(MCP_OLATA, s_olat_a); }
    board_i2c_unlock();
}

// ================= BME688 discovery =================
static bool bme_check(uint8_t addr)
{
    if (s_mux_ok && addr == s_mux_addr) return false;
    if (i2c_master_probe(s_bus, addr, 20) != ESP_OK) return false;
    i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = I2C_ROOT_HZ };
    i2c_master_dev_handle_t d;
    if (i2c_master_bus_add_device(s_bus, &dc, &d) != ESP_OK) return false;
    uint8_t reg = 0xD0, id = 0;
    esp_err_t e = i2c_master_transmit_receive(d, &reg, 1, &id, 1, I2C_TO_MS);
    i2c_master_bus_rm_device(d);
    if (e == ESP_OK && id != BME_CHIP_ID)
        ESP_LOGW(TAG, "device at 0x%02X answered but chip ID=0x%02X (BME68x is 0x61)", addr, id);
    return e == ESP_OK && id == BME_CHIP_ID;
}

bool board_bme_locate(uint8_t *addr, int *channel, char *diag, size_t diag_len)
{
    if (diag && diag_len) diag[0] = 0;
    if (!s_bus) { if (diag) snprintf(diag, diag_len, "I2C bus down"); return false; }
    const uint8_t cand[2] = { BME_ADDR_PRIMARY, BME_ADDR_SECOND };
    const uint8_t base = s_mux_ok ? (1 << TCA_CH_MCP) : 0;
    bool found = false;

    board_i2c_lock();
    // order: ch1 (designed), other channels, then root/mux-off
    int order[9] = { TCA_CH_BME, 0, 2, 3, 4, 5, 6, 7, -1 };
    int n = s_mux_ok ? 9 : 1;
    if (!s_mux_ok) order[0] = -1;
    for (int i = 0; i < n && !found; i++) {
        int ch = order[i];
        if (s_mux_ok) tca_write(ch < 0 ? base : (base | (1 << ch)));
        for (int k = 0; k < 2 && !found; k++) {
            if (bme_check(cand[k])) {
                found = true;
                *addr = cand[k];
                *channel = ch;
                s_mask = (ch < 0) ? base : (base | (1 << ch));
            }
        }
    }
    if (!found && s_mux_ok) s_mask = base | (1 << TCA_CH_BME);
    if (s_mux_ok) tca_write(s_mask);
    board_i2c_unlock();

    if (found) {
        if (diag) {
            if (*channel < 0) snprintf(diag, diag_len, "OK root 0x%02X", *addr);
            else snprintf(diag, diag_len, "OK ch%d 0x%02X", *channel, *addr);
        }
        if (*channel != TCA_CH_BME)
            ESP_LOGW(TAG, "BME688 found on %s%d, not on ch1 as designed - using it there",
                     *channel < 0 ? "root bus" : "mux ch", *channel < 0 ? 0 : *channel);
        else ESP_LOGI(TAG, "BME688 found on mux ch1 at 0x%02X", *addr);
    } else {
        if (!s_mux_ok) snprintf(diag, diag_len, "Mux missing");
        else if (s_mux_addr >= 0x76) snprintf(diag, diag_len, "Mux@0x%02X clash", s_mux_addr);
        else snprintf(diag, diag_len, "No ACK ch1");
        ESP_LOGW(TAG, "BME688 not found on any mux channel or the root bus (0x76/0x77). "
                      "Check: header pin order vs breakout, CS pin not pulled low, 3.3V on VIN");
    }
    return found;
}

// ================= scan =================
void board_scan(char *out, size_t len)
{
    size_t o = 0;
    if (out && len) out[0] = 0;
    if (!s_bus) return;
    board_i2c_lock();
    uint8_t saved = s_mask;
    int chs = s_mux_ok ? 8 : 0;
    for (int ch = -1; ch < chs; ch++) {
        if (s_mux_ok) tca_write(ch < 0 ? 0 : (1 << ch));
        char line[96]; int l = snprintf(line, sizeof(line), "%s%d:", ch < 0 ? "root" : "ch", ch < 0 ? 0 : ch);
        int hits = 0;
        for (uint8_t a = 0x08; a < 0x78; a++) {
            if (s_mux_ok && a == s_mux_addr) continue;
            if (i2c_master_probe(s_bus, a, 10) == ESP_OK) {
                hits++;
                if (l < (int)sizeof(line) - 6) l += snprintf(line + l, sizeof(line) - l, " %02X", a);
            }
        }
        if (!hits) snprintf(line + l, sizeof(line) - l, " -");
        ESP_LOGI(TAG, "scan %s", line);
        if (out && o < len) o += snprintf(out + o, len - o, "%s\n", line);
    }
    if (s_mux_ok) { s_mask = saved; tca_write(saved); }
    board_i2c_unlock();
}

void board_status_text(char *out, size_t len)
{
    if (s_mux_ok) snprintf(out, len, "Mux 0x%02X OK  MCP %s", s_mux_addr, s_mcp_ok ? "OK" : "FAIL");
    else snprintf(out, len, "Mux FAIL  MCP %s", s_mcp_ok ? "OK" : "FAIL");
}

// ================= ADC =================
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static adc_channel_t s_ch_bat, s_ch_mq2;
static bool s_adc_ok;

esp_err_t board_adc_init(void)
{
    adc_unit_t u1, u2;
    if (adc_oneshot_io_to_channel(ADC_BAT_GPIO, &u1, &s_ch_bat) != ESP_OK ||
        adc_oneshot_io_to_channel(ADC_MQ2_GPIO, &u2, &s_ch_mq2) != ESP_OK || u1 != ADC_UNIT_1 || u2 != ADC_UNIT_1) {
        ESP_LOGE(TAG, "ADC pin mapping failed");
        return ESP_FAIL;
    }
    adc_oneshot_unit_init_cfg_t ucfg = { .unit_id = ADC_UNIT_1 };
    if (adc_oneshot_new_unit(&ucfg, &s_adc) != ESP_OK) return ESP_FAIL;
    adc_oneshot_chan_cfg_t ccfg = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    adc_oneshot_config_channel(s_adc, s_ch_bat, &ccfg);
    adc_oneshot_config_channel(s_adc, s_ch_mq2, &ccfg);
    adc_cali_curve_fitting_config_t cc = { .unit_id = ADC_UNIT_1, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    if (adc_cali_create_scheme_curve_fitting(&cc, &s_cali) != ESP_OK) s_cali = NULL;
    s_adc_ok = true;
    ESP_LOGI(TAG, "ADC ready (battery GPIO%d, MQ-2 GPIO%d, calibration %s)", ADC_BAT_GPIO, ADC_MQ2_GPIO, s_cali ? "on" : "off");
    return ESP_OK;
}

static int adc_mv(adc_channel_t ch)
{
    if (!s_adc_ok) return -1;
    int sum = 0, n = 0;
    for (int i = 0; i < 16; i++) {
        int raw;
        if (adc_oneshot_read(s_adc, ch, &raw) != ESP_OK) continue;
        int mv;
        if (s_cali && adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) sum += mv;
        else sum += raw * 3100 / 4095;
        n++;
    }
    return n ? sum / n : -1;
}
int board_bat_mv(void) { int v = adc_mv(s_ch_bat); return v < 0 ? -1 : (int)(v * BAT_DIV_RATIO); }
int board_mq2_mv(void) { int v = adc_mv(s_ch_mq2); return v < 0 ? -1 : (int)(v * MQ2_DIV_RATIO); }

// ================= io task: buzzer patterns + power LEDs =================
typedef struct { int count, on_ms, off_ms; const uint16_t *seq; int n; } beep_t;
static QueueHandle_t s_beepq;

static volatile bool s_mute;
void board_set_mute(bool mute) { s_mute = mute; }
void board_beep_force(int count, int on_ms, int off_ms)
{
    if (!s_beepq) return;
    beep_t b = { count, on_ms, off_ms, NULL, 0 };
    xQueueSend(s_beepq, &b, 0);
}
void board_play(const uint16_t *seq, int n, bool force)
{
    if (!s_beepq || (s_mute && !force)) return;
    beep_t b = { 0, 0, 0, seq, n };
    xQueueSend(s_beepq, &b, 0);
}
void board_beep(int count, int on_ms, int off_ms)
{
    if (!s_beepq || s_mute) return;
    beep_t b = { count, on_ms, off_ms, NULL, 0 };
    xQueueSend(s_beepq, &b, 0);
}

static void buzzer_on_for(int ms)
{
#if BUZZER_SELF_DRIVE
    board_mcp_set_a(MCP_A_BUZZER, 1);
    vTaskDelay(pdMS_TO_TICKS(ms));
    board_mcp_set_a(MCP_A_BUZZER, 0);
#else
    // passive transducer: toggle the gate as fast as I2C allows (~1 kHz)
    int64_t end = esp_timer_get_time() + (int64_t)ms * 1000;
    bool lvl = false;
    while (esp_timer_get_time() < end) { lvl = !lvl; board_mcp_set_a(MCP_A_BUZZER, lvl); esp_rom_delay_us(150); }
    board_mcp_set_a(MCP_A_BUZZER, 0);
#endif
}

uint8_t board_power_status_raw(void)
{
    if (!s_mcp_ok) return 0xFF;
    uint8_t b = s_gpio_b;
    return (((b >> MCP_B_STATUS1) & 1) << 0) | (((b >> MCP_B_STATUS2) & 1) << 1) | (((b >> MCP_B_STATUS3) & 1) << 2);
}

static void io_task(void *arg)
{
    (void)arg;
    uint8_t last = 0xFE;
    while (1) {
        beep_t b;
        if (xQueueReceive(s_beepq, &b, pdMS_TO_TICKS(300)) == pdTRUE) {
            if (b.seq) {
                for (int i = 0; i < b.n; i++) {
                    if ((i & 1) == 0) buzzer_on_for(b.seq[i]);
                    else vTaskDelay(pdMS_TO_TICKS(b.seq[i]));
                }
                continue;
            }
            for (int i = 0; i < b.count; i++) {
                buzzer_on_for(b.on_ms);
                if (i + 1 < b.count) vTaskDelay(pdMS_TO_TICKS(b.off_ms));
            }
            continue;
        }
        if (!s_mcp_ok) continue;
        uint8_t v;
        if (board_mcp_read_b(&v) == ESP_OK) {
            s_gpio_b = v;
            uint8_t st = board_power_status_raw();
            if (POWER_STATUS_ACTIVE_LOW) st = (~st) & 0x07;
            board_leds(st & 1, (st >> 1) & 1, (st >> 2) & 1);
            if (st != last) {
                ESP_LOGI(TAG, "power status inputs: STATUS1=%d STATUS2=%d STATUS3=%d (GPIOB=0x%02X)",
                         st & 1, (st >> 1) & 1, (st >> 2) & 1, v);
                last = st;
            }
        }
    }
}

void board_io_start(void)
{
    if (!s_beepq) s_beepq = xQueueCreate(8, sizeof(beep_t));
    xTaskCreatePinnedToCore(io_task, "board_io", 4096, NULL, 3, NULL, 1);
}
