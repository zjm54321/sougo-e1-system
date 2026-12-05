#include "sogou_app_sdk.h"
#include "font_cjk.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

static m3_palette_id_t active_palette = M3_PALETTE_PIXEL_BLUE;
static m3_theme_t palettes[M3_PALETTE_COUNT];
static bool palettes_initialized = false;

static void init_palettes(void)
{
    if(palettes_initialized) return;

    /* 0: Pixel 蓝 (#A8C7FA / #062E6F / #004A77) on pure #000000 OLED */
    palettes[M3_PALETTE_PIXEL_BLUE] = (m3_theme_t){
        .id                   = M3_PALETTE_PIXEL_BLUE,
        .name                 = "Pixel 蓝",
        .bg                   = lv_color_hex(0x000000),
        .surface_low          = lv_color_hex(0x1C1D22),
        .surface              = lv_color_hex(0x26282E),
        .surface_high         = lv_color_hex(0x32353D),
        .waveform_bg          = lv_color_hex(0x181A20),
        .primary              = lv_color_hex(0xA8C7FA),
        .on_primary           = lv_color_hex(0x062E6F),
        .primary_container    = lv_color_hex(0x004A77),
        .on_primary_container = lv_color_hex(0xD3E3FD),
        .tertiary             = lv_color_hex(0xD0BCFF),
        .on_surface           = lv_color_hex(0xE8EAED),
        .on_surface_variant   = lv_color_hex(0x9AA0A6),
        .outline              = lv_color_hex(0x5F6368),
        .outline_variant      = lv_color_hex(0x3C4043),
        .error                = lv_color_hex(0xF2B8B5),
        .error_container      = lv_color_hex(0x8C1D18),
        .on_error_container   = lv_color_hex(0xFCEEEE),
    };

    /* 1: 薰衣草紫 (#D0BCFF / #381E72 / #4F378B) on pure #000000 OLED */
    palettes[M3_PALETTE_WEAR_PURPLE] = palettes[M3_PALETTE_PIXEL_BLUE];
    palettes[M3_PALETTE_WEAR_PURPLE].id                   = M3_PALETTE_WEAR_PURPLE;
    palettes[M3_PALETTE_WEAR_PURPLE].name                 = "薰衣草紫";
    palettes[M3_PALETTE_WEAR_PURPLE].primary              = lv_color_hex(0xD0BCFF);
    palettes[M3_PALETTE_WEAR_PURPLE].on_primary           = lv_color_hex(0x381E72);
    palettes[M3_PALETTE_WEAR_PURPLE].primary_container    = lv_color_hex(0x4F378B);
    palettes[M3_PALETTE_WEAR_PURPLE].on_primary_container = lv_color_hex(0xEADDFF);
    palettes[M3_PALETTE_WEAR_PURPLE].tertiary             = lv_color_hex(0xEFB8C8);

    /* 2: 鼠尾草绿 (#B7F397 / #133800 / #244F11) on pure #000000 OLED */
    palettes[M3_PALETTE_SAGE_GREEN] = palettes[M3_PALETTE_PIXEL_BLUE];
    palettes[M3_PALETTE_SAGE_GREEN].id                   = M3_PALETTE_SAGE_GREEN;
    palettes[M3_PALETTE_SAGE_GREEN].name                 = "鼠尾草绿";
    palettes[M3_PALETTE_SAGE_GREEN].primary              = lv_color_hex(0xB7F397);
    palettes[M3_PALETTE_SAGE_GREEN].on_primary           = lv_color_hex(0x133800);
    palettes[M3_PALETTE_SAGE_GREEN].primary_container    = lv_color_hex(0x244F11);
    palettes[M3_PALETTE_SAGE_GREEN].on_primary_container = lv_color_hex(0xD2F8BC);
    palettes[M3_PALETTE_SAGE_GREEN].tertiary             = lv_color_hex(0xA0CFD0);

    palettes_initialized = true;
}

const m3_theme_t *m3_theme_get(void)
{
    init_palettes();
    return &palettes[active_palette];
}

const m3_theme_t *m3_theme_palette(m3_palette_id_t id)
{
    init_palettes();
    if((unsigned)id >= M3_PALETTE_COUNT) id = M3_PALETTE_PIXEL_BLUE;
    return &palettes[id];
}

void m3_theme_set_palette(m3_palette_id_t id)
{
    init_palettes();
    if((unsigned)id >= M3_PALETTE_COUNT) id = M3_PALETTE_PIXEL_BLUE;
    active_palette = id;
}

m3_palette_id_t m3_theme_get_palette(void)
{
    init_palettes();
    return active_palette;
}

/* =========================================================================
 * Google Wear OS 6 MotionScheme.expressive() Damped Springs
 * ========================================================================= */

static int32_t eval_underdamped_spring(const lv_anim_t *a, double stiffness, double damping, double horizon_s)
{
    if(a->duration <= 0 || a->act_time >= a->duration) return a->end_value;
    if(a->act_time <= 0) return a->start_value;

    double u = (double)a->act_time / (double)a->duration;
    double t = u * horizon_s;
    double wn = sqrt(stiffness);
    double wd = wn * sqrt(1.0 - damping * damping);
    double decay = exp(-damping * wn * t);
    double y = 1.0 - decay * (cos(wd * t) + (damping / sqrt(1.0 - damping * damping)) * sin(wd * t));

    /* Smooth end-clamp over final 6% so endpoint settles cleanly at end_value */
    if(u > 0.94) {
        double blend = (u - 0.94) / 0.06;
        y = y * (1.0 - blend) + 1.0 * blend;
    }

    double val = (double)a->start_value + ((double)a->end_value - (double)a->start_value) * y;
    return (int32_t)llround(val);
}

int32_t m3_spring_fast_spatial(const lv_anim_t *a)
{
    /* MotionScheme.expressive().fastSpatialSpec(): stiffness=800, damping=0.70 */
    return eval_underdamped_spring(a, 800.0, 0.70, 0.36);
}

int32_t m3_spring_default_spatial(const lv_anim_t *a)
{
    /* MotionScheme.expressive().defaultSpatialSpec(): stiffness=350, damping=0.75 */
    return eval_underdamped_spring(a, 350.0, 0.75, 0.48);
}

int32_t m3_spring_slow_spatial(const lv_anim_t *a)
{
    /* MotionScheme.expressive().slowSpatialSpec(): stiffness=200, damping=0.80 */
    return eval_underdamped_spring(a, 200.0, 0.80, 0.62);
}

int32_t m3_spring_effects(const lv_anim_t *a)
{
    /* Critically damped spring (damping=1.0, stiffness=500): zero overshoot */
    if(a->duration <= 0 || a->act_time >= a->duration) return a->end_value;
    if(a->act_time <= 0) return a->start_value;

    double u = (double)a->act_time / (double)a->duration;
    double t = u * 0.38;
    double wn = sqrt(500.0);
    double y = 1.0 - exp(-wn * t) * (1.0 + wn * t);
    if(u > 0.92) {
        double blend = (u - 0.92) / 0.08;
        y = y * (1.0 - blend) + 1.0 * blend;
    }
    double val = (double)a->start_value + ((double)a->end_value - (double)a->start_value) * y;
    return (int32_t)llround(val);
}

/* =========================================================================
 * Pointer-Origin Material 3 Touch Ripple
 * ========================================================================= */

typedef struct {
    lv_color_t color;
    lv_opa_t peak_opa;
} ripple_cfg_t;

typedef struct {
    lv_obj_t *circle;
    int32_t cx;
    int32_t cy;
    int32_t max_d;
    lv_opa_t peak_opa;
} ripple_run_t;

static void ripple_anim_cb(void *var, int32_t v)
{
    ripple_run_t *run = (ripple_run_t *)var;
    if(!run || !run->circle) return;
    int32_t d = 14 + ((run->max_d - 14) * v) / 1000;
    if(d < 2) d = 2;
    lv_obj_set_size(run->circle, d, d);
    lv_obj_set_pos(run->circle, run->cx - d / 2, run->cy - d / 2);

    /* Fade in quickly then fade out smoothly */
    int32_t opa;
    if(v < 220) {
        opa = (run->peak_opa * v) / 220;
    } else {
        opa = (run->peak_opa * (1000 - v)) / 780;
    }
    if(opa < 0) opa = 0;
    if(opa > 255) opa = 255;
    lv_obj_set_style_bg_opa(run->circle, (lv_opa_t)opa, 0);
}

static void ripple_done_cb(lv_anim_t *a)
{
    ripple_run_t *run = (ripple_run_t *)a->var;
    if(run) {
        lv_obj_t *circle = run->circle;
        run->circle = NULL;
        if(circle) lv_obj_delete(circle); /* DELETE callback owns run. */
    }
}

static void ripple_circle_deleted_cb(lv_event_t *e)
{
    ripple_run_t *run = lv_event_get_user_data(e);
    run->circle = NULL;
    lv_anim_delete(run, ripple_anim_cb);
    free(run);
}

static void ripple_obj_deleted_cb(lv_event_t *e)
{
    ripple_cfg_t *cfg = (ripple_cfg_t *)lv_event_get_user_data(e);
    free(cfg);
}

static void ripple_pressed_cb(lv_event_t *e)
{
    lv_obj_t *target = lv_event_get_target_obj(e);
    ripple_cfg_t *cfg = (ripple_cfg_t *)lv_event_get_user_data(e);
    if(!target || !cfg) return;

    lv_area_t coords;
    lv_obj_get_coords(target, &coords);
    int32_t w = lv_area_get_width(&coords);
    int32_t h = lv_area_get_height(&coords);
    if(w <= 0 || h <= 0) return;

    int32_t cx = w / 2;
    int32_t cy = h / 2;
    lv_indev_t *indev = lv_indev_active();
    if(indev) {
        lv_point_t pt;
        lv_indev_get_point(indev, &pt);
        cx = pt.x - coords.x1;
        cy = pt.y - coords.y1;
        if(cx < 0) cx = 0;
        if(cx > w) cx = w;
        if(cy < 0) cy = 0;
        if(cy > h) cy = h;
    }

    int32_t dx = cx > (w - cx) ? cx : (w - cx);
    int32_t dy = cy > (h - cy) ? cy : (h - cy);
    int32_t max_r = (int32_t)ceil(sqrt((double)dx * dx + (double)dy * dy)) + 6;

    lv_obj_t *circle = lv_obj_create(target);
    lv_obj_remove_style_all(circle);
    lv_obj_add_flag(circle, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_FLOATING);
    lv_obj_remove_flag(circle, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(circle, cfg->color, 0);
    lv_obj_set_style_bg_opa(circle, LV_OPA_0, 0);
    lv_obj_set_size(circle, 14, 14);
    lv_obj_set_pos(circle, cx - 7, cy - 7);

    ripple_run_t *run = calloc(1, sizeof(*run));
    if(!run) {
        lv_obj_delete(circle);
        return;
    }
    run->circle = circle;
    run->cx = cx;
    run->cy = cy;
    run->max_d = max_r * 2;
    run->peak_opa = cfg->peak_opa;
    lv_obj_add_event_cb(circle, ripple_circle_deleted_cb, LV_EVENT_DELETE, run);

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, run);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_duration(&a, 340);
    lv_anim_set_path_cb(&a, m3_spring_effects);
    lv_anim_set_exec_cb(&a, ripple_anim_cb);
    lv_anim_set_completed_cb(&a, ripple_done_cb);
    lv_anim_start(&a);
}

void m3_attach_ripple(lv_obj_t *obj, lv_color_t ripple_color, lv_opa_t peak_opa)
{
    if(!obj) return;
    ripple_cfg_t *cfg = malloc(sizeof(*cfg));
    if(!cfg) return;
    cfg->color = ripple_color;
    cfg->peak_opa = peak_opa;
    lv_obj_set_style_clip_corner(obj, true, 0);
    lv_obj_add_event_cb(obj, ripple_pressed_cb, LV_EVENT_PRESSED, cfg);
    lv_obj_add_event_cb(obj, ripple_obj_deleted_cb, LV_EVENT_DELETE, cfg);
}

/* =========================================================================
 * Expressive Shape Morph & Center Bloom Helpers
 * ========================================================================= */

static void morph_radius_exec(void *var, int32_t v)
{
    lv_obj_t *obj = (lv_obj_t *)var;
    if(obj && lv_obj_is_valid(obj)) {
        lv_obj_set_style_radius(obj, v, 0);
    }
}

void m3_morph_radius(lv_obj_t *obj, int32_t from_r, int32_t to_r, uint32_t duration_ms)
{
    if(!obj) return;
    lv_anim_delete(obj, morph_radius_exec);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_values(&a, from_r, to_r);
    lv_anim_set_duration(&a, duration_ms);
    lv_anim_set_path_cb(&a, m3_spring_fast_spatial);
    lv_anim_set_exec_cb(&a, morph_radius_exec);
    lv_anim_start(&a);
}

static void bloom_scale_exec(void *var, int32_t v)
{
    lv_obj_t *obj = (lv_obj_t *)var;
    if(obj && lv_obj_is_valid(obj)) {
        lv_obj_set_style_transform_scale(obj, v, 0);
    }
}

void m3_animate_bloom(lv_obj_t *obj, int32_t from_scale, int32_t to_scale, uint32_t duration_ms)
{
    if(!obj) return;
    lv_anim_delete(obj, bloom_scale_exec);
    lv_obj_set_style_transform_pivot_x(obj, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(obj, LV_PCT(50), 0);
    lv_obj_set_style_transform_scale(obj, from_scale, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_values(&a, from_scale, to_scale);
    lv_anim_set_duration(&a, duration_ms);
    lv_anim_set_path_cb(&a, m3_spring_default_spatial);
    lv_anim_set_exec_cb(&a, bloom_scale_exec);
    lv_anim_start(&a);
}

/* =========================================================================
 * Shared Material 3 Expressive Widget Builders
 * ========================================================================= */

lv_obj_t *m3_create_clean_obj(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    /* Containers are decorative unless a builder explicitly makes them interactive.
     * Keep SCROLL_CHAIN_VER so vertical drags over child rows always scroll parent lists smoothly. */
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_GESTURE_BUBBLE | LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    return obj;
}

lv_obj_t *m3_create_card(lv_obj_t *parent, int32_t w, int32_t h, int32_t radius)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *card = m3_create_clean_obj(parent);
    if(w > 0) lv_obj_set_width(card, w);
    if(h > 0) lv_obj_set_height(card, h);
    lv_obj_set_style_radius(card, radius, 0);
    lv_obj_set_style_bg_color(card, th->surface_low, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(card, 14, 0);
    return card;
}

/* Wear OS 6 M3 Expressive Grouped Card container:
 * 24px outer rounded clipping mask + 3px pure-black gap between 8px inner-corner rows. */
lv_obj_t *m3_create_group(lv_obj_t *parent, int32_t w)
{
    lv_obj_t *grp = m3_create_clean_obj(parent);
    lv_obj_set_size(grp, w > 0 ? w : 296, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(grp, 24, 0);
    lv_obj_set_style_clip_corner(grp, true, 0);
    lv_obj_set_style_bg_opa(grp, LV_OPA_TRANSP, 0);
    lv_obj_set_layout(grp, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(grp, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(grp, 3, 0);
    return grp;
}

lv_obj_t *m3_create_group_item(lv_obj_t *group, int32_t h)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *item = m3_create_clean_obj(group);
    lv_obj_set_width(item, LV_PCT(100));
    lv_obj_set_height(item, h > 0 ? h : LV_SIZE_CONTENT);
    lv_obj_set_style_radius(item, M3_CORNER_SM, 0);
    lv_obj_set_style_bg_color(item, th->surface_low, 0);
    lv_obj_set_style_bg_opa(item, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(item, 14, 0);
    lv_obj_set_layout(item, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(item, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(item, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return item;
}

lv_obj_t *m3_create_section_label(lv_obj_t *parent, const char *text)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text ? text : "");
    lv_obj_set_style_text_font(lbl, &font_cjk_14, 0);
    lv_obj_set_style_text_color(lbl, th->primary, 0);
    lv_obj_set_style_pad_left(lbl, 12, 0);
    lv_obj_set_style_pad_top(lbl, 6, 0);
    lv_obj_set_style_pad_bottom(lbl, 2, 0);
    return lbl;
}

lv_obj_t *m3_create_radio(lv_obj_t *parent, bool selected)
{
    lv_obj_t *r = m3_create_clean_obj(parent);
    lv_obj_set_size(r, 22, 22);
    lv_obj_set_style_radius(r, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(r, 2, 0);

    lv_obj_t *dot = m3_create_clean_obj(r);
    lv_obj_set_size(dot, 12, 12);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_center(dot);

    m3_radio_set_selected(r, selected);
    return r;
}

void m3_radio_set_selected(lv_obj_t *radio, bool selected)
{
    if(!radio || lv_obj_get_child_count(radio) < 1) return;
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *dot = lv_obj_get_child(radio, 0);
    if(selected) {
        lv_obj_set_style_border_color(radio, th->primary, 0);
        lv_obj_set_style_bg_color(dot, th->primary, 0);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_set_style_border_color(radio, th->outline, 0);
        lv_obj_add_flag(dot, LV_OBJ_FLAG_HIDDEN);
    }
}

lv_obj_t *m3_create_pill_btn(lv_obj_t *parent, const char *icon, const char *label,
                             lv_color_t bg, lv_color_t fg, int32_t w, int32_t h)
{
    lv_obj_t *btn = m3_create_clean_obj(parent);
    if(w > 0) lv_obj_set_width(btn, w);
    else lv_obj_set_width(btn, LV_SIZE_CONTENT);
    lv_obj_set_height(btn, h);
    lv_obj_set_style_radius(btn, h / 2, 0);
    lv_obj_set_style_bg_color(btn, bg, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_hor(btn, 14, 0);
    lv_obj_set_layout(btn, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btn, 6, 0);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    m3_attach_ripple(btn, fg, LV_OPA_30);

    if(icon && icon[0]) {
        lv_obj_t *ic = lv_label_create(btn);
        lv_label_set_text(ic, icon);
        lv_obj_set_style_text_font(ic, h <= 38 ? &font_icon_20 : &font_icon_22, 0);
        lv_obj_set_style_text_color(ic, fg, 0);
    }
    if(label && label[0]) {
        lv_obj_t *lb = lv_label_create(btn);
        lv_label_set_text(lb, label);
        lv_obj_set_style_text_font(lb, h <= 38 ? &font_cjk_14 : &font_cjk_16, 0);
        lv_obj_set_style_text_color(lb, fg, 0);
    }
    return btn;
}

/* Chunky Wear OS 6 Material 3 Expressive Switch (50x30 pill track + dynamic thumb) */
lv_obj_t *m3_create_switch(lv_obj_t *parent, bool checked)
{
    lv_obj_t *sw = m3_create_clean_obj(parent);
    lv_obj_set_size(sw, 50, 30);
    lv_obj_set_style_radius(sw, 15, 0);
    lv_obj_add_flag(sw, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);

    lv_obj_t *thumb = m3_create_clean_obj(sw);
    lv_obj_set_style_radius(thumb, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(thumb, LV_OPA_COVER, 0);

    m3_switch_set_checked(sw, checked, false);
    return sw;
}

static void switch_x_exec(void *var, int32_t v)
{
    lv_obj_t *obj = (lv_obj_t *)var;
    if(obj && lv_obj_is_valid(obj)) lv_obj_set_x(obj, v);
}

void m3_switch_set_checked(lv_obj_t *sw, bool checked, bool animate)
{
    if(!sw || lv_obj_get_child_count(sw) < 1) return;
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *thumb = lv_obj_get_child(sw, 0);
    lv_anim_delete(thumb, switch_x_exec);

    if(checked) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(sw, th->primary, 0);
        lv_obj_set_style_border_width(sw, 0, 0);
        lv_obj_set_size(thumb, 22, 22);
        lv_obj_set_style_bg_color(thumb, th->on_primary, 0);
        lv_obj_set_y(thumb, 4);
        if(animate) {
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, thumb);
            lv_anim_set_values(&a, lv_obj_get_x(thumb), 24);
            lv_anim_set_duration(&a, 240);
            lv_anim_set_path_cb(&a, m3_spring_fast_spatial);
            lv_anim_set_exec_cb(&a, switch_x_exec);
            lv_anim_start(&a);
        } else {
            lv_obj_set_x(thumb, 24);
        }
    } else {
        lv_obj_remove_state(sw, LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(sw, th->surface_high, 0);
        lv_obj_set_style_border_width(sw, 2, 0);
        lv_obj_set_style_border_color(sw, th->outline, 0);
        lv_obj_set_size(thumb, 16, 16);
        lv_obj_set_style_bg_color(thumb, th->on_surface_variant, 0);
        lv_obj_set_y(thumb, 5);
        if(animate) {
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, thumb);
            lv_anim_set_values(&a, lv_obj_get_x(thumb), 5);
            lv_anim_set_duration(&a, 240);
            lv_anim_set_path_cb(&a, m3_spring_fast_spatial);
            lv_anim_set_exec_cb(&a, switch_x_exec);
            lv_anim_start(&a);
        } else {
            lv_obj_set_x(thumb, 5);
        }
    }
}

lv_obj_t *m3_create_app_topbar(lv_obj_t *parent, const char *title,
                               lv_event_cb_t on_back, void *user_data)
{
    const m3_theme_t *th = m3_theme_get();
    lv_obj_t *bar = m3_create_clean_obj(parent);
    lv_obj_set_size(bar, 320, 46);
    lv_obj_set_pos(bar, 0, 0);
    lv_obj_set_style_bg_color(bar, th->bg, 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);

    if(on_back) {
        lv_obj_t *back = m3_create_clean_obj(bar);
        lv_obj_set_size(back, 38, 38);
        lv_obj_set_pos(back, 10, 4);
        lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(back, th->surface_low, 0);
        lv_obj_set_style_bg_opa(back, LV_OPA_COVER, 0);
        lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
        m3_attach_ripple(back, th->primary, LV_OPA_30);
        lv_obj_add_event_cb(back, on_back, LV_EVENT_CLICKED, user_data);

        lv_obj_t *ic = lv_label_create(back);
        lv_label_set_text(ic, M3_ICON_BACK);
        lv_obj_set_style_text_font(ic, &font_icon_20, 0);
        lv_obj_set_style_text_color(ic, th->on_surface, 0);
        lv_obj_center(ic);
    }

    lv_obj_t *lbl = lv_label_create(bar);
    lv_label_set_text(lbl, title ? title : "");
    lv_obj_set_style_text_font(lbl, &font_cjk_18, 0);
    lv_obj_set_style_text_color(lbl, th->on_surface, 0);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 0);

    return bar;
}
