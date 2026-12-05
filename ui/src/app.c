#include "app.h"
#include "font_cjk.h"
#include "hw_hal.h"
#include "m3_theme.h"
#include <linux/input.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

typedef enum {
    RGB_MODE_AUTO = 0,
    RGB_MODE_NOISE_AMBER = 1,
    RGB_MODE_CHARGE_BREATHE = 2,
    RGB_MODE_WIFI_FLASH = 3,
    RGB_MODE_OCEAN = 4,
    RGB_MODE_OFF = 5,
    RGB_MODE_CUSTOM = 6
} rgb_mode_t;

/* Navigation & Chrome */
static lv_obj_t *tileview, *tiles[4], *page_dots[4];
static lv_obj_t *status_left, *status_bt, *status_wifi, *status_batt_pill, *status_battery;

/* Tile 0: Watch Face & Expressive Recorder */
static lv_obj_t *hero_clock, *hero_date, *hero_temp_usb, *hero_tele_label, *hero_tele_pill;
static lv_obj_t *rec_idle_btn, *rec_wav_lbl, *rec_active_card, *rec_state_dot, *rec_state_lbl;
static lv_obj_t *rec_timer_lbl, *rec_vu_bar, *rec_peak_lbl, *rec_pause_btn, *rec_pause_lbl;
static lv_obj_t *dsp_pill, *dsp_icon_badge, *dsp_label;

/* Tile 1: Wear OS Control Center */
static lv_obj_t *cc_tiles[6], *cc_icons[6], *cc_sub[6], *cc_rgb_dot;
static lv_obj_t *cc_bright_slider, *cc_bright_val, *cc_bright_icon;
static lv_obj_t *cc_vol_slider, *cc_vol_val, *cc_vol_icon;

/* Tile 2: Hardware & Audio Lab */
static lv_obj_t *lab_peak_val, *lab_audio_status, *lab_vu_bar, *lab_alsa_short;
static lv_obj_t *key_badges[6], *key_event_lbl;
static lv_obj_t *wifi_list_lbl, *rgb_sliders[3];
static lv_obj_t *touch_lbl, *touch_zone, *trail[20];
static lv_obj_t *alsa_tree_lbl;

/* Tile 3: Watch Settings & System */
static lv_obj_t *set_batt_title, *set_batt_sub;
static lv_obj_t *set_net_sub, *set_usb_sub, *set_sys_title, *set_sys_sub;
static lv_obj_t *set_store_sub, *set_timeout_val;
static lv_obj_t *set_autosleep_pill, *set_autosleep_lbl;

/* Global Overlays */
static lv_obj_t *vol_overlay, *vol_ov_icon, *vol_ov_bar, *vol_ov_val;
static lv_obj_t *power_backdrop, *power_card;
static lv_obj_t *pwr_icon_badges[4];
static lv_obj_t *toast, *toast_label;

/* State */
static int active_page = 0;
static rgb_mode_t rgb_mode = RGB_MODE_AUTO;
static int rgb_custom[3] = { 0, 140, 220 };
static int last_rgb_sent[3] = { -1, -1, -1 };
static int last_rec_led_sent = -1;
static bool rec_led_breathe = false; /* false = 常亮, true = 呼吸 */
static bool haptics_enabled = true;
static bool auto_suspend_enabled = true;
static int timeout_seconds = 120;
static bool preview_mode, refreshing, display_paused, power_modal_open;
static bool last_rec_active = false;
static bool vol_overlay_visible = false;
static bool toast_visible = false;
static bool key_held[6], power_long_fired;
static unsigned trail_index;
static uint32_t last_activity, sleep_since_ms, last_wake_seen;
static uint32_t power_down_time, key_flash_until[6];
static uint32_t toast_until, vol_overlay_until;
static uint32_t last_second, last_fast, last_stats;
static char previous_notice[160];

static const unsigned key_codes[6] = {
    KEY_VOLUMEUP, KEY_VOLUMEDOWN, KEY_PLAY, KEY_MODE, KEY_MICMUTE, KEY_POWER
};
static const char *key_names[6] = { "音量+", "音量-", "录音", "标记", "停止", "电源" };
static const char *rgb_mode_names[7] = {
    "自动", "声控", "充电", "网络", "海蓝", "关闭", "自定义"
};
static const uint32_t rgb_mode_dots[7] = {
    0xC8F560, 0xFFC857, 0x45E59A, 0x35DC78, 0x38B6FF, 0x626A82, 0xD7B2FF
};
static const char *mic_mode_labels[4] = {
    "人声降噪 · 8麦",
    "顶部双指向 · AC107",
    "360° 全向 · 6麦",
    "Hi-Res · 96kHz 24bit"
};
static const char *week_zh[7] = { "日", "一", "二", "三", "四", "五", "六" };

/* --- Material 3 Expressive Animation Helpers --- */
static void anim_set_bg_opa(void *obj, int32_t v)
{
    lv_obj_set_style_bg_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
}

static void anim_set_scale(void *obj, int32_t v)
{
    lv_obj_set_style_transform_scale_x((lv_obj_t *)obj, v, 0);
    lv_obj_set_style_transform_scale_y((lv_obj_t *)obj, v, 0);
}

static void anim_set_x(void *obj, int32_t v) { lv_obj_set_x((lv_obj_t *)obj, v); }
static void anim_set_y(void *obj, int32_t v) { lv_obj_set_y((lv_obj_t *)obj, v); }
static void anim_set_w(void *obj, int32_t v) { lv_obj_set_width((lv_obj_t *)obj, v); }

static void anim_hide_completed(lv_anim_t *a)
{
    lv_obj_add_flag((lv_obj_t *)a->var, LV_OBJ_FLAG_HIDDEN);
}

static void run_anim(lv_obj_t *obj, lv_anim_exec_xcb_t exec, int32_t start, int32_t end,
                     uint32_t dur_ms, lv_anim_path_cb_t path, lv_anim_completed_cb_t done)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_exec_cb(&a, exec);
    lv_anim_set_values(&a, start, end);
    lv_anim_set_duration(&a, dur_ms);
    lv_anim_set_path_cb(&a, path);
    if(done) lv_anim_set_completed_cb(&a, done);
    lv_anim_start(&a);
}

static void activity(void)
{
    last_activity = hw_millis();
    sleep_since_ms = 0;
    if(hw_is_asleep()) hw_screen_sleep(false);
}

static void maybe_haptic(void)
{
    if(haptics_enabled) hw_haptic();
}

static void touch_activity(lv_event_t *event)
{
    (void)event;
    activity();
}

static void show_toast(const char *text)
{
    if(!toast || !toast_label || !text || !text[0]) return;
    lv_label_set_text(toast_label, text);
    lv_anim_delete(toast, anim_set_y);
    lv_obj_remove_flag(toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(toast);
    if(preview_mode) {
        lv_obj_set_y(toast, 264);
    } else if(!toast_visible) {
        lv_obj_set_y(toast, 324);
        run_anim(toast, anim_set_y, 324, 264, 220, lv_anim_path_overshoot, NULL);
    } else {
        run_anim(toast, anim_set_y, lv_obj_get_y(toast), 264, 160, lv_anim_path_overshoot, NULL);
    }
    toast_visible = true;
    toast_until = hw_millis() + 2400;
}

static void hide_toast(void)
{
    if(!toast || !toast_visible) return;
    toast_visible = false;
    lv_anim_delete(toast, anim_set_y);
    if(preview_mode) {
        lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);
    } else {
        run_anim(toast, anim_set_y, lv_obj_get_y(toast), 324, 160, lv_anim_path_ease_in, anim_hide_completed);
    }
}

static void update_page_indicators(int page, bool animate)
{
    active_page = page;
    int total_w = 22 + 6 * 3 + 6 * 3; /* 58px total */
    int cx = (320 - total_w) / 2;
    for(int i = 0; i < 4; i++) {
        bool sel = (i == page);
        int target_w = sel ? 22 : 6;
        int target_x = cx;
        lv_obj_set_style_bg_color(page_dots[i], lv_color_hex(sel ? m3.primary : m3.outline), 0);
        lv_anim_delete(page_dots[i], anim_set_w);
        lv_anim_delete(page_dots[i], anim_set_x);
        if(animate && !preview_mode) {
            run_anim(page_dots[i], anim_set_w, lv_obj_get_width(page_dots[i]), target_w, 220, lv_anim_path_overshoot, NULL);
            run_anim(page_dots[i], anim_set_x, lv_obj_get_x(page_dots[i]), target_x, 220, lv_anim_path_overshoot, NULL);
        } else {
            lv_obj_set_size(page_dots[i], target_w, 4);
            lv_obj_set_pos(page_dots[i], target_x, 4);
        }
        cx += target_w + 6;
    }
}

static void sync_status_left(const hw_snapshot_t *s)
{
    if(!status_left) return;
    lv_obj_set_style_text_color(status_left, lv_color_hex(active_page == 0 ? m3.primary : m3.text), 0);
    if(active_page == 0) {
        if(s && s->rec_state == HW_REC_RECORDING) lv_label_set_text(status_left, LV_SYMBOL_BULLET " 录音中");
        else if(s && s->rec_state == HW_REC_PAUSED) lv_label_set_text(status_left, LV_SYMBOL_PAUSE " 已暂停");
        else lv_label_set_text(status_left, "搜狗 E1");
    } else {
        lv_label_set_text(status_left, lv_label_get_text(hero_clock));
    }
}

void app_select_page(int page)
{
    if(page < 0 || page > 3) return;
    active_page = page;
    if(tileview && tiles[page]) {
        lv_obj_update_layout(tileview);
        lv_tileview_set_tile_by_index(tileview, (uint32_t)page, 0, preview_mode ? LV_ANIM_OFF : LV_ANIM_ON);
    }
    update_page_indicators(page, !preview_mode);
    hw_snapshot_t s;
    hw_snapshot(&s);
    sync_status_left(&s);
}

static void tileview_changed(lv_event_t *event)
{
    (void)event;
    activity();
    lv_obj_t *act = lv_tileview_get_tile_active(tileview);
    for(int i = 0; i < 4; i++) {
        if(tiles[i] == act) {
            update_page_indicators(i, true);
            hw_snapshot_t s;
            hw_snapshot(&s);
            sync_status_left(&s);
            break;
        }
    }
}

void app_show_power_modal(bool visible)
{
    power_modal_open = visible;
    if(!power_backdrop || !power_card) return;

    lv_anim_delete(power_backdrop, anim_set_bg_opa);
    lv_anim_delete(power_card, anim_set_scale);
    lv_anim_delete(power_card, anim_set_y);

    if(preview_mode) {
        if(visible) {
            lv_obj_set_style_bg_opa(power_backdrop, 204, 0);
            anim_set_scale(power_card, 256);
            lv_obj_set_y(power_card, 22);
            lv_obj_remove_flag(power_backdrop, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(power_backdrop);
        } else {
            lv_obj_add_flag(power_backdrop, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }

    if(visible) {
        lv_obj_remove_flag(power_backdrop, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(power_backdrop);
        lv_obj_set_style_bg_opa(power_backdrop, 0, 0);
        anim_set_scale(power_card, 216);
        lv_obj_set_y(power_card, 46);

        run_anim(power_backdrop, anim_set_bg_opa, 0, 204, 180, lv_anim_path_ease_out, NULL);
        run_anim(power_card, anim_set_scale, 216, 256, 260, lv_anim_path_overshoot, NULL);
        run_anim(power_card, anim_set_y, 46, 22, 260, lv_anim_path_overshoot, NULL);
    } else if(!lv_obj_has_flag(power_backdrop, LV_OBJ_FLAG_HIDDEN)) {
        run_anim(power_card, anim_set_scale, 256, 220, 160, lv_anim_path_ease_in, NULL);
        run_anim(power_backdrop, anim_set_bg_opa, 204, 0, 160, lv_anim_path_ease_in, anim_hide_completed);
    }
}

void app_show_volume_overlay(int percent)
{
    if(!vol_overlay) return;
    lv_bar_set_value(vol_ov_bar, percent, preview_mode ? LV_ANIM_OFF : LV_ANIM_ON);
    lv_label_set_text_fmt(vol_ov_val, "%d%%", percent);
    lv_label_set_text(vol_ov_icon, percent == 0 ? LV_SYMBOL_MUTE " 音量" : LV_SYMBOL_VOLUME_MAX " 音量");
    lv_anim_delete(vol_overlay, anim_set_y);
    lv_obj_remove_flag(vol_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(vol_overlay);
    if(preview_mode) {
        lv_obj_set_y(vol_overlay, 36);
    } else if(!vol_overlay_visible) {
        lv_obj_set_y(vol_overlay, -46);
        run_anim(vol_overlay, anim_set_y, -46, 36, 220, lv_anim_path_overshoot, NULL);
    } else {
        run_anim(vol_overlay, anim_set_y, lv_obj_get_y(vol_overlay), 36, 150, lv_anim_path_overshoot, NULL);
    }
    vol_overlay_visible = true;
    vol_overlay_until = hw_millis() + 1600;
}

static void hide_volume_overlay(void)
{
    if(!vol_overlay || !vol_overlay_visible) return;
    vol_overlay_visible = false;
    lv_anim_delete(vol_overlay, anim_set_y);
    if(preview_mode) {
        lv_obj_add_flag(vol_overlay, LV_OBJ_FLAG_HIDDEN);
    } else {
        run_anim(vol_overlay, anim_set_y, lv_obj_get_y(vol_overlay), -48, 160, lv_anim_path_ease_in, anim_hide_completed);
    }
}

static void sync_autosleep_ui(void)
{
    if(!set_autosleep_pill || !set_autosleep_lbl) return;
    lv_obj_set_style_bg_color(set_autosleep_pill, lv_color_hex(auto_suspend_enabled ? m3.primary_container : m3.high), 0);
    lv_obj_set_style_text_color(set_autosleep_lbl, lv_color_hex(auto_suspend_enabled ? m3.on_primary_container : m3.muted), 0);
    lv_label_set_text(set_autosleep_lbl, auto_suspend_enabled ? "已开启" : "已关闭");
}

static void refresh_dynamic_colors(void)
{
    hw_snapshot_t s;
    hw_snapshot(&s);
    bool show_bolt = s.charging || s.usb_online || s.ac_online;

    sync_status_left(&s);
    lv_obj_set_style_text_color(status_bt, lv_color_hex(m3.secondary), 0);
    lv_obj_set_style_text_color(status_wifi, lv_color_hex(m3.secondary), 0);
    lv_obj_set_style_bg_color(status_batt_pill, lv_color_hex(show_bolt ? m3.primary_container : m3.high), 0);
    lv_obj_set_style_text_color(status_battery, lv_color_hex(show_bolt ? m3.on_primary_container : m3.text), 0);

    lv_obj_set_style_text_color(hero_clock, lv_color_hex(m3.text), 0);
    lv_obj_set_style_text_color(hero_date, lv_color_hex(m3.primary), 0);
    lv_obj_set_style_text_color(hero_temp_usb, lv_color_hex(m3.text), 0);
    lv_obj_set_style_border_color(hero_tele_pill, lv_color_hex(m3.outline), 0);
    lv_obj_set_style_text_color(hero_tele_label, lv_color_hex(m3.secondary), 0);

    lv_obj_set_style_bg_color(dsp_icon_badge, lv_color_hex(m3.tertiary), 0);
    lv_obj_set_style_text_color(dsp_icon_badge, lv_color_hex(m3_theme_is_light() ? 0xFFFFFF : 0x1E0D36), 0);

    lv_obj_set_style_text_color(cc_bright_val, lv_color_hex(m3.text), 0);
    lv_obj_set_style_text_color(cc_bright_icon, lv_color_hex(m3.primary), 0);
    lv_obj_set_style_text_color(cc_vol_val, lv_color_hex(m3.text), 0);
    lv_obj_set_style_text_color(cc_vol_icon, lv_color_hex(m3.primary), 0);

    lv_obj_set_style_text_color(lab_peak_val, lv_color_hex(m3.primary), 0);
    lv_obj_set_style_bg_color(touch_zone, lv_color_hex(m3.high), 0);
    lv_obj_set_style_border_color(touch_zone, lv_color_hex(m3.outline), 0);
    for(int i = 0; i < 20; i++) lv_obj_set_style_bg_color(trail[i], lv_color_hex(m3.primary), 0);

    lv_obj_set_style_bg_color(vol_overlay, lv_color_hex(m3.surface), 0);
    lv_obj_set_style_border_color(vol_overlay, lv_color_hex(m3.primary), 0);
    lv_obj_set_style_text_color(vol_ov_icon, lv_color_hex(m3.primary), 0);
    lv_obj_set_style_text_color(vol_ov_val, lv_color_hex(m3.text), 0);

    lv_obj_set_style_border_color(power_card, lv_color_hex(m3.outline), 0);
    if(pwr_icon_badges[0]) {
        lv_obj_set_style_bg_color(pwr_icon_badges[0], lv_color_hex(m3.secondary), 0);
        lv_obj_set_style_text_color(pwr_icon_badges[0], lv_color_hex(m3_theme_is_light() ? 0xFFFFFF : 0x06202C), 0);
        lv_obj_set_style_bg_color(pwr_icon_badges[1], lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_bg_opa(pwr_icon_badges[1], LV_OPA_20, 0);
        lv_obj_set_style_text_color(pwr_icon_badges[1], lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_bg_color(pwr_icon_badges[2], lv_color_hex(m3.primary), 0);
        lv_obj_set_style_text_color(pwr_icon_badges[2], lv_color_hex(m3.on_primary), 0);
        lv_obj_set_style_bg_color(pwr_icon_badges[3], lv_color_hex(m3.tertiary), 0);
        lv_obj_set_style_text_color(pwr_icon_badges[3], lv_color_hex(m3_theme_is_light() ? 0xFFFFFF : 0x1E0D36), 0);
    }

    lv_obj_set_style_bg_color(toast, lv_color_hex(m3.surface), 0);
    lv_obj_set_style_border_color(toast, lv_color_hex(m3.primary), 0);

    sync_autosleep_ui();
    update_page_indicators(active_page, false);
}

static void sync_cc_tiles(const hw_snapshot_t *s)
{
    /* Tile 0: Wi-Fi */
    lv_label_set_text(cc_sub[0], s->wifi ? "已连接" : (s->wifi_enabled ? "已开启" : "已关闭"));
    lv_obj_set_style_bg_color(cc_tiles[0], lv_color_hex(s->wifi_enabled ? m3.secondary_container : m3.surface), 0);
    lv_obj_set_style_bg_color(cc_icons[0], lv_color_hex(s->wifi_enabled ? m3.secondary : m3.high), 0);
    lv_obj_set_style_text_color(cc_icons[0], lv_color_hex(s->wifi_enabled ? (m3_theme_is_light() ? 0xFFFFFF : 0x06202C) : m3.muted), 0);

    /* Tile 1: 蓝牙 */
    lv_label_set_text(cc_sub[1], s->bt_enabled ? "已就绪" : "已关闭");
    lv_obj_set_style_bg_color(cc_tiles[1], lv_color_hex(s->bt_enabled ? m3.secondary_container : m3.surface), 0);
    lv_obj_set_style_bg_color(cc_icons[1], lv_color_hex(s->bt_enabled ? m3.secondary : m3.high), 0);
    lv_obj_set_style_text_color(cc_icons[1], lv_color_hex(s->bt_enabled ? (m3_theme_is_light() ? 0xFFFFFF : 0x06202C) : m3.muted), 0);

    /* Tile 2: 顶部灯效 */
    bool rgb_on = (rgb_mode != RGB_MODE_OFF);
    lv_label_set_text(cc_sub[2], rgb_mode_names[rgb_mode]);
    lv_obj_set_style_bg_color(cc_tiles[2], lv_color_hex(rgb_on ? m3.tertiary_container : m3.surface), 0);
    lv_obj_set_style_bg_color(cc_icons[2], lv_color_hex(rgb_on ? m3.tertiary : m3.high), 0);
    lv_obj_set_style_text_color(cc_icons[2], lv_color_hex(rgb_on ? (m3_theme_is_light() ? 0xFFFFFF : 0x1E0D36) : m3.muted), 0);
    lv_obj_set_style_bg_color(cc_rgb_dot, lv_color_hex(rgb_mode_dots[rgb_mode]), 0);

    /* Tile 3: 录音灯 */
    lv_label_set_text(cc_sub[3], rec_led_breathe ? "呼吸" : "常亮");
    lv_obj_set_style_bg_color(cc_tiles[3], lv_color_hex(m3.coral_container), 0);
    lv_obj_set_style_bg_color(cc_icons[3], lv_color_hex(m3.coral), 0);
    lv_obj_set_style_text_color(cc_icons[3], lv_color_hex(m3.on_coral), 0);

    /* Tile 4: 震动反馈 */
    lv_label_set_text(cc_sub[4], haptics_enabled ? "已开启" : "已关闭");
    lv_obj_set_style_bg_color(cc_tiles[4], lv_color_hex(haptics_enabled ? m3.primary_container : m3.surface), 0);
    lv_obj_set_style_bg_color(cc_icons[4], lv_color_hex(haptics_enabled ? m3.primary : m3.high), 0);
    lv_obj_set_style_text_color(cc_icons[4], lv_color_hex(haptics_enabled ? m3.on_primary : m3.muted), 0);

    /* Tile 5: 界面主题 */
    lv_label_set_text(cc_sub[5], m3_theme_is_light() ? "浅色" : "深色");
    lv_obj_set_style_bg_color(cc_tiles[5], lv_color_hex(m3.surface), 0);
    lv_obj_set_style_bg_color(cc_icons[5], lv_color_hex(m3.high), 0);
    lv_obj_set_style_text_color(cc_icons[5], lv_color_hex(m3.text), 0);
}

void app_set_light(bool light)
{
    m3_theme_set_light(light);
    refresh_dynamic_colors();
    hw_snapshot_t s;
    hw_snapshot(&s);
    sync_cc_tiles(&s);
}

/* --- Callbacks --- */
static void jump_click(lv_event_t *event)
{
    activity();
    maybe_haptic();
    app_select_page((int)(intptr_t)lv_event_get_user_data(event));
}

static void rec_start_click(lv_event_t *event)
{
    (void)event;
    activity();
    maybe_haptic();
    hw_rec_start();
}

static void rec_pause_click(lv_event_t *event)
{
    (void)event;
    activity();
    maybe_haptic();
    hw_snapshot_t s;
    hw_snapshot(&s);
    if(s.rec_state == HW_REC_RECORDING) hw_rec_pause();
    else if(s.rec_state == HW_REC_PAUSED) hw_rec_resume();
}

static void rec_stop_click(lv_event_t *event)
{
    (void)event;
    activity();
    maybe_haptic();
    hw_rec_stop();
}

static void cycle_mic_mode(void)
{
    hw_snapshot_t s;
    hw_snapshot(&s);
    hw_mic_mode_t next = (hw_mic_mode_t)((s.mic_mode + 1) % 4);
    hw_rec_set_mic_mode(next);
    lv_label_set_text(dsp_label, mic_mode_labels[next]);
    if(rec_wav_lbl) lv_label_set_text(rec_wav_lbl, next == HW_MIC_HIRES ? "96k" : "WAV");
    show_toast(mic_mode_labels[next]);
}

static void dsp_cycle_click(lv_event_t *event)
{
    (void)event;
    activity();
    maybe_haptic();
    cycle_mic_mode();
}

static void cc_tile_click(lv_event_t *event)
{
    activity();
    int idx = (int)(intptr_t)lv_event_get_user_data(event);
    hw_snapshot_t s;
    hw_snapshot(&s);

    if(idx == 0) {
        maybe_haptic();
        hw_wifi_set_enabled(!s.wifi_enabled);
    } else if(idx == 1) {
        maybe_haptic();
        hw_bt_set_enabled(!s.bt_enabled);
    } else if(idx == 2) {
        maybe_haptic();
        rgb_mode = (rgb_mode_t)((rgb_mode + 1) % 6); /* 自动..关闭 */
        if(rgb_mode == RGB_MODE_OFF) hw_set_rgb(0, 0, 0);
        char msg[48];
        snprintf(msg, sizeof(msg), "顶部灯效：%s", rgb_mode_names[rgb_mode]);
        show_toast(msg);
    } else if(idx == 3) {
        maybe_haptic();
        rec_led_breathe = !rec_led_breathe;
        show_toast(rec_led_breathe ? "录音灯：呼吸模式" : "录音灯：常亮模式");
    } else if(idx == 4) {
        haptics_enabled = !haptics_enabled;
        if(haptics_enabled) hw_haptic();
        show_toast(haptics_enabled ? "已开启震动反馈" : "已关闭震动反馈");
    } else if(idx == 5) {
        maybe_haptic();
        app_set_light(!m3_theme_is_light());
    }
    hw_snapshot(&s);
    sync_cc_tiles(&s);
}

static void brightness_change(lv_event_t *event)
{
    if(refreshing) return;
    activity();
    int val = lv_slider_get_value(lv_event_get_target_obj(event));
    hw_set_brightness(val);
    lv_label_set_text_fmt(cc_bright_val, "%d%%", val);
}

static void volume_change(lv_event_t *event)
{
    if(refreshing) return;
    activity();
    int val = lv_slider_get_value(lv_event_get_target_obj(event));
    lv_label_set_text_fmt(cc_vol_val, "%d%%", val);
    hw_volume_set(val);
}

static void beep_click(lv_event_t *event)
{
    (void)event;
    activity();
    maybe_haptic();
    hw_audio_beep();
    show_toast("正在播放 48kHz 测试音...");
}

static void rec_play_click(lv_event_t *event)
{
    (void)event;
    activity();
    maybe_haptic();
    hw_audio_rec_play();
    show_toast("正在进行 3 秒录放自检...");
}

static void audio_refresh_click(lv_event_t *event)
{
    (void)event;
    activity();
    hw_audio_list();
    show_toast("正在刷新 ALSA 声卡列表...");
}

static void wifi_scan_click(lv_event_t *event)
{
    (void)event;
    activity();
    maybe_haptic();
    hw_wifi_scan();
}

static void rgb_swatch_click(lv_event_t *event)
{
    activity();
    maybe_haptic();
    rgb_mode = (rgb_mode_t)(intptr_t)lv_event_get_user_data(event);
    if(rgb_mode == RGB_MODE_OFF) hw_set_rgb(0, 0, 0);
    hw_snapshot_t s;
    hw_snapshot(&s);
    sync_cc_tiles(&s);
    char msg[48];
    snprintf(msg, sizeof(msg), "AW2015 灯效：%s", rgb_mode_names[rgb_mode]);
    show_toast(msg);
}

static void rgb_slider_change(lv_event_t *event)
{
    if(refreshing) return;
    activity();
    int ch = (int)(intptr_t)lv_event_get_user_data(event);
    rgb_custom[ch] = lv_slider_get_value(lv_event_get_target_obj(event));
    rgb_mode = RGB_MODE_CUSTOM;
    hw_set_rgb(rgb_custom[0], rgb_custom[1], rgb_custom[2]);
    hw_snapshot_t s;
    hw_snapshot(&s);
    sync_cc_tiles(&s);
}

static void haptic_test_click(lv_event_t *event)
{
    (void)event;
    activity();
    show_toast(hw_haptic() ? "震动反馈：70ms 脉冲" : "震动马达不可用");
}

static void touch_test(lv_event_t *event)
{
    lv_indev_t *indev = lv_indev_active();
    if(!indev) return;
    activity();
    lv_point_t pt;
    lv_indev_get_point(indev, &pt);
    lv_area_t b;
    lv_obj_get_coords(touch_zone, &b);
    int x = pt.x - b.x1, y = pt.y - b.y1;
    lv_label_set_text_fmt(touch_lbl, "(%d, %d)", pt.x, pt.y);
    if(lv_event_get_code(event) == LV_EVENT_PRESSED) {
        for(int i = 0; i < 20; i++) lv_obj_add_flag(trail[i], LV_OBJ_FLAG_HIDDEN);
        trail_index = 0;
    }
    if(x < 4 || y < 4 || x >= 260 || y >= 88) return;
    lv_obj_t *dot = trail[trail_index++ % 20];
    lv_obj_set_pos(dot, x - 4, y - 4);
    lv_obj_remove_flag(dot, LV_OBJ_FLAG_HIDDEN);
}

static void timeout_change(lv_event_t *event)
{
    activity();
    timeout_seconds = lv_slider_get_value(lv_event_get_target_obj(event)) * 30;
    if(timeout_seconds) lv_label_set_text_fmt(set_timeout_val, "%d 秒", timeout_seconds);
    else lv_label_set_text(set_timeout_val, "永不");
}

static void autosleep_toggle_click(lv_event_t *event)
{
    (void)event;
    activity();
    maybe_haptic();
    auto_suspend_enabled = !auto_suspend_enabled;
    sync_autosleep_ui();
    show_toast(auto_suspend_enabled ? "已开启自动深度休眠" : "已关闭自动深度休眠");
}

static void open_power_modal_click(lv_event_t *event)
{
    (void)event;
    activity();
    maybe_haptic();
    app_show_power_modal(true);
}

static void power_modal_action_click(lv_event_t *event)
{
    activity();
    maybe_haptic();
    int action = (int)(intptr_t)lv_event_get_user_data(event);
    app_show_power_modal(false);
    if(action < 0) return; /* 取消 */
    hw_power_action(action);
    const char *msg = action == 3 ? "正在进入深度休眠..."
                    : action == 2 ? "正在关机..."
                    : action == 1 ? "正在重启到 Loader 模式..."
                    : "正在重启...";
    show_toast(preview_mode ? "预览模式：已模拟电源操作" : msg);
}

/* Helper: Compact expressive Return pill on sub-tiles */
static void add_back_pill(lv_obj_t *tile)
{
    lv_obj_t *back = m3_button(tile, LV_SYMBOL_LEFT " 返回", 238, 1, 68, 22, M3_PILL, &font_cjk_12,
                               jump_click, (void *)(intptr_t)0);
    lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, 0);
}

/* --- Tile 0: 手表主盘 & 录音 --- */
static void build_tile_home(lv_obj_t *tile)
{
    /* Expressive Hero Clock (giant crisp Montserrat 48 numerals) */
    hero_clock = m3_label(tile, "14:08", 14, 4, 152, &lv_font_montserrat_48, false);

    /* Right Expressive Date & Telemetry Squircle */
    lv_obj_t *date_box = m3_box(tile, 172, 6, 134, 54, M3_CARD);
    lv_obj_set_style_radius(date_box, 20, 0);
    hero_date = m3_label(date_box, "12月03日 周四", 10, 8, 114, &font_cjk_12, false);
    hero_temp_usb = m3_label(date_box, "38.2°C · USB", 10, 27, 114, &font_cjk_14, false);

    /* Compact Telemetry Stadium Pill */
    hero_tele_pill = m3_box(tile, 14, 66, 292, 26, M3_CARD);
    lv_obj_set_style_radius(hero_tele_pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(hero_tele_pill, 1, 0);
    hero_tele_label = m3_label(hero_tele_pill, LV_SYMBOL_CHARGE " 100% · 4.35V · +216mA · USB", 6, 5, 280, &font_cjk_12, false);
    lv_obj_set_style_text_align(hero_tele_label, LV_TEXT_ALIGN_CENTER, 0);

    /* Giant Expressive Coral REC Stadium Button (Idle state) */
    rec_idle_btn = m3_button(tile, NULL, 14, 98, 292, 84, M3_CORAL_FILLED, NULL, rec_start_click, NULL);
    lv_obj_t *rec_badge = lv_obj_create(rec_idle_btn);
    lv_obj_remove_style_all(rec_badge);
    lv_obj_set_pos(rec_badge, 14, 14);
    lv_obj_set_size(rec_badge, 56, 56);
    lv_obj_set_style_radius(rec_badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(rec_badge, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(rec_badge, LV_OPA_20, 0);
    lv_obj_set_style_border_width(rec_badge, 3, 0);
    lv_obj_set_style_border_color(rec_badge, lv_color_hex(0xFFFFFF), 0);
    lv_obj_remove_flag(rec_badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *rec_dot = lv_obj_create(rec_badge);
    lv_obj_remove_style_all(rec_dot);
    lv_obj_set_size(rec_dot, 22, 22);
    lv_obj_set_style_radius(rec_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(rec_dot, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(rec_dot, LV_OPA_COVER, 0);
    lv_obj_remove_flag(rec_dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(rec_dot);

    lv_obj_t *rec_t1 = lv_label_create(rec_idle_btn);
    lv_obj_set_style_text_font(rec_t1, &font_cjk_20, 0);
    lv_obj_set_style_text_color(rec_t1, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_pos(rec_t1, 82, 16);
    lv_label_set_text(rec_t1, "开始录音");

    lv_obj_t *rec_t2 = lv_label_create(rec_idle_btn);
    lv_obj_set_style_text_font(rec_t2, &font_cjk_12, 0);
    lv_obj_set_style_text_color(rec_t2, lv_color_hex(0xFFE3E0), 0);
    lv_obj_set_pos(rec_t2, 82, 47);
    lv_label_set_text(rec_t2, "轻触或按录音键");

    lv_obj_t *rec_pill_tag = lv_obj_create(rec_idle_btn);
    lv_obj_remove_style_all(rec_pill_tag);
    lv_obj_set_pos(rec_pill_tag, 232, 29);
    lv_obj_set_size(rec_pill_tag, 46, 26);
    lv_obj_set_style_radius(rec_pill_tag, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(rec_pill_tag, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(rec_pill_tag, LV_OPA_20, 0);
    lv_obj_remove_flag(rec_pill_tag, LV_OBJ_FLAG_CLICKABLE);
    rec_wav_lbl = lv_label_create(rec_pill_tag);
    lv_obj_set_style_text_font(rec_wav_lbl, &font_cjk_12, 0);
    lv_obj_set_style_text_color(rec_wav_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(rec_wav_lbl, "WAV");
    lv_obj_center(rec_wav_lbl);

    /* Active Recording Card (Hidden when idle) */
    rec_active_card = m3_box(tile, 14, 98, 292, 84, M3_CORAL_TONAL);
    lv_obj_set_style_border_width(rec_active_card, 2, 0);
    lv_obj_set_style_border_color(rec_active_card, lv_color_hex(m3.coral), 0);
    lv_obj_set_style_transform_pivot_x(rec_active_card, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(rec_active_card, LV_PCT(50), 0);
    lv_obj_add_flag(rec_active_card, LV_OBJ_FLAG_HIDDEN);

    rec_state_dot = lv_obj_create(rec_active_card);
    lv_obj_remove_style_all(rec_state_dot);
    lv_obj_set_pos(rec_state_dot, 12, 16);
    lv_obj_set_size(rec_state_dot, 10, 10);
    lv_obj_set_style_radius(rec_state_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(rec_state_dot, lv_color_hex(m3.coral), 0);
    lv_obj_set_style_bg_opa(rec_state_dot, LV_OPA_COVER, 0);

    rec_state_lbl = m3_label(rec_active_card, "录音中", 26, 12, 54, &font_cjk_14, false);
    rec_timer_lbl = m3_label(rec_active_card, "00:00", 84, 9, 80, &lv_font_montserrat_20, false);
    rec_vu_bar = m3_bar(rec_active_card, 168, 16, 76, 10, 0, 100, 50);
    rec_peak_lbl = m3_label(rec_active_card, "50%", 248, 13, 36, &font_cjk_12, false);

    rec_pause_btn = m3_button(rec_active_card, LV_SYMBOL_PAUSE " 暂停", 12, 46, 130, 30, M3_HIGH, &font_cjk_12, rec_pause_click, NULL);
    rec_pause_lbl = lv_obj_get_child(rec_pause_btn, 0);
    m3_button(rec_active_card, LV_SYMBOL_STOP " 停止", 150, 46, 130, 30, M3_CORAL_FILLED, &font_cjk_12, rec_stop_click, NULL);

    /* Expressive 4-Mode Mic DSP Pill */
    dsp_pill = m3_button(tile, NULL, 14, 190, 292, 42, M3_TONAL_TERT, NULL, dsp_cycle_click, NULL);
    lv_obj_set_style_radius(dsp_pill, LV_RADIUS_CIRCLE, 0);
    m3_make_expressive(dsp_pill, true);
    dsp_icon_badge = lv_obj_create(dsp_pill);
    lv_obj_remove_style_all(dsp_icon_badge);
    lv_obj_set_pos(dsp_icon_badge, 8, 8);
    lv_obj_set_size(dsp_icon_badge, 26, 26);
    lv_obj_set_style_radius(dsp_icon_badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(dsp_icon_badge, LV_OPA_COVER, 0);
    lv_obj_remove_flag(dsp_icon_badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *dic = lv_label_create(dsp_icon_badge);
    lv_obj_set_style_text_font(dic, &lv_font_montserrat_12, 0);
    lv_label_set_text(dic, LV_SYMBOL_AUDIO);
    lv_obj_center(dic);

    dsp_label = lv_label_create(dsp_pill);
    lv_obj_set_style_text_font(dsp_label, &font_cjk_14, 0);
    lv_obj_set_pos(dsp_label, 42, 11);
    lv_label_set_text(dsp_label, mic_mode_labels[0]);

    lv_obj_t *dsp_cyc = lv_label_create(dsp_pill);
    lv_obj_set_style_text_font(dsp_cyc, &lv_font_montserrat_12, 0);
    lv_obj_set_pos(dsp_cyc, 266, 14);
    lv_label_set_text(dsp_cyc, LV_SYMBOL_REFRESH);

    /* Quick-Jump Wear OS Bottom Pills */
    lv_obj_t *btn_cc = m3_button(tile, LV_SYMBOL_SETTINGS "  控制中心", 14, 240, 142, 36, M3_TONAL, &font_cjk_14, jump_click, (void *)(intptr_t)1);
    lv_obj_set_style_radius(btn_cc, LV_RADIUS_CIRCLE, 0);
    m3_make_expressive(btn_cc, true);
    lv_obj_t *btn_set = m3_button(tile, LV_SYMBOL_LIST "  系统设置", 164, 240, 142, 36, M3_HIGH, &font_cjk_14, jump_click, (void *)(intptr_t)3);
    lv_obj_set_style_radius(btn_set, LV_RADIUS_CIRCLE, 0);
    m3_make_expressive(btn_set, true);
}

/* --- Tile 1: 控制中心 --- */
static void build_tile_controls(lv_obj_t *tile)
{
    m3_label(tile, "控制中心", 14, 2, 100, &font_cjk_16, false);
    m3_label(tile, "快捷开关", 104, 5, 80, &font_cjk_12, true);
    add_back_pill(tile);

    static const char *icons[6] = {
        LV_SYMBOL_WIFI, LV_SYMBOL_BLUETOOTH,
        LV_SYMBOL_TINT, LV_SYMBOL_VIDEO,
        LV_SYMBOL_BELL, LV_SYMBOL_EYE_OPEN
    };
    static const char *titles[6] = {
        "Wi-Fi", "蓝牙", "顶部灯效", "录音灯", "震动反馈", "界面主题"
    };
    static const char *subs[6] = {
        "已连接", "已就绪", "自动", "常亮", "已开启", "深色"
    };

    for(int i = 0; i < 6; i++) {
        int col = i % 2;
        int row = i / 2;
        int x = 14 + col * 150;
        int y = 28 + row * 55;
        cc_tiles[i] = m3_button(tile, NULL, x, y, 142, 50, M3_CARD, NULL, cc_tile_click, (void *)(intptr_t)i);
        lv_obj_set_style_radius(cc_tiles[i], 22, 0);

        cc_icons[i] = lv_obj_create(cc_tiles[i]);
        lv_obj_remove_style_all(cc_icons[i]);
        lv_obj_set_pos(cc_icons[i], 9, 9);
        lv_obj_set_size(cc_icons[i], 32, 32);
        lv_obj_set_style_radius(cc_icons[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(cc_icons[i], LV_OPA_COVER, 0);
        lv_obj_remove_flag(cc_icons[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *ic = lv_label_create(cc_icons[i]);
        lv_obj_set_style_text_font(ic, &lv_font_montserrat_14, 0);
        lv_label_set_text(ic, icons[i]);
        lv_obj_center(ic);

        m3_label(cc_tiles[i], titles[i], 48, 7, 86, &font_cjk_14, false);
        cc_sub[i] = m3_label(cc_tiles[i], subs[i], 48, 27, 86, &font_cjk_12, true);

        if(i == 2) {
            cc_rgb_dot = lv_obj_create(cc_tiles[i]);
            lv_obj_remove_style_all(cc_rgb_dot);
            lv_obj_set_pos(cc_rgb_dot, 123, 10);
            lv_obj_set_size(cc_rgb_dot, 9, 9);
            lv_obj_set_style_radius(cc_rgb_dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_opa(cc_rgb_dot, LV_OPA_COVER, 0);
            lv_obj_remove_flag(cc_rgb_dot, LV_OBJ_FLAG_CLICKABLE);
        }
    }

    hw_snapshot_t s;
    hw_snapshot(&s);
    char bbuf[12], vbuf[12];
    snprintf(bbuf, sizeof(bbuf), "%d%%", s.brightness);
    snprintf(vbuf, sizeof(vbuf), "%d%%", s.volume < 0 ? 75 : s.volume);

    cc_bright_slider = m3_watch_slider(tile, 14, 196, 292, 38, 1, 100, s.brightness,
                                       LV_SYMBOL_IMAGE "  亮度", bbuf, &cc_bright_val, &cc_bright_icon,
                                       brightness_change, NULL);
    cc_vol_slider = m3_watch_slider(tile, 14, 240, 292, 38, 0, 100, s.volume < 0 ? 75 : s.volume,
                                    LV_SYMBOL_VOLUME_MAX "  音量", vbuf, &cc_vol_val, &cc_vol_icon,
                                    volume_change, NULL);
}

/* --- Tile 2: 硬件与音频实验室 --- */
static void build_tile_lab(lv_obj_t *tile)
{
    m3_label(tile, "硬件与音频实验室", 14, 2, 214, &font_cjk_16, false);
    add_back_pill(tile);

    /* Card 1: 音频自检 */
    lv_obj_t *audio = m3_box(tile, 14, 28, 292, 134, M3_CARD);
    m3_label(audio, LV_SYMBOL_AUDIO "  音频自检", 14, 10, 200, &font_cjk_14, false);
    lab_peak_val = m3_label(audio, "72%", 226, 10, 52, &font_cjk_14, false);
    lv_obj_set_style_text_align(lab_peak_val, LV_TEXT_ALIGN_RIGHT, 0);
    lab_audio_status = m3_label(audio, "自检通过 · 峰值 72%", 14, 30, 264, &font_cjk_12, true);
    lab_vu_bar = m3_bar(audio, 14, 50, 264, 10, 0, 100, 72);
    m3_button(audio, LV_SYMBOL_PLAY " 播放测试音", 14, 68, 128, 36, M3_FILLED, &font_cjk_12, beep_click, NULL);
    m3_button(audio, LV_SYMBOL_LOOP " 录3秒回放", 150, 68, 128, 36, M3_CORAL_FILLED, &font_cjk_12, rec_play_click, NULL);
    lab_alsa_short = m3_label(audio, "内置功放 · 6麦PDM · 2麦AC107", 14, 111, 264, &font_cjk_12, true);

    /* Card 2: 实体按键 (6) */
    lv_obj_t *keys = m3_box(tile, 14, 170, 292, 108, M3_CARD);
    m3_label(keys, "实体按键 (6)", 14, 10, 144, &font_cjk_14, false);
    key_event_lbl = m3_label(keys, "就绪", 160, 12, 118, &font_cjk_12, true);
    lv_obj_set_style_text_align(key_event_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    for(int i = 0; i < 6; i++) {
        key_badges[i] = m3_box(keys, 14 + (i % 3) * 90, 36 + (i / 3) * 34, 84, 28, M3_PILL);
        m3_style(key_badges[i], M3_FILLED, LV_STATE_PRESSED);
        lv_obj_t *lbl = lv_label_create(key_badges[i]);
        lv_obj_set_style_text_font(lbl, &font_cjk_12, 0);
        lv_label_set_text(lbl, key_names[i]);
        lv_obj_center(lbl);
    }

    /* Card 3: Wi-Fi 扫描 */
    lv_obj_t *wifi = m3_box(tile, 14, 286, 292, 148, M3_CARD);
    m3_label(wifi, LV_SYMBOL_WIFI "  Wi-Fi 扫描", 14, 12, 186, &font_cjk_14, false);
    lv_obj_t *scan_btn = m3_button(wifi, "扫描", 208, 8, 70, 28, M3_TONAL_SEC, &font_cjk_12, wifi_scan_click, NULL);
    lv_obj_set_style_radius(scan_btn, LV_RADIUS_CIRCLE, 0);
    m3_make_expressive(scan_btn, true);
    lv_obj_t *wbox = m3_box(wifi, 14, 44, 264, 92, M3_HIGH);
    lv_obj_set_style_radius(wbox, 16, 0);
    lv_obj_set_style_pad_all(wbox, 8, 0);
    wifi_list_lbl = m3_label(wbox, "点击扫描搜索附近 Wi-Fi", 0, 0, 248, &font_cjk_12, false);
    lv_obj_set_height(wifi_list_lbl, 76);
    lv_label_set_long_mode(wifi_list_lbl, LV_LABEL_LONG_CLIP);

    /* Card 4: AW2015 灯效与震动 */
    lv_obj_t *rgb_card = m3_box(tile, 14, 442, 292, 206, M3_CARD);
    m3_label(rgb_card, LV_SYMBOL_TINT "  AW2015 灯效与震动", 14, 10, 264, &font_cjk_14, false);
    static const char *sw_lbls[5] = { "声控", "充电", "网络", "海蓝", "关闭" };
    static const rgb_mode_t sw_modes[5] = {
        RGB_MODE_NOISE_AMBER, RGB_MODE_CHARGE_BREATHE, RGB_MODE_WIFI_FLASH, RGB_MODE_OCEAN, RGB_MODE_OFF
    };
    static const uint32_t sw_cols[5] = { 0xD48B00, 0x168A55, 0x1E9E46, 0x0E7DB8, 0x3C4256 };
    for(int i = 0; i < 5; i++) {
        lv_obj_t *sw = m3_button(rgb_card, sw_lbls[i], 14 + i * 54, 36, 48, 28, M3_PILL, &font_cjk_12,
                                 rgb_swatch_click, (void *)(intptr_t)sw_modes[i]);
        lv_obj_set_style_bg_color(sw, lv_color_hex(sw_cols[i]), 0);
        lv_obj_set_style_text_color(sw, lv_color_hex(0xFFFFFF), 0);
    }
    static const char *ch_lbls[3] = { "红", "绿", "蓝" };
    static const uint32_t ch_cols[3] = { 0xFF6B6B, 0x45E59A, 0x60B8FF };
    for(int i = 0; i < 3; i++) {
        lv_obj_t *cl = m3_label(rgb_card, ch_lbls[i], 16, 74 + i * 28, 20, &font_cjk_12, false);
        lv_obj_set_style_text_color(cl, lv_color_hex(ch_cols[i]), 0);
        rgb_sliders[i] = m3_slider(rgb_card, 42, 76 + i * 28, 232, 0, 255, rgb_custom[i],
                                   rgb_slider_change, (void *)(intptr_t)i);
        lv_obj_set_style_bg_color(rgb_sliders[i], lv_color_hex(ch_cols[i]), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(rgb_sliders[i], lv_color_hex(ch_cols[i]), LV_PART_KNOB);
    }
    m3_button(rgb_card, LV_SYMBOL_BELL "  测试震动反馈", 14, 162, 264, 32, M3_TONAL, &font_cjk_12, haptic_test_click, NULL);

    /* Card 5: 触控画板 */
    lv_obj_t *tcard = m3_box(tile, 14, 656, 292, 148, M3_CARD);
    m3_label(tcard, "触控画板", 14, 10, 160, &font_cjk_14, false);
    touch_lbl = m3_label(tcard, "( -- , -- )", 178, 12, 100, &font_cjk_12, true);
    lv_obj_set_style_text_align(touch_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    touch_zone = m3_box(tcard, 14, 36, 264, 98, M3_HIGH);
    lv_obj_set_style_radius(touch_zone, 16, 0);
    lv_obj_set_style_border_width(touch_zone, 1, 0);
    lv_obj_add_flag(touch_zone, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_remove_flag(touch_zone, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_add_event_cb(touch_zone, touch_test, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(touch_zone, touch_test, LV_EVENT_PRESSING, NULL);
    lv_obj_t *dh = m3_label(touch_zone, "在此滑动测试触控", 0, 41, 264, &font_cjk_12, true);
    lv_obj_set_style_text_align(dh, LV_TEXT_ALIGN_CENTER, 0);
    for(int i = 0; i < 20; i++) {
        trail[i] = m3_box(touch_zone, 0, 0, 8, 8, M3_FILLED);
        lv_obj_remove_flag(trail[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(trail[i], LV_OBJ_FLAG_HIDDEN);
    }

    /* Card 6: ALSA 声卡列表 */
    lv_obj_t *alsa = m3_box(tile, 14, 812, 292, 136, M3_CARD);
    m3_label(alsa, "ALSA 声卡列表", 14, 12, 176, &font_cjk_14, false);
    lv_obj_t *aref = m3_button(alsa, "刷新", 198, 8, 80, 28, M3_HIGH, &font_cjk_12, audio_refresh_click, NULL);
    lv_obj_set_style_radius(aref, LV_RADIUS_CIRCLE, 0);
    m3_make_expressive(aref, true);
    lv_obj_t *abox = m3_box(alsa, 14, 44, 264, 80, M3_HIGH);
    lv_obj_set_style_radius(abox, 16, 0);
    lv_obj_set_style_pad_all(abox, 8, 0);
    alsa_tree_lbl = m3_label(abox, "正在检测 ALSA 声卡...", 0, 0, 248, &font_cjk_12, true);
    lv_obj_set_height(alsa_tree_lbl, 64);
    lv_label_set_long_mode(alsa_tree_lbl, LV_LABEL_LONG_CLIP);

    /* Bottom scroll cushion */
    lv_obj_t *pad = m3_box(tile, 0, 956, 320, 12, M3_SCREEN);
    lv_obj_set_style_bg_opa(pad, LV_OPA_TRANSP, 0);
}

/* Helper for Wear OS Settings Stadium Rows */
static lv_obj_t *settings_row(lv_obj_t *parent, int y, const char *icon,
                              m3_style_id_t badge_style, const char *title,
                              const char *subtitle, lv_obj_t **out_title, lv_obj_t **out_sub)
{
    lv_obj_t *row = m3_box(parent, 14, y, 292, 56, M3_CARD);
    lv_obj_set_style_radius(row, 26, 0);

    lv_obj_t *badge = m3_box(row, 10, 10, 36, 36, badge_style);
    lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_t *ic = lv_label_create(badge);
    lv_obj_set_style_text_font(ic, &lv_font_montserrat_16, 0);
    lv_label_set_text(ic, icon);
    lv_obj_center(ic);

    lv_obj_t *t = m3_label(row, title, 56, 9, 224, &font_cjk_14, false);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_t *s = m3_label(row, subtitle, 56, 31, 224, &font_cjk_12, true);
    lv_label_set_long_mode(s, LV_LABEL_LONG_DOT);

    if(out_title) *out_title = t;
    if(out_sub) *out_sub = s;
    return row;
}

/* --- Tile 3: 系统与设置 --- */
static void build_tile_settings(lv_obj_t *tile)
{
    m3_label(tile, "系统与设置", 14, 2, 200, &font_cjk_16, false);
    add_back_pill(tile);

    /* 4 immediately visible Wear OS stadium rows */
    settings_row(tile, 28, LV_SYMBOL_CHARGE, M3_TONAL,
                 "电量 · 100% 已充满 (USB)", "4.35V · +216mA · USB 供电",
                 &set_batt_title, &set_batt_sub);

    settings_row(tile, 90, LV_SYMBOL_WIFI, M3_TONAL_SEC,
                 "Wi-Fi 与蓝牙", "192.168.1.85 · 蓝牙已就绪",
                 NULL, &set_net_sub);

    settings_row(tile, 152, LV_SYMBOL_USB, M3_TONAL_TERT,
                 "USB 复合模式", "ADB + MTP + NCM (已就绪)",
                 NULL, &set_usb_sub);

    settings_row(tile, 214, LV_SYMBOL_DRIVE, M3_HIGH,
                 "Debian 13 · Linux 6.12.69", "RAUC 槽位 A · 4xA35 1008MHz",
                 &set_sys_title, &set_sys_sub);

    /* Scrollable rows below fold */
    settings_row(tile, 276, LV_SYMBOL_SD_CARD, M3_HIGH,
                 "存储与内存", "1.2/7.3 GiB · 内存 137/512 MiB",
                 NULL, &set_store_sub);

    lv_obj_t *to_card = m3_box(tile, 14, 338, 292, 74, M3_CARD);
    lv_obj_set_style_radius(to_card, 26, 0);
    m3_label(to_card, "息屏超时", 18, 12, 180, &font_cjk_14, false);
    set_timeout_val = m3_label(to_card, "120 秒", 206, 12, 68, &font_cjk_14, true);
    lv_obj_set_style_text_align(set_timeout_val, LV_TEXT_ALIGN_RIGHT, 0);
    m3_slider(to_card, 20, 46, 252, 0, 10, 4, timeout_change, NULL);

    /* 自动深度休眠 开关行 */
    lv_obj_t *as_row = m3_button(tile, NULL, 14, 420, 292, 56, M3_CARD, NULL, autosleep_toggle_click, NULL);
    lv_obj_set_style_radius(as_row, 26, 0);
    lv_obj_t *as_badge = m3_box(as_row, 10, 10, 36, 36, M3_TONAL_SEC);
    lv_obj_set_style_radius(as_badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_remove_flag(as_badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *asic = lv_label_create(as_badge);
    lv_obj_set_style_text_font(asic, &lv_font_montserrat_16, 0);
    lv_label_set_text(asic, LV_SYMBOL_EYE_CLOSE);
    lv_obj_center(asic);
    m3_label(as_row, "自动深度休眠", 56, 9, 152, &font_cjk_14, false);
    m3_label(as_row, "电池息屏30秒进入休眠", 56, 31, 156, &font_cjk_12, true);
    set_autosleep_pill = m3_box(as_row, 218, 15, 62, 26, M3_TONAL);
    lv_obj_set_style_radius(set_autosleep_pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_remove_flag(set_autosleep_pill, LV_OBJ_FLAG_CLICKABLE);
    set_autosleep_lbl = lv_label_create(set_autosleep_pill);
    lv_obj_set_style_text_font(set_autosleep_lbl, &font_cjk_12, 0);
    lv_label_set_text(set_autosleep_lbl, "已开启");
    lv_obj_center(set_autosleep_lbl);

    /* 电源菜单 入口行 */
    lv_obj_t *pwr_row = m3_button(tile, NULL, 14, 484, 292, 56, M3_CORAL_TONAL, NULL, open_power_modal_click, NULL);
    lv_obj_set_style_radius(pwr_row, 26, 0);
    lv_obj_t *pbadge = m3_box(pwr_row, 10, 10, 36, 36, M3_CORAL_FILLED);
    lv_obj_remove_flag(pbadge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *pic = lv_label_create(pbadge);
    lv_obj_set_style_text_font(pic, &lv_font_montserrat_16, 0);
    lv_label_set_text(pic, LV_SYMBOL_POWER);
    lv_obj_center(pic);
    m3_label(pwr_row, "电源菜单", 56, 9, 220, &font_cjk_14, false);
    m3_label(pwr_row, "休眠 (秒醒) · 关机 · 重启 · Loader", 56, 31, 224, &font_cjk_12, true);

    lv_obj_t *pad = m3_box(tile, 0, 548, 320, 12, M3_SCREEN);
    lv_obj_set_style_bg_opa(pad, LV_OPA_TRANSP, 0);
}

/* Helper: 2x2 Wear OS Squircle Tile inside Power Modal */
static lv_obj_t *power_grid_tile(lv_obj_t *parent, int x, int y, m3_style_id_t style,
                                 const char *icon, const char *title, const char *sub,
                                 int action, int badge_slot, bool force_white_text)
{
    lv_obj_t *btn = m3_button(parent, NULL, x, y, 122, 72, style, NULL,
                              power_modal_action_click, (void *)(intptr_t)action);
    lv_obj_set_style_radius(btn, 22, 0);

    lv_obj_t *badge = lv_obj_create(btn);
    lv_obj_remove_style_all(badge);
    lv_obj_set_pos(badge, 10, 10);
    lv_obj_set_size(badge, 26, 26);
    lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *ic = lv_label_create(badge);
    lv_obj_set_style_text_font(ic, &lv_font_montserrat_12, 0);
    lv_label_set_text(ic, icon);
    lv_obj_center(ic);
    pwr_icon_badges[badge_slot] = badge;

    lv_obj_t *tl = lv_label_create(btn);
    lv_obj_set_style_text_font(tl, &font_cjk_14, 0);
    lv_obj_set_pos(tl, 10, 41);
    lv_obj_set_width(tl, 104);
    lv_label_set_text(tl, title);
    if(force_white_text) lv_obj_set_style_text_color(tl, lv_color_hex(0xFFFFFF), 0);

    lv_obj_t *sl = lv_label_create(btn);
    lv_obj_set_style_text_font(sl, &font_cjk_12, 0);
    lv_obj_set_pos(sl, 42, 15);
    lv_obj_set_width(sl, 74);
    lv_label_set_text(sl, sub);
    if(force_white_text) lv_obj_set_style_text_color(sl, lv_color_hex(0xFFE3E0), 0);
    else lv_obj_set_style_text_opa(sl, LV_OPA_80, 0);

    return btn;
}

/* --- Global Overlays: Volume Pill + 2x2 Power Modal + Toast --- */
static void build_overlays(lv_obj_t *root)
{
    /* Global Overlay 1: Floating Wear OS Volume Pill (音量 75%) */
    vol_overlay = m3_box(root, 26, 36, 268, 46, M3_CARD);
    lv_obj_set_style_radius(vol_overlay, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(vol_overlay, 2, 0);
    lv_obj_add_flag(vol_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(vol_overlay, LV_OBJ_FLAG_CLICKABLE);

    vol_ov_icon = m3_label(vol_overlay, LV_SYMBOL_VOLUME_MAX " 音量", 16, 13, 66, &font_cjk_14, false);
    vol_ov_bar = m3_bar(vol_overlay, 86, 17, 118, 12, 0, 100, 75);
    vol_ov_val = m3_label(vol_overlay, "75%", 208, 13, 44, &font_cjk_14, false);
    lv_obj_set_style_text_align(vol_ov_val, LV_TEXT_ALIGN_RIGHT, 0);

    /* Global Overlay 2: Wear OS Long-Press Power Menu Modal (2x2 Squircle Grid + Cancel Pill) */
    power_backdrop = lv_obj_create(root);
    lv_obj_remove_style_all(power_backdrop);
    lv_obj_set_pos(power_backdrop, 0, 0);
    lv_obj_set_size(power_backdrop, 320, 320);
    lv_obj_set_style_bg_color(power_backdrop, lv_color_hex(0x05070C), 0);
    lv_obj_set_style_bg_opa(power_backdrop, 204, 0);
    lv_obj_add_flag(power_backdrop, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(power_backdrop, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(power_backdrop, power_modal_action_click, LV_EVENT_CLICKED, (void *)(intptr_t)-1);

    power_card = m3_box(power_backdrop, 16, 22, 288, 276, M3_CARD);
    lv_obj_set_style_radius(power_card, 30, 0);
    lv_obj_set_style_border_width(power_card, 1, 0);
    lv_obj_set_style_transform_pivot_x(power_card, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(power_card, LV_PCT(50), 0);
    lv_obj_add_flag(power_card, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *pt = m3_label(power_card, LV_SYMBOL_POWER "  电源菜单", 0, 14, 288, &font_cjk_16, false);
    lv_obj_set_style_text_align(pt, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *ps = m3_label(power_card, "长按电源键唤出 · 请选择操作", 0, 38, 288, &font_cjk_12, true);
    lv_obj_set_style_text_align(ps, LV_TEXT_ALIGN_CENTER, 0);

    /* 2x2 Wear OS Squircle Grid: 休眠 (秒醒) | 关机, 重启 | Loader 模式 */
    power_grid_tile(power_card, 16,  62, M3_TONAL_SEC,    LV_SYMBOL_EYE_CLOSE, "休眠 (秒醒)", "待机省电", 3, 0, false);
    power_grid_tile(power_card, 150, 62, M3_CORAL_FILLED, LV_SYMBOL_POWER,     "关机",        "关闭设备", 2, 1, true);
    power_grid_tile(power_card, 16,  144, M3_TONAL,       LV_SYMBOL_REFRESH,   "重启",        "重新启动", 0, 2, false);
    power_grid_tile(power_card, 150, 144, M3_TONAL_TERT,  LV_SYMBOL_DOWNLOAD,  "Loader 模式", "刷机引导", 1, 3, false);

    /* Full-width Cancel Pill below */
    lv_obj_t *b_can = m3_button(power_card, LV_SYMBOL_CLOSE "  取消", 16, 224, 256, 40, M3_HIGH, &font_cjk_14,
                                power_modal_action_click, (void *)(intptr_t)-1);
    lv_obj_set_style_radius(b_can, LV_RADIUS_CIRCLE, 0);
    m3_make_expressive(b_can, true);

    /* Sleek floating toast pill */
    toast = m3_box(root, 20, 264, 280, 36, M3_CARD);
    lv_obj_set_style_radius(toast, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(toast, 1, 0);
    lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(toast, LV_OBJ_FLAG_CLICKABLE);
    toast_label = m3_label(toast, "", 14, 9, 252, &font_cjk_12, false);
    lv_obj_set_style_text_align(toast_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(toast_label, LV_LABEL_LONG_DOT);
}

void app_create(bool smoke, bool light, int page)
{
    preview_mode = smoke;
    last_activity = hw_millis();
    m3_theme_init(light);

    lv_obj_t *root = lv_screen_active();
    lv_obj_remove_style_all(root);
    m3_style(root, M3_SCREEN, 0);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    /* Top Slim Watch Status Bar (y=0..26) */
    lv_obj_t *status = m3_box(root, 0, 0, 320, 26, M3_SCREEN);
    status_left = m3_label(status, "搜狗 E1", 14, 5, 116, &font_cjk_12, false);
    status_bt = m3_label(status, LV_SYMBOL_BLUETOOTH, 196, 6, 16, &lv_font_montserrat_12, false);
    status_wifi = m3_label(status, LV_SYMBOL_WIFI, 216, 6, 18, &lv_font_montserrat_12, false);
    status_batt_pill = m3_box(status, 238, 3, 70, 20, M3_TONAL);
    lv_obj_set_style_radius(status_batt_pill, LV_RADIUS_CIRCLE, 0);
    status_battery = m3_label(status_batt_pill, LV_SYMBOL_CHARGE " 100%", 0, 3, 70, &font_cjk_12, false);
    lv_obj_set_style_text_align(status_battery, LV_TEXT_ALIGN_CENTER, 0);

    /* Horizontal Swipeable Tileview (y=26..308, height 282px) */
    tileview = lv_tileview_create(root);
    m3_style(tileview, M3_SCREEN, 0);
    lv_obj_set_pos(tileview, 0, 26);
    lv_obj_set_size(tileview, 320, 282);
    lv_obj_set_scrollbar_mode(tileview, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(tileview, tileview_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(tileview, touch_activity, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(tileview, touch_activity, LV_EVENT_SCROLL, NULL);

    for(int i = 0; i < 4; i++) {
        lv_dir_t dir = (i == 0) ? LV_DIR_RIGHT : (i == 3) ? LV_DIR_LEFT : LV_DIR_HOR;
        tiles[i] = lv_tileview_add_tile(tileview, (uint8_t)i, 0, dir);
        m3_style(tiles[i], M3_SCREEN, 0);
        if(i >= 2) {
            lv_obj_add_flag(tiles[i], LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_scroll_dir(tiles[i], LV_DIR_VER);
            lv_obj_set_scrollbar_mode(tiles[i], LV_SCROLLBAR_MODE_ACTIVE);
            lv_obj_set_style_bg_color(tiles[i], lv_color_hex(0x707A96), LV_PART_SCROLLBAR);
            lv_obj_set_style_width(tiles[i], 3, LV_PART_SCROLLBAR);
        } else {
            lv_obj_remove_flag(tiles[i], LV_OBJ_FLAG_SCROLLABLE);
        }
        lv_obj_add_event_cb(tiles[i], touch_activity, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(tiles[i], touch_activity, LV_EVENT_SCROLL, NULL);
    }

    build_tile_home(tiles[0]);
    build_tile_controls(tiles[1]);
    build_tile_lab(tiles[2]);
    build_tile_settings(tiles[3]);

    /* Bottom Minimal Watch Page Indicator (y=308..320) */
    lv_obj_t *dots_bar = m3_box(root, 0, 308, 320, 12, M3_SCREEN);
    for(int i = 0; i < 4; i++) {
        page_dots[i] = lv_obj_create(dots_bar);
        lv_obj_remove_style_all(page_dots[i]);
        lv_obj_set_style_radius(page_dots[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(page_dots[i], LV_OPA_COVER, 0);
        lv_obj_remove_flag(page_dots[i], LV_OBJ_FLAG_CLICKABLE);
    }

    build_overlays(root);
    lv_obj_add_event_cb(root, touch_activity, LV_EVENT_PRESSED, NULL);

    refresh_dynamic_colors();
    app_select_page(page);
    app_tick();
}

void app_key(unsigned code, int value)
{
    uint32_t now = hw_millis();
    for(int i = 0; i < 6; i++) {
        if(code != key_codes[i]) continue;
        key_held[i] = (value != 0);

        if(key_badges[i]) {
            if(value) {
                lv_obj_add_state(key_badges[i], LV_STATE_PRESSED);
                key_flash_until[i] = now + 220;
            } else if((int32_t)(key_flash_until[i] - now) <= 0) {
                lv_obj_remove_state(key_badges[i], LV_STATE_PRESSED);
            }
            lv_label_set_text_fmt(key_event_lbl, "%s %s", key_names[i], value ? "按下" : "抬起");
        }

        if(code == KEY_POWER) {
            if(value == 1) {
                power_down_time = now;
                power_long_fired = false;
            } else if(value == 0) {
                if(!power_long_fired) {
                    if(power_modal_open) {
                        app_show_power_modal(false);
                    } else {
                        bool to_sleep = !hw_is_asleep();
                        hw_screen_sleep(to_sleep);
                        sleep_since_ms = to_sleep ? now : 0;
                        last_activity = now;
                    }
                }
            }
            return;
        }

        if(value) activity();

        if(value && (code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN)) {
            int vol = cc_vol_slider ? lv_slider_get_value(cc_vol_slider) : 75;
            vol += (code == KEY_VOLUMEUP) ? 5 : -5;
            if(vol < 0) vol = 0;
            if(vol > 100) vol = 100;
            hw_volume_set(vol);
            if(cc_vol_slider) {
                refreshing = true;
                lv_slider_set_value(cc_vol_slider, vol, preview_mode ? LV_ANIM_OFF : LV_ANIM_ON);
                lv_label_set_text_fmt(cc_vol_val, "%d%%", vol);
                refreshing = false;
            }
            app_show_volume_overlay(vol);
        } else if(value && code == KEY_PLAY) {
            /* Physical REC button: start / pause / resume */
            maybe_haptic();
            hw_snapshot_t s;
            hw_snapshot(&s);
            if(s.rec_state == HW_REC_IDLE) {
                hw_rec_start();
                app_select_page(0);
            } else if(s.rec_state == HW_REC_RECORDING) {
                hw_rec_pause();
            } else {
                hw_rec_resume();
            }
        } else if(value && code == KEY_MICMUTE) {
            /* Physical STOP button */
            maybe_haptic();
            hw_snapshot_t s;
            hw_snapshot(&s);
            if(s.rec_state != HW_REC_IDLE) hw_rec_stop();
            else show_toast("当前未在录音");
        } else if(value && code == KEY_MODE) {
            /* Physical MARK / Mode button cycles 4-mode Mic DSP */
            maybe_haptic();
            cycle_mic_mode();
        }
        return;
    }
}

static void drive_leds(const hw_snapshot_t *s, uint32_t now)
{
    if(preview_mode || s->suspend_busy) return;

    /* 1. Sony-style Record LED (key_led) */
    if(!s->audio_test_busy) {
        int desired_led = 0;
        if(s->rec_state == HW_REC_RECORDING) {
            if(rec_led_breathe) {
                double phase = (double)(now % 2000) * 6.283185307179586 / 2000.0;
                desired_led = (int)(45.0 + 210.0 * (0.5 + 0.5 * sin(phase)));
            } else {
                desired_led = 255;
            }
        } else if(s->rec_state == HW_REC_PAUSED) {
            desired_led = ((now / 500) % 2 == 0) ? 255 : 0;
        }
        if(desired_led != last_rec_led_sent) {
            hw_set_record_led_level(desired_led);
            last_rec_led_sent = desired_led;
        }
    }

    /* 2. AW2015 Center RGB Breathing Ring */
    int r = 0, g = 0, b = 0;
    rgb_mode_t eff = rgb_mode;
    if(eff == RGB_MODE_AUTO) {
        if(s->wifi_scanning) eff = RGB_MODE_WIFI_FLASH;
        else if(s->rec_state != HW_REC_IDLE) eff = RGB_MODE_NOISE_AMBER;
        else if(s->charging) eff = RGB_MODE_CHARGE_BREATHE;
        else eff = RGB_MODE_OCEAN;
    }

    if(eff == RGB_MODE_NOISE_AMBER) {
        double breathe = 0.35 + 0.65 * ((double)s->mic_peak / 100.0);
        if(s->rec_state == HW_REC_IDLE) {
            double p = (double)(now % 3200) * 6.283185307179586 / 3200.0;
            breathe = 0.25 + 0.45 * (0.5 + 0.5 * sin(p));
        }
        r = (int)(240.0 * breathe);
        g = (int)(145.0 * breathe);
        b = (int)(18.0 * breathe);
    } else if(eff == RGB_MODE_CHARGE_BREATHE) {
        double p = (double)(now % 2800) * 6.283185307179586 / 2800.0;
        double k = 0.12 + 0.88 * (0.5 + 0.5 * sin(p));
        r = (int)(20.0 * k);
        g = (int)(210.0 * k);
        b = (int)(135.0 * k);
    } else if(eff == RGB_MODE_WIFI_FLASH) {
        uint32_t m = now % 700;
        bool on = (m < 140) || (m >= 240 && m < 380);
        r = 0; g = on ? 220 : 12; b = on ? 90 : 0;
    } else if(eff == RGB_MODE_OCEAN) {
        r = 0; g = 90; b = 175;
    } else if(eff == RGB_MODE_CUSTOM) {
        r = rgb_custom[0]; g = rgb_custom[1]; b = rgb_custom[2];
    } else {
        r = 0; g = 0; b = 0;
    }

    if(r != last_rgb_sent[0] || g != last_rgb_sent[1] || b != last_rgb_sent[2]) {
        hw_set_rgb(r, g, b);
        last_rgb_sent[0] = r; last_rgb_sent[1] = g; last_rgb_sent[2] = b;
    }
}

void app_tick(void)
{
    uint32_t now = hw_millis();

    /* Long-press KEY_POWER >= 1.0s opens Wear OS Power Menu Modal */
    if(key_held[5] && !power_long_fired && (now - power_down_time >= 1000)) {
        power_long_fired = true;
        if(hw_is_asleep()) hw_screen_sleep(false);
        sleep_since_ms = 0;
        last_activity = now;
        maybe_haptic();
        app_show_power_modal(true);
    }

    if(toast_until && (int32_t)(now - toast_until) >= 0) {
        toast_until = 0;
        hide_toast();
    }
    if(vol_overlay_until && (int32_t)(now - vol_overlay_until) >= 0) {
        vol_overlay_until = 0;
        hide_volume_overlay();
    }

    for(int i = 0; i < 6; i++) {
        if(!key_held[i] && key_flash_until[i] && (int32_t)(now - key_flash_until[i]) >= 0) {
            lv_obj_remove_state(key_badges[i], LV_STATE_PRESSED);
            key_flash_until[i] = 0;
        }
    }

    lv_indev_t *ptr = lv_indev_get_next(NULL);
    if(ptr && lv_indev_get_state(ptr) == LV_INDEV_STATE_PRESSED) activity();

    if(!preview_mode && timeout_seconds && !hw_is_asleep() &&
       (now - last_activity >= (uint32_t)timeout_seconds * 1000)) {
        if(hw_screen_sleep(true)) sleep_since_ms = now;
        else last_activity = now;
    }

    if(hw_is_asleep() != display_paused) {
        display_paused = hw_is_asleep();
        lv_timer_t *refr = lv_display_get_refr_timer(lv_display_get_default());
        if(display_paused) {
            lv_timer_pause(refr);
            if(!sleep_since_ms) sleep_since_ms = now;
        } else {
            lv_timer_resume(refr);
            lv_obj_invalidate(lv_screen_active());
            sleep_since_ms = 0;
            last_activity = now;
        }
    }

    /* Fast loop (~60ms): live recorder UI, spring transition, Sony LED, AW2015 RGB */
    if(!last_fast || now - last_fast >= 60) {
        last_fast = now;
        hw_snapshot_t sf;
        hw_snapshot(&sf);

        /* Detect resume from Suspend-to-RAM */
        if(sf.wake_count != last_wake_seen) {
            last_wake_seen = sf.wake_count;
            sleep_since_ms = 0;
            last_activity = now;
            lv_obj_invalidate(lv_screen_active());
        }

        /* Auto deep-suspend: screen asleep >= 30s, battery-only, idle recorder */
        if(auto_suspend_enabled && !preview_mode && hw_is_asleep() && !sf.suspend_busy &&
           sleep_since_ms && (now - sleep_since_ms >= 30000U) &&
           !sf.usb_online && !sf.ac_online && sf.rec_state == HW_REC_IDLE) {
            sleep_since_ms = 0;
            hw_power_action(3);
        }

        drive_leds(&sf, now);

        bool active_rec = (sf.rec_state != HW_REC_IDLE);
        if(active_rec != last_rec_active) {
            last_rec_active = active_rec;
            if(active_rec) {
                lv_obj_add_flag(rec_idle_btn, LV_OBJ_FLAG_HIDDEN);
                lv_obj_remove_flag(rec_active_card, LV_OBJ_FLAG_HIDDEN);
                if(!preview_mode) {
                    anim_set_scale(rec_active_card, 232);
                    run_anim(rec_active_card, anim_set_scale, 232, 256, 220, lv_anim_path_overshoot, NULL);
                }
            } else {
                lv_obj_remove_flag(rec_idle_btn, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(rec_active_card, LV_OBJ_FLAG_HIDDEN);
                if(!preview_mode) {
                    anim_set_scale(rec_idle_btn, 232);
                    run_anim(rec_idle_btn, anim_set_scale, 232, 256, 220, lv_anim_path_overshoot, NULL);
                }
            }
            sync_status_left(&sf);
        }

        if(active_rec) {
            uint32_t secs = sf.rec_elapsed_ms / 1000;
            lv_label_set_text_fmt(rec_timer_lbl, "%02u:%02u", (unsigned)(secs / 60), (unsigned)(secs % 60));
            lv_bar_set_value(rec_vu_bar, sf.mic_peak, preview_mode ? LV_ANIM_OFF : LV_ANIM_ON);
            lv_label_set_text_fmt(rec_peak_lbl, "%d%%", sf.mic_peak);
            if(sf.rec_state == HW_REC_PAUSED) {
                lv_label_set_text(rec_state_lbl, "已暂停");
                lv_label_set_text(rec_pause_lbl, LV_SYMBOL_PLAY " 继续");
                lv_obj_set_style_border_color(rec_active_card, lv_color_hex(m3.amber), 0);
                lv_obj_set_style_bg_color(rec_state_dot, lv_color_hex(m3.amber), 0);
                lv_obj_set_style_bg_opa(rec_state_dot, ((now / 500) % 2) ? LV_OPA_COVER : LV_OPA_20, 0);
            } else {
                lv_label_set_text(rec_state_lbl, "录音中");
                lv_label_set_text(rec_pause_lbl, LV_SYMBOL_PAUSE " 暂停");
                lv_obj_set_style_border_color(rec_active_card, lv_color_hex(m3.coral), 0);
                lv_obj_set_style_bg_color(rec_state_dot, lv_color_hex(m3.coral), 0);
                lv_obj_set_style_bg_opa(rec_state_dot, LV_OPA_COVER, 0);
            }
        }
    }

    if(now - last_stats >= 5000 || !last_stats) {
        hw_refresh();
        last_stats = now;
    }

    if(last_second && now - last_second < 1000) return;
    last_second = now;

    hw_snapshot_t s;
    hw_snapshot(&s);

    char clk[16], dt[32];
    if(preview_mode) {
        snprintf(clk, sizeof(clk), "14:08");
        snprintf(dt, sizeof(dt), "12月03日 周四");
    } else {
        time_t cur = time(NULL);
        struct tm local;
        localtime_r(&cur, &local);
        strftime(clk, sizeof(clk), "%H:%M", &local);
        int wday = (local.tm_wday >= 0 && local.tm_wday <= 6) ? local.tm_wday : 0;
        snprintf(dt, sizeof(dt), "%02d月%02d日 周%s",
                 local.tm_mon + 1, local.tm_mday, week_zh[wday]);
    }

    lv_label_set_text(hero_clock, clk);
    lv_label_set_text(hero_date, dt);
    sync_status_left(&s);

    lv_obj_set_style_text_opa(status_wifi, s.wifi ? LV_OPA_COVER : LV_OPA_30, 0);
    lv_obj_set_style_text_opa(status_bt, s.bt_enabled ? LV_OPA_COVER : LV_OPA_30, 0);

    bool show_bolt = s.charging || s.usb_online || s.ac_online;
    if(s.battery >= 0) {
        lv_label_set_text_fmt(status_battery, "%s%d%%", show_bolt ? LV_SYMBOL_CHARGE " " : "", s.battery);
        lv_obj_set_style_bg_color(status_batt_pill, lv_color_hex(show_bolt ? m3.primary_container : m3.high), 0);
        lv_obj_set_style_text_color(status_battery, lv_color_hex(show_bolt ? m3.on_primary_container : m3.text), 0);
    } else {
        lv_label_set_text(status_battery, "--%");
    }

    /* Tile 0 telemetry */
    if(s.temperature >= 0) {
        lv_label_set_text_fmt(hero_temp_usb, "%.1f°C · %s", (double)s.temperature,
                              s.usb_online ? "USB" : (s.wifi ? "Wi-Fi" : "待机"));
    } else {
        lv_label_set_text_fmt(hero_temp_usb, "--°C · %s", s.usb_online ? "USB" : "待机");
    }

    char volts_str[16] = "--V";
    if(s.battery_volts > 0.0f) snprintf(volts_str, sizeof(volts_str), "%.2fV", (double)s.battery_volts);
    char ma_str[16];
    snprintf(ma_str, sizeof(ma_str), "%+dmA", s.battery_ma);
    lv_label_set_text_fmt(hero_tele_label, "%s%d%% · %s · %s · %s",
                          show_bolt ? LV_SYMBOL_CHARGE " " : "",
                          s.battery >= 0 ? s.battery : 0,
                          volts_str, ma_str,
                          s.usb_online ? "USB" : s.battery_status);

    lv_label_set_text(dsp_label, mic_mode_labels[s.mic_mode % 4]);
    if(rec_wav_lbl) lv_label_set_text(rec_wav_lbl, s.mic_mode == HW_MIC_HIRES ? "96k" : "WAV");

    /* Tile 1 Control Center */
    sync_cc_tiles(&s);
    refreshing = true;
    if(!lv_obj_has_state(cc_bright_slider, LV_STATE_PRESSED)) {
        lv_slider_set_value(cc_bright_slider, s.brightness, preview_mode ? LV_ANIM_OFF : LV_ANIM_ON);
        lv_label_set_text_fmt(cc_bright_val, "%d%%", s.brightness);
    }
    if(s.volume >= 0 && !s.volume_pending && !lv_obj_has_state(cc_vol_slider, LV_STATE_PRESSED)) {
        lv_slider_set_value(cc_vol_slider, s.volume, preview_mode ? LV_ANIM_OFF : LV_ANIM_ON);
        lv_label_set_text_fmt(cc_vol_val, "%d%%", s.volume);
    }
    refreshing = false;

    /* Tile 2 Hardware & Audio Lab */
    int disp_peak = (s.rec_state != HW_REC_IDLE) ? s.mic_peak : s.last_test_peak;
    lv_label_set_text_fmt(lab_peak_val, "%d%%", disp_peak);
    lv_bar_set_value(lab_vu_bar, disp_peak, preview_mode ? LV_ANIM_OFF : LV_ANIM_ON);
    lv_label_set_text(lab_audio_status, s.audio_test_status);
    lv_label_set_text(wifi_list_lbl, s.wifi_list);
    lv_label_set_text(alsa_tree_lbl, s.audio);

    /* Tile 3 Watch Settings */
    const char *src = s.usb_online ? " (USB)" : (s.ac_online ? " (电源)" : "");
    lv_label_set_text_fmt(set_batt_title, "电量 · %d%% %s%s",
                          s.battery >= 0 ? s.battery : 0, s.battery_status, src);
    lv_label_set_text_fmt(set_batt_sub, "%s · %s · %s",
                          volts_str, ma_str, s.usb_online ? "USB 供电" : "电池供电");

    lv_label_set_text_fmt(set_net_sub, "%s · 蓝牙%s",
                          s.ip, s.bt_enabled ? "已就绪" : (s.bt_present ? "已关闭" : "不可用"));
    lv_label_set_text(set_usb_sub, s.usb_mode);
    lv_label_set_text_fmt(set_sys_title, "%.24s · Linux %.16s", s.os, s.kernel);
    lv_label_set_text_fmt(set_sys_sub, "RAUC %s · 4xA35 %dMHz",
                          s.rauc_slot, s.cpu_mhz > 0 ? s.cpu_mhz : 1008);
    lv_label_set_text_fmt(set_store_sub, "%.1f/%.1f GiB · 内存 %lu/%lu MiB",
                          s.disk_used_gib, s.disk_total_gib, s.ram_used_mib, s.ram_total_mib);

    if(s.notice[0] && strcmp(previous_notice, s.notice) != 0) {
        snprintf(previous_notice, sizeof(previous_notice), "%s", s.notice);
        show_toast(s.notice);
    }
}
