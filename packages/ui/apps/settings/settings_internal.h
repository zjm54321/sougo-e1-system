#ifndef SOGOU_SETTINGS_INTERNAL_H
#define SOGOU_SETTINGS_INTERNAL_H

#include "sogou_app_sdk.h"
#include "shell_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    lv_obj_t *root;
    const SogouAppHost *host;
    lv_obj_t *main_col;

    /* Top-level dynamic value badges on the 8-section main list */
    lv_obj_t *val_net;
    lv_obj_t *val_conn;
    lv_obj_t *val_sound;
    lv_obj_t *val_display;
    lv_obj_t *val_storage;
    lv_obj_t *val_battery;
    lv_obj_t *val_system;
    lv_obj_t *val_about;

    /* Per-module live refresh hooks (called on on_tick when non-NULL) */
    void (*tick_net_conn)(void *ctx, const hw_snapshot_t *s);
    void (*tick_sound_disp)(void *ctx, const hw_snapshot_t *s);
    void (*tick_stor_batt)(void *ctx, const hw_snapshot_t *s);
    void (*tick_sys_about)(void *ctx, const hw_snapshot_t *s);

    /* Opaque per-module active subpage state pointers (cleared on pop) */
    void *net_conn_state;
    void *sound_disp_state;
    void *stor_batt_state;
    void *sys_about_state;

    uint32_t last_rev;
    uint32_t last_poll_ms;
    bool destroyed;
} settings_ctx_t;

/* Shared Wear OS 6 page builders implemented in app_settings.c */
lv_obj_t *settings_push_subpage(settings_ctx_t *ctx, const char *title,
                                void (*on_pop)(void *), void *user,
                                lv_obj_t **out_col);
lv_obj_t *settings_add_nav_row(lv_obj_t *group, const char *icon,
                               const char *title, const char *value,
                               lv_event_cb_t cb, void *user,
                               lv_obj_t **out_val_lbl);
lv_obj_t *settings_add_switch_row(lv_obj_t *group, const char *icon,
                                  const char *title, const char *sub,
                                  bool checked, lv_event_cb_t cb, void *user,
                                  lv_obj_t **out_sw);
lv_obj_t *settings_add_info_row(lv_obj_t *group, const char *title,
                                const char *value, lv_obj_t **out_val_lbl);
void settings_refresh_main_values(settings_ctx_t *ctx, const hw_snapshot_t *s);
void settings_rebuild_main(settings_ctx_t *ctx);

/* Subpage entry points owned by the 4 parallel modules */
void settings_open_network(settings_ctx_t *ctx);
void settings_open_wifi(settings_ctx_t *ctx);
void settings_open_connected(settings_ctx_t *ctx);
void settings_open_bluetooth(settings_ctx_t *ctx);
void settings_open_usb(settings_ctx_t *ctx);

void settings_open_sound(settings_ctx_t *ctx);
void settings_open_display(settings_ctx_t *ctx);

void settings_open_storage(settings_ctx_t *ctx);
void settings_open_battery(settings_ctx_t *ctx);

void settings_open_system(settings_ctx_t *ctx);
void settings_open_ota(settings_ctx_t *ctx);
void settings_open_about(settings_ctx_t *ctx);

#endif /* SOGOU_SETTINGS_INTERNAL_H */
