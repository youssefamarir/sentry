// ================= UI (480x320, v6) =================
// Included from main.c. Layout: a top bar and page dots live on lv_layer_top; pages are tiles.
static const char *temp_status(float c);
static const char *hum_status(float h);
static const char *pres_status(float hpa);
static const char *iaq_status(float iaq);
static const char *iaq_acc_str(int a);
static int air_index(float kohm);
static const char *eth_state_str(void);
static const char *smoke_state_str(void);
static const char *mqtt_state_str(void);
static const char *mqtt_state_rc(void);
static void start_calibration(void);
static void wifi_try_connect(const char *ssid, const char *pass);
static void wifi_scan_start(void);
static void hub_find_start(void);
static void mqtt_stop(void);
static void mqtt_start(void);
#include "knight_img.h"

#define ACC_TEMP  0xFF8A3D
#define ACC_HUM   0x3DD6FF
#define ACC_PRES  0x5CF08A
#define ACC_AIR   0xFFD23D
#define ACC_SMK   0xFF4D6D
#define ACC_NET   0x9A7CFF
#define ACC_HUB   0x3DFFD0
#define COL_CARD  0x1C1F27
#define COL_CARD2 0x111318
#define COL_LINE  0x363A46
#define TOPBAR_H  30
#define NPAGES    16
enum { P_HOME = 0, P_WARN, P_TEMP, P_HUM, P_PRES, P_AIR, P_SMOKE, P_ETH, P_SW, P_WIFI, P_HUB, P_EMAIL, P_TOOLS, P_SET, P_CAL, P_SYS };
static const char *PAGE_NAME[NPAGES] = { "Home", "Warnings", "Temperature", "Humidity", "Pressure", "Air quality", "Smoke",
                                         "Ethernet", "Switch", "Wi-Fi", "Hub", "Email alerts", "Tools", "Settings", "Calibration", "System" };
#ifndef UI_BIG_ALLOC
#define UI_BIG_ALLOC(n) malloc(n)
#endif

// ---------- small helpers ----------
static lv_style_t st_card, st_btn, st_btn_pr;
static void styles_init(void)
{
    lv_style_init(&st_card);
    lv_style_set_bg_color(&st_card, lv_color_hex(COL_CARD));
    lv_style_set_bg_grad_color(&st_card, lv_color_hex(COL_CARD2));
    lv_style_set_bg_grad_dir(&st_card, LV_GRAD_DIR_VER);
    lv_style_set_bg_opa(&st_card, LV_OPA_COVER);
    lv_style_set_radius(&st_card, 14);
    lv_style_set_border_width(&st_card, 1);
    lv_style_set_border_color(&st_card, lv_color_hex(COL_LINE));
    lv_style_set_pad_all(&st_card, 0);
    lv_style_init(&st_btn);
    lv_style_set_bg_color(&st_btn, lv_color_hex(0x221E14));
    lv_style_set_bg_grad_color(&st_btn, lv_color_hex(0x15130D));
    lv_style_set_bg_grad_dir(&st_btn, LV_GRAD_DIR_VER);
    lv_style_set_bg_opa(&st_btn, LV_OPA_COVER);
    lv_style_set_border_color(&st_btn, lv_color_hex(COL_GOLD));
    lv_style_set_border_width(&st_btn, 1);
    lv_style_set_radius(&st_btn, 12);
    lv_style_set_shadow_width(&st_btn, 0);
    lv_style_set_text_color(&st_btn, lv_color_hex(COL_GOLD_HI));
    lv_style_set_text_font(&st_btn, &lv_font_montserrat_16);
    lv_style_init(&st_btn_pr);
    lv_style_set_bg_color(&st_btn_pr, lv_color_hex(COL_GOLD));
    lv_style_set_bg_grad_color(&st_btn_pr, lv_color_hex(0xA8842F));
    lv_style_set_text_color(&st_btn_pr, lv_color_hex(0x000000));
}
static lv_obj_t *card(lv_obj_t *p, int x, int y, int w, int h)
{
    lv_obj_t *c = lv_obj_create(p);
    lv_obj_remove_style_all(c);
    lv_obj_add_style(c, &st_card, 0);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return c;
}
static lv_obj_t *lbl(lv_obj_t *p, const lv_font_t *f, uint32_t col, const char *txt)
{
    lv_obj_t *l = lv_label_create(p);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_label_set_text(l, txt);
    return l;
}
static lv_obj_t *btn(lv_obj_t *p, int w, int h, const char *txt, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_btn_create(p);
    lv_obj_remove_style_all(b);
    lv_obj_add_style(b, &st_btn, 0);
    lv_obj_add_style(b, &st_btn_pr, LV_STATE_PRESSED);
    lv_obj_set_size(b, w, h);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_center(l);
    return b;
}
static lv_obj_t *new_tile(lv_obj_t *tv, int col, lv_dir_t dir)
{
    lv_obj_t *t = lv_tileview_add_tile(tv, col, 0, dir);
    lv_obj_set_style_bg_color(t, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE);
    return t;
}
// key/value row inside a card: key on the left, value right-aligned
static lv_obj_t *kv(lv_obj_t *c, int y, const char *key)
{
    lv_obj_t *k = lbl(c, &lv_font_montserrat_14, COL_MUTED, key);
    lv_obj_set_pos(k, 12, y);
    lv_obj_t *v = lbl(c, &lv_font_montserrat_16, COL_TEXT, "--");
    lv_obj_align(v, LV_ALIGN_TOP_RIGHT, -12, y - 1);
    lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_width(v, lv_obj_get_width(c) > 0 ? 150 : 150);
    lv_obj_align(v, LV_ALIGN_TOP_RIGHT, -12, y - 1);
    return v;
}
static void kv_set(lv_obj_t *v, const char *txt, uint32_t col) { set_text(v, txt); set_col(v, col); }
// coloured status pill
static lv_obj_t *pill(lv_obj_t *p, int w)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, 26);
    lv_obj_set_style_radius(o, 13, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_30, 0);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *l = lbl(o, &lv_font_montserrat_14, COL_TEXT, "");
    lv_obj_center(l);
    return o;
}
static void pill_set(lv_obj_t *o, const char *txt, uint32_t col)
{
    lv_obj_t *l = lv_obj_get_child(o, 0);
    set_text(l, txt);
    set_col(l, col);
    lv_color_t c = lv_color_hex(col);
    if (lv_obj_get_style_bg_color(o, 0).full != c.full) {
        lv_obj_set_style_bg_color(o, c, 0);
        lv_obj_set_style_border_color(o, c, 0);
    }
}
static void opa_anim_cb(void *o, int32_t v) { lv_obj_set_style_opa((lv_obj_t *)o, (lv_opa_t)v, 0); }
static void start_pulse(lv_obj_t *o)
{
    lv_anim_t a; lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_exec_cb(&a, opa_anim_cb);
    lv_anim_set_values(&a, LV_OPA_40, LV_OPA_COVER);
    lv_anim_set_time(&a, 700);
    lv_anim_set_playback_time(&a, 700);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&a);
}
static lv_obj_t *dot(lv_obj_t *p, int d)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, d, d);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(COL_MUTED), 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

// ---------- top bar + page dots ----------
static lv_obj_t *tb_page, *tb_wifi, *tb_lan, *tb_hub, *tb_bell, *tb_clock, *tb_warn, *pdots[NPAGES];
static void ui_goto(int p);
static void goto_warn_cb(lv_event_t *e) { (void)e; ui_goto(P_WARN); }
static void bell_cb(lv_event_t *e)
{
    (void)e;
    cfg.buzzer_on = !cfg.buzzer_on;
    board_set_mute(!cfg.buzzer_on);
    settings_save();
    settings_dirty = true;
}
static void topbar_create(void)
{
    lv_obj_t *tb = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(tb);
    lv_obj_set_size(tb, H_RES, TOPBAR_H);
    lv_obj_set_style_bg_color(tb, lv_color_hex(0x121419), 0);
    lv_obj_set_style_bg_grad_color(tb, lv_color_hex(0x07080A), 0);
    lv_obj_set_style_bg_grad_dir(tb, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(tb, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(tb, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(tb, 1, 0);
    lv_obj_set_style_border_color(tb, lv_color_hex(0x3A3220), 0);
    lv_obj_clear_flag(tb, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *brand = lbl(tb, &lv_font_montserrat_16, COL_GOLD_HI, "SENTRY");
    lv_obj_align(brand, LV_ALIGN_LEFT_MID, 10, 0);
    tb_page = lbl(tb, &lv_font_montserrat_14, COL_MUTED, "");
    lv_obj_align_to(tb_page, brand, LV_ALIGN_OUT_RIGHT_MID, 10, 1);
    tb_clock = lbl(tb, &lv_font_montserrat_16, COL_GOLD, "--:--");
    lv_obj_align(tb_clock, LV_ALIGN_RIGHT_MID, -10, 0);
    tb_bell = lbl(tb, &lv_font_montserrat_16, COL_TEXT, LV_SYMBOL_BELL);
    lv_obj_align(tb_bell, LV_ALIGN_RIGHT_MID, -92, 0);
    lv_obj_add_flag(tb_bell, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(tb_bell, 10);
    lv_obj_add_event_cb(tb_bell, bell_cb, LV_EVENT_CLICKED, NULL);
    tb_hub = lbl(tb, &lv_font_montserrat_16, COL_MUTED, LV_SYMBOL_UPLOAD);
    lv_obj_align(tb_hub, LV_ALIGN_RIGHT_MID, -122, 0);
    tb_lan = lbl(tb, &lv_font_montserrat_14, COL_MUTED, "LAN");
    lv_obj_align(tb_lan, LV_ALIGN_RIGHT_MID, -150, 0);
    tb_wifi = lbl(tb, &lv_font_montserrat_16, COL_MUTED, LV_SYMBOL_WIFI);
    lv_obj_align(tb_wifi, LV_ALIGN_RIGHT_MID, -192, 0);
    tb_warn = lbl(tb, &lv_font_montserrat_16, COL_WARN, "");             // active issues: tap to open Warnings
    lv_obj_align(tb_warn, LV_ALIGN_RIGHT_MID, -224, 0);
    lv_obj_add_flag(tb_warn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(tb_warn, 10);
    lv_obj_add_event_cb(tb_warn, goto_warn_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *row = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, NPAGES * 14 + 20, 10);
    lv_obj_align(row, LV_ALIGN_BOTTOM_MID, 0, -3);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 6, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    for (int i = 0; i < NPAGES; i++) {
        pdots[i] = dot(row, 6);
        lv_obj_set_style_bg_color(pdots[i], lv_color_hex(0x3A3D45), 0);
    }
}
static void topbar_page(int idx)
{
    set_text(tb_page, PAGE_NAME[idx]);
    for (int i = 0; i < NPAGES; i++) {
        lv_obj_set_width(pdots[i], i == idx ? 18 : 6);
        lv_obj_set_style_bg_color(pdots[i], lv_color_hex(i == idx ? COL_GOLD : 0x3A3D45), 0);
    }
}
static void topbar_update(void)
{
    {
        int n = ev_active_count(SEV_WARN), w = ev_worst_active();
        char b[16];
        if (n) snprintf(b, sizeof(b), LV_SYMBOL_WARNING " %d", n); else b[0] = 0;
        set_text(tb_warn, b);
        set_col(tb_warn, w >= SEV_CRIT ? COL_BAD : COL_WARN);
    }
    set_col(tb_wifi, wifi_conn ? (wifi_rssi >= -67 ? COL_OK : COL_WARN) : COL_BAD);
    set_col(tb_lan, eth_state == ETH_UP ? COL_OK : (eth_state == ETH_NO_IP ? COL_WARN : 0x4A4D55));
    set_col(tb_hub, !mqtt_uri[0] ? 0x4A4D55 : (mqtt_conn ? ACC_HUB : COL_WARN));
    set_text(tb_bell, cfg.buzzer_on ? LV_SYMBOL_BELL : LV_SYMBOL_MUTE);
    set_col(tb_bell, cfg.buzzer_on ? COL_TEXT : COL_BAD);
}

// ---------- HOME: clock, weather, alert banner, six tappable cards ----------
typedef struct { lv_obj_t *c, *val, *sub; } hcard_t;
static hcard_t hc[6];
static lv_obj_t *home_date, *home_alert;
// Page change = gold-edged wipe. The old page is captured once (lv_snapshot, PSRAM) and then
// uncovered strip by strip, so every frame only redraws a narrow band of non-moving pixels:
// no tearing and ~60 fps on the SPI panel (a sliding page redraws all 480x320 every frame).
static int cur_page = P_HOME;
static lv_img_dsc_t wipe_snap;
static uint8_t *wipe_buf = NULL;
static uint32_t wipe_buf_sz = 0;
static lv_obj_t *wipe_ov = NULL;
static int wipe_dir = 1, wipe_x = 0;          // old page still shown on [0,wipe_x) (dir +1) or [wipe_x,W) (dir -1)
#define WIPE_MS   260
#define WIPE_EDGE 3
static void wipe_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_COVER_CHECK) { lv_event_set_cover_res(e, LV_COVER_RES_NOT_COVER); return; }
    if (code != LV_EVENT_DRAW_MAIN) return;
    lv_draw_ctx_t *dc = lv_event_get_draw_ctx(e);
    const lv_area_t *old_clip = dc->clip_area;
    lv_area_t keep = { 0, 0, H_RES - 1, V_RES - 1 }, clip;
    if (wipe_dir > 0) keep.x2 = wipe_x - 1; else keep.x1 = wipe_x;
    if (keep.x2 >= keep.x1 && _lv_area_intersect(&clip, old_clip, &keep)) {
        lv_area_t full = { 0, 0, H_RES - 1, V_RES - 1 };
        lv_draw_img_dsc_t d; lv_draw_img_dsc_init(&d);
        dc->clip_area = &clip;
        lv_draw_img(dc, &d, &full, &wipe_snap);
        dc->clip_area = old_clip;
    }
    if (wipe_x > 0 && wipe_x < H_RES) {
        lv_area_t edge = { wipe_x - 1, 0, wipe_x + WIPE_EDGE - 2, V_RES - 1 };
        lv_draw_rect_dsc_t r; lv_draw_rect_dsc_init(&r);
        r.bg_color = lv_color_hex(COL_GOLD_HI); r.bg_opa = LV_OPA_COVER;
        lv_draw_rect(dc, &r, &edge);
    }
}
static void wipe_anim_cb(void *o, int32_t v)
{
    int nx = wipe_dir > 0 ? H_RES - v : v;
    lv_area_t ar = { LV_MIN(nx, wipe_x) - WIPE_EDGE - 1, 0, LV_MAX(nx, wipe_x) + WIPE_EDGE + 1, V_RES - 1 };
    wipe_x = nx;
    lv_obj_invalidate_area((lv_obj_t *)o, &ar);        // only the band that changed is redrawn
}
static void wipe_done_cb(lv_anim_t *a) { lv_obj_del((lv_obj_t *)a->var); wipe_ov = NULL; }
static void wipe_stop(void)
{
    if (!wipe_ov) return;
    lv_anim_del(wipe_ov, NULL);
    lv_obj_del(wipe_ov); wipe_ov = NULL;
}
static void ui_goto_dir(int p, int dir)
{
    if (p < 0) p = NPAGES - 1;
    if (p >= NPAGES) p = 0;
    if (p == cur_page) return;
    wipe_stop();
    bool anim = wipe_buf && lv_snapshot_take_to_buf(lv_scr_act(), LV_IMG_CF_TRUE_COLOR, &wipe_snap, wipe_buf, wipe_buf_sz) == LV_RES_OK;
    if (anim) {
        lv_img_cache_invalidate_src(&wipe_snap);
        wipe_dir = dir; wipe_x = dir > 0 ? H_RES : 0;
        wipe_ov = lv_obj_create(lv_scr_act());          // on top of the pages, below the top bar
        lv_obj_remove_style_all(wipe_ov);
        lv_obj_set_size(wipe_ov, H_RES, V_RES);
        lv_obj_clear_flag(wipe_ov, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(wipe_ov, wipe_event_cb, LV_EVENT_ALL, NULL);
    }
    cur_page = p;
    lv_obj_set_tile_id(g_tv, p, 0, LV_ANIM_OFF);
    if (anim) lv_disp_get_default()->inv_p = 0;      // panel already shows the old page == snapshot: skip the full redraw
    topbar_page(p);
    if (!anim) return;
    lv_anim_t a; lv_anim_init(&a);
    lv_anim_set_var(&a, wipe_ov);
    lv_anim_set_exec_cb(&a, wipe_anim_cb);
    lv_anim_set_values(&a, 0, H_RES);
    lv_anim_set_time(&a, WIPE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_set_ready_cb(&a, wipe_done_cb);
    lv_anim_start(&a);
}
static void ui_goto(int p) { ui_goto_dir(p, p > cur_page ? 1 : -1); }
static void wipe_init(void)
{
    wipe_buf_sz = lv_snapshot_buf_size_needed(lv_scr_act(), LV_IMG_CF_TRUE_COLOR);
    wipe_buf = UI_BIG_ALLOC(wipe_buf_sz);            // NULL -> plain instant page changes
}
static void goto_page_cb(lv_event_t *e) { ui_goto((int)(intptr_t)lv_event_get_user_data(e)); }
// short horizontal flick (detected in touch_cb): dir +1 = next page, -1 = previous
static bool ui_modal_open(void);
static void ui_swipe(int dir)
{
    if (ui_modal_open()) return;
    lv_indev_t *in = lv_indev_get_next(NULL);
    if (in) lv_indev_wait_release(in);       // the finger started on a button: don't also click it
    ui_goto_dir(cur_page + dir, dir);
}
static void home_page(lv_obj_t *tv)
{
    lv_obj_t *t = new_tile(tv, P_HOME, LV_DIR_RIGHT);
    g_home_tile = t;
    home_clock = lbl(t, &lv_font_montserrat_48, 0xFFFFFF, "--:--");
    lv_obj_set_pos(home_clock, 16, 36);
    home_date = lbl(t, &lv_font_montserrat_16, COL_MUTED, "");
    lv_obj_set_pos(home_date, 18, 90);
    wx_icon = lv_obj_create(t);
    lv_obj_remove_style_all(wx_icon);
    lv_obj_set_size(wx_icon, 26, 26);
    lv_obj_clear_flag(wx_icon, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(wx_icon, LV_ALIGN_TOP_RIGHT, -112, 48);
    wx_temp_lbl = lbl(t, &lv_font_montserrat_28, 0xFFFFFF, "--");
    lv_obj_align(wx_temp_lbl, LV_ALIGN_TOP_RIGHT, -16, 44);
    wx_cond_lbl = lbl(t, &lv_font_montserrat_14, COL_MUTED, wx_msg);
    lv_obj_align(wx_cond_lbl, LV_ALIGN_TOP_RIGHT, -16, 82);
    home_alert = pill(t, 448);
    lv_obj_set_pos(home_alert, 16, 116);
    lv_obj_add_flag(home_alert, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(home_alert, goto_warn_cb, LV_EVENT_CLICKED, NULL);
    struct { const char *name; uint32_t col; int page; } cd[6] = {
        { "TEMPERATURE", ACC_TEMP, P_TEMP }, { "HUMIDITY", ACC_HUM, P_HUM }, { "AIR QUALITY", ACC_AIR, P_AIR },
        { "SMOKE", ACC_SMK, P_SMOKE }, { "PRESSURE", ACC_PRES, P_PRES }, { "NETWORK", ACC_NET, P_WIFI },
    };
    for (int i = 0; i < 6; i++) {
        int x = 12 + (i % 3) * 156, y = 150 + (i / 3) * 80;
        lv_obj_t *c = card(t, x, y, 148, 72);
        lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(c, goto_page_cb, LV_EVENT_CLICKED, (void *)(intptr_t)cd[i].page);
        lv_obj_set_style_border_color(c, lv_color_hex(cd[i].col), LV_STATE_PRESSED);
        lv_obj_t *bar = lv_obj_create(c);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, 4, 50);
        lv_obj_set_pos(bar, 8, 11);
        lv_obj_set_style_radius(bar, 2, 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(bar, lv_color_hex(cd[i].col), 0);
        lv_obj_t *n = lbl(c, &lv_font_montserrat_12, cd[i].col, cd[i].name);
        lv_obj_set_pos(n, 20, 7);
        hc[i].val = lbl(c, &lv_font_montserrat_24, 0xFFFFFF, "--");
        lv_obj_set_pos(hc[i].val, 20, 22);
        hc[i].sub = lbl(c, &lv_font_montserrat_12, COL_MUTED, "");
        lv_obj_set_pos(hc[i].sub, 20, 52);
        lv_label_set_long_mode(hc[i].sub, LV_LABEL_LONG_DOT);
        lv_obj_set_width(hc[i].sub, 122);
        hc[i].c = c;
    }
}

// ---------- sensor pages: arc + trend chart + stats ----------
#define CHART_PTS 60
typedef struct {
    lv_obj_t *arc, *glow, *val, *unit, *pill, *chart, *mn, *av, *mx, *extra, *trend, *title, *capk[3];
    lv_chart_series_t *ser;
    float vmin, vmax, lo_alert, hi_alert, scale;
    uint32_t color; int dec;
    float buf[CHART_PTS]; int n, head; int64_t last_push;
} page_t;
static page_t pg[5];   // temp, humidity, pressure, air quality, smoke
static void gauge_page(lv_obj_t *tv, int col, const char *title, const char *unit,
                       float vmin, float vmax, float scale, int dec, uint32_t color, page_t *P)
{
    lv_obj_t *t = new_tile(tv, col, LV_DIR_LEFT | LV_DIR_RIGHT);
    P->vmin = vmin; P->vmax = vmax; P->scale = scale; P->dec = dec; P->color = color;
    // arc with a soft glow underneath (a wider, faint arc is far cheaper than a shadow)
    for (int g = 0; g < 2; g++) {
        lv_obj_t *a = lv_arc_create(t);
        lv_obj_set_size(a, 226, 226);
        lv_obj_set_pos(a, 8, 40);
        lv_arc_set_rotation(a, 135); lv_arc_set_bg_angles(a, 0, 270);
        lv_arc_set_range(a, (int)(vmin * scale), (int)(vmax * scale));
        lv_arc_set_value(a, (int)(vmin * scale));
        lv_obj_set_style_arc_width(a, g ? 16 : 28, LV_PART_MAIN);
        lv_obj_set_style_arc_width(a, g ? 16 : 28, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(a, lv_color_hex(g ? COL_TRACK : COL_BG), LV_PART_MAIN);
        lv_obj_set_style_arc_opa(a, g ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_arc_color(a, lv_color_hex(color), LV_PART_INDICATOR);
        lv_obj_set_style_arc_opa(a, g ? LV_OPA_COVER : LV_OPA_20, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(a, true, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(a, true, LV_PART_MAIN);
        lv_obj_remove_style(a, NULL, LV_PART_KNOB);
        lv_obj_clear_flag(a, LV_OBJ_FLAG_CLICKABLE);
        if (g) P->arc = a; else P->glow = a;
    }
    P->val = lbl(t, &lv_font_montserrat_48, 0xFFFFFF, "--");
    lv_obj_align(P->val, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_align_to(P->val, P->arc, LV_ALIGN_CENTER, 0, -14);
    P->unit = lbl(t, &lv_font_montserrat_16, COL_MUTED, unit);
    lv_obj_align_to(P->unit, P->arc, LV_ALIGN_CENTER, 0, 24);
    P->pill = pill(t, 170);
    lv_obj_align_to(P->pill, P->arc, LV_ALIGN_BOTTOM_MID, 0, -6);

    lv_obj_t *c = card(t, 244, 38, 226, 266);
    P->title = lbl(c, &lv_font_montserrat_24, color, title);
    lv_obj_set_pos(P->title, 12, 8);
    P->extra = lbl(c, &lv_font_montserrat_14, COL_TEXT, "");
    lv_obj_set_pos(P->extra, 12, 40);
    lv_label_set_long_mode(P->extra, LV_LABEL_LONG_DOT);
    lv_obj_set_width(P->extra, 204);
    P->chart = lv_chart_create(c);
    lv_obj_set_size(P->chart, 204, 92);
    lv_obj_set_pos(P->chart, 10, 62);
    lv_chart_set_type(P->chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(P->chart, CHART_PTS);
    lv_chart_set_div_line_count(P->chart, 3, 0);
    lv_obj_set_style_bg_opa(P->chart, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(P->chart, 0, 0);
    lv_obj_set_style_pad_all(P->chart, 2, 0);
    lv_obj_set_style_line_color(P->chart, lv_color_hex(COL_LINE), LV_PART_MAIN);
    lv_obj_set_style_line_width(P->chart, 3, LV_PART_ITEMS);
    lv_obj_set_style_size(P->chart, 0, LV_PART_INDICATOR);
    lv_obj_clear_flag(P->chart, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    P->ser = lv_chart_add_series(P->chart, lv_color_hex(color), LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_set_all_value(P->chart, P->ser, LV_CHART_POINT_NONE);
    lv_obj_t *cap = lbl(c, &lv_font_montserrat_12, COL_MUTED, "LAST 10 MIN");
    lv_obj_set_pos(cap, 12, 158);
    const char *nm[3] = { "MIN", "AVG", "MAX" };
    lv_obj_t **vals[3] = { &P->mn, &P->av, &P->mx };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *k = lbl(c, &lv_font_montserrat_12, COL_MUTED, nm[i]);
        lv_obj_set_pos(k, 12 + i * 70, 180);
        P->capk[i] = k;
        *vals[i] = lbl(c, &lv_font_montserrat_20, 0xFFFFFF, "--");
        lv_obj_set_pos(*vals[i], 12 + i * 70, 196);
    }
    P->trend = lbl(c, &lv_font_montserrat_14, COL_MUTED, "");
    lv_obj_set_pos(P->trend, 12, 232);
    lv_label_set_long_mode(P->trend, LV_LABEL_LONG_DOT);
    lv_obj_set_width(P->trend, 204);
}
static void arc_anim_cb(void *obj, int32_t v) { lv_arc_set_value((lv_obj_t *)obj, v); }
static void set_arc_animated(page_t *P, int target)
{
    if (lv_arc_get_value(P->arc) == target) return;
    lv_obj_t *arcs[2] = { P->arc, P->glow };
    for (int i = 0; i < 2; i++) {
        lv_anim_t a; lv_anim_init(&a);
        lv_anim_set_var(&a, arcs[i]);
        lv_anim_set_exec_cb(&a, arc_anim_cb);
        lv_anim_set_values(&a, lv_arc_get_value(arcs[i]), target);
        lv_anim_set_time(&a, 600);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    }
}
// feed the 10-minute chart: one point every 10 s
static void page_push(page_t *P, float v)
{
    int64_t now = esp_timer_get_time() / 1000;
    if (P->last_push && now - P->last_push < 10000) return;
    P->last_push = now;
    P->buf[P->head] = v; P->head = (P->head + 1) % CHART_PTS;
    if (P->n < CHART_PTS) P->n++;
    float lo = 1e9, hi = -1e9;
    for (int i = 0; i < P->n; i++) { if (P->buf[i] < lo) lo = P->buf[i]; if (P->buf[i] > hi) hi = P->buf[i]; }
    float pad = (hi - lo) * 0.2f + 1.0f / P->scale * 5;
    lv_chart_set_range(P->chart, LV_CHART_AXIS_PRIMARY_Y, (lv_coord_t)((lo - pad) * P->scale), (lv_coord_t)((hi + pad) * P->scale));
    lv_chart_set_next_value(P->chart, P->ser, (lv_coord_t)(v * P->scale));
}
static void page_stats(page_t *P, const char *unit_short)
{
    if (!P->n) return;
    float lo = 1e9, hi = -1e9, sum = 0;
    for (int i = 0; i < P->n; i++) { float x = P->buf[i]; sum += x; if (x < lo) lo = x; if (x > hi) hi = x; }
    char b[24];
    snprintf(b, sizeof(b), "%.*f", P->dec, lo); set_text(P->mn, b);
    snprintf(b, sizeof(b), "%.*f", P->dec, sum / P->n); set_text(P->av, b);
    snprintf(b, sizeof(b), "%.*f", P->dec, hi); set_text(P->mx, b);
    if (P->n >= 6) {
        int newest = (P->head - 1 + CHART_PTS) % CHART_PTS;
        int oldest = (P->head - P->n + CHART_PTS) % CHART_PTS;
        float d = P->buf[newest] - P->buf[oldest];
        float step = 1.0f;
        for (int i = 0; i < P->dec; i++) step /= 10.0f;
        if (d > step) { snprintf(b, sizeof(b), LV_SYMBOL_UP " Rising %+.*f%s", P->dec, d, unit_short); set_col(P->trend, COL_WARN); }
        else if (d < -step) { snprintf(b, sizeof(b), LV_SYMBOL_DOWN " Falling %+.*f%s", P->dec, d, unit_short); set_col(P->trend, ACC_HUM); }
        else { snprintf(b, sizeof(b), LV_SYMBOL_MINUS " Steady"); set_col(P->trend, COL_OK); }
        set_text(P->trend, b);
    } else { set_text(P->trend, "Collecting trend..."); set_col(P->trend, COL_MUTED); }
}
static void update_gauge(page_t *P, float value, const char *status, uint32_t status_col, bool alert)
{
    char b[16];
    snprintf(b, sizeof(b), "%.*f", P->dec, value);
    set_text(P->val, b);
    lv_obj_align_to(P->val, P->arc, LV_ALIGN_CENTER, 0, -14);
    float cv = value;
    if (cv < P->vmin) cv = P->vmin;
    if (cv > P->vmax) cv = P->vmax;
    set_arc_animated(P, (int)(cv * P->scale));
    set_arc_col(P->arc, alert ? COL_BAD : P->color);
    set_arc_col(P->glow, alert ? COL_BAD : P->color);
    pill_set(P->pill, status, alert ? COL_BAD : status_col);
    page_push(P, value);
}
// Qualitative gauge: a word instead of a number, arc full (red) when bad, empty when fine.
static void gauge_word(page_t *P, const char *word, const char *sub, const char *status, bool bad, bool push)
{
    set_text(P->val, word);
    lv_obj_align_to(P->val, P->arc, LV_ALIGN_CENTER, 0, -14);
    set_text(P->unit, sub);
    lv_obj_align_to(P->unit, P->arc, LV_ALIGN_CENTER, 0, 24);
    set_arc_animated(P, bad ? (int)(P->vmax * P->scale) : (int)(P->vmin * P->scale));
    set_arc_col(P->arc, bad ? COL_BAD : P->color);
    set_arc_col(P->glow, bad ? COL_BAD : P->color);
    pill_set(P->pill, status, bad ? COL_BAD : COL_OK);
    if (push) page_push(P, bad ? P->vmax : P->vmin);
}
static void gauge_fault(page_t *P, const char *msg, const char *detail, uint32_t col)
{
    set_text(P->val, "--");
    lv_obj_align_to(P->val, P->arc, LV_ALIGN_CENTER, 0, -14);
    lv_anim_del(P->arc, arc_anim_cb); lv_anim_del(P->glow, arc_anim_cb);
    int v0 = (int)(P->vmin * P->scale);
    if (lv_arc_get_value(P->arc) != v0) { lv_arc_set_value(P->arc, v0); lv_arc_set_value(P->glow, v0); }
    pill_set(P->pill, msg, col);
    set_text(P->extra, detail);
    set_col(P->extra, col);
}

// ---------- ETHERNET ----------
static lv_obj_t *eth_dot, *eth_state_lbl, *eth_kv[9];
static void eth_page(lv_obj_t *tv)
{
    lv_obj_t *t = new_tile(tv, P_ETH, LV_DIR_LEFT | LV_DIR_RIGHT);
    lv_obj_t *c1 = card(t, 10, 38, 224, 266);
    lv_obj_t *ti = lbl(c1, &lv_font_montserrat_24, ACC_NET, "Ethernet");
    lv_obj_set_pos(ti, 12, 8);
    eth_dot = dot(c1, 14);
    lv_obj_set_pos(eth_dot, 14, 50);
    start_pulse(eth_dot);
    eth_state_lbl = lbl(c1, &lv_font_montserrat_20, COL_MUTED, "Starting");
    lv_obj_set_pos(eth_state_lbl, 36, 44);
    const char *k1[4] = { "Speed", "Duplex", "Link changes", "RX frames" };
    for (int i = 0; i < 4; i++) eth_kv[i] = kv(c1, 92 + i * 40, k1[i]);
    lv_obj_t *c2 = card(t, 244, 38, 226, 266);
    lv_obj_t *t2 = lbl(c2, &lv_font_montserrat_20, COL_GOLD, "Addressing");
    lv_obj_set_pos(t2, 12, 10);
    const char *k2[5] = { "IP", "Mask", "Gateway", "DNS", "MAC" };
    for (int i = 0; i < 5; i++) eth_kv[4 + i] = kv(c2, 52 + i * 42, k2[i]);
}
static void update_eth(void)
{
    uint32_t c; const char *st;
    switch (eth_state) {
    case ETH_NO_CHIP:  c = COL_BAD;  st = "W5500 not found"; break;
    case ETH_NO_CABLE: c = COL_BAD;  st = "Cable unplugged"; break;
    case ETH_NO_IP:    c = COL_WARN; st = "Link up, no IP"; break;
    case ETH_UP:       c = COL_OK;   st = "Connected"; break;
    default:           c = COL_MUTED; st = "Starting"; break;
    }
    set_bg_col(eth_dot, c);
    kv_set(eth_state_lbl, st, c);
    char b[24];
    snprintf(b, sizeof(b), "%s", eth_speed ? (eth_speed == 100 ? "100 Mbps" : "10 Mbps") : "--"); set_text(eth_kv[0], b);
    set_text(eth_kv[1], eth_speed ? (eth_full_duplex ? "Full" : "Half") : "--");
    snprintf(b, sizeof(b), "%lu", (unsigned long)eth_link_changes); set_text(eth_kv[2], b);
    snprintf(b, sizeof(b), "%lu", (unsigned long)eth_rx_frames); set_text(eth_kv[3], b);
    set_text(eth_kv[4], net_ip); set_text(eth_kv[5], net_mask); set_text(eth_kv[6], net_gw);
    set_text(eth_kv[7], net_dns); set_text(eth_kv[8], net_mac);
}

// ---------- SWITCH (LLDP / CDP / FDP) ----------
static lv_obj_t *sw_pill, *sw_kv[6], *sw_hint;
static void switch_page(lv_obj_t *tv)
{
    lv_obj_t *t = new_tile(tv, P_SW, LV_DIR_LEFT | LV_DIR_RIGHT);
    lv_obj_t *c = card(t, 10, 38, 460, 266);
    lv_obj_t *ti = lbl(c, &lv_font_montserrat_24, ACC_NET, "Switch discovery");
    lv_obj_set_pos(ti, 12, 8);
    sw_pill = pill(c, 170);
    lv_obj_align(sw_pill, LV_ALIGN_TOP_RIGHT, -12, 10);
    const char *k[6] = { "Protocol", "Switch name", "Port", "VLAN", "Mode", "Management IP" };
    for (int i = 0; i < 6; i++) { sw_kv[i] = kv(c, 54 + i * 32, k[i]); lv_obj_set_width(sw_kv[i], 300); lv_obj_align(sw_kv[i], LV_ALIGN_TOP_RIGHT, -12, 53 + i * 32); }
    sw_hint = lbl(c, &lv_font_montserrat_14, COL_MUTED, "");
    lv_obj_set_pos(sw_hint, 12, 246);
}
static void update_switch(void)
{
    if (sw_found) pill_set(sw_pill, sw_proto, COL_OK);
    else if (!net_link) pill_set(sw_pill, "No Ethernet link", COL_BAD);
    else pill_set(sw_pill, "Listening...", COL_WARN);
    const char *v[6] = { sw_found ? sw_proto : "--", sw_found ? sw_name : "--", sw_found ? sw_port : "--",
                         sw_found ? sw_vlan : "--", sw_found ? sw_vmode : "--", sw_found ? sw_mgmt : "--" };
    for (int i = 0; i < 6; i++) set_text(sw_kv[i], v[i]);
    set_text(sw_hint, sw_found ? "Discovered from the switch's own announcements"
                               : (net_link ? "LLDP/CDP/FDP frames arrive every 30-60 s on managed switches"
                                           : "Plug the RJ45 into a managed switch port to identify it"));
}

// ---------- WI-FI page + network picker ----------
static lv_obj_t *wf_ssid, *wf_bar, *wf_sig, *wf_status;
static lv_obj_t *wm = NULL, *wm_list, *wm_title, *wm_ta, *wm_kb, *wm_msg, *wm_spin;
static char wm_sel_ssid[33];
static int64_t wm_close_at = 0;
static void wm_close(void) { if (wm) { lv_obj_del(wm); wm = NULL; } wm_close_at = 0; }
static void wm_close_cb(lv_event_t *e) { (void)e; wm_close(); }
static void wm_show_status(const char *txt, uint32_t col, bool spin)
{
    if (wm_list) { lv_obj_add_flag(wm_list, LV_OBJ_FLAG_HIDDEN); }
    if (wm_ta) { lv_obj_add_flag(wm_ta, LV_OBJ_FLAG_HIDDEN); }
    if (wm_kb) { lv_obj_add_flag(wm_kb, LV_OBJ_FLAG_HIDDEN); }
    lv_obj_clear_flag(wm_msg, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(wm_msg, txt);
    lv_obj_set_style_text_color(wm_msg, lv_color_hex(col), 0);
    if (spin) lv_obj_clear_flag(wm_spin, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(wm_spin, LV_OBJ_FLAG_HIDDEN);
}
static void wm_kb_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CANCEL) { wm_close(); return; }
    if (code == LV_EVENT_READY) {
        const char *pw = lv_textarea_get_text(wm_ta);
        wifi_try_connect(wm_sel_ssid, pw);
        char b[80]; snprintf(b, sizeof(b), "Connecting to %s ...", wm_sel_ssid);
        wm_show_status(b, COL_GOLD_HI, true);
    }
}
static void wm_eye_cb(lv_event_t *e)
{
    (void)e;
    lv_textarea_set_password_mode(wm_ta, !lv_textarea_get_password_mode(wm_ta));
}
static void wm_net_cb(lv_event_t *e)
{
    lv_obj_t *b = lv_event_get_target(e);
    bool open = (bool)(intptr_t)lv_event_get_user_data(e);
    const char *txt = lv_list_get_btn_text(wm_list, b);
    // button text is "SSID  (-55 dBm)": cut at the double space
    const char *cut = strstr(txt, "  ");
    int n = cut ? (int)(cut - txt) : (int)strlen(txt);
    if (n > 32) n = 32;
    memcpy(wm_sel_ssid, txt, n); wm_sel_ssid[n] = 0;
    if (open) {
        wifi_try_connect(wm_sel_ssid, "");
        char m[80]; snprintf(m, sizeof(m), "Connecting to %s ...", wm_sel_ssid);
        wm_show_status(m, COL_GOLD_HI, true);
        return;
    }
    lv_obj_add_flag(wm_list, LV_OBJ_FLAG_HIDDEN);
    char tl[80]; snprintf(tl, sizeof(tl), "Password for %s", wm_sel_ssid);
    lv_label_set_text(wm_title, tl);
    wm_ta = lv_textarea_create(wm);
    lv_textarea_set_one_line(wm_ta, true);
    lv_textarea_set_password_mode(wm_ta, true);
    lv_textarea_set_placeholder_text(wm_ta, "Wi-Fi password");
    lv_obj_set_size(wm_ta, 380, 44);
    lv_obj_set_pos(wm_ta, 10, 44);
    lv_obj_set_style_text_font(wm_ta, &lv_font_montserrat_20, 0);
    lv_obj_t *eye = btn(wm, 70, 44, LV_SYMBOL_EYE_OPEN, wm_eye_cb, NULL);
    lv_obj_set_pos(eye, 400, 44);
    wm_kb = lv_keyboard_create(wm);
    lv_obj_set_size(wm_kb, H_RES, 222);
    lv_obj_align(wm_kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(wm_kb, wm_ta);
    lv_obj_add_event_cb(wm_kb, wm_kb_cb, LV_EVENT_ALL, NULL);
}
#define SCAN_MAX 24
EXT_RAM_BSS_ATTR static wifi_ap_record_t scan_recs[SCAN_MAX];
static int scan_n = 0;
static uint32_t scan_gen = 0, wm_gen = 0;
static void scan_collect(void)                        // runs once per finished scan
{
    uint16_t n = SCAN_MAX;
    if (esp_wifi_scan_get_ap_records(&n, scan_recs) != ESP_OK) n = 0;
    scan_n = n;
    scan_gen++;
}
static void wm_fill_list(void)
{
    if (!wm || !wm_list) return;
    wm_gen = scan_gen;
    lv_obj_clean(wm_list);
    int n = scan_n;
    wifi_ap_record_t *recs = scan_recs;
    lv_label_set_text(wm_title, n ? "Choose a Wi-Fi network (2.4 GHz)" : "No networks found - tap Rescan");
    for (int i = 0; i < n; i++) {
        if (!recs[i].ssid[0]) continue;
        bool dup = false;                                      // one entry per SSID (strongest first)
        for (int j = 0; j < i; j++) if (strcmp((char *)recs[j].ssid, (char *)recs[i].ssid) == 0) dup = true;
        if (dup) continue;
        bool open = recs[i].authmode == WIFI_AUTH_OPEN;
        char b[80]; snprintf(b, sizeof(b), "%s  (%d dBm%s)", (char *)recs[i].ssid, recs[i].rssi, open ? ", open" : "");
        lv_obj_t *it = lv_list_add_btn(wm_list, open ? LV_SYMBOL_WIFI : LV_SYMBOL_KEYBOARD, b);
        lv_obj_set_style_text_font(it, &lv_font_montserrat_16, 0);
        lv_obj_set_style_bg_color(it, lv_color_hex(COL_CARD), 0);
        lv_obj_set_style_text_color(it, lv_color_hex(strcmp((char *)recs[i].ssid, wifi_cfg_ssid) == 0 ? COL_GOLD_HI : COL_TEXT), 0);
        lv_obj_add_event_cb(it, wm_net_cb, LV_EVENT_CLICKED, (void *)(intptr_t)open);
    }
}
static void wm_rescan_cb(lv_event_t *e) { (void)e; lv_label_set_text(wm_title, "Scanning..."); wifi_scan_start(); }
static void wifi_picker_open(lv_event_t *e)
{
    (void)e;
    if (wm) return;
    wm = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(wm);
    lv_obj_set_size(wm, H_RES, V_RES);
    lv_obj_set_style_bg_color(wm, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(wm, LV_OPA_COVER, 0);
    lv_obj_add_flag(wm, LV_OBJ_FLAG_CLICKABLE);
    wm_ta = NULL; wm_kb = NULL;
    wm_title = lbl(wm, &lv_font_montserrat_20, COL_GOLD_HI, "Scanning...");
    lv_obj_set_pos(wm_title, 12, 10);
    lv_obj_t *x = btn(wm, 40, 32, LV_SYMBOL_CLOSE, wm_close_cb, NULL);
    lv_obj_align(x, LV_ALIGN_TOP_RIGHT, -6, 4);
    lv_obj_t *r = btn(wm, 110, 32, LV_SYMBOL_REFRESH " Rescan", wm_rescan_cb, NULL);
    lv_obj_align(r, LV_ALIGN_TOP_RIGHT, -52, 4);
    wm_list = lv_list_create(wm);
    lv_obj_set_size(wm_list, 460, 268);
    lv_obj_set_pos(wm_list, 10, 44);
    lv_obj_set_style_bg_color(wm_list, lv_color_hex(COL_CARD2), 0);
    lv_obj_set_style_border_color(wm_list, lv_color_hex(COL_LINE), 0);
    wm_msg = lbl(wm, &lv_font_montserrat_20, COL_TEXT, "");
    lv_obj_set_width(wm_msg, 440);
    lv_obj_set_style_text_align(wm_msg, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(wm_msg, LV_ALIGN_CENTER, 0, 40);
    lv_obj_add_flag(wm_msg, LV_OBJ_FLAG_HIDDEN);
    wm_spin = lv_spinner_create(wm, 1000, 60);
    lv_obj_set_size(wm_spin, 60, 60);
    lv_obj_align(wm_spin, LV_ALIGN_CENTER, 0, -30);
    lv_obj_set_style_arc_color(wm_spin, lv_color_hex(COL_GOLD), LV_PART_INDICATOR);
    lv_obj_add_flag(wm_spin, LV_OBJ_FLAG_HIDDEN);
    wm_gen = scan_gen;
    wifi_scan_start();
}
static void tools_poll(void);
static void update_warn(void);
static void update_email(void);
// called from the LVGL loop
static void wifi_picker_poll(void)
{
    if (wifi_scan_done) { wifi_scan_done = false; scan_collect(); }
    tools_poll();
    if (!wm) return;
    if (wm_gen != scan_gen) wm_fill_list();
    int64_t now = esp_timer_get_time() / 1000;
    if (wifi_try == 2 && !wm_close_at) {
        char b[160]; snprintf(b, sizeof(b), LV_SYMBOL_OK " Connected to %s\nIP %s - saved", wifi_cfg_ssid, wifi_ip);
        wm_show_status(b, COL_OK, false);
        wm_close_at = now + 2500;
    } else if (wifi_try == 3 && !wm_close_at) {
        char b[160]; snprintf(b, sizeof(b), "Could not join %s\n(wrong password?)\nStaying on %s", wm_sel_ssid, wifi_cfg_ssid);
        wm_show_status(b, COL_BAD, false);
        wm_close_at = now + 4000;
    }
    if (wm_close_at && now > wm_close_at) { wifi_try = 0; wm_close(); }
}
#define wifi_reason_str wifi_reason_text
static lv_obj_t *wf_det[8], *wf_right[4];
static lv_obj_t *kv14(lv_obj_t *c, int y, const char *key)
{
    lv_obj_t *k = lbl(c, &lv_font_montserrat_14, COL_MUTED, key);
    lv_obj_set_pos(k, 12, y);
    lv_obj_t *v = lbl(c, &lv_font_montserrat_14, COL_TEXT, "--");
    lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
    lv_obj_set_width(v, 170);
    lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(v, LV_ALIGN_TOP_RIGHT, -12, y);
    return v;
}
static void wifi_page(lv_obj_t *tv)
{
    lv_obj_t *t = new_tile(tv, P_WIFI, LV_DIR_LEFT | LV_DIR_RIGHT);
    lv_obj_t *c = card(t, 10, 38, 300, 266);
    lv_obj_t *ti = lbl(c, &lv_font_montserrat_12, COL_MUTED, "CONNECTED NETWORK");
    lv_obj_set_pos(ti, 12, 8);
    wf_ssid = lbl(c, &lv_font_montserrat_24, ACC_HUM, "--");
    lv_obj_set_pos(wf_ssid, 12, 24);
    lv_label_set_long_mode(wf_ssid, LV_LABEL_LONG_DOT);
    lv_obj_set_width(wf_ssid, 276);
    wf_bar = lv_bar_create(c);
    lv_obj_set_size(wf_bar, 276, 8);
    lv_obj_set_pos(wf_bar, 12, 58);
    lv_bar_set_range(wf_bar, 0, 100);
    lv_obj_set_style_bg_color(wf_bar, lv_color_hex(0x2A2D36), LV_PART_MAIN);
    lv_obj_set_style_bg_color(wf_bar, lv_color_hex(COL_OK), LV_PART_INDICATOR);
    wf_sig = lbl(c, &lv_font_montserrat_14, COL_TEXT, "");
    lv_obj_set_pos(wf_sig, 12, 70);
    const char *k[8] = { "Channel", "Security", "Standard", "IP address", "Subnet", "Gateway", "DNS", "Access point" };
    for (int i = 0; i < 8; i++) wf_det[i] = kv14(c, 96 + i * 20, k[i]);
    lv_obj_t *c2 = card(t, 320, 38, 150, 266);
    lv_obj_t *b = btn(c2, 130, 44, LV_SYMBOL_WIFI "  Change", wifi_picker_open, NULL);
    lv_obj_set_pos(b, 10, 10);
    const char *rk[4] = { "SAVED NETWORK", "CONNECTED FOR", "DROPS / LAST", "WEB (OWN HOTSPOT)" };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *h = lbl(c2, &lv_font_montserrat_12, COL_MUTED, rk[i]);
        lv_obj_set_pos(h, 12, 62 + i * 44);
        wf_right[i] = lbl(c2, i == 3 ? &lv_font_montserrat_12 : &lv_font_montserrat_14, COL_TEXT, "--");
        lv_obj_set_pos(wf_right[i], 12, 77 + i * 44);
        lv_obj_set_width(wf_right[i], 130);
        lv_label_set_long_mode(wf_right[i], i == 3 ? LV_LABEL_LONG_WRAP : LV_LABEL_LONG_DOT);
    }
    wf_status = wf_right[0];
}
static void update_wifi(void)
{
    char b[80];
    if (wifi_conn) {
        wifi_update_info();
        kv_set(wf_ssid, wifi_ssid, ACC_HUM);
        int q = wifi_rssi <= -95 ? 0 : (wifi_rssi >= -45 ? 100 : (wifi_rssi + 95) * 2);
        lv_bar_set_value(wf_bar, q, LV_ANIM_OFF);
        uint32_t qc = wifi_rssi >= -60 ? COL_OK : (wifi_rssi >= -75 ? COL_WARN : COL_BAD);
        lv_obj_set_style_bg_color(wf_bar, lv_color_hex(qc), LV_PART_INDICATOR);
        snprintf(b, sizeof(b), "%d dBm  -  %d%%  -  %s", wifi_rssi, q,
                 wifi_rssi >= -60 ? "Excellent" : (wifi_rssi >= -67 ? "Good" : (wifi_rssi >= -75 ? "Fair" : "Weak")));
        kv_set(wf_sig, b, qc);
        snprintf(b, sizeof(b), "%d  (2.4 GHz)", wifi_chan); set_text(wf_det[0], b);
        set_text(wf_det[1], wifi_auth); set_text(wf_det[2], wifi_phy); set_text(wf_det[3], wifi_ip);
        set_text(wf_det[4], wifi_mask); set_text(wf_det[5], wifi_gw); set_text(wf_det[6], wifi_dns1); set_text(wf_det[7], wifi_bssid);
        int sec = (int)((esp_timer_get_time() / 1000 - wifi_since) / 1000);
        if (sec >= 3600) snprintf(b, sizeof(b), "%dh %02dm", sec / 3600, (sec / 60) % 60);
        else snprintf(b, sizeof(b), "%dm %02ds", sec / 60, sec % 60);
        set_text(wf_right[1], b);
    } else {
        snprintf(b, sizeof(b), "Connecting to %s", wifi_cfg_ssid);
        kv_set(wf_ssid, b, COL_WARN);
        lv_bar_set_value(wf_bar, 0, LV_ANIM_OFF);
        kv_set(wf_sig, wifi_reason ? wifi_reason_str(wifi_reason) : "Searching...", wifi_reason ? COL_BAD : COL_MUTED);
        for (int i = 0; i < 8; i++) set_text(wf_det[i], "--");
        set_text(wf_right[1], "--");
    }
    set_text(wf_right[0], wifi_cfg_ssid);
    snprintf(b, sizeof(b), "%d  /  %s", wifi_drops, wifi_drops ? wifi_reason_str(wifi_last_drop) : "none");
    set_text(wf_right[2], b);
    if (ap_on) set_text(wf_right[3], AP_SSID "\npass " AP_PASS "\nhttp://" AP_IP);
    else set_text(wf_right[3], "off");
}

// ---------- HUB page ----------
static lv_obj_t *hub_state, *hub_dot, *hub_kv[7], *hub_find_btn, *hub_find_lbl, *hub_res;
static lv_obj_t *hm = NULL, *hm_ta;
static void hub_set_addr(const char *a)
{
    strncpy(mqtt_uri, a, sizeof(mqtt_uri) - 1);
    mqtt_uri[sizeof(mqtt_uri) - 1] = 0;
    settings_save();
    mqtt_restart = true;
}
static void hub_found_cb(lv_event_t *e) { hub_set_addr((const char *)lv_event_get_user_data(e)); }
static void hub_find_cb(lv_event_t *e) { (void)e; hub_find_start(); }
static void hub_clear_cb(lv_event_t *e) { (void)e; hub_set_addr(""); }
static void hm_kb_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) hub_set_addr(lv_textarea_get_text(hm_ta));
    if (code == LV_EVENT_READY || code == LV_EVENT_CANCEL) { lv_obj_del_async(hm); hm = NULL; }
}
static void hub_enter_cb(lv_event_t *e)
{
    (void)e;
    if (hm) return;
    hm = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(hm);
    lv_obj_set_size(hm, H_RES, V_RES);
    lv_obj_set_style_bg_color(hm, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(hm, LV_OPA_COVER, 0);
    lv_obj_add_flag(hm, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *t = lbl(hm, &lv_font_montserrat_20, COL_GOLD_HI, "Hub (Raspberry Pi) address");
    lv_obj_set_pos(t, 12, 10);
    hm_ta = lv_textarea_create(hm);
    lv_textarea_set_one_line(hm_ta, true);
    lv_textarea_set_placeholder_text(hm_ta, "192.168.1.50  or  192.168.1.50:1883");
    lv_textarea_set_text(hm_ta, mqtt_uri);
    lv_obj_set_size(hm_ta, 460, 44);
    lv_obj_set_pos(hm_ta, 10, 44);
    lv_obj_set_style_text_font(hm_ta, &lv_font_montserrat_20, 0);
    lv_obj_t *kb = lv_keyboard_create(hm);
    lv_obj_set_size(kb, H_RES, 222);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_NUMBER);
    lv_keyboard_set_textarea(kb, hm_ta);
    lv_obj_add_event_cb(kb, hm_kb_cb, LV_EVENT_ALL, NULL);
}
static void hub_page(lv_obj_t *tv)
{
    lv_obj_t *t = new_tile(tv, P_HUB, LV_DIR_LEFT | LV_DIR_RIGHT);
    lv_obj_t *c = card(t, 10, 38, 270, 266);
    lv_obj_t *ti = lbl(c, &lv_font_montserrat_24, ACC_HUB, "Hub link");
    lv_obj_set_pos(ti, 12, 8);
    hub_dot = dot(c, 14);
    lv_obj_set_pos(hub_dot, 14, 52);
    hub_state = lbl(c, &lv_font_montserrat_20, COL_MUTED, "");
    lv_obj_set_pos(hub_state, 36, 46);
    const char *k[7] = { "Address", "Topic", "Delivered", "Last sent", "Hub latency", "Lost", "Web dashboard" };
    for (int i = 0; i < 7; i++) { hub_kv[i] = kv(c, 82 + i * 26, k[i]); lv_obj_set_width(hub_kv[i], 150); lv_obj_align(hub_kv[i], LV_ALIGN_TOP_RIGHT, -12, 81 + i * 26); }
    lv_obj_t *c2 = card(t, 290, 38, 180, 266);
    hub_find_btn = btn(c2, 160, 46, LV_SYMBOL_GPS " Find hub", hub_find_cb, NULL);
    lv_obj_set_pos(hub_find_btn, 10, 10);
    hub_find_lbl = lv_obj_get_child(hub_find_btn, 0);
    lv_obj_t *b2 = btn(c2, 160, 40, LV_SYMBOL_KEYBOARD " Enter address", hub_enter_cb, NULL);
    lv_obj_set_pos(b2, 10, 64);
    lv_obj_t *b3 = btn(c2, 160, 36, LV_SYMBOL_CLOSE " Disconnect", hub_clear_cb, NULL);
    lv_obj_set_pos(b3, 10, 112);
    hub_res = lv_obj_create(c2);
    lv_obj_remove_style_all(hub_res);
    lv_obj_set_size(hub_res, 160, 100);
    lv_obj_set_pos(hub_res, 10, 156);
    lv_obj_set_flex_flow(hub_res, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(hub_res, 4, 0);
}
static void update_hub(void)
{
    uint32_t c; const char *s;
    if (!mqtt_uri[0]) { c = COL_MUTED; s = "Not set up"; }
    else if (mqtt_conn) { c = COL_OK; s = "Connected"; }
    else { c = COL_WARN; s = "Connecting..."; }
    set_bg_col(hub_dot, c);
    kv_set(hub_state, s, c);
    kv_set(hub_kv[0], mqtt_uri[0] ? mqtt_uri : "--", COL_TEXT);
    set_text(hub_kv[1], MQTT_TOPIC);
    char b[32];
    snprintf(b, sizeof(b), "%lu", (unsigned long)mqtt_pub_count); set_text(hub_kv[2], b);
    if (mqtt_last_pub) {
        long ago = (long)(time(NULL) - mqtt_last_pub);
        snprintf(b, sizeof(b), "%lds ago", ago < 0 ? 0 : ago);
    } else strcpy(b, "--");
    set_text(hub_kv[3], b);
    // latency: last / average of the last 60 (ms); colour by how quick it is
    if (lat_hub.n) {
        uint32_t a = lat_avg(&lat_hub);
        snprintf(b, sizeof(b), "%lu ms  (avg %lu)", (unsigned long)lat_hub.last, (unsigned long)a);
        kv_set(hub_kv[4], b, a < 100 ? COL_OK : (a < 500 ? COL_WARN : COL_BAD));
    } else kv_set(hub_kv[4], mqtt_conn ? "measuring..." : "--", COL_MUTED);
    snprintf(b, sizeof(b), "%lu", (unsigned long)lat_hub.lost); kv_set(hub_kv[5], b, lat_hub.lost ? COL_WARN : COL_TEXT);
    if (lat_web.n) { snprintf(b, sizeof(b), "%lu ms round trip", (unsigned long)lat_avg(&lat_web)); kv_set(hub_kv[6], b, COL_TEXT); }
    else kv_set(hub_kv[6], "no browser open", COL_MUTED);
    static int shown = -1;
    if (hub_scan_state == 1) {
        snprintf(b, sizeof(b), "Scanning %d%%", hub_scan_progress);
        set_text(hub_find_lbl, b);
    } else {
        set_text(hub_find_lbl, LV_SYMBOL_GPS " Find hub");
        if (hub_scan_state == 2 && shown != hub_found_n) {
            shown = hub_found_n;
            lv_obj_clean(hub_res);
            if (!hub_found_n) {
                lv_obj_t *l = lbl(hub_res, &lv_font_montserrat_12, COL_BAD, "No hub found on port 1883.\nIs Mosquitto running?");
                (void)l;
            }
            for (int i = 0; i < hub_found_n; i++) {
                lv_obj_t *r = btn(hub_res, 160, 30, hub_found[i], hub_found_cb, hub_found[i]);
                lv_obj_set_style_border_color(r, lv_color_hex(ACC_HUB), 0);
            }
        }
    }
}

// ---------- SETTINGS ----------
enum { SB_BUZZ = 0, SB_BRIGHT, SB_UNITS, SB_SMOKE, SB_FAN, SB_SLEEP, SB_COLORS, SB_ROTATE, SB_CAL, SB_COUNT };
static lv_obj_t *set_lbl[SB_COUNT], *toffs_lbl, *hoffs_lbl, *poffs_lbl, *iaqoffs_lbl;
static const uint8_t SLEEP_OPTS[4] = { 0, 1, 5, 15 };
static void apply_brightness(void)
{
    if (!dim_ov) return;
    if (cfg.bright >= 100) lv_obj_add_flag(dim_ov, LV_OBJ_FLAG_HIDDEN);
    else {
        lv_obj_clear_flag(dim_ov, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_opa(dim_ov, (lv_opa_t)((100 - cfg.bright) * 230 / 100), 0);
    }
}
static void apply_units(void)
{
    page_t *P = &pg[0];
    if (cfg.units_c) { P->vmin = 0; P->vmax = 50; P->hi_alert = 30; P->lo_alert = 5; set_text(P->unit, "°C"); }
    else { P->vmin = 32; P->vmax = 122; P->hi_alert = 86; P->lo_alert = 41; set_text(P->unit, "°F"); }
    lv_anim_del(P->arc, NULL); lv_anim_del(P->glow, NULL);
    lv_arc_set_range(P->arc, (int)(P->vmin * P->scale), (int)(P->vmax * P->scale));
    lv_arc_set_range(P->glow, (int)(P->vmin * P->scale), (int)(P->vmax * P->scale));
    lv_arc_set_value(P->arc, (int)(P->vmin * P->scale));
    lv_arc_set_value(P->glow, (int)(P->vmin * P->scale));
    P->n = 0; P->head = 0; P->last_push = 0;
    lv_chart_set_all_value(P->chart, P->ser, LV_CHART_POINT_NONE);
}
static void settings_ui_sync(void)
{
    char b[40];
    snprintf(b, sizeof(b), "%s  Buzzer: %s", cfg.buzzer_on ? LV_SYMBOL_BELL : LV_SYMBOL_MUTE, cfg.buzzer_on ? "On" : "Muted"); set_text(set_lbl[SB_BUZZ], b);
    snprintf(b, sizeof(b), LV_SYMBOL_IMAGE "  Brightness: %d%%", cfg.bright); set_text(set_lbl[SB_BRIGHT], b);
    snprintf(b, sizeof(b), "°  Units: °%s", cfg.units_c ? "C" : "F"); set_text(set_lbl[SB_UNITS], b);
    snprintf(b, sizeof(b), LV_SYMBOL_WARNING "  Smoke: %s", SENS_NAME[cfg.smoke_sens]); set_text(set_lbl[SB_SMOKE], b);
    snprintf(b, sizeof(b), LV_SYMBOL_REFRESH "  Fan: %s", FAN_NAME[cfg.fan_mode]); set_text(set_lbl[SB_FAN], b);
    if (cfg.sleep_min) snprintf(b, sizeof(b), LV_SYMBOL_POWER "  Sleep: %d min", cfg.sleep_min);
    else snprintf(b, sizeof(b), LV_SYMBOL_POWER "  Sleep: Never");
    set_text(set_lbl[SB_SLEEP], b);
    snprintf(b, sizeof(b), LV_SYMBOL_EYE_OPEN "  Colors: %s", cfg.lcd_inv ? "Inverted" : "Normal"); set_text(set_lbl[SB_COLORS], b);
    snprintf(b, sizeof(b), LV_SYMBOL_LOOP "  Flip: %s", cfg.rot180 ? "On" : "Off"); set_text(set_lbl[SB_ROTATE], b);
    set_text(set_lbl[SB_CAL], LV_SYMBOL_EDIT "  Calibrate touch");
    snprintf(b, sizeof(b), "Temp adj %+.1f°F", temp_offset_f()); set_text(toffs_lbl, b);
    snprintf(b, sizeof(b), "Hum adj %+d%%", cfg.hoffs); set_text(hoffs_lbl, b);
    snprintf(b, sizeof(b), "Pres %+.2f inHg", pres_offset_inhg()); set_text(poffs_lbl, b);
    snprintf(b, sizeof(b), "IAQ adj %+d", iaq_offset()); set_text(iaqoffs_lbl, b);
    board_set_mute(!cfg.buzzer_on);
    apply_brightness();
}
static void set_btn_cb(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    switch (id) {
    case SB_BUZZ:   cfg.buzzer_on = !cfg.buzzer_on; board_set_mute(!cfg.buzzer_on); if (cfg.buzzer_on) PLAY(TUNE_UNMUTE, true); break;
    case SB_BRIGHT: cfg.bright = cfg.bright <= 25 ? 100 : cfg.bright - 25; break;
    case SB_UNITS:  cfg.units_c = !cfg.units_c; apply_units(); break;
    case SB_SMOKE:  cfg.smoke_sens = (cfg.smoke_sens + 1) % 3; break;
    case SB_FAN:    cfg.fan_mode = (cfg.fan_mode + 1) % 3; break;
    case SB_SLEEP: {
        int i = 0; while (i < 4 && SLEEP_OPTS[i] != cfg.sleep_min) i++;
        cfg.sleep_min = SLEEP_OPTS[(i + 1) % 4]; break;
    }
    case SB_COLORS: cfg.lcd_inv = !cfg.lcd_inv; apply_lcd_mode(); lv_obj_invalidate(lv_scr_act()); break;
    case SB_ROTATE: cfg.rot180 = !cfg.rot180; apply_lcd_mode(); lv_obj_invalidate(lv_scr_act()); break;
    case SB_CAL:    start_calibration(); return;
    }
    settings_save();
    settings_ui_sync();
}
// +/- rows: user data = (which << 8) | (delta & 0xFF)
// which 0 = temp (0.1 F), 1 = humidity (1 %), 2 = pressure (0.01 inHg), 3 = IAQ (5 points)
static void offs_cb(lv_event_t *e)
{
    int ud = (int)(intptr_t)lv_event_get_user_data(e);
    int d = (int8_t)(ud & 0xFF);
    int which = ud >> 8;
    if (which == 3) { int v = cfg.iaq_offs + d * 5; cfg.iaq_offs = (int16_t)(v < -200 ? -200 : (v > 200 ? 200 : v)); }
    else if (which == 2) { int v = cfg.poffs_x100 + d; cfg.poffs_x100 = (int16_t)(v < -150 ? -150 : (v > 150 ? 150 : v)); }
    else if (which == 1) { int v = cfg.hoffs + d; cfg.hoffs = (int8_t)(v < -20 ? -20 : (v > 20 ? 20 : v)); }
    else { int v = cfg.toffs_x10 + d; cfg.toffs_x10 = (int16_t)(v < -150 ? -150 : (v > 150 ? 150 : v)); }
    settings_save();
    settings_ui_sync();
}
static lv_obj_t *offs_row(lv_obj_t *list, int which, lv_obj_t **lblp)
{
    lv_obj_t *row = lv_obj_create(list);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, 224, 38);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    for (int k = 0; k < 2; k++) {
        int d = k ? 1 : -1;
        lv_obj_t *b = btn(row, 46, 38, k ? LV_SYMBOL_PLUS : LV_SYMBOL_MINUS, offs_cb, (void *)(intptr_t)((which << 8) | (d & 0xFF)));
        lv_obj_add_event_cb(b, offs_cb, LV_EVENT_LONG_PRESSED_REPEAT, (void *)(intptr_t)((which << 8) | (d & 0xFF)));
        lv_obj_align(b, k ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, 0, 0);
    }
    *lblp = lbl(row, &lv_font_montserrat_14, COL_TEXT, "");
    lv_obj_align(*lblp, LV_ALIGN_CENTER, 0, 0);
    return row;
}
static void restart_cb(lv_event_t *e) { (void)e; esp_restart(); }
static void bsec_state_clear(void);
static void relearn_cb(lv_event_t *e) { (void)e; bsec_state_clear(); esp_restart(); }   // forget the air baseline
static void buzz_test_cb(lv_event_t *e) { (void)e; PLAY(TUNE_BOOT, true); }
static void tool_sensors(void);
static void cal_tool_cb(lv_event_t *e) { (void)e; tool_sensors(); }
// shared 2-column button grid for the Settings and Calibration pages (sized to fit without scrolling)
static lv_obj_t *settings_grid(lv_obj_t *t)
{
    lv_obj_t *list = lv_obj_create(t);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, 464, 276);
    lv_obj_set_pos(list, 8, 36);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(list, 6, 0);
    lv_obj_set_style_pad_column(list, 8, 0);
    lv_obj_set_style_pad_ver(list, 4, 0);
    lv_obj_clear_flag(list, LV_OBJ_FLAG_SCROLLABLE);       // everything fits; no scrolling fights the page swipe
    return list;
}
// Page 1: device settings (12 buttons = 6 rows)
static void settings_page(lv_obj_t *tv)
{
    lv_obj_t *t = new_tile(tv, P_SET, LV_DIR_LEFT | LV_DIR_RIGHT);
    g_set_tile = t;
    lv_obj_t *list = settings_grid(t);
    for (int i = 0; i < SB_COUNT; i++) {
        lv_obj_t *b = btn(list, 224, 38, "", set_btn_cb, (void *)(intptr_t)i);
        set_lbl[i] = lv_obj_get_child(b, 0);
        lv_obj_align(set_lbl[i], LV_ALIGN_LEFT_MID, 12, 0);
    }
    btn(list, 224, 38, LV_SYMBOL_BELL "  Test buzzer", buzz_test_cb, NULL);
    btn(list, 224, 38, LV_SYMBOL_WIFI "  Change Wi-Fi", wifi_picker_open, NULL);
    lv_obj_t *r = btn(list, 224, 38, LV_SYMBOL_POWER "  Hold to restart", NULL, NULL);
    lv_obj_add_event_cb(r, restart_cb, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_set_style_border_color(r, lv_color_hex(COL_BAD), 0);
    settings_ui_sync();
}
// Page 2 (swipe right of Settings): sensor calibration
static void calibration_page(lv_obj_t *tv)
{
    lv_obj_t *t = new_tile(tv, P_CAL, LV_DIR_LEFT | LV_DIR_RIGHT);
    lv_obj_t *list = settings_grid(t);
    offs_row(list, 0, &toffs_lbl);
    offs_row(list, 1, &hoffs_lbl);
    offs_row(list, 2, &poffs_lbl);
    offs_row(list, 3, &iaqoffs_lbl);
    btn(list, 224, 38, LV_SYMBOL_SETTINGS "  Calibrate vs. meter", cal_tool_cb, NULL);
    lv_obj_t *rl = btn(list, 224, 38, LV_SYMBOL_REFRESH "  Hold: relearn air", NULL, NULL);
    lv_obj_add_event_cb(rl, relearn_cb, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_set_style_border_color(rl, lv_color_hex(COL_WARN), 0);
    lv_obj_t *n = lbl(list, &lv_font_montserrat_12, COL_MUTED,
        "Tap - / + to adjust, hold to repeat.  Temp 0.1 F  -  Hum 1 %  -  Pressure 0.01 inHg  -  IAQ 5 points.\n"
        "Match pressure to the weather report and IAQ to another BSEC monitor (only once Calibrated 3/3).\n"
        "Relearn air after moving the node to another room - it restarts and learns again.");
    lv_obj_set_width(n, 456);
    lv_label_set_long_mode(n, LV_LABEL_LONG_WRAP);
    settings_ui_sync();
}

// ---------- SYSTEM ----------
static lv_obj_t *sys_kv[14];
static void buzz_btn_cb(lv_event_t *e) { (void)e; board_beep_force(2, 150, 120); }
static void system_page(lv_obj_t *tv)
{
    lv_obj_t *t = new_tile(tv, P_SYS, LV_DIR_LEFT);
    lv_obj_t *c1 = card(t, 10, 38, 226, 266);
    lv_obj_t *t1 = lbl(c1, &lv_font_montserrat_20, COL_GOLD, "Hardware");
    lv_obj_set_pos(t1, 12, 8);
    const char *k1[7] = { "I2C mux", "Expander", "BME688", "Smoke", "Touch", "Fan", "Battery" };
    for (int i = 0; i < 7; i++) { sys_kv[i] = kv(c1, 44 + i * 31, k1[i]); lv_obj_set_width(sys_kv[i], 130); lv_obj_align(sys_kv[i], LV_ALIGN_TOP_RIGHT, -12, 43 + i * 31); }
    lv_obj_t *c2 = card(t, 244, 38, 226, 266);
    lv_obj_t *t2 = lbl(c2, &lv_font_montserrat_20, COL_GOLD, "Device");
    lv_obj_set_pos(t2, 12, 8);
    const char *k2[6] = { "Node", "Firmware", "Uptime", "Free RAM", "PSRAM free", "Ethernet" };
    for (int i = 0; i < 6; i++) { sys_kv[7 + i] = kv(c2, 44 + i * 30, k2[i]); lv_obj_set_width(sys_kv[7 + i], 120); lv_obj_align(sys_kv[7 + i], LV_ALIGN_TOP_RIGHT, -12, 43 + i * 30); }
    lv_obj_t *b = btn(c2, 200, 40, LV_SYMBOL_BELL "  Test buzzer", buzz_btn_cb, NULL);
    lv_obj_set_pos(b, 12, 218);
}
static void update_system(void)
{
    char b[40];
    kv_set(sys_kv[0], board_mux_ok() ? "OK" : "FAIL", board_mux_ok() ? COL_OK : COL_BAD);
    kv_set(sys_kv[1], board_mcp_ok() ? "OK" : "FAIL", board_mcp_ok() ? COL_OK : COL_BAD);
    if (bme_state == BME_OK) kv_set(sys_kv[2], bme_diag, COL_OK);
    else kv_set(sys_kv[2], bme_state == BME_SEARCHING ? "Searching" : bme_diag, bme_state == BME_SEARCHING ? COL_WARN : COL_BAD);
    if (smoke_state == SMOKE_OK) { snprintf(b, sizeof(b), "%d mV", smoke_mv); kv_set(sys_kv[3], b, smoke_alarm ? COL_BAD : COL_OK); }
    else kv_set(sys_kv[3], smoke_state_str(), smoke_state == SMOKE_WARMING ? COL_WARN : COL_BAD);
    snprintf(b, sizeof(b), "%s (%lu)", touch_ok ? "OK" : "--", (unsigned long)touch_count); kv_set(sys_kv[4], b, touch_ok ? COL_OK : COL_WARN);
    kv_set(sys_kv[5], board_fan_state() ? "Running" : "Off", board_fan_state() ? ACC_HUM : COL_MUTED);
    if (batt_mv > 2500) { snprintf(b, sizeof(b), "%.2f V", batt_mv / 1000.0f); kv_set(sys_kv[6], b, COL_TEXT); }
    else kv_set(sys_kv[6], "None", COL_MUTED);
    set_text(sys_kv[7], NODE_ID);
    set_text(sys_kv[8], "v" FW_VERSION);
    long up = (long)((esp_timer_get_time() - g_boot_us) / 1000000);
    snprintf(b, sizeof(b), "%ldd %ldh %02ldm", up / 86400, (up / 3600) % 24, (up / 60) % 60); set_text(sys_kv[9], b);
    snprintf(b, sizeof(b), "%u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024)); set_text(sys_kv[10], b);
    snprintf(b, sizeof(b), "%u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024)); set_text(sys_kv[11], b);
    const char *es = eth_state == ETH_UP ? "Connected" : (eth_state == ETH_NO_CHIP ? "No chip" : (eth_state == ETH_NO_IP ? "No IP" : "Unplugged"));
    kv_set(sys_kv[12], es, eth_state == ETH_UP ? COL_OK : COL_MUTED);
}

// ---------- weather icon ----------
static void draw_wx_icon(const char *cond)
{
    if (!wx_icon) return;
    static char last[16] = "~";
    if (strcmp(last, cond) == 0) return;
    strncpy(last, cond, sizeof(last) - 1);
    lv_obj_clean(wx_icon);
    uint32_t sun = 0xFFD24A, cloud = 0xC7CDD6, rain = 0x5BA8E0;
    bool isClear = strstr(cond, "Clear") != NULL;
    bool isRain = strstr(cond, "Rain") != NULL || strstr(cond, "Drizzle") != NULL;
    bool isStorm = strstr(cond, "Thunder") != NULL;
    if (isClear) {
        lv_obj_t *c = dot(wx_icon, 18); lv_obj_set_style_bg_color(c, lv_color_hex(sun), 0); lv_obj_center(c);
    } else {
        lv_obj_t *c = lv_obj_create(wx_icon); lv_obj_remove_style_all(c);
        lv_obj_set_size(c, 24, 13); lv_obj_set_style_radius(c, 7, 0);
        lv_obj_set_style_bg_color(c, lv_color_hex(cloud), 0); lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        lv_obj_align(c, LV_ALIGN_TOP_MID, 0, 3);
        if (isRain || isStorm) for (int i = 0; i < 3; i++) {
            lv_obj_t *d = lv_obj_create(wx_icon); lv_obj_remove_style_all(d);
            lv_obj_set_size(d, 2, 6); lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(d, lv_color_hex(isStorm ? sun : rain), 0);
            lv_obj_align(d, LV_ALIGN_BOTTOM_MID, (i - 1) * 7, -1);
        }
    }
}
static void update_clock(void)
{
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char buf[16], d[40];
    if (tm.tm_year < (2020 - 1900)) { strcpy(buf, "--:--"); d[0] = 0; }
    else {
        int h = tm.tm_hour, m = tm.tm_min, h12 = (h % 12 == 0) ? 12 : h % 12;
        snprintf(buf, sizeof(buf), "%d:%02d %s", h12, m, h < 12 ? "AM" : "PM");
        strftime(d, sizeof(d), "%A, %b %d", &tm);
    }
    set_text(tb_clock, buf);
    set_text(home_clock, buf);
    set_text(home_date, d);
}
static void update_weather(void)
{
    if (!wx_temp_lbl) return;
    if (!wx_valid) { set_text(wx_cond_lbl, wx_msg); return; }
    draw_wx_icon(wx_cond);
    char b[48]; snprintf(b, sizeof(b), "%d°F", wx_temp);
    set_text(wx_temp_lbl, b);
    snprintf(b, sizeof(b), "Orlando  %s", wx_cond);
    set_text(wx_cond_lbl, b);
}
static void tv_changed_cb(lv_event_t *e)
{
    lv_obj_t *tv = lv_event_get_target(e);
    lv_obj_t *act = lv_tileview_get_tile_act(tv);
    for (int i = 0; i < NPAGES; i++) if (lv_obj_get_child(tv, i) == act) { topbar_page(i); break; }
}

// ---------- TOOLS page: a grid of utilities (empty slots are placeholders for later) ----------
static lv_obj_t *tm = NULL, *tm_body, *tm_title, *tm_info;   // the open tool (full-screen modal)
static int tm_kind = 0;                                       // 1 wifi scan, 2 i2c, 3 touch, 4 screen, 5 sensor cal, 6 network test, 7 event detail, 8 e-mail setup, 9 camera, 10 face id
static uint32_t tm_gen = 0;
static void cam_tool_stop(void);
static void fid_stop(void);
static void tool_faceid(void);
static void tool_close(void) { if (tm_kind == 9) cam_tool_stop(); if (tm_kind == 10) fid_stop(); if (tm) { lv_obj_del(tm); tm = NULL; } tm_kind = 0; }
static void tool_close_cb(lv_event_t *e) { (void)e; tool_close(); }
static lv_obj_t *tool_modal(const char *title, int kind)
{
    tool_close();
    tm_kind = kind;
    tm = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(tm);
    lv_obj_set_size(tm, H_RES, V_RES);
    lv_obj_set_style_bg_color(tm, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(tm, LV_OPA_COVER, 0);
    lv_obj_add_flag(tm, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(tm, LV_OBJ_FLAG_SCROLLABLE);
    tm_title = lbl(tm, &lv_font_montserrat_20, COL_GOLD_HI, title);
    lv_obj_set_pos(tm_title, 12, 10);
    lv_obj_t *x = btn(tm, 40, 32, LV_SYMBOL_CLOSE, tool_close_cb, NULL);
    lv_obj_align(x, LV_ALIGN_TOP_RIGHT, -6, 4);
    tm_body = lv_obj_create(tm);
    lv_obj_remove_style_all(tm_body);
    lv_obj_set_size(tm_body, 460, 268);
    lv_obj_set_pos(tm_body, 10, 44);
    lv_obj_set_style_bg_color(tm_body, lv_color_hex(COL_CARD2), 0);
    lv_obj_set_style_bg_opa(tm_body, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(tm_body, lv_color_hex(COL_LINE), 0);
    lv_obj_set_style_border_width(tm_body, 1, 0);
    lv_obj_set_style_radius(tm_body, 12, 0);
    return tm_body;
}
// ---------- Camera test: live 320x240 view on the screen ----------
static lv_obj_t *cam_img, *cam_info, *cam_mir_lbl, *cam_flip_lbl, *cam_msg;
static lv_img_dsc_t cam_dsc;
static lv_timer_t *cam_tmr;
static uint32_t cam_seen;
static void cam_btns_sync(void)
{
    set_text(cam_mir_lbl, camera_mirror() ? "Mirror: On" : "Mirror: Off");
    set_text(cam_flip_lbl, camera_flip() ? "Flip: On" : "Flip: Off");
}
static void cam_mirror_cb(lv_event_t *e) { (void)e; camera_set_mirror(!camera_mirror()); cam_btns_sync(); }
static void cam_flip_cb(lv_event_t *e) { (void)e; camera_set_flip(!camera_flip()); cam_btns_sync(); }
static void cam_retry_cb(lv_event_t *e) { (void)e; camera_retry(); }
static void cam_tick(lv_timer_t *t)
{
    (void)t;
    char b[200];
    cam_state_t st = camera_state();
    if (st == CAM_OK) {
        uint32_t s = camera_preview_seq();
        if (cam_img && !lv_img_get_src(cam_img) && camera_preview_buf()) {   // buffer appeared after the tool opened
            cam_dsc.data = camera_preview_buf();
            lv_img_set_src(cam_img, &cam_dsc);
        }
        if (s != cam_seen && cam_img) { cam_seen = s; lv_obj_invalidate(cam_img); lv_obj_clear_flag(cam_img, LV_OBJ_FLAG_HIDDEN); }
        lv_obj_add_flag(cam_msg, LV_OBJ_FLAG_HIDDEN);
        snprintf(b, sizeof(b), LV_SYMBOL_OK " Camera OK\n\n%s\n\n%.1f fps\n%lu frames", camera_detail(), camera_fps(), (unsigned long)camera_frames());
        set_text(cam_info, b); set_col(cam_info, COL_OK);
    } else {                                        // the reason goes in the big picture area
        set_text(cam_info, st == CAM_FAILED ? LV_SYMBOL_WARNING " Camera failed\n\nPress Retry after\nchecking the board." : "Starting...");
        set_col(cam_info, st == CAM_FAILED ? COL_BAD : COL_WARN);
        lv_obj_clear_flag(cam_msg, LV_OBJ_FLAG_HIDDEN);
        set_text(cam_msg, camera_detail()); set_col(cam_msg, st == CAM_FAILED ? COL_BAD : COL_WARN);
    }
    lv_disp_trig_activity(NULL);                     // no screen sleep while looking at the camera
}
static void cam_tool_stop(void)
{
    camera_preview(false);
    if (cam_tmr) { lv_timer_del(cam_tmr); cam_tmr = NULL; }
    cam_img = NULL;
}
static void tool_camera(void)
{
    lv_obj_t *body = tool_modal("Camera test", 9);
    camera_start_async();                            // starts the camera AND allocates the preview buffer
    memset(&cam_dsc, 0, sizeof(cam_dsc));
    cam_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
    cam_dsc.header.w = CAM_W; cam_dsc.header.h = CAM_H;
    cam_dsc.data_size = CAM_W * CAM_H * 2;
    cam_dsc.data = camera_preview_buf();
    lv_obj_t *frame = lv_obj_create(body);           // black box behind the picture
    lv_obj_remove_style_all(frame);
    lv_obj_set_size(frame, CAM_W, CAM_H);
    lv_obj_set_pos(frame, 6, 14);
    lv_obj_set_style_bg_color(frame, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
    cam_img = lv_img_create(body);
    lv_obj_set_pos(cam_img, 6, 14);
    lv_obj_add_flag(cam_img, LV_OBJ_FLAG_HIDDEN);    // until the first frame arrives
    if (cam_dsc.data) lv_img_set_src(cam_img, &cam_dsc);
    cam_msg = lbl(body, &lv_font_montserrat_14, COL_WARN, "");
    lv_obj_set_pos(cam_msg, 16, 24);
    lv_obj_set_width(cam_msg, CAM_W - 20);
    lv_label_set_long_mode(cam_msg, LV_LABEL_LONG_WRAP);
    cam_info = lbl(body, &lv_font_montserrat_12, COL_TEXT, "Starting...");
    lv_obj_set_pos(cam_info, 334, 14);
    lv_obj_set_width(cam_info, 120);
    lv_label_set_long_mode(cam_info, LV_LABEL_LONG_WRAP);
    lv_obj_t *br = btn(body, 116, 38, LV_SYMBOL_REFRESH " Retry", cam_retry_cb, NULL);
    lv_obj_set_pos(br, 336, 122);
    lv_obj_t *bm = btn(body, 116, 38, "Mirror", cam_mirror_cb, NULL);
    lv_obj_set_pos(bm, 336, 168);
    cam_mir_lbl = lv_obj_get_child(bm, 0);
    lv_obj_t *bf = btn(body, 116, 38, "Flip", cam_flip_cb, NULL);
    lv_obj_set_pos(bf, 336, 214);
    cam_flip_lbl = lv_obj_get_child(bf, 0);
    cam_btns_sync();
    cam_seen = camera_preview_seq();
    camera_preview(true);
    cam_tmr = lv_timer_create(cam_tick, 66, NULL);  // ~15 checks a second
    cam_tick(NULL);
}
static void tool_rescan_cb(lv_event_t *e) { (void)e; set_text(tm_title, "Wi-Fi scan - scanning..."); wifi_scan_start(); }
static void tool_wifi_fill(void)
{
    tm_gen = scan_gen;
    lv_obj_clean(tm_body);
    char b[96];
    snprintf(b, sizeof(b), "Wi-Fi scan - %d network%s (2.4 GHz)", scan_n, scan_n == 1 ? "" : "s");
    set_text(tm_title, b);
    lv_obj_t *l = lv_list_create(tm_body);
    lv_obj_set_size(l, 458, 266);
    lv_obj_set_pos(l, 1, 1);
    lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(l, 0, 0);
    for (int i = 0; i < scan_n; i++) {
        wifi_ap_record_t *r = &scan_recs[i];
        snprintf(b, sizeof(b), "%-.24s   %d dBm   ch %d   %s", r->ssid[0] ? (char *)r->ssid : "(hidden)", r->rssi, r->primary, auth_str(r->authmode));
        lv_obj_t *it = lv_list_add_btn(l, LV_SYMBOL_WIFI, b);
        lv_obj_set_style_text_font(it, &lv_font_montserrat_14, 0);
        lv_obj_set_style_bg_color(it, lv_color_hex(COL_CARD), 0);
        lv_obj_set_style_text_color(it, lv_color_hex(r->rssi >= -60 ? COL_OK : (r->rssi >= -75 ? COL_WARN : COL_BAD)), 0);
    }
    if (!scan_n) { lv_obj_t *m = lbl(tm_body, &lv_font_montserrat_16, COL_MUTED, "Nothing heard. Tap " LV_SYMBOL_REFRESH " to scan again."); lv_obj_center(m); }
}
static void tool_wifi(void)
{
    tool_modal("Wi-Fi scan - scanning...", 1);
    lv_obj_t *r = btn(tm, 50, 32, LV_SYMBOL_REFRESH, tool_rescan_cb, NULL);
    lv_obj_align(r, LV_ALIGN_TOP_RIGHT, -52, 4);
    tm_gen = scan_gen;
    wifi_scan_start();
}
static void tool_i2c_again_cb(lv_event_t *e) { (void)e; set_text(tm_info, "Scanning the bus..."); i2c_scan_start(); }
static void tool_i2c(void)
{
    tool_modal("I2C scan", 2);
    lv_obj_t *r = btn(tm, 50, 32, LV_SYMBOL_REFRESH, tool_i2c_again_cb, NULL);
    lv_obj_align(r, LV_ALIGN_TOP_RIGHT, -52, 4);
    tm_info = lbl(tm_body, &lv_font_montserrat_16, COL_TEXT, "Scanning the bus...");
    lv_obj_set_pos(tm_info, 14, 12);
    lv_obj_set_width(tm_info, 430);
    lv_label_set_long_mode(tm_info, LV_LABEL_LONG_WRAP);
    lv_obj_t *h = lbl(tm_body, &lv_font_montserrat_12, COL_MUTED, "Expect: mux 70, MCP 20 (ch0), BME 76/77 (ch1)");
    lv_obj_align(h, LV_ALIGN_BOTTOM_LEFT, 14, -10);
    i2c_scan_ready = false;
    i2c_scan_start();
}
#define TT_DOTS 40
static lv_obj_t *tt_dots[TT_DOTS];
static int tt_i = 0;
static void tool_touch_cb(lv_event_t *e)
{
    lv_point_t p;
    lv_indev_get_point(lv_indev_get_act(), &p);
    lv_obj_t *d = tt_dots[tt_i++ % TT_DOTS];
    lv_obj_clear_flag(d, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(d, p.x - 5, p.y - 5);
    char b[48]; snprintf(b, sizeof(b), "x %d   y %d", p.x, p.y);
    set_text(tm_info, b);
    (void)e;
}
static void tool_recal_cb(lv_event_t *e) { (void)e; tool_close(); start_calibration(); }
static void tool_touch(void)
{
    tool_modal("Touch test", 3);
    lv_obj_add_flag(tm_body, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(tm, tool_touch_cb, LV_EVENT_PRESSING, NULL);
    for (int i = 0; i < 4; i++) {                       // targets at the corners and centre-ish
        static const int T[4][2] = { { 30, 60 }, { 450, 60 }, { 30, 290 }, { 450, 290 } };
        lv_obj_t *c = lv_obj_create(tm); lv_obj_remove_style_all(c);
        lv_obj_set_size(c, 18, 18); lv_obj_set_pos(c, T[i][0] - 9, T[i][1] - 9);
        lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_color(c, lv_color_hex(COL_GOLD), 0); lv_obj_set_style_border_width(c, 2, 0);
        lv_obj_clear_flag(c, LV_OBJ_FLAG_CLICKABLE);
    }
    for (int i = 0; i < TT_DOTS; i++) {
        tt_dots[i] = dot(tm, 10);
        lv_obj_set_style_bg_color(tt_dots[i], lv_color_hex(ACC_HUM), 0);
        lv_obj_add_flag(tt_dots[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(tt_dots[i], LV_OBJ_FLAG_CLICKABLE);
    }
    tt_i = 0;
    tm_info = lbl(tm, &lv_font_montserrat_16, COL_MUTED, "Touch the gold circles - dots should land inside");
    lv_obj_align(tm_info, LV_ALIGN_CENTER, 0, 0);
    lv_obj_t *r = btn(tm, 150, 32, LV_SYMBOL_EDIT " Recalibrate", tool_recal_cb, NULL);
    lv_obj_align(r, LV_ALIGN_TOP_RIGHT, -52, 4);
}
// Sensor calibration: dial in what the reference thermometer/hygrometer shows, then Save.
static float sc_ref_t = 0, sc_ref_h = 0;               // reference, display units (F or C) and %RH
static lv_obj_t *sc_ref_lbl[2], *sc_now_lbl[2], *sc_off_lbl;
static float c_to_unit(float c) { return cfg.units_c ? c : C2F(c); }
static void sc_update(void)
{
    char b[64];
    snprintf(b, sizeof(b), "%.1f°%s", sc_ref_t, cfg.units_c ? "C" : "F"); set_text(sc_ref_lbl[0], b);
    snprintf(b, sizeof(b), "%.0f%%", sc_ref_h); set_text(sc_ref_lbl[1], b);
    if (s_valid) {
        snprintf(b, sizeof(b), "SENTRY now %.1f°%s", c_to_unit(s_temp), cfg.units_c ? "C" : "F"); set_text(sc_now_lbl[0], b);
        snprintf(b, sizeof(b), "SENTRY now %.0f%%", s_hum); set_text(sc_now_lbl[1], b);
    }
    snprintf(b, sizeof(b), "Current offsets: %+.1f°F   %+d%% RH", temp_offset_f(), cfg.hoffs); set_text(sc_off_lbl, b);
}
static void sc_adj_cb(lv_event_t *e)
{
    int ud = (int)(intptr_t)lv_event_get_user_data(e);
    int d = (int8_t)(ud & 0xFF);
    if (ud >> 8) { sc_ref_h += d; if (sc_ref_h < 0) sc_ref_h = 0; if (sc_ref_h > 100) sc_ref_h = 100; }
    else sc_ref_t += d * 0.1f;
    sc_update();
}
static void sc_save_cb(lv_event_t *e)
{
    (void)e;
    if (!s_valid) { set_text(sc_off_lbl, "No BME688 reading yet - try again in a few seconds"); return; }
    float ref_c = cfg.units_c ? sc_ref_t : (sc_ref_t - 32.0f) * 5.0f / 9.0f;
    float toff_f = (ref_c - s_temp_raw) * 9.0f / 5.0f;
    int tx10 = (int)lroundf(toff_f * 10.0f);
    cfg.toffs_x10 = (int16_t)(tx10 < -150 ? -150 : (tx10 > 150 ? 150 : tx10));
    float tc2 = s_temp_raw + temp_offset_f() * 5.0f / 9.0f;
    float rh_dp = s_hum_raw * sat_vp(s_temp_raw) / sat_vp(tc2);   // humidity after the temperature fix
    int ho = (int)lroundf(sc_ref_h - rh_dp);
    cfg.hoffs = (int8_t)(ho < -20 ? -20 : (ho > 20 ? 20 : ho));
    settings_save();
    settings_ui_sync();
    if (clock_ok()) { cal_ts = (uint32_t)time(NULL); ev_save(); }
    sc_update();
    set_text(sc_now_lbl[0], LV_SYMBOL_OK " Saved");
    PLAY(TUNE_UNMUTE, false);
}
static void sc_reset_cb(lv_event_t *e)
{
    (void)e;
    cfg.toffs_x10 = 0; cfg.hoffs = 0;
    settings_save(); settings_ui_sync(); sc_update();
}
static void tool_sensors(void)
{
    lv_obj_t *body = tool_modal("Calibrate sensors", 5);
    sc_ref_t = s_valid ? roundf(c_to_unit(s_temp) * 10) / 10 : (cfg.units_c ? 22.0f : 72.0f);
    sc_ref_h = s_valid ? roundf(s_hum) : 50;
    lv_obj_t *h = lbl(body, &lv_font_montserrat_14, COL_MUTED, "Set these to what your reference meter shows:");
    lv_obj_set_pos(h, 14, 10);
    const char *nm[2] = { "TEMPERATURE", "HUMIDITY" };
    uint32_t ac[2] = { ACC_TEMP, ACC_HUM };
    for (int i = 0; i < 2; i++) {
        lv_obj_t *c = card(body, 10 + i * 222, 34, 214, 150);
        lv_obj_t *n = lbl(c, &lv_font_montserrat_14, ac[i], nm[i]);
        lv_obj_set_pos(n, 12, 8);
        sc_ref_lbl[i] = lbl(c, &lv_font_montserrat_24, 0xFFFFFF, "");
        lv_obj_align(sc_ref_lbl[i], LV_ALIGN_TOP_MID, 0, 40);
        for (int k = 0; k < 2; k++) {
            int d = k ? 1 : -1;
            void *ud = (void *)(intptr_t)((i << 8) | (d & 0xFF));
            lv_obj_t *b = btn(c, 44, 44, k ? LV_SYMBOL_PLUS : LV_SYMBOL_MINUS, sc_adj_cb, ud);
            lv_obj_add_event_cb(b, sc_adj_cb, LV_EVENT_LONG_PRESSED_REPEAT, ud);
            lv_obj_set_pos(b, k ? 160 : 8, 32);
        }
        sc_now_lbl[i] = lbl(c, &lv_font_montserrat_14, COL_MUTED, "SENTRY now --");
        lv_obj_set_pos(sc_now_lbl[i], 12, 90);
        lv_obj_t *step = lbl(c, &lv_font_montserrat_12, 0x6A6F78, i ? "1 % per tap, hold to repeat" : "0.1° per tap, hold to repeat");
        lv_obj_set_pos(step, 12, 118);
    }
    sc_off_lbl = lbl(body, &lv_font_montserrat_14, COL_TEXT, "");
    lv_obj_set_pos(sc_off_lbl, 14, 194);
    lv_obj_t *sv = btn(body, 200, 44, LV_SYMBOL_SAVE "  Save calibration", sc_save_cb, NULL);
    lv_obj_set_pos(sv, 10, 218);
    lv_obj_add_style(sv, &st_btn_pr, 0);
    lv_obj_t *rs = btn(body, 120, 44, LV_SYMBOL_REFRESH " Zero", sc_reset_cb, NULL);
    lv_obj_set_pos(rs, 220, 218);
    sc_update();
}
// Network tests (DHCP / DNS / Ping / Internet) run in a background task; the report streams in.
static int nt_which = 0;
static uint32_t nt_seen = 0;
static const char *NT_TITLE[5] = { "", "DHCP test", "DNS test", "Ping test", "Internet check" };
static void nt_again_cb(lv_event_t *e) { (void)e; if (!nt_busy) { set_text(tm_info, "Running..."); net_test_start(nt_which); } }
static void tool_net(int which)
{
    lv_obj_t *body = tool_modal(NT_TITLE[which], 6);
    nt_which = which;
    lv_obj_t *r = btn(tm, 50, 32, LV_SYMBOL_REFRESH, nt_again_cb, NULL);
    lv_obj_align(r, LV_ALIGN_TOP_RIGHT, -52, 4);
    lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);
    tm_info = lbl(body, &lv_font_montserrat_14, COL_TEXT, which == NT_DHCP ? "Running... (Wi-Fi drops for a moment while the lease renews)" : "Running...");
    lv_obj_set_pos(tm_info, 14, 10);
    lv_obj_set_width(tm_info, 430);
    lv_label_set_long_mode(tm_info, LV_LABEL_LONG_WRAP);
    nt_seen = nt_ver;
    net_test_start(which);
}
static void nt_poll(void)
{
    if (tm_kind != 6 || nt_seen == nt_ver) return;
    nt_seen = nt_ver;
    static char b[900];
    nt_copy(b, sizeof(b));
    if (!b[0]) return;
    set_text(tm_info, b);
    // tint the report when anything failed
    lv_obj_set_style_text_color(tm_info, lv_color_hex(strstr(b, "FAIL") ? 0xFFB0B0 : COL_TEXT), 0);
}
static const uint32_t SCR_COLS[] = { 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFFFF, 0x808080, 0x000000 };
static int st_i = 0;
static void tool_screen_cb(lv_event_t *e)
{
    (void)e;
    if (++st_i >= (int)(sizeof(SCR_COLS) / sizeof(SCR_COLS[0]))) { tool_close(); return; }
    lv_obj_set_style_bg_color(tm, lv_color_hex(SCR_COLS[st_i]), 0);
    char b[48]; snprintf(b, sizeof(b), "tap for next  -  %d / %d", st_i + 1, (int)(sizeof(SCR_COLS) / sizeof(SCR_COLS[0])));
    set_text(tm_info, b);
    lv_obj_set_style_text_color(tm_info, lv_color_hex(SCR_COLS[st_i] == 0xFFFFFF || SCR_COLS[st_i] == 0x808080 ? 0x000000 : 0x808080), 0);
}
static void tool_screen(void)
{
    tool_close();
    tm_kind = 4; st_i = 0;
    tm = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(tm);
    lv_obj_set_size(tm, H_RES, V_RES);
    lv_obj_set_style_bg_color(tm, lv_color_hex(SCR_COLS[0]), 0);
    lv_obj_set_style_bg_opa(tm, LV_OPA_COVER, 0);
    lv_obj_add_flag(tm, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tm, tool_screen_cb, LV_EVENT_CLICKED, NULL);
    tm_info = lbl(tm, &lv_font_montserrat_14, 0x808080, "tap for next  -  1 / 6");
    lv_obj_align(tm_info, LV_ALIGN_BOTTOM_MID, 0, -8);
}
static void tool_open_cb(lv_event_t *e)
{
    switch ((int)(intptr_t)lv_event_get_user_data(e)) {
    case 1: tool_wifi(); break;
    case 2: tool_i2c(); break;
    case 3: tool_touch(); break;
    case 4: tool_screen(); break;
    case 5: tool_sensors(); break;
    case 6: tool_net(NT_DHCP); break;
    case 7: tool_net(NT_DNS); break;
    case 8: tool_net(NT_PING); break;
    case 9: tool_net(NT_NET); break;
    case 10: tool_camera(); break;
    case 11: tool_faceid(); break;
    default: break;
    }
}
static void tools_poll(void)
{
    if (!tm) return;
    if (tm_kind == 1 && tm_gen != scan_gen) tool_wifi_fill();
    nt_poll();
    if (tm_kind == 5) { static uint32_t t = 0; if (lv_tick_elaps(t) > 2000) { t = lv_tick_get(); sc_update(); } }
    if (tm_kind == 2 && i2c_scan_ready) { i2c_scan_ready = false; set_text(tm_info, i2c_scan_out[0] ? i2c_scan_out : "No reply from the bus"); }
}
static void tools_page(lv_obj_t *tv)
{
    lv_obj_t *t = new_tile(tv, P_TOOLS, LV_DIR_LEFT | LV_DIR_RIGHT);
    // id = tool_open_cb case; network tools first, then hardware. 4 columns x 3 rows.
    static const struct { int id; const char *icon, *name, *sub; uint32_t col; } T[11] = {
        { 1, LV_SYMBOL_WIFI,     "Wi-Fi scan", "Nearby networks",   ACC_HUM },
        { 6, LV_SYMBOL_LOOP,     "DHCP",       "Lease + renewal",   ACC_NET },
        { 7, LV_SYMBOL_LIST,     "DNS",        "Name lookups",      ACC_HUB },
        { 8, LV_SYMBOL_SHUFFLE,  "Ping",       "Gateway, 1.1.1.1",  ACC_PRES },
        { 9, LV_SYMBOL_UPLOAD,   "Internet",   "Online? Portal?",   COL_GOLD },
        { 2, LV_SYMBOL_DRIVE,    "I2C scan",   "Board devices",     ACC_AIR },
        { 10, LV_SYMBOL_EYE_OPEN, "Camera",    "OV5640 live view",  0x3DFFD0 },
        { 11, LV_SYMBOL_EYE_CLOSE, "Face ID",  "Enrol / unlock",    COL_GOLD_HI },
        { 5, LV_SYMBOL_SETTINGS, "Calibrate",  "Temp / humidity",   ACC_TEMP },
        { 3, LV_SYMBOL_EDIT,     "Touch test", "Tap accuracy",      ACC_SMK },
        { 4, LV_SYMBOL_IMAGE,    "Screen",     "Colors, pixels",    0xB08CFF },
    };
    for (int i = 0; i < 11; i++) {
        lv_obj_t *c = card(t, 8 + (i % 4) * 117, 36 + (i / 4) * 92, 111, 86);
        lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_border_color(c, lv_color_hex(COL_GOLD), LV_STATE_PRESSED);
        lv_obj_set_style_bg_color(c, lv_color_hex(0x221E14), LV_STATE_PRESSED);
        lv_obj_add_event_cb(c, tool_open_cb, LV_EVENT_CLICKED, (void *)(intptr_t)T[i].id);
        lv_obj_t *ic = lbl(c, &lv_font_montserrat_20, T[i].col, T[i].icon);
        lv_obj_set_pos(ic, 10, 8);
        lv_obj_t *n = lbl(c, &lv_font_montserrat_16, COL_TEXT, T[i].name);
        lv_obj_set_pos(n, 10, 36);
        lv_obj_t *sb = lbl(c, &lv_font_montserrat_12, COL_MUTED, T[i].sub);
        lv_obj_set_pos(sb, 10, 60);
        lv_label_set_long_mode(sb, LV_LABEL_LONG_DOT);
        lv_obj_set_width(sb, 95);
    }
}

// ---------- WARNINGS page: active issues, history, preventive maintenance ----------
static uint32_t sev_col(int sev) { return sev >= SEV_CRIT ? COL_BAD : (sev == SEV_WARN ? COL_WARN : ACC_HUM); }
static const char *sev_icon(int sev) { return sev >= SEV_CRIT ? LV_SYMBOL_WARNING : (sev == SEV_WARN ? LV_SYMBOL_BELL : LV_SYMBOL_EYE_OPEN); }
static lv_obj_t *wn_tab[3], *wn_body;
static int wn_cur = 0;
static uint32_t wn_seen = 0;
static uint32_t wn_built_ms = 0;
static void dur_str(uint32_t secs, char *b, size_t n)
{
    if (secs < 60) snprintf(b, n, "%lus", (unsigned long)secs);
    else if (secs < 3600) snprintf(b, n, "%lum", (unsigned long)(secs / 60));
    else if (secs < 86400) snprintf(b, n, "%luh %02lum", (unsigned long)(secs / 3600), (unsigned long)(secs / 60 % 60));
    else snprintf(b, n, "%lud %luh", (unsigned long)(secs / 86400), (unsigned long)(secs / 3600 % 24));
}
static void ev_detail_open(int slot);
static void ev_row_cb(lv_event_t *e) { ev_detail_open((int)(intptr_t)lv_event_get_user_data(e)); }
static lv_obj_t *wn_text(lv_obj_t *p, const lv_font_t *f, uint32_t col, const char *t, int w)
{
    lv_obj_t *l = lbl(p, f, col, t);
    lv_obj_set_width(l, w);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    return l;
}
// one row: severity bar, title, when / value, status on the right
static void wn_row(int slot, bool show_status)
{
    ev_t *e = ev_slot(slot);
    if (!e) return;
    char tm[32], v[48], st[48], b[96];
    ev_fmt_time(e->t, e->flags & EVF_SYNC, tm, sizeof(tm));
    bool active = !(e->flags & EVF_CLEARED);
    ev_fmt_val(e, active ? e->val : e->peak, v, sizeof(v));
    lv_obj_t *r = lv_obj_create(wn_body);
    lv_obj_remove_style_all(r);
    lv_obj_add_style(r, &st_card, 0);
    lv_obj_set_size(r, 440, 50);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(r, lv_color_hex(0x221E14), LV_STATE_PRESSED);
    lv_obj_add_event_cb(r, ev_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)slot);
    lv_obj_t *bar = lv_obj_create(r);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, 4, 34); lv_obj_set_pos(bar, 8, 8);
    lv_obj_set_style_radius(bar, 2, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(sev_col(e->sev)), 0);
    lv_obj_set_style_bg_opa(bar, active ? LV_OPA_COVER : LV_OPA_40, 0);
    lv_obj_t *ti = lbl(r, &lv_font_montserrat_16, active ? COL_TEXT : COL_MUTED, EVI[e->type].title);
    lv_obj_set_pos(ti, 20, 5);
    snprintf(b, sizeof(b), "%s%s%s", tm, v[0] ? "   " : "", v);
    lv_obj_t *sub = lbl(r, &lv_font_montserrat_12, COL_MUTED, b);
    lv_obj_set_pos(sub, 20, 28);
    if (active) {
        uint8_t sy; uint32_t now = ev_now(&sy);
        char d[20]; dur_str(sy == (e->flags & EVF_SYNC) && now >= e->t ? now - e->t : 0, d, sizeof(d));
        snprintf(st, sizeof(st), "%s  %s", SEV_NAME[e->sev], d);
    } else if (show_status) {
        char c[32]; ev_fmt_time(e->t_clr, e->flags & EVF_CSYNC, c, sizeof(c));
        snprintf(st, sizeof(st), e->t_clr ? "cleared %s" : "closed (restart)", c);
    } else st[0] = 0;
    lv_obj_t *sl = lbl(r, &lv_font_montserrat_12, active ? sev_col(e->sev) : 0x6A6F78, st);
    lv_obj_align(sl, LV_ALIGN_RIGHT_MID, -12, 0);
}
static void wn_empty(const char *icon, uint32_t col, const char *big, const char *small)
{
    lv_obj_t *c = lv_obj_create(wn_body);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, 440, 150);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *i = lbl(c, &lv_font_montserrat_48, col, icon);
    lv_obj_align(i, LV_ALIGN_TOP_MID, 0, 6);
    lv_obj_t *b = lbl(c, &lv_font_montserrat_20, COL_TEXT, big);
    lv_obj_align(b, LV_ALIGN_TOP_MID, 0, 66);
    lv_obj_t *s2 = wn_text(c, &lv_font_montserrat_14, COL_MUTED, small, 420);
    lv_obj_set_style_text_align(s2, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s2, LV_ALIGN_TOP_MID, 0, 98);
}
// maintenance card: title line + labelled paragraphs
static void wn_maint_card(const char *head, uint32_t col, const char *k1, const char *v1, const char *k2, const char *v2, const char *k3, const char *v3)
{
    lv_obj_t *c = lv_obj_create(wn_body);
    lv_obj_remove_style_all(c);
    lv_obj_add_style(c, &st_card, 0);
    lv_obj_set_width(c, 440);
    lv_obj_set_height(c, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(c, 10, 0);
    lv_obj_set_style_pad_row(c, 4, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_border_color(c, lv_color_hex(col), 0);
    wn_text(c, &lv_font_montserrat_16, col, head, 418);
    const char *k[3] = { k1, k2, k3 }, *v[3] = { v1, v2, v3 };
    for (int i = 0; i < 3; i++) {
        if (!k[i]) continue;
        char b[420]; snprintf(b, sizeof(b), "#%06lX %s#  %s", (unsigned long)COL_GOLD_HI, k[i], v[i]);
        lv_obj_t *l = wn_text(c, &lv_font_montserrat_14, COL_TEXT, b, 418);
        lv_label_set_recolor(l, true);
    }
}
static void wn_build(void)
{
    wn_seen = ev_ver; wn_built_ms = lv_tick_get();
    lv_obj_clean(wn_body);
    for (int i = 0; i < 3; i++) {
        bool on = i == wn_cur;
        lv_obj_set_style_bg_color(wn_tab[i], lv_color_hex(on ? COL_GOLD : 0x221E14), 0);
        lv_obj_set_style_bg_grad_color(wn_tab[i], lv_color_hex(on ? 0xA8842F : 0x15130D), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(wn_tab[i], 0), lv_color_hex(on ? 0x000000 : COL_GOLD_HI), 0);
    }
    char b[200];
    snprintf(b, sizeof(b), "Active  %d", ev_active_count(SEV_INFO)); set_text(lv_obj_get_child(wn_tab[0], 0), b);
    if (wn_cur == 0) {                                          // ACTIVE
        int n = 0;
        for (int i = 1; i < EV_COUNT; i++) if (ev_act[i].on && ev_slot(ev_act[i].slot)) { wn_row(ev_act[i].slot, true); n++; }
        if (!n) {
            ev_t *last = ev_get(0);
            if (last) {
                char tm[32]; ev_fmt_time(last->t, last->flags & EVF_SYNC, tm, sizeof(tm));
                snprintf(b, sizeof(b), "Last issue: %s at %s. Everything is being watched - you will get a pop-up%s.",
                         EVI[last->type].title, tm, email_ready() && em_cfg.on ? " and an e-mail" : "");
            } else snprintf(b, sizeof(b), "Nothing logged yet. Temperature, humidity, air, smoke, sensors, Wi-Fi and hub are being watched.");
            wn_empty(LV_SYMBOL_OK, COL_OK, "No active issues", b);
        }
    } else if (wn_cur == 1) {                                   // HISTORY
        for (int k = 0; k < ev_n; k++) wn_row((ev_head - 1 - k + EV_LOG_N) % EV_LOG_N, true);
        if (!ev_n) wn_empty(LV_SYMBOL_LIST, COL_MUTED, "History is empty", "Every issue is logged here with the time it started and cleared.");
    } else {                                                    // MAINTENANCE
        maint_t m[EV_COUNT];
        int n = maint_list(m, EV_COUNT);
        for (int i = 0; i < n; i++) {
            const ev_info_t *I = &EVI[m[i].type];
            char head[96], seen[120];
            snprintf(head, sizeof(head), "%s  %s", m[i].urgency == 2 ? LV_SYMBOL_WARNING " STEP IN NOW:" : LV_SYMBOL_BELL " CHECK THIS WEEK:", I->title);
            snprintf(seen, sizeof(seen), "%d time%s in 24 h, %d in 7 days", m[i].n24, m[i].n24 == 1 ? "" : "s", m[i].n7);
            if (m[i].hour >= 0) {
                int h12 = m[i].hour % 12 ? m[i].hour % 12 : 12;
                char x[48]; snprintf(x, sizeof(x), ", usually around %d %s", h12, m[i].hour < 12 ? "AM" : "PM");
                strncat(seen, x, sizeof(seen) - strlen(seen) - 1);
            }
            wn_maint_card(head, m[i].urgency == 2 ? COL_BAD : COL_WARN, "Seen:", seen, "Check:", I->check, "Fix:", I->fix);
        }
        if (!n) wn_maint_card(LV_SYMBOL_OK "  No recurring problems", COL_OK, "Rule:", "a problem that repeats 3+ times in a week (or 2+ in a day) shows up here with what to check and how to fix it.", NULL, NULL, NULL, NULL);
        // routine checks
        char cal[120], net[120], up[120], mail[120];
        if (cal_ts && clock_ok()) {
            int days = (int)((time(NULL) - cal_ts) / 86400);
            snprintf(cal, sizeof(cal), "last done %d day%s ago%s", days, days == 1 ? "" : "s", days > 90 ? " - DUE: compare with a reference thermometer" : " - OK");
        } else snprintf(cal, sizeof(cal), "check against a reference thermometer every 3 months (Tools > Calibrate)");
        snprintf(net, sizeof(net), "%s, %d drop%s this week%s", wifi_conn ? (wifi_rssi >= -67 ? "signal good" : "signal weak") : "offline",
                 ev_recent(EV_WIFI_DOWN, 7 * 86400), ev_recent(EV_WIFI_DOWN, 7 * 86400) == 1 ? "" : "s", wifi_conn && wifi_rssi < -75 ? " - move the node or add an AP" : "");
        snprintf(up, sizeof(up), "%d unexpected restart%s this week%s", ev_recent(EV_REBOOT, 7 * 86400), ev_recent(EV_REBOOT, 7 * 86400) == 1 ? "" : "s",
                 ev_recent(EV_REBOOT, 7 * 86400) >= 2 ? " - check the power supply" : "");
        snprintf(mail, sizeof(mail), "%s", email_ready() ? (em_cfg.on ? "set up - you get e-mails away from the device" : "set up but turned OFF")
                                                         : "not set up - you will only see issues on this screen");
        wn_maint_card(LV_SYMBOL_SETTINGS "  Routine checks", COL_GOLD, "Calibration:", cal, "Smoke sensor:",
                      "clean the MQ-2 mesh and test with canned smoke every 6 months", "Wi-Fi:", net);
        wn_maint_card(LV_SYMBOL_SETTINGS "  Node health", COL_GOLD, "Power:", up, "E-mail alerts:", mail, NULL, NULL);
    }
}
static void wn_tab_cb(lv_event_t *e) { wn_cur = (int)(intptr_t)lv_event_get_user_data(e); wn_build(); }
static void wn_clear_cb(lv_event_t *e) { (void)e; ev_clear_log(); wn_build(); }
static void warn_page(lv_obj_t *tv)
{
    lv_obj_t *t = new_tile(tv, P_WARN, LV_DIR_LEFT | LV_DIR_RIGHT);
    const char *nm[3] = { "Active", LV_SYMBOL_LIST " History", LV_SYMBOL_SETTINGS " Maintenance" };
    int w[3] = { 110, 120, 156 }, x = 10;
    for (int i = 0; i < 3; i++) {
        wn_tab[i] = btn(t, w[i], 32, nm[i], wn_tab_cb, (void *)(intptr_t)i);
        lv_obj_set_pos(wn_tab[i], x, 36);
        x += w[i] + 6;
    }
    lv_obj_t *cl = btn(t, 50, 32, LV_SYMBOL_TRASH, NULL, NULL);       // hold to clear the log
    lv_obj_set_pos(cl, 420, 36);
    lv_obj_set_style_border_color(cl, lv_color_hex(COL_BAD), 0);
    lv_obj_add_event_cb(cl, wn_clear_cb, LV_EVENT_LONG_PRESSED, NULL);
    wn_body = lv_obj_create(t);
    lv_obj_remove_style_all(wn_body);
    lv_obj_set_size(wn_body, 460, 234);
    lv_obj_set_pos(wn_body, 10, 74);
    lv_obj_set_flex_flow(wn_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(wn_body, 6, 0);
    lv_obj_set_style_pad_bottom(wn_body, 14, 0);
    lv_obj_set_scroll_dir(wn_body, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(wn_body, LV_SCROLLBAR_MODE_OFF);
    wn_build();
}
static void update_warn(void)
{
    if (cur_page != P_WARN) return;
    if (wn_seen != ev_ver || lv_tick_elaps(wn_built_ms) > 30000) wn_build();   // live durations every 30 s
}
// detail view: everything about one event + what to do
static void ev_detail_open(int slot)
{
    ev_t *e = ev_slot(slot);
    if (!e) return;
    const ev_info_t *I = &EVI[e->type];
    lv_obj_t *body = tool_modal(I->title, 7);
    lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(body, 12, 0);
    lv_obj_set_style_pad_row(body, 6, 0);
    char tm[32], tc[32], v[48], pk[48], b[300];
    ev_fmt_time(e->t, e->flags & EVF_SYNC, tm, sizeof(tm));
    ev_fmt_val(e, e->val, v, sizeof(v));
    ev_fmt_val(e, e->peak, pk, sizeof(pk));
    bool active = !(e->flags & EVF_CLEARED);
    if (active) snprintf(tc, sizeof(tc), "still active");
    else if (e->t_clr) ev_fmt_time(e->t_clr, e->flags & EVF_CSYNC, tc, sizeof(tc));
    else snprintf(tc, sizeof(tc), "node restarted");
    snprintf(b, sizeof(b), "#%06lX %s#   started %s   -   %s", (unsigned long)sev_col(e->sev), SEV_NAME[e->sev], tm,
             active ? "STILL ACTIVE" : tc);
    lv_obj_t *l = wn_text(body, &lv_font_montserrat_16, COL_TEXT, b, 430); lv_label_set_recolor(l, true);
    if (v[0]) { snprintf(b, sizeof(b), "Value at start: %s     Worst: %s", v, pk); wn_text(body, &lv_font_montserrat_14, COL_TEXT, b, 430); }
    snprintf(b, sizeof(b), "Happened %d time%s in 24 h, %d in 7 days, %d total", ev_recent(e->type, 86400),
             ev_recent(e->type, 86400) == 1 ? "" : "s", ev_recent(e->type, 7 * 86400), ev_total[e->type]);
    wn_text(body, &lv_font_montserrat_14, COL_MUTED, b, 430);
    const char *k[3] = { "WHAT TO CHECK", "HOW TO FIX", "WHEN TO STEP IN" }, *t3[3] = { I->check, I->fix, I->when };
    for (int i = 0; i < 3; i++) {
        wn_text(body, &lv_font_montserrat_12, COL_GOLD_HI, k[i], 430);
        wn_text(body, &lv_font_montserrat_14, COL_TEXT, t3[i], 430);
    }
}

// ---------- toast: pops up when a new issue starts ----------
static lv_obj_t *toast = NULL;
static lv_timer_t *toast_tmr = NULL;
static int toast_slot = -1;
static void toast_hide(void) { if (toast) { lv_obj_del(toast); toast = NULL; } if (toast_tmr) { lv_timer_del(toast_tmr); toast_tmr = NULL; } }
static void toast_tmr_cb(lv_timer_t *t) { (void)t; toast_tmr = NULL; if (toast) { lv_obj_del(toast); toast = NULL; } }
static void toast_cb(lv_event_t *e) { (void)e; int s = toast_slot; toast_hide(); ui_goto(P_WARN); if (s >= 0) ev_detail_open(s); }
static void ui_ev_notify(int slot)
{
    ev_t *e = ev_slot(slot);
    if (!e || !tb_page) return;
    if (e->sev == SEV_INFO) return;                              // info goes to the log only
    if (e->type != EV_TEMP_HIGH && e->type != EV_TEMP_LOW && e->type != EV_HUM_HIGH && e->type != EV_HUM_LOW &&
        e->type != EV_AIR_POOR && e->type != EV_SMOKE) PLAY(BEEP_WARN, false);   // sensor alarms already have their own beep code
    toast_hide();
    toast_slot = slot;
    toast = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(toast);
    lv_obj_set_size(toast, 456, 58);
    lv_obj_align(toast, LV_ALIGN_BOTTOM_MID, 0, -16);
    lv_obj_set_style_radius(toast, 14, 0);
    lv_obj_set_style_bg_color(toast, lv_color_hex(0x15161B), 0);
    lv_obj_set_style_bg_opa(toast, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(toast, 2, 0);
    lv_obj_set_style_border_color(toast, lv_color_hex(sev_col(e->sev)), 0);
    lv_obj_clear_flag(toast, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(toast, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(toast, toast_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ic = lbl(toast, &lv_font_montserrat_24, sev_col(e->sev), sev_icon(e->sev));
    lv_obj_align(ic, LV_ALIGN_LEFT_MID, 14, 0);
    char b[160], tm[32], v[48];
    snprintf(b, sizeof(b), "%s  -  %s", SEV_NAME[e->sev], EVI[e->type].title);
    lv_obj_t *t1 = lbl(toast, &lv_font_montserrat_16, COL_TEXT, b);
    lv_obj_set_pos(t1, 52, 8);
    ev_fmt_time(e->t, e->flags & EVF_SYNC, tm, sizeof(tm));
    ev_fmt_val(e, e->val, v, sizeof(v));
    snprintf(b, sizeof(b), "%s%s%s   -   tap for details", tm, v[0] ? "   " : "", v);
    lv_obj_t *t2 = lbl(toast, &lv_font_montserrat_12, COL_MUTED, b);
    lv_obj_set_pos(t2, 52, 32);
    toast_tmr = lv_timer_create(toast_tmr_cb, e->sev >= SEV_CRIT ? 60000 : 12000, NULL);
    lv_timer_set_repeat_count(toast_tmr, 1);
    lv_disp_trig_activity(NULL);                                 // wake the screen
    ev_ver++;
}

// ---------- EMAIL ALERTS page ----------
static lv_obj_t *em_kv[6], *em_pill, *em_tg[3];
static void em_toggle_cb(lv_event_t *e)
{
    switch ((int)(intptr_t)lv_event_get_user_data(e)) {
    case 0: em_cfg.on = !em_cfg.on; break;
    case 1: em_cfg.level = em_cfg.level == 1 ? 2 : 1; break;
    case 2: em_cfg.resolved = !em_cfg.resolved; break;
    }
    email_save();
}
static void em_test_cb(lv_event_t *e) { (void)e; if (email_ready()) { ev_email_test(); em_state = 1; } }
// set-up wizard: 3 steps, one keyboard
static int ew_step = 0;
static lv_obj_t *ew_ta, *ew_hint;
static char ew_user[64], ew_to[64];
static void ew_show(void)
{
    static const char *T[3] = { "Step 1/3 - Gmail address that SENDS", "Step 2/3 - Gmail App Password", "Step 3/3 - Send alerts TO" };
    static const char *H[3] = {
        "Alerts are sent from this Gmail account (a spare one is fine).",
        "Not your normal password: Google Account > Security > 2-Step Verification > App passwords. Make one called SENTRY, type the 16 letters.",
        "Where the alerts should go - any e-mail address (your phone's mail app gets them instantly)." };
    set_text(tm_title, T[ew_step]);
    set_text(ew_hint, H[ew_step]);
    lv_textarea_set_password_mode(ew_ta, ew_step == 1);
    lv_textarea_set_text(ew_ta, ew_step == 0 ? em_user : (ew_step == 1 ? "" : (em_to[0] ? em_to : ew_user)));
    lv_textarea_set_placeholder_text(ew_ta, ew_step == 1 ? (em_pass[0] ? "(saved - leave empty to keep)" : "abcd efgh ijkl mnop") : "name@gmail.com");
}
static void ew_gmail_cb(lv_event_t *e) { (void)e; if (ew_step != 1 && !strchr(lv_textarea_get_text(ew_ta), '@')) lv_textarea_add_text(ew_ta, "@gmail.com"); }
static void ew_kb_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CANCEL) { tool_close(); return; }
    if (code != LV_EVENT_READY) return;
    const char *t = lv_textarea_get_text(ew_ta);
    if (ew_step == 0) { if (!strchr(t, '@')) { set_text(ew_hint, "#FF6060 That is not an e-mail address.#"); lv_label_set_recolor(ew_hint, true); return; }
                        strncpy(ew_user, t, sizeof(ew_user) - 1); ew_user[sizeof(ew_user) - 1] = 0; }
    if (ew_step == 1) { if (t[0]) email_set_pass(t); else if (!em_pass[0]) return; }
    if (ew_step == 2) {
        if (!strchr(t, '@')) return;
        strncpy(ew_to, t, sizeof(ew_to) - 1); ew_to[sizeof(ew_to) - 1] = 0;
        strcpy(em_user, ew_user); strcpy(em_to, ew_to);
        strcpy(em_host, "smtp.gmail.com"); em_port = 465; em_cfg.on = 1;
        email_save();
        tool_close();
        ev_email_test();                                         // prove it works right away
        em_state = 1;
        return;
    }
    ew_step++;
    ew_show();
}
static void em_setup_cb(lv_event_t *e)
{
    (void)e;
    lv_obj_t *body = tool_modal("", 8);
    lv_obj_add_flag(body, LV_OBJ_FLAG_HIDDEN);
    ew_step = 0;
    strncpy(ew_user, em_user, sizeof(ew_user) - 1);
    ew_ta = lv_textarea_create(tm);
    lv_textarea_set_one_line(ew_ta, true);
    lv_obj_set_size(ew_ta, 330, 42);
    lv_obj_set_pos(ew_ta, 10, 44);
    lv_obj_set_style_text_font(ew_ta, &lv_font_montserrat_16, 0);
    lv_obj_t *g = btn(tm, 120, 42, "@gmail.com", ew_gmail_cb, NULL);
    lv_obj_set_pos(g, 350, 44);
    ew_hint = lbl(tm, &lv_font_montserrat_12, COL_MUTED, "");
    lv_obj_set_pos(ew_hint, 12, 90);
    lv_obj_set_width(ew_hint, 456);
    lv_label_set_long_mode(ew_hint, LV_LABEL_LONG_WRAP);
    lv_obj_t *kb = lv_keyboard_create(tm);
    lv_obj_set_size(kb, H_RES, 190);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, ew_ta);
    lv_obj_add_event_cb(kb, ew_kb_cb, LV_EVENT_ALL, NULL);
    ew_show();
}
static void email_page(lv_obj_t *tv)
{
    lv_obj_t *t = new_tile(tv, P_EMAIL, LV_DIR_LEFT | LV_DIR_RIGHT);
    lv_obj_t *c = card(t, 10, 38, 300, 266);
    lv_obj_t *ti = lbl(c, &lv_font_montserrat_12, COL_MUTED, "E-MAIL ALERTS");
    lv_obj_set_pos(ti, 12, 8);
    em_pill = pill(c, 276);
    lv_obj_set_pos(em_pill, 12, 28);
    const char *k[6] = { "Send to", "From", "Server", "Sent", "Last e-mail", "Result" };
    for (int i = 0; i < 6; i++) em_kv[i] = kv14(c, 66 + i * 22, k[i]);
    lv_obj_t *n = lbl(c, &lv_font_montserrat_12, COL_MUTED, "Max 1 e-mail per issue every 15 min, 30 a day. Gmail needs an App Password (Set up explains).");
    lv_obj_set_pos(n, 12, 206);
    lv_obj_set_width(n, 276);
    lv_label_set_long_mode(n, LV_LABEL_LONG_WRAP);
    lv_obj_t *c2 = card(t, 320, 38, 150, 266);
    lv_obj_t *b1 = btn(c2, 130, 44, LV_SYMBOL_EDIT "  Set up", em_setup_cb, NULL);
    lv_obj_set_pos(b1, 10, 10);
    lv_obj_t *b2 = btn(c2, 130, 44, LV_SYMBOL_ENVELOPE "  Send test", em_test_cb, NULL);
    lv_obj_set_pos(b2, 10, 60);
    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = btn(c2, 130, 44, "", em_toggle_cb, (void *)(intptr_t)i);
        lv_obj_set_pos(b, 10, 112 + i * 50);
        em_tg[i] = lv_obj_get_child(b, 0);
        lv_obj_set_style_text_font(em_tg[i], &lv_font_montserrat_14, 0);
    }
}
static void update_email(void)
{
    if (cur_page != P_EMAIL) return;
    char b[96];
    if (!email_ready()) pill_set(em_pill, LV_SYMBOL_CLOSE "  Not set up - tap Set up", COL_BAD);
    else if (!em_cfg.on) pill_set(em_pill, LV_SYMBOL_MUTE "  Set up, alerts OFF", COL_MUTED);
    else if (em_state == 1) pill_set(em_pill, LV_SYMBOL_UPLOAD "  Sending...", COL_GOLD);
    else if (em_state == 3) pill_set(em_pill, LV_SYMBOL_WARNING "  Last e-mail failed", COL_BAD);
    else if (!wifi_conn) pill_set(em_pill, LV_SYMBOL_WARNING "  Waiting for Wi-Fi", COL_WARN);
    else pill_set(em_pill, LV_SYMBOL_OK "  Ready - alerts are live", COL_OK);
    set_text(em_kv[0], em_to[0] ? em_to : "--");
    set_text(em_kv[1], em_user[0] ? em_user : "--");
    snprintf(b, sizeof(b), "%s:%d", em_host, em_port); set_text(em_kv[2], b);
    snprintf(b, sizeof(b), "%lu ok  /  %lu failed", (unsigned long)em_sent, (unsigned long)em_failed); set_text(em_kv[3], b);
    if (em_last_time) { char tm[32]; ev_fmt_time(em_last_time, clock_ok(), tm, sizeof(tm)); set_text(em_kv[4], tm); }
    else set_text(em_kv[4], "never");
    kv_set(em_kv[5], em_state == 3 ? em_last_err : (em_state == 2 ? "delivered" : (em_state == 1 ? "sending" : "--")),
           em_state == 3 ? COL_BAD : (em_state == 2 ? COL_OK : COL_TEXT));
    snprintf(b, sizeof(b), LV_SYMBOL_BELL "  Alerts: %s", em_cfg.on ? "On" : "Off"); set_text(em_tg[0], b);
    snprintf(b, sizeof(b), LV_SYMBOL_WARNING "  %s", em_cfg.level == 1 ? "Warn + Crit" : "Critical only"); set_text(em_tg[1], b);
    snprintf(b, sizeof(b), LV_SYMBOL_OK "  Resolved: %s", em_cfg.resolved ? "On" : "Off"); set_text(em_tg[2], b);
}

// ---------- boot splash: SENTRY knight crest ----------
static bool ui_modal_open(void) { return wm != NULL || hm != NULL || tm != NULL || cal_step >= 0; }
static void splash_done_cb(lv_anim_t *a) { lv_obj_del((lv_obj_t *)a->var); }
static void ty_anim_cb(void *o, int32_t v) { lv_obj_set_style_translate_y((lv_obj_t *)o, (lv_coord_t)v, 0); }
static void tx_anim_cb(void *o, int32_t v) { lv_obj_set_style_translate_x((lv_obj_t *)o, (lv_coord_t)v, 0); }
static void w_anim_cb(void *o, int32_t v) { lv_obj_set_width((lv_obj_t *)o, (lv_coord_t)v); }
static void splash_anim(lv_obj_t *o, lv_anim_exec_xcb_t cb, int32_t from, int32_t to, uint32_t delay, uint32_t time)
{
    lv_anim_t a; lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_delay(&a, delay);
    lv_anim_set_time(&a, time);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
    cb(o, from);
}
static void make_splash(void)
{
    lv_obj_t *ov = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(ov);
    lv_obj_set_size(ov, H_RES, V_RES);
    lv_obj_set_style_bg_color(ov, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(ov, LV_OPA_COVER, 0);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_CLICKABLE);              // swallow taps while it shows

    lv_obj_t *k = lv_img_create(ov);                         // knight crest, left
    lv_img_set_src(k, &knight_img);
    lv_obj_align(k, LV_ALIGN_LEFT_MID, 36, -8);
    splash_anim(k, ty_anim_cb, 40, 0, 0, 500);
    splash_anim(k, opa_anim_cb, LV_OPA_TRANSP, LV_OPA_COVER, 0, 500);

    lv_obj_t *t = lbl(ov, &lv_font_montserrat_48, COL_GOLD_HI, "SENTRY");   // wordmark, right
    lv_obj_set_style_text_letter_space(t, 6, 0);
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 214, -34);
    splash_anim(t, tx_anim_cb, 40, 0, 250, 450);
    splash_anim(t, opa_anim_cb, LV_OPA_TRANSP, LV_OPA_COVER, 250, 450);

    lv_obj_t *s = lbl(ov, &lv_font_montserrat_14, COL_MUTED, "ENVIRONMENTAL NODE\n" NODE_ID "   v" FW_VERSION);
    lv_obj_set_style_text_line_space(s, 4, 0);
    lv_obj_align(s, LV_ALIGN_LEFT_MID, 218, 16);
    splash_anim(s, opa_anim_cb, LV_OPA_TRANSP, LV_OPA_COVER, 500, 400);

    lv_obj_t *track = lv_obj_create(ov);                     // loading bar
    lv_obj_remove_style_all(track);
    lv_obj_set_size(track, 220, 4);
    lv_obj_align(track, LV_ALIGN_LEFT_MID, 218, 56);
    lv_obj_set_style_radius(track, 2, 0);
    lv_obj_set_style_bg_color(track, lv_color_hex(0x1E1F24), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_t *bar = lv_obj_create(track);
    lv_obj_remove_style_all(bar);
    lv_obj_set_height(bar, 4);
    lv_obj_set_style_radius(bar, 2, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(COL_GOLD), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    splash_anim(bar, w_anim_cb, 0, 220, 600, 1500);

    lv_anim_t f; lv_anim_init(&f);                           // then cut straight to the dashboard
    lv_anim_set_var(&f, ov);
    lv_anim_set_exec_cb(&f, NULL);
    lv_anim_set_values(&f, 0, 1);
    lv_anim_set_delay(&f, 2300);
    lv_anim_set_time(&f, 1);
    lv_anim_set_ready_cb(&f, splash_done_cb);
    lv_anim_start(&f);
}

// ---------- build everything ----------
static void ui_build(void)
{
    lv_theme_t *th = lv_theme_default_init(lv_disp_get_default(), lv_color_hex(COL_GOLD), lv_color_hex(ACC_NET),
                                           true, &lv_font_montserrat_16);
    lv_disp_set_theme(lv_disp_get_default(), th);
    styles_init();
    lv_obj_set_style_bg_color(lv_scr_act(), lv_color_hex(COL_BG), 0);
    lv_obj_t *tv = lv_tileview_create(lv_scr_act());
    g_tv = tv;
    lv_obj_set_style_bg_color(tv, lv_color_hex(COL_BG), 0);
    lv_obj_set_scrollbar_mode(tv, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(tv, LV_OBJ_FLAG_SCROLLABLE);   // pages change by flick (touch_cb) or tap, never by dragging
    lv_obj_add_event_cb(tv, tv_changed_cb, LV_EVENT_VALUE_CHANGED, NULL);
    home_page(tv);
    warn_page(tv);
    gauge_page(tv, P_TEMP, "Temperature", "°F", 32, 122, 10, 1, ACC_TEMP, &pg[0]);
    gauge_page(tv, P_HUM, "Humidity", "% RH", 0, 100, 1, 0, ACC_HUM, &pg[1]);
    gauge_page(tv, P_PRES, "Pressure", "inHg", 28, 31, 100, 2, ACC_PRES, &pg[2]);
    gauge_page(tv, P_AIR, "Air quality", "IAQ  (lower = cleaner)", 0, 500, 1, 0, ACC_AIR, &pg[3]);
    gauge_page(tv, P_SMOKE, "Smoke", "", 0, 100, 1, 0, ACC_SMK, &pg[4]);
    set_text(pg[4].capk[0], "NOW"); set_text(pg[4].capk[1], "10 MIN"); set_text(pg[4].capk[2], "LAST SEEN");
    eth_page(tv);
    switch_page(tv);
    wifi_page(tv);
    hub_page(tv);
    email_page(tv);
    tools_page(tv);
    settings_page(tv);
    calibration_page(tv);
    system_page(tv);
    pg[0].hi_alert = 86; pg[0].lo_alert = 41;
    pg[1].hi_alert = 70; pg[1].lo_alert = 20;
    pg[2].hi_alert = 99; pg[2].lo_alert = -99;
    pg[3].hi_alert = 200; pg[3].lo_alert = -1;
    pg[4].hi_alert = 99999; pg[4].lo_alert = -1;
    apply_units();
    topbar_create();
    topbar_page(P_HOME);
    wipe_init();
    make_splash();
    dim_ov = lv_obj_create(lv_layer_top());       // software brightness: black veil over everything
    lv_obj_remove_style_all(dim_ov);
    lv_obj_set_size(dim_ov, H_RES, V_RES);
    lv_obj_set_style_bg_color(dim_ov, lv_color_hex(0x000000), 0);
    lv_obj_clear_flag(dim_ov, LV_OBJ_FLAG_CLICKABLE);
    apply_brightness();
}

// ---------- periodic refresh (every 500 ms) ----------
static float dew_point_c(float tc, float rh)
{
    if (rh <= 0) return tc;
    float g = logf(rh / 100.0f) + 17.62f * tc / (243.12f + tc);
    return 243.12f * g / (17.62f - g);
}
static void home_card(int i, const char *val, const char *sub, uint32_t sub_col)
{
    set_text(hc[i].val, val);
    set_text(hc[i].sub, sub);
    set_col(hc[i].sub, sub_col);
}
static void ui_refresh_pages(void)
{
    char b[96], e[96];
    if (s_valid) {
        float tF = C2F(s_temp), pInHg = hpa2inHg(s_pres);
        float dp = dew_point_c(s_temp, s_hum);
        bool t_hi = tF > 86, t_lo = tF < 41;
        update_gauge(&pg[0], cfg.units_c ? s_temp : tF, t_hi ? "HIGH TEMP" : (t_lo ? "LOW TEMP" : temp_status(s_temp)),
                     COL_OK, t_hi || t_lo);
        snprintf(e, sizeof(e), "%.1f°%s   Dew point %.0f°F", cfg.units_c ? tF : s_temp, cfg.units_c ? "F" : "C", C2F(dp));
        kv_set(pg[0].extra, predict_msg[0] && strstr(predict_msg, "Temp") ? predict_msg : e,
               predict_msg[0] && strstr(predict_msg, "Temp") ? COL_WARN : COL_TEXT);
        page_stats(&pg[0], cfg.units_c ? "°C" : "°F");
        bool h_hi = s_hum > 70, h_lo = s_hum < 20;
        update_gauge(&pg[1], s_hum, h_hi ? "HIGH HUMIDITY" : (h_lo ? "LOW HUMIDITY" : hum_status(s_hum)), COL_OK, h_hi || h_lo);
        float ah = 6.112f * expf(17.67f * s_temp / (s_temp + 243.5f)) * s_hum * 2.1674f / (273.15f + s_temp);
        snprintf(e, sizeof(e), "Dew point %.0f°F   %.1f g/m3", C2F(dp), ah);
        kv_set(pg[1].extra, e, COL_TEXT);
        page_stats(&pg[1], "%");
        update_gauge(&pg[2], pInHg, pres_status(s_pres), COL_OK, false);
        snprintf(e, sizeof(e), "%.1f hPa   %s", s_pres, s_pres < 1009 ? "Unsettled weather" : "Settled weather");
        kv_set(pg[2].extra, e, COL_TEXT);
        page_stats(&pg[2], " inHg");
        bool smoke_now = smoke_state == SMOKE_OK && smoke_alarm;
        if (smoke_now) {                                 // smoke: air is poor, no IAQ value
            gauge_word(&pg[3], "POOR", "smoke detected", "POOR - SMOKE", true, false);
            kv_set(pg[3].extra, "IAQ paused while smoke is present", COL_BAD);
        } else if (s_gas_valid) {
            set_text(pg[3].unit, "IAQ  (lower = cleaner)");
            lv_obj_align_to(pg[3].unit, pg[3].arc, LV_ALIGN_CENTER, 0, 24);
            bool poor = !s_aq_cal && s_iaq > 200;
            update_gauge(&pg[3], s_iaq, s_aq_cal ? "STABILISING" : (poor ? "POOR AIR" : iaq_status(s_iaq)),
                         s_aq_cal ? COL_WARN : (s_iaq > 150 ? COL_WARN : COL_OK), poor);
            if (s_bsec && s_iaq_acc < 3)
                snprintf(e, sizeof(e), "%s (%d/3)  eCO2 ~%.0f ppm", iaq_acc_str(s_iaq_acc), s_iaq_acc, s_eco2);
            else if (s_bsec)
                snprintf(e, sizeof(e), "eCO2 ~%.0f ppm  VOC ~%.1f ppm", s_eco2, s_bvoc);
            else
                snprintf(e, sizeof(e), "Gas %.0f kOhm  (basic score)", s_gas);
            kv_set(pg[3].extra, e, s_bsec && s_iaq_acc < 2 ? COL_WARN : COL_TEXT);
            page_stats(&pg[3], "");
        } else gauge_fault(&pg[3], "HEATER WARMING", "BME688 gas reading not ready yet", COL_WARN);
        // home cards
        snprintf(b, sizeof(b), "%.1f°%s", cfg.units_c ? s_temp : tF, cfg.units_c ? "C" : "F");
        home_card(0, b, t_hi ? "Too hot" : (t_lo ? "Too cold" : temp_status(s_temp)), t_hi || t_lo ? COL_BAD : COL_OK);
        snprintf(b, sizeof(b), "%.0f%%", s_hum);
        home_card(1, b, hum_status(s_hum), h_hi || h_lo ? COL_BAD : COL_OK);
        snprintf(b, sizeof(b), "%.2f", pInHg);
        home_card(4, b, pres_status(s_pres), COL_MUTED);
        if (smoke_now) home_card(2, "POOR", "Smoke detected", COL_BAD);
        else if (s_gas_valid) {
            snprintf(b, sizeof(b), "%.0f", s_iaq);
            home_card(2, b, s_aq_cal ? "Stabilising" : (s_bsec && s_iaq_acc < 2 ? "Learning" : iaq_status(s_iaq)),
                      s_aq_cal || (s_bsec && s_iaq_acc < 2) ? COL_WARN : (s_iaq > 200 ? COL_BAD : (s_iaq > 150 ? COL_WARN : COL_OK)));
        } else home_card(2, "--", "Heater warming", COL_WARN);
        int64_t nowms = esp_timer_get_time() / 1000;
        if (s_gas_valid && (last_hist_ms == 0 || nowms - last_hist_ms >= HIST_INTERVAL_MS)) {
            last_hist_ms = nowms;
            hist_add(tF, s_hum, pInHg, smoke_now ? -1 : (int)(s_iaq + 0.5f), smoke_state == SMOKE_OK ? (smoke_alarm ? 100 : 0) : -1);
        }
    } else {
        const char *msg; uint32_t col = COL_BAD;
        if (bme_state == BME_SEARCHING) { msg = "SEARCHING"; col = COL_WARN; snprintf(e, sizeof(e), "Looking for the BME688 on I2C mux ch1"); }
        else if (bme_state == BME_LOST) { msg = "SENSOR LOST"; snprintf(e, sizeof(e), "BME688 stopped answering - retrying"); }
        else { msg = "NOT DETECTED"; snprintf(e, sizeof(e), "BME688: %s - retrying every 5 s", bme_diag); }
        for (int i = 0; i < 4; i++) gauge_fault(&pg[i], msg, e, col);
        home_card(0, "--", "Sensor offline", col); home_card(1, "--", "Sensor offline", col);
        home_card(2, "--", "Sensor offline", col); home_card(4, "--", "Sensor offline", col);
    }
    // smoke
    if (smoke_state == SMOKE_NOT_CONNECTED) {
        gauge_fault(&pg[4], "NOT CONNECTED", "MQ-2 smoke sensor not detected", COL_BAD);
        home_card(3, "--", "Not connected", COL_BAD);
    } else if (smoke_state == SMOKE_WARMING) {
        gauge_fault(&pg[4], "WARMING UP", "MQ-2 heater needs about 3 minutes", COL_WARN);
        home_card(3, "--", "Warming up", COL_WARN);
    } else {
        gauge_word(&pg[4], smoke_alarm ? "SMOKE" : "CLEAR", smoke_alarm ? "detected - check now" : "no smoke detected",
                   smoke_alarm ? "SMOKE DETECTED" : "No smoke", smoke_alarm, true);
        snprintf(e, sizeof(e), "Sensitivity: %s", SENS_NAME[cfg.smoke_sens]);
        kv_set(pg[4].extra, e, smoke_alarm ? COL_BAD : COL_TEXT);
        int64_t ago = smoke_last_ms ? (esp_timer_get_time() / 1000 - smoke_last_ms) / 1000 : -1;
        set_text(pg[4].mn, smoke_alarm ? "Smoke" : "Clear");
        set_col(pg[4].mn, smoke_alarm ? COL_BAD : COL_OK);
        bool seen10 = ago >= 0 && ago < 600;
        set_text(pg[4].av, seen10 ? "Seen" : "None");
        set_col(pg[4].av, seen10 ? COL_BAD : COL_OK);
        if (ago < 0) strcpy(b, "Never");
        else if (smoke_alarm) strcpy(b, "Now");
        else if (ago < 3600) snprintf(b, sizeof(b), "%lldm ago", (long long)(ago / 60));
        else snprintf(b, sizeof(b), "%lldh ago", (long long)(ago / 3600));
        set_text(pg[4].mx, b);
        set_text(pg[4].trend, smoke_alarm ? LV_SYMBOL_WARNING " Smoke in the air" : LV_SYMBOL_OK " Air clear of smoke");
        set_col(pg[4].trend, smoke_alarm ? COL_BAD : COL_OK);
        home_card(3, smoke_alarm ? "SMOKE" : "Clear", smoke_alarm ? "DETECTED!" : "No smoke", smoke_alarm ? COL_BAD : COL_OK);
    }
    // network card
    if (wifi_conn) { snprintf(b, sizeof(b), "%d dBm", wifi_rssi); snprintf(e, sizeof(e), "%s%s", wifi_ssid, eth_state == ETH_UP ? " + LAN" : ""); }
    else { strcpy(b, "--"); snprintf(e, sizeof(e), "Wi-Fi connecting"); }
    home_card(5, b, e, wifi_conn ? COL_OK : COL_WARN);
    // alert banner
    int nact = ev_active_count(SEV_WARN);
    if (alarm_msg[0]) pill_set(home_alert, alarm_msg, COL_BAD);
    else if (nact) { snprintf(b, sizeof(b), LV_SYMBOL_WARNING "  %d active issue%s - tap to view", nact, nact == 1 ? "" : "s");
                     pill_set(home_alert, b, ev_worst_active() >= SEV_CRIT ? COL_BAD : COL_WARN); }
    else if (predict_msg[0]) { snprintf(b, sizeof(b), LV_SYMBOL_WARNING "  %s", predict_msg); pill_set(home_alert, b, COL_WARN); }
    else pill_set(home_alert, LV_SYMBOL_OK "  All readings normal", COL_OK);
    topbar_update();
    update_eth();
    update_switch();
    update_wifi();
    update_hub();
    update_system();
    update_clock();
    update_weather();
    update_warn();
    update_email();
}
