#include "sogou_app_sdk.h"
#include "font_cjk.h"
#include "shell_internal.h"
#include <linux/input.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Pixel Recorder x Material 3 dense scrolling timeline: 46 crisp 3px pill bars, 2px gap */
#define WAVE_BARS          46
#define WAVE_BAR_W          3
#define WAVE_BAR_PITCH      5
#define MAX_MARKS           8
#define MARK_LONGPRESS_MS 600u
#define TOAST_DURATION_MS 1500u

static const char *const k_rec_modes[4] = { "auto", "directional", "conference", "music_live" };
static const char *const k_rec_mode_labels[4] = { "自动场景", "单人定向", "会议全景", "音乐现场" };

typedef struct {
    const SogouAppHost *host;
    lv_obj_t *root;
    lv_obj_t *doa_layer;
    lv_obj_t *rec_dot;
    lv_obj_t *lbl_scene;
    lv_obj_t *lbl_timer;
    lv_obj_t *wave_card;
    lv_obj_t *lbl_batt;
    lv_obj_t *lbl_rem;
    lv_obj_t *toast_pill;
    lv_obj_t *toast_lbl;
    lv_obj_t *lbl_ready;
    lv_obj_t *settings_page;
    lv_obj_t *mode_btn[4], *rate_btn[3], *dual_switch, *dual_sub;
    bool recording, doa_active;
    float amps[WAVE_BARS];
    int mark_bar_pos[MAX_MARKS];
    int mark_id[MAX_MARKS];
    int mark_vis_count;
    float doa_deg;
    float doa_target_deg;
    float doa_conf;
    float doa_vis_conf;
    int mode_idx;
    bool mark_down;
    bool mark_long_fired;
    uint32_t mark_hold_ms;
    uint32_t toast_rem_ms;
    uint32_t prev_tick_ms;
    uint32_t last_poll_ms;
    bool smoke;
} rec_ctx_t;

/* Map angle in degrees (0=Top Center (160,4), 90=Right (316,160), 180=Bottom (160,316), 270=Left (4,160))
 * onto the rounded-rectangle screen perimeter (inset=4, size=312x312, rx=42). */
static void perimeter_point(float deg, float *ox, float *oy, float *nx, float *ny)
{
    while(deg < 0.0f) deg += 360.0f;
    while(deg >= 360.0f) deg -= 360.0f;

    float rad = (deg - 90.0f) * (3.1415926535f / 180.0f);
    float dx = cosf(rad);
    float dy = sinf(rad);

    const float half = 156.0f;
    const float r = 42.0f;
    const float inner = half - r; /* 114.0f */

    float ax = fabsf(dx);
    float ay = fabsf(dy);
    float t_edge = (ax > ay) ? (half / (ax > 1e-5f ? ax : 1e-5f))
                             : (half / (ay > 1e-5f ? ay : 1e-5f));
    float px = dx * t_edge;
    float py = dy * t_edge;

    if(fabsf(px) > inner && fabsf(py) > inner) {
        float cx = (px >= 0.0f) ? inner : -inner;
        float cy = (py >= 0.0f) ? inner : -inner;
        float b = -(dx * cx + dy * cy);
        float c = cx * cx + cy * cy - r * r;
        float disc = b * b - c;
        if(disc >= 0.0f) {
            float t = -b + (float)sqrt((double)disc);
            px = dx * t;
            py = dy * t;
        }
        float vx = px - cx;
        float vy = py - cy;
        float vl = (float)sqrt((double)(vx * vx + vy * vy));
        if(vl > 1e-4f) { *nx = vx / vl; *ny = vy / vl; }
        else { *nx = dx; *ny = dy; }
    } else {
        if(fabsf(px) >= fabsf(py)) { *nx = (px >= 0.0f) ? 1.0f : -1.0f; *ny = 0.0f; }
        else { *nx = 0.0f; *ny = (py >= 0.0f) ? 1.0f : -1.0f; }
    }

    *ox = 160.0f + px;
    *oy = 160.0f + py;
}

static void show_toast(rec_ctx_t *ctx, const char *text)
{
    if(!ctx || !ctx->toast_pill || !ctx->toast_lbl) return;
    lv_label_set_text(ctx->toast_lbl, text);
    lv_obj_remove_flag(ctx->toast_pill, LV_OBJ_FLAG_HIDDEN);
    ctx->toast_rem_ms = TOAST_DURATION_MS;
}

static void doa_draw_cb(lv_event_t *e)
{
    rec_ctx_t *ctx = (rec_ctx_t *)lv_event_get_user_data(e);
    if(!ctx) return;
    lv_layer_t *layer = lv_event_get_layer(e);
    const m3_theme_t *th = m3_theme_get();

    /* 1. Ultra-faint perimeter reference rail */
    lv_draw_rect_dsc_t rail;
    lv_draw_rect_dsc_init(&rail);
    rail.bg_opa = LV_OPA_TRANSP;
    rail.border_color = th->on_surface_variant;
    rail.border_width = 1;
    rail.border_opa = 22;
    rail.radius = 42;
    lv_area_t rail_a = { 4, 4, 315, 315 };
    lv_draw_rect(layer, &rail, &rail_a);

    /* 2. 4 subtle cardinal ticks (0/90/180/270) */
    lv_draw_line_dsc_t tick;
    lv_draw_line_dsc_init(&tick);
    tick.color = lv_color_hex(0x464A54);
    tick.width = 2;
    tick.opa = 140;
    tick.round_start = 1;
    tick.round_end = 1;
    tick.p1 = (lv_point_precise_t){ 160, 4 };   tick.p2 = (lv_point_precise_t){ 160, 9 };   lv_draw_line(layer, &tick);
    tick.p1 = (lv_point_precise_t){ 316, 160 }; tick.p2 = (lv_point_precise_t){ 311, 160 }; lv_draw_line(layer, &tick);
    tick.p1 = (lv_point_precise_t){ 160, 316 }; tick.p2 = (lv_point_precise_t){ 160, 311 }; lv_draw_line(layer, &tick);
    tick.p1 = (lv_point_precise_t){ 4, 160 };   tick.p2 = (lv_point_precise_t){ 9, 160 };   lv_draw_line(layer, &tick);

    /* 3. Confidence-scaled ambient radial halo hugging active DOA azimuth (0 deg = top center!) */
    float c = ctx->doa_vis_conf;
    if(!ctx->doa_active) return;
    if(c < 0.0f) c = 0.0f;
    if(c > 1.0f) c = 1.0f;
    /* Smooth intensity curve: dims gracefully to subtle presence in silence, brightens crisply during speech */
    float inten = 0.16f + 0.84f * powf(c, 0.85f);

    float apex_x, apex_y, apex_nx, apex_ny;
    perimeter_point(ctx->doa_deg, &apex_x, &apex_y, &apex_nx, &apex_ny);

    lv_draw_rect_dsc_t glow;
    lv_draw_rect_dsc_init(&glow);
    glow.bg_color = th->primary;
    glow.radius = LV_RADIUS_CIRCLE;
    for(int i = 0; i < 9; i++) {
        int rad = 76 - i * 8;
        int base_opa = 3 + (i > 5 ? (i - 5) * 2 : 0);
        int scaled = (int)lroundf((float)base_opa * inten);
        if(scaled < 1) scaled = 1;
        glow.bg_opa = (lv_opa_t)scaled;
        lv_area_t fa = {
            (int32_t)(apex_x - rad), (int32_t)(apex_y - rad),
            (int32_t)(apex_x + rad), (int32_t)(apex_y + rad)
        };
        lv_draw_rect(layer, &glow, &fa);
    }

    /* 4. Multi-pass smooth tapered DOA perimeter arc */
    const int steps = 52;
    const float span = 34.0f;
    lv_draw_line_dsc_t seg;
    lv_draw_line_dsc_init(&seg);

    for(int pass = 0; pass < 3; pass++) {
        float px0 = 0, py0 = 0, nx0 = 0, ny0 = 0;
        for(int i = 0; i <= steps; i++) {
            float u = -1.0f + 2.0f * ((float)i / (float)steps);
            float d = ctx->doa_deg + u * span;
            float px, py, nx, ny;
            perimeter_point(d, &px, &py, &nx, &ny);
            if(i > 0) {
                float mid_u = -1.0f + 2.0f * (((float)i - 0.5f) / (float)steps);
                float env = cosf(mid_u * 1.5707963f);
                if(env < 0.0f) env = 0.0f;
                seg.round_start = (i == 1) ? 1 : 0;
                seg.round_end = (i == steps) ? 1 : 0;
                seg.p1 = (lv_point_precise_t){ (lv_value_precise_t)px0, (lv_value_precise_t)py0 };
                seg.p2 = (lv_point_precise_t){ (lv_value_precise_t)px, (lv_value_precise_t)py };
                if(pass == 0) {
                    seg.color = th->primary;
                    seg.width = 6;
                    seg.opa = (lv_opa_t)(env * env * 82.0f * inten);
                } else if(pass == 1) {
                    seg.color = (fabsf(mid_u) < 0.35f) ? lv_color_hex(0xDCEBFF) : th->primary;
                    seg.width = 3;
                    seg.opa = (lv_opa_t)(env * 255.0f * inten);
                } else {
                    if(fabsf(mid_u) > 0.45f) { px0 = px; py0 = py; continue; }
                    seg.color = lv_color_hex(0xF5F9FF);
                    seg.width = 1;
                    seg.opa = (lv_opa_t)(env * 235.0f * inten);
                }
                lv_draw_line(layer, &seg);
            }
            px0 = px; py0 = py; nx0 = nx; ny0 = ny;
            (void)nx0; (void)ny0;
        }
    }

    /* 5. Crisp luminous DOA beacon dot + subtle inward directional caret (never clipped at edge) */
    glow.bg_color = th->primary;
    glow.bg_opa = (lv_opa_t)(86.0f * inten);
    lv_area_t halo_a = { (int32_t)(apex_x - 5), (int32_t)(apex_y - 5), (int32_t)(apex_x + 5), (int32_t)(apex_y + 5) };
    lv_draw_rect(layer, &glow, &halo_a);

    glow.bg_color = lv_color_hex(0xF2F7FF);
    glow.bg_opa = (lv_opa_t)(255.0f * inten);
    lv_area_t core_a = { (int32_t)(apex_x - 3), (int32_t)(apex_y - 3), (int32_t)(apex_x + 3), (int32_t)(apex_y + 3) };
    lv_draw_rect(layer, &glow, &core_a);

    /* Sleek inward directional pointer tick pointing toward center from active sound source */
    float in_x = apex_x - apex_nx * 8.0f;
    float in_y = apex_y - apex_ny * 8.0f;
    float tx = -apex_ny;
    float ty = apex_nx;
    float l_x = apex_x - apex_nx * 4.5f - tx * 4.0f;
    float l_y = apex_y - apex_ny * 4.5f - ty * 4.0f;
    float r_x = apex_x - apex_nx * 4.5f + tx * 4.0f;
    float r_y = apex_y - apex_ny * 4.5f + ty * 4.0f;

    lv_draw_line_dsc_t chev;
    lv_draw_line_dsc_init(&chev);
    chev.color = lv_color_hex(0xDCEBFF);
    chev.width = 2;
    chev.opa = (lv_opa_t)(215.0f * inten);
    chev.round_start = 1;
    chev.round_end = 1;
    chev.p1 = (lv_point_precise_t){ (lv_value_precise_t)l_x, (lv_value_precise_t)l_y };
    chev.p2 = (lv_point_precise_t){ (lv_value_precise_t)in_x, (lv_value_precise_t)in_y };
    lv_draw_line(layer, &chev);
    chev.p1 = (lv_point_precise_t){ (lv_value_precise_t)in_x, (lv_value_precise_t)in_y };
    chev.p2 = (lv_point_precise_t){ (lv_value_precise_t)r_x, (lv_value_precise_t)r_y };
    lv_draw_line(layer, &chev);
}

static void waveform_draw_cb(lv_event_t *e)
{
    rec_ctx_t *ctx = (rec_ctx_t *)lv_event_get_user_data(e);
    if(!ctx) return;
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_obj_t *obj = lv_event_get_target_obj(e);
    const m3_theme_t *th = m3_theme_get();

    lv_area_t box;
    lv_obj_get_coords(obj, &box);
    int32_t ox = box.x1;
    int32_t oy = box.y1;
    const int32_t center_y = oy + 58;
    const int32_t start_x = ox + 12;
    const int32_t playhead_x = start_x + WAVE_BARS * WAVE_BAR_PITCH + 2; /* ox + 244 */
    const lv_color_t playhead_col = lv_color_hex(0xFFB4AB);

    /* 1. Subtle Pixel Recorder baseline guide */
    lv_draw_line_dsc_t zline;
    lv_draw_line_dsc_init(&zline);
    zline.color = th->outline_variant;
    zline.width = 1;
    zline.opa = 90;
    zline.p1 = (lv_point_precise_t){ ox + 10, center_y };
    zline.p2 = (lv_point_precise_t){ ox + 274, center_y };
    lv_draw_line(layer, &zline);
    if(!ctx->recording) return;

    /* 2. M1 / M2 / M3 vertical marker flag pins right on the timeline */
    for(int m = 0; m < ctx->mark_vis_count; m++) {
        int32_t mx = start_x + ctx->mark_bar_pos[m] * WAVE_BAR_PITCH + 1;
        if(mx < ox + 16 || mx > playhead_x - 8) continue;

        lv_draw_line_dsc_t mline;
        lv_draw_line_dsc_init(&mline);
        mline.color = th->tertiary;
        mline.width = 1;
        mline.opa = 140;
        mline.dash_width = 2;
        mline.dash_gap = 2;
        mline.p1 = (lv_point_precise_t){ mx, oy + 22 };
        mline.p2 = (lv_point_precise_t){ mx, oy + 92 };
        lv_draw_line(layer, &mline);

        lv_draw_rect_dsc_t mpill;
        lv_draw_rect_dsc_init(&mpill);
        mpill.bg_color = th->primary_container;
        mpill.bg_opa = LV_OPA_COVER;
        mpill.border_color = th->tertiary;
        mpill.border_width = 1;
        mpill.border_opa = 140;
        mpill.radius = 7;
        lv_area_t pa = { mx - 13, oy + 6, mx + 13, oy + 21 };
        lv_draw_rect(layer, &mpill, &pa);

        char mtxt[8];
        snprintf(mtxt, sizeof(mtxt), "M%d", ctx->mark_id[m]);
        lv_draw_label_dsc_t mlbl;
        lv_draw_label_dsc_init(&mlbl);
        mlbl.color = th->on_primary_container;
        mlbl.font = &font_cjk_12;
        mlbl.align = LV_TEXT_ALIGN_CENTER;
        mlbl.text = mtxt;
        lv_area_t ta = { mx - 14, oy + 7, mx + 14, oy + 21 };
        lv_draw_label(layer, &mlbl, &ta);
    }

    /* 3. Authentic Google Pixel Recorder x M3 high-density uniform 3px rounded pill bars (2px gap) */
    lv_draw_rect_dsc_t bar;
    lv_draw_rect_dsc_init(&bar);
    bar.radius = 2;

    for(int i = 0; i < WAVE_BARS; i++) {
        int32_t bx = start_x + i * WAVE_BAR_PITCH;
        if(bx + WAVE_BAR_W >= playhead_x - 2) break;
        float amp = ctx->amps[i];
        int32_t half_h = (int32_t)(amp * 28.0f);
        if(half_h < 3) half_h = 3;

        /* Harmonious Material 3 tonal gradient: primaryContainer for quiet/old, primary for voice peaks */
        float recency = (float)i / (float)(WAVE_BARS - 1);
        if(amp < 0.22f && recency < 0.65f) {
            bar.bg_color = th->primary_container;
            bar.bg_opa = 235;
        } else {
            bar.bg_color = th->primary;
            float opa_f = 0.62f + 0.24f * amp + 0.14f * recency;
            if(opa_f > 1.0f) opa_f = 1.0f;
            bar.bg_opa = (lv_opa_t)(opa_f * 255.0f);
        }
        lv_area_t ba = { bx, center_y - half_h, bx + WAVE_BAR_W - 1, center_y + half_h };
        lv_draw_rect(layer, &bar, &ba);
    }

    /* 4. Unrecorded future timeline dots ahead of playhead */
    lv_draw_rect_dsc_t fut;
    lv_draw_rect_dsc_init(&fut);
    fut.bg_color = th->on_surface_variant;
    fut.bg_opa = 72;
    fut.radius = LV_RADIUS_CIRCLE;
    for(int32_t fx = playhead_x + 7; fx <= ox + 271; fx += 6) {
        lv_area_t fa = { fx - 1, center_y - 1, fx + 1, center_y + 1 };
        lv_draw_rect(layer, &fut, &fa);
    }

    /* 5. Sleek #FFB4AB Pixel Recorder playhead bar + glowing dot */
    lv_draw_line_dsc_t pl;
    lv_draw_line_dsc_init(&pl);
    pl.color = playhead_col;
    pl.width = 2;
    pl.opa = LV_OPA_COVER;
    pl.round_start = 1;
    pl.round_end = 1;
    pl.p1 = (lv_point_precise_t){ playhead_x, oy + 16 };
    pl.p2 = (lv_point_precise_t){ playhead_x, oy + 94 };
    lv_draw_line(layer, &pl);

    lv_draw_rect_dsc_t ph;
    lv_draw_rect_dsc_init(&ph);
    ph.bg_color = playhead_col;
    ph.bg_opa = 64;
    ph.radius = LV_RADIUS_CIRCLE;
    lv_area_t ha = { playhead_x - 6, oy + 9, playhead_x + 6, oy + 21 };
    lv_draw_rect(layer, &ph, &ha);

    ph.bg_opa = LV_OPA_COVER;
    lv_area_t pa2 = { playhead_x - 3, oy + 12, playhead_x + 3, oy + 18 };
    lv_draw_rect(layer, &ph, &pa2);
}

static const char *mode_label_zh(const rec_ctx_t *ctx, const hw_dsp_telemetry_t *tel)
{
    if(tel->paused) return "已暂停";
    if(tel->rec_mode[0]) {
        if(strcmp(tel->rec_mode, "directional") == 0) return "单人定向";
        if(strcmp(tel->rec_mode, "conference") == 0)  return "会议全景";
        if(strcmp(tel->rec_mode, "music_live") == 0)  return "音乐现场";
    }
    if(strcmp(tel->scene, "directional") == 0) return "单人定向";
    if(strcmp(tel->scene, "conference") == 0)  return "会议模式";
    if(strcmp(tel->scene, "music_live") == 0)  return "现场原声";
    if(ctx->mode_idx > 0 && ctx->mode_idx < 4) return k_rec_mode_labels[ctx->mode_idx];
    return "自动场景";
}

static void refresh_ui(rec_ctx_t *ctx, const hw_dsp_telemetry_t *tel, const hw_snapshot_t *snap)
{
    const m3_theme_t *th = m3_theme_get();
    lv_label_set_text(ctx->lbl_scene, mode_label_zh(ctx, tel));
    ctx->recording = tel->recording;
    ctx->doa_active = tel->recording && !tel->paused && (tel->doa_conf >= 0.12f || tel->peak_pct >= 8);
    if(tel->recording) lv_obj_add_flag(ctx->lbl_ready, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(ctx->lbl_ready, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_text_color(ctx->lbl_timer, tel->recording ? th->on_surface : th->on_surface_variant, 0);
    lv_obj_set_style_bg_color(ctx->rec_dot,
                              tel->recording ? (tel->paused ? th->primary : lv_color_hex(0xFFB4AB)) : th->outline, 0);

    uint32_t sec = tel->recording ? tel->elapsed_ms / 1000u : 0;
    uint32_t hh = sec / 3600u;
    uint32_t mm = (sec % 3600u) / 60u;
    uint32_t ss = sec % 60u;
    char tbuf[16];
    snprintf(tbuf, sizeof(tbuf), "%02u:%02u:%02u", (unsigned)hh, (unsigned)mm, (unsigned)ss);
    lv_label_set_text(ctx->lbl_timer, tbuf);

    int batt = (snap->battery >= 0 && snap->battery <= 100) ? snap->battery : 86;
    char bbuf[16];
    snprintf(bbuf, sizeof(bbuf), "%d%%", batt);
    lv_label_set_text(ctx->lbl_batt, bbuf);

    double free_gib = snap->disk_total_gib - snap->disk_used_gib;
    if(free_gib < 0.1) free_gib = 4.7;
    double rem_hours = ctx->smoke ? 18.4 : (free_gib / 0.506);
    if(rem_hours > 99.9) rem_hours = 99.9;
    char rbuf[32];
    snprintf(rbuf, sizeof(rbuf), "剩余 %.1fh", rem_hours);
    lv_label_set_text(ctx->lbl_rem, rbuf);
}

static void insert_mark_now(rec_ctx_t *ctx, const hw_dsp_telemetry_t *tel)
{
    if(!tel->recording) return;
    hw_rec_mark();
    if(ctx->mark_vis_count >= MAX_MARKS) {
        memmove(&ctx->mark_bar_pos[0], &ctx->mark_bar_pos[1], (MAX_MARKS - 1) * sizeof(int));
        memmove(&ctx->mark_id[0], &ctx->mark_id[1], (MAX_MARKS - 1) * sizeof(int));
        ctx->mark_vis_count = MAX_MARKS - 1;
    }
    ctx->mark_bar_pos[ctx->mark_vis_count] = WAVE_BARS - 2;
    ctx->mark_id[ctx->mark_vis_count] = tel->mark_count + 1;
    ctx->mark_vis_count++;
    char msg[32];
    snprintf(msg, sizeof(msg), "已打标 M%d", tel->mark_count + 1);
    show_toast(ctx, msg);
    lv_obj_invalidate(ctx->wave_card);
}

static void cycle_recording_mode(rec_ctx_t *ctx)
{
    hw_rec_config_t config;
    hw_rec_config_get(&config);
    for(int i = 0; i < 4; i++) if(strcmp(config.mode, k_rec_modes[i]) == 0) ctx->mode_idx = i;
    ctx->mode_idx = (ctx->mode_idx + 1) % 4;
    hw_rec_set_mode(k_rec_modes[ctx->mode_idx]);
    hw_haptic_confirm();
    char msg[48];
    snprintf(msg, sizeof(msg), "模式：%s", k_rec_mode_labels[ctx->mode_idx]);
    show_toast(ctx, msg);

    hw_dsp_telemetry_t tel;
    hw_rec_poll_telemetry(&tel);
    hw_snapshot_t snap;
    hw_snapshot(&snap);
    refresh_ui(ctx, &tel, &snap);
}

static void recorder_dots(lv_obj_t *page, unsigned active)
{
    const m3_theme_t *th = m3_theme_get();
    for(unsigned i = 0; i < 2; i++) {
        lv_obj_t *dot = m3_create_clean_obj(page);
        lv_obj_set_size(dot, 6, 6);
        lv_obj_set_pos(dot, 151 + (int)i*12, 306);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(dot, i == active ? th->primary : th->surface_high, 0);
    }
}

static const unsigned k_rec_rates[3] = { 96000, 48000, 16000 };

static void recorder_settings_sync(rec_ctx_t *ctx)
{
    hw_rec_config_t config;
    hw_rec_config_get(&config);
    const m3_theme_t *th = m3_theme_get();
    for(int i = 0; i < 4; i++) {
        bool on = strcmp(config.mode, k_rec_modes[i]) == 0;
        lv_obj_set_style_bg_color(ctx->mode_btn[i], on ? th->primary : th->surface, 0);
        lv_obj_set_style_text_color(ctx->mode_btn[i], on ? th->on_primary : th->on_surface_variant, 0);
    }
    for(int i = 0; i < 3; i++) {
        bool on = config.sample_rate == k_rec_rates[i];
        lv_obj_set_style_bg_color(ctx->rate_btn[i], on ? th->primary : th->surface, 0);
        lv_obj_set_style_text_color(ctx->rate_btn[i], on ? th->on_primary : th->on_surface_variant, 0);
    }
    m3_switch_set_checked(ctx->dual_switch, config.dual_save, false);
    if(ctx->dual_sub) {
        lv_label_set_text(ctx->dual_sub,
                          config.dual_save ? "额外存一份 8 通道无损原声" : "仅保存降噪成品 WAV");
    }
}

static void recorder_setting_click(lv_event_t *e)
{
    rec_ctx_t *ctx = lv_event_get_user_data(e);
    int choice = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e));
    hw_rec_config_t config;
    hw_rec_config_get(&config);
    if(choice < 4) snprintf(config.mode, sizeof(config.mode), "%s", k_rec_modes[choice]);
    else if(choice < 7) config.sample_rate = k_rec_rates[choice - 4];
    else config.dual_save = !config.dual_save;
    if(hw_rec_config_save(&config)) hw_haptic_confirm();
    recorder_settings_sync(ctx);
}

static lv_obj_t *recorder_segment(lv_obj_t *parent, rec_ctx_t *ctx,
                                 const char *label, int choice, const lv_font_t *font)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *btn = m3_create_clean_obj(parent);
    lv_obj_set_size(btn, 0, 42);
    lv_obj_set_flex_grow(btn, 1);
    lv_obj_set_style_radius(btn, 14, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(btn, font, 0);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(btn, (void *)(intptr_t)choice);
    lv_obj_add_event_cb(btn, recorder_setting_click, LV_EVENT_CLICKED, ctx);
    m3_attach_ripple(btn, th->primary, LV_OPA_20);
    lv_obj_t *text = lv_label_create(btn);
    lv_label_set_text(text, label);
    lv_obj_set_width(text, LV_PCT(100));
    lv_obj_set_style_text_align(text, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(text);
    return btn;
}

static void recorder_settings_pop(void *user)
{
    rec_ctx_t *ctx = user;
    ctx->settings_page = NULL;
    memset(ctx->mode_btn, 0, sizeof(ctx->mode_btn));
    memset(ctx->rate_btn, 0, sizeof(ctx->rate_btn));
    ctx->dual_switch = NULL;
    ctx->dual_sub = NULL;
}

static void recorder_open_settings(rec_ctx_t *ctx)
{
    if(ctx->settings_page) return;
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *page = m3_create_clean_obj(ctx->root);
    ctx->settings_page = page;
    lv_obj_set_size(page, 320, 320);
    lv_obj_set_style_bg_color(page, th->bg, 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
    m3_create_app_topbar(page, "录音设置", NULL, NULL);
    lv_obj_t *col = m3_create_clean_obj(page);
    lv_obj_set_size(col, 296, 254);
    lv_obj_set_pos(col, 12, 46);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 6, 0);
    lv_obj_set_style_pad_bottom(col, 6, 0);
    lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(col, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(col, LV_SCROLLBAR_MODE_OFF);
    m3_create_section_label(col, "场景模式");
    lv_obj_t *modes = m3_create_group(col, 296);
    lv_obj_t *mode_row = m3_create_group_item(modes, 50);
    lv_obj_set_style_pad_all(mode_row, 4, 0);
    lv_obj_set_style_pad_column(mode_row, 4, 0);
    for(int i = 0; i < 4; i++)
        ctx->mode_btn[i] = recorder_segment(mode_row, ctx, k_rec_mode_labels[i], i, &font_cjk_14);
    m3_create_section_label(col, "采样率 · 24bit");
    lv_obj_t *rates = m3_create_group(col, 296);
    lv_obj_t *rate_row = m3_create_group_item(rates, 50);
    lv_obj_set_style_pad_all(rate_row, 4, 0);
    lv_obj_set_style_pad_column(rate_row, 4, 0);
    static const char *const labels[] = { "96k", "48k", "16k" };
    for(int i = 0; i < 3; i++)
        ctx->rate_btn[i] = recorder_segment(rate_row, ctx, labels[i], i + 4, &font_cjk_16);
    lv_obj_t *save = m3_create_group(col, 296);
    lv_obj_t *save_row = m3_create_group_item(save, 66);
    lv_obj_set_style_pad_left(save_row, 14, 0);
    lv_obj_set_style_pad_right(save_row, 12, 0);
    lv_obj_set_style_pad_column(save_row, 8, 0);
    lv_obj_add_flag(save_row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(save_row, (void *)(intptr_t)7);
    lv_obj_add_event_cb(save_row, recorder_setting_click, LV_EVENT_CLICKED, ctx);
    m3_attach_ripple(save_row, th->primary, LV_OPA_20);

    lv_obj_t *save_txt = m3_create_clean_obj(save_row);
    lv_obj_set_flex_grow(save_txt, 1);
    lv_obj_set_height(save_txt, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(save_txt, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(save_txt, 2, 0);

    lv_obj_t *save_label = lv_label_create(save_txt);
    lv_label_set_text(save_label, "同时保存原始8麦");
    lv_obj_set_style_text_font(save_label, &font_cjk_16, 0);
    lv_obj_set_style_text_color(save_label, th->on_surface, 0);

    ctx->dual_sub = lv_label_create(save_txt);
    lv_label_set_text(ctx->dual_sub, "仅保存降噪成品 WAV");
    lv_obj_set_style_text_font(ctx->dual_sub, &font_cjk_14, 0);
    lv_obj_set_style_text_color(ctx->dual_sub, th->on_surface_variant, 0);
    lv_label_set_long_mode(ctx->dual_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(ctx->dual_sub, LV_PCT(100));

    ctx->dual_switch = m3_create_switch(save_row, false);
    lv_obj_remove_flag(ctx->dual_switch, LV_OBJ_FLAG_CLICKABLE);
    recorder_dots(page, 1);
    recorder_settings_sync(ctx);
    shell_app_push_page(page, recorder_settings_pop, ctx);
}

static void *recorder_create(lv_obj_t *root, const SogouAppHost *host)
{
    const m3_theme_t *th = m3_theme_get();
    rec_ctx_t *ctx = calloc(1, sizeof(*ctx));
    ctx->host = host;
    ctx->root = root;
    ctx->smoke = host && host->is_smoke_mode ? host->is_smoke_mode() : false;
    /* DOA ALWAYS initializes at 0 deg (Top Center, directly above top dual directional mics!) */
    ctx->doa_deg = 0.0f;
    ctx->doa_target_deg = 0.0f;
    ctx->doa_conf = 0.90f;
    ctx->doa_vis_conf = 0.90f;

    /* High-density natural speech waveform baseline (46 uniform 3px bars) */
    static const float init_amps[WAVE_BARS] = {
        0.14f, 0.24f, 0.38f, 0.52f, 0.40f, 0.26f, 0.16f, 0.12f, 0.28f, 0.58f,
        0.82f, 0.74f, 0.46f, 0.64f, 0.50f, 0.30f, 0.18f, 0.12f, 0.22f, 0.48f,
        0.76f, 0.92f, 0.84f, 0.62f, 0.44f, 0.68f, 0.86f, 0.58f, 0.34f, 0.20f,
        0.14f, 0.26f, 0.54f, 0.74f, 0.62f, 0.88f, 0.76f, 0.48f, 0.32f, 0.56f,
        0.80f, 0.90f, 0.66f, 0.42f, 0.60f, 0.78f
    };
    memcpy(ctx->amps, init_amps, sizeof(init_amps));

    if(ctx->smoke) {
        ctx->mark_vis_count = 3;
        ctx->mark_bar_pos[0] = 10; ctx->mark_id[0] = 1;
        ctx->mark_bar_pos[1] = 22; ctx->mark_id[1] = 2;
        ctx->mark_bar_pos[2] = 35; ctx->mark_id[2] = 3;
    }

    /* Full-screen DOA Perimeter Glow Layer (0 deg = top center) */
    ctx->doa_layer = m3_create_clean_obj(root);
    lv_obj_set_size(ctx->doa_layer, SOGOU_SCREEN_W, SOGOU_SCREEN_H);
    lv_obj_set_pos(ctx->doa_layer, 0, 0);
    lv_obj_add_event_cb(ctx->doa_layer, doa_draw_cb, LV_EVENT_DRAW_POST, ctx);

    /* Top Wear OS 6 mode pill ("● 智能追踪") */
    lv_obj_t *pill = m3_create_clean_obj(root);
    lv_obj_set_size(pill, LV_SIZE_CONTENT, 34);
    lv_obj_align(pill, LV_ALIGN_TOP_MID, 0, 24);
    lv_obj_set_style_radius(pill, 17, 0);
    lv_obj_set_style_bg_color(pill, th->surface, 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(pill, 1, 0);
    lv_obj_set_style_border_color(pill, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(pill, 16, 0);
    lv_obj_set_style_pad_left(pill, 13, 0);
    lv_obj_set_style_pad_right(pill, 15, 0);
    lv_obj_set_layout(pill, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(pill, 8, 0);

    ctx->rec_dot = m3_create_clean_obj(pill);
    lv_obj_set_size(ctx->rec_dot, 8, 8);
    lv_obj_set_style_radius(ctx->rec_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ctx->rec_dot, lv_color_hex(0xFFB4AB), 0);
    lv_obj_set_style_bg_opa(ctx->rec_dot, LV_OPA_COVER, 0);

    ctx->lbl_scene = lv_label_create(pill);
    lv_label_set_text(ctx->lbl_scene, "智能追踪");
    lv_obj_set_style_text_font(ctx->lbl_scene, &font_cjk_14, 0);
    lv_obj_set_style_text_color(ctx->lbl_scene, th->on_surface, 0);

    /* Balanced watch-scale tabular timer ("00:14:28") — tightened from 50px to 42px */
    ctx->lbl_timer = lv_label_create(root);
    lv_label_set_text(ctx->lbl_timer, "00:14:28");
    lv_obj_set_style_text_font(ctx->lbl_timer, &font_num_42, 0);
    lv_obj_set_style_text_color(ctx->lbl_timer, th->on_surface, 0);
    lv_obj_set_style_text_letter_space(ctx->lbl_timer, -1, 0);
    lv_obj_align(ctx->lbl_timer, LV_ALIGN_TOP_MID, 0, 68);

    /* Balanced Pixel Recorder x M3 Waveform Card (284x104, radius=22) */
    ctx->wave_card = m3_create_clean_obj(root);
    lv_obj_set_size(ctx->wave_card, 284, 104);
    lv_obj_align(ctx->wave_card, LV_ALIGN_TOP_MID, 0, 128);
    lv_obj_set_style_radius(ctx->wave_card, 22, 0);
    lv_obj_set_style_bg_color(ctx->wave_card, th->waveform_bg, 0);
    lv_obj_set_style_bg_opa(ctx->wave_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ctx->wave_card, 1, 0);
    lv_obj_set_style_border_color(ctx->wave_card, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(ctx->wave_card, 15, 0);
    lv_obj_add_event_cb(ctx->wave_card, waveform_draw_cb, LV_EVENT_DRAW_POST, ctx);
    ctx->lbl_ready = lv_label_create(root);
    lv_label_set_text(ctx->lbl_ready, "待命 · 按录音键开始");
    lv_obj_set_style_text_font(ctx->lbl_ready, &font_cjk_14, 0);
    lv_obj_set_style_text_color(ctx->lbl_ready, th->on_surface_variant, 0);
    lv_obj_align(ctx->lbl_ready, LV_ALIGN_TOP_MID, 0, 236);
    recorder_dots(root, 0);

    /* Chunky Wear OS 6 Bottom Status Capsule (16px bold tabular + 20px Material Symbols) */
    lv_obj_t *capsule = m3_create_clean_obj(root);
    lv_obj_set_size(capsule, LV_SIZE_CONTENT, 40);
    lv_obj_align(capsule, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_set_style_radius(capsule, 20, 0);
    lv_obj_set_style_bg_color(capsule, th->surface_low, 0);
    lv_obj_set_style_bg_opa(capsule, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(capsule, 1, 0);
    lv_obj_set_style_border_color(capsule, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(capsule, 16, 0);
    lv_obj_set_style_pad_hor(capsule, 16, 0);
    lv_obj_set_layout(capsule, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(capsule, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(capsule, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(capsule, 6, 0);

    lv_obj_t *batt_ic = lv_label_create(capsule);
    lv_label_set_text(batt_ic, M3_ICON_BATTERY);
    lv_obj_set_style_text_font(batt_ic, &font_icon_20, 0);
    lv_obj_set_style_text_color(batt_ic, th->primary, 0);

    ctx->lbl_batt = lv_label_create(capsule);
    lv_label_set_text(ctx->lbl_batt, "86%");
    lv_obj_set_style_text_font(ctx->lbl_batt, &font_cjk_16, 0);
    lv_obj_set_style_text_color(ctx->lbl_batt, th->on_surface, 0);

    lv_obj_t *sep = m3_create_clean_obj(capsule);
    lv_obj_set_size(sep, 4, 4);
    lv_obj_set_style_radius(sep, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(sep, th->outline, 0);
    lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
    lv_obj_set_style_margin_hor(sep, 4, 0);

    lv_obj_t *stor_ic = lv_label_create(capsule);
    lv_label_set_text(stor_ic, M3_ICON_STORAGE);
    lv_obj_set_style_text_font(stor_ic, &font_icon_20, 0);
    lv_obj_set_style_text_color(stor_ic, th->primary, 0);

    ctx->lbl_rem = lv_label_create(capsule);
    lv_label_set_text(ctx->lbl_rem, "剩余 18.4h");
    lv_obj_set_style_text_font(ctx->lbl_rem, &font_cjk_16, 0);
    lv_obj_set_style_text_color(ctx->lbl_rem, th->on_surface, 0);

    /* Transient Material 3 Toast Pill (shown on MARK / Mode switch) */
    ctx->toast_pill = m3_create_clean_obj(root);
    lv_obj_set_size(ctx->toast_pill, LV_SIZE_CONTENT, 38);
    lv_obj_align(ctx->toast_pill, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_set_style_radius(ctx->toast_pill, 19, 0);
    lv_obj_set_style_bg_color(ctx->toast_pill, th->primary_container, 0);
    lv_obj_set_style_bg_opa(ctx->toast_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(ctx->toast_pill, 16, 0);
    lv_obj_set_layout(ctx->toast_pill, LV_LAYOUT_FLEX);
    lv_obj_set_flex_align(ctx->toast_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(ctx->toast_pill, LV_OBJ_FLAG_HIDDEN);

    ctx->toast_lbl = lv_label_create(ctx->toast_pill);
    lv_label_set_text(ctx->toast_lbl, "");
    lv_obj_set_style_text_font(ctx->toast_lbl, &font_cjk_15, 0);
    lv_obj_set_style_text_color(ctx->toast_lbl, th->on_primary_container, 0);

    hw_snapshot_t snap;
    hw_snapshot(&snap);
    hw_dsp_telemetry_t tel;
    hw_rec_poll_telemetry(&tel);
    ctx->doa_deg = tel.doa_deg;
    ctx->doa_target_deg = tel.doa_deg;
    ctx->doa_conf = ctx->smoke ? 0.90f : tel.doa_conf;
    ctx->doa_vis_conf = ctx->doa_conf;
    refresh_ui(ctx, &tel, &snap);

    return ctx;
}

static void recorder_destroy(void *vctx)
{
    free(vctx);
}

static bool recorder_key(void *vctx, unsigned code, int value)
{
    rec_ctx_t *ctx = (rec_ctx_t *)vctx;
    if(!ctx) return false;

    hw_dsp_telemetry_t tel;
    hw_rec_poll_telemetry(&tel);
    if(code == KEY_LEFT && value == 1) { recorder_open_settings(ctx); return true; }
    if((code == KEY_RIGHT || code == KEY_BACK) && value == 1) return false;

    /* Physical REC key (KEY_PLAY / KEY_RECORD): Start / Pause / Resume */
    if((code == KEY_PLAY || code == KEY_RECORD) && value == 1) {
        if(!tel.recording) hw_rec_start();
        else if(!tel.paused) hw_rec_pause();
        else hw_rec_resume();
        hw_haptic_tap();
        hw_rec_poll_telemetry(&tel);
        hw_snapshot_t snap;
        hw_snapshot(&snap);
        refresh_ui(ctx, &tel, &snap);
        return true;
    }

    /* Physical MARK key (KEY_MODE):
     *   Short press (< 600ms) -> Insert MARK (NEVER stops recording!)
     *   Long press (>= 600ms) -> Cycle recording mode (auto -> directional -> conference -> music_live) */
    if(code == KEY_MODE || code == KEY_BOOKMARKS) {
        if(value == 1) {
            ctx->mark_down = true;
            ctx->mark_long_fired = false;
            ctx->mark_hold_ms = 0;
        } else if(value == 0) {
            if(ctx->mark_down) {
                bool was_long = ctx->mark_long_fired;
                ctx->mark_down = false;
                ctx->mark_long_fired = false;
                ctx->mark_hold_ms = 0;
                if(!was_long) {
                    insert_mark_now(ctx, &tel);
                }
            }
        }
        return true;
    }

    /* Physical STOP key (KEY_MICMUTE): Stop & Save recording */
    if(code == KEY_MICMUTE && value == 1) {
        if(tel.recording) {
            hw_rec_stop();
            if(ctx->host && ctx->host->notify) {
                ctx->host->notify("录音已保存", "点击前往录音库播放");
            }
            hw_rec_poll_telemetry(&tel);
            hw_snapshot_t snap;
            hw_snapshot(&snap);
            refresh_ui(ctx, &tel, &snap);
            return true;
        }
        return false;
    }

    return false;
}

static void recorder_tick(void *vctx, uint32_t now_ms)
{
    rec_ctx_t *ctx = (rec_ctx_t *)vctx;
    if(!ctx || ctx->smoke) return;

    uint32_t dt = (ctx->prev_tick_ms != 0 && now_ms >= ctx->prev_tick_ms) ? (now_ms - ctx->prev_tick_ms) : 17u;
    ctx->prev_tick_ms = now_ms;

    /* Handle KEY_MODE (MARK) long press >= 600ms cleanly */
    if(ctx->mark_down && !ctx->mark_long_fired) {
        ctx->mark_hold_ms += dt;
        if(ctx->mark_hold_ms >= MARK_LONGPRESS_MS) {
            ctx->mark_long_fired = true;
            cycle_recording_mode(ctx);
        }
    }

    /* Auto-hide transient toast */
    if(ctx->toast_rem_ms > 0) {
        if(dt >= ctx->toast_rem_ms) {
            ctx->toast_rem_ms = 0;
            if(ctx->toast_pill && lv_obj_is_valid(ctx->toast_pill)) {
                lv_obj_add_flag(ctx->toast_pill, LV_OBJ_FLAG_HIDDEN);
            }
        } else {
            ctx->toast_rem_ms -= dt;
        }
    }

    if(now_ms - ctx->last_poll_ms < 100u) return; /* 10Hz telemetry & waveform scroll */
    ctx->last_poll_ms = now_ms;

    hw_dsp_telemetry_t tel;
    hw_rec_poll_telemetry(&tel);
    hw_snapshot_t snap;
    hw_snapshot(&snap);

    /* Smooth confidence-gated DOA opacity & shortest-arc angle interpolation */
    float target_conf = tel.doa_conf;
    if(target_conf < 0.0f) target_conf = 0.0f;
    if(target_conf > 1.0f) target_conf = 1.0f;
    if(!tel.recording || tel.paused) target_conf = 0.0f;
    ctx->doa_conf = target_conf;
    float alpha = (target_conf > ctx->doa_vis_conf) ? 0.40f : 0.14f;
    ctx->doa_vis_conf += (target_conf - ctx->doa_vis_conf) * alpha;

    if(target_conf >= 0.12f || tel.peak_pct >= 8) {
        ctx->doa_target_deg = tel.doa_deg;
    }
    float diff = ctx->doa_target_deg - ctx->doa_deg;
    while(diff > 180.0f) diff -= 360.0f;
    while(diff < -180.0f) diff += 360.0f;
    ctx->doa_deg += diff * 0.28f;
    while(ctx->doa_deg < 0.0f) ctx->doa_deg += 360.0f;
    while(ctx->doa_deg >= 360.0f) ctx->doa_deg -= 360.0f;

    /* Scroll waveform bars & mark flags left by 1 slot when actively recording */
    if(tel.recording && !tel.paused) {
        memmove(&ctx->amps[0], &ctx->amps[1], (WAVE_BARS - 1) * sizeof(float));
        float norm = (float)tel.peak_pct / 100.0f;
        if(norm < 0.10f) norm = 0.10f;
        if(norm > 1.0f) norm = 1.0f;
        ctx->amps[WAVE_BARS - 1] = norm;

        int dst = 0;
        for(int m = 0; m < ctx->mark_vis_count; m++) {
            ctx->mark_bar_pos[m]--;
            if(ctx->mark_bar_pos[m] >= 0) {
                ctx->mark_bar_pos[dst] = ctx->mark_bar_pos[m];
                ctx->mark_id[dst] = ctx->mark_id[m];
                dst++;
            }
        }
        ctx->mark_vis_count = dst;
    }

    refresh_ui(ctx, &tel, &snap);
    if(ctx->settings_page) recorder_settings_sync(ctx);
    lv_obj_invalidate(ctx->doa_layer);
    lv_obj_invalidate(ctx->wave_card);
}

static const SogouAppDescriptor g_recorder_desc = {
    .api_version = SOGOU_APP_API_VERSION,
    .id          = "recorder",
    .title       = "录音机",
    .icon_glyph  = M3_ICON_MIC,
    .on_create   = recorder_create,
    .on_destroy  = recorder_destroy,
    .on_key      = recorder_key,
    .on_tick     = recorder_tick
};

const SogouAppDescriptor *sogou_app_entry(void)
{
    return &g_recorder_desc;
}
