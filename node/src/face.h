


#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FACE_SLOTS      3
#define FACE_FEAT_MAX   512
#define FACE_SAMPLES    5
#define FACE_MATCH_THR  0.50f
#define FACE_MIN_W      70

typedef struct {
    bool found;
    bool too_small;
    int box[4];
    float score;
    float sim;
    int who;
} face_result_t;

esp_err_t face_store_load(void);
int  face_enrolled(void);
bool face_slot_used(int slot);
int  face_slot_count(int slot);
bool face_slot_pin(int slot);
const char *face_slot_name(int slot);
bool face_pin_set(void);
int  face_pin_check(const char *pin);
bool face_pin_in_use(const char *pin, int except_slot);

int  face_match(const float *feat, int except_slot, float *sim);

bool face_models_load(void);
void face_models_free(void);




face_result_t face_process(const uint8_t *rgb565be, int w, int h, bool compare, float *feat_out);


esp_err_t face_save_slot(int slot, const float *feats, int n, const char *pin);
esp_err_t face_set_pin(int slot, const char *pin);
esp_err_t face_delete_slot(int slot);
esp_err_t face_clear(void);
int  face_feat_len(void);

#ifdef __cplusplus
}
#endif
