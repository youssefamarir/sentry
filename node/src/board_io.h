// SENTRY board support: root I2C bus, TCA9548A mux, MCP23017 expander,
// BME688 discovery, buzzer/fan/LEDs, MQ-2 and battery ADC.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "driver/i2c_master.h"
#include "board.h"

// ---- root bus ----
esp_err_t board_i2c_init(void);                 // creates port 0 + mutex, finds mux
i2c_master_bus_handle_t board_root_bus(void);
void board_i2c_lock(void);
void board_i2c_unlock(void);
void board_i2c_recover(void);                   // re-assert mux mask after an error

// ---- TCA9548A ----
bool    board_mux_ok(void);
uint8_t board_mux_addr(void);
uint8_t board_mux_mask(void);
esp_err_t board_mux_set_mask(uint8_t mask);
// Open / close mux ch2 (camera SCCB) on top of the normal channels. Opening returns false (and closes
// it again) if the MCP23017 stops answering with ch2 open - a wiring fault on the camera's I2C lines.
bool board_cam_i2c(bool open);

// ---- MCP23017 ----
esp_err_t board_mcp_init(void);                 // safe defaults, verified
bool board_mcp_ok(void);
esp_err_t board_mcp_set_a(int bit, bool on);
esp_err_t board_mcp_set_b(int bit, bool on);
esp_err_t board_mcp_read_b(uint8_t *val);

// ---- helpers on the expander ----
void board_lcd_reset(void);
void board_backlight(bool on);
void board_touch_reset(void);
void board_fan(bool on);
void board_mq2_heater(bool on);
void board_leds(bool poe, bool usb, bool bat);
bool board_fan_state(void);

// ---- buzzer (non-blocking, handled by the io task) ----
void board_beep(int count, int on_ms, int off_ms);        // silent while muted
void board_beep_force(int count, int on_ms, int off_ms);  // test button: ignores mute
void board_set_mute(bool mute);
// Play a pattern: on/off durations in ms (on, off, on, off, ...). seq must be static.
void board_play(const uint16_t *seq, int n, bool force);

// ---- BME688 discovery ----
// Searches mux ch1 first, then every other channel, then the root bus.
// On success fills addr/channel (channel -1 = root) and leaves that channel enabled.
bool board_bme_locate(uint8_t *addr, int *channel, char *diag, size_t diag_len);

// ---- diagnostics ----
void board_scan(char *out, size_t len);        // full scan summary (logged too)
void board_status_text(char *out, size_t len); // one-liner for the system page

// ---- ADC ----
esp_err_t board_adc_init(void);
int  board_bat_mv(void);                        // battery voltage (mV), -1 if ADC failed
int  board_mq2_mv(void);                        // MQ-2 output at the sensor (mV), -1 if ADC failed

// ---- power-source status inputs (raw GPB3/4/5) ----
uint8_t board_power_status_raw(void);           // bit0=STATUS1 bit1=STATUS2 bit2=STATUS3, 0xFF unknown

// ---- background task (buzzer patterns, status LEDs) ----
void board_io_start(void);
