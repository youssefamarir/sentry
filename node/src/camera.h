// SENTRY camera (Adafruit OV5640 breakout) - bring-up and test.
// Pins: SD2_Pin_Out (DVP on the ESP32-S3, SCCB on TCA9548A ch2, power-down on MCP23017 GPB0).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

typedef enum { CAM_OFF = 0, CAM_STARTING, CAM_OK, CAM_FAILED } cam_state_t;

void        camera_start_async(void);          // powers the OV5640 and starts it in the background
void        camera_retry(void);                // after a failure: power-cycle and try again
void        camera_stop(void);                 // switch the camera off again (after unlocking)
// One still: copies the newest 320x240 RGB565 (big-endian) frame into dst (CAM_W*CAM_H*2 bytes).
esp_err_t   camera_snapshot(uint8_t *dst);
cam_state_t camera_state(void);
const char *camera_state_str(void);            // "starting", "ok", "not found", ...
const char *camera_detail(void);               // sensor / error detail for the status pages
uint32_t    camera_frames(void);               // frames grabbed since boot
float       camera_fps(void);                  // measured while the preview / web view is running

// JPEG snapshot for the web page (caller frees *out with free()). quality 10-95.
esp_err_t   camera_jpeg(uint8_t **out, size_t *out_len, int quality);

// Live preview for the screen: a 320x240 RGB565 buffer (byte order as the LCD wants it) that the
// camera task refreshes while preview is on. camera_preview_seq() changes when a new frame landed.
void        camera_preview(bool on);
const uint8_t *camera_preview_buf(void);
uint32_t    camera_preview_seq(void);
#define CAM_W 320
#define CAM_H 240

// Orientation (not saved yet - for testing which way the module is mounted)
void camera_set_mirror(bool on);
void camera_set_flip(bool on);
bool camera_mirror(void);
bool camera_flip(void);
