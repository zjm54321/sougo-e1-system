#include "settings_internal.h"

#define BT_MAX_DEVS 16

typedef struct {
    settings_ctx_t *ctx;
    void *prev_state;
    void (*prev_tick)(void *, const hw_snapshot_t *);
} nc_hdr_t;

static void nc_push(settings_ctx_t *ctx, nc_hdr_t *h,
                    void (*tick)(void *, const hw_snapshot_t *))
{
    h->ctx = ctx;
    h->prev_state = ctx->net_conn_state;
    h->prev_tick = ctx->tick_net_conn;
    ctx->net_conn_state = h;
    ctx->tick_net_conn = tick;
}

static void nc_on_pop(void *user)
{
    nc_hdr_t *h = (nc_hdr_t *)user;
    if (!h) return;
    settings_ctx_t *ctx = h->ctx;
    if (ctx && !ctx->destroyed && ctx->net_conn_state == h) {
        ctx->net_conn_state = h->prev_state;
        ctx->tick_net_conn = h->prev_tick;
    }
    free(h);
}

static lv_obj_t *mk_lbl(lv_obj_t *parent, const char *txt,
                        const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt ? txt : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    return l;
}

static lv_obj_t *add_section(lv_obj_t *col, const char *text)
{
    lv_obj_t *s = m3_create_section_label(col, text);
    lv_obj_set_width(s, 296);
    return s;
}

static void add_empty_row(lv_obj_t *grp, const char *text)
{
    lv_obj_t *row = m3_create_group_item(grp, 52);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    mk_lbl(row, text, &font_cjk_14, m3_theme_get()->on_surface_variant);
}

/* =========================================================================
 * 1. 网络与互联网
 * ========================================================================= */

typedef struct { nc_hdr_t hdr; lv_obj_t *wifi_val; } net_state_t;

static void net_refresh(net_state_t *st, const hw_snapshot_t *s)
{
    if (!st || !st->wifi_val || !s) return;
    if (!s->wifi_enabled) {
        lv_label_set_text(st->wifi_val, "已关闭");
    } else if (s->wifi && s->wifi_ssid[0]) {
        lv_label_set_text(st->wifi_val, s->wifi_ssid);
    } else {
        lv_label_set_text(st->wifi_val, "未连接");
    }
}

static void net_tick(void *raw, const hw_snapshot_t *s)
{
    settings_ctx_t *ctx = (settings_ctx_t *)raw;
    if (ctx && ctx->net_conn_state) net_refresh((net_state_t *)ctx->net_conn_state, s);
}

static void on_open_wifi_row(lv_event_t *e)
{
    hw_haptic_tap();
    settings_open_wifi((settings_ctx_t *)lv_event_get_user_data(e));
}

void settings_open_network(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    net_state_t *st = calloc(1, sizeof(*st));
    if (!st) return;

    lv_obj_t *col = NULL;
    nc_push(ctx, &st->hdr, net_tick);
    settings_push_subpage(ctx, "网络与互联网", nc_on_pop, st, &col);

    lv_obj_t *grp = m3_create_group(col, 296);
    settings_add_nav_row(grp, M3_ICON_WIFI, "WLAN", "未连接", on_open_wifi_row, ctx, &st->wifi_val);
    lv_label_set_long_mode(st->wifi_val, LV_LABEL_LONG_DOT);
    lv_obj_set_style_max_width(st->wifi_val, 132, 0);

    hw_snapshot_t s;
    hw_snapshot(&s);
    net_refresh(st, &s);
}

/* =========================================================================
 * 2. WLAN + WLAN 详情 + 经典对称迷你 QWERTY 键盘
 * ========================================================================= */

typedef struct {
    nc_hdr_t hdr;
    char ssid[64];
    char pass[64];
    size_t pass_len;
    bool shift;
    bool symbols;
    lv_obj_t *lbl_pass;
    lv_obj_t *caret;
    lv_obj_t *key_lbl[26];
    lv_obj_t *btn_shift;
    lv_obj_t *lbl_shift;
    lv_obj_t *btn_mode;
    lv_obj_t *lbl_mode;
} wifi_pass_state_t;

static const char k_kb_lower[27] = "qwertyuiopasdfghjklzxcvbnm";
static const char k_kb_upper[27] = "QWERTYUIOPASDFGHJKLZXCVBNM";
static const char k_kb_sym[27]   = "1234567890-/:;()@&._!?#*+=";

static void wifi_kb_sync_display(wifi_pass_state_t *pst)
{
    if (!pst || !pst->lbl_pass) return;
    const m3_theme_t *th = m3_theme_get();
    if (pst->pass_len == 0) {
        lv_label_set_text(pst->lbl_pass, "输入密码");
        lv_obj_set_style_text_color(pst->lbl_pass, th->on_surface_variant, 0);
        if (pst->caret) lv_obj_add_flag(pst->caret, LV_OBJ_FLAG_HIDDEN);
    } else {
        const char *view = pst->pass;
        if (pst->pass_len > 22) view = pst->pass + (pst->pass_len - 22);
        lv_label_set_text(pst->lbl_pass, view);
        lv_obj_set_style_text_color(pst->lbl_pass, th->on_surface, 0);
        if (pst->caret) lv_obj_remove_flag(pst->caret, LV_OBJ_FLAG_HIDDEN);
    }
}

static void wifi_kb_sync_keys(wifi_pass_state_t *pst)
{
    if (!pst) return;
    const m3_theme_t *th = m3_theme_get();
    const char *src = pst->symbols ? k_kb_sym : (pst->shift ? k_kb_upper : k_kb_lower);
    char ch[2] = { 0, 0 };
    for (int i = 0; i < 26; i++) {
        if (!pst->key_lbl[i]) continue;
        ch[0] = src[i];
        lv_label_set_text(pst->key_lbl[i], ch);
    }
    if (pst->btn_shift && pst->lbl_shift) {
        bool active = !pst->symbols && pst->shift;
        lv_obj_set_style_bg_color(pst->btn_shift, active ? th->primary_container : th->surface_high, 0);
        lv_obj_set_style_text_color(pst->lbl_shift, active ? th->on_primary_container : th->on_surface, 0);
    }
    if (pst->btn_mode && pst->lbl_mode) {
        lv_label_set_text(pst->lbl_mode, pst->symbols ? "ABC" : "123");
        lv_obj_set_style_bg_color(pst->btn_mode, pst->symbols ? th->primary_container : th->surface_high, 0);
        lv_obj_set_style_text_color(pst->lbl_mode, pst->symbols ? th->on_primary_container : th->on_surface, 0);
    }
}

static void on_wifi_kb_char(lv_event_t *e)
{
    wifi_pass_state_t *pst = (wifi_pass_state_t *)lv_event_get_user_data(e);
    if (!pst) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e));
    if (idx < 0 || idx >= 26) return;
    hw_haptic_tap();
    if (pst->pass_len + 1 < sizeof(pst->pass)) {
        const char *src = pst->symbols ? k_kb_sym : (pst->shift ? k_kb_upper : k_kb_lower);
        pst->pass[pst->pass_len++] = src[idx];
        pst->pass[pst->pass_len] = 0;
        wifi_kb_sync_display(pst);
    }
}

static void on_wifi_kb_shift(lv_event_t *e)
{
    wifi_pass_state_t *pst = (wifi_pass_state_t *)lv_event_get_user_data(e);
    if (!pst) return;
    hw_haptic_tap();
    if (pst->symbols) {
        pst->symbols = false;
        pst->shift = true;
    } else {
        pst->shift = !pst->shift;
    }
    wifi_kb_sync_keys(pst);
}

static void on_wifi_kb_mode(lv_event_t *e)
{
    wifi_pass_state_t *pst = (wifi_pass_state_t *)lv_event_get_user_data(e);
    if (!pst) return;
    hw_haptic_tap();
    pst->symbols = !pst->symbols;
    wifi_kb_sync_keys(pst);
}

static void on_wifi_kb_space(lv_event_t *e)
{
    wifi_pass_state_t *pst = (wifi_pass_state_t *)lv_event_get_user_data(e);
    if (!pst) return;
    hw_haptic_tap();
    if (pst->pass_len + 1 < sizeof(pst->pass)) {
        pst->pass[pst->pass_len++] = ' ';
        pst->pass[pst->pass_len] = 0;
        wifi_kb_sync_display(pst);
    }
}

static void on_wifi_kb_bksp(lv_event_t *e)
{
    wifi_pass_state_t *pst = (wifi_pass_state_t *)lv_event_get_user_data(e);
    if (!pst) return;
    hw_haptic_tap();
    if (pst->pass_len > 0) {
        pst->pass[--pst->pass_len] = 0;
        wifi_kb_sync_display(pst);
    }
}

static void on_wifi_pass_submit(lv_event_t *e)
{
    wifi_pass_state_t *pst = (wifi_pass_state_t *)lv_event_get_user_data(e);
    if (!pst) return;
    hw_haptic_confirm();
    hw_wifi_connect(pst->ssid, pst->pass);
    shell_request_back();
}

static lv_obj_t *mk_kb_key(lv_obj_t *row, int32_t w, int32_t h, int32_t radius,
                           lv_color_t bg, lv_color_t fg, const lv_font_t *font,
                           const char *text, lv_obj_t **out_lbl)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *btn = m3_create_clean_obj(row);
    if (w > 0) {
        lv_obj_set_size(btn, w, h);
    } else {
        lv_obj_set_size(btn, 0, h);
        lv_obj_set_flex_grow(btn, 1);
    }
    lv_obj_set_style_radius(btn, radius, 0);
    lv_obj_set_style_bg_color(btn, bg, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(btn, 14, 0);
    lv_obj_set_style_bg_color(btn, th->primary, LV_STATE_PRESSED);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text ? text : "");
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, fg, 0);
    lv_obj_center(lbl);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    if (out_lbl) *out_lbl = lbl;
    return btn;
}

static void open_wifi_password(settings_ctx_t *ctx, const char *ssid)
{
    if (!ctx || ctx->destroyed || !ssid || !ssid[0]) return;
    wifi_pass_state_t *pst = calloc(1, sizeof(*pst));
    if (!pst) return;
    snprintf(pst->ssid, sizeof(pst->ssid), "%s", ssid);

    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *col = NULL;
    nc_push(ctx, &pst->hdr, NULL);
    settings_push_subpage(ctx, pst->ssid, nc_on_pop, pst, &col);

    lv_obj_set_style_pad_top(col, 8, 0);
    lv_obj_set_style_pad_bottom(col, 10, 0);
    lv_obj_set_style_pad_hor(col, 6, 0);
    lv_obj_set_style_pad_row(col, 6, 0);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *hdr_lbl = lv_obj_get_child(col, 0);
    if (hdr_lbl) {
        lv_obj_set_style_text_font(hdr_lbl, &font_cjk_16, 0);
        lv_obj_set_width(hdr_lbl, 260);
        lv_obj_set_style_text_align(hdr_lbl, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(hdr_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_pad_bottom(hdr_lbl, 0, 0);
    }

    /* Compact top password preview capsule */
    lv_obj_t *caps = m3_create_clean_obj(col);
    lv_obj_set_size(caps, 292, 40);
    lv_obj_set_style_radius(caps, 20, 0);
    lv_obj_set_style_clip_corner(caps, true, 0);
    lv_obj_set_style_bg_color(caps, th->surface, 0);
    lv_obj_set_style_bg_opa(caps, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(caps, 1, 0);
    lv_obj_set_style_border_color(caps, th->outline_variant, 0);
    lv_obj_set_style_pad_left(caps, 14, 0);
    lv_obj_set_style_pad_right(caps, 14, 0);
    lv_obj_set_style_pad_column(caps, 8, 0);
    lv_obj_set_layout(caps, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(caps, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(caps, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    mk_lbl(caps, M3_ICON_LOCK, &font_icon_16, th->primary);

    pst->lbl_pass = mk_lbl(caps, "输入密码", &font_cjk_16, th->on_surface_variant);
    lv_label_set_long_mode(pst->lbl_pass, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_max_width(pst->lbl_pass, 224, 0);

    pst->caret = m3_create_clean_obj(caps);
    lv_obj_set_size(pst->caret, 2, 18);
    lv_obj_set_style_radius(pst->caret, 1, 0);
    lv_obj_set_style_bg_color(pst->caret, th->primary, 0);
    lv_obj_set_style_bg_opa(pst->caret, LV_OPA_COVER, 0);
    lv_obj_add_flag(pst->caret, LV_OBJ_FLAG_HIDDEN);

    /* Symmetrical 3-row mini QWERTY / symbol grid + clean bottom action row */
    lv_obj_t *kb = m3_create_clean_obj(col);
    lv_obj_set_size(kb, 308, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_top(kb, 4, 0);
    lv_obj_set_layout(kb, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(kb, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(kb, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(kb, 5, 0);

    static const struct { int start, count, width; } k_rows[3] = {
        {  0, 10, 308 },
        { 10,  9, 278 },
        { 19,  7, 218 }
    };
    for (int r = 0; r < 3; r++) {
        lv_obj_t *row = m3_create_clean_obj(kb);
        lv_obj_set_size(row, k_rows[r].width, 46);
        lv_obj_set_layout(row, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 3, 0);
        for (int i = 0; i < k_rows[r].count; i++) {
            int idx = k_rows[r].start + i;
            lv_obj_t *key = mk_kb_key(row, 0, 46, 10, th->surface, th->on_surface,
                                      &font_cjk_16, "", &pst->key_lbl[idx]);
            lv_obj_set_user_data(key, (void *)(intptr_t)idx);
            lv_obj_add_event_cb(key, on_wifi_kb_char, LV_EVENT_CLICKED, pst);
        }
    }

    /* Clean bottom action row: ⇧ | 123 | 空格 | backspace icon | 连接 */
    lv_obj_t *brow = m3_create_clean_obj(kb);
    lv_obj_set_size(brow, 292, 46);
    lv_obj_set_layout(brow, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(brow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(brow, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(brow, 5, 0);

    pst->btn_shift = mk_kb_key(brow, 40, 46, 12, th->surface_high, th->on_surface,
                               &font_cjk_16, "⇧", &pst->lbl_shift);
    lv_obj_add_event_cb(pst->btn_shift, on_wifi_kb_shift, LV_EVENT_CLICKED, pst);

    pst->btn_mode = mk_kb_key(brow, 46, 46, 12, th->surface_high, th->on_surface,
                              &font_cjk_14, "123", &pst->lbl_mode);
    lv_obj_add_event_cb(pst->btn_mode, on_wifi_kb_mode, LV_EVENT_CLICKED, pst);

    lv_obj_t *btn_space = mk_kb_key(brow, 0, 46, 12, th->surface, th->on_surface,
                                    &font_cjk_14, "空格", NULL);
    lv_obj_add_event_cb(btn_space, on_wifi_kb_space, LV_EVENT_CLICKED, pst);

    lv_obj_t *btn_bksp = mk_kb_key(brow, 44, 46, 12, th->surface_high, th->on_surface,
                                   &font_icon_20, M3_ICON_BACKSPACE, NULL);
    lv_obj_add_event_cb(btn_bksp, on_wifi_kb_bksp, LV_EVENT_CLICKED, pst);

    lv_obj_t *btn_conn = mk_kb_key(brow, 66, 46, 14, th->primary, th->on_primary,
                                   &font_cjk_14, "连接", NULL);
    lv_obj_set_style_border_width(btn_conn, 0, 0);
    lv_obj_add_event_cb(btn_conn, on_wifi_pass_submit, LV_EVENT_CLICKED, pst);

    wifi_kb_sync_keys(pst);
    wifi_kb_sync_display(pst);
}

/* =========================================================================
 * 2b. WLAN 详情子页面 (Android 16 / Wear OS 6 Network Details)
 * ========================================================================= */

typedef struct {
    nc_hdr_t hdr;
    char ssid[64];
    char mac_mode[16];
    lv_obj_t *lbl_ssid;
    lv_obj_t *lbl_status;
    lv_obj_t *val_signal;
    lv_obj_t *val_freq;
    lv_obj_t *val_sec;
    lv_obj_t *val_type;
    lv_obj_t *val_ip;
    lv_obj_t *val_gw;
    lv_obj_t *val_dns;
    lv_obj_t *val_mac_mode;
} wifi_detail_state_t;

static void format_wifi_signal(int dbm, int pct, char *buf, size_t sz)
{
    const char *tier = "一般";
    if (dbm >= -126 && dbm < 0) {
        if (dbm >= -60) tier = "极好";
        else if (dbm >= -72) tier = "良好";
        else if (dbm >= -82) tier = "一般";
        else tier = "较弱";
        snprintf(buf, sz, "%s (%d dBm)", tier, dbm);
    } else if (pct >= 0 && pct <= 100) {
        if (pct >= 75) tier = "极好";
        else if (pct >= 50) tier = "良好";
        else if (pct >= 25) tier = "一般";
        else tier = "较弱";
        snprintf(buf, sz, "%s (%d%%)", tier, pct);
    } else {
        snprintf(buf, sz, "--");
    }
}

static void format_wifi_freq(int mhz, char *buf, size_t sz)
{
    if (mhz >= 2400 && mhz < 2500) snprintf(buf, sz, "2.4 GHz");
    else if (mhz >= 4900 && mhz < 5900) snprintf(buf, sz, "5 GHz");
    else if (mhz >= 5925) snprintf(buf, sz, "6 GHz");
    else if (mhz > 0) snprintf(buf, sz, "%d MHz", mhz);
    else snprintf(buf, sz, "--");
}

static const char *mac_mode_label(const char *mode)
{
    if (mode && strcmp(mode, "random") == 0) return "随机 MAC";
    if (mode && strcmp(mode, "permanent") == 0) return "固定设备 MAC";
    return "--";
}

static lv_obj_t *add_detail_row(lv_obj_t *grp, const char *title,
                                const char *value, lv_obj_t **out_val)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *row = m3_create_group_item(grp, 48);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(row, 14, 0);
    lv_obj_set_style_pad_column(row, 8, 0);

    mk_lbl(row, title, &font_cjk_14, th->on_surface_variant);

    lv_obj_t *val = mk_lbl(row, value ? value : "--", &font_cjk_14, th->on_surface);
    lv_obj_set_flex_grow(val, 1);
    lv_obj_set_style_text_align(val, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(val, LV_LABEL_LONG_DOT);
    if (out_val) *out_val = val;
    return row;
}

static void wifi_detail_refresh(wifi_detail_state_t *dst)
{
    if (!dst) return;
    hw_wifi_detail_t d;
    hw_wifi_get_detail(&d);
    if (d.ssid[0]) snprintf(dst->ssid, sizeof(dst->ssid), "%s", d.ssid);
    snprintf(dst->mac_mode, sizeof(dst->mac_mode), "%s", d.mac_mode);

    char sig_buf[32], freq_buf[24];
    format_wifi_signal(d.signal_dbm, d.signal_pct, sig_buf, sizeof(sig_buf));
    format_wifi_freq(d.frequency_mhz, freq_buf, sizeof(freq_buf));

    lv_label_set_text(dst->lbl_ssid, dst->ssid[0] ? dst->ssid : "WLAN");
    lv_label_set_text(dst->lbl_status, d.connected ? "已连接" : "已断开");
    lv_label_set_text(dst->val_signal, d.connected ? sig_buf : "--");
    lv_label_set_text(dst->val_freq, d.connected ? freq_buf : "--");
    lv_label_set_text(dst->val_sec, d.security[0] ? d.security : "开放");
    lv_label_set_text(dst->val_type, d.network_type[0] ? d.network_type : "DHCP");
    lv_label_set_text(dst->val_ip, d.ip[0] ? d.ip : "--");
    lv_label_set_text(dst->val_gw, d.gateway[0] ? d.gateway : "--");
    lv_label_set_text(dst->val_dns, d.dns[0] ? d.dns : "--");
    lv_label_set_text(dst->val_mac_mode, mac_mode_label(dst->mac_mode));
}

static void wifi_detail_tick(void *raw, const hw_snapshot_t *s)
{
    (void)s;
    settings_ctx_t *ctx = (settings_ctx_t *)raw;
    if (ctx && ctx->net_conn_state) wifi_detail_refresh((wifi_detail_state_t *)ctx->net_conn_state);
}

static void on_wifi_mac_toggle(lv_event_t *e)
{
    wifi_detail_state_t *dst = (wifi_detail_state_t *)lv_event_get_user_data(e);
    if (!dst || !dst->ssid[0]) return;
    hw_haptic_tap();
    const char *next = (strcmp(dst->mac_mode, "random") == 0) ? "permanent" : "random";
    snprintf(dst->mac_mode, sizeof(dst->mac_mode), "%s", next);
    hw_wifi_set_mac_mode(dst->ssid, next);
    lv_label_set_text(dst->val_mac_mode, mac_mode_label(dst->mac_mode));
}

static void on_wifi_disconnect_click(lv_event_t *e)
{
    (void)e;
    hw_haptic_confirm();
    hw_wifi_disconnect();
    shell_request_back();
}

static void on_wifi_forget_click(lv_event_t *e)
{
    wifi_detail_state_t *dst = (wifi_detail_state_t *)lv_event_get_user_data(e);
    if (!dst) return;
    hw_haptic_confirm();
    if (dst->ssid[0]) hw_wifi_forget(dst->ssid);
    shell_request_back();
}

static void open_wifi_detail(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    wifi_detail_state_t *dst = calloc(1, sizeof(*dst));
    if (!dst) return;

    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *col = NULL;
    nc_push(ctx, &dst->hdr, wifi_detail_tick);
    settings_push_subpage(ctx, "WLAN 详情", nc_on_pop, dst, &col);

    /* Connected network header card */
    lv_obj_t *hdr_grp = m3_create_group(col, 296);
    lv_obj_t *hrow = m3_create_group_item(hdr_grp, 62);
    lv_obj_set_flex_align(hrow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(hrow, 12, 0);

    lv_obj_t *badge = m3_create_clean_obj(hrow);
    lv_obj_set_size(badge, 36, 36);
    lv_obj_set_style_radius(badge, M3_CORNER_FULL, 0);
    lv_obj_set_style_bg_color(badge, th->primary_container, 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_center(mk_lbl(badge, M3_ICON_WIFI, &font_icon_20, th->on_primary_container));

    lv_obj_t *htxt = m3_create_clean_obj(hrow);
    lv_obj_set_flex_grow(htxt, 1);
    lv_obj_set_height(htxt, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(htxt, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(htxt, 2, 0);
    dst->lbl_ssid = mk_lbl(htxt, "", &font_cjk_16, th->on_surface);
    lv_label_set_long_mode(dst->lbl_ssid, LV_LABEL_LONG_DOT);
    lv_obj_set_width(dst->lbl_ssid, LV_PCT(100));
    dst->lbl_status = mk_lbl(htxt, "已连接", &font_cjk_14, th->primary);

    /* Grouped M3 network telemetry card */
    lv_obj_t *info_grp = m3_create_group(col, 296);
    add_detail_row(info_grp, "信号强度", "--", &dst->val_signal);
    add_detail_row(info_grp, "频率",     "--", &dst->val_freq);
    add_detail_row(info_grp, "安全性",   "--", &dst->val_sec);
    add_detail_row(info_grp, "网络类型", "--", &dst->val_type);
    add_detail_row(info_grp, "IP 地址",  "--", &dst->val_ip);
    add_detail_row(info_grp, "网关",     "--", &dst->val_gw);
    add_detail_row(info_grp, "DNS",      "--", &dst->val_dns);

    /* Privacy (MAC Address) toggle card */
    lv_obj_t *priv_grp = m3_create_group(col, 296);
    lv_obj_t *prow = m3_create_group_item(priv_grp, 62);
    lv_obj_set_flex_align(prow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(prow, 8, 0);
    lv_obj_add_flag(prow, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    m3_attach_ripple(prow, th->primary, LV_OPA_20);

    lv_obj_t *ptxt = m3_create_clean_obj(prow);
    lv_obj_set_flex_grow(ptxt, 1);
    lv_obj_set_height(ptxt, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(ptxt, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(ptxt, 2, 0);
    mk_lbl(ptxt, "隐私 (MAC 地址)", &font_cjk_16, th->on_surface);
    dst->val_mac_mode = mk_lbl(ptxt, "固定设备 MAC", &font_cjk_14, th->primary);
    mk_lbl(prow, M3_ICON_CHEVRON_R, &font_icon_16, th->outline);
    lv_obj_add_event_cb(prow, on_wifi_mac_toggle, LV_EVENT_CLICKED, dst);

    /* Clean bottom pill actions: 断开连接 | 忘记网络 */
    lv_obj_t *acts = m3_create_clean_obj(col);
    lv_obj_set_size(acts, 296, 46);
    lv_obj_set_layout(acts, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(acts, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(acts, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(acts, 8, 0);

    lv_obj_t *btn_disc = m3_create_pill_btn(acts, NULL, "断开连接",
                                            th->surface_high, th->on_surface, 0, 46);
    lv_obj_set_flex_grow(btn_disc, 1);
    lv_obj_add_event_cb(btn_disc, on_wifi_disconnect_click, LV_EVENT_CLICKED, dst);

    lv_obj_t *btn_forget = m3_create_pill_btn(acts, NULL, "忘记网络",
                                              th->error_container, th->on_error_container, 0, 46);
    lv_obj_set_flex_grow(btn_forget, 1);
    lv_obj_add_event_cb(btn_forget, on_wifi_forget_click, LV_EVENT_CLICKED, dst);

    wifi_detail_refresh(dst);
}

typedef struct wifi_state wifi_state_t;
typedef struct { wifi_state_t *st; hw_wifi_net_t net; } wifi_row_ctx_t;

struct wifi_state {
    nc_hdr_t hdr;
    lv_obj_t *sw, *conn_sec, *conn_grp, *conn_ssid, *conn_sub, *net_grp, *scan_btn;
    bool ui_en, hw_en, last_scanning, built_list;
    char last_conn_ssid[64];
    int net_cnt;
    wifi_row_ctx_t rows[HW_MAX_WIFI_NETS];
};

static void on_wifi_detail_click(lv_event_t *e)
{
    wifi_state_t *st = (wifi_state_t *)lv_event_get_user_data(e);
    if (!st) return;
    hw_haptic_tap();
    open_wifi_detail(st->hdr.ctx);
}

static void on_wifi_net_click(lv_event_t *e)
{
    wifi_row_ctx_t *rc = (wifi_row_ctx_t *)lv_event_get_user_data(e);
    if (!rc || !rc->st) return;
    hw_haptic_tap();
    if (!rc->net.secured) {
        hw_wifi_connect(rc->net.ssid, "");
    } else {
        open_wifi_password(rc->st->hdr.ctx, rc->net.ssid);
    }
}

static void wifi_rebuild_list(wifi_state_t *st, const hw_snapshot_t *s,
                              const hw_wifi_detail_t *detail, bool force)
{
    hw_wifi_net_t raw[HW_MAX_WIFI_NETS], avail[HW_MAX_WIFI_NETS];
    int raw_n = st->ui_en ? hw_wifi_get_networks(raw, HW_MAX_WIFI_NETS) : 0;
    const char *conn_ssid = (st->ui_en && detail && detail->connected && detail->ssid[0])
                            ? detail->ssid : "";
    int n = 0;
    for (int i = 0; i < raw_n && n < HW_MAX_WIFI_NETS; i++) {
        if (conn_ssid[0] && strcmp(raw[i].ssid, conn_ssid) == 0) continue;
        if (detail && detail->connected && raw[i].connected) continue;
        avail[n++] = raw[i];
    }

    bool same = st->built_list && n == st->net_cnt &&
                s->wifi_scanning == st->last_scanning &&
                strcmp(conn_ssid, st->last_conn_ssid) == 0;
    for (int i = 0; same && i < n; i++) {
        if (memcmp(&avail[i], &st->rows[i].net, sizeof(avail[i])) != 0) same = false;
    }
    if (same && !force) return;

    st->built_list = true;
    st->net_cnt = n;
    st->last_scanning = s->wifi_scanning;
    snprintf(st->last_conn_ssid, sizeof(st->last_conn_ssid), "%s", conn_ssid);
    lv_obj_clean(st->net_grp);

    if (!st->ui_en) { add_empty_row(st->net_grp, "WLAN 已关闭"); return; }
    if (n == 0) { add_empty_row(st->net_grp, s->wifi_scanning ? "正在扫描网络..." : "暂无可用网络"); return; }

    const m3_theme_t *th = m3_theme_get();
    for (int i = 0; i < n; i++) {
        st->rows[i].st = st;
        st->rows[i].net = avail[i];

        lv_obj_t *row = m3_create_group_item(st->net_grp, 54);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 10, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
        m3_attach_ripple(row, th->primary, LV_OPA_20);

        mk_lbl(row, M3_ICON_WIFI, &font_icon_20, th->on_surface_variant);
        lv_obj_t *name = mk_lbl(row, avail[i].ssid[0] ? avail[i].ssid : "(隐藏网络)", &font_cjk_16, th->on_surface);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_flex_grow(name, 1);

        if (avail[i].secured) mk_lbl(row, M3_ICON_LOCK, &font_icon_16, th->on_surface_variant);

        char sig[20];
        snprintf(sig, sizeof(sig), "%d%%", avail[i].signal_pct);
        mk_lbl(row, sig, &font_cjk_14, th->on_surface_variant);

        lv_obj_add_event_cb(row, on_wifi_net_click, LV_EVENT_CLICKED, &st->rows[i]);
    }
}

static void wifi_refresh(wifi_state_t *st, const hw_snapshot_t *s, bool force)
{
    if (!st || !s) return;
    if (s->wifi_enabled != st->hw_en) {
        st->hw_en = s->wifi_enabled;
        st->ui_en = s->wifi_enabled;
        m3_switch_set_checked(st->sw, st->ui_en, true);
        force = true;
    }

    hw_wifi_detail_t detail;
    hw_wifi_get_detail(&detail);

    if (st->ui_en && detail.connected && detail.ssid[0]) {
        lv_obj_remove_flag(st->conn_sec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(st->conn_grp, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(st->conn_ssid, detail.ssid);
        lv_label_set_text(st->conn_sub, "已连接");
    } else {
        lv_obj_add_flag(st->conn_sec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(st->conn_grp, LV_OBJ_FLAG_HIDDEN);
    }

    if (st->ui_en) lv_obj_remove_flag(st->scan_btn, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(st->scan_btn, LV_OBJ_FLAG_HIDDEN);

    wifi_rebuild_list(st, s, &detail, force);
}

static void wifi_tick(void *raw, const hw_snapshot_t *s)
{
    settings_ctx_t *ctx = (settings_ctx_t *)raw;
    if (ctx && ctx->net_conn_state) wifi_refresh((wifi_state_t *)ctx->net_conn_state, s, false);
}

static void on_wifi_toggle(lv_event_t *e)
{
    wifi_state_t *st = (wifi_state_t *)lv_event_get_user_data(e);
    if (!st) return;
    hw_haptic_tap();
    st->ui_en = !st->ui_en;
    m3_switch_set_checked(st->sw, st->ui_en, true);
    hw_wifi_set_enabled(st->ui_en);
    if (st->ui_en) hw_wifi_scan();
    hw_snapshot_t s;
    hw_snapshot(&s);
    wifi_refresh(st, &s, true);
}

static void on_wifi_scan(lv_event_t *e) { (void)e; hw_haptic_tap(); hw_wifi_scan(); }

void settings_open_wifi(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    wifi_state_t *st = calloc(1, sizeof(*st));
    if (!st) return;

    hw_snapshot_t s;
    hw_snapshot(&s);
    st->ui_en = st->hw_en = s.wifi_enabled;

    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *col = NULL;
    nc_push(ctx, &st->hdr, wifi_tick);
    settings_push_subpage(ctx, "WLAN", nc_on_pop, st, &col);

    lv_obj_t *sw_grp = m3_create_group(col, 296);
    settings_add_switch_row(sw_grp, M3_ICON_WIFI, "启用 WLAN", NULL, st->ui_en, on_wifi_toggle, st, &st->sw);

    st->conn_sec = add_section(col, "当前已连接");
    st->conn_grp = m3_create_group(col, 296);
    lv_obj_t *crow = m3_create_group_item(st->conn_grp, 64);
    lv_obj_set_flex_align(crow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(crow, 12, 0);
    lv_obj_add_flag(crow, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    m3_attach_ripple(crow, th->primary, LV_OPA_20);

    lv_obj_t *badge = m3_create_clean_obj(crow);
    lv_obj_set_size(badge, 36, 36);
    lv_obj_set_style_radius(badge, M3_CORNER_FULL, 0);
    lv_obj_set_style_bg_color(badge, th->primary_container, 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_clear_flag(badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(mk_lbl(badge, M3_ICON_WIFI, &font_icon_20, th->on_primary_container));

    lv_obj_t *ctxt = m3_create_clean_obj(crow);
    lv_obj_set_flex_grow(ctxt, 1);
    lv_obj_set_height(ctxt, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(ctxt, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(ctxt, 2, 0);
    lv_obj_clear_flag(ctxt, LV_OBJ_FLAG_CLICKABLE);
    st->conn_ssid = mk_lbl(ctxt, "", &font_cjk_16, th->on_surface);
    lv_label_set_long_mode(st->conn_ssid, LV_LABEL_LONG_DOT);
    lv_obj_set_width(st->conn_ssid, LV_PCT(100));
    lv_obj_clear_flag(st->conn_ssid, LV_OBJ_FLAG_CLICKABLE);
    st->conn_sub = mk_lbl(ctxt, "已连接", &font_cjk_14, th->primary);
    lv_obj_clear_flag(st->conn_sub, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *chev = mk_lbl(crow, M3_ICON_CHEVRON_R, &font_icon_16, th->outline);
    lv_obj_clear_flag(chev, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(crow, on_wifi_detail_click, LV_EVENT_CLICKED, st);

    add_section(col, "可用网络");
    st->net_grp = m3_create_group(col, 296);
    st->scan_btn = m3_create_pill_btn(col, M3_ICON_REFRESH, "重新扫描",
                                      th->primary_container, th->on_primary_container, 220, 42);
    lv_obj_add_event_cb(st->scan_btn, on_wifi_scan, LV_EVENT_CLICKED, st);

    wifi_refresh(st, &s, true);
    if (st->ui_en && st->net_cnt == 0) hw_wifi_scan();
}

/* =========================================================================
 * 3. 已连接的设备
 * ========================================================================= */

typedef struct { nc_hdr_t hdr; lv_obj_t *bt_val, *usb_val; } conn_state_t;

static void conn_refresh(conn_state_t *st, const hw_snapshot_t *s)
{
    if (!st || !s) return;
    if (st->bt_val) {
        const char *bt = "已关闭";
        if (s->bt_enabled) {
            hw_bt_device_t devs[BT_MAX_DEVS];
            int n = hw_bt_get_devices(devs, BT_MAX_DEVS);
            bt = "已开启";
            for (int i = 0; i < n; i++) {
                if (devs[i].paired && devs[i].connected) { bt = "已连接"; break; }
            }
        }
        lv_label_set_text(st->bt_val, bt);
    }
    if (st->usb_val) {
        hw_usb_config_t u;
        hw_usb_get_config(&u);
        lv_label_set_text(st->usb_val,
            strcmp(u.function, "mtp") == 0 ? "文件传输" :
            strcmp(u.function, "audio") == 0 ? "电脑音频" : "仅充电");
    }
}

static void conn_tick(void *raw, const hw_snapshot_t *s)
{
    settings_ctx_t *ctx = (settings_ctx_t *)raw;
    if (ctx && ctx->net_conn_state) conn_refresh((conn_state_t *)ctx->net_conn_state, s);
}

static void on_open_bt_row(lv_event_t *e)  { hw_haptic_tap(); settings_open_bluetooth((settings_ctx_t *)lv_event_get_user_data(e)); }
static void on_open_usb_row(lv_event_t *e) { hw_haptic_tap(); settings_open_usb((settings_ctx_t *)lv_event_get_user_data(e)); }

void settings_open_connected(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    conn_state_t *st = calloc(1, sizeof(*st));
    if (!st) return;

    lv_obj_t *col = NULL;
    nc_push(ctx, &st->hdr, conn_tick);
    settings_push_subpage(ctx, "已连接的设备", nc_on_pop, st, &col);

    lv_obj_t *grp = m3_create_group(col, 296);
    settings_add_nav_row(grp, M3_ICON_BLUETOOTH, "蓝牙", "", on_open_bt_row, ctx, &st->bt_val);
    settings_add_nav_row(grp, M3_ICON_USB,       "USB",  "", on_open_usb_row, ctx, &st->usb_val);

    hw_snapshot_t s;
    hw_snapshot(&s);
    conn_refresh(st, &s);
}

/* =========================================================================
 * 4. 蓝牙
 * ========================================================================= */

typedef struct bt_state bt_state_t;
typedef struct { bt_state_t *st; hw_bt_device_t dev; } bt_item_ctx_t;

struct bt_state {
    nc_hdr_t hdr;
    lv_obj_t *sw, *pair_status, *dev_grp;
    bool ui_en, hw_en, pair_active, built_list;
    int dev_cnt;
    bt_item_ctx_t items[BT_MAX_DEVS];
};

static void on_bt_dev_toggle(lv_event_t *e)
{
    bt_item_ctx_t *it = (bt_item_ctx_t *)lv_event_get_user_data(e);
    if (!it) return;
    hw_haptic_tap();
    if (it->dev.connected) hw_bt_disconnect(it->dev.mac);
    else hw_bt_connect(it->dev.mac);
}

static void on_bt_dev_remove(lv_event_t *e)
{
    bt_item_ctx_t *it = (bt_item_ctx_t *)lv_event_get_user_data(e);
    if (!it) return;
    hw_haptic_tap();
    hw_bt_remove(it->dev.mac);
}

static void bt_rebuild_devices(bt_state_t *st, bool force)
{
    hw_bt_device_t all[BT_MAX_DEVS], paired[BT_MAX_DEVS];
    int n = 0;
    if (st->ui_en) {
        int raw_n = hw_bt_get_devices(all, BT_MAX_DEVS);
        for (int i = 0; i < raw_n && n < BT_MAX_DEVS; i++) {
            if (all[i].paired) paired[n++] = all[i];
        }
    }

    bool same = st->built_list && n == st->dev_cnt;
    for (int i = 0; same && i < n; i++) {
        if (memcmp(&paired[i], &st->items[i].dev, sizeof(paired[i])) != 0) same = false;
    }
    if (same && !force) return;

    st->built_list = true;
    st->dev_cnt = n;
    lv_obj_clean(st->dev_grp);

    if (!st->ui_en) { add_empty_row(st->dev_grp, "蓝牙已关闭"); return; }
    if (n == 0) { add_empty_row(st->dev_grp, "暂无已配对设备"); return; }

    const m3_theme_t *th = m3_theme_get();
    for (int i = 0; i < n; i++) {
        st->items[i].st = st;
        st->items[i].dev = paired[i];

        lv_obj_t *row = m3_create_group_item(st->dev_grp, 60);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_left(row, 0, 0);
        lv_obj_set_style_pad_right(row, 8, 0);
        lv_obj_set_style_pad_column(row, 6, 0);

        lv_obj_t *info = m3_create_clean_obj(row);
        lv_obj_set_flex_grow(info, 1);
        lv_obj_set_height(info, LV_PCT(100));
        lv_obj_set_style_pad_left(info, 14, 0);
        lv_obj_set_style_pad_right(info, 6, 0);
        lv_obj_set_flex_flow(info, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(info, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(info, 2, 0);
        lv_obj_add_flag(info, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
        m3_attach_ripple(info, th->primary, LV_OPA_20);

        lv_obj_t *name = mk_lbl(info, paired[i].name[0] ? paired[i].name : paired[i].mac, &font_cjk_16, th->on_surface);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_width(name, LV_PCT(100));
        mk_lbl(info, paired[i].connected ? "已连接" : "已配对", &font_cjk_14,
               paired[i].connected ? th->primary : th->on_surface_variant);
        lv_obj_add_event_cb(info, on_bt_dev_toggle, LV_EVENT_CLICKED, &st->items[i]);

        lv_obj_t *del = m3_create_clean_obj(row);
        lv_obj_set_size(del, 40, 40);
        lv_obj_set_style_radius(del, M3_CORNER_FULL, 0);
        lv_obj_set_style_bg_color(del, th->surface, 0);
        lv_obj_set_style_bg_opa(del, LV_OPA_COVER, 0);
        lv_obj_add_flag(del, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
        m3_attach_ripple(del, th->error, LV_OPA_30);
        lv_obj_center(mk_lbl(del, M3_ICON_TRASH, &font_icon_20, th->error));
        lv_obj_add_event_cb(del, on_bt_dev_remove, LV_EVENT_CLICKED, &st->items[i]);
    }
}

static void bt_refresh(bt_state_t *st, const hw_snapshot_t *s, bool force)
{
    if (!st || !s) return;
    if (s->bt_enabled != st->hw_en) {
        st->hw_en = st->ui_en = s->bt_enabled;
        if (!st->ui_en) st->pair_active = false;
        m3_switch_set_checked(st->sw, st->ui_en, true);
        force = true;
    }

    if (st->ui_en && (st->pair_active || s->bt_discoverable))
        lv_obj_remove_flag(st->pair_status, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(st->pair_status, LV_OBJ_FLAG_HIDDEN);
    bt_rebuild_devices(st, force);
}

static void bt_tick(void *raw, const hw_snapshot_t *s)
{
    settings_ctx_t *ctx = (settings_ctx_t *)raw;
    if (ctx && ctx->net_conn_state) bt_refresh((bt_state_t *)ctx->net_conn_state, s, false);
}

static void on_bt_toggle(lv_event_t *e)
{
    bt_state_t *st = (bt_state_t *)lv_event_get_user_data(e);
    if (!st) return;
    hw_haptic_tap();
    st->ui_en = !st->ui_en;
    if (!st->ui_en) st->pair_active = false;
    m3_switch_set_checked(st->sw, st->ui_en, true);
    hw_bt_set_enabled(st->ui_en);
    hw_snapshot_t s;
    hw_snapshot(&s);
    bt_refresh(st, &s, true);
}

static void on_bt_pair(lv_event_t *e)
{
    bt_state_t *st = (bt_state_t *)lv_event_get_user_data(e);
    if (!st) return;
    hw_haptic_tap();
    if (!st->ui_en) {
        st->ui_en = true;
        m3_switch_set_checked(st->sw, true, true);
        hw_bt_set_enabled(true);
    }
    st->pair_active = true;
    hw_bt_set_pair_mode(true);
    lv_obj_remove_flag(st->pair_status, LV_OBJ_FLAG_HIDDEN);
}

void settings_open_bluetooth(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    bt_state_t *st = calloc(1, sizeof(*st));
    if (!st) return;

    hw_snapshot_t s;
    hw_snapshot(&s);
    st->ui_en = st->hw_en = s.bt_enabled;

    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *col = NULL;
    nc_push(ctx, &st->hdr, bt_tick);
    settings_push_subpage(ctx, "蓝牙", nc_on_pop, st, &col);

    lv_obj_t *sw_grp = m3_create_group(col, 296);
    settings_add_switch_row(sw_grp, M3_ICON_BLUETOOTH, "启用蓝牙", NULL, st->ui_en, on_bt_toggle, st, &st->sw);

    lv_obj_t *pair_btn = m3_create_pill_btn(col, M3_ICON_BT_SEARCH, "配对新设备",
                                            th->primary, th->on_primary, 296, 46);
    lv_obj_add_event_cb(pair_btn, on_bt_pair, LV_EVENT_CLICKED, st);

    st->pair_status = mk_lbl(col, "可被附近设备发现 · 配对时将弹出 6 位确认码", &font_cjk_14, th->primary);
    lv_obj_set_width(st->pair_status, 280);
    lv_label_set_long_mode(st->pair_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(st->pair_status, LV_TEXT_ALIGN_CENTER, 0);

    add_section(col, "已配对设备");
    st->dev_grp = m3_create_group(col, 296);

    bt_refresh(st, &s, true);
}

/* =========================================================================
 * 5. USB
 * ========================================================================= */

typedef struct usb_state usb_state_t;
typedef struct { usb_state_t *st; int idx; } usb_opt_ctx_t;

struct usb_state {
    nc_hdr_t hdr;
    lv_obj_t *radios[3], *adb_sw;
    int sel;
    bool adb;
    usb_opt_ctx_t opts[3];
};

static const struct { const char *id, *label; } k_usb_modes[3] = {
    { "charge", "仅充电" },
    { "mtp",    "文件传输" },
    { "audio",  "用作电脑音频" },
};

static int usb_mode_index(const char *func)
{
    if (!func) return 0;
    if (strcmp(func, "mtp") == 0) return 1;
    if (strcmp(func, "audio") == 0) return 2;
    return 0;
}

static void usb_apply_radios(usb_state_t *st, int idx)
{
    st->sel = idx;
    for (int i = 0; i < 3; i++) m3_radio_set_selected(st->radios[i], i == idx);
}

static void on_usb_mode_click(lv_event_t *e)
{
    usb_opt_ctx_t *opt = (usb_opt_ctx_t *)lv_event_get_user_data(e);
    if (!opt || !opt->st) return;
    hw_haptic_tap();
    usb_apply_radios(opt->st, opt->idx);
    hw_usb_set_function(k_usb_modes[opt->idx].id);
}

static void on_usb_adb_toggle(lv_event_t *e)
{
    usb_state_t *st = (usb_state_t *)lv_event_get_user_data(e);
    if (!st) return;
    hw_haptic_tap();
    st->adb = !st->adb;
    m3_switch_set_checked(st->adb_sw, st->adb, true);
    hw_usb_set_adb(st->adb);
}

static void usb_tick(void *raw, const hw_snapshot_t *s)
{
    (void)s;
    settings_ctx_t *ctx = (settings_ctx_t *)raw;
    if (!ctx || !ctx->net_conn_state) return;
    usb_state_t *st = (usb_state_t *)ctx->net_conn_state;
    hw_usb_config_t cfg;
    hw_usb_get_config(&cfg);
    int idx = usb_mode_index(cfg.function);
    if (idx != st->sel) usb_apply_radios(st, idx);
    if (cfg.adb != st->adb) {
        st->adb = cfg.adb;
        m3_switch_set_checked(st->adb_sw, st->adb, true);
    }
}

void settings_open_usb(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    usb_state_t *st = calloc(1, sizeof(*st));
    if (!st) return;

    hw_usb_config_t cfg;
    hw_usb_get_config(&cfg);
    st->sel = usb_mode_index(cfg.function);
    st->adb = cfg.adb;

    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *col = NULL;
    nc_push(ctx, &st->hdr, usb_tick);
    settings_push_subpage(ctx, "USB", nc_on_pop, st, &col);

    add_section(col, "USB 用途");
    lv_obj_t *grp = m3_create_group(col, 296);
    for (int i = 0; i < 3; i++) {
        st->opts[i].st = st;
        st->opts[i].idx = i;

        lv_obj_t *row = m3_create_group_item(grp, 54);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
        m3_attach_ripple(row, th->primary, LV_OPA_20);

        mk_lbl(row, k_usb_modes[i].label, &font_cjk_16, th->on_surface);
        st->radios[i] = m3_create_radio(row, i == st->sel);
        lv_obj_add_event_cb(row, on_usb_mode_click, LV_EVENT_CLICKED, &st->opts[i]);
    }

    lv_obj_t *adb_grp = m3_create_group(col, 296);
    settings_add_switch_row(adb_grp, M3_ICON_USB, "USB 调试 (ADB)", NULL, st->adb,
                            on_usb_adb_toggle, st, &st->adb_sw);
}
