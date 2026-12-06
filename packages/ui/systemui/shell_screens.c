#include "shell_screens.h"
#include "shell_internal.h"
#include "font_cjk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void get_clock_strings(bool smoke, char *hh, char *mm, char *hhmm, char *wday_zh, char *date_zh)
{
    static const char *wdays[7] = { "周日", "周一", "周二", "周三", "周四", "周五", "周六" };
    if(smoke) {
        if(hh) snprintf(hh, 8, "14");
        if(mm) snprintf(mm, 8, "08");
        if(hhmm) snprintf(hhmm, 12, "14:08");
        if(wday_zh) snprintf(wday_zh, 16, "周四");
        if(date_zh) snprintf(date_zh, 24, "12月3日");
        return;
    }
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);
    if(hh) snprintf(hh, 8, "%02d", lt.tm_hour);
    if(mm) snprintf(mm, 8, "%02d", lt.tm_min);
    if(hhmm) snprintf(hhmm, 12, "%02d:%02d", lt.tm_hour, lt.tm_min);
    if(wday_zh) snprintf(wday_zh, 16, "%s", wdays[(unsigned)lt.tm_wday % 7u]);
    if(date_zh) snprintf(date_zh, 24, "%d月%d日", lt.tm_mon + 1, lt.tm_mday);
}

static lv_obj_t *create_screen_root(lv_obj_t *parent)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = m3_create_clean_obj(parent);
    lv_obj_set_size(scr, SOGOU_SCREEN_W, SOGOU_SCREEN_H);
    lv_obj_set_pos(scr, 0, 0);
    lv_obj_set_style_bg_color(scr, th->bg, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    return scr;
}

static lv_obj_t *add_pager_dots(lv_obj_t *scr, int active_idx)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *pager = m3_create_clean_obj(scr);
    lv_obj_set_size(pager, 60, 10);
    lv_obj_align(pager, LV_ALIGN_BOTTOM_MID, 0, -10);
    lv_obj_set_layout(pager, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(pager, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pager, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(pager, 6, 0);

    lv_obj_t *active_dot = NULL;
    for(int i = 0; i < 3; i++) {
        lv_obj_t *dot = m3_create_clean_obj(pager);
        int sz = (i == active_idx) ? 5 : 4;
        lv_obj_set_size(dot, sz, sz);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, (i == active_idx) ? th->primary : th->outline_variant, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        if(i == active_idx) active_dot = dot;
    }
    return active_dot;
}

/* =========================================================================
 * SCREEN 01 — Integrated Pixel Watch / Wear OS 6 Watch Face
 * ========================================================================= */

typedef struct {
    lv_obj_t *lbl_hours;
    lv_obj_t *lbl_minutes;
    lv_obj_t *wpill;
    lv_obj_t *lbl_wday;
    lv_obj_t *lbl_date;
    lv_obj_t *accent_fill;
    lv_obj_t *arc_batt;
    lv_obj_t *lbl_batt;
    lv_obj_t *lbl_bolt;
    lv_obj_t *active_dot;
    lv_obj_t *lbl_wifi, *lbl_bt, *lbl_status_bolt;
    m3_palette_id_t applied_palette;
} wf_refs_t;

static void free_user_data_cb(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

lv_obj_t *shell_build_watchface(lv_obj_t *parent, const shell_cb_t *cb)
{
    (void)cb;
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = create_screen_root(parent);
    wf_refs_t *r = calloc(1, sizeof(*r));
    lv_obj_set_user_data(scr, r);
    lv_obj_add_event_cb(scr, free_user_data_cb, LV_EVENT_DELETE, r);

    /* Top-Left: Oversized Outfit Bold Hours ("14") */
    r->lbl_hours = lv_label_create(scr);
    lv_label_set_text(r->lbl_hours, "14");
    lv_obj_set_style_text_font(r->lbl_hours, &font_num_116, 0);
    lv_obj_set_style_text_color(r->lbl_hours, th->on_surface, 0);
    lv_obj_set_style_text_letter_space(r->lbl_hours, -5, 0);
    lv_obj_set_pos(r->lbl_hours, 18, 22);

    /* Top-Right: Editorial Weekday Pill + Date + Micro Accent Bar */
    lv_obj_t *date_col = m3_create_clean_obj(scr);
    lv_obj_set_size(date_col, 118, 108);
    lv_obj_set_pos(date_col, 182, 34);
    lv_obj_set_layout(date_col, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(date_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(date_col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_row(date_col, 10, 0);

    lv_obj_t *wpill = m3_create_clean_obj(date_col);
    r->wpill = wpill;
    lv_obj_set_size(wpill, LV_SIZE_CONTENT, 30);
    lv_obj_set_style_radius(wpill, 15, 0);
    lv_obj_set_style_bg_color(wpill, th->primary_container, 0);
    lv_obj_set_style_bg_opa(wpill, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(wpill, 14, 0);
    lv_obj_set_layout(wpill, LV_LAYOUT_FLEX);
    lv_obj_set_flex_align(wpill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    r->lbl_wday = lv_label_create(wpill);
    lv_label_set_text(r->lbl_wday, "周四");
    lv_obj_set_style_text_font(r->lbl_wday, &font_cjk_16, 0);
    lv_obj_set_style_text_color(r->lbl_wday, th->on_primary_container, 0);

    r->lbl_date = lv_label_create(date_col);
    lv_label_set_text(r->lbl_date, "12月3日");
    lv_obj_set_style_text_font(r->lbl_date, &font_cjk_22, 0);
    lv_obj_set_style_text_color(r->lbl_date, th->on_surface, 0);

    lv_obj_t *accent_track = m3_create_clean_obj(date_col);
    lv_obj_set_size(accent_track, 28, 3);
    lv_obj_set_style_radius(accent_track, 2, 0);
    lv_obj_set_style_bg_color(accent_track, th->surface_high, 0);
    lv_obj_set_style_bg_opa(accent_track, LV_OPA_COVER, 0);

    lv_obj_t *accent_fill = m3_create_clean_obj(accent_track);
    r->accent_fill = accent_fill;
    lv_obj_set_size(accent_fill, 14, 3);
    lv_obj_align(accent_fill, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_radius(accent_fill, 2, 0);
    lv_obj_set_style_bg_color(accent_fill, th->primary, 0);
    lv_obj_set_style_bg_opa(accent_fill, LV_OPA_COVER, 0);
    lv_obj_t *status = m3_create_clean_obj(scr);
    lv_obj_set_size(status, 64, 20);
    lv_obj_set_pos(status, 250, 148);
    lv_obj_set_flex_flow(status, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(status, 8, 0);
    r->lbl_wifi = lv_label_create(status);
    lv_label_set_text(r->lbl_wifi, M3_ICON_WIFI);
    r->lbl_bt = lv_label_create(status);
    lv_label_set_text(r->lbl_bt, M3_ICON_BLUETOOTH);
    lv_obj_set_style_text_font(r->lbl_wifi, &font_icon_16, 0);
    lv_obj_set_style_text_font(r->lbl_bt, &font_icon_16, 0);
    lv_obj_set_style_text_color(r->lbl_wifi, th->on_surface_variant, 0);
    lv_obj_set_style_text_color(r->lbl_bt, th->on_surface_variant, 0);
    r->lbl_status_bolt = lv_label_create(status);
    lv_label_set_text(r->lbl_status_bolt, M3_ICON_BOLT);
    lv_obj_set_style_text_font(r->lbl_status_bolt, &font_icon_16, 0);
    lv_obj_set_style_text_color(r->lbl_status_bolt, lv_color_hex(0x81C995), 0);
    lv_obj_add_flag(r->lbl_status_bolt, LV_OBJ_FLAG_HIDDEN);

    /* Bottom-Left: Circular 270° Battery Complication Ring (96x96) */
    lv_obj_t *batt_box = m3_create_clean_obj(scr);
    lv_obj_set_size(batt_box, 96, 96);
    lv_obj_set_pos(batt_box, 22, 174);
    lv_obj_set_style_radius(batt_box, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(batt_box, th->surface_low, 0);
    lv_obj_set_style_bg_opa(batt_box, LV_OPA_COVER, 0);

    r->arc_batt = lv_arc_create(batt_box);
    lv_obj_set_size(r->arc_batt, 86, 86);
    lv_obj_center(r->arc_batt);
    lv_arc_set_rotation(r->arc_batt, 135);
    lv_arc_set_bg_angles(r->arc_batt, 0, 270);
    lv_arc_set_range(r->arc_batt, 0, 100);
    lv_arc_set_value(r->arc_batt, 86);
    lv_obj_remove_style(r->arc_batt, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(r->arc_batt, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(r->arc_batt, 7, LV_PART_MAIN);
    lv_obj_set_style_arc_color(r->arc_batt, th->surface_high, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(r->arc_batt, true, LV_PART_MAIN);
    lv_obj_set_style_arc_width(r->arc_batt, 7, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(r->arc_batt, th->primary, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(r->arc_batt, true, LV_PART_INDICATOR);

    r->lbl_batt = lv_label_create(batt_box);
    lv_label_set_text(r->lbl_batt, "86");
    lv_obj_set_style_text_font(r->lbl_batt, &font_num_28, 0);
    lv_obj_set_style_text_color(r->lbl_batt, th->on_surface, 0);
    lv_obj_align(r->lbl_batt, LV_ALIGN_CENTER, 0, -2);

    r->lbl_bolt = lv_label_create(batt_box);
    lv_label_set_text(r->lbl_bolt, M3_ICON_BOLT);
    lv_obj_set_style_text_font(r->lbl_bolt, &font_icon_20, 0);
    lv_obj_set_style_text_color(r->lbl_bolt, th->primary, 0);
    lv_obj_align(r->lbl_bolt, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_add_flag(r->lbl_bolt, LV_OBJ_FLAG_HIDDEN);

    /* Bottom-Right: Oversized Outfit Bold Minutes ("08") in Primary Accent */
    r->lbl_minutes = lv_label_create(scr);
    lv_label_set_text(r->lbl_minutes, "08");
    lv_obj_set_style_text_font(r->lbl_minutes, &font_num_116, 0);
    lv_obj_set_style_text_color(r->lbl_minutes, th->primary, 0);
    lv_obj_set_style_text_letter_space(r->lbl_minutes, -5, 0);
    lv_obj_align(r->lbl_minutes, LV_ALIGN_BOTTOM_RIGHT, -17, -36);

    /* Subtle 3-dot page indicator */
    r->active_dot = add_pager_dots(scr, 0);
    r->applied_palette = m3_theme_get_palette();
    return scr;
}

void shell_update_watchface(lv_obj_t *screen, const hw_snapshot_t *snap, bool smoke)
{
    if(!screen || !snap) return;
    wf_refs_t *r = (wf_refs_t *)lv_obj_get_user_data(screen);
    if(!r) return;

    const m3_theme_t *th = m3_theme_get();
    bool plugged = snap->charging || snap->ac_online || snap->usb_online;
    m3_palette_id_t pal = m3_theme_get_palette();
    if(r->applied_palette != pal) {
        r->applied_palette = pal;
        lv_obj_set_style_text_color(r->lbl_minutes, th->primary, 0);
        if(r->wpill) lv_obj_set_style_bg_color(r->wpill, th->primary_container, 0);
        if(r->lbl_wday) lv_obj_set_style_text_color(r->lbl_wday, th->on_primary_container, 0);
        if(r->accent_fill) lv_obj_set_style_bg_color(r->accent_fill, th->primary, 0);
        lv_obj_set_style_text_color(r->lbl_bolt, th->primary, 0);
        if(r->active_dot) lv_obj_set_style_bg_color(r->active_dot, th->primary, 0);
    }

    char hh[8], mm[8], wday[16], date[24];
    get_clock_strings(smoke, hh, mm, NULL, wday, date);
    lv_label_set_text(r->lbl_hours, hh);
    lv_label_set_text(r->lbl_minutes, mm);
    lv_label_set_text(r->lbl_wday, wday);
    lv_label_set_text(r->lbl_date, date);

    int pct = (snap->battery >= 0 && snap->battery <= 100) ? snap->battery : 86;
    lv_arc_set_value(r->arc_batt, pct);
    lv_obj_set_style_arc_color(r->arc_batt, plugged ? lv_color_hex(0x81C995) : th->primary,
                              LV_PART_INDICATOR);
    char btxt[16];
    snprintf(btxt, sizeof(btxt), "%d", pct);
    lv_label_set_text(r->lbl_batt, btxt);

    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    if(prefs.show_battery_pct) lv_obj_remove_flag(r->lbl_batt, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(r->lbl_batt, LV_OBJ_FLAG_HIDDEN);
    if(snap->wifi) lv_obj_remove_flag(r->lbl_wifi, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(r->lbl_wifi, LV_OBJ_FLAG_HIDDEN);
    if(snap->bt_enabled) lv_obj_remove_flag(r->lbl_bt, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(r->lbl_bt, LV_OBJ_FLAG_HIDDEN);

    /* Keep external power visible at the charge cap and when fully charged. */
    if(plugged) {
        lv_obj_remove_flag(r->lbl_bolt, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(r->lbl_status_bolt, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(r->lbl_bolt, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(r->lbl_status_bolt, LV_OBJ_FLAG_HIDDEN);
    }
}

static void wf_wake_scale_exec(void *var, int32_t v)
{
    lv_obj_t *obj = (lv_obj_t *)var;
    if(obj && lv_obj_is_valid(obj)) {
        lv_obj_set_style_transform_scale(obj, v, 0);
    }
}

static void wf_wake_opa_exec(void *var, int32_t v)
{
    lv_obj_t *obj = (lv_obj_t *)var;
    if(!obj || !lv_obj_is_valid(obj)) return;
    if(v < 0) v = 0;
    if(v > 255) v = 255;
    lv_obj_set_style_opa_layered(obj, (lv_opa_t)v, 0);
}

static void wf_wake_opa_done(lv_anim_t *a)
{
    lv_obj_t *obj = (lv_obj_t *)a->var;
    if(obj && lv_obj_is_valid(obj)) {
        lv_obj_set_style_opa_layered(obj, LV_OPA_COVER, 0);
    }
}

/* Silky Wear OS 6 MotionScheme.expressive() Watch Face wake bloom:
 * subtle scale 244 -> 256 with gentle overshoot + critically damped opacity fade-in (~240ms)
 * paired with the 200ms eased backlight ramp. */
void shell_animate_watchface_wake(lv_obj_t *screen)
{
    if(!screen || !lv_obj_is_valid(screen)) return;
    lv_anim_delete(screen, wf_wake_scale_exec);
    lv_anim_delete(screen, wf_wake_opa_exec);

    lv_obj_set_style_transform_pivot_x(screen, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(screen, LV_PCT(50), 0);
    lv_obj_set_style_transform_scale(screen, 244, 0);
    lv_obj_set_style_opa_layered(screen, 80, 0);

    lv_anim_t a_scale;
    lv_anim_init(&a_scale);
    lv_anim_set_var(&a_scale, screen);
    lv_anim_set_values(&a_scale, 244, 256);
    lv_anim_set_duration(&a_scale, 240);
    lv_anim_set_path_cb(&a_scale, m3_spring_fast_spatial);
    lv_anim_set_exec_cb(&a_scale, wf_wake_scale_exec);
    lv_anim_start(&a_scale);

    lv_anim_t a_opa;
    lv_anim_init(&a_opa);
    lv_anim_set_var(&a_opa, screen);
    lv_anim_set_values(&a_opa, 80, 255);
    lv_anim_set_duration(&a_opa, 220);
    lv_anim_set_path_cb(&a_opa, m3_spring_effects);
    lv_anim_set_exec_cb(&a_opa, wf_wake_opa_exec);
    lv_anim_set_completed_cb(&a_opa, wf_wake_opa_done);
    lv_anim_start(&a_opa);
}

/* =========================================================================
 * SCREEN 02 — Dynamic 4-App Launcher
 * ========================================================================= */

typedef struct {
    const shell_cb_t *cb;
    char app_id[48];
} app_row_ctx_t;

static void app_row_click_cb(lv_event_t *e)
{
    app_row_ctx_t *ctx = (app_row_ctx_t *)lv_event_get_user_data(e);
    if(ctx && ctx->cb && ctx->cb->launch_app) {
        hw_haptic_tap();
        ctx->cb->launch_app(ctx->app_id);
    }
}

static void launcher_scroll_cb(lv_event_t *e)
{
    lv_obj_t *list = lv_event_get_target_obj(e);
    lv_obj_t *thumb = (lv_obj_t *)lv_event_get_user_data(e);
    if(!list || !thumb || !lv_obj_is_valid(thumb)) return;
    int32_t top = lv_obj_get_scroll_top(list);
    int32_t bot = lv_obj_get_scroll_bottom(list);
    int32_t total = top + bot;
    int32_t y = 0;
    if(total > 0) {
        y = (top * (128 - 56)) / total;
        if(y < 0) y = 0;
        if(y > 72) y = 72;
    }
    lv_obj_set_y(thumb, y);
}

lv_obj_t *shell_build_launcher(lv_obj_t *parent, const shell_cb_t *cb)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = create_screen_root(parent);

    char hhmm[12];
    get_clock_strings(cb && cb->smoke_mode, NULL, NULL, hhmm, NULL, NULL);
    lv_obj_t *t_lbl = lv_label_create(scr);
    lv_label_set_text(t_lbl, hhmm);
    lv_obj_set_style_text_font(t_lbl, &font_cjk_15, 0);
    lv_obj_set_style_text_color(t_lbl, th->on_surface_variant, 0);
    lv_obj_align(t_lbl, LV_ALIGN_TOP_MID, 0, 9);

    lv_obj_t *list = m3_create_clean_obj(scr);
    lv_obj_set_size(list, 288, 268);
    lv_obj_set_pos(list, 13, 38);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE |
                          LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_ELASTIC |
                          LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_layout(list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(list, 10, 0);
    lv_obj_set_style_pad_top(list, 4, 0);
    lv_obj_set_style_pad_bottom(list, 68, 0);

    int count = cb ? cb->app_count : 0;
    for(int i = 0; i < count; i++) {
        const shell_app_entry_t *app = &cb->apps[i];
        int row_w = 288;
        if(i >= 4) row_w = 282;
        const char *glyph = (strcmp(app->id, "presenter") == 0) ? M3_ICON_PRESENTER
                          : (app->icon_glyph[0] ? app->icon_glyph : M3_ICON_SETTINGS);
        const char *title = (strcmp(app->id, "bt-mic") == 0) ? "电脑音频"
                          : (strcmp(app->id, "presenter") == 0) ? "翻页笔"
                          : app->title;

        lv_obj_t *row = m3_create_clean_obj(list);
        lv_obj_set_size(row, row_w, 64);
        lv_obj_set_style_radius(row, 32, 0);
        lv_obj_set_style_bg_color(row, (i == 0) ? th->surface : th->surface_low, 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_border_opa(row, 14, 0);
        lv_obj_set_style_pad_left(row, 11, 0);
        lv_obj_set_style_pad_right(row, 16, 0);
        lv_obj_set_layout(row, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLL_CHAIN_VER);
        m3_attach_ripple(row, th->primary, LV_OPA_30);

        lv_obj_t *left = m3_create_clean_obj(row);
        lv_obj_set_size(left, 224, 46);
        lv_obj_set_layout(left, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(left, 14, 0);

        lv_obj_t *badge = m3_create_clean_obj(left);
        lv_obj_set_size(badge, 44, 44);
        lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(badge, (i == 0) ? th->primary_container : th->surface, 0);
        lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);

        lv_obj_t *ic = lv_label_create(badge);
        lv_label_set_text(ic, glyph);
        lv_obj_set_style_text_font(ic, &font_icon_22, 0);
        lv_obj_set_style_text_color(ic, (i == 0) ? th->on_primary_container : th->primary, 0);
        lv_obj_center(ic);

        lv_obj_t *lbl = lv_label_create(left);
        lv_label_set_text(lbl, title);
        lv_obj_set_style_text_font(lbl, &font_cjk_18, 0);
        lv_obj_set_style_text_color(lbl, th->on_surface, 0);

        lv_obj_t *chev = lv_label_create(row);
        lv_label_set_text(chev, M3_ICON_CHEVRON_R);
        lv_obj_set_style_text_font(chev, &font_icon_20, 0);
        lv_obj_set_style_text_color(chev, th->on_surface_variant, 0);

        app_row_ctx_t *rctx = calloc(1, sizeof(*rctx));
        if(rctx) {
            rctx->cb = cb;
            snprintf(rctx->app_id, sizeof(rctx->app_id), "%s", app->id);
            lv_obj_add_event_cb(row, app_row_click_cb, LV_EVENT_CLICKED, rctx);
            lv_obj_add_event_cb(row, free_user_data_cb, LV_EVENT_DELETE, rctx);
        }
    }

    /* Right-edge Wear OS scroll indicator bar synced to scroll position */
    lv_obj_t *sb = m3_create_clean_obj(scr);
    lv_obj_set_size(sb, 4, 128);
    lv_obj_set_pos(sb, 310, 96);
    lv_obj_set_style_radius(sb, 2, 0);
    lv_obj_set_style_bg_color(sb, th->surface_high, 0);
    lv_obj_set_style_bg_opa(sb, LV_OPA_COVER, 0);

    lv_obj_t *thumb = m3_create_clean_obj(sb);
    lv_obj_set_size(thumb, 4, 56);
    lv_obj_set_pos(thumb, 0, 0);
    lv_obj_set_style_radius(thumb, 2, 0);
    lv_obj_set_style_bg_color(thumb, th->on_surface_variant, 0);
    lv_obj_set_style_bg_opa(thumb, LV_OPA_COVER, 0);

    lv_obj_add_event_cb(list, launcher_scroll_cb, LV_EVENT_SCROLL, thumb);
    return scr;
}

/* =========================================================================
 * SCREEN 03 — Wear OS 6 Quick Settings (6 IconToggleButtons + 1 Brightness Slider)
 * ========================================================================= */

typedef struct {
    const shell_cb_t *cb;
    lv_obj_t *lbl_time;
    lv_obj_t *lbl_batt;
    lv_obj_t *tile_btn[6];
    lv_obj_t *tile_icon[6];
    lv_obj_t *tile_lbl[6];
    bool tile_on[6];
    lv_obj_t *br_track;
    lv_obj_t *br_fill;
    lv_obj_t *br_handle;
    int last_br;
    bool long_pressed;
    lv_obj_t *status_wifi, *status_bt, *status_bolt;
} qs_refs_t;

static void qs_apply_tile(qs_refs_t *q, int idx, bool on, const char *icon, const char *label, bool animate)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *btn = q->tile_btn[idx];
    bool changed = (q->tile_on[idx] != on);
    q->tile_on[idx] = on;

    if(icon) lv_label_set_text(q->tile_icon[idx], icon);
    if(label) lv_label_set_text(q->tile_lbl[idx], label);

    if(on) {
        lv_obj_set_style_bg_color(btn, th->primary, 0);
        lv_obj_set_style_text_color(q->tile_icon[idx], th->on_primary, 0);
        lv_obj_set_style_text_color(q->tile_lbl[idx], th->on_surface, 0);
        if(animate && changed) m3_morph_radius(btn, 32, M3_CORNER_CARD, 260);
        else lv_obj_set_style_radius(btn, M3_CORNER_CARD, 0);
    } else {
        lv_obj_set_style_bg_color(btn, th->surface, 0);
        lv_obj_set_style_text_color(q->tile_icon[idx], th->on_surface_variant, 0);
        lv_obj_set_style_text_color(q->tile_lbl[idx], th->on_surface_variant, 0);
        if(animate && changed) m3_morph_radius(btn, M3_CORNER_CARD, 32, 260);
        else lv_obj_set_style_radius(btn, 32, 0);
    }
}

static void qs_set_brightness_visual(qs_refs_t *q, int pct)
{
    if(pct < 5) pct = 5;
    if(pct > 100) pct = 100;
    q->last_br = pct;
    int fill_w = 20 + ((pct - 5) * 248) / 95;
    lv_obj_set_width(q->br_fill, fill_w);
}

static void qs_tile_click_cb(lv_event_t *e)
{
    qs_refs_t *q = (qs_refs_t *)lv_event_get_user_data(e);
    lv_obj_t *btn = lv_event_get_target_obj(e);
    if(!q) return;

    int idx = -1;
    for(int i = 0; i < 6; i++) if(q->tile_btn[i] == btn) { idx = i; break; }
    if(idx < 0) return;
    if(lv_event_get_code(e) == LV_EVENT_PRESSED) { q->long_pressed = false; return; }
    if(lv_event_get_code(e) == LV_EVENT_LONG_PRESSED) {
        static const char *const routes[] = { "wifi", "bluetooth", NULL, "sound", "battery", NULL };
        if(routes[idx] && q->cb && q->cb->launch_app_arg) {
            q->long_pressed = true;
            hw_haptic_confirm();
            q->cb->launch_app_arg("settings", routes[idx]);
        }
        return;
    }
    if(q->long_pressed) return;

    hw_snapshot_t snap;
    hw_snapshot(&snap);
    hw_haptic_tap();

    switch(idx) {
    case 0: /* Wi-Fi */
        hw_wifi_set_enabled(!snap.wifi_enabled);
        qs_apply_tile(q, 0, !snap.wifi_enabled, M3_ICON_WIFI, "WLAN", true);
        break;
    case 1: /* 蓝牙 */
        hw_bt_set_enabled(!snap.bt_enabled);
        qs_apply_tile(q, 1, !snap.bt_enabled, M3_ICON_BLUETOOTH, "蓝牙", true);
        break;
    case 2: /* 灯效 */
        hw_set_led_effects_enabled(!snap.led_effects_enabled);
        qs_apply_tile(q, 2, !snap.led_effects_enabled, M3_ICON_LIGHTBULB, "灯效", true);
        break;
    case 3: { /* 3-state 响铃 / 震动 / 静音 */
        hw_sound_mode_t next = (hw_sound_mode_t)(((int)snap.sound_mode + 1) % 3);
        hw_set_sound_mode(next);
        const char *ic = (next == HW_SOUND_RING) ? M3_ICON_RING
                       : (next == HW_SOUND_VIBRATE) ? M3_ICON_VIBRATE : M3_ICON_MUTE;
        const char *lb = (next == HW_SOUND_RING) ? "响铃"
                       : (next == HW_SOUND_VIBRATE) ? "震动" : "静音";
        qs_apply_tile(q, 3, next != HW_SOUND_SILENT, ic, lb, true);
        break;
    }
    case 4: /* 省电 */
        hw_set_power_saver(!snap.power_saver_enabled);
        qs_apply_tile(q, 4, !snap.power_saver_enabled, M3_ICON_BATT_SAVER, "省电", true);
        break;
    case 5: /* 设置 */
        if(q->cb && q->cb->launch_app) q->cb->launch_app("settings");
        break;
    default:
        break;
    }
}

static void qs_slider_interact_cb(lv_event_t *e)
{
    qs_refs_t *q = (qs_refs_t *)lv_event_get_user_data(e);
    if(!q) return;
    lv_indev_t *indev = lv_indev_active();
    if(!indev) return;
    lv_point_t pt;
    lv_indev_get_point(indev, &pt);
    lv_area_t area;
    lv_obj_get_coords(q->br_track, &area);
    int32_t w = lv_area_get_width(&area);
    if(w <= 0) return;
    int pct = 5 + ((pt.x - area.x1 - 10) * 95) / (w - 20);
    if(pct < 5) pct = 5;
    if(pct > 100) pct = 100;
    qs_set_brightness_visual(q, pct);
    hw_set_brightness(pct);
}

lv_obj_t *shell_build_quick_settings(lv_obj_t *parent, const shell_cb_t *cb)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = create_screen_root(parent);
    qs_refs_t *q = calloc(1, sizeof(*q));
    q->cb = cb;
    lv_obj_set_user_data(scr, q);
    lv_obj_add_event_cb(scr, free_user_data_cb, LV_EVENT_DELETE, q);

    /* Top watch-scale status row (y=10, x=20..300) */
    q->lbl_time = lv_label_create(scr);
    lv_label_set_text(q->lbl_time, "14:08");
    lv_obj_set_style_text_font(q->lbl_time, &font_cjk_15, 0);
    lv_obj_set_style_text_color(q->lbl_time, th->on_surface, 0);
    lv_obj_set_pos(q->lbl_time, 20, 10);

    lv_obj_t *st_r = m3_create_clean_obj(scr);
    lv_obj_set_size(st_r, 144, 22);
    lv_obj_set_pos(st_r, 156, 10);
    lv_obj_set_layout(st_r, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(st_r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(st_r, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(st_r, 5, 0);

    lv_obj_t *st_wifi = lv_label_create(st_r);
    q->status_wifi = st_wifi;
    lv_label_set_text(st_wifi, M3_ICON_WIFI);
    lv_obj_set_style_text_font(st_wifi, &font_icon_20, 0);
    lv_obj_set_style_text_color(st_wifi, th->on_surface_variant, 0);
    q->status_bt = lv_label_create(st_r);
    lv_label_set_text(q->status_bt, M3_ICON_BLUETOOTH);
    lv_obj_set_style_text_font(q->status_bt, &font_icon_16, 0);
    lv_obj_set_style_text_color(q->status_bt, th->on_surface_variant, 0);
    lv_obj_t *battery_icon = lv_label_create(st_r);
    lv_label_set_text(battery_icon, M3_ICON_BATTERY);
    lv_obj_set_style_text_font(battery_icon, &font_icon_16, 0);
    lv_obj_set_style_text_color(battery_icon, th->on_surface_variant, 0);
    q->status_bolt = lv_label_create(st_r);
    lv_label_set_text(q->status_bolt, M3_ICON_BOLT);
    lv_obj_set_style_text_font(q->status_bolt, &font_icon_16, 0);
    lv_obj_set_style_text_color(q->status_bolt, lv_color_hex(0x81C995), 0);
    lv_obj_add_flag(q->status_bolt, LV_OBJ_FLAG_HIDDEN);

    q->lbl_batt = lv_label_create(st_r);
    lv_label_set_text(q->lbl_batt, "86%");
    lv_obj_set_style_text_font(q->lbl_batt, &font_cjk_15, 0);
    lv_obj_set_style_text_color(q->lbl_batt, th->on_surface, 0);

    /* Chunky Wear OS 6 3x2 IconToggleButton Grid (64x64 tiles, 28px Material Symbols, 15px labels)
     * Centers sit at x={61,160,259}, y={78,176} covering all touch targets generously. */
    static const char *init_icons[6] = {
        M3_ICON_WIFI, M3_ICON_BLUETOOTH, M3_ICON_LIGHTBULB,
        M3_ICON_VIBRATE, M3_ICON_BATT_SAVER, M3_ICON_SETTINGS
    };
    static const char *init_labels[6] = {
        "WLAN", "蓝牙", "灯效", "震动", "省电", "设置"
    };
    static const bool init_on[6] = { true, false, true, true, false, false };

    const int col_x[3] = { 29, 128, 227 };
    const int row_y[2] = { 86, 184 };

    for(int i = 0; i < 6; i++) {
        int c = i % 3;
        int row = i / 3;

        lv_obj_t *btn = m3_create_clean_obj(scr);
        lv_obj_set_size(btn, 64, 64);
        lv_obj_set_pos(btn, col_x[c], row_y[row]);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        m3_attach_ripple(btn, th->on_surface, LV_OPA_30);
        lv_obj_add_event_cb(btn, qs_tile_click_cb, LV_EVENT_CLICKED, q);
        lv_obj_add_event_cb(btn, qs_tile_click_cb, LV_EVENT_PRESSED, q);
        lv_obj_add_event_cb(btn, qs_tile_click_cb, LV_EVENT_LONG_PRESSED, q);

        lv_obj_t *ic = lv_label_create(btn);
        lv_obj_set_style_text_font(ic, &font_icon_28, 0);
        lv_obj_center(ic);

        lv_obj_t *lb = lv_label_create(scr);
        lv_obj_set_style_text_font(lb, &font_cjk_15, 0);
        lv_obj_set_width(lb, 84);
        lv_obj_set_style_text_align(lb, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(lb, col_x[c] - 10, row_y[row] + 67);

        q->tile_btn[i] = btn;
        q->tile_icon[i] = ic;
        q->tile_lbl[i] = lb;
        q->tile_on[i] = !init_on[i];
        qs_apply_tile(q, i, init_on[i], init_icons[i], init_labels[i], false);
    }

    /* Above tiles, clear of the bottom-edge shade-dismiss gesture. */
    q->br_track = m3_create_clean_obj(scr);
    lv_obj_set_size(q->br_track, 288, 36);
    lv_obj_set_pos(q->br_track, 16, 38);
    lv_obj_set_style_radius(q->br_track, M3_CORNER_FULL, 0);
    lv_obj_set_style_pad_hor(q->br_track, 10, 0);
    lv_obj_set_style_bg_color(q->br_track, th->surface_high, 0);
    lv_obj_set_style_bg_opa(q->br_track, LV_OPA_COVER, 0);
    lv_obj_add_flag(q->br_track, LV_OBJ_FLAG_CLICKABLE | M3_FLAG_SLIDER);
    lv_obj_add_event_cb(q->br_track, qs_slider_interact_cb, LV_EVENT_PRESSING, q);
    lv_obj_add_event_cb(q->br_track, qs_slider_interact_cb, LV_EVENT_CLICKED, q);

    q->br_fill = m3_create_clean_obj(q->br_track);
    lv_obj_set_size(q->br_fill, 214, 28);
    lv_obj_set_pos(q->br_fill, 0, 4);
    lv_obj_set_style_radius(q->br_fill, 18, 0);
    lv_obj_set_style_bg_color(q->br_fill, th->primary, 0);
    lv_obj_set_style_bg_opa(q->br_fill, LV_OPA_COVER, 0);
    lv_obj_remove_flag(q->br_fill, LV_OBJ_FLAG_CLICKABLE);

    q->br_handle = m3_create_clean_obj(q->br_fill);
    lv_obj_set_size(q->br_handle, 4, 20);
    lv_obj_align(q->br_handle, LV_ALIGN_RIGHT_MID, -8, 0);
    lv_obj_set_style_radius(q->br_handle, 2, 0);
    lv_obj_set_style_bg_color(q->br_handle, th->on_primary, 0);
    lv_obj_set_style_bg_opa(q->br_handle, LV_OPA_COVER, 0);
    lv_obj_remove_flag(q->br_handle, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *stop_dot = m3_create_clean_obj(q->br_track);
    lv_obj_set_size(stop_dot, 5, 5);
    lv_obj_align(stop_dot, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_set_style_radius(stop_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(stop_dot, th->primary, 0);
    lv_obj_set_style_bg_opa(stop_dot, LV_OPA_50, 0);
    lv_obj_remove_flag(stop_dot, LV_OBJ_FLAG_CLICKABLE);

    qs_set_brightness_visual(q, 78);
    return scr;
}

void shell_update_quick_settings(lv_obj_t *screen, const hw_snapshot_t *snap, bool smoke)
{
    if(!screen || !snap) return;
    qs_refs_t *q = (qs_refs_t *)lv_obj_get_user_data(screen);
    if(!q) return;

    char hhmm[12];
    get_clock_strings(smoke, NULL, NULL, hhmm, NULL, NULL);
    lv_label_set_text(q->lbl_time, hhmm);

    char btxt[16];
    int bp = (snap->battery >= 0 && snap->battery <= 100) ? snap->battery : 86;
    snprintf(btxt, sizeof(btxt), "%d%%", bp);
    lv_label_set_text(q->lbl_batt, btxt);
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    if(prefs.show_battery_pct) lv_obj_remove_flag(q->lbl_batt, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(q->lbl_batt, LV_OBJ_FLAG_HIDDEN);
    if(snap->wifi) lv_obj_remove_flag(q->status_wifi, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(q->status_wifi, LV_OBJ_FLAG_HIDDEN);
    if(snap->bt_enabled) lv_obj_remove_flag(q->status_bt, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(q->status_bt, LV_OBJ_FLAG_HIDDEN);
    bool plugged = snap->charging || snap->ac_online || snap->usb_online;
    if(plugged) lv_obj_remove_flag(q->status_bolt, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(q->status_bolt, LV_OBJ_FLAG_HIDDEN);

    qs_apply_tile(q, 0, snap->wifi_enabled, M3_ICON_WIFI, "WLAN", false);
    qs_apply_tile(q, 1, snap->bt_enabled, M3_ICON_BLUETOOTH, "蓝牙", false);
    qs_apply_tile(q, 2, snap->led_effects_enabled, M3_ICON_LIGHTBULB, "灯效", false);

    const char *sm_ic = (snap->sound_mode == HW_SOUND_RING) ? M3_ICON_RING
                      : (snap->sound_mode == HW_SOUND_VIBRATE) ? M3_ICON_VIBRATE : M3_ICON_MUTE;
    const char *sm_lb = (snap->sound_mode == HW_SOUND_RING) ? "响铃"
                      : (snap->sound_mode == HW_SOUND_VIBRATE) ? "震动" : "静音";
    qs_apply_tile(q, 3, snap->sound_mode != HW_SOUND_SILENT, sm_ic, sm_lb, false);
    qs_apply_tile(q, 4, snap->power_saver_enabled, M3_ICON_BATT_SAVER, "省电", false);
    qs_apply_tile(q, 5, false, M3_ICON_SETTINGS, "设置", false);

    qs_set_brightness_visual(q, snap->brightness);
}

/* =========================================================================
 * SCREEN 04 — Interactive Notifications Shade (Tap to Route to Target App/Page)
 * ========================================================================= */

static void notif_clear_click_cb(lv_event_t *e)
{
    const shell_cb_t *cb = (const shell_cb_t *)lv_event_get_user_data(e);
    hw_haptic_tap();
    if(cb && cb->clear_notifications) cb->clear_notifications();
}

static void notif_card_click_cb(lv_event_t *e)
{
    const shell_cb_t *cb = (const shell_cb_t *)lv_event_get_user_data(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e));
    hw_haptic_tap();
    if(cb && cb->open_notification) cb->open_notification(idx);
}

lv_obj_t *shell_build_notifications(lv_obj_t *parent, const shell_cb_t *cb)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = create_screen_root(parent);

    lv_obj_t *hdr = lv_label_create(scr);
    lv_label_set_text(hdr, "通知");
    lv_obj_set_style_text_font(hdr, &font_cjk_18, 0);
    lv_obj_set_style_text_color(hdr, th->on_surface, 0);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 10);

    lv_obj_t *list = m3_create_clean_obj(scr);
    lv_obj_set_size(list, 296, 212);
    lv_obj_set_pos(list, 12, 42);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE |
                          LV_OBJ_FLAG_SCROLL_MOMENTUM | LV_OBJ_FLAG_SCROLL_ELASTIC |
                          LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_layout(list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 8, 0);
    lv_obj_set_style_pad_bottom(list, 12, 0);

    int cnt = cb ? cb->notif_count : 0;
    if(cnt == 0) {
        lv_obj_t *empty = lv_label_create(list);
        lv_label_set_text(empty, "暂无新通知");
        lv_obj_set_style_text_font(empty, &font_cjk_16, 0);
        lv_obj_set_style_text_color(empty, th->on_surface_variant, 0);
        lv_obj_set_width(empty, 296);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_top(empty, 72, 0);
    } else {
        for(int i = 0; i < cnt; i++) {
            const shell_notif_t *n = &cb->notifs[i];
            lv_obj_t *card = m3_create_card(list, 296, LV_SIZE_CONTENT, 24);
            lv_obj_set_style_pad_ver(card, 12, 0);
            lv_obj_set_style_pad_hor(card, 12, 0);
            lv_obj_set_layout(card, LV_LAYOUT_FLEX);
            lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLL_CHAIN_VER);
            lv_obj_set_user_data(card, (void *)(intptr_t)i);
            m3_attach_ripple(card, th->primary, LV_OPA_30);
            lv_obj_add_event_cb(card, notif_card_click_cb, LV_EVENT_CLICKED, (void *)cb);

            lv_obj_t *badge = m3_create_clean_obj(card);
            lv_obj_set_size(badge, 40, 40);
            lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(badge, th->primary_container, 0);
            lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);

            lv_obj_t *ic = lv_label_create(badge);
            lv_label_set_text(ic, n->icon_glyph[0] ? n->icon_glyph : M3_ICON_NOTIF);
            lv_obj_set_style_text_font(ic, &font_icon_22, 0);
            lv_obj_set_style_text_color(ic, th->on_primary_container, 0);
            lv_obj_center(ic);

            lv_obj_t *mid = m3_create_clean_obj(card);
            lv_obj_set_size(mid, 198, LV_SIZE_CONTENT);
            lv_obj_set_layout(mid, LV_LAYOUT_FLEX);
            lv_obj_set_flex_flow(mid, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_style_pad_row(mid, 3, 0);

            lv_obj_t *top = m3_create_clean_obj(mid);
            lv_obj_set_size(top, 198, LV_SIZE_CONTENT);
            lv_obj_set_layout(top, LV_LAYOUT_FLEX);
            lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(top, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

            lv_obj_t *tt = lv_label_create(top);
            lv_label_set_text(tt, n->title);
            lv_obj_set_style_text_font(tt, &font_cjk_16, 0);
            lv_obj_set_style_text_color(tt, th->primary, 0);

            lv_obj_t *tm = lv_label_create(top);
            lv_label_set_text(tm, n->time_str);
            lv_obj_set_style_text_font(tm, &font_cjk_14, 0);
            lv_obj_set_style_text_color(tm, th->on_surface_variant, 0);

            lv_obj_t *bd = lv_label_create(mid);
            lv_label_set_text(bd, n->body);
            lv_obj_set_size(bd, 198, 19);
            lv_label_set_long_mode(bd, LV_LABEL_LONG_DOT);
            lv_obj_set_style_text_font(bd, &font_cjk_14, 0);
            lv_obj_set_style_text_color(bd, th->on_surface, 0);

            lv_obj_t *chev = lv_label_create(card);
            lv_label_set_text(chev, M3_ICON_CHEVRON_R);
            lv_obj_set_style_text_font(chev, &font_icon_20, 0);
            lv_obj_set_style_text_color(chev, th->on_surface_variant, 0);
        }
    }

    lv_obj_t *clear_btn = m3_create_pill_btn(scr, NULL, "全部清除", th->surface, th->on_surface, 148, 44);
    lv_obj_align(clear_btn, LV_ALIGN_BOTTOM_MID, 0, -12);
    lv_obj_add_event_cb(clear_btn, notif_clear_click_cb, LV_EVENT_CLICKED, (void *)cb);

    return scr;
}

/* =========================================================================
 * SCREEN 05 — Wear OS 6 Status Tile (Dual 270° Arcs + BT Mic Pill)
 * ========================================================================= */

typedef struct {
    const shell_cb_t *cb;
    lv_obj_t *lbl_time;
    lv_obj_t *arc_batt;
    lv_obj_t *lbl_batt_val;
    lv_obj_t *lbl_batt_sub;
    lv_obj_t *arc_stor;
    lv_obj_t *lbl_stor_val;
    lv_obj_t *lbl_stor_sub;
    lv_obj_t *bt_pill;
    lv_obj_t *bt_dot;
} tile_refs_t;

static void tile_batt_click_cb(lv_event_t *e)
{
    tile_refs_t *t = (tile_refs_t *)lv_event_get_user_data(e);
    hw_haptic_tap();
    if(t && t->cb && t->cb->launch_app_arg) t->cb->launch_app_arg("settings", "battery");
}

static void tile_stor_click_cb(lv_event_t *e)
{
    tile_refs_t *t = (tile_refs_t *)lv_event_get_user_data(e);
    hw_haptic_tap();
    if(t && t->cb && t->cb->launch_app) t->cb->launch_app("library");
}

static void tile_bt_click_cb(lv_event_t *e)
{
    tile_refs_t *t = (tile_refs_t *)lv_event_get_user_data(e);
    hw_haptic_tap();
    if(t && t->cb && t->cb->launch_app) t->cb->launch_app("bt-mic");
}

static lv_obj_t *build_gauge_circle(lv_obj_t *parent, int x, int y, lv_color_t accent,
                                    const char *title, lv_obj_t **out_arc,
                                    lv_obj_t **out_val, lv_obj_t **out_sub)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *box = m3_create_clean_obj(parent);
    lv_obj_set_size(box, 136, 136);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_style_radius(box, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(box, th->surface_low, 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);

    lv_obj_t *arc = lv_arc_create(box);
    lv_obj_set_size(arc, 122, 122);
    lv_obj_center(arc);
    lv_arc_set_rotation(arc, 135);
    lv_arc_set_bg_angles(arc, 0, 270);
    lv_arc_set_range(arc, 0, 100);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(arc, 10, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, th->surface_high, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, accent, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);

    lv_obj_t *val = lv_label_create(box);
    lv_obj_set_style_text_font(val, &font_num_28, 0);
    lv_obj_set_style_text_color(val, th->on_surface, 0);
    lv_obj_align(val, LV_ALIGN_CENTER, 0, -9);

    lv_obj_t *sub = lv_label_create(box);
    lv_obj_set_style_text_font(sub, &font_cjk_14, 0);
    lv_obj_set_style_text_color(sub, accent, 0);
    lv_obj_align(sub, LV_ALIGN_CENTER, 0, 19);

    lv_obj_t *cap = lv_label_create(box);
    lv_label_set_text(cap, title);
    lv_obj_set_style_text_font(cap, &font_cjk_14, 0);
    lv_obj_set_style_text_color(cap, th->on_surface_variant, 0);
    lv_obj_align(cap, LV_ALIGN_BOTTOM_MID, 0, -3);

    *out_arc = arc;
    *out_val = val;
    *out_sub = sub;
    return box;
}

lv_obj_t *shell_build_status_tile(lv_obj_t *parent, const shell_cb_t *cb)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = create_screen_root(parent);
    tile_refs_t *t = calloc(1, sizeof(*t));
    t->cb = cb;
    lv_obj_set_user_data(scr, t);
    lv_obj_add_event_cb(scr, free_user_data_cb, LV_EVENT_DELETE, t);

    t->lbl_time = lv_label_create(scr);
    lv_label_set_text(t->lbl_time, "14:08");
    lv_obj_set_style_text_font(t->lbl_time, &font_cjk_15, 0);
    lv_obj_set_style_text_color(t->lbl_time, th->on_surface_variant, 0);
    lv_obj_align(t->lbl_time, LV_ALIGN_TOP_MID, 0, 10);

    lv_obj_t *batt_g = build_gauge_circle(scr, 18, 56, th->primary, "电量",
                                          &t->arc_batt, &t->lbl_batt_val, &t->lbl_batt_sub);
    lv_obj_add_flag(batt_g, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(batt_g, th->primary, LV_OPA_20);
    lv_obj_add_event_cb(batt_g, tile_batt_click_cb, LV_EVENT_CLICKED, t);

    lv_obj_t *stor_g = build_gauge_circle(scr, 166, 56, th->tertiary, "存储",
                                          &t->arc_stor, &t->lbl_stor_val, &t->lbl_stor_sub);
    lv_obj_add_flag(stor_g, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(stor_g, th->tertiary, LV_OPA_20);
    lv_obj_add_event_cb(stor_g, tile_stor_click_cb, LV_EVENT_CLICKED, t);

    /* Bottom 蓝牙降噪麦 Stadium Pill */
    t->bt_pill = m3_create_clean_obj(scr);
    lv_obj_set_size(t->bt_pill, 260, 54);
    lv_obj_align(t->bt_pill, LV_ALIGN_BOTTOM_MID, 0, -32);
    lv_obj_set_style_radius(t->bt_pill, 27, 0);
    lv_obj_set_style_bg_color(t->bt_pill, th->surface, 0);
    lv_obj_set_style_bg_opa(t->bt_pill, LV_OPA_COVER, 0);
    lv_obj_set_layout(t->bt_pill, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(t->bt_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(t->bt_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(t->bt_pill, 10, 0);
    lv_obj_add_flag(t->bt_pill, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(t->bt_pill, th->primary, LV_OPA_30);
    lv_obj_add_event_cb(t->bt_pill, tile_bt_click_cb, LV_EVENT_CLICKED, t);

    lv_obj_t *ic = lv_label_create(t->bt_pill);
    lv_label_set_text(ic, M3_ICON_HEADSET_MIC);
    lv_obj_set_style_text_font(ic, &font_icon_22, 0);
    lv_obj_set_style_text_color(ic, th->primary, 0);

    lv_obj_t *lb = lv_label_create(t->bt_pill);
    lv_label_set_text(lb, "蓝牙降噪麦");
    lv_obj_set_style_text_font(lb, &font_cjk_17, 0);
    lv_obj_set_style_text_color(lb, th->on_surface, 0);

    t->bt_dot = m3_create_clean_obj(t->bt_pill);
    lv_obj_set_size(t->bt_dot, 9, 9);
    lv_obj_set_style_radius(t->bt_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(t->bt_dot, th->on_surface_variant, 0);
    lv_obj_set_style_bg_opa(t->bt_dot, LV_OPA_COVER, 0);

    add_pager_dots(scr, 1);
    return scr;
}

void shell_update_status_tile(lv_obj_t *screen, const hw_snapshot_t *snap, bool smoke)
{
    if(!screen || !snap) return;
    tile_refs_t *t = (tile_refs_t *)lv_obj_get_user_data(screen);
    if(!t) return;
    const m3_theme_t *th = m3_theme_get();

    char hhmm[12];
    get_clock_strings(smoke, NULL, NULL, hhmm, NULL, NULL);
    lv_label_set_text(t->lbl_time, hhmm);

    int bpct = (snap->battery >= 0 && snap->battery <= 100) ? snap->battery : 86;
    lv_arc_set_value(t->arc_batt, bpct);
    char bval[16];
    snprintf(bval, sizeof(bval), "%d%%", bpct);
    lv_label_set_text(t->lbl_batt_val, bval);
    lv_label_set_text(t->lbl_batt_sub, snap->charging ? "充电中" : "正常");

    double tot = snap->disk_total_gib > 0.1 ? snap->disk_total_gib : 7.3;
    double free_g = tot - snap->disk_used_gib;
    if(free_g < 0) free_g = 0;
    int spct = (int)((free_g * 100.0) / tot);
    if(spct < 0) spct = 0;
    if(spct > 100) spct = 100;
    lv_arc_set_value(t->arc_stor, spct);
    char sval[12], ssub[20];
    snprintf(sval, sizeof(sval), "%d%%", spct);
    snprintf(ssub, sizeof(ssub), "余 %.1fG", free_g);
    lv_label_set_text(t->lbl_stor_val, sval);
    lv_label_set_text(t->lbl_stor_sub, ssub);

    lv_obj_set_style_bg_color(t->bt_dot, snap->bt_mic.running ? th->primary : th->outline, 0);
}

/* =========================================================================
 * SCREEN 09 — Pure Symmetric 2x2 Power Menu (NO header, NO subtitles, NO cancel)
 * ========================================================================= */

typedef struct {
    const shell_cb_t *cb;
    int action; /* 0=suspend, 1=poweroff, 2=reboot, 3=advanced, 4=loader, 5=minimal, 6=back */
} power_btn_ctx_t;

static void power_btn_click_cb(lv_event_t *e)
{
    power_btn_ctx_t *p = (power_btn_ctx_t *)lv_event_get_user_data(e);
    if(!p) return;
    /* Only navigation confirms buzz; power transitions stay silent. */
    if(p->action == 3 || p->action == 6) hw_haptic_confirm();
    switch(p->action) {
    case 0: if(p->cb && p->cb->trigger_power) p->cb->trigger_power(HW_POWER_SUSPEND); break;
    case 1: if(p->cb && p->cb->trigger_power) p->cb->trigger_power(HW_POWER_POWEROFF); break;
    case 2: if(p->cb && p->cb->trigger_power) p->cb->trigger_power(HW_POWER_REBOOT); break;
    case 3: if(p->cb && p->cb->navigate) p->cb->navigate(SHELL_VIEW_POWER_ADV, true); break;
    case 4: if(p->cb && p->cb->trigger_power) p->cb->trigger_power(HW_POWER_LOADER); break;
    case 5: if(p->cb && p->cb->trigger_power) p->cb->trigger_power(HW_POWER_MINIMAL); break;
    case 6: if(p->cb && p->cb->navigate) p->cb->navigate(SHELL_VIEW_POWER_MENU, true); break;
    default: break;
    }
}

lv_obj_t *shell_build_power_menu(lv_obj_t *parent, const shell_cb_t *cb)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = create_screen_root(parent);

    /* Exact 2x2 symmetric 138x138 Wear OS 6 tiles, 28px radius, 16px outer padding, 12px gap */
    struct {
        int x, y, act;
        const char *icon;
        const char *label;
        bool danger;
    } tiles[4] = {
        { 16,  16,  0, M3_ICON_MOON,    "休眠", false },
        { 166, 16,  1, M3_ICON_POWER,   "关机", true  },
        { 16,  166, 2, M3_ICON_RESTART, "重启", false },
        { 166, 166, 3, M3_ICON_TUNE,    "高级", false }
    };

    for(int i = 0; i < 4; i++) {
        lv_obj_t *tile = m3_create_clean_obj(scr);
        lv_obj_set_size(tile, 138, 138);
        lv_obj_set_pos(tile, tiles[i].x, tiles[i].y);
        lv_obj_set_style_radius(tile, 28, 0);
        lv_obj_set_style_bg_color(tile, tiles[i].danger ? th->error_container : th->surface, 0);
        lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(tile, 1, 0);
        lv_obj_set_style_border_color(tile, tiles[i].danger ? th->on_error_container : lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_border_opa(tile, tiles[i].danger ? 26 : 14, 0);
        lv_obj_set_layout(tile, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(tile, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(tile, 10, 0);
        lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
        m3_attach_ripple(tile, tiles[i].danger ? th->on_error_container : th->primary, LV_OPA_30);

        lv_obj_t *well = m3_create_clean_obj(tile);
        lv_obj_set_size(well, 54, 54);
        lv_obj_set_style_radius(well, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(well, tiles[i].danger ? lv_color_hex(0xB3261E) : th->primary_container, 0);
        lv_obj_set_style_bg_opa(well, LV_OPA_COVER, 0);

        lv_obj_t *ic = lv_label_create(well);
        lv_label_set_text(ic, tiles[i].icon);
        lv_obj_set_style_text_font(ic, &font_icon_28, 0);
        lv_obj_set_style_text_color(ic, tiles[i].danger ? th->on_error_container : th->on_primary_container, 0);
        lv_obj_center(ic);

        lv_obj_t *lb = lv_label_create(tile);
        lv_label_set_text(lb, tiles[i].label);
        lv_obj_set_style_text_font(lb, &font_cjk_18, 0);
        lv_obj_set_style_text_color(lb, tiles[i].danger ? th->on_error_container : th->on_surface, 0);

        power_btn_ctx_t *pctx = calloc(1, sizeof(*pctx));
        if(pctx) {
            pctx->cb = cb;
            pctx->action = tiles[i].act;
            lv_obj_add_event_cb(tile, power_btn_click_cb, LV_EVENT_CLICKED, pctx);
            lv_obj_add_event_cb(tile, free_user_data_cb, LV_EVENT_DELETE, pctx);
        }
    }
    return scr;
}

static void build_power_adv_pill(lv_obj_t *parent, const shell_cb_t *cb, int action,
                                 const char *icon, const char *title, const char *subtitle,
                                 bool primary_badge)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *row = m3_create_card(parent, 288, 92, M3_CORNER_PILL);
    lv_obj_set_style_bg_color(row, th->surface, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(row, 14, 0);
    lv_obj_set_style_pad_hor(row, 14, 0);
    lv_obj_set_layout(row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(row, th->primary, LV_OPA_30);

    lv_obj_t *left = m3_create_clean_obj(row);
    lv_obj_set_size(left, 232, 56);
    lv_obj_set_layout(left, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(left, 14, 0);

    lv_obj_t *badge = m3_create_clean_obj(left);
    lv_obj_set_size(badge, 48, 48);
    lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(badge, primary_badge ? th->primary_container : th->surface_high, 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);

    lv_obj_t *ic = lv_label_create(badge);
    lv_label_set_text(ic, icon);
    lv_obj_set_style_text_font(ic, &font_icon_26, 0);
    lv_obj_set_style_text_color(ic, primary_badge ? th->on_primary_container : th->primary, 0);
    lv_obj_center(ic);

    lv_obj_t *txt = m3_create_clean_obj(left);
    lv_obj_set_size(txt, 170, LV_SIZE_CONTENT);
    lv_obj_set_layout(txt, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(txt, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(txt, 4, 0);

    lv_obj_t *tl = lv_label_create(txt);
    lv_label_set_text(tl, title);
    lv_obj_set_style_text_font(tl, &font_cjk_18, 0);
    lv_obj_set_style_text_color(tl, th->on_surface, 0);

    lv_obj_t *sl = lv_label_create(txt);
    lv_label_set_text(sl, subtitle);
    lv_obj_set_style_text_font(sl, &font_cjk_14, 0);
    lv_obj_set_style_text_color(sl, th->on_surface_variant, 0);

    lv_obj_t *chev = lv_label_create(row);
    lv_label_set_text(chev, M3_ICON_CHEVRON_R);
    lv_obj_set_style_text_font(chev, &font_icon_20, 0);
    lv_obj_set_style_text_color(chev, th->on_surface_variant, 0);

    power_btn_ctx_t *pctx = calloc(1, sizeof(*pctx));
    if(pctx) {
        pctx->cb = cb;
        pctx->action = action;
        lv_obj_add_event_cb(row, power_btn_click_cb, LV_EVENT_CLICKED, pctx);
        lv_obj_add_event_cb(row, free_user_data_cb, LV_EVENT_DELETE, pctx);
    }
}

lv_obj_t *shell_build_power_advanced(lv_obj_t *parent, const shell_cb_t *cb)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = create_screen_root(parent);

    /* Centered Wear OS 6 title (swipe-back from left edge returns to Power Menu) */
    lv_obj_t *hdr = lv_label_create(scr);
    lv_label_set_text(hdr, "高级");
    lv_obj_set_style_text_font(hdr, &font_cjk_18, 0);
    lv_obj_set_style_text_color(hdr, th->on_surface, 0);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 22);

    lv_obj_t *col = m3_create_clean_obj(scr);
    lv_obj_set_size(col, 288, 200);
    lv_obj_set_pos(col, 16, 70);
    lv_obj_set_layout(col, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, 16, 0);

    /* Two Wear OS 6 pill cards: Minimal Mode & Loader Flashing Mode */
    build_power_adv_pill(col, cb, 5, M3_ICON_BOLT, "极简模式", "极低功耗纯录音", true);
    build_power_adv_pill(col, cb, 4, M3_ICON_UPDATE, "Loader 刷机模式", "进入 Rockusb 引导", false);

    return scr;
}

/* =========================================================================
 * SCREEN 10 — Full-Screen Wear OS 6 Volume HUD
 * ========================================================================= */

typedef struct {
    const shell_cb_t *cb;
    lv_obj_t *lbl_val;
    lv_obj_t *segs[8];
    lv_obj_t *mode_btn[3];
    lv_obj_t *mode_ic[3];
    lv_obj_t *mode_lb[3];
} vol_refs_t;

static void vol_step_cb(lv_event_t *e)
{
    vol_refs_t *v = (vol_refs_t *)lv_event_get_user_data(e);
    int delta = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e));
    hw_snapshot_t snap;
    hw_snapshot(&snap);
    int next = snap.volume + delta;
    if(next < 0) next = 0;
    if(next > 100) next = 100;
    hw_haptic_tap();
    hw_volume_set(next);
    snap.volume = next;
    shell_update_volume_hud(lv_obj_get_parent(lv_obj_get_parent(lv_event_get_target_obj(e))), &snap);
    if(v && v->cb && v->cb->bump_volume_timer) v->cb->bump_volume_timer();
}

static void vol_mode_cb(lv_event_t *e)
{
    vol_refs_t *v = (vol_refs_t *)lv_event_get_user_data(e);
    lv_obj_t *btn = lv_event_get_target_obj(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(btn);
    hw_set_sound_mode((hw_sound_mode_t)idx);
    hw_haptic_tap();
    hw_snapshot_t snap;
    hw_snapshot(&snap);
    snap.sound_mode = (hw_sound_mode_t)idx;
    shell_update_volume_hud(lv_obj_get_parent(lv_obj_get_parent(btn)), &snap);
    if(v && v->cb && v->cb->bump_volume_timer) v->cb->bump_volume_timer();
}

lv_obj_t *shell_build_volume_hud(lv_obj_t *parent, const shell_cb_t *cb)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = create_screen_root(parent);
    vol_refs_t *v = calloc(1, sizeof(*v));
    v->cb = cb;
    lv_obj_set_user_data(scr, v);
    lv_obj_add_event_cb(scr, free_user_data_cb, LV_EVENT_DELETE, v);

    /* Top Header: volume_up icon + 音量 + giant 75% */
    lv_obj_t *title_row = m3_create_clean_obj(scr);
    lv_obj_set_size(title_row, 130, 26);
    lv_obj_align(title_row, LV_ALIGN_TOP_MID, 0, 28);
    lv_obj_set_layout(title_row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(title_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(title_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(title_row, 6, 0);

    lv_obj_t *vic = lv_label_create(title_row);
    lv_label_set_text(vic, M3_ICON_VOLUME);
    lv_obj_set_style_text_font(vic, &font_icon_22, 0);
    lv_obj_set_style_text_color(vic, th->primary, 0);

    lv_obj_t *vt = lv_label_create(title_row);
    lv_label_set_text(vt, "音量");
    lv_obj_set_style_text_font(vt, &font_cjk_16, 0);
    lv_obj_set_style_text_color(vt, th->on_surface_variant, 0);

    lv_obj_t *readout = m3_create_clean_obj(scr);
    lv_obj_set_size(readout, 160, 48);
    lv_obj_align(readout, LV_ALIGN_TOP_MID, 0, 60);
    lv_obj_set_layout(readout, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(readout, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(readout, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(readout, 2, 0);

    v->lbl_val = lv_label_create(readout);
    lv_label_set_text(v->lbl_val, "75");
    lv_obj_set_style_text_font(v->lbl_val, &font_num_36, 0);
    lv_obj_set_style_text_color(v->lbl_val, th->on_surface, 0);

    lv_obj_t *unit = lv_label_create(readout);
    lv_label_set_text(unit, "%");
    lv_obj_set_style_text_font(unit, &font_cjk_20, 0);
    lv_obj_set_style_text_color(unit, th->on_surface_variant, 0);
    lv_obj_set_style_pad_bottom(unit, 4, 0);

    /* Center Hero: 292x64px Wear OS 6 SliderTokens Slider */
    lv_obj_t *slider = m3_create_clean_obj(scr);
    lv_obj_set_size(slider, 292, 64);
    lv_obj_align(slider, LV_ALIGN_CENTER, 0, 2);
    lv_obj_set_style_radius(slider, 32, 0);
    lv_obj_set_style_bg_color(slider, th->surface, 0);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(slider, 4, 0);
    lv_obj_set_layout(slider, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(slider, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(slider, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* Minus button */
    lv_obj_t *btn_m = m3_create_clean_obj(slider);
    lv_obj_set_size(btn_m, 50, 56);
    lv_obj_set_style_radius(btn_m, 28, 0);
    lv_obj_add_flag(btn_m, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(btn_m, (void *)(intptr_t)-13);
    m3_attach_ripple(btn_m, th->primary, LV_OPA_30);
    lv_obj_add_event_cb(btn_m, vol_step_cb, LV_EVENT_CLICKED, v);

    lv_obj_t *ic_m = lv_label_create(btn_m);
    lv_label_set_text(ic_m, M3_ICON_MINUS);
    lv_obj_set_style_text_font(ic_m, &font_icon_22, 0);
    lv_obj_set_style_text_color(ic_m, th->on_surface, 0);
    lv_obj_center(ic_m);

    /* 8-segment Wear OS 6 progress bar */
    lv_obj_t *track = m3_create_clean_obj(slider);
    lv_obj_set_size(track, 178, 30);
    lv_obj_set_style_radius(track, 10, 0);
    lv_obj_set_style_clip_corner(track, true, 0);
    lv_obj_set_layout(track, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(track, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(track, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(track, 2, 0);

    for(int i = 0; i < 8; i++) {
        lv_obj_t *seg = m3_create_clean_obj(track);
        lv_obj_set_height(seg, 30);
        lv_obj_set_flex_grow(seg, 1);
        lv_obj_set_style_radius(seg, (i == 0 || i == 7) ? 7 : 2, 0);
        lv_obj_set_style_bg_color(seg, (i < 6) ? th->primary : lv_color_hex(0x141519), 0);
        lv_obj_set_style_bg_opa(seg, LV_OPA_COVER, 0);
        v->segs[i] = seg;
    }

    /* Plus button */
    lv_obj_t *btn_p = m3_create_clean_obj(slider);
    lv_obj_set_size(btn_p, 50, 56);
    lv_obj_set_style_radius(btn_p, 28, 0);
    lv_obj_add_flag(btn_p, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(btn_p, (void *)(intptr_t)13);
    m3_attach_ripple(btn_p, th->primary, LV_OPA_30);
    lv_obj_add_event_cb(btn_p, vol_step_cb, LV_EVENT_CLICKED, v);

    lv_obj_t *ic_p = lv_label_create(btn_p);
    lv_label_set_text(ic_p, M3_ICON_PLUS);
    lv_obj_set_style_text_font(ic_p, &font_icon_22, 0);
    lv_obj_set_style_text_color(ic_p, th->on_surface, 0);
    lv_obj_center(ic_p);

    /* Bottom 3-State Sound-Mode Pill (响铃 · 震动 · 静音) */
    lv_obj_t *bar = m3_create_clean_obj(scr);
    lv_obj_set_size(bar, 280, 48);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, -28);
    lv_obj_set_style_radius(bar, 24, 0);
    lv_obj_set_style_bg_color(bar, th->surface, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(bar, 4, 0);
    lv_obj_set_layout(bar, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, 3, 0);

    static const char *m_icons[3] = { M3_ICON_RING, M3_ICON_VIBRATE, M3_ICON_MUTE };
    static const char *m_labels[3] = { "响铃", "震动", "静音" };

    for(int i = 0; i < 3; i++) {
        lv_obj_t *item = m3_create_clean_obj(bar);
        lv_obj_set_height(item, 40);
        lv_obj_set_flex_grow(item, 1);
        lv_obj_set_style_radius(item, 20, 0);
        lv_obj_set_style_bg_opa(item, LV_OPA_COVER, 0);
        lv_obj_set_layout(item, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(item, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(item, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(item, 4, 0);
        lv_obj_add_flag(item, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_user_data(item, (void *)(intptr_t)i);
        m3_attach_ripple(item, th->on_surface, LV_OPA_20);
        lv_obj_add_event_cb(item, vol_mode_cb, LV_EVENT_CLICKED, v);

        lv_obj_t *ic = lv_label_create(item);
        lv_label_set_text(ic, m_icons[i]);
        lv_obj_set_style_text_font(ic, &font_icon_20, 0);

        lv_obj_t *lb = lv_label_create(item);
        lv_label_set_text(lb, m_labels[i]);
        lv_obj_set_style_text_font(lb, &font_cjk_14, 0);

        v->mode_btn[i] = item;
        v->mode_ic[i] = ic;
        v->mode_lb[i] = lb;
    }

    return scr;
}

void shell_update_volume_hud(lv_obj_t *screen, const hw_snapshot_t *snap)
{
    if(!screen || !snap) return;
    vol_refs_t *v = (vol_refs_t *)lv_obj_get_user_data(screen);
    if(!v) return;
    const m3_theme_t *th = m3_theme_get();

    int pct = snap->volume;
    if(pct < 0) pct = 0;
    if(pct > 100) pct = 100;
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", pct);
    lv_label_set_text(v->lbl_val, buf);

    int active_segs = (pct * 8 + 50) / 100;
    if(pct > 0 && active_segs == 0) active_segs = 1;
    for(int i = 0; i < 8; i++) {
        lv_obj_set_style_bg_color(v->segs[i], (i < active_segs) ? th->primary : lv_color_hex(0x141519), 0);
    }

    for(int i = 0; i < 3; i++) {
        bool on = ((int)snap->sound_mode == i);
        lv_obj_set_style_bg_color(v->mode_btn[i], on ? th->primary : th->surface, 0);
        lv_obj_set_style_text_color(v->mode_ic[i], on ? th->on_primary : th->on_surface_variant, 0);
        lv_obj_set_style_text_color(v->mode_lb[i], on ? th->on_primary : th->on_surface_variant, 0);
    }
}

/* =========================================================================
 * Shutdown / Reboot / Loader Material 3 Expressive Indeterminate Spinner
 * ========================================================================= */

static void spinner_rot_exec(void *var, int32_t v)
{
    lv_obj_t *arc = (lv_obj_t *)var;
    if(arc && lv_obj_is_valid(arc)) {
        lv_arc_set_rotation(arc, (int32_t)(v % 360));
    }
}

static void spinner_sweep_exec(void *var, int32_t v)
{
    lv_obj_t *arc = (lv_obj_t *)var;
    if(arc && lv_obj_is_valid(arc)) {
        if(v < 35) v = 35;
        if(v > 230) v = 230;
        lv_arc_set_angles(arc, 0, (lv_value_precise_t)v);
    }
}

lv_obj_t *shell_build_shutdown(lv_obj_t *parent, const char *message)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = create_screen_root(parent);

    lv_obj_t *arc = lv_arc_create(scr);
    lv_obj_set_size(arc, 68, 68);
    lv_obj_align(arc, LV_ALIGN_CENTER, 0, -24);
    lv_arc_set_bg_angles(arc, 0, 360);
    lv_arc_set_angles(arc, 0, 35);
    lv_arc_set_rotation(arc, 0);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(arc, 6, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, th->surface_high, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 6, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, th->primary, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);

    /* Continuous smooth 360° rotation (1100ms linear infinite) */
    lv_anim_t a_rot;
    lv_anim_init(&a_rot);
    lv_anim_set_var(&a_rot, arc);
    lv_anim_set_values(&a_rot, 0, 360);
    lv_anim_set_duration(&a_rot, 1100);
    lv_anim_set_path_cb(&a_rot, lv_anim_path_linear);
    lv_anim_set_repeat_count(&a_rot, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&a_rot, spinner_rot_exec);
    lv_anim_start(&a_rot);

    /* M3 Expressive breathing arc sweep (35° <-> 230°, 1300ms ease-in-out) */
    lv_anim_t a_sweep;
    lv_anim_init(&a_sweep);
    lv_anim_set_var(&a_sweep, arc);
    lv_anim_set_values(&a_sweep, 35, 230);
    lv_anim_set_duration(&a_sweep, 1300);
    lv_anim_set_playback_duration(&a_sweep, 1300);
    lv_anim_set_path_cb(&a_sweep, lv_anim_path_ease_in_out);
    lv_anim_set_repeat_count(&a_sweep, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&a_sweep, spinner_sweep_exec);
    lv_anim_start(&a_sweep);

    lv_obj_t *lbl = lv_label_create(scr);
    lv_label_set_text(lbl, message ? message : "正在关机…");
    lv_obj_set_style_text_font(lbl, &font_cjk_18, 0);
    lv_obj_set_style_text_color(lbl, th->on_surface, 0);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 44);

    return scr;
}

/* =========================================================================
 * SCREEN 11 — Wear OS 6 Circular Numeric PIN Lock Overlay
 * ========================================================================= */

typedef struct {
    bool (*submit_cb)(const char *pin);
    char digits[8];
    int len;
    lv_obj_t *lbl_hint;
    lv_obj_t *dots_row;
    lv_obj_t *dots[6];
    lv_obj_t *btn_ok;
    lv_obj_t *ic_ok;
    bool err_state;
} pin_lock_ctx_t;

static void pin_shake_exec(void *var, int32_t v)
{
    lv_obj_t *obj = (lv_obj_t *)var;
    if(obj && lv_obj_is_valid(obj)) {
        int32_t dx = 0;
        if(v < 250) dx = (v * 12) / 250;
        else if(v < 500) dx = 12 - ((v - 250) * 24) / 250;
        else if(v < 750) dx = -12 + ((v - 500) * 20) / 250;
        else dx = 8 - ((v - 750) * 8) / 250;
        lv_obj_set_style_translate_x(obj, dx, 0);
    }
}

static void pin_lock_refresh(pin_lock_ctx_t *p)
{
    const m3_theme_t *th = m3_theme_get();
    int visible_slots = p->len > 4 ? p->len : 4;
    if(visible_slots > 6) visible_slots = 6;

    for(int i = 0; i < 6; i++) {
        if(!p->dots[i] || !lv_obj_is_valid(p->dots[i])) continue;
        if(i < visible_slots) {
            lv_obj_remove_flag(p->dots[i], LV_OBJ_FLAG_HIDDEN);
            bool filled = (i < p->len);
            int sz = filled ? 12 : 10;
            lv_obj_set_size(p->dots[i], sz, sz);
            if(p->err_state) {
                lv_obj_set_style_bg_color(p->dots[i], th->error, 0);
                lv_obj_set_style_border_width(p->dots[i], 0, 0);
            } else if(filled) {
                lv_obj_set_style_bg_color(p->dots[i], th->primary, 0);
                lv_obj_set_style_border_width(p->dots[i], 0, 0);
            } else {
                lv_obj_set_style_bg_color(p->dots[i], th->surface_high, 0);
                lv_obj_set_style_border_width(p->dots[i], 1, 0);
                lv_obj_set_style_border_color(p->dots[i], th->outline, 0);
            }
        } else {
            lv_obj_add_flag(p->dots[i], LV_OBJ_FLAG_HIDDEN);
        }
    }

    bool ready = (p->len >= 4);
    lv_obj_set_style_bg_color(p->btn_ok, ready ? th->primary : th->surface, 0);
    lv_obj_set_style_text_color(p->ic_ok, ready ? th->on_primary : th->on_surface_variant, 0);

    if(p->err_state) {
        lv_label_set_text(p->lbl_hint, "PIN 错误，请重试");
        lv_obj_set_style_text_color(p->lbl_hint, th->error, 0);
    } else {
        lv_label_set_text(p->lbl_hint, "输入 PIN 解锁");
        lv_obj_set_style_text_color(p->lbl_hint, th->on_surface_variant, 0);
    }
}

static void pin_digit_cb(lv_event_t *e)
{
    pin_lock_ctx_t *p = (pin_lock_ctx_t *)lv_event_get_user_data(e);
    int d = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e));
    if(!p) return;
    p->err_state = false;
    if(p->len < 6) {
        p->digits[p->len++] = (char)('0' + d);
        p->digits[p->len] = '\0';
        hw_haptic_tap();
        pin_lock_refresh(p);
        if(p->len - 1 >= 0 && p->len - 1 < 6 && p->dots[p->len - 1]) {
            m3_animate_bloom(p->dots[p->len - 1], 190, 256, 180);
        }
    }
}

static void pin_backspace_cb(lv_event_t *e)
{
    pin_lock_ctx_t *p = (pin_lock_ctx_t *)lv_event_get_user_data(e);
    if(!p) return;
    p->err_state = false;
    if(p->len > 0) {
        p->digits[--p->len] = '\0';
        hw_haptic_tap();
    }
    pin_lock_refresh(p);
}

static void pin_confirm_cb(lv_event_t *e)
{
    pin_lock_ctx_t *p = (pin_lock_ctx_t *)lv_event_get_user_data(e);
    if(!p || p->len < 4) return;
    bool ok = p->submit_cb ? p->submit_cb(p->digits) : false;
    if(ok) {
        hw_haptic_confirm();
        p->err_state = false;
        pin_lock_refresh(p);
    } else {
        hw_haptic_double();
        p->len = 0;
        p->digits[0] = '\0';
        p->err_state = true;
        pin_lock_refresh(p);
        lv_anim_delete(p->dots_row, pin_shake_exec);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, p->dots_row);
        lv_anim_set_values(&a, 0, 1000);
        lv_anim_set_duration(&a, 260);
        lv_anim_set_path_cb(&a, lv_anim_path_linear);
        lv_anim_set_exec_cb(&a, pin_shake_exec);
        lv_anim_start(&a);
    }
}

lv_obj_t *shell_build_pin_lock(lv_obj_t *parent, bool (*submit_cb)(const char *pin))
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = create_screen_root(parent);
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    pin_lock_ctx_t *p = calloc(1, sizeof(*p));
    p->submit_cb = submit_cb;
    lv_obj_set_user_data(scr, p);
    lv_obj_add_event_cb(scr, free_user_data_cb, LV_EVENT_DELETE, p);

    /* Top header: Lock glyph + concise hint */
    lv_obj_t *hdr = m3_create_clean_obj(scr);
    lv_obj_set_size(hdr, 240, 22);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 12);
    lv_obj_set_layout(hdr, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(hdr, 6, 0);

    lv_obj_t *lic = lv_label_create(hdr);
    lv_label_set_text(lic, M3_ICON_LOCK);
    lv_obj_set_style_text_font(lic, &font_icon_16, 0);
    lv_obj_set_style_text_color(lic, th->primary, 0);

    p->lbl_hint = lv_label_create(hdr);
    lv_label_set_text(p->lbl_hint, "输入 PIN 解锁");
    lv_obj_set_style_text_font(p->lbl_hint, &font_cjk_14, 0);
    lv_obj_set_style_text_color(p->lbl_hint, th->on_surface_variant, 0);

    /* Animated 4-6 PIN Dots Row */
    p->dots_row = m3_create_clean_obj(scr);
    lv_obj_set_size(p->dots_row, 200, 20);
    lv_obj_align(p->dots_row, LV_ALIGN_TOP_MID, 0, 40);
    lv_obj_set_layout(p->dots_row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(p->dots_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(p->dots_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(p->dots_row, 12, 0);

    for(int i = 0; i < 6; i++) {
        lv_obj_t *d = m3_create_clean_obj(p->dots_row);
        lv_obj_set_size(d, 10, 10);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        p->dots[i] = d;
    }

    /* Wear OS 6 3x4 Circular Tonal Keypad (54x54 keys, 14px col gap, 8px row gap) */
    static const int key_map[4][3] = {
        { 1, 2, 3 },
        { 4, 5, 6 },
        { 7, 8, 9 },
        { -1, 0, -2 }
    };
    const int col_x[3] = { 65, 133, 201 };
    const int row_y[4] = { 70, 132, 194, 256 };

    for(int r = 0; r < 4; r++) {
        for(int c = 0; c < 3; c++) {
            int k = key_map[r][c];
            lv_obj_t *btn = m3_create_clean_obj(scr);
            lv_obj_set_size(btn, 54, 54);
            lv_obj_set_pos(btn, col_x[c], row_y[r]);
            lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
            lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);

            if(k >= 0) {
                lv_obj_set_style_bg_color(btn, th->surface_low, 0);
                lv_obj_set_style_border_width(btn, 1, 0);
                lv_obj_set_style_border_color(btn, lv_color_hex(0xFFFFFF), 0);
                lv_obj_set_style_border_opa(btn, 16, 0);
                lv_obj_set_user_data(btn, (void *)(intptr_t)k);
                m3_attach_ripple(btn, th->primary, LV_OPA_30);
                lv_obj_add_event_cb(btn, pin_digit_cb, LV_EVENT_CLICKED, p);

                char num_s[4];
                snprintf(num_s, sizeof(num_s), "%d", k);
                lv_obj_t *lb = lv_label_create(btn);
                lv_label_set_text(lb, num_s);
                lv_obj_set_style_text_font(lb, &font_num_28, 0);
                lv_obj_set_style_text_color(lb, th->on_surface, 0);
                lv_obj_center(lb);
            } else if(k == -1) {
                lv_obj_set_style_bg_color(btn, th->surface, 0);
                m3_attach_ripple(btn, th->on_surface, LV_OPA_30);
                lv_obj_add_event_cb(btn, pin_backspace_cb, LV_EVENT_CLICKED, p);

                lv_obj_t *ic = lv_label_create(btn);
                lv_label_set_text(ic, M3_ICON_BACKSPACE);
                lv_obj_set_style_text_font(ic, &font_icon_22, 0);
                lv_obj_set_style_text_color(ic, th->on_surface_variant, 0);
                lv_obj_center(ic);
            } else {
                lv_obj_set_style_bg_color(btn, th->surface, 0);
                m3_attach_ripple(btn, th->on_primary, LV_OPA_30);
                lv_obj_add_event_cb(btn, pin_confirm_cb, LV_EVENT_CLICKED, p);

                lv_obj_t *ic = lv_label_create(btn);
                lv_label_set_text(ic, M3_ICON_CHECK);
                lv_obj_set_style_text_font(ic, &font_icon_26, 0);
                lv_obj_set_style_text_color(ic, th->on_surface_variant, 0);
                lv_obj_center(ic);
                p->btn_ok = btn;
                p->ic_ok = ic;
            }
        }
    }

    pin_lock_refresh(p);
    return scr;
}

/* =========================================================================
 * SCREEN 12 — Wear OS 6 Bluetooth Passkey Confirmation Overlay
 * ========================================================================= */

typedef struct {
    void (*reply_cb)(bool accept);
} bt_passkey_ctx_t;

static void bt_passkey_cancel_cb(lv_event_t *e)
{
    bt_passkey_ctx_t *ctx = (bt_passkey_ctx_t *)lv_event_get_user_data(e);
    hw_haptic_tap();
    if(ctx && ctx->reply_cb) ctx->reply_cb(false);
}

static void bt_passkey_accept_cb(lv_event_t *e)
{
    bt_passkey_ctx_t *ctx = (bt_passkey_ctx_t *)lv_event_get_user_data(e);
    hw_haptic_confirm();
    if(ctx && ctx->reply_cb) ctx->reply_cb(true);
}

lv_obj_t *shell_build_bt_passkey(lv_obj_t *parent, const hw_bt_pair_request_t *request,
                                 void (*reply)(bool accept))
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = create_screen_root(parent);
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);

    bt_passkey_ctx_t *ctx = calloc(1, sizeof(*ctx));
    ctx->reply_cb = reply;
    lv_obj_set_user_data(scr, ctx);
    lv_obj_add_event_cb(scr, free_user_data_cb, LV_EVENT_DELETE, ctx);

    /* Crisp BT Icon Badge */
    lv_obj_t *badge = m3_create_clean_obj(scr);
    lv_obj_set_size(badge, 52, 52);
    lv_obj_align(badge, LV_ALIGN_TOP_MID, 0, 22);
    lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(badge, th->primary_container, 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);

    lv_obj_t *bic = lv_label_create(badge);
    lv_label_set_text(bic, M3_ICON_BLUETOOTH);
    lv_obj_set_style_text_font(bic, &font_icon_28, 0);
    lv_obj_set_style_text_color(bic, th->on_primary_container, 0);
    lv_obj_center(bic);

    lv_obj_t *sub = lv_label_create(scr);
    lv_label_set_text(sub, "蓝牙配对确认");
    lv_obj_set_style_text_font(sub, &font_cjk_14, 0);
    lv_obj_set_style_text_color(sub, th->on_surface_variant, 0);
    lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 82);

    const char *dev_name = (request && request->name[0]) ? request->name
                         : ((request && request->mac[0]) ? request->mac : "蓝牙设备");
    lv_obj_t *name_lbl = lv_label_create(scr);
    lv_label_set_text(name_lbl, dev_name);
    lv_obj_set_width(name_lbl, 276);
    lv_label_set_long_mode(name_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(name_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(name_lbl, &font_cjk_18, 0);
    lv_obj_set_style_text_color(name_lbl, th->on_surface, 0);
    lv_obj_align(name_lbl, LV_ALIGN_TOP_MID, 0, 104);

    /* Large Tabular 6-Digit Passkey Card ("123 456") */
    lv_obj_t *pcard = m3_create_card(scr, 256, 70, 26);
    lv_obj_set_style_bg_color(pcard, th->surface_low, 0);
    lv_obj_align(pcard, LV_ALIGN_TOP_MID, 0, 144);

    char formatted_key[16] = "000 000";
    if(request && strlen(request->passkey) >= 6) {
        snprintf(formatted_key, sizeof(formatted_key), "%.3s %.3s",
                 request->passkey, request->passkey + 3);
    } else if(request && request->passkey[0]) {
        snprintf(formatted_key, sizeof(formatted_key), "%s", request->passkey);
    }

    lv_obj_t *klbl = lv_label_create(pcard);
    lv_label_set_text(klbl, formatted_key);
    lv_obj_set_style_text_font(klbl, &font_num_42, 0);
    lv_obj_set_style_text_color(klbl, th->primary, 0);
    lv_obj_set_style_text_letter_space(klbl, 2, 0);
    lv_obj_center(klbl);

    /* Bottom Two Clean Wear OS Pill Buttons (取消 / 配对) */
    lv_obj_t *row = m3_create_clean_obj(scr);
    lv_obj_set_size(row, 284, 52);
    lv_obj_align(row, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_set_layout(row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *btn_cancel = m3_create_pill_btn(row, NULL, "取消", th->surface, th->on_surface, 136, 52);
    lv_obj_add_event_cb(btn_cancel, bt_passkey_cancel_cb, LV_EVENT_CLICKED, ctx);

    lv_obj_t *btn_pair = m3_create_pill_btn(row, M3_ICON_CHECK, "配对", th->primary, th->on_primary, 136, 52);
    lv_obj_add_event_cb(btn_pair, bt_passkey_accept_cb, LV_EVENT_CLICKED, ctx);

    return scr;
}

/* =========================================================================
 * SCREEN 13 — Third Watch Face Tile (Wear OS 6 3-Slot Shortcuts & Summary Tile)
 * ========================================================================= */

typedef struct {
    lv_obj_t *rec_tile;
    lv_obj_t *rec_ic;
    lv_obj_t *rec_lbl;
    lv_obj_t *pres_tile;
    lv_obj_t *pres_ic;
    lv_obj_t *pres_lbl;
} shortcuts_tile_ctx_t;

static void shortcuts_refresh(shortcuts_tile_ctx_t *st)
{
    if(!st) return;
    const m3_theme_t *th = m3_theme_get();
    hw_snapshot_t snap;
    hw_snapshot(&snap);
    bool rec = snap.dsp.recording;
    bool pres = hw_presenter_is_active();

    lv_obj_set_style_bg_color(st->rec_tile, rec ? th->error_container : th->primary_container, 0);
    lv_obj_set_style_text_color(st->rec_ic, rec ? th->on_error_container : th->on_primary_container, 0);
    lv_label_set_text(st->rec_ic, rec ? M3_ICON_STOP : M3_ICON_MIC);
    lv_label_set_text(st->rec_lbl, rec ? "停止录音" : "快速录音");
    lv_obj_set_style_text_color(st->rec_lbl, rec ? th->on_error_container : th->on_primary_container, 0);

    lv_obj_set_style_bg_color(st->pres_tile, pres ? th->primary : th->surface, 0);
    lv_obj_set_style_text_color(st->pres_ic, pres ? th->on_primary : th->primary, 0);
    lv_label_set_text(st->pres_lbl, pres ? "翻页开启" : "翻页笔");
    lv_obj_set_style_text_color(st->pres_lbl, pres ? th->on_primary : th->on_surface, 0);
}

static void shortcuts_rec_cb(lv_event_t *e)
{
    shortcuts_tile_ctx_t *st = (shortcuts_tile_ctx_t *)lv_event_get_user_data(e);
    hw_snapshot_t snap;
    hw_snapshot(&snap);
    hw_haptic_confirm();
    if(snap.dsp.recording) hw_rec_stop();
    else hw_rec_start();
    shortcuts_refresh(st);
}

static void shortcuts_pres_cb(lv_event_t *e)
{
    shortcuts_tile_ctx_t *st = (shortcuts_tile_ctx_t *)lv_event_get_user_data(e);
    hw_haptic_tap();
    hw_presenter_set_active(!hw_presenter_is_active());
    shortcuts_refresh(st);
}

lv_obj_t *shell_build_shortcuts_tile(lv_obj_t *parent)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *scr = create_screen_root(parent);
    shortcuts_tile_ctx_t *st = calloc(1, sizeof(*st));
    lv_obj_set_user_data(scr, st);
    lv_obj_add_event_cb(scr, free_user_data_cb, LV_EVENT_DELETE, st);

    lv_obj_t *hdr = lv_label_create(scr);
    lv_label_set_text(hdr, "快捷卡片");
    lv_obj_set_style_text_font(hdr, &font_cjk_15, 0);
    lv_obj_set_style_text_color(hdr, th->on_surface_variant, 0);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 10);

    /* Slot 1: Recording & Storage Summary Card */
    hw_recording_item_t items[8];
    int rec_cnt = hw_recordings_scan(items, 8);
    hw_storage_info_t sinfo;
    hw_storage_get(&sinfo);
    hw_snapshot_t snap;
    hw_snapshot(&snap);

    double total_gb = sinfo.valid && sinfo.total_bytes > 0
                    ? (double)sinfo.total_bytes / 1073741824.0
                    : (snap.disk_total_gib > 0.1 ? snap.disk_total_gib : 7.3);
    double free_gb = sinfo.valid && sinfo.total_bytes > 0
                   ? (double)sinfo.free_bytes / 1073741824.0
                   : (total_gb - snap.disk_used_gib);
    if(free_gb < 0.0) free_gb = 0.0;
    double used_gb = total_gb - free_gb;
    if(used_gb < 0.0) used_gb = 0.0;
    int used_pct = total_gb > 0.05 ? (int)((used_gb * 100.0) / total_gb) : 35;
    if(used_pct < 4) used_pct = 4;
    if(used_pct > 100) used_pct = 100;

    lv_obj_t *sum_card = m3_create_card(scr, 288, 78, 24);
    lv_obj_set_pos(sum_card, 16, 38);
    lv_obj_set_style_pad_hor(sum_card, 14, 0);
    lv_obj_set_layout(sum_card, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(sum_card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(sum_card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(sum_card, 12, 0);

    lv_obj_t *sbadge = m3_create_clean_obj(sum_card);
    lv_obj_set_size(sbadge, 46, 46);
    lv_obj_set_style_radius(sbadge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(sbadge, th->surface, 0);
    lv_obj_set_style_bg_opa(sbadge, LV_OPA_COVER, 0);

    lv_obj_t *sic = lv_label_create(sbadge);
    lv_label_set_text(sic, M3_ICON_GRAPHIC_EQ);
    lv_obj_set_style_text_font(sic, &font_icon_22, 0);
    lv_obj_set_style_text_color(sic, th->primary, 0);
    lv_obj_center(sic);

    lv_obj_t *stxt = m3_create_clean_obj(sum_card);
    lv_obj_set_size(stxt, 200, 50);
    lv_obj_set_layout(stxt, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(stxt, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(stxt, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(stxt, 3, 0);

    char sum_title[48], sum_sub[64];
    snprintf(sum_title, sizeof(sum_title), "共 %d 条录音", rec_cnt);
    snprintf(sum_sub, sizeof(sum_sub), "可用 %.1f GB · 共 %.1f GB", free_gb, total_gb);

    lv_obj_t *stl = lv_label_create(stxt);
    lv_label_set_text(stl, sum_title);
    lv_obj_set_style_text_font(stl, &font_cjk_16, 0);
    lv_obj_set_style_text_color(stl, th->on_surface, 0);

    lv_obj_t *ssl = lv_label_create(stxt);
    lv_label_set_text(ssl, sum_sub);
    lv_obj_set_style_text_font(ssl, &font_cjk_14, 0);
    lv_obj_set_style_text_color(ssl, th->primary, 0);

    /* Slot 2: Dual Expressive Quick Action Tiles (138x96 each) */
    st->rec_tile = m3_create_clean_obj(scr);
    lv_obj_set_size(st->rec_tile, 138, 96);
    lv_obj_set_pos(st->rec_tile, 16, 126);
    lv_obj_set_style_radius(st->rec_tile, 26, 0);
    lv_obj_set_style_bg_opa(st->rec_tile, LV_OPA_COVER, 0);
    lv_obj_set_layout(st->rec_tile, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(st->rec_tile, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(st->rec_tile, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(st->rec_tile, 8, 0);
    lv_obj_add_flag(st->rec_tile, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(st->rec_tile, th->on_surface, LV_OPA_30);
    lv_obj_add_event_cb(st->rec_tile, shortcuts_rec_cb, LV_EVENT_CLICKED, st);

    st->rec_ic = lv_label_create(st->rec_tile);
    lv_obj_set_style_text_font(st->rec_ic, &font_icon_28, 0);

    st->rec_lbl = lv_label_create(st->rec_tile);
    lv_obj_set_style_text_font(st->rec_lbl, &font_cjk_15, 0);

    st->pres_tile = m3_create_clean_obj(scr);
    lv_obj_set_size(st->pres_tile, 138, 96);
    lv_obj_set_pos(st->pres_tile, 166, 126);
    lv_obj_set_style_radius(st->pres_tile, 26, 0);
    lv_obj_set_style_bg_opa(st->pres_tile, LV_OPA_COVER, 0);
    lv_obj_set_layout(st->pres_tile, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(st->pres_tile, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(st->pres_tile, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(st->pres_tile, 8, 0);
    lv_obj_add_flag(st->pres_tile, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(st->pres_tile, th->primary, LV_OPA_30);
    lv_obj_add_event_cb(st->pres_tile, shortcuts_pres_cb, LV_EVENT_CLICKED, st);

    st->pres_ic = lv_label_create(st->pres_tile);
    lv_label_set_text(st->pres_ic, M3_ICON_PRESENTER);
    lv_obj_set_style_text_font(st->pres_ic, &font_icon_28, 0);

    st->pres_lbl = lv_label_create(st->pres_tile);
    lv_obj_set_style_text_font(st->pres_lbl, &font_cjk_15, 0);

    shortcuts_refresh(st);

    /* Slot 3: Glanceable Storage Bar Pill */
    lv_obj_t *bar_card = m3_create_card(scr, 288, 52, 24);
    lv_obj_set_pos(bar_card, 16, 232);
    lv_obj_set_style_pad_hor(bar_card, 14, 0);
    lv_obj_set_style_pad_ver(bar_card, 8, 0);
    lv_obj_set_layout(bar_card, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(bar_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(bar_card, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *top_r = m3_create_clean_obj(bar_card);
    lv_obj_set_size(top_r, 260, 18);
    lv_obj_set_layout(top_r, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(top_r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top_r, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *s_k = lv_label_create(top_r);
    lv_label_set_text(s_k, "存储空间");
    lv_obj_set_style_text_font(s_k, &font_cjk_14, 0);
    lv_obj_set_style_text_color(s_k, th->on_surface_variant, 0);

    char pct_s[24];
    snprintf(pct_s, sizeof(pct_s), "已用 %d%%", used_pct);
    lv_obj_t *s_v = lv_label_create(top_r);
    lv_label_set_text(s_v, pct_s);
    lv_obj_set_style_text_font(s_v, &font_cjk_14, 0);
    lv_obj_set_style_text_color(s_v, th->on_surface, 0);

    lv_obj_t *track = m3_create_clean_obj(bar_card);
    lv_obj_set_size(track, 260, 8);
    lv_obj_set_style_radius(track, 4, 0);
    lv_obj_set_style_bg_color(track, th->surface_high, 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);

    lv_obj_t *fill = m3_create_clean_obj(track);
    lv_obj_set_size(fill, (260 * used_pct) / 100, 8);
    lv_obj_set_style_radius(fill, 4, 0);
    lv_obj_set_style_bg_color(fill, th->primary, 0);
    lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);

    add_pager_dots(scr, 2);
    return scr;
}
