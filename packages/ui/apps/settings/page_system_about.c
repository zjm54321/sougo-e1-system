#include "settings_internal.h"
#include <time.h>

/* Nested tick-hook helper so child subpages never clobber parent ticks or UAF */
typedef struct {
    settings_ctx_t *ctx;
    void (*prev_tick)(void *, const hw_snapshot_t *);
    void *prev_state;
} sys_hook_t;

static void hook_push(sys_hook_t *h, settings_ctx_t *ctx,
                      void (*tick)(void *, const hw_snapshot_t *), void *state)
{
    h->ctx = ctx;
    h->prev_tick = ctx->tick_sys_about;
    h->prev_state = ctx->sys_about_state;
    ctx->tick_sys_about = tick;
    ctx->sys_about_state = state;
}

static void hook_pop(sys_hook_t *h, void *state)
{
    if (!h || !h->ctx || h->ctx->destroyed) return;
    if (h->ctx->sys_about_state == state) {
        h->ctx->tick_sys_about = h->prev_tick;
        h->ctx->sys_about_state = h->prev_state;
    }
}

static lv_obj_t *make_lbl(lv_obj_t *parent, const char *text,
                          const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text ? text : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    return l;
}

static lv_obj_t *make_hbox(lv_obj_t *parent, int32_t w, lv_flex_align_t main_align, int32_t col_pad)
{
    lv_obj_t *box = m3_create_clean_obj(parent);
    lv_obj_set_size(box, w, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(box, main_align, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    if (col_pad > 0) lv_obj_set_style_pad_column(box, col_pad, 0);
    return box;
}

/* =========================================================================
 * 1a. Date & Time Subpage (NTP + Manual Y/M/D/H/Min Steppers)
 * ========================================================================= */

typedef struct dt_page dt_page_t;
typedef struct { dt_page_t *page; int8_t field; int8_t delta; } dt_step_arg_t;

struct dt_page {
    lv_obj_t *sw_ntp;
    lv_obj_t *val_lbl[5];
    int vals[5]; /* year, month, day, hour, minute */
    dt_step_arg_t args[10];
};

static int days_in_month(int y, int m)
{
    static const int d[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 31;
    return d[m - 1] + (m == 2 && (y % 4 == 0) && (y % 100 != 0 || y % 400 == 0));
}

static void dt_sync_labels(dt_page_t *st)
{
    int max_d = days_in_month(st->vals[0], st->vals[1]);
    if (st->vals[2] > max_d) st->vals[2] = max_d;
    char buf[16];
    for (int i = 0; i < 5; i++) {
        if (!st->val_lbl[i] || !lv_obj_is_valid(st->val_lbl[i])) continue;
        snprintf(buf, sizeof(buf), i == 0 ? "%04d" : "%02d", st->vals[i]);
        lv_label_set_text(st->val_lbl[i], buf);
    }
}

static void dt_on_ntp(lv_event_t *e)
{
    dt_page_t *st = (dt_page_t *)lv_event_get_user_data(e);
    if (!st) return;
    bool next = !hw_time_get_ntp();
    hw_haptic_tap();
    hw_time_set_ntp(next);
    if (st->sw_ntp && lv_obj_is_valid(st->sw_ntp)) m3_switch_set_checked(st->sw_ntp, next, true);
}

static void dt_on_step(lv_event_t *e)
{
    dt_step_arg_t *arg = (dt_step_arg_t *)lv_event_get_user_data(e);
    if (!arg || !arg->page) return;
    dt_page_t *st = arg->page;
    int f = arg->field, v = st->vals[f] + arg->delta;
    hw_haptic_tap();
    if (f == 0)      v = v < 2020 ? 2020 : (v > 2099 ? 2099 : v);
    else if (f == 1) v = v < 1 ? 12 : (v > 12 ? 1 : v);
    else if (f == 2) { int md = days_in_month(st->vals[0], st->vals[1]); v = v < 1 ? md : (v > md ? 1 : v); }
    else if (f == 3) v = v < 0 ? 23 : (v > 23 ? 0 : v);
    else             v = v < 0 ? 59 : (v > 59 ? 0 : v);
    st->vals[f] = v;
    dt_sync_labels(st);
}

static void dt_on_apply(lv_event_t *e)
{
    dt_page_t *st = (dt_page_t *)lv_event_get_user_data(e);
    if (!st) return;
    hw_haptic_confirm();
    if (hw_time_get_ntp()) {
        hw_time_set_ntp(false);
        if (st->sw_ntp && lv_obj_is_valid(st->sw_ntp)) m3_switch_set_checked(st->sw_ntp, false, true);
    }
    bool ok = hw_time_set_manual(st->vals[0], st->vals[1], st->vals[2], st->vals[3], st->vals[4]);
    hw_post_notice(ok ? "时间已更新" : "时间设置无效");
}

static void dt_on_pop(void *user) { free(user); }

static void add_step_btn(lv_obj_t *parent, const char *icon, dt_step_arg_t *arg)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *btn = m3_create_clean_obj(parent);
    lv_obj_set_size(btn, 40, 34);
    lv_obj_set_style_radius(btn, M3_CORNER_FULL, 0);
    lv_obj_set_style_bg_color(btn, th->surface_high, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    m3_attach_ripple(btn, th->primary, LV_OPA_30);
    lv_obj_center(make_lbl(btn, icon, &font_icon_20, th->on_surface));
    lv_obj_add_event_cb(btn, dt_on_step, LV_EVENT_CLICKED, arg);
}

static void open_datetime_page(settings_ctx_t *ctx)
{
    dt_page_t *st = calloc(1, sizeof(*st));
    if (!st) return;
    time_t now = time(NULL);
    struct tm t;
    if (localtime_r(&now, &t)) {
        st->vals[0] = t.tm_year + 1900; st->vals[1] = t.tm_mon + 1;
        st->vals[2] = t.tm_mday;        st->vals[3] = t.tm_hour; st->vals[4] = t.tm_min;
    } else {
        st->vals[0] = 2026; st->vals[1] = 12; st->vals[2] = 4; st->vals[3] = 12; st->vals[4] = 0;
    }

    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *col = NULL;
    settings_push_subpage(ctx, "日期和时间", dt_on_pop, st, &col);

    lv_obj_t *g_ntp = m3_create_group(col, 296);
    settings_add_switch_row(g_ntp, M3_ICON_REFRESH, "自动设置时间 (NTP)", "网络校时",
                            hw_time_get_ntp(), dt_on_ntp, st, &st->sw_ntp);

    lv_obj_set_width(m3_create_section_label(col, "手动设置"), 296);

    static const char *k_names[5] = {"年", "月", "日", "时", "分"};
    lv_obj_t *g_man = m3_create_group(col, 296);
    for (int i = 0; i < 5; i++) {
        lv_obj_t *row = m3_create_group_item(g_man, 48);
        make_lbl(row, k_names[i], &font_cjk_16, th->on_surface);
        lv_obj_t *ctrl = make_hbox(row, LV_SIZE_CONTENT, LV_FLEX_ALIGN_CENTER, 6);

        st->args[i * 2]     = (dt_step_arg_t){ .page = st, .field = (int8_t)i, .delta = -1 };
        st->args[i * 2 + 1] = (dt_step_arg_t){ .page = st, .field = (int8_t)i, .delta = +1 };
        add_step_btn(ctrl, M3_ICON_MINUS, &st->args[i * 2]);
        st->val_lbl[i] = make_lbl(ctrl, "", &font_cjk_16, th->primary);
        lv_obj_set_width(st->val_lbl[i], 54);
        lv_obj_set_style_text_align(st->val_lbl[i], LV_TEXT_ALIGN_CENTER, 0);
        add_step_btn(ctrl, M3_ICON_PLUS, &st->args[i * 2 + 1]);
    }
    dt_sync_labels(st);

    lv_obj_t *apply = m3_create_pill_btn(col, M3_ICON_CHECK, "应用时间", th->primary, th->on_primary, 296, 48);
    lv_obj_add_flag(apply, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(apply, dt_on_apply, LV_EVENT_CLICKED, st);
}

/* =========================================================================
 * 1b. Hardware Self-Test Lab Subpage
 * ========================================================================= */

typedef struct { sys_hook_t hook; lv_obj_t *status_lbl; lv_timer_t *led_timer; } lab_page_t;

static void lab_set_msg(lab_page_t *st, const char *msg)
{
    if (st && st->status_lbl && lv_obj_is_valid(st->status_lbl)) lv_label_set_text(st->status_lbl, msg);
}

static void lab_tick(void *raw_ctx, const hw_snapshot_t *s)
{
    settings_ctx_t *ctx = (settings_ctx_t *)raw_ctx;
    if (!ctx || ctx->destroyed || !ctx->sys_about_state || !s) return;
    if (s->audio_test_status[0]) lab_set_msg((lab_page_t *)ctx->sys_about_state, s->audio_test_status);
}

static void lab_on_beep(lv_event_t *e)    { hw_haptic_tap(); hw_audio_beep();      lab_set_msg(lv_event_get_user_data(e), "已播放测试音"); }
static void lab_on_recplay(lv_event_t *e) { hw_haptic_tap(); hw_audio_rec_play();  lab_set_msg(lv_event_get_user_data(e), "正在录播自检..."); }
static void lab_on_vibe(lv_event_t *e)    { hw_haptic_confirm();                   lab_set_msg(lv_event_get_user_data(e), "已触发震动马达"); }
static void lab_led_restore(lv_timer_t *timer)
{
    lab_page_t *st = lv_timer_get_user_data(timer);
    st->led_timer = NULL;
    hw_led_state("idle");
    lab_set_msg(st, "灯效测试完成");
}

static void lab_on_led(lv_event_t *e)
{
    lab_page_t *st = lv_event_get_user_data(e);
    if(st->led_timer) lv_timer_delete(st->led_timer);
    hw_haptic_tap();
    hw_led_state("test");
    st->led_timer = lv_timer_create(lab_led_restore, 2000, st);
    lv_timer_set_repeat_count(st->led_timer, 1);
    lab_set_msg(st, "灯效测试 · 2 秒后恢复");
}

static void lab_on_pop(void *user)
{
    lab_page_t *st = (lab_page_t *)user;
    if (!st) return;
    if(st->led_timer) {
        lv_timer_delete(st->led_timer);
        hw_led_state("idle");
    }
    hook_pop(&st->hook, st);
    free(st);
}

static void add_lab_tile(lv_obj_t *row, const char *icon, const char *title, lv_event_cb_t cb, lab_page_t *st)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *card = m3_create_card(row, 144, 86, M3_CORNER_CARD);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, 6, 0);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    m3_attach_ripple(card, th->primary, LV_OPA_20);
    make_lbl(card, icon, &font_icon_26, th->primary);
    make_lbl(card, title, &font_cjk_16, th->on_surface);
    lv_obj_add_event_cb(card, cb, LV_EVENT_CLICKED, st);
}

static void open_hw_lab_page(settings_ctx_t *ctx)
{
    lab_page_t *st = calloc(1, sizeof(*st));
    if (!st) return;
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *col = NULL;
    settings_push_subpage(ctx, "硬件自检", lab_on_pop, st, &col);
    hook_push(&st->hook, ctx, lab_tick, st);

    lv_obj_t *r1 = make_hbox(col, 296, LV_FLEX_ALIGN_SPACE_BETWEEN, 0);
    add_lab_tile(r1, M3_ICON_VOLUME,    "测试音",   lab_on_beep,    st);
    add_lab_tile(r1, M3_ICON_MIC,       "录播自检", lab_on_recplay, st);
    lv_obj_t *r2 = make_hbox(col, 296, LV_FLEX_ALIGN_SPACE_BETWEEN, 0);
    add_lab_tile(r2, M3_ICON_VIBRATE,   "震动测试", lab_on_vibe,    st);
    add_lab_tile(r2, M3_ICON_LIGHTBULB, "灯效测试", lab_on_led,     st);

    lv_obj_t *card = m3_create_card(col, 296, LV_SIZE_CONTENT, M3_CORNER_CARD);
    lv_obj_set_style_pad_all(card, 12, 0);
    st->status_lbl = make_lbl(card, "点击上方项目进行硬件自检", &font_cjk_14, th->on_surface_variant);
    lv_obj_set_width(st->status_lbl, 272);
    lv_label_set_long_mode(st->status_lbl, LV_LABEL_LONG_WRAP);
}

/* =========================================================================
 * 1. System Hub (settings_open_system)
 * ========================================================================= */

typedef struct {
    sys_hook_t hook;
    lv_obj_t *val_dt, *val_ota, *sw_ssh, *sw_adb;
} sys_page_t;

static void sys_sync(sys_page_t *st)
{
    if (!st) return;
    if (st->val_dt && lv_obj_is_valid(st->val_dt))
        lv_label_set_text(st->val_dt, hw_time_get_ntp() ? "自动" : "手动");
    if (st->val_ota && lv_obj_is_valid(st->val_ota)) {
        hw_ota_status_t ota;
        hw_ota_get_status(&ota);
        const char *tag = "";
        if (strcmp(ota.state, "available") == 0) tag = "新版本";
        else if (strcmp(ota.state, "reboot_required") == 0) tag = "需重启";
        else if (strcmp(ota.state, "downloading") == 0 || strcmp(ota.state, "installing") == 0) tag = "更新中";
        lv_label_set_text(st->val_ota, tag);
    }
    if (st->sw_ssh && lv_obj_is_valid(st->sw_ssh)) {
        bool en = hw_ssh_is_enabled();
        if (lv_obj_has_state(st->sw_ssh, LV_STATE_CHECKED) != en) m3_switch_set_checked(st->sw_ssh, en, false);
    }
    if (st->sw_adb && lv_obj_is_valid(st->sw_adb)) {
        hw_usb_config_t u;
        hw_usb_get_config(&u);
        if (lv_obj_has_state(st->sw_adb, LV_STATE_CHECKED) != u.adb) m3_switch_set_checked(st->sw_adb, u.adb, false);
    }
}

static void sys_tick(void *raw_ctx, const hw_snapshot_t *s)
{
    (void)s;
    settings_ctx_t *ctx = (settings_ctx_t *)raw_ctx;
    if (!ctx || ctx->destroyed || !ctx->sys_about_state) return;
    sys_sync((sys_page_t *)ctx->sys_about_state);
}

static void sys_on_dt(lv_event_t *e)  { hw_haptic_tap(); open_datetime_page((settings_ctx_t *)lv_event_get_user_data(e)); }
static void sys_on_ota(lv_event_t *e) { hw_haptic_tap(); settings_open_ota((settings_ctx_t *)lv_event_get_user_data(e)); }
static void sys_on_lab(lv_event_t *e) { hw_haptic_tap(); open_hw_lab_page((settings_ctx_t *)lv_event_get_user_data(e)); }

static void sys_on_ssh(lv_event_t *e)
{
    sys_page_t *st = (sys_page_t *)lv_event_get_user_data(e);
    if (!st) return;
    hw_haptic_tap();
    hw_ssh_set_enabled(!hw_ssh_is_enabled());
    if (st->sw_ssh && lv_obj_is_valid(st->sw_ssh)) m3_switch_set_checked(st->sw_ssh, hw_ssh_is_enabled(), true);
}

static void sys_on_adb(lv_event_t *e)
{
    sys_page_t *st = (sys_page_t *)lv_event_get_user_data(e);
    if (!st) return;
    hw_usb_config_t u;
    hw_usb_get_config(&u);
    bool next = !u.adb;
    hw_haptic_tap();
    hw_usb_set_adb(next);
    if (st->sw_adb && lv_obj_is_valid(st->sw_adb)) m3_switch_set_checked(st->sw_adb, next, true);
}

static void sys_on_pop(void *user)
{
    sys_page_t *st = (sys_page_t *)user;
    if (!st) return;
    hook_pop(&st->hook, st);
    free(st);
}

void settings_open_system(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    sys_page_t *st = calloc(1, sizeof(*st));
    if (!st) return;

    lv_obj_t *col = NULL;
    settings_push_subpage(ctx, "系统", sys_on_pop, st, &col);
    hook_push(&st->hook, ctx, sys_tick, st);

    lv_obj_t *g_nav = m3_create_group(col, 296);
    settings_add_nav_row(g_nav, M3_ICON_REFRESH, "日期和时间", "", sys_on_dt,  ctx, &st->val_dt);
    settings_add_nav_row(g_nav, M3_ICON_UPDATE,  "系统更新",   "", sys_on_ota, ctx, &st->val_ota);
    settings_add_nav_row(g_nav, M3_ICON_TUNE,    "硬件自检",   "", sys_on_lab, ctx, NULL);

    lv_obj_set_width(m3_create_section_label(col, "开发者选项"), 296);

    hw_usb_config_t u;
    hw_usb_get_config(&u);
    lv_obj_t *g_dev = m3_create_group(col, 296);
    settings_add_switch_row(g_dev, M3_ICON_SHIELD, "SSH 调试", "远程终端访问",
                            hw_ssh_is_enabled(), sys_on_ssh, st, &st->sw_ssh);
    settings_add_switch_row(g_dev, M3_ICON_USB, "USB 调试 (ADB)", "ADB 命令行调试",
                            u.adb, sys_on_adb, st, &st->sw_adb);
    sys_sync(st);
}

/* =========================================================================
 * 2. GitHub Releases OTA Subpage (settings_open_ota)
 * ========================================================================= */

typedef enum { OTA_ACT_CHECK = 0, OTA_ACT_INSTALL, OTA_ACT_REBOOT, OTA_ACT_BUSY } ota_action_t;

typedef struct {
    sys_hook_t hook;
    lv_obj_t *badge_icon, *status_lbl, *bar, *notes_card, *notes_lbl;
    lv_obj_t *action_btn, *btn_icon, *btn_lbl;
    ota_action_t action;
    hw_ota_status_t last_ota;
    bool initialized;
} ota_page_t;

static void ota_refresh(ota_page_t *st)
{
    if (!st || !st->status_lbl || !lv_obj_is_valid(st->status_lbl)) return;
    hw_ota_status_t ota;
    hw_ota_get_status(&ota);
    if (st->initialized && memcmp(&ota, &st->last_ota, sizeof(ota)) == 0) return;
    st->last_ota = ota;
    st->initialized = true;

    const m3_theme_t *th = m3_theme_get();
    char line[288];
    bool show_bar = false;
    int pct = ota.progress_pct < 0 ? 0 : (ota.progress_pct > 100 ? 100 : ota.progress_pct);
    lv_color_t st_col = th->on_surface;
    const char *b_icon = M3_ICON_REFRESH, *b_text = "检查更新", *hero_ic = M3_ICON_UPDATE;
    st->action = OTA_ACT_CHECK;

    if (strcmp(ota.state, "available") == 0) {
        snprintf(line, sizeof(line), "发现新版本 %s", ota.latest_build);
        st_col = th->primary; b_icon = M3_ICON_UPDATE; b_text = "下载并安装"; st->action = OTA_ACT_INSTALL;
    } else if (strcmp(ota.state, "downloading") == 0) {
        snprintf(line, sizeof(line), "正在下载 %d%%", pct);
        st_col = th->primary; show_bar = true; b_icon = M3_ICON_UPDATE; b_text = "正在下载..."; st->action = OTA_ACT_BUSY;
    } else if (strcmp(ota.state, "verifying") == 0) {
        snprintf(line, sizeof(line), "正在校验更新包 %d%%", pct);
        st_col = th->primary; show_bar = true; b_icon = M3_ICON_SHIELD; b_text = "正在校验..."; st->action = OTA_ACT_BUSY;
    } else if (strcmp(ota.state, "installing") == 0) {
        snprintf(line, sizeof(line), "正在刷写备槽");
        st_col = th->primary; show_bar = true; b_icon = M3_ICON_UPDATE; b_text = "正在安装..."; st->action = OTA_ACT_BUSY;
    } else if (strcmp(ota.state, "reboot_required") == 0) {
        snprintf(line, sizeof(line), "更新完成，需重启");
        st_col = th->primary; hero_ic = M3_ICON_CHECK_CIRCLE;
        b_icon = M3_ICON_RESTART; b_text = "立即重启"; st->action = OTA_ACT_REBOOT;
    } else if (strcmp(ota.state, "checking") == 0) {
        snprintf(line, sizeof(line), "正在检查更新...");
        b_text = "正在检查..."; st->action = OTA_ACT_BUSY;
    } else if (strcmp(ota.state, "error") == 0) {
        snprintf(line, sizeof(line), "%s", ota.message[0] ? ota.message : "检查更新失败");
        st_col = th->error;
    } else {
        snprintf(line, sizeof(line), "已是最新版本");
        hero_ic = M3_ICON_CHECK_CIRCLE;
    }

    lv_label_set_text(st->badge_icon, hero_ic);
    lv_label_set_text(st->status_lbl, line);
    lv_obj_set_style_text_color(st->status_lbl, st_col, 0);

    if (show_bar) { lv_obj_remove_flag(st->bar, LV_OBJ_FLAG_HIDDEN); lv_bar_set_value(st->bar, pct, LV_ANIM_ON); }
    else          { lv_obj_add_flag(st->bar, LV_OBJ_FLAG_HIDDEN); }

    if (ota.notes[0]) { lv_label_set_text(st->notes_lbl, ota.notes); lv_obj_remove_flag(st->notes_card, LV_OBJ_FLAG_HIDDEN); }
    else              { lv_obj_add_flag(st->notes_card, LV_OBJ_FLAG_HIDDEN); }

    lv_color_t bg = (st->action == OTA_ACT_BUSY) ? th->surface_high : th->primary;
    lv_color_t fg = (st->action == OTA_ACT_BUSY) ? th->on_surface_variant : th->on_primary;
    lv_obj_set_style_bg_color(st->action_btn, bg, 0);
    lv_label_set_text(st->btn_icon, b_icon); lv_obj_set_style_text_color(st->btn_icon, fg, 0);
    lv_label_set_text(st->btn_lbl,  b_text); lv_obj_set_style_text_color(st->btn_lbl,  fg, 0);
}

static void ota_tick(void *raw_ctx, const hw_snapshot_t *s)
{
    (void)s;
    settings_ctx_t *ctx = (settings_ctx_t *)raw_ctx;
    if (!ctx || ctx->destroyed || !ctx->sys_about_state) return;
    ota_refresh((ota_page_t *)ctx->sys_about_state);
}

static void ota_on_action(lv_event_t *e)
{
    ota_page_t *st = (ota_page_t *)lv_event_get_user_data(e);
    if (!st || st->action == OTA_ACT_BUSY) return;
    hw_haptic_confirm();
    if (st->action == OTA_ACT_CHECK) {
        hw_ota_check();
        hw_post_notice("正在检查系统更新");
    } else if (st->action == OTA_ACT_INSTALL) {
        hw_ota_install();
        hw_post_notice("开始下载并安装更新");
    } else if (st->action == OTA_ACT_REBOOT) {
        if (st->hook.ctx && st->hook.ctx->host && st->hook.ctx->host->request_power)
            st->hook.ctx->host->request_power(HW_POWER_REBOOT);
        else
            hw_power_action(HW_POWER_REBOOT);
    }
}

static void ota_on_pop(void *user)
{
    ota_page_t *st = (ota_page_t *)user;
    if (!st) return;
    hook_pop(&st->hook, st);
    free(st);
}

void settings_open_ota(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    ota_page_t *st = calloc(1, sizeof(*st));
    if (!st) return;

    const m3_theme_t *th = m3_theme_get();
    hw_build_info_t bi;
    hw_build_get_info(&bi);

    lv_obj_t *col = NULL;
    settings_push_subpage(ctx, "系统更新", ota_on_pop, st, &col);
    hook_push(&st->hook, ctx, ota_tick, st);

    lv_obj_t *hero = m3_create_card(col, 296, LV_SIZE_CONTENT, M3_CORNER_CARD);
    lv_obj_set_flex_flow(hero, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(hero, 16, 0);
    lv_obj_set_style_pad_row(hero, 10, 0);

    lv_obj_t *top = make_hbox(hero, LV_PCT(100), LV_FLEX_ALIGN_START, 12);
    lv_obj_t *badge = m3_create_clean_obj(top);
    lv_obj_set_size(badge, 42, 42);
    lv_obj_set_style_radius(badge, M3_CORNER_FULL, 0);
    lv_obj_set_style_bg_color(badge, th->primary_container, 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    st->badge_icon = make_lbl(badge, M3_ICON_UPDATE, &font_icon_20, th->on_primary_container);
    lv_obj_center(st->badge_icon);

    lv_obj_t *meta = m3_create_clean_obj(top);
    lv_obj_set_flex_grow(meta, 1);
    lv_obj_set_height(meta, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(meta, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(meta, 2, 0);
    make_lbl(meta, bi.os_name[0]  ? bi.os_name  : SOGOU_OS_NAME,  &font_cjk_16, th->on_surface);
    lv_obj_t *bid = make_lbl(meta, bi.build_id[0] ? bi.build_id : SOGOU_BUILD_ID, &font_cjk_14, th->on_surface_variant);
    lv_obj_set_width(bid, LV_PCT(100));
    lv_label_set_long_mode(bid, LV_LABEL_LONG_DOT);

    st->status_lbl = make_lbl(hero, "", &font_cjk_16, th->on_surface);
    lv_obj_set_width(st->status_lbl, LV_PCT(100));
    lv_label_set_long_mode(st->status_lbl, LV_LABEL_LONG_WRAP);

    st->bar = lv_bar_create(hero);
    lv_obj_set_size(st->bar, 264, 10);
    lv_bar_set_range(st->bar, 0, 100);
    lv_obj_set_style_radius(st->bar, M3_CORNER_FULL, LV_PART_MAIN);
    lv_obj_set_style_bg_color(st->bar, th->surface_high, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(st->bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(st->bar, M3_CORNER_FULL, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(st->bar, th->primary, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(st->bar, LV_OPA_COVER, LV_PART_INDICATOR);

    st->notes_card = m3_create_card(col, 296, LV_SIZE_CONTENT, M3_CORNER_CARD);
    lv_obj_set_flex_flow(st->notes_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(st->notes_card, 14, 0);
    lv_obj_set_style_pad_row(st->notes_card, 6, 0);
    make_lbl(st->notes_card, "更新日志", &font_cjk_14, th->primary);
    st->notes_lbl = make_lbl(st->notes_card, "", &font_cjk_14, th->on_surface);
    lv_obj_set_width(st->notes_lbl, 268);
    lv_label_set_long_mode(st->notes_lbl, LV_LABEL_LONG_WRAP);

    st->action_btn = make_hbox(col, 296, LV_FLEX_ALIGN_CENTER, 8);
    lv_obj_set_height(st->action_btn, 48);
    lv_obj_set_style_radius(st->action_btn, M3_CORNER_FULL, 0);
    lv_obj_set_style_bg_opa(st->action_btn, LV_OPA_COVER, 0);
    lv_obj_add_flag(st->action_btn, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    m3_attach_ripple(st->action_btn, th->on_primary, LV_OPA_30);
    st->btn_icon = make_lbl(st->action_btn, "", &font_icon_20, th->on_primary);
    st->btn_lbl  = make_lbl(st->action_btn, "", &font_cjk_16,  th->on_primary);
    lv_obj_add_event_cb(st->action_btn, ota_on_action, LV_EVENT_CLICKED, st);

    ota_refresh(st);
}

/* =========================================================================
 * 3. About Device + Version (Read-Only) + Identifiers Subpages
 * ========================================================================= */

static void version_info_row(lv_obj_t *group, const char *title, const char *value)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *row = m3_create_group_item(group, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_hor(row, 14, 0);
    lv_obj_set_style_pad_ver(row, 12, 0);
    lv_obj_set_style_pad_row(row, 6, 0);
    make_lbl(row, title, &font_cjk_14, th->on_surface_variant);
    lv_obj_t *label = make_lbl(row, value, &font_cjk_14, th->on_surface);
    lv_obj_set_width(label, 268);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
}

static void open_version_page(settings_ctx_t *ctx)
{
    hw_build_info_t bi;
    hw_identifiers_t id;
    hw_build_get_info(&bi);
    hw_identifiers_get(&id);

    lv_obj_t *col = NULL;
    settings_push_subpage(ctx, "版本", NULL, NULL, &col);
    lv_obj_t *grp = m3_create_group(col, 296);
    version_info_row(grp, "系统版本", bi.os_name[0] ? bi.os_name : SOGOU_OS_NAME);
    version_info_row(grp, "基础系统", bi.base_system);
    version_info_row(grp, "内核版本", bi.kernel_ver[0] ? bi.kernel_ver : "--");
    version_info_row(grp, "版本号", bi.build_id[0] ? bi.build_id : SOGOU_BUILD_ID);
    version_info_row(grp, "当前槽位", id.rauc_slot[0] ? id.rauc_slot : "--");
}

typedef struct {
    sys_hook_t hook;
    lv_obj_t *val_ip, *val_wmac, *val_bmac, *val_uptime;
} id_page_t;

static void id_sync(id_page_t *st)
{
    if (!st) return;
    hw_identifiers_t id;
    hw_identifiers_get(&id);
    char up[32];
    snprintf(up, sizeof(up), "%lluh %llum",
             (unsigned long long)(id.uptime_sec / 3600ULL),
             (unsigned long long)((id.uptime_sec % 3600ULL) / 60ULL));
    if (st->val_ip     && lv_obj_is_valid(st->val_ip))     lv_label_set_text(st->val_ip,     id.wifi_ip[0]  ? id.wifi_ip  : "未连接");
    if (st->val_wmac   && lv_obj_is_valid(st->val_wmac))   lv_label_set_text(st->val_wmac,   id.wifi_mac[0] ? id.wifi_mac : "--");
    if (st->val_bmac   && lv_obj_is_valid(st->val_bmac))   lv_label_set_text(st->val_bmac,   id.bt_mac[0]   ? id.bt_mac   : "--");
    if (st->val_uptime && lv_obj_is_valid(st->val_uptime)) lv_label_set_text(st->val_uptime, up);
}

static void id_tick(void *raw_ctx, const hw_snapshot_t *s)
{
    (void)s;
    settings_ctx_t *ctx = (settings_ctx_t *)raw_ctx;
    if (!ctx || ctx->destroyed || !ctx->sys_about_state) return;
    id_sync((id_page_t *)ctx->sys_about_state);
}

static void id_on_pop(void *user)
{
    id_page_t *st = (id_page_t *)user;
    if (!st) return;
    hook_pop(&st->hook, st);
    free(st);
}

static void open_identifiers_page(settings_ctx_t *ctx)
{
    id_page_t *st = calloc(1, sizeof(*st));
    if (!st) return;
    lv_obj_t *col = NULL;
    settings_push_subpage(ctx, "设备标识符", id_on_pop, st, &col);
    hook_push(&st->hook, ctx, id_tick, st);

    lv_obj_t *grp = m3_create_group(col, 296);
    settings_add_info_row(grp, "WLAN IP",   "--", &st->val_ip);
    settings_add_info_row(grp, "WLAN MAC",  "--", &st->val_wmac);
    settings_add_info_row(grp, "蓝牙地址",   "--", &st->val_bmac);
    settings_add_info_row(grp, "已运行时间", "--", &st->val_uptime);
    id_sync(st);
}

static void about_on_version(lv_event_t *e) { hw_haptic_tap(); open_version_page((settings_ctx_t *)lv_event_get_user_data(e)); }
static void about_on_ids(lv_event_t *e)     { hw_haptic_tap(); open_identifiers_page((settings_ctx_t *)lv_event_get_user_data(e)); }

void settings_open_about(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    hw_build_info_t bi;
    hw_build_get_info(&bi);

    lv_obj_t *col = NULL;
    settings_push_subpage(ctx, "关于本机", NULL, NULL, &col);

    lv_obj_t *g_info = m3_create_group(col, 296);
    settings_add_info_row(g_info, "设备名称", "Sogou E1", NULL);
    settings_add_info_row(g_info, "型号",     "Sogou E1", NULL);
    settings_add_info_row(g_info, "序列号",   bi.serial[0] ? bi.serial : "--", NULL);

    lv_obj_t *g_nav = m3_create_group(col, 296);
    settings_add_nav_row(g_nav, M3_ICON_SHIELD,   "版本",       bi.os_name[0] ? bi.os_name : SOGOU_OS_NAME,
                         about_on_version, ctx, NULL);
    settings_add_nav_row(g_nav, M3_ICON_SETTINGS, "设备标识符", "",
                         about_on_ids,     ctx, NULL);
}
