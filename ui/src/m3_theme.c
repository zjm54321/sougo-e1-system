#include "m3_theme.h"
#include "font_cjk.h"

m3_palette_t m3;
static lv_style_t styles[M3_STYLE_COUNT];
static lv_style_t style_press_squircle;
static lv_style_t style_press_pill;
static lv_style_t style_expressive_base;
static lv_style_transition_dsc_t press_trans;
static const lv_style_prop_t press_props[] = {
    LV_STYLE_TRANSFORM_SCALE_X,
    LV_STYLE_TRANSFORM_SCALE_Y,
    LV_STYLE_RADIUS,
    LV_STYLE_BG_COLOR,
    LV_STYLE_BG_OPA,
    0
};
static bool light_mode;

/* Wear OS Material 3 Expressive — Obsidian Indigo + Luminous Lime / Cyan / Coral */
static const m3_palette_t dark = {
    .background             = 0x0B0D14,
    .surface                = 0x161A26,
    .high                   = 0x22283A,
    .primary                = 0xC8F560,
    .on_primary             = 0x111E00,
    .primary_container      = 0x283B12,
    .on_primary_container   = 0xDCFF8E,
    .secondary              = 0x7CE4FF,
    .secondary_container    = 0x153546,
    .on_secondary_container = 0xB8F1FF,
    .tertiary               = 0xD7B2FF,
    .tertiary_container     = 0x35244F,
    .on_tertiary_container  = 0xEDD9FF,
    .coral                  = 0xFF5A52,
    .on_coral               = 0xFFFFFF,
    .coral_container        = 0x4A1A1D,
    .on_coral_container     = 0xFFD9D6,
    .amber                  = 0xFFC857,
    .outline                = 0x384058,
    .text                   = 0xF4F6FF,
    .muted                  = 0x99A4C2,
};

/* Wear OS Material 3 Expressive — Daylight Pastel Tonal */
static const m3_palette_t light = {
    .background             = 0xF2F5FC,
    .surface                = 0xFFFFFF,
    .high                   = 0xE5EBF8,
    .primary                = 0x2A6E12,
    .on_primary             = 0xFFFFFF,
    .primary_container      = 0xD6F6AF,
    .on_primary_container   = 0x123304,
    .secondary              = 0x006587,
    .secondary_container    = 0xCBEFFF,
    .on_secondary_container = 0x002E40,
    .tertiary               = 0x6B3FA8,
    .tertiary_container     = 0xEEDBFF,
    .on_tertiary_container  = 0x2B0C54,
    .coral                  = 0xD9322F,
    .on_coral               = 0xFFFFFF,
    .coral_container        = 0xFFDAD8,
    .on_coral_container     = 0x5C0C0E,
    .amber                  = 0xB56900,
    .outline                = 0xC4CCE0,
    .text                   = 0x121624,
    .muted                  = 0x55607A,
};

static void surface(m3_style_id_t id, uint32_t bg, uint32_t fg, int radius)
{
    lv_style_set_bg_color(&styles[id], lv_color_hex(bg));
    lv_style_set_bg_opa(&styles[id], LV_OPA_COVER);
    lv_style_set_text_color(&styles[id], lv_color_hex(fg));
    lv_style_set_radius(&styles[id], radius);
    lv_style_set_border_width(&styles[id], 0);
    lv_style_set_pad_all(&styles[id], 0);
    lv_style_set_shadow_width(&styles[id], 0);
}

void m3_theme_set_light(bool light_enabled)
{
    light_mode = light_enabled;
    m3 = light_enabled ? light : dark;

    surface(M3_SCREEN,       m3.background,          m3.text,                   0);
    surface(M3_CARD,         m3.surface,             m3.text,                   24);
    surface(M3_HIGH,         m3.high,                m3.text,                   22);
    surface(M3_TONAL,        m3.primary_container,   m3.on_primary_container,   22);
    surface(M3_TONAL_SEC,    m3.secondary_container, m3.on_secondary_container, 22);
    surface(M3_TONAL_TERT,   m3.tertiary_container,  m3.on_tertiary_container,  22);
    surface(M3_CORAL_TONAL,  m3.coral_container,     m3.on_coral_container,     24);
    surface(M3_CORAL_FILLED, m3.coral,               m3.on_coral,               LV_RADIUS_CIRCLE);
    surface(M3_FILLED,       m3.primary,             m3.on_primary,             LV_RADIUS_CIRCLE);
    surface(M3_PILL,         m3.high,                m3.text,                   LV_RADIUS_CIRCLE);

    lv_style_set_text_color(&styles[M3_TEXT],  lv_color_hex(m3.text));
    lv_style_set_text_color(&styles[M3_MUTED], lv_color_hex(m3.muted));

    /* Subtle hairline border on light-mode cards for crisp figure-ground elevation */
    lv_style_set_border_width(&styles[M3_CARD], light_enabled ? 1 : 0);
    lv_style_set_border_color(&styles[M3_CARD], lv_color_hex(m3.outline));

    /* Compact sliders (RGB & Timeout) */
    surface(M3_SLIDER_TRACK, m3.high,    m3.text, LV_RADIUS_CIRCLE);
    surface(M3_SLIDER_FILL,  m3.primary, m3.text, LV_RADIUS_CIRCLE);
    surface(M3_SLIDER_THUMB, m3.primary, m3.text, LV_RADIUS_CIRCLE);
    lv_style_set_pad_hor(&styles[M3_SLIDER_THUMB], 4);
    lv_style_set_pad_ver(&styles[M3_SLIDER_THUMB], 5);

    /* Chunky Wear OS 6 pill sliders */
    surface(M3_WATCH_SLIDER_TRACK, m3.high,              m3.text,                 LV_RADIUS_CIRCLE);
    surface(M3_WATCH_SLIDER_FILL,  m3.primary_container, m3.on_primary_container, LV_RADIUS_CIRCLE);
    surface(M3_WATCH_SLIDER_KNOB,  m3.primary,           m3.on_primary,           LV_RADIUS_CIRCLE);
    lv_style_set_pad_hor(&styles[M3_WATCH_SLIDER_KNOB], -14);
    lv_style_set_pad_ver(&styles[M3_WATCH_SLIDER_KNOB], -6);

    /* Progress / VU bars */
    surface(M3_BAR_TRACK, m3.high,    m3.text, LV_RADIUS_CIRCLE);
    surface(M3_BAR_FILL,  m3.primary, m3.text, LV_RADIUS_CIRCLE);

    for(int i = 0; i < M3_STYLE_COUNT; i++) {
        lv_obj_report_style_change(&styles[i]);
    }
}

void m3_theme_init(bool light_enabled)
{
    for(int i = 0; i < M3_STYLE_COUNT; i++) lv_style_init(&styles[i]);

    /* Material 3 Expressive spring physics: 140ms overshoot press squeeze + shape morph */
    lv_style_transition_dsc_init(&press_trans, press_props, lv_anim_path_overshoot, 140, 0, NULL);

    lv_style_init(&style_expressive_base);
    lv_style_set_transform_scale_x(&style_expressive_base, 256);
    lv_style_set_transform_scale_y(&style_expressive_base, 256);
    lv_style_set_transition(&style_expressive_base, &press_trans);

    lv_style_init(&style_press_squircle);
    lv_style_set_transform_scale_x(&style_press_squircle, 240); /* ~94% tactile spring squeeze */
    lv_style_set_transform_scale_y(&style_press_squircle, 240);
    lv_style_set_radius(&style_press_squircle, 14);             /* expressive corner morph on press */
    lv_style_set_bg_opa(&style_press_squircle, LV_OPA_90);
    lv_style_set_transition(&style_press_squircle, &press_trans);

    lv_style_init(&style_press_pill);
    lv_style_set_transform_scale_x(&style_press_pill, 240);
    lv_style_set_transform_scale_y(&style_press_pill, 240);
    lv_style_set_radius(&style_press_pill, 16);                 /* stadium pill morphs to tight rounded rect */
    lv_style_set_bg_opa(&style_press_pill, LV_OPA_90);
    lv_style_set_transition(&style_press_pill, &press_trans);

    m3_theme_set_light(light_enabled);
}

bool m3_theme_is_light(void) { return light_mode; }

void m3_style(lv_obj_t *obj, m3_style_id_t id, lv_style_selector_t selector)
{
    lv_obj_add_style(obj, &styles[id], selector);
}

void m3_make_expressive(lv_obj_t *obj, bool is_pill)
{
    lv_obj_set_style_transform_pivot_x(obj, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(obj, LV_PCT(50), 0);
    lv_obj_add_style(obj, &style_expressive_base, LV_PART_MAIN | LV_STATE_DEFAULT);
    lv_obj_add_style(obj, is_pill ? &style_press_pill : &style_press_squircle,
                     LV_PART_MAIN | LV_STATE_PRESSED);
}

lv_obj_t *m3_box(lv_obj_t *parent, int x, int y, int w, int h, m3_style_id_t style)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    m3_style(obj, style, 0);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}

lv_obj_t *m3_label(lv_obj_t *parent, const char *text, int x, int y, int w,
                   const lv_font_t *font, bool muted)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_remove_style_all(obj);
    m3_style(obj, muted ? M3_MUTED : M3_TEXT, 0);
    lv_obj_set_style_text_font(obj, font ? font : &font_cjk_14, 0);
    lv_obj_set_pos(obj, x, y);
    if(w > 0) lv_obj_set_width(obj, w);
    lv_label_set_text(obj, text);
    return obj;
}

lv_obj_t *m3_button(lv_obj_t *parent, const char *text, int x, int y, int w, int h,
                    m3_style_id_t style, const lv_font_t *font,
                    lv_event_cb_t callback, void *data)
{
    lv_obj_t *obj = lv_button_create(parent);
    lv_obj_remove_style_all(obj);
    m3_style(obj, style, 0);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);

    bool is_pill = (style == M3_FILLED || style == M3_CORAL_FILLED || style == M3_PILL);
    m3_make_expressive(obj, is_pill);

    if(callback) lv_obj_add_event_cb(obj, callback, LV_EVENT_CLICKED, data);
    if(text && text[0]) {
        lv_obj_t *label = lv_label_create(obj);
        lv_obj_set_style_text_font(label, font ? font : &font_cjk_14, 0);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(label, text);
        lv_obj_center(label);
    }
    return obj;
}

lv_obj_t *m3_slider(lv_obj_t *parent, int x, int y, int w, int min, int max,
                    int value, lv_event_cb_t callback, void *data)
{
    lv_obj_t *obj = lv_slider_create(parent);
    lv_obj_remove_style_all(obj);
    m3_style(obj, M3_SLIDER_TRACK, LV_PART_MAIN);
    m3_style(obj, M3_SLIDER_FILL,  LV_PART_INDICATOR);
    m3_style(obj, M3_SLIDER_THUMB, LV_PART_KNOB);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, 12);
    lv_obj_set_ext_click_area(obj, 14);
    lv_slider_set_range(obj, min, max);
    lv_slider_set_value(obj, value, LV_ANIM_OFF);
    if(callback) lv_obj_add_event_cb(obj, callback, LV_EVENT_VALUE_CHANGED, data);
    return obj;
}

lv_obj_t *m3_watch_slider(lv_obj_t *parent, int x, int y, int w, int h,
                          int min, int max, int value,
                          const char *icon, const char *initial_val,
                          lv_obj_t **out_val_label, lv_obj_t **out_icon_label,
                          lv_event_cb_t callback, void *data)
{
    lv_obj_t *obj = lv_slider_create(parent);
    lv_obj_remove_style_all(obj);
    m3_style(obj, M3_WATCH_SLIDER_TRACK, LV_PART_MAIN);
    m3_style(obj, M3_WATCH_SLIDER_FILL,  LV_PART_INDICATOR);
    m3_style(obj, M3_WATCH_SLIDER_KNOB,  LV_PART_KNOB);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_ext_click_area(obj, 6);
    lv_slider_set_range(obj, min, max);
    lv_slider_set_value(obj, value, LV_ANIM_OFF);
    if(callback) lv_obj_add_event_cb(obj, callback, LV_EVENT_VALUE_CHANGED, data);

    /* Non-clickable Wear OS icon + percentage overlays inside the chunky pill */
    lv_obj_t *ic = lv_label_create(obj);
    lv_obj_remove_style_all(ic);
    lv_obj_set_style_text_font(ic, &font_cjk_14, 0);
    lv_obj_set_style_text_color(ic, lv_color_hex(m3.text), 0);
    lv_label_set_text(ic, icon);
    lv_obj_align(ic, LV_ALIGN_LEFT_MID, 14, 0);
    lv_obj_remove_flag(ic, LV_OBJ_FLAG_CLICKABLE);
    if(out_icon_label) *out_icon_label = ic;

    lv_obj_t *vl = lv_label_create(obj);
    lv_obj_remove_style_all(vl);
    lv_obj_set_style_text_font(vl, &font_cjk_14, 0);
    lv_obj_set_style_text_color(vl, lv_color_hex(m3.text), 0);
    lv_label_set_text(vl, initial_val);
    lv_obj_align(vl, LV_ALIGN_RIGHT_MID, -14, 0);
    lv_obj_remove_flag(vl, LV_OBJ_FLAG_CLICKABLE);
    if(out_val_label) *out_val_label = vl;

    return obj;
}

lv_obj_t *m3_bar(lv_obj_t *parent, int x, int y, int w, int h, int min, int max, int value)
{
    lv_obj_t *obj = lv_bar_create(parent);
    lv_obj_remove_style_all(obj);
    m3_style(obj, M3_BAR_TRACK, LV_PART_MAIN);
    m3_style(obj, M3_BAR_FILL,  LV_PART_INDICATOR);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_bar_set_range(obj, min, max);
    lv_bar_set_value(obj, value, LV_ANIM_OFF);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    return obj;
}
