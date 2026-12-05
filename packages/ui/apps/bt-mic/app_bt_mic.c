#include "sogou_app_sdk.h"
#include "font_cjk.h"
#include <linux/input.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI_F 3.1415926535f

typedef struct {
    const SogouAppHost *host;
    lv_obj_t *root;
    lv_obj_t *ring_canvas;
    lv_obj_t *ring_icon;
    lv_obj_t *status_pill;
    lv_obj_t *status_dot;
    lv_obj_t *lbl_status;
    lv_obj_t *ic_usb;
    lv_obj_t *ic_nr;
    lv_obj_t *sw_usb;
    lv_obj_t *sw_nr;
    float level;
    float anim_phase;
    bool usb_active;
    bool bt_active;
    bool nr_on;
    bool smoke;
    uint32_t last_poll_ms;
    uint32_t last_anim_ms;
} audio_ctx_t;

static void draw_circle_arc(lv_layer_t *layer, float cx, float cy, float radius,
                            float start_deg, float sweep_deg, int segs,
                            lv_color_t color, int32_t width, lv_opa_t opa)
{
    if(segs < 2 || sweep_deg <= 0.5f || opa == 0) return;

    lv_draw_line_dsc_t dsc;
    lv_draw_line_dsc_init(&dsc);
    dsc.color = color;
    dsc.width = width;
    dsc.opa = opa;

    float prev_x = 0.0f;
    float prev_y = 0.0f;
    for(int i = 0; i <= segs; i++) {
        float deg = start_deg + sweep_deg * ((float)i / (float)segs);
        float rad = (deg - 90.0f) * (PI_F / 180.0f);
        float px = cx + cosf(rad) * radius;
        float py = cy + sinf(rad) * radius;
        if(i > 0) {
            dsc.round_start = (i == 1) ? 1 : 0;
            dsc.round_end = (i == segs) ? 1 : 0;
            dsc.p1 = (lv_point_precise_t){ (lv_value_precise_t)prev_x, (lv_value_precise_t)prev_y };
            dsc.p2 = (lv_point_precise_t){ (lv_value_precise_t)px, (lv_value_precise_t)py };
            lv_draw_line(layer, &dsc);
        }
        prev_x = px;
        prev_y = py;
    }
}

static void ring_draw_cb(lv_event_t *e)
{
    audio_ctx_t *ctx = (audio_ctx_t *)lv_event_get_user_data(e);
    if(!ctx) return;

    lv_layer_t *layer = lv_event_get_layer(e);
    lv_obj_t *obj = lv_event_get_target_obj(e);
    const m3_theme_t *th = m3_theme_get();

    lv_area_t box;
    lv_obj_get_coords(obj, &box);
    float cx = 0.5f * (float)(box.x1 + box.x2);
    float cy = 0.5f * (float)(box.y1 + box.y2);

    bool active = ctx->usb_active || ctx->bt_active;
    float lvl = ctx->level;
    if(lvl < 0.0f) lvl = 0.0f;
    if(lvl > 1.0f) lvl = 1.0f;

    /* 1. Soft radial OLED aura behind the visualizer ring when active */
    if(active && lvl > 0.02f) {
        lv_draw_rect_dsc_t glow;
        lv_draw_rect_dsc_init(&glow);
        glow.bg_color = th->primary;
        glow.radius = LV_RADIUS_CIRCLE;
        for(int i = 0; i < 4; i++) {
            int r = 56 - i * 4;
            int opa = (int)lroundf((float)(8 + i * 5) * (0.45f + 0.55f * lvl));
            if(opa > 255) opa = 255;
            glow.bg_opa = (lv_opa_t)opa;
            lv_area_t ga = { (int32_t)(cx - r), (int32_t)(cy - r),
                             (int32_t)(cx + r), (int32_t)(cy + r) };
            lv_draw_rect(layer, &glow, &ga);
        }
    }

    /* 2. Full 360-degree recessed track ring */
    draw_circle_arc(layer, cx, cy, 50.0f, 0.0f, 360.0f, 40,
                    active ? th->surface_high : th->surface, 6, LV_OPA_COVER);

    /* 3. Dynamic expressive audio-level arc */
    if(active) {
        float sweep = 68.0f + lvl * 276.0f;
        float start = -sweep * 0.5f;
        draw_circle_arc(layer, cx, cy, 50.0f, start, sweep, 40, th->primary, 8, 72);
        draw_circle_arc(layer, cx, cy, 50.0f, start, sweep, 40, th->primary, 5, LV_OPA_COVER);
        draw_circle_arc(layer, cx, cy, 50.0f, start + sweep * 0.25f, sweep * 0.50f, 20,
                        lv_color_hex(0xEDF4FF), 2, 185);
    } else {
        /* Subtle calm standby top arc accent */
        draw_circle_arc(layer, cx, cy, 50.0f, -24.0f, 48.0f, 12, th->outline, 3, 140);
    }
}

static void refresh_ui(audio_ctx_t *ctx, bool animate_switches)
{
    if(!ctx) return;
    const m3_theme_t *th = m3_theme_get();

    hw_usb_config_t ucfg;
    memset(&ucfg, 0, sizeof(ucfg));
    hw_usb_get_config(&ucfg);

    hw_snapshot_t snap;
    hw_snapshot(&snap);

    ctx->usb_active = (strcmp(ucfg.function, "audio") == 0);
    ctx->bt_active = snap.bt_mic.running;
    ctx->nr_on = snap.bt_mic.nr_on;

    bool active = ctx->usb_active || ctx->bt_active;

    /* Status badge: USB 音频 / 蓝牙音频 / 待命 */
    const char *st_text = "待命";
    if(ctx->usb_active) st_text = "USB 音频";
    else if(ctx->bt_active) st_text = "蓝牙音频";

    lv_label_set_text(ctx->lbl_status, st_text);
    lv_obj_set_style_bg_color(ctx->status_pill, active ? th->primary_container : th->surface_low, 0);
    lv_obj_set_style_bg_color(ctx->status_dot, active ? th->primary : th->outline, 0);
    lv_obj_set_style_text_color(ctx->lbl_status, active ? th->on_primary_container : th->on_surface_variant, 0);

    lv_obj_set_style_text_color(ctx->ring_icon, active ? th->primary : th->on_surface_variant, 0);
    lv_obj_set_style_text_color(ctx->ic_usb, ctx->usb_active ? th->primary : th->on_surface_variant, 0);
    lv_obj_set_style_text_color(ctx->ic_nr, ctx->nr_on ? th->primary : th->on_surface_variant, 0);

    m3_switch_set_checked(ctx->sw_usb, ctx->usb_active, animate_switches);
    m3_switch_set_checked(ctx->sw_nr, ctx->nr_on, animate_switches);

    if(ctx->smoke) {
        ctx->level = active ? 0.68f : 0.0f;
    }
    lv_obj_invalidate(ctx->ring_canvas);
}

static void on_usb_audio_toggle_cb(lv_event_t *e)
{
    audio_ctx_t *ctx = (audio_ctx_t *)lv_event_get_user_data(e);
    if(!ctx) return;

    hw_usb_config_t ucfg;
    memset(&ucfg, 0, sizeof(ucfg));
    hw_usb_get_config(&ucfg);

    bool next = (strcmp(ucfg.function, "audio") != 0);
    hw_haptic_confirm();
    hw_usb_set_function(next ? "audio" : "charge");
    refresh_ui(ctx, !ctx->smoke);
}

static void on_nr_toggle_cb(lv_event_t *e)
{
    audio_ctx_t *ctx = (audio_ctx_t *)lv_event_get_user_data(e);
    if(!ctx) return;

    hw_haptic_tap();
    hw_bt_mic_cmd("toggle-nr");
    refresh_ui(ctx, !ctx->smoke);
}

static lv_obj_t *add_group_toggle(lv_obj_t *group, const char *icon, const char *title,
                                  lv_event_cb_t cb, audio_ctx_t *ctx,
                                  lv_obj_t **out_ic, lv_obj_t **out_sw)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *row = m3_create_group_item(group, 49);
    lv_obj_set_style_pad_hor(row, 14, 0);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(row, th->primary, LV_OPA_20);
    lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, ctx);

    lv_obj_t *left = m3_create_clean_obj(row);
    lv_obj_set_size(left, 200, 32);
    lv_obj_set_layout(left, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(left, 10, 0);

    lv_obj_t *ic = lv_label_create(left);
    lv_label_set_text(ic, icon);
    lv_obj_set_style_text_font(ic, &font_icon_20, 0);
    lv_obj_set_style_text_color(ic, th->primary, 0);
    *out_ic = ic;

    lv_obj_t *lbl = lv_label_create(left);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, &font_cjk_16, 0);
    lv_obj_set_style_text_color(lbl, th->on_surface, 0);

    *out_sw = m3_create_switch(row, false);
    lv_obj_remove_flag(*out_sw, LV_OBJ_FLAG_CLICKABLE);
    return row;
}

static void *bt_mic_create(lv_obj_t *root, const SogouAppHost *host)
{
    const m3_theme_t *th = m3_theme_get();
    audio_ctx_t *ctx = calloc(1, sizeof(*ctx));
    ctx->host = host;
    ctx->root = root;
    ctx->smoke = host && host->is_smoke_mode ? host->is_smoke_mode() : false;

    /* Clean centered 18px Wear OS header (ZERO top-left back button) */
    m3_create_app_topbar(root, "电脑音频", NULL, NULL);

    /* Hero Circular Expressive Level Visualizer Ring */
    ctx->ring_canvas = m3_create_clean_obj(root);
    lv_obj_set_size(ctx->ring_canvas, 120, 120);
    lv_obj_align(ctx->ring_canvas, LV_ALIGN_TOP_MID, 0, 46);
    lv_obj_add_event_cb(ctx->ring_canvas, ring_draw_cb, LV_EVENT_DRAW_POST, ctx);

    lv_obj_t *hub = m3_create_clean_obj(ctx->ring_canvas);
    lv_obj_set_size(hub, 78, 78);
    lv_obj_center(hub);
    lv_obj_set_style_radius(hub, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(hub, th->surface_low, 0);
    lv_obj_set_style_bg_opa(hub, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(hub, 1, 0);
    lv_obj_set_style_border_color(hub, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(hub, 14, 0);

    ctx->ring_icon = lv_label_create(hub);
    lv_label_set_text(ctx->ring_icon, M3_ICON_HEADSET_MIC);
    lv_obj_set_style_text_font(ctx->ring_icon, &font_icon_38, 0);
    lv_obj_set_style_text_color(ctx->ring_icon, th->on_surface_variant, 0);
    lv_obj_center(ctx->ring_icon);

    /* Clean Connection Status Badge (USB 音频 / 蓝牙音频 / 待命) */
    ctx->status_pill = m3_create_clean_obj(root);
    lv_obj_set_size(ctx->status_pill, LV_SIZE_CONTENT, 28);
    lv_obj_align(ctx->status_pill, LV_ALIGN_TOP_MID, 0, 172);
    lv_obj_set_style_radius(ctx->status_pill, 14, 0);
    lv_obj_set_style_bg_color(ctx->status_pill, th->surface_low, 0);
    lv_obj_set_style_bg_opa(ctx->status_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(ctx->status_pill, 14, 0);
    lv_obj_set_layout(ctx->status_pill, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(ctx->status_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ctx->status_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(ctx->status_pill, 7, 0);

    ctx->status_dot = m3_create_clean_obj(ctx->status_pill);
    lv_obj_set_size(ctx->status_dot, 8, 8);
    lv_obj_set_style_radius(ctx->status_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ctx->status_dot, th->outline, 0);
    lv_obj_set_style_bg_opa(ctx->status_dot, LV_OPA_COVER, 0);

    ctx->lbl_status = lv_label_create(ctx->status_pill);
    lv_label_set_text(ctx->lbl_status, "待命");
    lv_obj_set_style_text_font(ctx->lbl_status, &font_cjk_14, 0);
    lv_obj_set_style_text_color(ctx->lbl_status, th->on_surface_variant, 0);

    /* Grouped 2-Row Expressive Control Card */
    lv_obj_t *grp = m3_create_group(root, 296);
    lv_obj_set_pos(grp, 12, 208);

    add_group_toggle(grp, M3_ICON_USB, "用作电脑音频",
                     on_usb_audio_toggle_cb, ctx, &ctx->ic_usb, &ctx->sw_usb);
    add_group_toggle(grp, M3_ICON_GRAPHIC_EQ, "AI 降噪",
                     on_nr_toggle_cb, ctx, &ctx->ic_nr, &ctx->sw_nr);

    hw_bt_mic_refresh();
    refresh_ui(ctx, false);
    return ctx;
}

static void bt_mic_destroy(void *vctx)
{
    free(vctx);
}

static bool bt_mic_key(void *vctx, unsigned code, int value)
{
    audio_ctx_t *ctx = (audio_ctx_t *)vctx;
    if(!ctx || value != 1) return false;
    if(code == KEY_PLAY || code == KEY_RECORD) {
        hw_haptic_tap();
        hw_bt_mic_cmd("toggle-nr");
        refresh_ui(ctx, !ctx->smoke);
        return true;
    }
    return false;
}

static void bt_mic_tick(void *vctx, uint32_t now_ms)
{
    audio_ctx_t *ctx = (audio_ctx_t *)vctx;
    if(!ctx || ctx->smoke) return;

    if(now_ms - ctx->last_poll_ms >= 600u) {
        ctx->last_poll_ms = now_ms;
        hw_bt_mic_refresh();
        refresh_ui(ctx, false);
    }

    if(now_ms - ctx->last_anim_ms >= 50u) {
        ctx->last_anim_ms = now_ms;
        bool active = ctx->usb_active || ctx->bt_active;
        float target = 0.0f;
        if(active) {
            hw_snapshot_t snap;
            hw_snapshot(&snap);
            if(snap.dsp.peak_pct > 5) {
                target = (float)snap.dsp.peak_pct / 100.0f;
            } else {
                ctx->anim_phase += 0.16f;
                target = 0.42f + 0.22f * sinf(ctx->anim_phase) + 0.10f * sinf(ctx->anim_phase * 2.1f);
            }
            if(target < 0.12f) target = 0.12f;
            if(target > 1.0f) target = 1.0f;
        }
        float diff = target - ctx->level;
        if(fabsf(diff) > 0.005f) {
            ctx->level += diff * (active ? 0.24f : 0.18f);
            lv_obj_invalidate(ctx->ring_canvas);
        }
    }
}

static const SogouAppDescriptor g_bt_mic_desc = {
    .api_version = SOGOU_APP_API_VERSION,
    .id          = "bt-mic",
    .title       = "电脑音频",
    .icon_glyph  = M3_ICON_HEADSET_MIC,
    .on_create   = bt_mic_create,
    .on_destroy  = bt_mic_destroy,
    .on_key      = bt_mic_key,
    .on_tick     = bt_mic_tick
};

const SogouAppDescriptor *sogou_app_entry(void)
{
    return &g_bt_mic_desc;
}
