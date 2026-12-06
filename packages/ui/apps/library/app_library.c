#include "sogou_app_sdk.h"
#include "font_cjk.h"
#include "shell_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LIB_ITEMS 24
#define SCRUB_TRACK_W 264
#define SCRUB_MIN_FILL 24
#define SCRUB_MAX_FILL 256

typedef struct {
    const SogouAppHost *host;
    lv_obj_t *root;
    lv_obj_t *list;
    lv_obj_t *confirm_modal;
    bool confirm_from_detail;

    /* Retained playback detail subpage (pushed via shell_app_push_page) */
    lv_obj_t *detail_page;
    lv_obj_t *detail_out_pill;
    lv_obj_t *detail_out_ic;
    lv_obj_t *detail_out_lbl;
    lv_obj_t *detail_lbl_cur;
    lv_obj_t *detail_lbl_dur;
    lv_obj_t *detail_scrub_track;
    lv_obj_t *detail_scrub_fill;
    lv_obj_t *detail_play_btn;
    lv_obj_t *detail_play_ic;
    int detail_idx;
    uint32_t detail_pos_ms;
    bool detail_was_playing;

    hw_recording_item_t items[MAX_LIB_ITEMS];
    int count;
    int pending_del_idx;
    uint32_t last_tick_ms;
    uint32_t prev_tick_ms;
    bool was_playing;
    bool smoke;
} lib_ctx_t;

static void rebuild_list(lib_ctx_t *ctx);
static void rebuild_list_now(lib_ctx_t *ctx);
static void rebuild_list_async(void *data) { rebuild_list_now((lib_ctx_t *)data); }

static void rebuild_list(lib_ctx_t *ctx)
{
    if(!ctx) return;
    if(ctx->host && ctx->host->is_smoke_mode && ctx->host->is_smoke_mode()) {
        rebuild_list_now(ctx);
        return;
    }
    lv_async_call_cancel(rebuild_list_async, ctx);
    lv_async_call(rebuild_list_async, ctx);
}

static void format_duration(char *buf, size_t sz, uint32_t sec)
{
    unsigned hh = (unsigned)(sec / 3600u);
    unsigned mm = (unsigned)((sec % 3600u) / 60u);
    unsigned ss = (unsigned)(sec % 60u);
    if(hh > 0u) {
        snprintf(buf, sz, "%u:%02u:%02u", hh, mm, ss);
    } else {
        snprintf(buf, sz, "%02u:%02u", mm, ss);
    }
}

static const char *recording_title(const hw_recording_item_t *item, char *title, size_t size)
{
    int y, m, d, h, min, sec;
    if((sscanf(item->filename, "REC_%4d%2d%2d_%2d%2d%2d", &y, &m, &d, &h, &min, &sec) == 6 ||
        sscanf(item->filename, "MIN_%4d%2d%2d_%2d%2d%2d", &y, &m, &d, &h, &min, &sec) == 6) &&
       y >= 2000 && m >= 1 && m <= 12 && d >= 1 && d <= 31 &&
       h >= 0 && h < 24 && min >= 0 && min < 60 && sec >= 0 && sec < 60) {
        snprintf(title, size, "%04d-%02d-%02d %02d:%02d", y, m, d, h, min);
        return title;
    }
    return item->filename;
}

static bool is_bt_audio_connected(void)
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

static bool is_item_playing(const lib_ctx_t *ctx, int idx)
{
    if(!ctx || idx < 0 || idx >= ctx->count) return false;
    char cur[256] = "";
    return hw_playback_is_active(cur, sizeof(cur)) &&
           strcmp(cur, ctx->items[idx].fullpath) == 0;
}

static void close_confirm_modal(lib_ctx_t *ctx)
{
    if(!ctx) return;
    if(ctx->confirm_modal && lv_obj_is_valid(ctx->confirm_modal)) {
        lv_obj_delete_async(ctx->confirm_modal);
    }
    ctx->confirm_modal = NULL;
    ctx->confirm_from_detail = false;
    ctx->pending_del_idx = -1;
}

static void on_del_cancel_cb(lv_event_t *e)
{
    lib_ctx_t *ctx = (lib_ctx_t *)lv_event_get_user_data(e);
    hw_haptic_tap();
    close_confirm_modal(ctx);
}

static void on_del_confirm_cb(lv_event_t *e)
{
    lib_ctx_t *ctx = (lib_ctx_t *)lv_event_get_user_data(e);
    if(!ctx) return;
    hw_haptic_confirm();
    int idx = ctx->pending_del_idx;
    bool from_detail = ctx->confirm_from_detail;
    close_confirm_modal(ctx);

    if(idx >= 0 && idx < ctx->count) {
        hw_recording_delete(ctx->items[idx].fullpath);
        ctx->count = hw_recordings_scan(ctx->items, MAX_LIB_ITEMS);
        rebuild_list(ctx);
    }
    if(from_detail && ctx->detail_page) {
        shell_request_back();
    }
}

static void open_confirm_modal(lib_ctx_t *ctx, lv_obj_t *parent, int idx, bool from_detail)
{
    if(!ctx || !parent || idx < 0 || idx >= ctx->count) return;
    close_confirm_modal(ctx);
    ctx->pending_del_idx = idx;
    ctx->confirm_from_detail = from_detail;

    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *ov = m3_create_clean_obj(parent);
    lv_obj_set_size(ov, SOGOU_SCREEN_W, SOGOU_SCREEN_H);
    lv_obj_set_pos(ov, 0, 0);
    lv_obj_set_style_bg_color(ov, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(ov, 220, 0);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_CLICKABLE);
    ctx->confirm_modal = ov;

    lv_obj_t *dlg = m3_create_card(ov, 280, 178, 28);
    lv_obj_set_style_bg_color(dlg, th->surface, 0);
    lv_obj_center(dlg);
    lv_obj_set_style_pad_all(dlg, 18, 0);
    lv_obj_set_layout(dlg, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(dlg, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(dlg, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *title = lv_label_create(dlg);
    lv_label_set_text(title, "删除此录音？");
    lv_obj_set_style_text_font(title, &font_cjk_18, 0);
    lv_obj_set_style_text_color(title, th->on_surface, 0);

    lv_obj_t *fname = lv_label_create(dlg);
    char display_title[32];
    lv_label_set_text(fname, recording_title(&ctx->items[idx], display_title, sizeof(display_title)));
    lv_obj_set_width(fname, 244);
    lv_label_set_long_mode(fname, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(fname, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(fname, &font_cjk_14, 0);
    lv_obj_set_style_text_color(fname, th->on_surface_variant, 0);

    lv_obj_t *btns = m3_create_clean_obj(dlg);
    lv_obj_set_size(btns, 244, 46);
    lv_obj_set_layout(btns, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(btns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btns, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *c_btn = m3_create_pill_btn(btns, NULL, "取消", th->surface_high, th->on_surface, 114, 44);
    lv_obj_add_event_cb(c_btn, on_del_cancel_cb, LV_EVENT_CLICKED, ctx);

    lv_obj_t *d_btn = m3_create_pill_btn(btns, NULL, "删除", th->error_container, th->on_error_container, 114, 44);
    lv_obj_add_event_cb(d_btn, on_del_confirm_cb, LV_EVENT_CLICKED, ctx);
}

/* =========================================================================
 * Retained Playback Detail Subpage (Interactive Left-Edge Swipe-Back)
 * ========================================================================= */

static void refresh_detail_ui(lib_ctx_t *ctx, bool animate_morph)
{
    if(!ctx || !ctx->detail_page || !lv_obj_is_valid(ctx->detail_page)) return;
    if(ctx->detail_idx < 0 || ctx->detail_idx >= ctx->count) return;

    const m3_theme_t *th = m3_theme_get();
    const hw_recording_item_t *it = &ctx->items[ctx->detail_idx];
    uint32_t total_ms = (it->duration_sec > 0u ? it->duration_sec : 1u) * 1000u;
    if(ctx->detail_pos_ms > total_ms) ctx->detail_pos_ms = total_ms;

    bool playing = is_item_playing(ctx, ctx->detail_idx);

    /* Audio output badge: 蓝牙 vs 扬声器 */
    bool bt = is_bt_audio_connected();
    if(ctx->detail_out_ic && lv_obj_is_valid(ctx->detail_out_ic)) {
        lv_label_set_text(ctx->detail_out_ic, bt ? M3_ICON_BLUETOOTH : M3_ICON_VOLUME);
        lv_obj_set_style_text_color(ctx->detail_out_ic, bt ? th->on_primary_container : th->primary, 0);
    }
    if(ctx->detail_out_lbl && lv_obj_is_valid(ctx->detail_out_lbl)) {
        lv_label_set_text(ctx->detail_out_lbl, bt ? "蓝牙" : "扬声器");
        lv_obj_set_style_text_color(ctx->detail_out_lbl, bt ? th->on_primary_container : th->on_surface, 0);
    }
    if(ctx->detail_out_pill && lv_obj_is_valid(ctx->detail_out_pill)) {
        lv_obj_set_style_bg_color(ctx->detail_out_pill, bt ? th->primary_container : th->surface_low, 0);
    }

    /* Scrubber fill & timestamps */
    char cur_buf[16];
    format_duration(cur_buf, sizeof(cur_buf), ctx->detail_pos_ms / 1000u);
    if(ctx->detail_lbl_cur && lv_obj_is_valid(ctx->detail_lbl_cur)) {
        lv_label_set_text(ctx->detail_lbl_cur, cur_buf);
    }
    if(ctx->detail_scrub_fill && lv_obj_is_valid(ctx->detail_scrub_fill)) {
        int32_t fw = SCRUB_MIN_FILL +
                     (int32_t)(((uint64_t)ctx->detail_pos_ms * (SCRUB_MAX_FILL - SCRUB_MIN_FILL)) / total_ms);
        if(fw < SCRUB_MIN_FILL) fw = SCRUB_MIN_FILL;
        if(fw > SCRUB_MAX_FILL) fw = SCRUB_MAX_FILL;
        lv_obj_set_width(ctx->detail_scrub_fill, fw);
    }

    /* Play / Pause Expressive Morphing Circle Button */
    if(ctx->detail_play_ic && lv_obj_is_valid(ctx->detail_play_ic)) {
        lv_label_set_text(ctx->detail_play_ic, playing ? M3_ICON_PAUSE : M3_ICON_PLAY);
    }
    if(ctx->detail_play_btn && lv_obj_is_valid(ctx->detail_play_btn)) {
        int32_t target_r = playing ? 26 : 42;
        if(animate_morph && !ctx->smoke && playing != ctx->detail_was_playing) {
            m3_morph_radius(ctx->detail_play_btn, playing ? 42 : 26, target_r, 260);
        } else {
            lv_obj_set_style_radius(ctx->detail_play_btn, target_r, 0);
        }
    }
    ctx->detail_was_playing = playing;
}

static void on_detail_pop(void *user)
{
    lib_ctx_t *ctx = (lib_ctx_t *)user;
    if(!ctx) return;
    if(ctx->confirm_from_detail) {
        ctx->confirm_modal = NULL;
        ctx->confirm_from_detail = false;
        ctx->pending_del_idx = -1;
    }
    ctx->detail_page = NULL;
    ctx->detail_out_pill = NULL;
    ctx->detail_out_ic = NULL;
    ctx->detail_out_lbl = NULL;
    ctx->detail_lbl_cur = NULL;
    ctx->detail_lbl_dur = NULL;
    ctx->detail_scrub_track = NULL;
    ctx->detail_scrub_fill = NULL;
    ctx->detail_play_btn = NULL;
    ctx->detail_play_ic = NULL;
    ctx->detail_idx = -1;
    rebuild_list(ctx);
}

static void on_detail_play_cb(lv_event_t *e)
{
    lib_ctx_t *ctx = (lib_ctx_t *)lv_event_get_user_data(e);
    if(!ctx || ctx->detail_idx < 0 || ctx->detail_idx >= ctx->count) return;

    hw_haptic_confirm();
    const hw_recording_item_t *it = &ctx->items[ctx->detail_idx];
    if(is_item_playing(ctx, ctx->detail_idx)) {
        hw_playback_stop();
    } else {
        uint32_t total_ms = (it->duration_sec > 0u ? it->duration_sec : 1u) * 1000u;
        if(ctx->detail_pos_ms >= total_ms) ctx->detail_pos_ms = 0;
        hw_playback_start(it->fullpath);
    }
    refresh_detail_ui(ctx, true);
}

static void on_detail_restart_cb(lv_event_t *e)
{
    lib_ctx_t *ctx = (lib_ctx_t *)lv_event_get_user_data(e);
    if(!ctx || ctx->detail_idx < 0 || ctx->detail_idx >= ctx->count) return;

    hw_haptic_tap();
    ctx->detail_pos_ms = 0;
    if(is_item_playing(ctx, ctx->detail_idx)) {
        hw_playback_start(ctx->items[ctx->detail_idx].fullpath);
    }
    refresh_detail_ui(ctx, false);
}

static void on_detail_scrubber_cb(lv_event_t *e)
{
    lib_ctx_t *ctx = (lib_ctx_t *)lv_event_get_user_data(e);
    if(!ctx || ctx->detail_idx < 0 || ctx->detail_idx >= ctx->count) return;
    if(!ctx->detail_scrub_track || !lv_obj_is_valid(ctx->detail_scrub_track)) return;

    lv_indev_t *indev = lv_indev_active();
    if(!indev) return;
    lv_point_t pt;
    lv_indev_get_point(indev, &pt);

    lv_area_t a;
    lv_obj_get_coords(ctx->detail_scrub_track, &a);
    int32_t span = a.x2 - a.x1;
    if(span <= 0) return;

    int32_t rel = pt.x - a.x1;
    if(rel < 0) rel = 0;
    if(rel > span) rel = span;

    const hw_recording_item_t *it = &ctx->items[ctx->detail_idx];
    uint32_t total_ms = (it->duration_sec > 0u ? it->duration_sec : 1u) * 1000u;
    ctx->detail_pos_ms = (uint32_t)(((uint64_t)rel * total_ms) / (uint64_t)span);
    refresh_detail_ui(ctx, false);
}

static void on_detail_del_cb(lv_event_t *e)
{
    lib_ctx_t *ctx = (lib_ctx_t *)lv_event_get_user_data(e);
    if(!ctx || !ctx->detail_page || ctx->detail_idx < 0 || ctx->detail_idx >= ctx->count) return;
    hw_haptic_tap();
    open_confirm_modal(ctx, ctx->detail_page, ctx->detail_idx, true);
}

static void open_detail_page(lib_ctx_t *ctx, int idx)
{
    if(!ctx || idx < 0 || idx >= ctx->count) return;
    if(ctx->detail_page && lv_obj_is_valid(ctx->detail_page)) return;

    const m3_theme_t *th = m3_theme_get();
    const hw_recording_item_t *it = &ctx->items[idx];

    ctx->detail_idx = idx;
    if(!is_item_playing(ctx, idx)) {
        ctx->detail_pos_ms = 0;
    }
    ctx->detail_was_playing = is_item_playing(ctx, idx);

    lv_obj_t *page = m3_create_clean_obj(ctx->root);
    lv_obj_set_size(page, SOGOU_SCREEN_W, SOGOU_SCREEN_H);
    lv_obj_set_pos(page, 0, 0);
    lv_obj_set_style_bg_color(page, th->bg, 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
    ctx->detail_page = page;

    /* Clean centered 18px Wear OS header (ZERO top-left back button) */
    char display_title[32];
    m3_create_app_topbar(page, recording_title(it, display_title, sizeof(display_title)), NULL, NULL);

    /* Audio Output Badge (扬声器 / 蓝牙) + Mark Count Pill */
    lv_obj_t *meta_row = m3_create_clean_obj(page);
    lv_obj_set_size(meta_row, 296, 30);
    lv_obj_set_pos(meta_row, 12, 48);
    lv_obj_set_layout(meta_row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(meta_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(meta_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(meta_row, 8, 0);

    lv_obj_t *out_pill = m3_create_clean_obj(meta_row);
    lv_obj_set_size(out_pill, LV_SIZE_CONTENT, 28);
    lv_obj_set_style_radius(out_pill, 14, 0);
    lv_obj_set_style_bg_color(out_pill, th->surface_low, 0);
    lv_obj_set_style_bg_opa(out_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(out_pill, 1, 0);
    lv_obj_set_style_border_color(out_pill, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(out_pill, 16, 0);
    lv_obj_set_style_pad_hor(out_pill, 11, 0);
    lv_obj_set_layout(out_pill, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(out_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(out_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(out_pill, 5, 0);
    ctx->detail_out_pill = out_pill;

    ctx->detail_out_ic = lv_label_create(out_pill);
    lv_label_set_text(ctx->detail_out_ic, M3_ICON_VOLUME);
    lv_obj_set_style_text_font(ctx->detail_out_ic, &font_icon_16, 0);
    lv_obj_set_style_text_color(ctx->detail_out_ic, th->primary, 0);

    ctx->detail_out_lbl = lv_label_create(out_pill);
    lv_label_set_text(ctx->detail_out_lbl, "扬声器");
    lv_obj_set_style_text_font(ctx->detail_out_lbl, &font_cjk_14, 0);
    lv_obj_set_style_text_color(ctx->detail_out_lbl, th->on_surface, 0);

    if(it->mark_count > 0) {
        lv_obj_t *mpill = m3_create_clean_obj(meta_row);
        lv_obj_set_size(mpill, LV_SIZE_CONTENT, 28);
        lv_obj_set_style_radius(mpill, 14, 0);
        lv_obj_set_style_bg_color(mpill, th->primary_container, 0);
        lv_obj_set_style_bg_opa(mpill, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_hor(mpill, 11, 0);
        lv_obj_set_layout(mpill, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(mpill, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(mpill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(mpill, 4, 0);

        lv_obj_t *mic = lv_label_create(mpill);
        lv_label_set_text(mic, M3_ICON_BOOKMARK);
        lv_obj_set_style_text_font(mic, &font_icon_16, 0);
        lv_obj_set_style_text_color(mic, th->on_primary_container, 0);

        char mbuf[24];
        snprintf(mbuf, sizeof(mbuf), "%d 标记", it->mark_count);
        lv_obj_t *ml = lv_label_create(mpill);
        lv_label_set_text(ml, mbuf);
        lv_obj_set_style_text_font(ml, &font_cjk_14, 0);
        lv_obj_set_style_text_color(ml, th->on_primary_container, 0);
    }

    /* Smooth M3 Expressive Playback Scrubber Card */
    lv_obj_t *scard = m3_create_card(page, 296, 94, 24);
    lv_obj_set_pos(scard, 12, 90);
    lv_obj_set_style_pad_hor(scard, 16, 0);
    lv_obj_set_style_pad_ver(scard, 14, 0);
    lv_obj_set_layout(scard, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(scard, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(scard, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *trow = m3_create_clean_obj(scard);
    lv_obj_set_size(trow, SCRUB_TRACK_W, 20);
    lv_obj_set_layout(trow, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(trow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(trow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    ctx->detail_lbl_cur = lv_label_create(trow);
    lv_label_set_text(ctx->detail_lbl_cur, "00:00");
    lv_obj_set_style_text_font(ctx->detail_lbl_cur, &font_cjk_14, 0);
    lv_obj_set_style_text_color(ctx->detail_lbl_cur, th->primary, 0);

    char dur_buf[16];
    format_duration(dur_buf, sizeof(dur_buf), it->duration_sec);
    ctx->detail_lbl_dur = lv_label_create(trow);
    char detail_meta[48];
    snprintf(detail_meta, sizeof(detail_meta), "%s%s · %.1f MB",
             strncmp(it->filename, "MIN_", 4) == 0 ? "极简 · " : "",
             dur_buf, (double)it->size_bytes / 1048576.0);
    lv_label_set_text(ctx->detail_lbl_dur, detail_meta);
    lv_obj_set_style_text_font(ctx->detail_lbl_dur, &font_cjk_14, 0);
    lv_obj_set_style_text_color(ctx->detail_lbl_dur, th->on_surface_variant, 0);

    ctx->detail_scrub_track = m3_create_clean_obj(scard);
    lv_obj_set_size(ctx->detail_scrub_track, SCRUB_TRACK_W, 36);
    lv_obj_set_style_radius(ctx->detail_scrub_track, 18, 0);
    lv_obj_set_style_bg_color(ctx->detail_scrub_track, th->surface, 0);
    lv_obj_set_style_bg_opa(ctx->detail_scrub_track, LV_OPA_COVER, 0);
    lv_obj_add_flag(ctx->detail_scrub_track, LV_OBJ_FLAG_CLICKABLE | M3_FLAG_SLIDER);
    lv_obj_add_event_cb(ctx->detail_scrub_track, on_detail_scrubber_cb, LV_EVENT_PRESSING, ctx);
    lv_obj_add_event_cb(ctx->detail_scrub_track, on_detail_scrubber_cb, LV_EVENT_CLICKED, ctx);

    ctx->detail_scrub_fill = m3_create_clean_obj(ctx->detail_scrub_track);
    lv_obj_set_size(ctx->detail_scrub_fill, SCRUB_MIN_FILL, 28);
    lv_obj_set_pos(ctx->detail_scrub_fill, 4, 4);
    lv_obj_set_style_radius(ctx->detail_scrub_fill, 14, 0);
    lv_obj_set_style_bg_color(ctx->detail_scrub_fill, th->primary, 0);
    lv_obj_set_style_bg_opa(ctx->detail_scrub_fill, LV_OPA_COVER, 0);

    lv_obj_t *thumb_bar = m3_create_clean_obj(ctx->detail_scrub_fill);
    lv_obj_set_size(thumb_bar, 4, 16);
    lv_obj_set_style_radius(thumb_bar, 2, 0);
    lv_obj_set_style_bg_color(thumb_bar, th->on_primary, 0);
    lv_obj_set_style_bg_opa(thumb_bar, LV_OPA_COVER, 0);
    lv_obj_align(thumb_bar, LV_ALIGN_RIGHT_MID, -7, 0);

    /* Bottom Expressive Controls: Restart · Play/Pause Hero · Delete */
    lv_obj_t *ctrl = m3_create_clean_obj(page);
    lv_obj_set_size(ctrl, 296, 98);
    lv_obj_set_pos(ctrl, 12, 200);
    lv_obj_set_layout(ctrl, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(ctrl, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(ctrl, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *rbtn = m3_create_clean_obj(ctrl);
    lv_obj_set_size(rbtn, 52, 52);
    lv_obj_set_style_radius(rbtn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(rbtn, th->surface_low, 0);
    lv_obj_set_style_bg_opa(rbtn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(rbtn, 1, 0);
    lv_obj_set_style_border_color(rbtn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(rbtn, 14, 0);
    lv_obj_add_flag(rbtn, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(rbtn, th->primary, LV_OPA_30);
    lv_obj_add_event_cb(rbtn, on_detail_restart_cb, LV_EVENT_CLICKED, ctx);

    lv_obj_t *ric = lv_label_create(rbtn);
    lv_label_set_text(ric, M3_ICON_REFRESH);
    lv_obj_set_style_text_font(ric, &font_icon_22, 0);
    lv_obj_set_style_text_color(ric, th->on_surface, 0);
    lv_obj_center(ric);

    ctx->detail_play_btn = m3_create_clean_obj(ctrl);
    lv_obj_set_size(ctx->detail_play_btn, 84, 84);
    lv_obj_set_style_radius(ctx->detail_play_btn, 42, 0);
    lv_obj_set_style_bg_color(ctx->detail_play_btn, th->primary, 0);
    lv_obj_set_style_bg_opa(ctx->detail_play_btn, LV_OPA_COVER, 0);
    lv_obj_add_flag(ctx->detail_play_btn, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(ctx->detail_play_btn, th->on_primary, LV_OPA_30);
    lv_obj_add_event_cb(ctx->detail_play_btn, on_detail_play_cb, LV_EVENT_CLICKED, ctx);

    ctx->detail_play_ic = lv_label_create(ctx->detail_play_btn);
    lv_label_set_text(ctx->detail_play_ic, M3_ICON_PLAY);
    lv_obj_set_style_text_font(ctx->detail_play_ic, &font_icon_38, 0);
    lv_obj_set_style_text_color(ctx->detail_play_ic, th->on_primary, 0);
    lv_obj_center(ctx->detail_play_ic);

    lv_obj_t *dbtn = m3_create_clean_obj(ctrl);
    lv_obj_set_size(dbtn, 52, 52);
    lv_obj_set_style_radius(dbtn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dbtn, th->surface_low, 0);
    lv_obj_set_style_bg_opa(dbtn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dbtn, 1, 0);
    lv_obj_set_style_border_color(dbtn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(dbtn, 14, 0);
    lv_obj_add_flag(dbtn, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(dbtn, th->error, LV_OPA_30);
    lv_obj_add_event_cb(dbtn, on_detail_del_cb, LV_EVENT_CLICKED, ctx);

    lv_obj_t *dic = lv_label_create(dbtn);
    lv_label_set_text(dic, M3_ICON_TRASH);
    lv_obj_set_style_text_font(dic, &font_icon_22, 0);
    lv_obj_set_style_text_color(dic, th->error, 0);
    lv_obj_center(dic);

    refresh_detail_ui(ctx, false);
    shell_app_push_page(page, on_detail_pop, ctx);
}

/* =========================================================================
 * Main Recording List (Android 16 Grouped Recording Cards)
 * ========================================================================= */

static void on_card_open_cb(lv_event_t *e)
{
    lib_ctx_t *ctx = (lib_ctx_t *)lv_event_get_user_data(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e));
    if(!ctx || idx < 0 || idx >= ctx->count) return;
    hw_haptic_tap();
    open_detail_page(ctx, idx);
}

static void on_list_del_click_cb(lv_event_t *e)
{
    lib_ctx_t *ctx = (lib_ctx_t *)lv_event_get_user_data(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e));
    if(!ctx || idx < 0 || idx >= ctx->count) return;
    hw_haptic_tap();
    open_confirm_modal(ctx, ctx->root, idx, false);
}

static void rebuild_list_now(lib_ctx_t *ctx)
{
    if(!ctx || !ctx->list || !lv_obj_is_valid(ctx->list)) return;
    const m3_theme_t *th = m3_theme_get();
    lv_obj_clean(ctx->list);

    char active_play[256] = "";
    bool playing = hw_playback_is_active(active_play, sizeof(active_play));

    if(ctx->count == 0) {
        lv_obj_t *box = m3_create_clean_obj(ctx->list);
        lv_obj_set_size(box, 296, 220);
        lv_obj_set_layout(box, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(box, 12, 0);

        lv_obj_t *badge = m3_create_clean_obj(box);
        lv_obj_set_size(badge, 56, 56);
        lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(badge, th->surface_low, 0);
        lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);

        lv_obj_t *ic = lv_label_create(badge);
        lv_label_set_text(ic, M3_ICON_GRAPHIC_EQ);
        lv_obj_set_style_text_font(ic, &font_icon_28, 0);
        lv_obj_set_style_text_color(ic, th->outline, 0);
        lv_obj_center(ic);

        lv_obj_t *empty = lv_label_create(box);
        lv_label_set_text(empty, "暂无录音文件");
        lv_obj_set_style_text_font(empty, &font_cjk_16, 0);
        lv_obj_set_style_text_color(empty, th->on_surface_variant, 0);
        return;
    }

    /* Android 16 Material 3 Expressive Grouped Container (24px outer mask, 3px black gaps) */
    lv_obj_t *grp = m3_create_group(ctx->list, 296);

    for(int i = 0; i < ctx->count; i++) {
        const hw_recording_item_t *it = &ctx->items[i];
        bool is_this = playing && strcmp(active_play, it->fullpath) == 0;

        lv_obj_t *item = m3_create_group_item(grp, 76);
        lv_obj_set_style_bg_color(item, is_this ? th->surface : th->surface_low, 0);
        lv_obj_set_style_pad_left(item, 12, 0);
        lv_obj_set_style_pad_right(item, 10, 0);
        lv_obj_add_flag(item, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLL_CHAIN_VER);
        lv_obj_set_user_data(item, (void *)(intptr_t)i);
        m3_attach_ripple(item, th->primary, LV_OPA_20);
        lv_obj_add_event_cb(item, on_card_open_cb, LV_EVENT_CLICKED, ctx);

        /* Left audio badge + info column */
        lv_obj_t *left = m3_create_clean_obj(item);
        lv_obj_set_size(left, 226, 56);
        lv_obj_set_layout(left, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(left, 10, 0);

        lv_obj_t *badge = m3_create_clean_obj(left);
        lv_obj_set_size(badge, 24, 24);
        lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(badge, is_this ? th->primary : th->surface, 0);
        lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);

        lv_obj_t *bic = lv_label_create(badge);
        lv_label_set_text(bic, is_this ? M3_ICON_GRAPHIC_EQ : M3_ICON_PLAY);
        lv_obj_set_style_text_font(bic, &font_icon_20, 0);
        lv_obj_set_style_text_color(bic, is_this ? th->on_primary : th->primary, 0);
        lv_obj_center(bic);

        lv_obj_t *info = m3_create_clean_obj(left);
        lv_obj_set_size(info, 192, 54);
        lv_obj_set_layout(info, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(info, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(info, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(info, 4, 0);

        lv_obj_t *name = lv_label_create(info);
        char display_title[32];
        lv_label_set_text(name, recording_title(it, display_title, sizeof(display_title)));
        lv_obj_set_width(name, 192);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(name, &font_cjk_16, 0);
        lv_obj_set_style_text_color(name, th->on_surface, 0);

        lv_obj_t *sub_row = m3_create_clean_obj(info);
        lv_obj_set_size(sub_row, 192, 24);
        lv_obj_set_layout(sub_row, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(sub_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(sub_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(sub_row, 6, 0);

        char dur_buf[16];
        format_duration(dur_buf, sizeof(dur_buf), it->duration_sec);
        lv_obj_t *dlbl = lv_label_create(sub_row);
        char metadata[48];
        snprintf(metadata, sizeof(metadata), "%s%s · %.1f MB",
                 strncmp(it->filename, "MIN_", 4) == 0 ? "极简 · " : "",
                 dur_buf, (double)it->size_bytes / 1048576.0);
        lv_label_set_text(dlbl, metadata);
        lv_obj_set_style_text_font(dlbl, &font_cjk_14, 0);
        lv_obj_set_style_text_color(dlbl, is_this ? th->primary : th->on_surface_variant, 0);

        if(it->mark_count > 0) {
            lv_obj_t *mpill = m3_create_clean_obj(sub_row);
            lv_obj_set_size(mpill, LV_SIZE_CONTENT, 22);
            lv_obj_set_style_radius(mpill, 11, 0);
            lv_obj_set_style_bg_color(mpill, th->primary_container, 0);
            lv_obj_set_style_bg_opa(mpill, LV_OPA_COVER, 0);
            lv_obj_set_style_pad_hor(mpill, 4, 0);
            lv_obj_set_layout(mpill, LV_LAYOUT_FLEX);
            lv_obj_set_flex_align(mpill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

            char mbuf[20];
            snprintf(mbuf, sizeof(mbuf), "%d 标记", it->mark_count);
            lv_obj_t *mlbl = lv_label_create(mpill);
            lv_label_set_text(mlbl, mbuf);
            lv_obj_set_style_text_font(mlbl, &font_cjk_14, 0);
            lv_obj_set_style_text_color(mlbl, th->on_primary_container, 0);
        }

        /* Quick delete button pinned to right edge (card center stays unobstructed) */
        lv_obj_t *dbtn = m3_create_clean_obj(item);
        lv_obj_set_size(dbtn, 36, 36);
        lv_obj_set_style_radius(dbtn, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dbtn, th->surface_high, 0);
        lv_obj_set_style_bg_opa(dbtn, LV_OPA_COVER, 0);
        lv_obj_add_flag(dbtn, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLL_CHAIN_VER);
        lv_obj_set_user_data(dbtn, (void *)(intptr_t)i);
        m3_attach_ripple(dbtn, th->error, LV_OPA_30);
        lv_obj_add_event_cb(dbtn, on_list_del_click_cb, LV_EVENT_CLICKED, ctx);

        lv_obj_t *dic = lv_label_create(dbtn);
        lv_label_set_text(dic, M3_ICON_TRASH);
        lv_obj_set_style_text_font(dic, &font_icon_20, 0);
        lv_obj_set_style_text_color(dic, th->on_surface_variant, 0);
        lv_obj_center(dic);
    }
}

static void *library_create(lv_obj_t *root, const SogouAppHost *host)
{
    lib_ctx_t *ctx = calloc(1, sizeof(*ctx));
    ctx->host = host;
    ctx->root = root;
    ctx->pending_del_idx = -1;
    ctx->detail_idx = -1;
    ctx->smoke = host && host->is_smoke_mode ? host->is_smoke_mode() : false;

    /* Clean centered 18px Wear OS header (ZERO top-left back button) */
    m3_create_app_topbar(root, "录音库", NULL, NULL);

    ctx->list = m3_create_clean_obj(root);
    lv_obj_set_size(ctx->list, 296, 266);
    lv_obj_set_pos(ctx->list, 12, 48);
    lv_obj_add_flag(ctx->list, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE |
                               LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_ELASTIC |
                               LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_scroll_dir(ctx->list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(ctx->list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_layout(ctx->list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(ctx->list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(ctx->list, 8, 0);
    lv_obj_set_style_pad_bottom(ctx->list, 18, 0);

    ctx->count = hw_recordings_scan(ctx->items, MAX_LIB_ITEMS);
    rebuild_list_now(ctx);
    return ctx;
}

static void library_destroy(void *vctx)
{
    lib_ctx_t *ctx = (lib_ctx_t *)vctx;
    lv_async_call_cancel(rebuild_list_async, ctx);
    hw_playback_stop();
    free(ctx);
}

static void library_tick(void *vctx, uint32_t now_ms)
{
    lib_ctx_t *ctx = (lib_ctx_t *)vctx;
    if(!ctx) return;

    uint32_t dt = (ctx->prev_tick_ms != 0 && now_ms >= ctx->prev_tick_ms) ? (now_ms - ctx->prev_tick_ms) : 0u;
    ctx->prev_tick_ms = now_ms;

    if(ctx->detail_page && lv_obj_is_valid(ctx->detail_page) &&
       ctx->detail_idx >= 0 && ctx->detail_idx < ctx->count) {
        bool playing = is_item_playing(ctx, ctx->detail_idx);
        if(playing && dt > 0u) {
            uint32_t total_ms = (ctx->items[ctx->detail_idx].duration_sec > 0u
                                     ? ctx->items[ctx->detail_idx].duration_sec : 1u) * 1000u;
            ctx->detail_pos_ms += dt;
            if(ctx->detail_pos_ms >= total_ms) ctx->detail_pos_ms = total_ms;
        }
        if(now_ms - ctx->last_tick_ms >= 200u || playing != ctx->detail_was_playing) {
            ctx->last_tick_ms = now_ms;
            refresh_detail_ui(ctx, true);
        }
        return;
    }

    if(now_ms - ctx->last_tick_ms < 400u) return;
    ctx->last_tick_ms = now_ms;
    bool playing = hw_playback_is_active(NULL, 0);
    if(playing != ctx->was_playing) {
        ctx->was_playing = playing;
        rebuild_list(ctx);
    }
}

static const SogouAppDescriptor g_library_desc = {
    .api_version = SOGOU_APP_API_VERSION,
    .id          = "library",
    .title       = "录音库",
    .icon_glyph  = M3_ICON_GRAPHIC_EQ,
    .on_create   = library_create,
    .on_destroy  = library_destroy,
    .on_key      = NULL,
    .on_tick     = library_tick
};

const SogouAppDescriptor *sogou_app_entry(void)
{
    return &g_library_desc;
}
