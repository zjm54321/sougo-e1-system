#include "settings_internal.h"

/* =========================================================================
 * Local Layout Helpers
 * ========================================================================= */

static lv_obj_t *make_lbl(lv_obj_t *parent, const char *txt,
                          const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt ? txt : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

static lv_obj_t *make_row(lv_obj_t *parent, int32_t w,
                          lv_flex_align_t main_align, int32_t col_gap)
{
    lv_obj_t *r = m3_create_clean_obj(parent);
    lv_obj_set_size(r, w, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, main_align, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    if (col_gap > 0) lv_obj_set_style_pad_column(r, col_gap, 0);
    return r;
}

/* =========================================================================
 * Storage Subpage ("存储空间")
 * ========================================================================= */

typedef struct {
    settings_ctx_t *ctx;
    lv_obj_t *lbl_pct;
    lv_obj_t *lbl_cap;
    lv_obj_t *seg[3]; /* 0: 录音文件, 1: 系统, 2: 其他 */
    lv_obj_t *val_rec;
    lv_obj_t *val_sys;
    lv_obj_t *val_other;
    lv_obj_t *val_free;
} storage_page_t;

static void fmt_bytes(uint64_t bytes, char *buf, size_t sz)
{
    const double mib = 1048576.0, gib = 1073741824.0;
    if (bytes == 0)                     snprintf(buf, sz, "0 MB");
    else if ((double)bytes >= gib)      snprintf(buf, sz, "%.1f GB", (double)bytes / gib);
    else if ((double)bytes >= 10 * mib) snprintf(buf, sz, "%.0f MB", (double)bytes / mib);
    else                                snprintf(buf, sz, "%.1f MB", (double)bytes / mib);
}

static void read_storage_safe(const hw_snapshot_t *snap, hw_storage_info_t *st)
{
    hw_storage_get(st);
    if (st->valid && st->total_bytes > 0) return;

    hw_snapshot_t local;
    if (!snap) { hw_snapshot(&local); snap = &local; }
    double tot_gib  = snap->disk_total_gib > 0.0 ? snap->disk_total_gib : 0.0;
    double used_gib = snap->disk_used_gib  > 0.0 ? snap->disk_used_gib  : 0.0;
    if (used_gib > tot_gib) used_gib = tot_gib;

    uint64_t tot  = (uint64_t)(tot_gib  * 1073741824.0);
    uint64_t used = (uint64_t)(used_gib * 1073741824.0);
    memset(st, 0, sizeof(*st));
    st->total_bytes = tot;
    st->other_bytes = used;
    st->free_bytes  = tot > used ? (tot - used) : 0;
    st->valid       = (tot > 0);
}

static void storage_refresh(storage_page_t *p, const hw_snapshot_t *snap)
{
    if (!p) return;
    hw_storage_info_t st;
    read_storage_safe(snap, &st);

    uint64_t used = st.total_bytes > st.free_bytes
                  ? (st.total_bytes - st.free_bytes)
                  : (st.recordings_bytes + st.system_bytes + st.other_bytes);
    int pct = st.total_bytes > 0
            ? (int)(((double)used * 100.0) / (double)st.total_bytes + 0.5) : 0;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;

    char ubuf[24], tbuf[24], line[56];
    fmt_bytes(used, ubuf, sizeof(ubuf));
    fmt_bytes(st.total_bytes, tbuf, sizeof(tbuf));
    snprintf(line, sizeof(line), "%d%%", pct);
    lv_label_set_text(p->lbl_pct, line);
    snprintf(line, sizeof(line), "%s / %s", ubuf, tbuf);
    lv_label_set_text(p->lbl_cap, line);

    const int32_t bar_w = 264, gap = 2;
    uint64_t segs[3] = { st.recordings_bytes, st.system_bytes, st.other_bytes };
    int active = (segs[0] > 0) + (segs[1] > 0) + (segs[2] > 0);
    int32_t usable = bar_w - (active > 1 ? (active - 1) * gap : 0);
    int32_t w[3] = { 0, 0, 0 };

    if (st.total_bytes > 0) {
        int32_t sum = 0;
        for (int i = 0; i < 3; i++) {
            if (segs[i] == 0) continue;
            int32_t sw = (int32_t)(((double)segs[i] / (double)st.total_bytes) * usable + 0.5);
            w[i] = sw < 6 ? 6 : sw;
            sum += w[i];
        }
        while (sum > usable) {
            int m = (w[1] > w[0]) ? 1 : 0;
            if (w[2] > w[m]) m = 2;
            if (w[m] <= 1) break;
            w[m]--;
            sum--;
        }
    }
    for (int i = 0; i < 3; i++) {
        if (w[i] > 0) {
            lv_obj_remove_flag(p->seg[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_width(p->seg[i], w[i]);
        } else {
            lv_obj_add_flag(p->seg[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_width(p->seg[i], 0);
        }
    }

    fmt_bytes(st.recordings_bytes, ubuf, sizeof(ubuf)); lv_label_set_text(p->val_rec,   ubuf);
    fmt_bytes(st.system_bytes,     ubuf, sizeof(ubuf)); lv_label_set_text(p->val_sys,   ubuf);
    fmt_bytes(st.other_bytes,      ubuf, sizeof(ubuf)); lv_label_set_text(p->val_other, ubuf);
    fmt_bytes(st.free_bytes,       ubuf, sizeof(ubuf)); lv_label_set_text(p->val_free,  ubuf);
}

static void storage_on_tick(void *raw_ctx, const hw_snapshot_t *s)
{
    settings_ctx_t *ctx = (settings_ctx_t *)raw_ctx;
    if (!ctx || ctx->destroyed || !ctx->stor_batt_state) return;
    storage_refresh((storage_page_t *)ctx->stor_batt_state, s);
}

static void on_storage_pop(void *raw)
{
    storage_page_t *p = (storage_page_t *)raw;
    if (!p) return;
    if (p->ctx && p->ctx->stor_batt_state == p) {
        p->ctx->stor_batt_state = NULL;
        p->ctx->tick_stor_batt = NULL;
    }
    free(p);
}

static void add_legend_dot(lv_obj_t *parent, lv_color_t color, const char *text)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *item = make_row(parent, LV_SIZE_CONTENT, LV_FLEX_ALIGN_START, 5);
    lv_obj_t *dot = m3_create_clean_obj(item);
    lv_obj_set_size(dot, 8, 8);
    lv_obj_set_style_radius(dot, M3_CORNER_FULL, 0);
    lv_obj_set_style_bg_color(dot, color, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    make_lbl(item, text, &font_cjk_14, th->on_surface_variant);
}

void settings_open_storage(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    storage_page_t *p = calloc(1, sizeof(*p));
    if (!p) return;
    p->ctx = ctx;

    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *col = NULL;
    settings_push_subpage(ctx, "存储空间", on_storage_pop, p, &col);
    ctx->stor_batt_state = p;
    ctx->tick_stor_batt  = storage_on_tick;

    lv_obj_t *hero = m3_create_card(col, 296, 0, 24);
    lv_obj_set_height(hero, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(hero, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(hero, 16, 0);
    lv_obj_set_style_pad_ver(hero, 16, 0);
    lv_obj_set_style_pad_row(hero, 10, 0);

    lv_obj_t *top = make_row(hero, LV_PCT(100), LV_FLEX_ALIGN_SPACE_BETWEEN, 0);
    make_lbl(top, "已用空间", &font_cjk_14, th->on_surface_variant);
    p->lbl_pct = make_lbl(top, "0%", &font_cjk_14, th->primary);
    p->lbl_cap = make_lbl(hero, "-- / --", &font_cjk_20, th->on_surface);

    lv_obj_t *track = make_row(hero, 264, LV_FLEX_ALIGN_START, 2);
    lv_obj_set_height(track, 14);
    lv_obj_set_style_radius(track, M3_CORNER_FULL, 0);
    lv_obj_set_style_clip_corner(track, true, 0);
    lv_obj_set_style_bg_color(track, th->surface_high, 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);

    const lv_color_t seg_c[3] = { th->primary, th->tertiary, th->outline };
    for (int i = 0; i < 3; i++) {
        p->seg[i] = m3_create_clean_obj(track);
        lv_obj_set_size(p->seg[i], 0, 14);
        lv_obj_set_style_radius(p->seg[i], M3_CORNER_XS, 0);
        lv_obj_set_style_bg_color(p->seg[i], seg_c[i], 0);
        lv_obj_set_style_bg_opa(p->seg[i], LV_OPA_COVER, 0);
    }

    lv_obj_t *legend = make_row(hero, LV_PCT(100), LV_FLEX_ALIGN_START, 14);
    add_legend_dot(legend, th->primary,  "录音");
    add_legend_dot(legend, th->tertiary, "系统");
    add_legend_dot(legend, th->outline,  "其他");

    lv_obj_t *grp = m3_create_group(col, 296);
    settings_add_info_row(grp, "录音文件", "--", &p->val_rec);
    settings_add_info_row(grp, "系统",     "--", &p->val_sys);
    settings_add_info_row(grp, "其他",     "--", &p->val_other);
    settings_add_info_row(grp, "可用空间", "--", &p->val_free);

    storage_refresh(p, NULL);
}

/* =========================================================================
 * Battery Subpage ("电池")
 * ========================================================================= */

static const int k_charge_limits[3] = { 80, 90, 98 };

typedef struct {
    settings_ctx_t *ctx;
    lv_obj_t *lbl_pct;
    lv_obj_t *lbl_bolt;
    lv_obj_t *lbl_elec;
    lv_obj_t *bar_fill;
    lv_obj_t *lbl_est;
    lv_obj_t *sw_power_save;
    lv_obj_t *sw_show_pct;
    lv_obj_t *sw_smooth;
    lv_obj_t *lim_btn[3];
    lv_obj_t *lim_chk[3];
    lv_obj_t *lim_lbl[3];
    int selected_lim_idx;
} battery_page_t;

static int limit_to_index(int pct)
{
    if (pct <= 80) return 0;
    if (pct <= 90) return 1;
    return 2;
}

static void battery_apply_limit_ui(battery_page_t *p, int idx, bool animate)
{
    const m3_theme_t *th = m3_theme_get();
    p->selected_lim_idx = idx;
    for (int i = 0; i < 3; i++) {
        bool sel = (i == idx);
        lv_obj_set_style_bg_color(p->lim_btn[i], sel ? th->primary : th->surface, 0);
        lv_obj_set_style_text_color(p->lim_lbl[i], sel ? th->on_primary : th->on_surface, 0);
        if (sel) lv_obj_remove_flag(p->lim_chk[i], LV_OBJ_FLAG_HIDDEN);
        else     lv_obj_add_flag(p->lim_chk[i], LV_OBJ_FLAG_HIDDEN);

        int32_t cur_r = lv_obj_get_style_radius(p->lim_btn[i], 0);
        int32_t dst_r = sel ? 23 : M3_CORNER_SM;
        if (animate && cur_r != dst_r) m3_morph_radius(p->lim_btn[i], cur_r, dst_r, 240);
        else                           lv_obj_set_style_radius(p->lim_btn[i], dst_r, 0);
    }
}

static void battery_refresh(battery_page_t *p, const hw_snapshot_t *snap, bool animate_lim)
{
    if (!p) return;
    hw_snapshot_t local;
    if (!snap) { hw_snapshot(&local); snap = &local; }
    hw_battery_info_t bi;
    hw_battery_get_info(&bi);
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);

    int pct = snap->battery < 0 ? 0 : (snap->battery > 100 ? 100 : snap->battery);
    char buf[64];
    snprintf(buf, sizeof(buf), "%d%%", pct);
    lv_label_set_text(p->lbl_pct, buf);

    if (snap->charging) lv_obj_remove_flag(p->lbl_bolt, LV_OBJ_FLAG_HIDDEN);
    else                lv_obj_add_flag(p->lbl_bolt, LV_OBJ_FLAG_HIDDEN);

    if (snap->battery_volts > 0.1f)
        snprintf(buf, sizeof(buf), "%.2fV · %dmA", (double)snap->battery_volts, snap->battery_ma);
    else
        snprintf(buf, sizeof(buf), "--V · %dmA", snap->battery_ma);
    lv_label_set_text(p->lbl_elec, buf);

    if (pct == 0) {
        lv_obj_add_flag(p->bar_fill, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(p->bar_fill, LV_OBJ_FLAG_HIDDEN);
        int32_t fw = (272 * pct) / 100;
        lv_obj_set_width(p->bar_fill, fw < 14 ? 14 : fw);
    }

    if (strcmp(snap->battery_status, "Full") == 0 || (snap->charging && pct >= 100)) {
        lv_label_set_text(p->lbl_est, "已充满");
    } else if (snap->charging) {
        lv_label_set_text(p->lbl_est, "充电中");
    } else if (bi.est_remain_min > 0) {
        int h = bi.est_remain_min / 60, m = bi.est_remain_min % 60;
        if (h > 0 && m > 0) snprintf(buf, sizeof(buf), "预计可用 %d 小时 %d 分", h, m);
        else if (h > 0)     snprintf(buf, sizeof(buf), "预计可用 %d 小时", h);
        else                snprintf(buf, sizeof(buf), "预计可用 %d 分", m);
        lv_label_set_text(p->lbl_est, buf);
    } else {
        lv_label_set_text(p->lbl_est, "使用电池");
    }

    if (lv_obj_has_state(p->sw_power_save, LV_STATE_CHECKED) != bi.power_save)
        m3_switch_set_checked(p->sw_power_save, bi.power_save, false);
    if (lv_obj_has_state(p->sw_show_pct, LV_STATE_CHECKED) != prefs.show_battery_pct)
        m3_switch_set_checked(p->sw_show_pct, prefs.show_battery_pct, false);
    if (lv_obj_has_state(p->sw_smooth, LV_STATE_CHECKED) != bi.smooth_charge)
        m3_switch_set_checked(p->sw_smooth, bi.smooth_charge, false);

    int idx = limit_to_index(bi.charge_limit_pct);
    if (idx != p->selected_lim_idx) battery_apply_limit_ui(p, idx, animate_lim);
}

static void on_power_saver_click(lv_event_t *e)
{
    battery_page_t *p = (battery_page_t *)lv_event_get_user_data(e);
    if (!p) return;
    bool next = !lv_obj_has_state(p->sw_power_save, LV_STATE_CHECKED);
    hw_haptic_tap();
    hw_set_power_saver(next);
    m3_switch_set_checked(p->sw_power_save, next, true);
}

static void on_show_pct_click(lv_event_t *e)
{
    battery_page_t *p = (battery_page_t *)lv_event_get_user_data(e);
    if (!p) return;
    bool next = !lv_obj_has_state(p->sw_show_pct, LV_STATE_CHECKED);
    hw_haptic_tap();
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    prefs.show_battery_pct = next;
    hw_ui_prefs_save(&prefs);
    m3_switch_set_checked(p->sw_show_pct, next, true);
}

static void on_smooth_click(lv_event_t *e)
{
    battery_page_t *p = (battery_page_t *)lv_event_get_user_data(e);
    if (!p) return;
    bool next = !lv_obj_has_state(p->sw_smooth, LV_STATE_CHECKED);
    hw_haptic_tap();
    hw_battery_set_smooth(next);
    m3_switch_set_checked(p->sw_smooth, next, true);
}

static void on_limit_click(lv_event_t *e)
{
    battery_page_t *p = (battery_page_t *)lv_event_get_user_data(e);
    lv_obj_t *target = lv_event_get_target_obj(e);
    if (!p || !target) return;
    for (int i = 0; i < 3; i++) {
        if (p->lim_btn[i] == target) {
            hw_haptic_tap();
            hw_battery_set_limit(k_charge_limits[i]);
            battery_apply_limit_ui(p, i, true);
            break;
        }
    }
}

static void battery_on_tick(void *raw_ctx, const hw_snapshot_t *s)
{
    settings_ctx_t *ctx = (settings_ctx_t *)raw_ctx;
    if (!ctx || ctx->destroyed || !ctx->stor_batt_state) return;
    battery_refresh((battery_page_t *)ctx->stor_batt_state, s, true);
}

static void on_battery_pop(void *raw)
{
    battery_page_t *p = (battery_page_t *)raw;
    if (!p) return;
    if (p->ctx && p->ctx->stor_batt_state == p) {
        p->ctx->stor_batt_state = NULL;
        p->ctx->tick_stor_batt = NULL;
    }
    free(p);
}

void settings_open_battery(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    battery_page_t *p = calloc(1, sizeof(*p));
    if (!p) return;
    p->ctx = ctx;
    p->selected_lim_idx = -1;

    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *col = NULL;
    settings_push_subpage(ctx, "电池", on_battery_pop, p, &col);
    ctx->stor_batt_state = p;
    ctx->tick_stor_batt  = battery_on_tick;

    hw_snapshot_t s;      hw_snapshot(&s);
    hw_battery_info_t bi; hw_battery_get_info(&bi);
    hw_ui_prefs_t prefs;  hw_ui_prefs_get(&prefs);

    lv_obj_t *hero = m3_create_card(col, 296, 0, 24);
    lv_obj_set_height(hero, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(hero, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_hor(hero, 12, 0);
    lv_obj_set_style_pad_ver(hero, 16, 0);
    lv_obj_set_style_pad_row(hero, 10, 0);

    lv_obj_t *top = make_row(hero, 272, LV_FLEX_ALIGN_SPACE_BETWEEN, 0);
    lv_obj_t *pct_row = make_row(top, LV_SIZE_CONTENT, LV_FLEX_ALIGN_START, 4);
    p->lbl_pct  = make_lbl(pct_row, "0%", &font_num_36, th->on_surface);
    p->lbl_bolt = make_lbl(pct_row, M3_ICON_BOLT, &font_icon_20, th->primary);
    lv_obj_add_flag(p->lbl_bolt, LV_OBJ_FLAG_HIDDEN);
    p->lbl_elec = make_lbl(top, "--V · 0mA", &font_cjk_14, th->on_surface_variant);

    lv_obj_t *track = m3_create_clean_obj(hero);
    lv_obj_set_size(track, 272, 14);
    lv_obj_set_style_radius(track, M3_CORNER_FULL, 0);
    lv_obj_set_style_clip_corner(track, true, 0);
    lv_obj_set_style_bg_color(track, th->surface_high, 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);

    p->bar_fill = m3_create_clean_obj(track);
    lv_obj_set_size(p->bar_fill, 0, 14);
    lv_obj_set_style_radius(p->bar_fill, M3_CORNER_FULL, 0);
    lv_obj_set_style_bg_color(p->bar_fill, th->primary, 0);
    lv_obj_set_style_bg_opa(p->bar_fill, LV_OPA_COVER, 0);

    p->lbl_est = make_lbl(hero, "使用电池", &font_cjk_14, th->on_surface_variant);

    lv_obj_t *grp = m3_create_group(col, 296);
    settings_add_switch_row(grp, M3_ICON_BATT_SAVER, "省电模式",   NULL, bi.power_save,          on_power_saver_click, p, &p->sw_power_save);
    settings_add_switch_row(grp, M3_ICON_BATTERY,    "电量百分比", NULL, prefs.show_battery_pct, on_show_pct_click,    p, &p->sw_show_pct);
    settings_add_switch_row(grp, M3_ICON_BOLT,       "平滑充电",   NULL, bi.smooth_charge,       on_smooth_click,      p, &p->sw_smooth);

    lv_obj_t *sec = m3_create_section_label(col, "充电上限");
    lv_obj_set_width(sec, 296);

    lv_obj_t *cbg = make_row(col, 296, LV_FLEX_ALIGN_SPACE_BETWEEN, 4);
    lv_obj_set_height(cbg, 46);
    lv_obj_set_style_radius(cbg, 23, 0);
    lv_obj_set_style_clip_corner(cbg, true, 0);

    static const char *const k_lim_txt[3] = { "80%", "90%", "98%" };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *btn = make_row(cbg, 0, LV_FLEX_ALIGN_CENTER, 4);
        lv_obj_set_height(btn, 46);
        lv_obj_set_flex_grow(btn, 1);
        lv_obj_set_style_radius(btn, M3_CORNER_SM, 0);
        lv_obj_set_style_bg_color(btn, th->surface, 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
        m3_attach_ripple(btn, th->primary, LV_OPA_20);
        lv_obj_add_event_cb(btn, on_limit_click, LV_EVENT_CLICKED, p);

        p->lim_chk[i] = make_lbl(btn, M3_ICON_CHECK, &font_icon_16, th->on_primary);
        lv_obj_add_flag(p->lim_chk[i], LV_OBJ_FLAG_HIDDEN);
        p->lim_lbl[i] = make_lbl(btn, k_lim_txt[i], &font_cjk_16, th->on_surface);
        p->lim_btn[i] = btn;
    }

    battery_refresh(p, &s, false);
}
