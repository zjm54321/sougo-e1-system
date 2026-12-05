#ifndef M3_THEME_H
#define M3_THEME_H
#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t background;
    uint32_t surface;
    uint32_t high;
    uint32_t primary;
    uint32_t on_primary;
    uint32_t primary_container;
    uint32_t on_primary_container;
    uint32_t secondary;
    uint32_t secondary_container;
    uint32_t on_secondary_container;
    uint32_t tertiary;
    uint32_t tertiary_container;
    uint32_t on_tertiary_container;
    uint32_t coral;
    uint32_t on_coral;
    uint32_t coral_container;
    uint32_t on_coral_container;
    uint32_t amber;
    uint32_t outline;
    uint32_t text;
    uint32_t muted;
} m3_palette_t;

typedef enum {
    M3_SCREEN,
    M3_CARD,
    M3_HIGH,
    M3_TONAL,
    M3_TONAL_SEC,
    M3_TONAL_TERT,
    M3_CORAL_TONAL,
    M3_CORAL_FILLED,
    M3_FILLED,
    M3_PILL,
    M3_TEXT,
    M3_MUTED,
    M3_SLIDER_TRACK,
    M3_SLIDER_FILL,
    M3_SLIDER_THUMB,
    M3_WATCH_SLIDER_TRACK,
    M3_WATCH_SLIDER_FILL,
    M3_WATCH_SLIDER_KNOB,
    M3_BAR_TRACK,
    M3_BAR_FILL,
    M3_STYLE_COUNT
} m3_style_id_t;

extern m3_palette_t m3;

void m3_theme_init(bool light);
void m3_theme_set_light(bool light);
bool m3_theme_is_light(void);
void m3_style(lv_obj_t *obj, m3_style_id_t id, lv_style_selector_t selector);
void m3_make_expressive(lv_obj_t *obj, bool is_pill);

lv_obj_t *m3_box(lv_obj_t *parent, int x, int y, int w, int h, m3_style_id_t style);
lv_obj_t *m3_label(lv_obj_t *parent, const char *text, int x, int y, int w,
                   const lv_font_t *font, bool muted);
lv_obj_t *m3_button(lv_obj_t *parent, const char *text, int x, int y, int w, int h,
                    m3_style_id_t style, const lv_font_t *font,
                    lv_event_cb_t callback, void *data);
lv_obj_t *m3_slider(lv_obj_t *parent, int x, int y, int w, int min, int max,
                    int value, lv_event_cb_t callback, void *data);
lv_obj_t *m3_watch_slider(lv_obj_t *parent, int x, int y, int w, int h,
                          int min, int max, int value,
                          const char *icon, const char *initial_val,
                          lv_obj_t **out_val_label, lv_obj_t **out_icon_label,
                          lv_event_cb_t callback, void *data);
lv_obj_t *m3_bar(lv_obj_t *parent, int x, int y, int w, int h, int min, int max, int value);
#endif
