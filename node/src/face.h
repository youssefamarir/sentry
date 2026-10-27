// SENTRY face unlock: Espressif ESP-DL face detection (MSR+MNP) + face feature (MFN) on 320x240 stills.
// Up to FACE_SLOTS admins ("Admin 1".."Admin 3"), each with up to FACE_SAMPLES faceprints (512 numbers
// each, never photos) and their own backup PIN, kept in the "faces" flash partition.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FACE_SLOTS      3          // Admin 1, Admin 2, Admin 3
#define FACE_FEAT_MAX   512
#define FACE_SAMPLES    5          // stills saved per enrolment
#define FACE_MATCH_THR  0.50f      // similarity needed to unlock (ESP-DL's recommended threshold)
#define FACE_MIN_W      70         // face box width in pixels: closer than this is "move closer"

typedef struct {
    bool found;                    // a face was detected
    bool too_small;                // face found but too far away
    int box[4];                    // x1 y1 x2 y2
    float score;                   // detection score
    float sim;                     // best similarity to the enrolled faceprints (-1 = not compared)
    int who;                       // admin slot of that best match (-1 = none)
} face_result_t;

esp_err_t face_store_load(void);           // read the partition at boot (fast, no models). Converts a v8.5 store.
int  face_enrolled(void);                  // number of enrolled admins (0 = face lock off)
bool face_slot_used(int slot);
int  face_slot_count(int slot);            // faceprints saved for that admin
bool face_slot_pin(int slot);              // that admin has a PIN
const char *face_slot_name(int slot);      // "Admin 1" ...
bool face_pin_set(void);                   // at least one enrolled admin has a PIN
int  face_pin_check(const char *pin);      // slot whose PIN this is, or -1
bool face_pin_in_use(const char *pin, int except_slot);   // another admin already has this PIN
// Best match of one faceprint against the enrolled admins (except_slot skipped). Returns the slot or -1.
int  face_match(const float *feat, int except_slot, float *sim);

bool face_models_load(void);               // load both models (about 1 s), false if out of memory
void face_models_free(void);               // give the memory back after unlocking / enrolling

// One still (320x240 RGB565 big-endian, as the camera sends it):
//   detect the face, and if compare is true, work out its faceprint and compare it to the saved ones.
//   feat_out (FACE_FEAT_MAX floats) receives the faceprint when one was computed (may be NULL).
face_result_t face_process(const uint8_t *rgb565be, int w, int h, bool compare, float *feat_out);

// Save / change / delete. Flash writes: call from a task with its stack in internal RAM (the UI task).
esp_err_t face_save_slot(int slot, const float *feats, int n, const char *pin);   // pin NULL = keep its PIN
esp_err_t face_set_pin(int slot, const char *pin);
esp_err_t face_delete_slot(int slot);
esp_err_t face_clear(void);                // every admin
int  face_feat_len(void);

#ifdef __cplusplus
}
#endif
