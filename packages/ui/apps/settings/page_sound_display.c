#include "settings_internal.h"

/* =========================================================================
 * Reusable Wear OS 6 M3 Expressive Primitives:
 *  - Continuous Pill Slider (tagged M3_FLAG_SLIDER for touch arbitrator)
 *  - Connected Button Group (3- or 4-segment expressive pill bar)
 * ========================================================================= */

typedef struct {
    lv_obj_t *track, *fill, *handle, *stop_dot, *ic_lbl, *val_lbl;
    int min_v, max_v, val;
    bool dragging;
    void (*on_change)(int val, bool final, void *user);
    void *user;
} pill_slider_t;

typedef struct {
    lv_obj_t *bar;
    lv_obj_t *btns[4];
    lv_obj_t *lbls[4];
    lv_obj_t *aux[4];
    bool is_swatch;
    int count;
    int selected;
    void (*on_select)(int idx, void *user);
    void *user;
} seg_group_t;

static void slider_apply_visual(pill_slider_t *s, int v)
{
    if (v < s->min_v) v = s->min_v;
    if (v > s->max_v) v = s->max_v;
    s->val = v;
    int span = s->max_v - s->min_v;
    int32_t fw = 20 + (span > 0 ? ((v - s->min_v) * 248) / span : 0);
    if (s->fill && lv_obj_is_valid(s->fill)) lv_obj_set_width(s->fill, fw);
    if (s->val_lbl && lv_obj_is_valid(s->val_lbl)) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d%%", v);
        lv_label_set_text(s->val_lbl, buf);
    }
}

static void slider_retheme(pill_slider_t *s)
{
    const m3_theme_t *th = m3_theme_get();
    if (s->ic_lbl)   lv_obj_set_style_text_color(s->ic_lbl, th->primary, 0);
    if (s->val_lbl)  lv_obj_set_style_text_color(s->val_lbl, th->primary, 0);
    if (s->fill)     lv_obj_set_style_bg_color(s->fill, th->primary, 0);
    if (s->handle)   lv_obj_set_style_bg_color(s->handle, th->on_primary, 0);
    if (s->stop_dot) lv_obj_set_style_bg_color(s->stop_dot, th->primary, 0);
}

static void slider_ev_cb(lv_event_t *e)
{
    pill_slider_t *s = (pill_slider_t *)lv_event_get_user_data(e);
    if (!s || !s->track) return;
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) s->dragging = true;
    else if (code == LV_EVENT_RELEASED) s->dragging = false;

    int v = s->val;
    lv_indev_t *indev = lv_indev_active();
    if (indev) {
        lv_point_t pt;
        lv_indev_get_point(indev, &pt);
        lv_area_t a;
        lv_obj_get_coords(s->track, &a);
        int32_t w = lv_area_get_width(&a) - 20;
        if (w > 0) {
            int32_t x = pt.x - a.x1 - 10;
            if (x < 0) x = 0;
            if (x > w) x = w;
            v = s->min_v + (int)(((int64_t)x * (s->max_v - s->min_v) + w / 2) / w);
        }
    }
    bool final = (code == LV_EVENT_RELEASED || code == LV_EVENT_CLICKED);
    bool changed = (v != s->val);
    slider_apply_visual(s, v);
    if (s->on_change && (changed || final)) s->on_change(v, final, s->user);
}

static void build_slider_card(lv_obj_t *parent, pill_slider_t *s, const char *icon,
                              const char *title, int min_v, int max_v, int init_v,
                              void (*on_change)(int, bool, void *), void *user)
{
    const m3_theme_t *th = m3_theme_get();
    s->min_v = min_v; s->max_v = max_v; s->on_change = on_change; s->user = user;

    lv_obj_t *card = m3_create_card(parent, 296, LV_SIZE_CONTENT, M3_CORNER_CARD);
    lv_obj_set_style_pad_all(card, 4, 0);
    lv_obj_set_layout(card, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 10, 0);

    lv_obj_t *hdr = m3_create_clean_obj(card);
    lv_obj_set_size(hdr, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_layout(hdr, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(hdr, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hdr, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *left = m3_create_clean_obj(hdr);
    lv_obj_set_size(left, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_layout(left, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(left, 8, 0);

    s->ic_lbl = lv_label_create(left);
    lv_label_set_text(s->ic_lbl, icon);
    lv_obj_set_style_text_font(s->ic_lbl, &font_icon_20, 0);
    lv_obj_set_style_text_color(s->ic_lbl, th->primary, 0);

    lv_obj_t *tl = lv_label_create(left);
    lv_label_set_text(tl, title);
    lv_obj_set_style_text_font(tl, &font_cjk_16, 0);
    lv_obj_set_style_text_color(tl, th->on_surface, 0);

    s->val_lbl = lv_label_create(hdr);
    lv_obj_set_style_text_font(s->val_lbl, &font_cjk_16, 0);
    lv_obj_set_style_text_color(s->val_lbl, th->primary, 0);

    s->track = m3_create_clean_obj(card);
    lv_obj_set_size(s->track, 288, 36);
    lv_obj_set_style_radius(s->track, M3_CORNER_FULL, 0);
    lv_obj_set_style_pad_hor(s->track, 10, 0);
    lv_obj_set_style_bg_color(s->track, th->surface_high, 0);
    lv_obj_set_style_bg_opa(s->track, LV_OPA_COVER, 0);
    lv_obj_add_flag(s->track, LV_OBJ_FLAG_CLICKABLE | M3_FLAG_SLIDER);
    lv_obj_add_event_cb(s->track, slider_ev_cb, LV_EVENT_PRESSED, s);
    lv_obj_add_event_cb(s->track, slider_ev_cb, LV_EVENT_PRESSING, s);
    lv_obj_add_event_cb(s->track, slider_ev_cb, LV_EVENT_RELEASED, s);
    lv_obj_add_event_cb(s->track, slider_ev_cb, LV_EVENT_CLICKED, s);

    s->stop_dot = m3_create_clean_obj(s->track);
    lv_obj_set_size(s->stop_dot, 5, 5);
    lv_obj_align(s->stop_dot, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_set_style_radius(s->stop_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s->stop_dot, th->primary, 0);
    lv_obj_set_style_bg_opa(s->stop_dot, LV_OPA_50, 0);

    s->fill = m3_create_clean_obj(s->track);
    lv_obj_set_size(s->fill, 120, 28);
    lv_obj_set_pos(s->fill, 0, 4);
    lv_obj_set_style_radius(s->fill, M3_CORNER_FULL, 0);
    lv_obj_set_style_bg_color(s->fill, th->primary, 0);
    lv_obj_set_style_bg_opa(s->fill, LV_OPA_COVER, 0);

    s->handle = m3_create_clean_obj(s->fill);
    lv_obj_set_size(s->handle, 4, 20);
    lv_obj_align(s->handle, LV_ALIGN_RIGHT_MID, -8, 0);
    lv_obj_set_style_radius(s->handle, 2, 0);
    lv_obj_set_style_bg_color(s->handle, th->on_primary, 0);
    lv_obj_set_style_bg_opa(s->handle, LV_OPA_80, 0);

    slider_apply_visual(s, init_v);
}

static void seg_group_apply(seg_group_t *g, int prev_sel, bool animate)
{
    const m3_theme_t *th = m3_theme_get();
    for (int i = 0; i < g->count; i++) {
        bool on = (i == g->selected);
        lv_obj_t *b = g->btns[i];
        if (!b || !lv_obj_is_valid(b)) continue;
        lv_obj_set_style_bg_color(b, on ? th->primary : th->surface, 0);
        if (animate && (i == g->selected || i == prev_sel) && prev_sel != g->selected)
            m3_morph_radius(b, on ? 12 : 20, on ? 20 : 12, 220);
        else
            lv_obj_set_style_radius(b, on ? 20 : 12, 0);
        lv_obj_set_style_text_color(g->lbls[i], on ? th->on_primary : th->on_surface_variant, 0);
        if (g->aux[i]) {
            if (g->is_swatch) {
                lv_obj_set_style_bg_color(g->aux[i], on ? th->on_primary : m3_theme_palette((m3_palette_id_t)i)->primary, 0);
            } else {
                lv_obj_set_style_text_color(g->aux[i], on ? th->on_primary : th->on_surface_variant, 0);
            }
        }
    }
}

static void seg_btn_cb(lv_event_t *e)
{
    seg_group_t *g = (seg_group_t *)lv_event_get_user_data(e);
    lv_obj_t *target = lv_event_get_target_obj(e);
    if (!g) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data(target);
    if (idx < 0 || idx >= g->count) return;
    int prev = g->selected;
    g->selected = idx;
    seg_group_apply(g, prev, true);
    if (g->on_select) g->on_select(idx, g->user);
}

static void build_seg_group(lv_obj_t *parent, seg_group_t *g, int count,
                            const char *const *labels, const char *const *icons,
                            bool is_swatch, int init_idx,
                            void (*on_select)(int, void *), void *user)
{
    const m3_theme_t *th = m3_theme_get();
    g->count = count; g->selected = init_idx; g->is_swatch = is_swatch;
    g->on_select = on_select; g->user = user;

    g->bar = m3_create_clean_obj(parent);
    lv_obj_set_size(g->bar, 296, 48);
    lv_obj_set_style_radius(g->bar, 24, 0);
    lv_obj_set_style_bg_color(g->bar, th->surface_low, 0);
    lv_obj_set_style_bg_opa(g->bar, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(g->bar, 4, 0);
    lv_obj_set_layout(g->bar, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(g->bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(g->bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(g->bar, 4, 0);

    for (int i = 0; i < count; i++) {
        lv_obj_t *btn = m3_create_clean_obj(g->bar);
        lv_obj_set_height(btn, 40);
        lv_obj_set_flex_grow(btn, 1);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_layout(btn, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(btn, 4, 0);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_set_user_data(btn, (void *)(intptr_t)i);
        m3_attach_ripple(btn, th->on_surface, LV_OPA_20);
        lv_obj_add_event_cb(btn, seg_btn_cb, LV_EVENT_CLICKED, g);

        if (is_swatch) {
            lv_obj_t *dot = m3_create_clean_obj(btn);
            lv_obj_set_size(dot, 8, 8);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
            g->aux[i] = dot;
        } else if (icons && icons[i]) {
            lv_obj_t *ic = lv_label_create(btn);
            lv_label_set_text(ic, icons[i]);
            lv_obj_set_style_text_font(ic, &font_icon_16, 0);
            g->aux[i] = ic;
        }

        lv_obj_t *lb = lv_label_create(btn);
        lv_label_set_text(lb, labels[i]);
        lv_obj_set_style_text_font(lb, &font_cjk_14, 0);
        g->btns[i] = btn;
        g->lbls[i] = lb;
    }
    seg_group_apply(g, g->selected, false);
}

/* =========================================================================
 * 1. 提示音和震动 (settings_open_sound)
 * ========================================================================= */

typedef struct {
    settings_ctx_t *ctx;
    seg_group_t mode_seg;
    pill_slider_t vol_slider;
    seg_group_t haptic_seg;
    lv_obj_t *sw_key, *sw_rec_h, *sw_rec_t;
} sound_page_t;

static void on_sound_mode(int idx, void *user)
{
    (void)user;
    hw_sound_mode_t mode = (hw_sound_mode_t)idx;
    hw_set_sound_mode(mode);
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    prefs.sound_mode = mode;
    hw_ui_prefs_save(&prefs);
    if (mode != HW_SOUND_SILENT) hw_haptic_tap();
}

static void on_volume_change(int val, bool final, void *user)
{
    (void)final; (void)user;
    hw_volume_set(val);
}

static void on_haptic_level(int idx, void *user)
{
    (void)user;
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    prefs.haptic_level = idx;
    hw_ui_prefs_save(&prefs);
    hw_haptic_tap();
}

static void on_sound_switch(lv_event_t *e)
{
    sound_page_t *st = (sound_page_t *)lv_event_get_user_data(e);
    lv_obj_t *row = lv_event_get_target_obj(e);
    if (!st) return;
    int which = (int)(intptr_t)lv_obj_get_user_data(row);
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    bool val = false;
    lv_obj_t *sw = NULL;
    if (which == 0) { prefs.key_haptic = !prefs.key_haptic; val = prefs.key_haptic; sw = st->sw_key; }
    else if (which == 1) { prefs.rec_haptic = !prefs.rec_haptic; val = prefs.rec_haptic; sw = st->sw_rec_h; }
    else { prefs.rec_tone = !prefs.rec_tone; val = prefs.rec_tone; sw = st->sw_rec_t; }
    hw_ui_prefs_save(&prefs);
    m3_switch_set_checked(sw, val, true);
    hw_haptic_tap();
}

static void sound_on_tick(void *raw_ctx, const hw_snapshot_t *s)
{
    settings_ctx_t *ctx = (settings_ctx_t *)raw_ctx;
    sound_page_t *st = ctx ? (sound_page_t *)ctx->sound_disp_state : NULL;
    if (!st || !s) return;
    if ((int)s->sound_mode != st->mode_seg.selected && (unsigned)s->sound_mode < 3u) {
        st->mode_seg.selected = (int)s->sound_mode;
        seg_group_apply(&st->mode_seg, st->mode_seg.selected, false);
    }
    if (!st->vol_slider.dragging && s->volume != st->vol_slider.val) {
        slider_apply_visual(&st->vol_slider, s->volume);
    }
}

static void on_sound_pop(void *user)
{
    sound_page_t *st = (sound_page_t *)user;
    if (!st) return;
    if (st->ctx && !st->ctx->destroyed && st->ctx->sound_disp_state == st) {
        st->ctx->sound_disp_state = NULL;
        st->ctx->tick_sound_disp = NULL;
    }
    free(st);
}

void settings_open_sound(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    sound_page_t *st = calloc(1, sizeof(*st));
    if (!st) return;
    st->ctx = ctx;

    lv_obj_t *col = NULL;
    settings_push_subpage(ctx, "提示音和震动", on_sound_pop, st, &col);
    ctx->sound_disp_state = st;
    ctx->tick_sound_disp = sound_on_tick;

    hw_snapshot_t snap;
    hw_snapshot(&snap);
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);

    static const char *const k_modes[3] = { "响铃", "震动", "静音" };
    static const char *const k_mode_ic[3] = { M3_ICON_RING, M3_ICON_VIBRATE, M3_ICON_MUTE };
    build_seg_group(col, &st->mode_seg, 3, k_modes, k_mode_ic, false,
                    (int)snap.sound_mode % 3, on_sound_mode, st);

    build_slider_card(col, &st->vol_slider, M3_ICON_VOLUME, "音量", 0, 100, snap.volume,
                      on_volume_change, st);

    lv_obj_t *h_sec = m3_create_section_label(col, "震动强度");
    lv_obj_set_width(h_sec, 296);
    static const char *const k_haptics[3] = { "轻", "中", "强" };
    int hl = (prefs.haptic_level >= 0 && prefs.haptic_level <= 2) ? prefs.haptic_level : 0;
    build_seg_group(col, &st->haptic_seg, 3, k_haptics, NULL, false, hl, on_haptic_level, st);

    lv_obj_t *grp = m3_create_group(col, 296);
    lv_obj_t *r0 = settings_add_switch_row(grp, M3_ICON_VIBRATE, "按键触感", NULL,
                                           prefs.key_haptic, on_sound_switch, st, &st->sw_key);
    lv_obj_set_user_data(r0, (void *)(intptr_t)0);
    lv_obj_t *r1 = settings_add_switch_row(grp, M3_ICON_MIC, "录音震动", NULL,
                                           prefs.rec_haptic, on_sound_switch, st, &st->sw_rec_h);
    lv_obj_set_user_data(r1, (void *)(intptr_t)1);
    lv_obj_t *r2 = settings_add_switch_row(grp, M3_ICON_RING, "录音提示音", NULL,
                                           prefs.rec_tone, on_sound_switch, st, &st->sw_rec_t);
    lv_obj_set_user_data(r2, (void *)(intptr_t)2);
}

/* =========================================================================
 * 2. 显示 & 4–6 位 PIN 锁屏设置子页 (settings_open_display)
 * ========================================================================= */

typedef struct pin_page_s pin_page_t;

typedef struct {
    settings_ctx_t *ctx;
    lv_obj_t *page, *col;
    pill_slider_t br_slider;
    seg_group_t lock_seg;
    seg_group_t pal_seg;
    lv_obj_t *sec_lbls[3];
    lv_obj_t *sw_never_lock;
    lv_obj_t *pin_val_lbl;
    lv_obj_t *row_never_lock;
    lv_obj_t *row_pin;
    lv_obj_t *toast_pill, *toast_lbl;
    pin_page_t *active_pin;
} disp_page_t;

struct pin_page_s {
    settings_ctx_t *ctx;
    disp_page_t *disp;
    lv_obj_t *col, *body, *dots_row, *hint_lbl, *btn_ok, *ic_ok;
    lv_obj_t *dots[6];
    char digits[8];
    int len;
};

static const int k_lock_secs[4] = { 15, 30, 60, 120 };

static void toast_anim_exec(void *var, int32_t v)
{
    lv_obj_t *pill = (lv_obj_t *)var;
    if (!pill || !lv_obj_is_valid(pill)) return;
    if (v >= 1000) {
        lv_obj_add_flag(pill, LV_OBJ_FLAG_HIDDEN);
    } else if (v > 750) {
        lv_obj_set_style_opa(pill, (lv_opa_t)(((1000 - v) * 255) / 250), 0);
    } else {
        lv_obj_set_style_opa(pill, LV_OPA_COVER, 0);
    }
}

static void toast_delete_cb(lv_event_t *e)
{
    lv_anim_delete(lv_event_get_target_obj(e), toast_anim_exec);
}

static void disp_show_toast(disp_page_t *d, const char *msg)
{
    hw_post_notice(msg);
    if (!d || !d->toast_pill || !lv_obj_is_valid(d->toast_pill)) return;
    lv_label_set_text(d->toast_lbl, msg);
    lv_obj_remove_flag(d->toast_pill, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_opa(d->toast_pill, LV_OPA_COVER, 0);
    lv_obj_move_foreground(d->toast_pill);
    lv_anim_delete(d->toast_pill, toast_anim_exec);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, d->toast_pill);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_duration(&a, 1800);
    lv_anim_set_exec_cb(&a, toast_anim_exec);
    lv_anim_start(&a);
}

static void disp_sync_pin_badge(disp_page_t *d)
{
    if (d && d->pin_val_lbl && lv_obj_is_valid(d->pin_val_lbl))
        lv_label_set_text(d->pin_val_lbl, hw_pin_is_set() ? "已开启" : "无");
}

/* --- PIN Subpage (4–6 Digit Circular Wear OS Keypad + Manage Existing) --- */

static void pin_refresh_dots(pin_page_t *p)
{
    const m3_theme_t *th = m3_theme_get();
    int slots = p->len > 4 ? p->len : 4;
    if (slots > 6) slots = 6;
    for (int i = 0; i < 6; i++) {
        if (!p->dots[i] || !lv_obj_is_valid(p->dots[i])) continue;
        if (i < slots) {
            bool filled = (i < p->len);
            lv_obj_remove_flag(p->dots[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_size(p->dots[i], filled ? 12 : 10, filled ? 12 : 10);
            lv_obj_set_style_bg_color(p->dots[i], filled ? th->primary : th->surface_high, 0);
            lv_obj_set_style_border_width(p->dots[i], filled ? 0 : 1, 0);
            lv_obj_set_style_border_color(p->dots[i], th->outline, 0);
        } else {
            lv_obj_add_flag(p->dots[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    bool ready = (p->len >= 4 && p->len <= 6);
    if (p->btn_ok && lv_obj_is_valid(p->btn_ok))
        lv_obj_set_style_bg_color(p->btn_ok, ready ? th->primary : th->surface, 0);
    if (p->ic_ok && lv_obj_is_valid(p->ic_ok))
        lv_obj_set_style_text_color(p->ic_ok, ready ? th->on_primary : th->on_surface_variant, 0);
}

static void pin_key_cb(lv_event_t *e)
{
    pin_page_t *p = (pin_page_t *)lv_event_get_user_data(e);
    int k = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e));
    if (!p) return;

    if (k >= 0 && k <= 9) {
        if (p->hint_lbl) {
            lv_label_set_text(p->hint_lbl, "输入 4–6 位数字");
            lv_obj_set_style_text_color(p->hint_lbl, m3_theme_get()->on_surface_variant, 0);
        }
        if (p->len < 6) {
            p->digits[p->len++] = (char)('0' + k);
            p->digits[p->len] = '\0';
            hw_haptic_tap();
            pin_refresh_dots(p);
            if (p->dots[p->len - 1]) m3_animate_bloom(p->dots[p->len - 1], 190, 256, 180);
        }
    } else if (k == -1) { /* Backspace */
        if (p->hint_lbl) {
            lv_label_set_text(p->hint_lbl, "输入 4–6 位数字");
            lv_obj_set_style_text_color(p->hint_lbl, m3_theme_get()->on_surface_variant, 0);
        }
        if (p->len > 0) {
            p->digits[--p->len] = '\0';
            hw_haptic_tap();
            pin_refresh_dots(p);
        }
    } else if (k == -2) { /* Confirm */
        if (p->len < 4 || p->len > 6) {
            hw_haptic_double();
            if (p->hint_lbl) {
                lv_label_set_text(p->hint_lbl, "需输入 4–6 位数字");
                lv_obj_set_style_text_color(p->hint_lbl, m3_theme_get()->error, 0);
            }
            return;
        }
        if (hw_pin_set(p->digits)) {
            hw_haptic_confirm();
            disp_sync_pin_badge(p->disp);
            disp_show_toast(p->disp, "PIN 已设置");
            shell_request_back();
        }
    }
}

static void pin_build_keypad(pin_page_t *p)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_clean(p->body);
    p->len = 0; p->digits[0] = '\0';
    lv_obj_set_style_pad_top(p->col, 8, 0);
    lv_obj_set_style_pad_bottom(p->col, 8, 0);
    lv_obj_set_style_pad_row(p->col, 4, 0);
    if (lv_obj_get_child_count(p->col) > 0)
        lv_label_set_text(lv_obj_get_child(p->col, 0), "设置 PIN");

    p->hint_lbl = lv_label_create(p->body);
    lv_label_set_text(p->hint_lbl, "输入 4–6 位数字");
    lv_obj_set_style_text_font(p->hint_lbl, &font_cjk_14, 0);
    lv_obj_set_style_text_color(p->hint_lbl, th->on_surface_variant, 0);

    p->dots_row = m3_create_clean_obj(p->body);
    lv_obj_set_size(p->dots_row, 200, 18);
    lv_obj_set_layout(p->dots_row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(p->dots_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(p->dots_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(p->dots_row, 12, 0);
    for (int i = 0; i < 6; i++) {
        p->dots[i] = m3_create_clean_obj(p->dots_row);
        lv_obj_set_style_radius(p->dots[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(p->dots[i], LV_OPA_COVER, 0);
    }

    static const int k_map[4][3] = { {1, 2, 3}, {4, 5, 6}, {7, 8, 9}, {-1, 0, -2} };
    lv_obj_t *grid = m3_create_clean_obj(p->body);
    lv_obj_set_size(grid, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_layout(grid, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(grid, 6, 0);

    for (int r = 0; r < 4; r++) {
        lv_obj_t *row = m3_create_clean_obj(grid);
        lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_layout(row, LV_LAYOUT_FLEX);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(row, 14, 0);

        for (int c = 0; c < 3; c++) {
            int k = k_map[r][c];
            lv_obj_t *btn = m3_create_clean_obj(row);
            lv_obj_set_size(btn, 48, 48);
            lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(btn, k == -1 ? th->surface_low : th->surface, 0);
            lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
            lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
            lv_obj_set_user_data(btn, (void *)(intptr_t)k);
            m3_attach_ripple(btn, th->primary, LV_OPA_30);
            lv_obj_add_event_cb(btn, pin_key_cb, LV_EVENT_CLICKED, p);

            lv_obj_t *lbl = lv_label_create(btn);
            lv_obj_center(lbl);
            if (k >= 0) {
                char ds[4]; snprintf(ds, sizeof(ds), "%d", k);
                lv_label_set_text(lbl, ds);
                lv_obj_set_style_text_font(lbl, &font_cjk_20, 0);
                lv_obj_set_style_text_color(lbl, th->on_surface, 0);
            } else if (k == -1) {
                lv_label_set_text(lbl, M3_ICON_BACKSPACE);
                lv_obj_set_style_text_font(lbl, &font_icon_20, 0);
                lv_obj_set_style_text_color(lbl, th->on_surface_variant, 0);
            } else {
                lv_label_set_text(lbl, M3_ICON_CHECK);
                lv_obj_set_style_text_font(lbl, &font_icon_20, 0);
                p->btn_ok = btn;
                p->ic_ok = lbl;
            }
        }
    }
    pin_refresh_dots(p);
}

static void on_pin_change_click(lv_event_t *e)
{
    pin_page_t *p = (pin_page_t *)lv_event_get_user_data(e);
    hw_haptic_tap();
    if (p) pin_build_keypad(p);
}

static void on_pin_clear_click(lv_event_t *e)
{
    pin_page_t *p = (pin_page_t *)lv_event_get_user_data(e);
    if (!p) return;
    hw_pin_set("");
    hw_haptic_confirm();
    disp_sync_pin_badge(p->disp);
    disp_show_toast(p->disp, "PIN 已清除");
    shell_request_back();
}

static void on_pin_pop(void *user)
{
    pin_page_t *p = (pin_page_t *)user;
    if (!p) return;
    if (p->disp && p->disp->active_pin == p) p->disp->active_pin = NULL;
    free(p);
}

static void on_open_pin_subpage(lv_event_t *e)
{
    disp_page_t *d = (disp_page_t *)lv_event_get_user_data(e);
    if (!d || !d->ctx || d->ctx->destroyed) return;
    hw_haptic_tap();

    pin_page_t *p = calloc(1, sizeof(*p));
    if (!p) return;
    p->ctx = d->ctx;
    p->disp = d;
    d->active_pin = p;

    bool has_pin = hw_pin_is_set();
    settings_push_subpage(d->ctx, has_pin ? "屏幕锁定" : "设置 PIN", on_pin_pop, p, &p->col);

    p->body = m3_create_clean_obj(p->col);
    lv_obj_set_size(p->body, 296, LV_SIZE_CONTENT);
    lv_obj_set_layout(p->body, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(p->body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(p->body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(p->body, 8, 0);

    if (!has_pin) {
        pin_build_keypad(p);
        return;
    }

    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *card = m3_create_card(p->body, 296, LV_SIZE_CONTENT, M3_CORNER_CARD);
    lv_obj_set_style_pad_all(card, 14, 0);
    lv_obj_set_layout(card, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(card, 12, 0);

    lv_obj_t *ic = lv_label_create(card);
    lv_label_set_text(ic, M3_ICON_LOCK);
    lv_obj_set_style_text_font(ic, &font_icon_26, 0);
    lv_obj_set_style_text_color(ic, th->primary, 0);

    lv_obj_t *st_lbl = lv_label_create(card);
    lv_label_set_text(st_lbl, "已开启 4–6 位数字 PIN");
    lv_obj_set_style_text_font(st_lbl, &font_cjk_16, 0);
    lv_obj_set_style_text_color(st_lbl, th->on_surface, 0);

    lv_obj_t *btn_chg = m3_create_pill_btn(p->body, M3_ICON_LOCK, "更改 PIN",
                                           th->primary, th->on_primary, 296, 50);
    lv_obj_add_event_cb(btn_chg, on_pin_change_click, LV_EVENT_CLICKED, p);

    lv_obj_t *btn_clr = m3_create_pill_btn(p->body, M3_ICON_TRASH, "清除 PIN",
                                           th->error_container, th->on_error_container, 296, 50);
    lv_obj_add_event_cb(btn_clr, on_pin_clear_click, LV_EVENT_CLICKED, p);
}

/* --- Display Callbacks & Live Retheming --- */

static void on_brightness_change(int val, bool final, void *user)
{
    (void)user;
    hw_set_brightness(val);
    if (final) {
        hw_ui_prefs_t prefs;
        hw_ui_prefs_get(&prefs);
        prefs.brightness = val;
        hw_ui_prefs_save(&prefs);
    }
}

static void on_auto_lock_select(int idx, void *user)
{
    (void)user;
    if (idx < 0 || idx >= 4) return;
    hw_haptic_tap();
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    prefs.auto_lock_sec = k_lock_secs[idx];
    hw_ui_prefs_save(&prefs);
}

static void on_never_lock_toggle(lv_event_t *e)
{
    disp_page_t *d = (disp_page_t *)lv_event_get_user_data(e);
    if (!d) return;
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    prefs.never_lock_recording = !prefs.never_lock_recording;
    hw_ui_prefs_save(&prefs);
    m3_switch_set_checked(d->sw_never_lock, prefs.never_lock_recording, true);
    hw_haptic_tap();
}

static void disp_retheme(disp_page_t *d)
{
    const m3_theme_t *th = m3_theme_get();
    slider_retheme(&d->br_slider);
    seg_group_apply(&d->lock_seg, d->lock_seg.selected, false);
    seg_group_apply(&d->pal_seg, d->pal_seg.selected, false);
    for (int i = 0; i < 3; i++) {
        if (d->sec_lbls[i]) lv_obj_set_style_text_color(d->sec_lbls[i], th->primary, 0);
    }
    if (d->col) lv_obj_set_style_bg_color(d->col, th->primary, LV_PART_SCROLLBAR);
    if (d->row_never_lock && lv_obj_get_child_count(d->row_never_lock) > 0)
        lv_obj_set_style_text_color(lv_obj_get_child(d->row_never_lock, 0), th->primary, 0);
    if (d->row_pin && lv_obj_get_child_count(d->row_pin) > 0)
        lv_obj_set_style_text_color(lv_obj_get_child(d->row_pin, 0), th->primary, 0);
    if (d->sw_never_lock) {
        hw_ui_prefs_t prefs;
        hw_ui_prefs_get(&prefs);
        m3_switch_set_checked(d->sw_never_lock, prefs.never_lock_recording, false);
    }
    if (d->toast_pill) lv_obj_set_style_bg_color(d->toast_pill, th->primary_container, 0);
    if (d->toast_lbl)  lv_obj_set_style_text_color(d->toast_lbl, th->on_primary_container, 0);
}

static void on_palette_select(int idx, void *user)
{
    disp_page_t *d = (disp_page_t *)user;
    if (!d || idx < 0 || idx >= M3_PALETTE_COUNT) return;
    m3_palette_id_t pal = (m3_palette_id_t)idx;
    hw_haptic_tap();
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    prefs.theme = pal;
    hw_ui_prefs_save(&prefs);
    if (d->ctx && d->ctx->host && d->ctx->host->set_palette) d->ctx->host->set_palette(pal);
    if (d->ctx) settings_rebuild_main(d->ctx);
    disp_retheme(d);
}

static void disp_on_tick(void *raw_ctx, const hw_snapshot_t *s)
{
    settings_ctx_t *ctx = (settings_ctx_t *)raw_ctx;
    disp_page_t *d = ctx ? (disp_page_t *)ctx->sound_disp_state : NULL;
    if (!d || !s) return;
    if (!d->br_slider.dragging && s->brightness != d->br_slider.val)
        slider_apply_visual(&d->br_slider, s->brightness);
    disp_sync_pin_badge(d);
}

static void on_disp_pop(void *user)
{
    disp_page_t *d = (disp_page_t *)user;
    if (!d) return;
    if (d->active_pin) d->active_pin->disp = NULL;
    if (d->ctx && !d->ctx->destroyed && d->ctx->sound_disp_state == d) {
        d->ctx->sound_disp_state = NULL;
        d->ctx->tick_sound_disp = NULL;
    }
    free(d);
}

void settings_open_display(settings_ctx_t *ctx)
{
    if (!ctx || ctx->destroyed) return;
    disp_page_t *d = calloc(1, sizeof(*d));
    if (!d) return;
    d->ctx = ctx;

    d->page = settings_push_subpage(ctx, "显示", on_disp_pop, d, &d->col);
    ctx->sound_disp_state = d;
    ctx->tick_sound_disp = disp_on_tick;

    hw_snapshot_t snap;
    hw_snapshot(&snap);
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);

    build_slider_card(d->col, &d->br_slider, M3_ICON_SUN, "亮度", 5, 100,
                      snap.brightness >= 5 ? snap.brightness : prefs.brightness,
                      on_brightness_change, d);

    d->sec_lbls[0] = m3_create_section_label(d->col, "自动锁屏");
    lv_obj_set_width(d->sec_lbls[0], 296);
    static const char *const k_lock_lbls[4] = { "15秒", "30秒", "1分钟", "2分钟" };
    int lock_idx = 1;
    for (int i = 0; i < 4; i++) if (k_lock_secs[i] == prefs.auto_lock_sec) lock_idx = i;
    build_seg_group(d->col, &d->lock_seg, 4, k_lock_lbls, NULL, false,
                    lock_idx, on_auto_lock_select, d);

    d->sec_lbls[1] = m3_create_section_label(d->col, "锁屏与安全");
    lv_obj_set_width(d->sec_lbls[1], 296);
    lv_obj_t *grp = m3_create_group(d->col, 296);
    d->row_never_lock = settings_add_switch_row(grp, M3_ICON_MIC, "录音时永不锁屏", NULL,
                                                prefs.never_lock_recording,
                                                on_never_lock_toggle, d, &d->sw_never_lock);
    d->row_pin = settings_add_nav_row(grp, M3_ICON_LOCK, "屏幕锁定 (PIN)",
                                      hw_pin_is_set() ? "已开启" : "无",
                                      on_open_pin_subpage, d, &d->pin_val_lbl);

    d->sec_lbls[2] = m3_create_section_label(d->col, "主题配色");
    lv_obj_set_width(d->sec_lbls[2], 296);
    static const char *const k_pal_lbls[3] = { "Pixel 蓝", "Wear 紫", "鼠尾草绿" };
    int pal_idx = ((unsigned)prefs.theme < M3_PALETTE_COUNT) ? (int)prefs.theme : 0;
    build_seg_group(d->col, &d->pal_seg, 3, k_pal_lbls, NULL, true,
                    pal_idx, on_palette_select, d);

    const m3_theme_t *th = m3_theme_get();
    d->toast_pill = m3_create_clean_obj(d->page);
    lv_obj_set_size(d->toast_pill, LV_SIZE_CONTENT, 38);
    lv_obj_align(d->toast_pill, LV_ALIGN_BOTTOM_MID, 0, -18);
    lv_obj_set_style_radius(d->toast_pill, 19, 0);
    lv_obj_set_style_bg_color(d->toast_pill, th->primary_container, 0);
    lv_obj_set_style_bg_opa(d->toast_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(d->toast_pill, 16, 0);
    lv_obj_set_layout(d->toast_pill, LV_LAYOUT_FLEX);
    lv_obj_set_flex_align(d->toast_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(d->toast_pill, LV_OBJ_FLAG_HIDDEN | LV_OBJ_FLAG_FLOATING | LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_add_event_cb(d->toast_pill, toast_delete_cb, LV_EVENT_DELETE, NULL);

    d->toast_lbl = lv_label_create(d->toast_pill);
    lv_label_set_text(d->toast_lbl, "");
    lv_obj_set_style_text_font(d->toast_lbl, &font_cjk_14, 0);
    lv_obj_set_style_text_color(d->toast_lbl, th->on_primary_container, 0);
}
