

#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

typedef enum { CAM_OFF = 0, CAM_STARTING, CAM_OK, CAM_FAILED } cam_state_t;

void        camera_start_async(void);
void        camera_retry(void);
void        camera_stop(void);

esp_err_t   camera_snapshot(uint8_t *dst);
cam_state_t camera_state(void);
const char *camera_state_str(void);
const char *camera_detail(void);
uint32_t    camera_frames(void);
float       camera_fps(void);


esp_err_t   camera_jpeg(uint8_t **out, size_t *out_len, int quality);



void        camera_preview(bool on);
const uint8_t *camera_preview_buf(void);
uint32_t    camera_preview_seq(void);
#define CAM_W 320
#define CAM_H 240


void camera_set_mirror(bool on);
void camera_set_flip(bool on);
bool camera_mirror(void);
bool camera_flip(void);
