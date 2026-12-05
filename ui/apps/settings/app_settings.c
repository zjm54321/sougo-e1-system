#include "settings_internal.h"

/* =========================================================================
 * Shared Wear OS 6 / Android 16 Material 3 Expressive Page & Row Builders
 * (Zero top-left back buttons — interactive left-edge swipe pops subpages!)
 * ========================================================================= */

static lv_obj_t *create_scroll_col(lv_obj_t *page, const char *title)
{
    const m3_theme_t *th = m3_theme_get();

    lv_obj_t *col = m3_create_clean_obj(page);
    lv_obj_set_size(col, SOGOU_SCREEN_W, SOGOU_SCREEN_H);
    lv_obj_set_style_bg_color(col, th->bg, 0);
    lv_obj_set_style_bg_opa(col, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(col, 14, 0);
    lv_obj_set_style_pad_bottom(col, 26, 0);
    lv_obj_set_style_pad_left(col, 12, 0);
    lv_obj_set_style_pad_right(col, 12, 0);
    lv_obj_set_style_pad_row(col, 10, 0);
    lv_obj_add_flag(col, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_scroll_dir(col, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(col, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_bg_color(col, th->primary, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(col, LV_OPA_60, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(col, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(col, M3_CORNER_FULL, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(col, 2, LV_PART_SCROLLBAR);

    lv_obj_t *hdr = lv_label_create(col);
    lv_label_set_text(hdr, title);
    lv_obj_set_style_text_font(hdr, &font_cjk_20, 0);
    lv_obj_set_style_text_color(hdr, th->on_surface, 0);
    lv_obj_set_style_pad_bottom(hdr, 4, 0);

    return col;
}

lv_obj_t *settings_push_subpage(settings_ctx_t *ctx, const char *title,
                                void (*on_pop)(void *), void *user,
                                lv_obj_t **out_col)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *page = m3_create_clean_obj(ctx->root);
    lv_obj_set_size(page, SOGOU_SCREEN_W, SOGOU_SCREEN_H);
    lv_obj_set_style_bg_color(page, th->bg, 0);
    lv_obj_set_style_bg_opa(page, LV_OPA_COVER, 0);
    lv_obj_add_flag(page, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);

    lv_obj_t *col = create_scroll_col(page, title);
    if (out_col) *out_col = col;
    shell_app_push_page(page, on_pop, user);
    return page;
}

lv_obj_t *settings_add_nav_row(lv_obj_t *group, const char *icon,
                               const char *title, const char *value,
                               lv_event_cb_t cb, void *user,
                               lv_obj_t **out_val_lbl)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *row = m3_create_group_item(group, 54);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(row, 14, 0);
    lv_obj_set_style_pad_right(row, 12, 0);
    lv_obj_set_style_pad_column(row, 10, 0);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    m3_attach_ripple(row, th->primary, LV_OPA_20);

    if (icon && icon[0]) {
        lv_obj_t *ic = lv_label_create(row);
        lv_label_set_text(ic, icon);
        lv_obj_set_style_text_font(ic, &font_icon_20, 0);
        lv_obj_set_style_text_color(ic, th->primary, 0);
        lv_obj_clear_flag(ic, LV_OBJ_FLAG_CLICKABLE);
    }

    lv_obj_t *lbl = lv_label_create(row);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, &font_cjk_16, 0);
    lv_obj_set_style_text_color(lbl, th->on_surface, 0);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_flex_grow(lbl, 1);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *val = lv_label_create(row);
    lv_label_set_text(val, value ? value : "");
    lv_obj_set_style_text_font(val, &font_cjk_14, 0);
    lv_obj_set_style_text_color(val, th->on_surface_variant, 0);
    lv_obj_clear_flag(val, LV_OBJ_FLAG_CLICKABLE);
    if (out_val_lbl) *out_val_lbl = val;

    lv_obj_t *chev = lv_label_create(row);
    lv_label_set_text(chev, M3_ICON_CHEVRON_R);
    lv_obj_set_style_text_font(chev, &font_icon_16, 0);
    lv_obj_set_style_text_color(chev, th->outline, 0);
    lv_obj_clear_flag(chev, LV_OBJ_FLAG_CLICKABLE);

    if (cb) lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, user);
    return row;
}

lv_obj_t *settings_add_switch_row(lv_obj_t *group, const char *icon,
                                  const char *title, const char *sub,
                                  bool checked, lv_event_cb_t cb, void *user,
                                  lv_obj_t **out_sw)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *row = m3_create_group_item(group, sub && sub[0] ? 64 : 56);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(row, 14, 0);
    lv_obj_set_style_pad_right(row, 12, 0);
    lv_obj_set_style_pad_column(row, 10, 0);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    m3_attach_ripple(row, th->primary, LV_OPA_20);

    if (icon && icon[0]) {
        lv_obj_t *ic = lv_label_create(row);
        lv_label_set_text(ic, icon);
        lv_obj_set_style_text_font(ic, &font_icon_20, 0);
        lv_obj_set_style_text_color(ic, th->primary, 0);
        lv_obj_clear_flag(ic, LV_OBJ_FLAG_CLICKABLE);
    }

    lv_obj_t *txt = m3_create_clean_obj(row);
    lv_obj_set_flex_grow(txt, 1);
    lv_obj_set_height(txt, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(txt, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(txt, 2, 0);
    lv_obj_clear_flag(txt, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *lbl = lv_label_create(txt);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, &font_cjk_16, 0);
    lv_obj_set_style_text_color(lbl, th->on_surface, 0);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);

    if (sub && sub[0]) {
        lv_obj_t *sl = lv_label_create(txt);
        lv_label_set_text(sl, sub);
        lv_obj_set_style_text_font(sl, &font_cjk_14, 0);
        lv_obj_set_style_text_color(sl, th->on_surface_variant, 0);
        lv_obj_clear_flag(sl, LV_OBJ_FLAG_CLICKABLE);
    }

    lv_obj_t *sw = m3_create_switch(row, checked);
    lv_obj_clear_flag(sw, LV_OBJ_FLAG_CLICKABLE);
    if (out_sw) *out_sw = sw;

    if (cb) lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, user);
    return row;
}

lv_obj_t *settings_add_info_row(lv_obj_t *group, const char *title,
                                const char *value, lv_obj_t **out_val_lbl)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *row = m3_create_group_item(group, 52);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(row, 14, 0);
    lv_obj_set_style_pad_right(row, 14, 0);

    lv_obj_t *lbl = lv_label_create(row);
    lv_label_set_text(lbl, title);
    lv_obj_set_style_text_font(lbl, &font_cjk_14, 0);
    lv_obj_set_style_text_color(lbl, th->on_surface_variant, 0);

    lv_obj_t *val = lv_label_create(row);
    lv_label_set_text(val, value ? value : "--");
    lv_obj_set_style_text_font(val, &font_cjk_14, 0);
    lv_obj_set_style_text_color(val, th->on_surface, 0);
    if (out_val_lbl) *out_val_lbl = val;
    return row;
}

/* =========================================================================
 * Main 8-Section Settings Hub
 * ========================================================================= */

static void on_open_net(lv_event_t *e)     { hw_haptic_tap(); settings_open_network((settings_ctx_t *)lv_event_get_user_data(e)); }
static void on_open_conn(lv_event_t *e)    { hw_haptic_tap(); settings_open_connected((settings_ctx_t *)lv_event_get_user_data(e)); }
static void on_open_sound(lv_event_t *e)   { hw_haptic_tap(); settings_open_sound((settings_ctx_t *)lv_event_get_user_data(e)); }
static void on_open_display(lv_event_t *e) { hw_haptic_tap(); settings_open_display((settings_ctx_t *)lv_event_get_user_data(e)); }
static void on_open_storage(lv_event_t *e) { hw_haptic_tap(); settings_open_storage((settings_ctx_t *)lv_event_get_user_data(e)); }
static void on_open_battery(lv_event_t *e) { hw_haptic_tap(); settings_open_battery((settings_ctx_t *)lv_event_get_user_data(e)); }
static void on_open_system(lv_event_t *e)  { hw_haptic_tap(); settings_open_system((settings_ctx_t *)lv_event_get_user_data(e)); }
static void on_open_about(lv_event_t *e)   { hw_haptic_tap(); settings_open_about((settings_ctx_t *)lv_event_get_user_data(e)); }

void settings_refresh_main_values(settings_ctx_t *ctx, const hw_snapshot_t *s)
{
    if (!ctx || ctx->destroyed || !s) return;
    char buf[48];

    if (ctx->val_net) {
        if (!s->wifi_enabled) lv_label_set_text(ctx->val_net, "已关闭");
        else if (s->wifi && s->wifi_ssid[0]) lv_label_set_text(ctx->val_net, "已连接");
        else lv_label_set_text(ctx->val_net, "未连接");
    }
    if (ctx->val_conn) {
        hw_usb_config_t u;
        hw_usb_get_config(&u);
        if (strcmp(u.function, "mtp") == 0) lv_label_set_text(ctx->val_conn, "文件");
        else if (strcmp(u.function, "audio") == 0) lv_label_set_text(ctx->val_conn, "音频");
        else lv_label_set_text(ctx->val_conn, s->bt_enabled ? "蓝牙" : "仅充电");
    }
    if (ctx->val_sound) {
        const char *m = (s->sound_mode == HW_SOUND_RING) ? "响铃"
                      : (s->sound_mode == HW_SOUND_VIBRATE) ? "震动" : "静音";
        lv_label_set_text(ctx->val_sound, m);
    }
    if (ctx->val_display) {
        snprintf(buf, sizeof(buf), "%d%%", s->brightness);
        lv_label_set_text(ctx->val_display, buf);
    }
    if (ctx->val_storage) {
        hw_storage_info_t st;
        hw_storage_get(&st);
        if (st.valid && st.total_bytes > 0) {
            snprintf(buf, sizeof(buf), "%.1fG可用", (double)st.free_bytes / 1073741824.0);
        } else {
            double avail = s->disk_total_gib > s->disk_used_gib ? s->disk_total_gib - s->disk_used_gib : 0.0;
            snprintf(buf, sizeof(buf), "%.1fG可用", avail);
        }
        lv_label_set_text(ctx->val_storage, buf);
    }
    if (ctx->val_battery) {
        snprintf(buf, sizeof(buf), "%d%%", s->battery >= 0 ? s->battery : 0);
        lv_label_set_text(ctx->val_battery, buf);
    }
    if (ctx->val_system) {
        lv_label_set_text(ctx->val_system, "更新");
    }
    if (ctx->val_about) {
        lv_label_set_text(ctx->val_about, "E1");
    }
}

void settings_rebuild_main(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    if (ctx->main_col) {
        lv_obj_del(ctx->main_col);
        ctx->main_col = NULL;
    }
    ctx->main_col = create_scroll_col(ctx->root, "设置");

    lv_obj_t *grp1 = m3_create_group(ctx->main_col, 296);
    settings_add_nav_row(grp1, M3_ICON_WIFI,      "网络与互联网", "", on_open_net,     ctx, &ctx->val_net);
    settings_add_nav_row(grp1, M3_ICON_BLUETOOTH, "已连接的设备", "", on_open_conn,    ctx, &ctx->val_conn);
    settings_add_nav_row(grp1, M3_ICON_VOLUME,    "提示音和震动", "", on_open_sound,   ctx, &ctx->val_sound);
    settings_add_nav_row(grp1, M3_ICON_SUN,       "显示",         "", on_open_display, ctx, &ctx->val_display);

    lv_obj_t *grp2 = m3_create_group(ctx->main_col, 296);
    settings_add_nav_row(grp2, M3_ICON_STORAGE,   "存储空间",     "", on_open_storage, ctx, &ctx->val_storage);
    settings_add_nav_row(grp2, M3_ICON_BATTERY,   "电池",         "", on_open_battery, ctx, &ctx->val_battery);
    settings_add_nav_row(grp2, M3_ICON_UPDATE,    "系统",         "", on_open_system,  ctx, &ctx->val_system);
    settings_add_nav_row(grp2, M3_ICON_SETTINGS,  "关于本机",     "", on_open_about,   ctx, &ctx->val_about);

    hw_snapshot_t s;
    hw_snapshot(&s);
    settings_refresh_main_values(ctx, &s);
}

static void *settings_create(lv_obj_t *root, const SogouAppHost *host)
{
    settings_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;
    ctx->root = root;
    ctx->host = host;

    settings_rebuild_main(ctx);

    char route[48];
    if (hw_route_take_arg(route, sizeof(route))) {
        if (strcmp(route, "network") == 0 || strcmp(route, "wifi") == 0) settings_open_wifi(ctx);
        else if (strcmp(route, "bluetooth") == 0 || strcmp(route, "bt") == 0) settings_open_bluetooth(ctx);
        else if (strcmp(route, "usb") == 0) settings_open_usb(ctx);
        else if (strcmp(route, "sound") == 0) settings_open_sound(ctx);
        else if (strcmp(route, "display") == 0) settings_open_display(ctx);
        else if (strcmp(route, "storage") == 0) settings_open_storage(ctx);
        else if (strcmp(route, "battery") == 0) settings_open_battery(ctx);
        else if (strcmp(route, "ota") == 0 || strcmp(route, "system") == 0) settings_open_ota(ctx);
        else if (strcmp(route, "about") == 0) settings_open_about(ctx);
    }
    return ctx;
}

static void settings_destroy(void *raw)
{
    settings_ctx_t *ctx = (settings_ctx_t *)raw;
    if (!ctx) return;
    ctx->destroyed = true;
    ctx->tick_net_conn = NULL;
    ctx->tick_sound_disp = NULL;
    ctx->tick_stor_batt = NULL;
    ctx->tick_sys_about = NULL;
    free(ctx);
}

static bool settings_on_key(void *raw, unsigned code, int value)
{
    (void)raw; (void)code; (void)value;
    return false;
}

static void settings_on_tick(void *raw, uint32_t now_ms)
{
    settings_ctx_t *ctx = (settings_ctx_t *)raw;
    if (!ctx || ctx->destroyed) return;
    hw_snapshot_t s;
    hw_snapshot(&s);
    if (s.revision != ctx->last_rev || (now_ms - ctx->last_poll_ms) >= 1000) {
        ctx->last_rev = s.revision;
        ctx->last_poll_ms = now_ms;
        settings_refresh_main_values(ctx, &s);
        if (ctx->tick_net_conn) ctx->tick_net_conn(ctx, &s);
        if (ctx->tick_sound_disp) ctx->tick_sound_disp(ctx, &s);
        if (ctx->tick_stor_batt) ctx->tick_stor_batt(ctx, &s);
        if (ctx->tick_sys_about) ctx->tick_sys_about(ctx, &s);
    }
}

static const SogouAppDescriptor k_settings_desc = {
    .api_version = SOGOU_APP_API_VERSION,
    .id          = "settings",
    .title       = "设置",
    .icon_glyph  = M3_ICON_SETTINGS,
    .on_create   = settings_create,
    .on_destroy  = settings_destroy,
    .on_key      = settings_on_key,
    .on_tick     = settings_on_tick,
};

const SogouAppDescriptor *sogou_app_entry(void) { return &k_settings_desc; }
