#ifndef SOGOU_SHELL_SCREENS_H
#define SOGOU_SHELL_SCREENS_H

#include "sogou_app_sdk.h"

#define MAX_SHELL_APPS 12
#define MAX_NOTIFICATIONS 8

typedef struct {
    char id[48];
    char title[64];
    char icon_glyph[16];
    char so_path[256];
    int order;
    void *dl_handle;
    const SogouAppDescriptor *desc;
} shell_app_entry_t;

typedef struct {
    char title[64];
    char body[160];
    char time_str[16];
    char icon_glyph[16];
    char target_app[32];
    char target_arg[32];
} shell_notif_t;

typedef enum {
    SHELL_VIEW_WATCHFACE     = 0,
    SHELL_VIEW_STATUS_TILE   = 1,
    SHELL_VIEW_QUICK_SETTINGS= 2,
    SHELL_VIEW_NOTIFICATIONS = 3,
    SHELL_VIEW_LAUNCHER      = 4,
    SHELL_VIEW_POWER_MENU    = 5,
    SHELL_VIEW_POWER_ADV     = 6,
    SHELL_VIEW_VOLUME_HUD    = 7,
    SHELL_VIEW_SHUTDOWN      = 8,
    SHELL_VIEW_APP           = 9
} shell_view_t;

typedef struct {
    void (*navigate)(shell_view_t view, bool animate);
    bool (*launch_app)(const char *app_id);
    bool (*launch_app_arg)(const char *app_id, const char *arg);
    void (*trigger_power)(hw_power_cmd_t cmd);
    void (*clear_notifications)(void);
    void (*open_notification)(int index);
    void (*bump_volume_timer)(void);
    const shell_app_entry_t *apps;
    int app_count;
    const shell_notif_t *notifs;
    int notif_count;
    bool smoke_mode;
} shell_cb_t;

lv_obj_t *shell_build_watchface(lv_obj_t *parent, const shell_cb_t *cb);
void      shell_update_watchface(lv_obj_t *screen, const hw_snapshot_t *snap, bool smoke);
void      shell_animate_watchface_wake(lv_obj_t *screen);

lv_obj_t *shell_build_launcher(lv_obj_t *parent, const shell_cb_t *cb);
lv_obj_t *shell_build_quick_settings(lv_obj_t *parent, const shell_cb_t *cb);
void      shell_update_quick_settings(lv_obj_t *screen, const hw_snapshot_t *snap, bool smoke);

lv_obj_t *shell_build_notifications(lv_obj_t *parent, const shell_cb_t *cb);
lv_obj_t *shell_build_status_tile(lv_obj_t *parent, const shell_cb_t *cb);
void      shell_update_status_tile(lv_obj_t *screen, const hw_snapshot_t *snap, bool smoke);

lv_obj_t *shell_build_power_menu(lv_obj_t *parent, const shell_cb_t *cb);
lv_obj_t *shell_build_power_advanced(lv_obj_t *parent, const shell_cb_t *cb);

lv_obj_t *shell_build_volume_hud(lv_obj_t *parent, const shell_cb_t *cb);
void      shell_update_volume_hud(lv_obj_t *screen, const hw_snapshot_t *snap);

lv_obj_t *shell_build_shutdown(lv_obj_t *parent, const char *message);

#endif /* SOGOU_SHELL_SCREENS_H */
