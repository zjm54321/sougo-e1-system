#include "sogou_app_sdk.h"
#include "font_cjk.h"
#include <linux/input.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI_F 3.1415926535f
#define FEEDBACK_DURATION_MS 900u

typedef enum {
    PRES_FB_IDLE     = 0,
    PRES_FB_PREV     = 1, /* 上一页 */
    PRES_FB_NEXT     = 2, /* 下一页 */
    PRES_FB_PRESENT  = 3, /* 放映 */
    PRES_FB_BLACKOUT = 4, /* 黑屏 */
    PRES_FB_EXIT     = 5  /* 退出 */
} pres_fb_t;

typedef struct {
    const SogouAppHost *host;
    lv_obj_t *root;
    lv_obj_t *bt_pill;
    lv_obj_t *bt_ic;
    lv_obj_t *bt_lbl;
    lv_obj_t *bt_chev;
    lv_obj_t *hero_stage;
    lv_obj_t *hero_btn;
    lv_obj_t *hero_ic;
    lv_obj_t *hero_lbl;
    pres_fb_t fb_kind;
    uint32_t fb_rem_ms;
    float fb_alpha;
    bool bt_connected;
    bool blackout;
    bool smoke;
    uint32_t prev_tick_ms;
    uint32_t last_poll_ms;
} pres_ctx_t;

static bool check_bt_connected(void)
{
    hw_bt_device_t devs[8];
    int n = hw_bt_get_devices(devs, 8);
    for(int i = 0; i < n; i++) {
        if(devs[i].connected) return true;
    }
    hw_snapshot_t snap;
    hw_snapshot(&snap);
    return snap.bt_mic.running;
}

static void draw_arc_seg(lv_layer_t *layer, float cx, float cy, float radius,
                         float start_deg, float sweep_deg, int segs,
                         lv_color_t color, int32_t width, lv_opa_t opa)
{
    if(segs < 2 || sweep_deg <= 0.5f || opa == 0) return;

    lv_draw_line_dsc_t dsc;
    lv_draw_line_dsc_init(&dsc);
    dsc.color = color;
    dsc.width = width;
    dsc.opa = opa;

    float px0 = 0.0f;
    float py0 = 0.0f;
    for(int i = 0; i <= segs; i++) {
        float deg = start_deg + sweep_deg * ((float)i / (float)segs);
        float rad = (deg - 90.0f) * (PI_F / 180.0f);
        float px = cx + cosf(rad) * radius;
        float py = cy + sinf(rad) * radius;
        if(i > 0) {
            dsc.round_start = (i == 1) ? 1 : 0;
            dsc.round_end = (i == segs) ? 1 : 0;
            dsc.p1 = (lv_point_precise_t){ (lv_value_precise_t)px0, (lv_value_precise_t)py0 };
            dsc.p2 = (lv_point_precise_t){ (lv_value_precise_t)px, (lv_value_precise_t)py };
            lv_draw_line(layer, &dsc);
        }
        px0 = px;
        py0 = py;
    }
}

static void hero_stage_draw_cb(lv_event_t *e)
{
    pres_ctx_t *ctx = (pres_ctx_t *)lv_event_get_user_data(e);
    if(!ctx) return;

    lv_layer_t *layer = lv_event_get_layer(e);
    lv_obj_t *obj = lv_event_get_target_obj(e);
    const m3_theme_t *th = m3_theme_get();

    lv_area_t box;
    lv_obj_get_coords(obj, &box);
    float cx = 0.5f * (float)(box.x1 + box.x2);
    float cy = 0.5f * (float)(box.y1 + box.y2);

    /* Subtle outer orbit track */
    draw_arc_seg(layer, cx, cy, 67.0f, 0.0f, 360.0f, 40,
                 ctx->bt_connected ? th->surface_high : th->surface, 2, 190);

    /* Expressive directional pulse arc during key feedback */
    if(ctx->fb_kind != PRES_FB_IDLE && ctx->fb_alpha > 0.02f) {
        lv_opa_t a_main = (lv_opa_t)lroundf(ctx->fb_alpha * 255.0f);
        lv_opa_t a_glow = (lv_opa_t)lroundf(ctx->fb_alpha * 88.0f);
        lv_color_t col = (ctx->fb_kind == PRES_FB_EXIT) ? th->error
                       : (ctx->fb_kind == PRES_FB_BLACKOUT) ? th->tertiary
                       : th->primary;

        if(ctx->fb_kind == PRES_FB_PREV) {
            /* Left / upward directional sweep */
            draw_arc_seg(layer, cx, cy, 67.0f, 215.0f, 110.0f, 20, col, 8, a_glow);
            draw_arc_seg(layer, cx, cy, 67.0f, 215.0f, 110.0f, 20, col, 4, a_main);
        } else if(ctx->fb_kind == PRES_FB_NEXT) {
            /* Right / downward directional sweep */
            draw_arc_seg(layer, cx, cy, 67.0f, 35.0f, 110.0f, 20, col, 8, a_glow);
            draw_arc_seg(layer, cx, cy, 67.0f, 35.0f, 110.0f, 20, col, 4, a_main);
        } else {
            /* Full radial confirmation ring for 放映 / 黑屏 / 退出 */
            draw_arc_seg(layer, cx, cy, 67.0f, 0.0f, 360.0f, 40, col, 8, a_glow);
            draw_arc_seg(layer, cx, cy, 67.0f, 0.0f, 360.0f, 40, col, 4, a_main);
        }
    }
}

static void refresh_bt_pill(pres_ctx_t *ctx)
{
    if(!ctx) return;
    const m3_theme_t *th = m3_theme_get();
    ctx->bt_connected = check_bt_connected();

    if(ctx->bt_connected) {
        lv_obj_set_style_bg_color(ctx->bt_pill, th->primary_container, 0);
        lv_obj_set_style_border_width(ctx->bt_pill, 0, 0);
        lv_label_set_text(ctx->bt_ic, M3_ICON_BLUETOOTH);
        lv_obj_set_style_text_color(ctx->bt_ic, th->on_primary_container, 0);
        lv_label_set_text(ctx->bt_lbl, "蓝牙已连接");
        lv_obj_set_style_text_color(ctx->bt_lbl, th->on_primary_container, 0);
        lv_obj_add_flag(ctx->bt_chev, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_set_style_bg_color(ctx->bt_pill, th->surface_low, 0);
        lv_obj_set_style_border_width(ctx->bt_pill, 1, 0);
        lv_obj_set_style_border_color(ctx->bt_pill, th->outline_variant, 0);
        lv_label_set_text(ctx->bt_ic, M3_ICON_BT_SEARCH);
        lv_obj_set_style_text_color(ctx->bt_ic, th->primary, 0);
        lv_label_set_text(ctx->bt_lbl, "等待蓝牙连接");
        lv_obj_set_style_text_color(ctx->bt_lbl, th->on_surface, 0);
        lv_obj_remove_flag(ctx->bt_chev, LV_OBJ_FLAG_HIDDEN);
    }
}

static void refresh_hero_visual(pres_ctx_t *ctx, bool animate_morph)
{
    if(!ctx || !ctx->hero_btn || !lv_obj_is_valid(ctx->hero_btn)) return;
    const m3_theme_t *th = m3_theme_get();

    const char *icon = M3_ICON_PRESENTER;
    const char *label = ctx->blackout ? "黑屏中" : (ctx->bt_connected ? "已就绪" : "翻页待命");
    lv_color_t bg = th->surface_low;
    lv_color_t ic_col = ctx->blackout ? th->tertiary
                      : (ctx->bt_connected ? th->primary : th->on_surface_variant);
    lv_color_t lbl_col = ctx->blackout ? th->tertiary : th->on_surface_variant;
    int32_t target_r = 58;

    switch(ctx->fb_kind) {
    case PRES_FB_PREV:
        icon = M3_ICON_BACK;
        label = "上一页";
        bg = th->primary;
        ic_col = th->on_primary;
        lbl_col = th->on_primary;
        target_r = 32;
        break;
    case PRES_FB_NEXT:
        icon = M3_ICON_CHEVRON_R;
        label = "下一页";
        bg = th->primary;
        ic_col = th->on_primary;
        lbl_col = th->on_primary;
        target_r = 32;
        break;
    case PRES_FB_PRESENT:
        icon = M3_ICON_PLAY;
        label = "放映";
        bg = th->primary;
        ic_col = th->on_primary;
        lbl_col = th->on_primary;
        target_r = 32;
        break;
    case PRES_FB_BLACKOUT:
        icon = M3_ICON_MOON;
        label = "黑屏";
        bg = th->primary_container;
        ic_col = th->on_primary_container;
        lbl_col = th->on_primary_container;
        target_r = 32;
        break;
    case PRES_FB_EXIT:
        icon = M3_ICON_STOP;
        label = "退出";
        bg = th->error_container;
        ic_col = th->on_error_container;
        lbl_col = th->on_error_container;
        target_r = 32;
        break;
    case PRES_FB_IDLE:
    default:
        break;
    }

    lv_obj_set_style_bg_color(ctx->hero_btn, bg, 0);
    lv_label_set_text(ctx->hero_ic, icon);
    lv_obj_set_style_text_color(ctx->hero_ic, ic_col, 0);
    lv_label_set_text(ctx->hero_lbl, label);
    lv_obj_set_style_text_color(ctx->hero_lbl, lbl_col, 0);

    if(animate_morph && !ctx->smoke) {
        int32_t cur_r = lv_obj_get_style_radius(ctx->hero_btn, 0);
        if(cur_r != target_r) {
            m3_morph_radius(ctx->hero_btn, cur_r, target_r, 240);
        }
        if(ctx->fb_kind != PRES_FB_IDLE) {
            m3_animate_bloom(ctx->hero_btn, 228, 256, 260);
        }
    } else {
        lv_obj_set_style_radius(ctx->hero_btn, target_r, 0);
    }
    lv_obj_invalidate(ctx->hero_stage);
}

static void trigger_feedback(pres_ctx_t *ctx, pres_fb_t kind)
{
    if(!ctx) return;
    ctx->fb_kind = kind;
    ctx->fb_rem_ms = FEEDBACK_DURATION_MS;
    ctx->fb_alpha = 1.0f;
    refresh_hero_visual(ctx, true);
}

static void on_bt_pill_click_cb(lv_event_t *e)
{
    pres_ctx_t *ctx = (pres_ctx_t *)lv_event_get_user_data(e);
    if(!ctx) return;

    hw_haptic_tap();
    if(!ctx->bt_connected) {
        hw_bt_set_enabled(true);
        hw_bt_set_pair_mode(true);
        if(ctx->host && ctx->host->open_app) {
            ctx->host->open_app("settings");
        }
    } else {
        refresh_bt_pill(ctx);
    }
}

static void on_hero_click_cb(lv_event_t *e)
{
    pres_ctx_t *ctx = (pres_ctx_t *)lv_event_get_user_data(e);
    if(!ctx) return;
    hw_haptic_tap();
    trigger_feedback(ctx, PRES_FB_NEXT);
}

static void *presenter_create(lv_obj_t *root, const SogouAppHost *host)
{
    const m3_theme_t *th = m3_theme_get();
    pres_ctx_t *ctx = calloc(1, sizeof(*ctx));
    ctx->host = host;
    ctx->root = root;
    ctx->smoke = host && host->is_smoke_mode ? host->is_smoke_mode() : false;

    /* Activate Bluetooth BLE HID presenter mode on mount */
    hw_presenter_set_active(true);

    /* Clean centered 18px Wear OS header (ZERO top-left back button) */
    m3_create_app_topbar(root, "翻页笔", NULL, NULL);

    /* Top BT Connection Pill (links to pair when disconnected) */
    ctx->bt_pill = m3_create_clean_obj(root);
    lv_obj_set_size(ctx->bt_pill, LV_SIZE_CONTENT, 32);
    lv_obj_align(ctx->bt_pill, LV_ALIGN_TOP_MID, 0, 46);
    lv_obj_set_style_radius(ctx->bt_pill, 16, 0);
    lv_obj_set_style_bg_color(ctx->bt_pill, th->surface_low, 0);
    lv_obj_set_style_bg_opa(ctx->bt_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(ctx->bt_pill, 13, 0);
    lv_obj_set_layout(ctx->bt_pill, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(ctx->bt_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ctx->bt_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(ctx->bt_pill, 6, 0);
    lv_obj_add_flag(ctx->bt_pill, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(ctx->bt_pill, th->primary, LV_OPA_20);
    lv_obj_add_event_cb(ctx->bt_pill, on_bt_pill_click_cb, LV_EVENT_CLICKED, ctx);

    ctx->bt_ic = lv_label_create(ctx->bt_pill);
    lv_label_set_text(ctx->bt_ic, M3_ICON_BT_SEARCH);
    lv_obj_set_style_text_font(ctx->bt_ic, &font_icon_16, 0);
    lv_obj_set_style_text_color(ctx->bt_ic, th->primary, 0);

    ctx->bt_lbl = lv_label_create(ctx->bt_pill);
    lv_label_set_text(ctx->bt_lbl, "等待蓝牙连接");
    lv_obj_set_style_text_font(ctx->bt_lbl, &font_cjk_14, 0);
    lv_obj_set_style_text_color(ctx->bt_lbl, th->on_surface, 0);

    ctx->bt_chev = lv_label_create(ctx->bt_pill);
    lv_label_set_text(ctx->bt_chev, M3_ICON_CHEVRON_R);
    lv_obj_set_style_text_font(ctx->bt_chev, &font_icon_16, 0);
    lv_obj_set_style_text_color(ctx->bt_chev, th->primary, 0);

    /* Centered Expressive Slide-Direction Feedback Hero */
    ctx->hero_stage = m3_create_clean_obj(root);
    lv_obj_set_size(ctx->hero_stage, 148, 148);
    lv_obj_align(ctx->hero_stage, LV_ALIGN_TOP_MID, 0, 88);
    lv_obj_add_event_cb(ctx->hero_stage, hero_stage_draw_cb, LV_EVENT_DRAW_POST, ctx);

    ctx->hero_btn = m3_create_clean_obj(ctx->hero_stage);
    lv_obj_set_size(ctx->hero_btn, 116, 116);
    lv_obj_center(ctx->hero_btn);
    lv_obj_set_style_radius(ctx->hero_btn, 58, 0);
    lv_obj_set_style_bg_color(ctx->hero_btn, th->surface_low, 0);
    lv_obj_set_style_bg_opa(ctx->hero_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(ctx->hero_btn, 1, 0);
    lv_obj_set_style_border_color(ctx->hero_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(ctx->hero_btn, 14, 0);
    lv_obj_set_layout(ctx->hero_btn, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(ctx->hero_btn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ctx->hero_btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(ctx->hero_btn, 4, 0);
    lv_obj_add_flag(ctx->hero_btn, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(ctx->hero_btn, th->on_primary, LV_OPA_30);
    lv_obj_add_event_cb(ctx->hero_btn, on_hero_click_cb, LV_EVENT_CLICKED, ctx);

    ctx->hero_ic = lv_label_create(ctx->hero_btn);
    lv_label_set_text(ctx->hero_ic, M3_ICON_PRESENTER);
    lv_obj_set_style_text_font(ctx->hero_ic, &font_icon_38, 0);
    lv_obj_set_style_text_color(ctx->hero_ic, th->primary, 0);

    ctx->hero_lbl = lv_label_create(ctx->hero_btn);
    lv_label_set_text(ctx->hero_lbl, "翻页待命");
    lv_obj_set_style_text_font(ctx->hero_lbl, &font_cjk_18, 0);
    lv_obj_set_style_text_color(ctx->hero_lbl, th->on_surface_variant, 0);

    /* Ultra-Clean Compact Key-Cap Legend */
    lv_obj_t *legend = m3_create_card(root, 296, 56, 20);
    lv_obj_set_pos(legend, 12, 248);
    lv_obj_set_style_pad_hor(legend, 12, 0);
    lv_obj_set_style_pad_ver(legend, 7, 0);
    lv_obj_set_layout(legend, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(legend, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(legend, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(legend, 3, 0);

    lv_obj_t *l1 = lv_label_create(legend);
    lv_label_set_text(l1, "音量± 翻页 · 录音 放映");
    lv_obj_set_style_text_font(l1, &font_cjk_14, 0);
    lv_obj_set_style_text_color(l1, th->on_surface, 0);

    lv_obj_t *l2 = lv_label_create(legend);
    lv_label_set_text(l2, "M 黑屏 · 停止 退出");
    lv_obj_set_style_text_font(l2, &font_cjk_14, 0);
    lv_obj_set_style_text_color(l2, th->on_surface_variant, 0);

    refresh_bt_pill(ctx);
    refresh_hero_visual(ctx, false);
    return ctx;
}

static void presenter_destroy(void *vctx)
{
    pres_ctx_t *ctx = (pres_ctx_t *)vctx;
    if(ctx && ctx->hero_btn && lv_obj_is_valid(ctx->hero_btn)) {
        lv_anim_delete(ctx->hero_btn, NULL);
    }
    hw_presenter_set_active(false);
    free(ctx);
}

static bool presenter_key(void *vctx, unsigned code, int value)
{
    pres_ctx_t *ctx = (pres_ctx_t *)vctx;
    if(!ctx || value != 1) return false;

    if(code == KEY_VOLUMEUP) {
        hw_haptic_tap();
        trigger_feedback(ctx, PRES_FB_PREV);
        return true;
    }
    if(code == KEY_VOLUMEDOWN) {
        hw_haptic_tap();
        trigger_feedback(ctx, PRES_FB_NEXT);
        return true;
    }
    if(code == KEY_PLAY || code == KEY_RECORD) {
        ctx->blackout = false;
        hw_haptic_confirm();
        trigger_feedback(ctx, PRES_FB_PRESENT);
        return true;
    }
    if(code == KEY_MODE || code == KEY_BOOKMARKS) {
        ctx->blackout = !ctx->blackout;
        hw_haptic_tap();
        trigger_feedback(ctx, PRES_FB_BLACKOUT);
        return true;
    }
    if(code == KEY_MICMUTE || code == KEY_ESC) {
        ctx->blackout = false;
        hw_haptic_tap();
        trigger_feedback(ctx, PRES_FB_EXIT);
        return true;
    }
    return false;
}

static void presenter_tick(void *vctx, uint32_t now_ms)
{
    pres_ctx_t *ctx = (pres_ctx_t *)vctx;
    if(!ctx || ctx->smoke) return;

    uint32_t dt = (ctx->prev_tick_ms != 0 && now_ms >= ctx->prev_tick_ms)
                      ? (now_ms - ctx->prev_tick_ms) : 17u;
    ctx->prev_tick_ms = now_ms;

    if(ctx->fb_rem_ms > 0u) {
        if(dt >= ctx->fb_rem_ms) {
            ctx->fb_rem_ms = 0u;
            ctx->fb_alpha = 0.0f;
            ctx->fb_kind = PRES_FB_IDLE;
            refresh_hero_visual(ctx, true);
        } else {
            ctx->fb_rem_ms -= dt;
            ctx->fb_alpha = (float)ctx->fb_rem_ms / (float)FEEDBACK_DURATION_MS;
            lv_obj_invalidate(ctx->hero_stage);
        }
    }

    if(now_ms - ctx->last_poll_ms >= 800u) {
        ctx->last_poll_ms = now_ms;
        bool prev_bt = ctx->bt_connected;
        refresh_bt_pill(ctx);
        if(prev_bt != ctx->bt_connected && ctx->fb_kind == PRES_FB_IDLE) {
            refresh_hero_visual(ctx, false);
        }
    }
}

static const SogouAppDescriptor g_presenter_desc = {
    .api_version = SOGOU_APP_API_VERSION,
    .id          = "presenter",
    .title       = "翻页笔",
    .icon_glyph  = M3_ICON_PRESENTER,
    .on_create   = presenter_create,
    .on_destroy  = presenter_destroy,
    .on_key      = presenter_key,
    .on_tick     = presenter_tick
};

const SogouAppDescriptor *sogou_app_entry(void)
{
    return &g_presenter_desc;
}
