// SENTRY face unlock - see face.h.
#include "face.h"
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "esp_rom_crc.h"
#include "mbedtls/sha256.h"
#include "human_face_detect.hpp"
#include "human_face_recognition.hpp"

static const char *TAG = "face";

// ---- v1 store (v8.5: one person) - only read, to move it into Admin 1 ----
#define STORE_MAGIC 0x44494653u      // "SFID"
#define V1_FEATS_OFFSET 128
typedef struct {
    uint32_t magic;
    uint16_t ver, feat_len, count, pin_set;
    uint8_t  salt[8];
    uint8_t  pin_hash[32];
    char     name[24];
    uint32_t crc;
} v1_hdr_t;

// ---- v2 store (v8.6): FACE_SLOTS admins, each FACE_SAMPLES x FACE_FEAT_MAX floats at a fixed place ----
#define STORE_VER 2
#define FEATS_OFFSET 256
#define SLOT_FLOATS (FACE_SAMPLES * FACE_FEAT_MAX)
#define ALL_FLOATS  (FACE_SLOTS * SLOT_FLOATS)
typedef struct {
    uint8_t used, count, pin_set, pad;
    uint8_t salt[8];
    uint8_t pin_hash[32];            // SHA-256(salt + PIN) - the PIN itself is never stored
} slot_t;
typedef struct {
    uint32_t magic;
    uint16_t ver, feat_len;
    slot_t   slot[FACE_SLOTS];
    uint32_t crc;                    // over the header (crc = 0) and the whole faceprint area
} store_hdr_t;
static_assert(sizeof(store_hdr_t) <= FEATS_OFFSET, "header too big");
static_assert(FEATS_OFFSET + ALL_FLOATS * sizeof(float) <= 0x10000, "does not fit the 64 KB partition");

static const esp_partition_t *s_part = nullptr;
static store_hdr_t s_hdr;            // magic == 0 when nothing is stored
static float *s_feats = nullptr;     // ALL_FLOATS in PSRAM
static HumanFaceDetect *s_det = nullptr;
static HumanFaceFeat *s_feat = nullptr;

static uint32_t store_crc(const store_hdr_t *h, const float *feats)
{
    store_hdr_t c = *h; c.crc = 0;
    uint32_t crc = esp_rom_crc32_le(0, (const uint8_t *)&c, sizeof(c));
    return esp_rom_crc32_le(crc, (const uint8_t *)feats, ALL_FLOATS * sizeof(float));
}
static void pin_hash(const uint8_t salt[8], const char *pin, uint8_t out[32])
{
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, 0);
    mbedtls_sha256_update(&c, salt, 8);
    mbedtls_sha256_update(&c, (const unsigned char *)pin, strlen(pin));
    mbedtls_sha256_finish(&c, out);
    mbedtls_sha256_free(&c);
}
static bool slot_pin_is(const slot_t *s, const char *pin)
{
    if (!s->used || !s->pin_set || !pin || !pin[0]) return false;
    uint8_t h[32];
    pin_hash(s->salt, pin, h);
    uint8_t d = 0;
    for (int i = 0; i < 32; i++) d |= h[i] ^ s->pin_hash[i];   // constant time
    return d == 0;
}
static inline bool ok_slot(int s) { return s >= 0 && s < FACE_SLOTS; }
static inline bool have(void) { return s_hdr.magic == STORE_MAGIC; }

static esp_err_t store_write(const store_hdr_t *h, const float *feats);

// v8.5 kept one person in a different layout: move it into Admin 1, keeping its PIN.
static esp_err_t migrate_v1(const v1_hdr_t *o)
{
    if (o->feat_len == 0 || o->feat_len > FACE_FEAT_MAX || o->count == 0 || o->count > 16) return ESP_ERR_INVALID_STATE;
    size_t ob = (size_t)o->count * o->feat_len * sizeof(float);
    float *old = (float *)heap_caps_malloc(ob, MALLOC_CAP_SPIRAM);
    float *nf = (float *)heap_caps_calloc(ALL_FLOATS, sizeof(float), MALLOC_CAP_SPIRAM);
    if (!old || !nf) { free(old); free(nf); return ESP_ERR_NO_MEM; }
    esp_err_t e = esp_partition_read(s_part, V1_FEATS_OFFSET, old, ob);
    v1_hdr_t c = *o; c.crc = 0;
    uint32_t crc = esp_rom_crc32_le(0, (const uint8_t *)&c, sizeof(c));
    crc = esp_rom_crc32_le(crc, (const uint8_t *)old, ob);
    if (e != ESP_OK || crc != o->crc) { free(old); free(nf); return ESP_ERR_INVALID_CRC; }
    int n = o->count < FACE_SAMPLES ? o->count : FACE_SAMPLES;
    for (int k = 0; k < n; k++) memcpy(nf + (size_t)k * FACE_FEAT_MAX, old + (size_t)k * o->feat_len, o->feat_len * sizeof(float));
    store_hdr_t h;
    memset(&h, 0, sizeof(h));
    h.magic = STORE_MAGIC; h.ver = STORE_VER; h.feat_len = o->feat_len;
    h.slot[0].used = 1; h.slot[0].count = (uint8_t)n;
    if (o->pin_set) { h.slot[0].pin_set = 1; memcpy(h.slot[0].salt, o->salt, 8); memcpy(h.slot[0].pin_hash, o->pin_hash, 32); }
    h.crc = store_crc(&h, nf);
    e = store_write(&h, nf);
    free(old); free(nf);
    ESP_LOGI(TAG, "v8.5 enrolment moved to Admin 1: %s", esp_err_to_name(e));
    return e;
}

extern "C" esp_err_t face_store_load(void)
{
    memset(&s_hdr, 0, sizeof(s_hdr));
    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x40, "faces");
    if (!s_part) { ESP_LOGW(TAG, "no 'faces' partition - flash the new partition table to use face unlock"); return ESP_ERR_NOT_FOUND; }
    union { store_hdr_t v2; v1_hdr_t v1; } u;
    if (esp_partition_read(s_part, 0, &u, sizeof(u)) != ESP_OK || u.v2.magic != STORE_MAGIC) { ESP_LOGI(TAG, "no face enrolled"); return ESP_OK; }
    if (u.v2.ver == 1) return migrate_v1(&u.v1);
    if (u.v2.ver != STORE_VER || u.v2.feat_len == 0 || u.v2.feat_len > FACE_FEAT_MAX) { ESP_LOGW(TAG, "unknown face store - ignoring it"); return ESP_OK; }
    float *f = (float *)heap_caps_malloc(ALL_FLOATS * sizeof(float), MALLOC_CAP_SPIRAM);
    if (!f) return ESP_ERR_NO_MEM;
    if (esp_partition_read(s_part, FEATS_OFFSET, f, ALL_FLOATS * sizeof(float)) != ESP_OK) { free(f); return ESP_FAIL; }
    if (store_crc(&u.v2, f) != u.v2.crc) { ESP_LOGE(TAG, "face store damaged (CRC) - ignoring it"); free(f); return ESP_ERR_INVALID_CRC; }
    s_hdr = u.v2;
    free(s_feats); s_feats = f;
    for (int s = 0; s < FACE_SLOTS; s++)
        if (s_hdr.slot[s].used) ESP_LOGI(TAG, "%s: %u faceprint(s), PIN %s", face_slot_name(s), s_hdr.slot[s].count, s_hdr.slot[s].pin_set ? "set" : "not set");
    return ESP_OK;
}

extern "C" bool face_slot_used(int s) { return have() && ok_slot(s) && s_hdr.slot[s].used && s_hdr.slot[s].count; }
extern "C" int  face_slot_count(int s) { return face_slot_used(s) ? s_hdr.slot[s].count : 0; }
extern "C" bool face_slot_pin(int s) { return face_slot_used(s) && s_hdr.slot[s].pin_set; }
extern "C" const char *face_slot_name(int s)
{
    static const char *n[FACE_SLOTS] = { "Admin 1", "Admin 2", "Admin 3" };
    return ok_slot(s) ? n[s] : "?";
}
extern "C" int face_enrolled(void) { int n = 0; for (int s = 0; s < FACE_SLOTS; s++) n += face_slot_used(s); return n; }
extern "C" bool face_pin_set(void) { for (int s = 0; s < FACE_SLOTS; s++) if (face_slot_pin(s)) return true; return false; }
extern "C" int face_pin_check(const char *pin)
{
    int hit = -1;
    for (int s = 0; s < FACE_SLOTS; s++) if (face_slot_used(s) && slot_pin_is(&s_hdr.slot[s], pin)) hit = s;   // check all: same time
    return hit;
}
extern "C" bool face_pin_in_use(const char *pin, int except)
{
    for (int s = 0; s < FACE_SLOTS; s++) if (s != except && face_slot_used(s) && slot_pin_is(&s_hdr.slot[s], pin)) return true;
    return false;
}
extern "C" int face_match(const float *f, int except, float *sim_out)
{
    int best = -1; float bestsim = -1;
    int n = have() ? s_hdr.feat_len : 0;
    for (int s = 0; s < FACE_SLOTS && n && s_feats && f; s++) {
        if (s == except || !face_slot_used(s)) continue;
        for (int k = 0; k < s_hdr.slot[s].count; k++) {
            const float *e = s_feats + (size_t)s * SLOT_FLOATS + (size_t)k * FACE_FEAT_MAX;
            float dot = 0;
            for (int i = 0; i < n; i++) dot += e[i] * f[i];   // both L2-normalised: dot = cosine similarity
            if (dot > bestsim) { bestsim = dot; best = s; }
        }
    }
    if (sim_out) *sim_out = bestsim;
    return best;
}

// While the face engine is loaded, ordinary malloc()/new of more than 64 bytes goes to PSRAM instead of
// internal RAM (normally only blocks over 4 KB do). The models are thousands of small C++ objects, and in
// internal RAM they used up the node's working memory and set off the "Low memory" warning.
#define EXTMEM_NORMAL 4096        // = CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL
#define EXTMEM_FACE   64
extern "C" bool face_models_load(void)
{
    if (s_det && s_feat) return true;
    heap_caps_malloc_extmem_enable(EXTMEM_FACE);
    size_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (!s_det) s_det = new HumanFaceDetect(HumanFaceDetect::MSRMNP_S8_V1, false);
    if (!s_feat) s_feat = new HumanFaceFeat(HumanFaceFeat::MFN_S8_V1, false);
    ESP_LOGI(TAG, "models loaded: internal RAM used %d bytes, %u KB PSRAM free", (int)(before - heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    if (!(s_det && s_feat)) heap_caps_malloc_extmem_enable(EXTMEM_NORMAL);
    return s_det && s_feat;
}
extern "C" void face_models_free(void)
{
    delete s_det; s_det = nullptr;
    delete s_feat; s_feat = nullptr;
    heap_caps_malloc_extmem_enable(EXTMEM_NORMAL);
}
extern "C" int face_feat_len(void) { return s_feat ? s_feat->get_feat_len() : (have() ? s_hdr.feat_len : FACE_FEAT_MAX); }

extern "C" face_result_t face_process(const uint8_t *rgb565be, int w, int h, bool compare, float *feat_out)
{
    face_result_t r;
    memset(&r, 0, sizeof(r));
    r.sim = -1; r.who = -1;
    if (!s_det || !rgb565be) return r;
    dl::image::img_t img = { (void *)rgb565be, (uint16_t)w, (uint16_t)h, dl::image::DL_IMAGE_PIX_TYPE_RGB565BE };
    std::list<dl::detect::result_t> &res = s_det->run(img);
    if (res.empty()) return r;
    const dl::detect::result_t *best = nullptr;
    for (const auto &d : res) if (!best || d.box_area() > best->box_area()) best = &d;
    r.found = true;
    r.score = best->score;
    for (int i = 0; i < 4 && i < (int)best->box.size(); i++) r.box[i] = best->box[i];
    if (r.box[2] - r.box[0] < FACE_MIN_W) { r.too_small = true; return r; }
    if ((!compare && !feat_out) || !s_feat || best->keypoint.size() < 10) return r;
    dl::TensorBase *t = s_feat->run(img, best->keypoint);
    if (!t) return r;
    const float *f = (const float *)t->data;
    int n = s_feat->get_feat_len();
    if (n > FACE_FEAT_MAX) n = FACE_FEAT_MAX;
    if (feat_out) memcpy(feat_out, f, n * sizeof(float));
    if (compare && face_enrolled() && s_hdr.feat_len == n) r.who = face_match(f, -1, &r.sim);
    return r;
}

static esp_err_t store_write(const store_hdr_t *h, const float *feats)
{
    if (!s_part) return ESP_ERR_NOT_FOUND;
    size_t fb = ALL_FLOATS * sizeof(float);
    size_t erase = (FEATS_OFFSET + fb + 4095) & ~(size_t)4095;
    esp_err_t e = esp_partition_erase_range(s_part, 0, erase);
    if (e == ESP_OK) e = esp_partition_write(s_part, FEATS_OFFSET, feats, fb);
    if (e == ESP_OK) e = esp_partition_write(s_part, 0, h, sizeof(*h));     // header last: a cut-off write stays invalid
    if (e == ESP_OK) e = face_store_load();
    return e;
}
// Working copies of the current store, for a change
static bool edit_begin(store_hdr_t *h, float **f)
{
    *f = (float *)heap_caps_calloc(ALL_FLOATS, sizeof(float), MALLOC_CAP_SPIRAM);
    if (!*f) return false;
    if (have()) { *h = s_hdr; if (s_feats) memcpy(*f, s_feats, ALL_FLOATS * sizeof(float)); }
    else { memset(h, 0, sizeof(*h)); h->magic = STORE_MAGIC; h->ver = STORE_VER; h->feat_len = (uint16_t)face_feat_len(); }
    return true;
}
static esp_err_t edit_end(store_hdr_t *h, float *f)
{
    h->crc = store_crc(h, f);
    esp_err_t e = store_write(h, f);
    free(f);
    return e;
}

extern "C" esp_err_t face_save_slot(int s, const float *feats, int n, const char *pin)
{
    if (!ok_slot(s) || n <= 0 || n > FACE_SAMPLES || !feats) return ESP_ERR_INVALID_ARG;
    if (pin && pin[0] && face_pin_in_use(pin, s)) return ESP_ERR_INVALID_STATE;
    store_hdr_t h; float *f;
    if (!edit_begin(&h, &f)) return ESP_ERR_NO_MEM;
    int len = face_feat_len();
    if (h.feat_len != len) {                     // first enrolment ever, or a different model: start clean
        memset(&h.slot, 0, sizeof(h.slot)); memset(f, 0, ALL_FLOATS * sizeof(float)); h.feat_len = (uint16_t)len;
    }
    float *dst = f + (size_t)s * SLOT_FLOATS;
    memset(dst, 0, SLOT_FLOATS * sizeof(float));
    for (int k = 0; k < n; k++) memcpy(dst + (size_t)k * FACE_FEAT_MAX, feats + (size_t)k * FACE_FEAT_MAX, len * sizeof(float));
    slot_t *sl = &h.slot[s];
    bool keep_pin = !(pin && pin[0]) && sl->used && sl->pin_set;
    if (!keep_pin) memset(sl, 0, sizeof(*sl));
    sl->used = 1; sl->count = (uint8_t)n;
    if (pin && pin[0]) { esp_fill_random(sl->salt, 8); pin_hash(sl->salt, pin, sl->pin_hash); sl->pin_set = 1; }
    return edit_end(&h, f);
}
extern "C" esp_err_t face_set_pin(int s, const char *pin)
{
    if (!face_slot_used(s) || !pin || !pin[0]) return ESP_ERR_INVALID_ARG;
    if (face_pin_in_use(pin, s)) return ESP_ERR_INVALID_STATE;
    store_hdr_t h; float *f;
    if (!edit_begin(&h, &f)) return ESP_ERR_NO_MEM;
    esp_fill_random(h.slot[s].salt, 8);
    pin_hash(h.slot[s].salt, pin, h.slot[s].pin_hash);
    h.slot[s].pin_set = 1;
    return edit_end(&h, f);
}
extern "C" esp_err_t face_delete_slot(int s)
{
    if (!ok_slot(s) || !have()) return ESP_ERR_INVALID_ARG;
    store_hdr_t h; float *f;
    if (!edit_begin(&h, &f)) return ESP_ERR_NO_MEM;
    memset(&h.slot[s], 0, sizeof(h.slot[s]));
    memset(f + (size_t)s * SLOT_FLOATS, 0, SLOT_FLOATS * sizeof(float));
    return edit_end(&h, f);
}
extern "C" esp_err_t face_clear(void)
{
    if (!s_part) return ESP_ERR_NOT_FOUND;
    esp_err_t e = esp_partition_erase_range(s_part, 0, 4096);
    memset(&s_hdr, 0, sizeof(s_hdr));
    free(s_feats); s_feats = nullptr;
    return e;
}
