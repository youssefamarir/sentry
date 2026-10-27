// SENTRY camera bring-up: Adafruit OV5640 breakout on the DVP pins of the ESP32-S3.
//
// Safety first (lesson from v8.1/8.2): the camera's SCCB (I2C) is on TCA9548A ch2. That channel is
// opened ONLY while the camera is being configured and closed straight after, and opening it is
// refused if the MCP23017 stops answering with it open. So a fault on the camera's I2C lines can no
// longer take the mux / expander / BME688 down. The camera also starts only when asked for
// (Tools > Camera on the screen, Start on the web page), never by itself at boot.
//
// Power-down is MCP23017 GPB0 (high = off). Frames are 320x240 RGB565 in PSRAM.
#include "camera.h"
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include "esp_camera.h"
#include "img_converters.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "driver/ledc.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "board_io.h"

static const char *TAG = "cam";
static volatile cam_state_t s_state = CAM_OFF;
EXT_RAM_BSS_ATTR static char s_detail[320];
EXT_RAM_BSS_ATTR static char s_log[160];
static SemaphoreHandle_t s_mtx;                 // one user of the frame buffers at a time
static volatile uint32_t s_frames = 0, s_seq = 0;
static volatile float s_fps = 0;
static volatile bool s_preview = false;
static uint8_t *s_prev = NULL;                  // CAM_W x CAM_H RGB565 in PSRAM
static bool s_mirror = false, s_flip = false;
static bool s_psram_dma = true;
static volatile bool s_running = false;         // start task alive
static bool s_diag_clk = false;                 // our own test clock on XCLK is running
static bool s_shutdown_reg = false;
static volatile bool s_stop = false;            // ask cam_task to switch the camera off

static void cam_power(bool on) { board_mcp_set_b(MCP_B_CAM_PWDN, !on); }   // PWDN is active high
static void cam_shutdown(void) { board_cam_i2c(false); cam_power(false); }  // before a restart

// ---- capture the camera driver's log lines during init, so the reason shows on the screen ----
static vprintf_like_t s_old_vprintf;
static int cam_vprintf(const char *fmt, va_list ap)
{
    va_list cp; va_copy(cp, ap);
    char line[160];
    vsnprintf(line, sizeof(line), fmt, cp);
    va_end(cp);
    if (strstr(line, "PID") || strstr(line, "Detected") || strstr(line, "SCCB") || strstr(line, "sccb") ||
        strstr(line, "not supported") || strstr(line, "probe failed") || strstr(line, "failed with")) {
        char *m = strstr(line, ": ");               // drop the "E (1234) camera" prefix
        const char *t = m ? m + 2 : line;
        size_t l = strlen(s_log);
        if (l < sizeof(s_log) - 4) snprintf(s_log + l, sizeof(s_log) - l, "%s%.*s", l ? " | " : "", (int)strcspn(t, "\r\n"), t);
    }
    return s_old_vprintf ? s_old_vprintf(fmt, ap) : vprintf(fmt, ap);
}

// ---- our own 20 MHz test clock on XCLK (LEDC), for the diagnosis after a failed start ----
static void diag_clock(bool on)
{
    if (on && !s_diag_clk) {
        ledc_timer_config_t t = { .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_1_BIT,
                                  .timer_num = LEDC_TIMER_1, .freq_hz = 20000000, .clk_cfg = LEDC_AUTO_CLK };
        ledc_channel_config_t ch = { .gpio_num = CAM_PIN_XCLK, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_1,
                                     .timer_sel = LEDC_TIMER_1, .duty = 1, .hpoint = 0 };
        if (ledc_timer_config(&t) == ESP_OK && ledc_channel_config(&ch) == ESP_OK) s_diag_clk = true;
    } else if (!on && s_diag_clk) {
        ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, 0);
        gpio_reset_pin(CAM_PIN_XCLK);
        s_diag_clk = false;
    }
}

// After a failed start: run a test clock, open ch2 safely, and ask the camera directly.
static void cam_diagnose(const char *why)
{
    diag_clock(true);
    vTaskDelay(pdMS_TO_TICKS(60));
    i2c_master_bus_handle_t bus = board_root_bus();
    bool ack = false, rd = false; uint16_t pid = 0;
    char others[40] = ""; int no = 0;
    board_i2c_lock();
    bool open = board_cam_i2c(true);
    if (open) {
        // anything new on the bus now is on ch2 (MCP 20 and BME 76/77 live on ch0 / ch1)
        for (uint8_t a = 0x08; a < 0x70; a++) {
            if (a == 0x20) continue;
            if (i2c_master_probe(bus, a, 20) == ESP_OK) {
                if (a == 0x3C) ack = true;
                else if (no < 6) { size_t l = strlen(others); snprintf(others + l, sizeof(others) - l, " %02X", a); no++; }
            }
        }
        if (ack) {
            i2c_master_dev_handle_t d = NULL;
            i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x3C, .scl_speed_hz = 100000 };
            if (i2c_master_bus_add_device(bus, &dc, &d) == ESP_OK) {
                uint8_t r1[2] = { 0x30, 0x0A }, r2[2] = { 0x30, 0x0B }, h = 0, l = 0;
                rd = i2c_master_transmit_receive(d, r1, 2, &h, 1, 50) == ESP_OK && i2c_master_transmit_receive(d, r2, 2, &l, 1, 50) == ESP_OK;
                pid = (uint16_t)((h << 8) | l);
                i2c_master_bus_rm_device(d);
            }
        }
        board_cam_i2c(false);
    }
    board_i2c_unlock();
    diag_clock(false);
    if (!open)
        snprintf(s_detail, sizeof(s_detail), "Switching on the camera's I2C channel (mux ch2) makes the whole I2C bus stop - so it was closed again. "
                 "Check SD2/SC2 for a short to GND, the camera's 3V and G pins, and its SDA/SCL wiring.");
    else if (!ack && !no)
        snprintf(s_detail, sizeof(s_detail), "Nothing answers on mux ch2. Check camera SDA/SCL to SD2/SC2, pull-up resistors on ch2, 3V + G, PD low, XCLK (IO18). [%s]", why);
    else if (!ack)
        snprintf(s_detail, sizeof(s_detail), "Found device(s) at%s but no OV5640 at 3C - SDA/SCL swapped or another chip? [%s]", others, why);
    else if (!rd)
        snprintf(s_detail, sizeof(s_detail), "3C answers but its ID register cannot be read - weak pull-ups or noisy SDA/SCL. [%s]", why);
    else if (pid != OV5640_PID)
        snprintf(s_detail, sizeof(s_detail), "3C answers, chip ID reads %04X (OV5640 = 5640) - check XCLK on IO18 and the ribbon. [%s]", pid, why);
    else
        snprintf(s_detail, sizeof(s_detail), "OV5640 found (ID 5640) with the test clock, but the driver start failed: %s", why);
    ESP_LOGE(TAG, "diagnosis: %s", s_detail);
}

static esp_err_t cam_init_once(bool psram_dma)
{
    camera_config_t c;
    memset(&c, 0, sizeof(c));
    c.pin_pwdn = -1;                  // on the MCP23017, handled above
    c.pin_reset = -1;                 // RT is pulled up on the breakout
    c.pin_xclk = CAM_PIN_XCLK;
    c.pin_sccb_sda = -1;              // use the board's existing I2C bus ...
    c.pin_sccb_scl = -1;
    c.sccb_i2c_port = I2C_ROOT_PORT;  // ... port 0, with mux ch2 opened just for this
    c.pin_d0 = CAM_PIN_D2; c.pin_d1 = CAM_PIN_D3; c.pin_d2 = CAM_PIN_D4; c.pin_d3 = CAM_PIN_D5;
    c.pin_d4 = CAM_PIN_D6; c.pin_d5 = CAM_PIN_D7; c.pin_d6 = CAM_PIN_D8; c.pin_d7 = CAM_PIN_D9;
    c.pin_vsync = CAM_PIN_VSYNC;
    c.pin_href = CAM_PIN_HREF;
    c.pin_pclk = CAM_PIN_PCLK;
    c.xclk_freq_hz = 20000000;
    c.ledc_timer = LEDC_TIMER_0;
    c.ledc_channel = LEDC_CHANNEL_0;
    c.pixel_format = PIXFORMAT_RGB565;  // raw pixels: direct to the LCD now, face detection later
    c.frame_size = FRAMESIZE_QVGA;      // 320 x 240
    c.jpeg_quality = 12;
    c.fb_count = 2;
    c.fb_location = CAMERA_FB_IN_PSRAM;
    c.grab_mode = CAMERA_GRAB_LATEST;
    esp_camera_set_psram_mode(psram_dma);   // DMA straight into PSRAM: no 32 KB internal buffer
    board_i2c_lock();                       // nothing else uses the bus while ch2 is open
    esp_err_t e;
    if (!board_cam_i2c(true)) e = ESP_ERR_INVALID_STATE;
    else { e = esp_camera_init(&c); board_cam_i2c(false); }
    board_i2c_unlock();
    return e;
}

static void cam_fail(const char *why, bool diagnose)
{
    esp_camera_deinit();
    if (diagnose) { snprintf(s_detail, sizeof(s_detail), "checking the camera's I2C..."); cam_diagnose(why); }
    else snprintf(s_detail, sizeof(s_detail), "%s", why);
    cam_power(false);
    s_state = CAM_FAILED;
    s_running = false;
}

static void cam_task(void *arg)
{
    (void)arg;
    s_state = CAM_STARTING;
    if (!board_mux_ok() || !board_mcp_ok()) {
        cam_fail("The I2C mux or the MCP23017 is not working (see System page). Unplug the board for 10 s, then try again.", false);
        vTaskDelete(NULL); return;
    }
    snprintf(s_detail, sizeof(s_detail), "powering up");
    diag_clock(false);
    esp_camera_deinit();
    cam_power(false); vTaskDelay(pdMS_TO_TICKS(20));   // clean power-up
    cam_power(true);
    vTaskDelay(pdMS_TO_TICKS(100));
    if (!s_shutdown_reg) { esp_register_shutdown_handler(cam_shutdown); s_shutdown_reg = true; }
    s_log[0] = 0;
    s_old_vprintf = esp_log_set_vprintf(cam_vprintf);
    s_psram_dma = true;
    esp_err_t e = cam_init_once(true);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE && e != ESP_ERR_NOT_SUPPORTED) {   // memory trouble: small internal DMA
        ESP_LOGW(TAG, "init with PSRAM DMA failed (%s) - retrying with internal DMA", esp_err_to_name(e));
        esp_camera_deinit();
        vTaskDelay(pdMS_TO_TICKS(100));
        s_psram_dma = false;
        e = cam_init_once(false);
    }
    esp_log_set_vprintf(s_old_vprintf ? s_old_vprintf : vprintf);
    if (e == ESP_ERR_INVALID_STATE) {
        cam_fail("Switching on the camera's I2C channel (mux ch2) makes the whole I2C bus stop - so it was closed again. "
                 "Check SD2/SC2 for a short to GND, the camera's 3V and G pins, and its SDA/SCL wiring.", false);
        vTaskDelete(NULL); return;
    }
    if (e != ESP_OK) {
        char why[200];
        snprintf(why, sizeof(why), "%s%s%s", esp_err_to_name(e), s_log[0] ? ": " : "", s_log);
        ESP_LOGE(TAG, "camera start failed: %s", why);
        cam_fail(why, true);
        vTaskDelete(NULL); return;
    }
    sensor_t *s = esp_camera_sensor_get();
    board_i2c_lock();
    if (s && board_cam_i2c(true)) { s->set_hmirror(s, s_mirror); s->set_vflip(s, s_flip); board_cam_i2c(false); }
    board_i2c_unlock();
    // prove the data lines (D2-D9, PCLK, VSYNC, HREF) work: a full frame has to arrive
    camera_fb_t *fb = NULL;
    for (int i = 0; i < 3 && !fb; i++) fb = esp_camera_fb_get();
    if (!fb || fb->len < CAM_W * CAM_H * 2) {
        if (fb) esp_camera_fb_return(fb);
        char why[160];
        snprintf(why, sizeof(why), "Camera OV%04X answers on I2C but sends no picture - check D2-D9, PCLK (IO21), VSYNC (IO17), HREF (IO16).",
                 s ? s->id.PID : 0);
        cam_fail(why, false);
        vTaskDelete(NULL); return;
    }
    esp_camera_fb_return(fb);
    s_frames++;
    snprintf(s_detail, sizeof(s_detail), "OV%04X%s  320x240  %s DMA", s ? s->id.PID : 0,
             s && s->id.PID != OV5640_PID ? " (not an OV5640?)" : "", s_psram_dma ? "PSRAM" : "internal");
    s_state = CAM_OK;
    ESP_LOGI(TAG, "camera ready: %s", s_detail);

    int64_t last = 0;
    while (1) {
        if (s_stop) {                                // switch off: frees the frame buffers, camera powered down
            xSemaphoreTake(s_mtx, portMAX_DELAY);
            esp_camera_deinit();
            cam_power(false);
            s_state = CAM_OFF; s_preview = false; s_fps = 0;
            xSemaphoreGive(s_mtx);
            s_stop = false; s_running = false;
            ESP_LOGI(TAG, "camera switched off");
            vTaskDelete(NULL); return;
        }
        if (!s_preview) { vTaskDelay(pdMS_TO_TICKS(100)); last = 0; continue; }
        xSemaphoreTake(s_mtx, portMAX_DELAY);
        fb = esp_camera_fb_get();
        if (fb) {
            if (fb->len >= CAM_W * CAM_H * 2 && s_prev) memcpy(s_prev, fb->buf, CAM_W * CAM_H * 2);
            esp_camera_fb_return(fb);
            s_frames++; s_seq++;
            int64_t now = esp_timer_get_time();
            if (last) { float f = 1e6f / (float)(now - last); s_fps = s_fps ? s_fps * 0.8f + f * 0.2f : f; }
            last = now;
        }
        xSemaphoreGive(s_mtx);
        vTaskDelay(pdMS_TO_TICKS(40));          // ~10-15 fps is plenty for the screen
    }
}

static void cam_spawn(void)
{
    s_running = true;
    // stack in PSRAM (this task never writes flash), so the camera costs almost no internal RAM
    if (xTaskCreatePinnedToCoreWithCaps(cam_task, "camera", 4096, NULL, 3, NULL, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
        xTaskCreatePinnedToCore(cam_task, "camera", 4096, NULL, 3, NULL, 0);
}
void camera_start_async(void)                   // starts the camera if it is not running yet
{
    if (!s_mtx) {
        s_mtx = xSemaphoreCreateMutex();
        s_prev = heap_caps_calloc(1, CAM_W * CAM_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    for (int i = 0; i < 40 && s_stop && s_running; i++) vTaskDelay(pdMS_TO_TICKS(50));   // a switch-off is finishing
    if (s_running || s_state == CAM_OK) return;
    cam_spawn();
}
void camera_retry(void) { if (s_state != CAM_OK) camera_start_async(); }
void camera_stop(void) { if (s_state == CAM_OK && s_running) s_stop = true; }

esp_err_t camera_snapshot(uint8_t *dst)
{
    if (s_state != CAM_OK || s_stop || !dst) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    camera_fb_t *fb = esp_camera_fb_get();
    if (fb) { esp_camera_fb_return(fb); fb = esp_camera_fb_get(); }   // drop the queued one: a fresh still
    esp_err_t e = ESP_FAIL;
    if (fb) {
        if (fb->len >= CAM_W * CAM_H * 2) { memcpy(dst, fb->buf, CAM_W * CAM_H * 2); e = ESP_OK; }
        esp_camera_fb_return(fb);
        s_frames++;
    }
    xSemaphoreGive(s_mtx);
    return e;
}

cam_state_t camera_state(void) { return s_state; }
const char *camera_state_str(void)
{
    switch (s_state) {
    case CAM_STARTING: return "starting";
    case CAM_OK: return "ok";
    case CAM_FAILED: return "failed";
    default: return "off";
    }
}
const char *camera_detail(void)
{
    if (s_state == CAM_OFF) return "off - starts when you open Tools > Camera or press Start on the web page";
    return s_detail[0] ? s_detail : "starting";
}
uint32_t camera_frames(void) { return s_frames; }
float camera_fps(void) { return s_preview ? s_fps : 0; }

esp_err_t camera_jpeg(uint8_t **out, size_t *out_len, int quality)
{
    if (s_state != CAM_OK) return ESP_ERR_INVALID_STATE;
    if (quality < 10) quality = 10;
    if (quality > 95) quality = 95;
    xSemaphoreTake(s_mtx, portMAX_DELAY);
    camera_fb_t *fb = esp_camera_fb_get();
    esp_err_t e = ESP_FAIL;
    if (fb) {
        if (frame2jpg(fb, (uint8_t)quality, out, out_len)) e = ESP_OK;
        esp_camera_fb_return(fb);
        s_frames++;
    }
    xSemaphoreGive(s_mtx);
    return e;
}

void camera_preview(bool on) { s_preview = on; if (!on) s_fps = 0; }
const uint8_t *camera_preview_buf(void) { return s_prev; }
uint32_t camera_preview_seq(void) { return s_seq; }

static void cam_sccb(bool mirror_v, bool set_mirror, bool flip_v, bool set_flip)
{
    sensor_t *s = s_state == CAM_OK ? esp_camera_sensor_get() : NULL;
    if (!s) return;
    board_i2c_lock();
    if (board_cam_i2c(true)) {
        if (set_mirror) s->set_hmirror(s, mirror_v);
        if (set_flip) s->set_vflip(s, flip_v);
        board_cam_i2c(false);
    }
    board_i2c_unlock();
}
void camera_set_mirror(bool on) { s_mirror = on; cam_sccb(on, true, false, false); }
void camera_set_flip(bool on) { s_flip = on; cam_sccb(false, false, on, true); }
bool camera_mirror(void) { return s_mirror; }
bool camera_flip(void) { return s_flip; }
