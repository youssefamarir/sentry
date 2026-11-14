

#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "driver/i2c_master.h"
#include "board.h"


esp_err_t board_i2c_init(void);
i2c_master_bus_handle_t board_root_bus(void);
void board_i2c_lock(void);
void board_i2c_unlock(void);
void board_i2c_recover(void);


bool    board_mux_ok(void);
uint8_t board_mux_addr(void);
uint8_t board_mux_mask(void);
esp_err_t board_mux_set_mask(uint8_t mask);


bool board_cam_i2c(bool open);


esp_err_t board_mcp_init(void);
bool board_mcp_ok(void);
esp_err_t board_mcp_set_a(int bit, bool on);
esp_err_t board_mcp_set_b(int bit, bool on);
esp_err_t board_mcp_read_b(uint8_t *val);


void board_lcd_reset(void);
void board_backlight(bool on);
void board_touch_reset(void);
void board_fan(bool on);
void board_mq2_heater(bool on);
void board_leds(bool poe, bool usb, bool bat);
bool board_fan_state(void);


void board_beep(int count, int on_ms, int off_ms);
void board_beep_force(int count, int on_ms, int off_ms);
void board_set_mute(bool mute);

void board_play(const uint16_t *seq, int n, bool force);




bool board_bme_locate(uint8_t *addr, int *channel, char *diag, size_t diag_len);


void board_scan(char *out, size_t len);
void board_status_text(char *out, size_t len);


esp_err_t board_adc_init(void);
int  board_bat_mv(void);
int  board_mq2_mv(void);


uint8_t board_power_status_raw(void);


void board_io_start(void);
