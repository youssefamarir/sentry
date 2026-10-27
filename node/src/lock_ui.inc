// ================= FACE UNLOCK (lock screen, enrolment, backup PIN) =================
// Included from main.c after ui_v6.inc. Still photos only: the worker takes one 320x240 picture about
// twice a second, looks for a face, and (lock screen) compares it with the enrolled faceprints.
// When nobody needs it, the camera is switched off and the models are freed.
#include "face.h"

typedef enum { FJ_NONE = 0, FJ_SCAN, FJ_ENROLL, FJ_TEST } fjob_t;
static volatile fjob_t fw_job = FJ_NONE;
static volatile bool g_locked = false;
static volatile bool fw_unlock = false;         // worker -> UI: face matched
static volatile int  fw_unlock_who = -1;        // ... and whose face it was
static int g_unlock_who = -1;                   // who unlocked last (shown on the web page)
static int64_t g_unlock_ms = 0;
static volatile bool fw_enroll_done = false;    // worker -> UI: all samples collected
static volatile int  fw_enroll_n = 0;
static volatile uint32_t fw_seq = 0;            // a new still landed in fw_still
static volatile face_result_t fw_res;
static char fw_msg[96] = "";
static volatile uint32_t fw_msg_col = COL_TEXT;
static uint8_t *fw_still = NULL;                // 320x240 RGB565 shown on screen (PSRAM)
static uint8_t *fw_work = NULL;                 // the still being analysed (PSRAM)
static float *fw_feats = NULL;                  // FACE_SAMPLES faceprints during enrolment (PSRAM)
static bool fw_store_ok = false;                // 'faces' partition present

static void fw_say(const char *m, uint32_t col) { snprintf(fw_msg, sizeof(fw_msg), "%s", m); fw_msg_col = col; }

static void face_worker(void *arg)
{
    (void)arg;
    bool ready = false;
    int64_t idle_since = 0;
    while (1) {
        fjob_t job = fw_job;
        if (job == FJ_NONE) {
            if (ready && !g_locked && tm_kind != 9) {        // nobody needs it (camera tool closed): give everything back
                if (!idle_since) idle_since = esp_timer_get_time();
                if (esp_timer_get_time() - idle_since > 3000000) {
                    face_models_free(); camera_stop(); ready = false;
                    ESP_LOGI(TAG, "face: camera off, models freed");
                }
            }
            vTaskDelay(pdMS_TO_TICKS(150));
            continue;
        }
        idle_since = 0;
        if (!ready) {
            fw_say("Starting the camera...", COL_WARN);
            camera_start_async();
            for (int i = 0; i < 150 && camera_state() != CAM_OK && camera_state() != CAM_FAILED && fw_job == job; i++) vTaskDelay(pdMS_TO_TICKS(100));
            if (camera_state() != CAM_OK) {
                fw_say(camera_state() == CAM_FAILED ? "Camera not available - use your PIN." : "Camera did not start - use your PIN.", COL_BAD);
                fw_job = FJ_NONE;
                continue;
            }
            fw_say("Getting face recognition ready...", COL_WARN);
            if (!face_models_load()) { fw_say("Not enough memory for face recognition - use your PIN.", COL_BAD); fw_job = FJ_NONE; continue; }
            ready = true;
        }
        int64_t t0 = esp_timer_get_time();
        if (camera_snapshot(fw_work) != ESP_OK) { vTaskDelay(pdMS_TO_TICKS(200)); continue; }
        memcpy(fw_still, fw_work, CAM_W * CAM_H * 2);
        bool enroll = job == FJ_ENROLL;
        float *slot = enroll && fw_enroll_n < FACE_SAMPLES ? fw_feats + (size_t)fw_enroll_n * FACE_FEAT_MAX : NULL;
        face_result_t r = face_process(fw_work, CAM_W, CAM_H, !enroll, slot);
        fw_res = r;
        fw_seq++;
        if (fw_job != job) continue;                         // cancelled while we were thinking
        if (!r.found) fw_say(enroll ? "Look straight at the camera" : "Look at the camera and hold still", COL_TEXT);
        else if (r.too_small) fw_say("Move a little closer", COL_WARN);
        else if (enroll) {
            bool same = true;                                // every photo must be the same person as the first
            if (fw_enroll_n > 0) {
                float dot = 0; int n = face_feat_len();
                for (int i = 0; i < n; i++) dot += fw_feats[i] * slot[i];
                same = dot > 0.45f;
            }
            if (!same) fw_say("Only one person in view, please", COL_WARN);
            else {
                fw_enroll_n++;
                char b[64]; snprintf(b, sizeof(b), "Photo %d of %d - hold still...", fw_enroll_n, FACE_SAMPLES);
                fw_say(b, COL_OK);
                if (fw_enroll_n >= FACE_SAMPLES) { fw_say("Got it - saving...", COL_OK); fw_enroll_done = true; fw_job = FJ_NONE; continue; }
                vTaskDelay(pdMS_TO_TICKS(500));              // a little movement between samples helps
            }
        } else if (r.sim >= FACE_MATCH_THR) {
            char b[64]; snprintf(b, sizeof(b), "%s %s  (%.0f%% match)", job == FJ_SCAN ? "Welcome," : "Matches", face_slot_name(r.who), r.sim * 100);
            fw_say(b, COL_OK);
            if (job == FJ_SCAN) { fw_unlock_who = r.who; fw_unlock = true; fw_job = FJ_NONE; continue; }
        } else {
            char b[64];
            if (r.sim >= 0) snprintf(b, sizeof(b), "Not recognised (%.0f%%) - hold still", r.sim * 100);
            else snprintf(b, sizeof(b), "Face found - no one enrolled yet");
            fw_say(b, COL_WARN);
        }
        int64_t spent = (esp_timer_get_time() - t0) / 1000;
        if (spent < 450) vTaskDelay(pdMS_TO_TICKS(450 - spent));   // about 2 stills a second
    }
}

// ---------- PIN pad (shared by unlock, set PIN and change PIN) ----------
typedef enum { PP_UNLOCK = 0, PP_NEW1, PP_NEW2 } pp_mode_t;
static lv_obj_t *pp_ov, *pp_title, *pp_dots, *pp_msg;
static char pp_buf[8], pp_first[8];
static pp_mode_t pp_mode;
static void (*pp_done)(const char *pin) = NULL;   // NEW mode: called with the confirmed PIN
static int pp_fails = 0;
static int64_t pp_block_until = 0;
static void lock_unlock(int who);
static void pp_close(void) { if (pp_ov) { lv_obj_del_async(pp_ov); pp_ov = NULL; } }   // async: may run inside its own key callback
static void pp_close_cb(lv_event_t *e) { (void)e; pp_close(); }
static void pp_show_dots(void)
{
    char b[24] = ""; size_t n = strlen(pp_buf);
    for (size_t i = 0; i < 6; i++) strcat(b, i < n ? "* " : "_ ");   // typed / still to type
    set_text(pp_dots, b);
}
static void pp_key_cb(lv_event_t *e)
{
    lv_obj_t *m = lv_event_get_target(e);
    const char *k = lv_btnmatrix_get_btn_text(m, lv_btnmatrix_get_selected_btn(m));
    if (!k) return;
    size_t n = strlen(pp_buf);
    if (!strcmp(k, LV_SYMBOL_BACKSPACE)) { if (n) pp_buf[n - 1] = 0; pp_show_dots(); return; }
    if (!strcmp(k, LV_SYMBOL_OK)) {
        if (n < 4) { set_text(pp_msg, "PIN is 4 to 6 digits"); set_col(pp_msg, COL_WARN); return; }
        if (pp_mode == PP_UNLOCK) {
            int64_t now = esp_timer_get_time() / 1000;
            if (now < pp_block_until) { set_text(pp_msg, "Too many tries - wait 30 s"); set_col(pp_msg, COL_BAD); }
            else if (face_pin_check(pp_buf) >= 0) { int who = face_pin_check(pp_buf); pp_fails = 0; pp_close(); lock_unlock(who); return; }
            else {
                if (++pp_fails >= 5) { pp_fails = 0; pp_block_until = now + 30000; set_text(pp_msg, "Wrong PIN - locked for 30 s"); }
                else set_text(pp_msg, "Wrong PIN");
                set_col(pp_msg, COL_BAD);
                PLAY(BEEP_WARN, true);
            }
        } else if (pp_mode == PP_NEW1) {
            strcpy(pp_first, pp_buf); pp_mode = PP_NEW2;
            set_text(pp_title, "Enter the same PIN again");
            set_text(pp_msg, "");
        } else {
            if (strcmp(pp_first, pp_buf)) { pp_mode = PP_NEW1; set_text(pp_title, "Choose a backup PIN (4-6 digits)"); set_text(pp_msg, "The two PINs did not match - start again"); set_col(pp_msg, COL_BAD); }
            else { char pin[8]; strcpy(pin, pp_buf); pp_close(); if (pp_done) pp_done(pin); return; }
        }
        pp_buf[0] = 0; pp_show_dots();
        return;
    }
    if (n < 6) { pp_buf[n] = k[0]; pp_buf[n + 1] = 0; pp_show_dots(); }
}
static void pp_open(pp_mode_t mode, const char *title, void (*done)(const char *))
{
    static const char *map[] = { "1", "2", "3", "\n", "4", "5", "6", "\n", "7", "8", "9", "\n", LV_SYMBOL_BACKSPACE, "0", LV_SYMBOL_OK, "" };
    pp_close();
    pp_mode = mode; pp_done = done; pp_buf[0] = 0; pp_first[0] = 0;
    pp_ov = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(pp_ov);
    lv_obj_set_size(pp_ov, H_RES, V_RES);
    lv_obj_set_style_bg_color(pp_ov, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(pp_ov, LV_OPA_COVER, 0);
    lv_obj_add_flag(pp_ov, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(pp_ov, LV_OBJ_FLAG_SCROLLABLE);
    pp_title = lbl(pp_ov, &lv_font_montserrat_20, COL_GOLD_HI, title);
    lv_obj_set_pos(pp_title, 14, 12);
    lv_obj_set_width(pp_title, 190);
    lv_label_set_long_mode(pp_title, LV_LABEL_LONG_WRAP);
    pp_dots = lbl(pp_ov, &lv_font_montserrat_24, COL_TEXT, "");
    lv_obj_set_pos(pp_dots, 14, 120);
    pp_msg = lbl(pp_ov, &lv_font_montserrat_14, COL_MUTED, mode == PP_UNLOCK ? "Enter your backup PIN" : "You will need it if the camera cannot see you");
    lv_obj_set_pos(pp_msg, 14, 170);
    lv_obj_set_width(pp_msg, 190);
    lv_label_set_long_mode(pp_msg, LV_LABEL_LONG_WRAP);
    lv_obj_t *x = btn(pp_ov, 110, 40, LV_SYMBOL_LEFT " Back", pp_close_cb, NULL);
    lv_obj_set_pos(x, 14, 266);
    lv_obj_t *m = lv_btnmatrix_create(pp_ov);
    lv_btnmatrix_set_map(m, map);
    lv_obj_set_size(m, 250, 300);
    lv_obj_set_pos(m, 222, 10);
    lv_obj_set_style_bg_opa(m, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_text_font(m, &lv_font_montserrat_24, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(m, lv_color_hex(COL_CARD2), LV_PART_ITEMS);
    lv_obj_set_style_text_color(m, lv_color_hex(COL_TEXT), LV_PART_ITEMS);
    lv_obj_set_style_border_color(m, lv_color_hex(COL_GOLD), LV_PART_ITEMS);
    lv_obj_set_style_border_width(m, 1, LV_PART_ITEMS);
    lv_obj_add_event_cb(m, pp_key_cb, LV_EVENT_VALUE_CHANGED, NULL);
    pp_show_dots();
}

// ---------- lock screen ----------
static lv_obj_t *lk_ov, *lk_img, *lk_box, *lk_msg, *lk_status, *lk_hint;
static lv_img_dsc_t lk_dsc;
static uint32_t lk_seen;
static int64_t lk_scan_start;
static void lk_scan(void) { fw_unlock = false; lk_scan_start = esp_timer_get_time(); fw_job = FJ_SCAN; }
static void lk_tap_cb(lv_event_t *e) { (void)e; if (g_locked && fw_job == FJ_NONE) lk_scan(); }
static void lk_pin_cb(lv_event_t *e) { (void)e; pp_open(PP_UNLOCK, "Unlock with PIN", NULL); }
static void lock_unlock(int who)
{
    g_unlock_who = who;
    g_unlock_ms = esp_timer_get_time() / 1000;
    g_locked = false;
    fw_job = FJ_NONE;
    if (lk_ov) { lv_obj_del(lk_ov); lk_ov = NULL; lk_img = NULL; }
    PLAY(TUNE_UNMUTE, false);
    ESP_LOGI(TAG, "unlocked by %s", face_slot_name(who));
}
static void lock_show(void)
{
    if (!face_enrolled() || !face_pin_set()) return;      // no faceprint or no PIN: never lock anyone out
    g_locked = true;
    if (lk_ov) return;
    tool_close();
    lk_ov = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(lk_ov);
    lv_obj_set_size(lk_ov, H_RES, V_RES);
    lv_obj_set_style_bg_color(lk_ov, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(lk_ov, LV_OPA_COVER, 0);
    lv_obj_add_flag(lk_ov, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(lk_ov, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(lk_ov, lk_tap_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *t = lbl(lk_ov, &lv_font_montserrat_20, COL_GOLD_HI, LV_SYMBOL_EYE_CLOSE "  SENTRY is locked");
    lv_obj_set_pos(t, 12, 8);
    lv_obj_t *frame = lv_obj_create(lk_ov);
    lv_obj_remove_style_all(frame);
    lv_obj_set_size(frame, CAM_W, CAM_H);
    lv_obj_set_pos(frame, 8, 44);
    lv_obj_set_style_bg_color(frame, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
    lv_obj_clear_flag(frame, LV_OBJ_FLAG_CLICKABLE);
    memset(&lk_dsc, 0, sizeof(lk_dsc));
    lk_dsc.header.cf = LV_IMG_CF_TRUE_COLOR; lk_dsc.header.w = CAM_W; lk_dsc.header.h = CAM_H;
    lk_dsc.data_size = CAM_W * CAM_H * 2; lk_dsc.data = fw_still;
    lk_img = lv_img_create(lk_ov);
    lv_obj_set_pos(lk_img, 8, 44);
    lv_img_set_src(lk_img, &lk_dsc);
    lv_obj_add_flag(lk_img, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(lk_img, LV_OBJ_FLAG_CLICKABLE);
    lk_box = lv_obj_create(lk_ov);                           // frame around the detected face
    lv_obj_remove_style_all(lk_box);
    lv_obj_set_style_border_width(lk_box, 2, 0);
    lv_obj_set_style_border_color(lk_box, lv_color_hex(COL_GOLD), 0);
    lv_obj_set_style_radius(lk_box, 6, 0);
    lv_obj_add_flag(lk_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(lk_box, LV_OBJ_FLAG_CLICKABLE);
    lk_msg = lbl(lk_ov, &lv_font_montserrat_16, COL_TEXT, "Look at the camera and hold still");
    lv_obj_set_pos(lk_msg, 338, 48);
    lv_obj_set_width(lk_msg, 134);
    lv_label_set_long_mode(lk_msg, LV_LABEL_LONG_WRAP);
    lk_hint = lbl(lk_ov, &lv_font_montserrat_12, COL_MUTED, "Face about 30-50 cm from the lens, in good light. Any admin's face or PIN unlocks.");
    lv_obj_set_pos(lk_hint, 338, 150);
    lv_obj_set_width(lk_hint, 134);
    lv_label_set_long_mode(lk_hint, LV_LABEL_LONG_WRAP);
    lv_obj_t *p = btn(lk_ov, 134, 44, "Use PIN", lk_pin_cb, NULL);
    lv_obj_set_pos(p, 338, 236);
    lk_status = lbl(lk_ov, &lv_font_montserrat_12, COL_MUTED, "");   // alarms still show while locked
    lv_obj_set_pos(lk_status, 8, 292);
    lv_obj_set_width(lk_status, 464);
    lv_label_set_long_mode(lk_status, LV_LABEL_LONG_DOT);
    if (dim_ov) lv_obj_move_foreground(dim_ov);
    lk_seen = fw_seq;
    lk_scan();
}
static void lock_tick(void)                       // called from the UI loop
{
    if (fw_unlock && g_locked) { fw_unlock = false; lock_unlock(fw_unlock_who); return; }
    if (!lk_ov) return;
    if (fw_seq != lk_seen && lk_img) {
        lk_seen = fw_seq;
        lv_obj_clear_flag(lk_img, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(lk_img);
        face_result_t r = fw_res;
        if (r.found) {
            lv_obj_set_pos(lk_box, 8 + r.box[0], 44 + r.box[1]);
            lv_obj_set_size(lk_box, r.box[2] - r.box[0], r.box[3] - r.box[1]);
            lv_obj_set_style_border_color(lk_box, lv_color_hex(r.sim >= FACE_MATCH_THR ? COL_OK : (r.too_small ? COL_WARN : COL_GOLD)), 0);
            lv_obj_clear_flag(lk_box, LV_OBJ_FLAG_HIDDEN);
        } else lv_obj_add_flag(lk_box, LV_OBJ_FLAG_HIDDEN);
    }
    if (fw_job == FJ_SCAN && esp_timer_get_time() - lk_scan_start > 60000000) {   // stop after a minute, save power
        fw_job = FJ_NONE;
        fw_say("Tap the screen to scan again", COL_MUTED);
    }
    set_text(lk_msg, fw_msg); set_col(lk_msg, fw_msg_col);
    set_text(lk_status, alarm_msg[0] ? alarm_msg : "Sensors are running normally while locked.");
    set_col(lk_status, alarm_msg[0] ? COL_BAD : COL_MUTED);
    // keep the lock screen on top (a pop-up created later must not cover it): only the PIN pad and the
    // brightness veil may sit above it. Re-stack only when something else got above, so nothing redraws.
    int cnt = (int)lv_obj_get_child_cnt(lv_layer_top());
    int allowed = (pp_ov ? 1 : 0) + (dim_ov ? 1 : 0);
    if ((int)lv_obj_get_index(lk_ov) < cnt - 1 - allowed) {
        lv_obj_move_foreground(lk_ov);
        if (pp_ov) lv_obj_move_foreground(pp_ov);
        if (dim_ov) lv_obj_move_foreground(dim_ov);
    }
}

// ---------- Face ID tool (Tools page): Admin 1-3, each with their own face and PIN ----------
static lv_obj_t *fid_img, *fid_info, *fid_msg, *fid_enroll_lbl, *fid_slot_lbl;
static lv_img_dsc_t fid_dsc;
static uint32_t fid_seen;
static lv_timer_t *fid_tmr;
static int fid_slot = 0;                          // admin being set up
static void fid_refresh_info(void)
{
    char b[260];
    if (!fw_store_ok) snprintf(b, sizeof(b), LV_SYMBOL_WARNING " No 'faces' storage.\nFlash the new partition table (see release notes) to use face unlock.");
    else {
        int o = snprintf(b, sizeof(b), "%s\n\n", face_enrolled() ? LV_SYMBOL_OK " Face unlock ON - locks at power-up" : "Face unlock OFF - no admin enrolled yet");
        for (int s = 0; s < FACE_SLOTS && o < (int)sizeof(b); s++) {
            if (face_slot_used(s)) o += snprintf(b + o, sizeof(b) - o, "%s %s: %d photos, PIN %s\n", s == fid_slot ? ">" : "  ",
                                                  face_slot_name(s), face_slot_count(s), face_slot_pin(s) ? "set" : "NOT set");
            else o += snprintf(b + o, sizeof(b) - o, "%s %s: empty\n", s == fid_slot ? ">" : "  ", face_slot_name(s));
        }
    }
    set_text(fid_info, b);
    set_col(fid_info, !fw_store_ok ? COL_BAD : (face_enrolled() ? COL_OK : COL_TEXT));
    if (fid_slot_lbl) { char t[24]; snprintf(t, sizeof(t), LV_SYMBOL_LOOP " %s", face_slot_name(fid_slot)); set_text(fid_slot_lbl, t); }
    if (fid_enroll_lbl) set_text(fid_enroll_lbl, face_slot_used(fid_slot) ? "Re-enrol" : "Enrol");
}
static void fid_saved_pin(const char *pin);
static void fid_changed_pin(const char *pin);
static void fid_pin_taken(void (*again)(const char *))   // PIN belongs to another admin: ask for another one
{
    pp_open(PP_NEW1, "That PIN belongs to another admin - choose a different one", again);
    set_text(pp_msg, "Every admin needs their own PIN");
    set_col(pp_msg, COL_BAD);
}
static void fid_saved_pin(const char *pin)
{
    if (pin && face_pin_in_use(pin, fid_slot)) { fid_pin_taken(fid_saved_pin); return; }
    esp_err_t e = face_save_slot(fid_slot, fw_feats, fw_enroll_n, pin);
    char b[80];
    if (e == ESP_OK) snprintf(b, sizeof(b), "%s saved - SENTRY locks at power-up.", face_slot_name(fid_slot));
    else snprintf(b, sizeof(b), "Saving failed (%s) - try again.", esp_err_to_name(e));
    fw_say(b, e == ESP_OK ? COL_OK : COL_BAD);
    fid_refresh_info();
}
static void fid_changed_pin(const char *pin)
{
    if (face_pin_in_use(pin, fid_slot)) { fid_pin_taken(fid_changed_pin); return; }
    esp_err_t e = face_set_pin(fid_slot, pin);
    char b[64]; snprintf(b, sizeof(b), e == ESP_OK ? "New PIN saved for %s." : "Could not save the PIN for %s.", face_slot_name(fid_slot));
    fw_say(b, e == ESP_OK ? COL_OK : COL_BAD);
    fid_refresh_info();
}
static void fid_slot_cb(lv_event_t *e)
{
    (void)e;
    if (fw_job == FJ_ENROLL) return;              // finish (or close) the enrolment first
    fid_slot = (fid_slot + 1) % FACE_SLOTS;
    char b[64]; snprintf(b, sizeof(b), "%s selected - %s", face_slot_name(fid_slot), face_slot_used(fid_slot) ? "enrolled" : "press Enrol");
    fw_say(b, COL_MUTED);
    fid_refresh_info();
}
static void fid_enroll_cb(lv_event_t *e)
{
    (void)e;
    if (!fw_store_ok) return;
    char b[64]; snprintf(b, sizeof(b), "Enrolling %s - look at the camera", face_slot_name(fid_slot));
    fw_say(b, COL_TEXT);
    fw_enroll_n = 0; fw_enroll_done = false; fw_job = FJ_ENROLL;
}
static void fid_test_cb(lv_event_t *e) { (void)e; if (!face_enrolled()) { fw_say("Enrol a face first.", COL_WARN); return; } fw_job = FJ_TEST; }
static void fid_pin_cb(lv_event_t *e)
{
    (void)e;
    if (!face_slot_used(fid_slot)) { char b[64]; snprintf(b, sizeof(b), "Enrol %s first - the PIN is set with it.", face_slot_name(fid_slot)); fw_say(b, COL_WARN); return; }
    fw_job = FJ_NONE;
    char t[64]; snprintf(t, sizeof(t), "New PIN for %s (4-6 digits)", face_slot_name(fid_slot));
    static char title[64]; strcpy(title, t);
    pp_open(PP_NEW1, title, fid_changed_pin);
}
static void fid_delete_cb(lv_event_t *e)
{
    (void)e;
    fw_job = FJ_NONE;
    if (!face_slot_used(fid_slot)) { fw_say("Nothing to delete for this admin.", COL_MUTED); return; }
    face_delete_slot(fid_slot);
    char b[80]; snprintf(b, sizeof(b), "%s deleted.%s", face_slot_name(fid_slot), face_enrolled() ? "" : " Face unlock is off.");
    fw_say(b, COL_WARN);
    fid_refresh_info();
}
static void fid_lock_cb(lv_event_t *e) { (void)e; if (!face_enrolled() || !face_pin_set()) { fw_say("Enrol a face (with PIN) first.", COL_WARN); return; } lock_show(); }
static void fid_tick(lv_timer_t *t)
{
    (void)t;
    if (fw_seq != fid_seen && fid_img) { fid_seen = fw_seq; lv_obj_clear_flag(fid_img, LV_OBJ_FLAG_HIDDEN); lv_obj_invalidate(fid_img); }
    if (fw_enroll_done) {
        fw_enroll_done = false;
        // the same face must not be saved under two admins - it would unlock as either
        int other = -1; float sim = -1;
        for (int k = 0; k < fw_enroll_n; k++) {
            float sk; int o = face_match(fw_feats + (size_t)k * FACE_FEAT_MAX, fid_slot, &sk);
            if (o >= 0 && sk > sim) { sim = sk; other = o; }
        }
        if (other >= 0 && sim >= FACE_MATCH_THR) {
            char b[96]; snprintf(b, sizeof(b), "This face is already %s (%.0f%%) - not saved.", face_slot_name(other), sim * 100);
            fw_say(b, COL_BAD);
        } else if (face_slot_pin(fid_slot)) fid_saved_pin(NULL);   // re-enrol: keep this admin's PIN
        else {
            static char title[64]; snprintf(title, sizeof(title), "Choose a PIN for %s (4-6 digits)", face_slot_name(fid_slot));
            pp_open(PP_NEW1, title, fid_saved_pin);
        }
    }
    set_text(fid_msg, fw_msg); set_col(fid_msg, fw_msg_col);
    lv_disp_trig_activity(NULL);
}
static void fid_stop(void)
{
    if (fid_tmr) { lv_timer_del(fid_tmr); fid_tmr = NULL; }
    if (!g_locked) fw_job = FJ_NONE;
    fid_img = NULL; fid_slot_lbl = NULL; fid_enroll_lbl = NULL;
}
static void tool_faceid(void)
{
    lv_obj_t *body = tool_modal("Face ID", 10);
    memset(&fid_dsc, 0, sizeof(fid_dsc));
    fid_dsc.header.cf = LV_IMG_CF_TRUE_COLOR; fid_dsc.header.w = CAM_W; fid_dsc.header.h = CAM_H;
    fid_dsc.data_size = CAM_W * CAM_H * 2; fid_dsc.data = fw_still;
    lv_obj_t *frame = lv_obj_create(body);
    lv_obj_remove_style_all(frame);
    lv_obj_set_size(frame, CAM_W, CAM_H);
    lv_obj_set_pos(frame, 6, 14);
    lv_obj_set_style_bg_color(frame, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
    fid_img = lv_img_create(body);
    lv_obj_set_pos(fid_img, 6, 14);
    lv_img_set_src(fid_img, &fid_dsc);
    lv_obj_add_flag(fid_img, LV_OBJ_FLAG_HIDDEN);
    fid_info = lbl(body, &lv_font_montserrat_12, COL_TEXT, "");
    lv_obj_set_pos(fid_info, 16, 24);
    lv_obj_set_width(fid_info, 300);
    lv_label_set_long_mode(fid_info, LV_LABEL_LONG_WRAP);
    fid_msg = lbl(body, &lv_font_montserrat_14, COL_TEXT, "");
    lv_obj_set_pos(fid_msg, 16, 214);
    lv_obj_set_width(fid_msg, 300);
    lv_label_set_long_mode(fid_msg, LV_LABEL_LONG_DOT);
    // right column: which admin, then what to do with them (6 buttons fit the 268 px body)
    static const struct { const char *t; lv_event_cb_t cb; } B[6] = {
        { "Admin 1", fid_slot_cb }, { "Enrol", fid_enroll_cb }, { "Test", fid_test_cb },
        { "Change PIN", fid_pin_cb }, { "Hold: delete", fid_delete_cb }, { "Lock now", fid_lock_cb } };
    for (int i = 0; i < 6; i++) {
        lv_obj_t *b = btn(body, 122, 38, B[i].t, i == 4 ? NULL : B[i].cb, NULL);
        if (i == 4) { lv_obj_add_event_cb(b, B[i].cb, LV_EVENT_LONG_PRESSED, NULL); lv_obj_set_style_border_color(b, lv_color_hex(COL_BAD), 0); }
        if (i == 0) { lv_obj_set_style_border_color(b, lv_color_hex(COL_GOLD_HI), 0); fid_slot_lbl = lv_obj_get_child(b, 0); }
        if (i == 1) fid_enroll_lbl = lv_obj_get_child(b, 0);
        lv_obj_set_pos(b, 332, 8 + i * 43);
    }
    fw_say(fw_store_ok ? "Tap the top button to pick Admin 1, 2 or 3." : "", COL_MUTED);
    fid_refresh_info();
    fid_seen = fw_seq;
    fid_tmr = lv_timer_create(fid_tick, 100, NULL);
}

static void lock_boot_cb(lv_timer_t *t) { (void)t; lock_show(); }
static void lock_init(void)                         // at boot, after the UI exists
{
    fw_store_ok = face_store_load() != ESP_ERR_NOT_FOUND;
    fw_still = heap_caps_calloc(1, CAM_W * CAM_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    fw_work = heap_caps_calloc(1, CAM_W * CAM_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    fw_feats = heap_caps_calloc(FACE_SAMPLES * FACE_FEAT_MAX, sizeof(float), MALLOC_CAP_SPIRAM);
    if (!fw_still || !fw_work || !fw_feats) { ESP_LOGE(TAG, "face: no PSRAM"); return; }
    // inference stack in PSRAM: this task never writes flash (saving happens in the UI task)
    if (xTaskCreatePinnedToCoreWithCaps(face_worker, "face", 16384, NULL, 2, NULL, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
        ESP_LOGE(TAG, "face: worker task not started");
    if (face_enrolled() && face_pin_set()) {
        g_locked = true;                                    // locked from the first moment ...
        lv_timer_t *t = lv_timer_create(lock_boot_cb, 2200, NULL);   // ... lock screen appears as the splash ends
        lv_timer_set_repeat_count(t, 1);
    }
}
