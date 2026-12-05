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
    lv_label_set_text(st->wifi_val,
        (s->wifi_enabled && s->wifi && s->wifi_ssid[0]) ? s->wifi_ssid : "未连接");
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
    settings_add_nav_row(grp, M3_ICON_WIFI, "互联网", "未连接", on_open_wifi_row, ctx, &st->wifi_val);
    lv_label_set_long_mode(st->wifi_val, LV_LABEL_LONG_DOT);
    lv_obj_set_style_max_width(st->wifi_val, 132, 0);

    hw_snapshot_t s;
    hw_snapshot(&s);
    net_refresh(st, &s);
}

/* =========================================================================
 * 2. 互联网 (Wi-Fi) + 紧凑密码输入页
 * ========================================================================= */

typedef struct { nc_hdr_t hdr; char ssid[64]; lv_obj_t *ta; } wifi_pass_state_t;

static void on_wifi_pass_submit(lv_event_t *e)
{
    wifi_pass_state_t *pst = (wifi_pass_state_t *)lv_event_get_user_data(e);
    if (!pst || !pst->ta) return;
    hw_haptic_confirm();
    const char *pass = lv_textarea_get_text(pst->ta);
    hw_wifi_connect(pst->ssid, pass ? pass : "");
    shell_request_back();
}

static void on_wifi_pass_cancel(lv_event_t *e)
{
    (void)e;
    hw_haptic_tap();
    shell_request_back();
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
    lv_obj_set_style_pad_bottom(col, 6, 0);
    lv_obj_set_style_pad_hor(col, 8, 0);
    lv_obj_set_style_pad_row(col, 6, 0);
    lv_obj_remove_flag(col, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *hdr_lbl = lv_obj_get_child(col, 0);
    if (hdr_lbl) {
        lv_label_set_long_mode(hdr_lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_max_width(hdr_lbl, 296, 0);
        lv_obj_set_style_pad_bottom(hdr_lbl, 0, 0);
    }

    lv_obj_t *bar = m3_create_clean_obj(col);
    lv_obj_set_size(bar, 304, 44);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, 8, 0);

    lv_obj_t *ta = lv_textarea_create(bar);
    pst->ta = ta;
    lv_obj_set_flex_grow(ta, 1);
    lv_obj_set_height(ta, 42);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_password_mode(ta, true);
    lv_textarea_set_max_length(ta, 63);
    lv_textarea_set_placeholder_text(ta, "输入密码");
    lv_obj_set_style_bg_color(ta, th->surface, 0);
    lv_obj_set_style_bg_opa(ta, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(ta, 14, 0);
    lv_obj_set_style_border_width(ta, 1, 0);
    lv_obj_set_style_border_color(ta, th->outline, 0);
    lv_obj_set_style_pad_hor(ta, 12, 0);
    lv_obj_set_style_pad_ver(ta, 9, 0);
    lv_obj_set_style_text_font(ta, &font_cjk_16, 0);
    lv_obj_set_style_text_color(ta, th->on_surface, 0);
    lv_obj_set_style_text_font(ta, &font_cjk_14, LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_text_color(ta, th->on_surface_variant, LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_border_color(ta, th->primary, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_border_width(ta, 2, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_border_side(ta, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR | LV_STATE_FOCUSED);

    lv_obj_t *btn = m3_create_pill_btn(bar, NULL, "连接", th->primary, th->on_primary, 76, 42);
    lv_obj_add_event_cb(btn, on_wifi_pass_submit, LV_EVENT_CLICKED, pst);

    lv_obj_t *kb = lv_keyboard_create(col);
    lv_obj_set_size(kb, 304, 218);
    lv_keyboard_set_textarea(kb, ta);
    lv_obj_set_style_bg_color(kb, th->bg, 0);
    lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(kb, 2, 0);
    lv_obj_set_style_pad_row(kb, 4, 0);
    lv_obj_set_style_pad_column(kb, 3, 0);
    lv_obj_set_style_bg_color(kb, th->surface, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_radius(kb, 8, LV_PART_ITEMS);
    lv_obj_set_style_text_color(kb, th->on_surface, LV_PART_ITEMS);
    lv_obj_set_style_text_font(kb, &lv_font_montserrat_14, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(kb, th->surface_high, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(kb, th->primary, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(kb, th->primary, LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_text_color(kb, th->on_primary, LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_add_event_cb(ta, on_wifi_pass_submit, LV_EVENT_READY, pst);
    lv_obj_add_event_cb(kb, on_wifi_pass_cancel, LV_EVENT_CANCEL, pst);
}

typedef struct wifi_state wifi_state_t;
typedef struct { wifi_state_t *st; hw_wifi_net_t net; } wifi_row_ctx_t;

struct wifi_state {
    nc_hdr_t hdr;
    lv_obj_t *sw, *conn_sec, *conn_grp, *conn_ssid, *conn_ip, *net_grp, *scan_btn;
    bool ui_en, hw_en, last_scanning, built_list;
    int net_cnt;
    wifi_row_ctx_t rows[HW_MAX_WIFI_NETS];
};

static void on_wifi_net_click(lv_event_t *e)
{
    wifi_row_ctx_t *rc = (wifi_row_ctx_t *)lv_event_get_user_data(e);
    if (!rc || !rc->st) return;
    hw_haptic_tap();
    open_wifi_password(rc->st->hdr.ctx, rc->net.ssid);
}

static void wifi_rebuild_list(wifi_state_t *st, const hw_snapshot_t *s, bool force)
{
    hw_wifi_net_t tmp[HW_MAX_WIFI_NETS];
    int n = st->ui_en ? hw_wifi_get_networks(tmp, HW_MAX_WIFI_NETS) : 0;

    bool same = st->built_list && n == st->net_cnt && s->wifi_scanning == st->last_scanning;
    for (int i = 0; same && i < n; i++) {
        if (memcmp(&tmp[i], &st->rows[i].net, sizeof(tmp[i])) != 0) same = false;
    }
    if (same && !force) return;

    st->built_list = true;
    st->net_cnt = n;
    st->last_scanning = s->wifi_scanning;
    lv_obj_clean(st->net_grp);

    if (!st->ui_en) { add_empty_row(st->net_grp, "Wi-Fi 已关闭"); return; }
    if (n == 0) { add_empty_row(st->net_grp, s->wifi_scanning ? "正在扫描网络..." : "暂无可用网络"); return; }

    const m3_theme_t *th = m3_theme_get();
    for (int i = 0; i < n; i++) {
        st->rows[i].st = st;
        st->rows[i].net = tmp[i];

        lv_obj_t *row = m3_create_group_item(st->net_grp, 52);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 10, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
        m3_attach_ripple(row, th->primary, LV_OPA_20);

        mk_lbl(row, M3_ICON_WIFI, &font_icon_20, tmp[i].connected ? th->primary : th->on_surface_variant);
        lv_obj_t *name = mk_lbl(row, tmp[i].ssid[0] ? tmp[i].ssid : "(隐藏网络)", &font_cjk_16, th->on_surface);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_flex_grow(name, 1);

        if (tmp[i].secured) mk_lbl(row, M3_ICON_LOCK, &font_icon_16, th->on_surface_variant);

        char sig[20];
        if (tmp[i].connected) snprintf(sig, sizeof(sig), "已连接");
        else snprintf(sig, sizeof(sig), "%d%%", tmp[i].signal_pct);
        mk_lbl(row, sig, &font_cjk_14, tmp[i].connected ? th->primary : th->on_surface_variant);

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

    if (st->ui_en && s->wifi && s->wifi_ssid[0]) {
        lv_obj_remove_flag(st->conn_sec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(st->conn_grp, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(st->conn_ssid, s->wifi_ssid);
        lv_label_set_text(st->conn_ip, s->ip[0] ? s->ip : "已连接");
    } else {
        lv_obj_add_flag(st->conn_sec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(st->conn_grp, LV_OBJ_FLAG_HIDDEN);
    }

    if (st->ui_en) lv_obj_remove_flag(st->scan_btn, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(st->scan_btn, LV_OBJ_FLAG_HIDDEN);

    wifi_rebuild_list(st, s, force);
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
    settings_push_subpage(ctx, "互联网", nc_on_pop, st, &col);

    lv_obj_t *sw_grp = m3_create_group(col, 296);
    settings_add_switch_row(sw_grp, M3_ICON_WIFI, "启用 Wi-Fi", NULL, st->ui_en, on_wifi_toggle, st, &st->sw);

    st->conn_sec = add_section(col, "已连接");
    st->conn_grp = m3_create_group(col, 296);
    lv_obj_t *crow = m3_create_group_item(st->conn_grp, 62);
    lv_obj_set_flex_align(crow, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(crow, 10, 0);
    mk_lbl(crow, M3_ICON_CHECK_CIRCLE, &font_icon_20, th->primary);
    lv_obj_t *ctxt = m3_create_clean_obj(crow);
    lv_obj_set_flex_grow(ctxt, 1);
    lv_obj_set_height(ctxt, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(ctxt, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(ctxt, 2, 0);
    st->conn_ssid = mk_lbl(ctxt, "", &font_cjk_16, th->on_surface);
    lv_label_set_long_mode(st->conn_ssid, LV_LABEL_LONG_DOT);
    lv_obj_set_width(st->conn_ssid, LV_PCT(100));
    st->conn_ip = mk_lbl(ctxt, "", &font_cjk_14, th->on_surface_variant);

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
