#include "sogou_app_sdk.h"
#include "shell_screens.h"
#include "shell_internal.h"
#include "src/display/lv_display_private.h"
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define VOLUME_DISMISS_MS       2500u
#define POWER_LONGPRESS_MS       700u
#define BOOTANIM_WAIT_MAX_MS    8000u

#define BOOTANIM_ACTIVE_PATH "/run/sogou/bootanim.active"
#define BOOTANIM_DONE_PATH   "/run/sogou/bootanim.done"
#define BOOTANIM_LOCK_PATH   "/run/sogou/bootanim.lock"
#define UI_READY_PATH        "/run/sogou/ui-ready"

static volatile sig_atomic_t running = 1;
static bool smoke_mode = false;
static bool stress_mode = false;
static uint32_t stress_ms;
static uint32_t ui_millis(void) { return stress_mode ? stress_ms : hw_millis(); }
static bool executing_action = false;

typedef enum {
    ACTION_NONE,
    ACTION_NAVIGATE,
    ACTION_APP,
    ACTION_POWER,
    ACTION_CLEAR,
    ACTION_PALETTE,
    ACTION_BACK,
    ACTION_UNLOCK,
    ACTION_PAIR_REPLY
} action_kind_t;

typedef struct {
    action_kind_t kind;
    shell_view_t view;
    bool animate;
    char app_id[48];
    char app_arg[48];
    hw_power_cmd_t power;
    m3_palette_id_t palette;
    bool accept;
} pending_action_t;

static pending_action_t pending_action;
static uint32_t shutdown_started_ms;
static hw_power_cmd_t shutdown_cmd;
static bool shutdown_requested;
static uint8_t preview_pixels[SOGOU_SCREEN_W * SOGOU_SCREEN_H * 3];
static uint8_t draw_buffer[SOGOU_SCREEN_W * 40 * 4] __attribute__((aligned(4)));
static unsigned flush_count = 0;

/* Bootanim zero-race framebuffer flush gating */
static lv_display_flush_cb_t g_real_fb_flush = NULL;
static bool g_fb_flush_gated = false;
static int g_fb_lock_fd = -1;

static shell_app_entry_t g_apps[MAX_SHELL_APPS];
static int g_app_count = 0;

static shell_notif_t g_notifs[MAX_NOTIFICATIONS];
static int g_notif_count = 0;

static lv_obj_t *g_root = NULL;
static lv_obj_t *g_view_obj = NULL;
static shell_view_t g_view = SHELL_VIEW_WATCHFACE;
static int g_active_app_idx = -1;
static void *g_active_app_ctx = NULL;
static uint32_t g_volume_deadline_ms = 0;
static uint32_t g_last_ui_refresh_ms = 0;
static uint32_t screen_off_since_ms;
static bool screen_off_tracked, auto_suspend_requested;
static bool g_usb_seen, g_usb_online;
static bool g_ac_online, g_charging;

#define BASE_STACK_MAX 24
#define OVERLAY_STACK_MAX 8
#define VIEW_PIN ((shell_view_t)100)
#define VIEW_PASSKEY ((shell_view_t)101)
typedef struct {
    shell_view_t view;
    lv_obj_t *obj;
    int app_idx;
    void *ctx;
    void (*on_pop)(void *);
    void *pop_user;
} view_frame_t;
static view_frame_t base_stack[BASE_STACK_MAX], overlay_stack[OVERLAY_STACK_MAX];
static unsigned base_count, overlay_count;
static bool pin_locked;
static hw_bt_pair_request_t pair_request;
static char pair_replied_mac[32], pair_replied_key[7];
static uint32_t last_modal_poll;
static unsigned tile_index;

static bool g_power_pressed = false;
static bool g_power_long_fired = false;
static bool g_power_woke = false;
static uint32_t g_power_down_ms = 0;

static shell_cb_t g_shell_cb;
static SogouAppHost g_app_host;
static void cancel_gesture(void);
static void finish_pin_unlock(void);
static void finish_pair_reply(void);

static void sig_stop(int sig)
{
    (void)sig;
    running = 0;
}

static bool bootanim_active(void)
{
    return access(BOOTANIM_ACTIVE_PATH, F_OK) == 0 && access(BOOTANIM_DONE_PATH, F_OK) != 0;
}

static void gated_fb_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    if(g_fb_flush_gated || !g_real_fb_flush || flock(g_fb_lock_fd, LOCK_SH | LOCK_NB) < 0) {
        lv_display_flush_ready(disp);
        return;
    }
    /* Also cover late startup and marker publication after the initial handoff probe. */
    if(bootanim_active()) lv_display_flush_ready(disp);
    else g_real_fb_flush(disp, area, px_map);
    flock(g_fb_lock_fd, LOCK_UN);
}

static void create_marker_atomic(const char *path)
{
    mkdir("/run/sogou", 0755);
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "%s.%d.tmp", path, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if(fd >= 0) {
        ssize_t w = write(fd, "1\n", 2);
        (void)w;
        close(fd);
        if(rename(tmp, path) != 0) unlink(tmp);
    }
}

/* =========================================================================
 * Manifest Scanner & Dynamic Plugin Loader (dlopen)
 * ========================================================================= */

static bool json_extract_str(const char *buf, const char *key, char *out, size_t sz)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(buf, pat);
    if(!p) return false;
    p = strchr(p + strlen(pat), ':');
    if(!p) return false;
    p++;
    while(*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if(*p != '"') return false;
    p++;
    size_t n = 0;
    while(*p && *p != '"' && n + 1 < sz) {
        if(*p == '\\' && p[1]) p++;
        out[n++] = *p++;
    }
    out[n] = 0;
    return true;
}

static int json_extract_int(const char *buf, const char *key, int fallback)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(buf, pat);
    if(!p) return fallback;
    p = strchr(p + strlen(pat), ':');
    if(!p) return fallback;
    return (int)strtol(p + 1, NULL, 10);
}

static const char *map_manifest_icon(const char *name)
{
    if(strcmp(name, "mic") == 0) return M3_ICON_MIC;
    if(strcmp(name, "graphic_eq") == 0) return M3_ICON_GRAPHIC_EQ;
    if(strcmp(name, "folder") == 0) return M3_ICON_FOLDER;
    if(strcmp(name, "headset_mic") == 0) return M3_ICON_HEADSET_MIC;
    if(strcmp(name, "settings") == 0) return M3_ICON_SETTINGS;
    return M3_ICON_SETTINGS;
}

static int cmp_apps_order(const void *a, const void *b)
{
    const shell_app_entry_t *aa = (const shell_app_entry_t *)a;
    const shell_app_entry_t *bb = (const shell_app_entry_t *)b;
    static const char *const order[] = { "recorder", "library", "bt-mic", "presenter" };
    int ar = 4, br = 4;
    for(int i = 0; i < 4; i++) {
        if(strcmp(aa->id, order[i]) == 0) ar = i;
        if(strcmp(bb->id, order[i]) == 0) br = i;
    }
    if(strcmp(aa->id, "settings") == 0) ar = 5;
    if(strcmp(bb->id, "settings") == 0) br = 5;
    if(ar != br) return ar - br;
    if(aa->order != bb->order) return aa->order - bb->order;
    return strcmp(aa->id, bb->id);
}

static void scan_app_plugins(const char *apps_dir)
{
    g_app_count = 0;
    DIR *d = opendir(apps_dir);
    if(!d) {
        fprintf(stderr, "[SystemUI] apps dir not found: %s\n", apps_dir);
        return;
    }

    struct dirent *ent;
    while((ent = readdir(d)) != NULL && g_app_count < MAX_SHELL_APPS) {
        if(ent->d_name[0] == '.') continue;
        char mpath[320];
        snprintf(mpath, sizeof(mpath), "%s/%s/manifest.json", apps_dir, ent->d_name);
        FILE *f = fopen(mpath, "r");
        if(!f) continue;

        char buf[2048];
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = 0;

        shell_app_entry_t *app = &g_apps[g_app_count];
        memset(app, 0, sizeof(*app));
        if(!json_extract_str(buf, "id", app->id, sizeof(app->id))) {
            snprintf(app->id, sizeof(app->id), "%.47s", ent->d_name);
        }
        if(!json_extract_str(buf, "title", app->title, sizeof(app->title))) {
            size_t id_len = strlen(app->id);
            if(id_len >= sizeof(app->title)) id_len = sizeof(app->title) - 1;
            memcpy(app->title, app->id, id_len);
            app->title[id_len] = 0;
        }
        char icon_name[32] = "settings";
        json_extract_str(buf, "icon", icon_name, sizeof(icon_name));
        snprintf(app->icon_glyph, sizeof(app->icon_glyph), "%s", map_manifest_icon(icon_name));

        char entry[64] = "app.so";
        json_extract_str(buf, "entry", entry, sizeof(entry));
        snprintf(app->so_path, sizeof(app->so_path), "%.180s/%.40s/%.30s", apps_dir, ent->d_name, entry);
        app->order = json_extract_int(buf, "order", 50);

        if(access(app->so_path, R_OK) == 0) {
            g_app_count++;
        }
    }
    closedir(d);

    if(g_app_count > 1) {
        qsort(g_apps, (size_t)g_app_count, sizeof(g_apps[0]), cmp_apps_order);
    }
}

static bool ensure_plugin_loaded(shell_app_entry_t *app)
{
    if(app->desc) return true;
    app->dl_handle = dlopen(app->so_path, RTLD_NOW | RTLD_LOCAL);
    if(!app->dl_handle) {
        fprintf(stderr, "[SystemUI] dlopen(%s) failed: %s\n", app->so_path, dlerror());
        return false;
    }
    dlerror();
    void *sym = dlsym(app->dl_handle, SOGOU_APP_ENTRY_SYMBOL);
    if(!sym) {
        fprintf(stderr, "[SystemUI] dlsym(%s) failed: %s\n", app->so_path, dlerror());
        dlclose(app->dl_handle);
        app->dl_handle = NULL;
        return false;
    }
    sogou_app_entry_fn entry_fn = NULL;
    memcpy(&entry_fn, &sym, sizeof(entry_fn));
    const SogouAppDescriptor *desc = entry_fn();
    if(!desc || desc->api_version != SOGOU_APP_API_VERSION) {
        fprintf(stderr, "[SystemUI] plugin ABI mismatch in %s\n", app->so_path);
        dlclose(app->dl_handle);
        app->dl_handle = NULL;
        return false;
    }
    app->desc = desc;
    return true;
}

static void unload_all_plugins(void)
{
    if(g_active_app_idx >= 0 && g_active_app_ctx && g_apps[g_active_app_idx].desc &&
       g_apps[g_active_app_idx].desc->on_destroy) {
        g_apps[g_active_app_idx].desc->on_destroy(g_active_app_ctx);
    }
    g_active_app_idx = -1;
    g_active_app_ctx = NULL;
    for(int i = 0; i < g_app_count; i++) {
        if(g_apps[i].dl_handle) {
            dlclose(g_apps[i].dl_handle);
            g_apps[i].dl_handle = NULL;
            g_apps[i].desc = NULL;
        }
    }
}

/* =========================================================================
 * Interactive Notifications & View Switching
 * ========================================================================= */

static void push_notification_ex(const char *title, const char *body, const char *icon,
                                 const char *target_app, const char *target_arg)
{
    if(g_notif_count >= MAX_NOTIFICATIONS) {
        memmove(&g_notifs[1], &g_notifs[0], (MAX_NOTIFICATIONS - 1) * sizeof(g_notifs[0]));
        g_notif_count = MAX_NOTIFICATIONS - 1;
    } else if(g_notif_count > 0) {
        memmove(&g_notifs[1], &g_notifs[0], (size_t)g_notif_count * sizeof(g_notifs[0]));
    }
    memset(&g_notifs[0], 0, sizeof(g_notifs[0]));
    snprintf(g_notifs[0].title, sizeof(g_notifs[0].title), "%s", title ? title : "系统");
    snprintf(g_notifs[0].body, sizeof(g_notifs[0].body), "%s", body ? body : "");
    snprintf(g_notifs[0].icon_glyph, sizeof(g_notifs[0].icon_glyph), "%s", icon ? icon : M3_ICON_NOTIF);
    snprintf(g_notifs[0].target_app, sizeof(g_notifs[0].target_app), "%s", target_app ? target_app : "settings");
    snprintf(g_notifs[0].target_arg, sizeof(g_notifs[0].target_arg), "%s", target_arg ? target_arg : "");

    if(smoke_mode) {
        snprintf(g_notifs[0].time_str, sizeof(g_notifs[0].time_str), "14:08");
    } else {
        time_t now = time(NULL);
        struct tm lt;
        localtime_r(&now, &lt);
        strftime(g_notifs[0].time_str, sizeof(g_notifs[0].time_str), "%H:%M", &lt);
    }
    g_notif_count++;
    g_shell_cb.notif_count = g_notif_count;
}

static void push_notification(const char *title, const char *body)
{
    const char *t = title ? title : "";
    const char *b = body ? body : "";
    if(strstr(t, "录音") || strstr(b, "录音")) {
        push_notification_ex(title, body, M3_ICON_MIC, "library", "");
    } else if(strstr(t, "电池") || strstr(b, "充电")) {
        push_notification_ex(title, body, M3_ICON_SHIELD, "settings", "battery");
    } else if(strstr(t, "USB") || strstr(b, "UAC2") || strstr(b, "MTP")) {
        push_notification_ex(title, body, M3_ICON_USB, "settings", "usb");
    } else if(strstr(t, "WLAN") || strstr(t, "Wi-Fi") || strstr(t, "蓝牙") || strstr(t, "网络")) {
        push_notification_ex(title, body, M3_ICON_WIFI, "settings", "network");
    } else {
        push_notification_ex(title, body, M3_ICON_UPDATE, "settings", "system");
    }
}

/* Append, don't prepend: indices captured by visible notification cards stay
 * stable. No LVGL objects or modal/view lifetimes change on cable transitions. */
static void observe_usb(const hw_snapshot_t *snap)
{
    if(g_usb_seen && snap->usb_online != g_usb_online && g_notif_count < MAX_NOTIFICATIONS) {
        shell_notif_t *n = &g_notifs[g_notif_count++];
        memset(n, 0, sizeof(*n));
        snprintf(n->title, sizeof(n->title), "USB %s", snap->usb_online ? "已连接" : "已断开");
        snprintf(n->body, sizeof(n->body), "%s", snap->usb_mode);
        snprintf(n->icon_glyph, sizeof(n->icon_glyph), "%s", M3_ICON_USB);
        snprintf(n->target_app, sizeof(n->target_app), "settings");
        snprintf(n->target_arg, sizeof(n->target_arg), "usb");
        if(smoke_mode) snprintf(n->time_str, sizeof(n->time_str), "14:08");
        else {
            time_t now = time(NULL);
            struct tm lt;
            localtime_r(&now, &lt);
            strftime(n->time_str, sizeof(n->time_str), "%H:%M", &lt);
        }
        g_shell_cb.notif_count = g_notif_count;
    }
    g_usb_seen = true;
    g_usb_online = snap->usb_online;
}

static void sync_view_aliases(void)
{
    view_frame_t *top = overlay_count ? &overlay_stack[overlay_count - 1] :
                        base_count ? &base_stack[base_count - 1] : NULL;
    g_view = top ? top->view : SHELL_VIEW_WATCHFACE;
    g_view_obj = top ? top->obj : NULL;
    if(overlay_count) lv_obj_add_flag(g_view_obj, LV_OBJ_FLAG_CLICKABLE);
    g_active_app_idx = -1; g_active_app_ctx = NULL;
    for(unsigned i = base_count; i > 0; i--) {
        if(base_stack[i - 1].app_idx >= 0) {
            g_active_app_idx = base_stack[i - 1].app_idx;
            g_active_app_ctx = base_stack[i - 1].ctx;
            break;
        }
    }
}

static void destroy_frame(view_frame_t *frame)
{
    cancel_gesture();
    if(frame->app_idx >= 0 && frame->ctx && g_apps[frame->app_idx].desc &&
       g_apps[frame->app_idx].desc->on_destroy)
        g_apps[frame->app_idx].desc->on_destroy(frame->ctx);
    if(frame->obj && lv_obj_is_valid(frame->obj)) {
        lv_anim_delete(frame->obj, NULL);
        lv_obj_delete(frame->obj);
    }
    if(frame->on_pop) frame->on_pop(frame->pop_user);
    memset(frame, 0, sizeof(*frame)); frame->app_idx = -1;
}

static void pop_overlay(void)
{
    if(!overlay_count) return;
    destroy_frame(&overlay_stack[--overlay_count]);
    sync_view_aliases();
}

static bool g_suppress_push_anim = false;

static void reset_page_transform(lv_obj_t *obj)
{
    if(!obj || !lv_obj_is_valid(obj)) return;
    lv_anim_delete(obj, NULL);
    lv_obj_set_pos(obj, 0, 0);
    lv_obj_set_style_transform_pivot_x(obj, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(obj, LV_PCT(50), 0);
    lv_obj_set_style_transform_scale_x(obj, 256, 0);
    lv_obj_set_style_transform_scale_y(obj, 256, 0);
}

static void page_slide_x(void *obj, int32_t x) { lv_obj_set_x(obj, x); }
static void page_scale_xy(void *obj, int32_t s)
{
    lv_obj_set_style_transform_scale_x(obj, s, 0);
    lv_obj_set_style_transform_scale_y(obj, s, 0);
}

static void animate_page_slide(lv_obj_t *obj, int32_t from)
{
    if(!obj || (smoke_mode && !stress_mode)) return;
    lv_anim_delete(obj, page_slide_x);
    lv_obj_set_x(obj, from);
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, obj);
    lv_anim_set_exec_cb(&anim, page_slide_x);
    lv_anim_set_values(&anim, from, 0);
    lv_anim_set_duration(&anim, 160);
    lv_anim_set_path_cb(&anim, m3_spring_effects);
    lv_anim_start(&anim);
}

/* Consistent zero-overshoot M3 spatial forward enter for Launcher, Apps & Settings subpages */
static void animate_forward_enter(lv_obj_t *obj)
{
    if(!obj || (smoke_mode && !stress_mode)) return;
    lv_anim_delete(obj, NULL);
    lv_obj_set_style_transform_pivot_x(obj, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(obj, LV_PCT(50), 0);
    lv_obj_set_pos(obj, 40, 0);
    lv_obj_set_style_transform_scale_x(obj, 248, 0);
    lv_obj_set_style_transform_scale_y(obj, 248, 0);

    lv_anim_t ax;
    lv_anim_init(&ax);
    lv_anim_set_var(&ax, obj);
    lv_anim_set_exec_cb(&ax, page_slide_x);
    lv_anim_set_values(&ax, 40, 0);
    lv_anim_set_duration(&ax, 160);
    lv_anim_set_path_cb(&ax, m3_spring_effects);
    lv_anim_start(&ax);

    lv_anim_t as;
    lv_anim_init(&as);
    lv_anim_set_var(&as, obj);
    lv_anim_set_exec_cb(&as, page_scale_xy);
    lv_anim_set_values(&as, 248, 256);
    lv_anim_set_duration(&as, 160);
    lv_anim_set_path_cb(&as, m3_spring_effects);
    lv_anim_start(&as);
}

static void pop_base(void)
{
    if(base_count <= 1) return;
    destroy_frame(&base_stack[--base_count]);
    lv_obj_t *revealed = base_stack[base_count - 1].obj;
    lv_obj_remove_flag(revealed, LV_OBJ_FLAG_HIDDEN);
    reset_page_transform(revealed);
    hw_presenter_set_active(base_stack[base_count - 1].app_idx >= 0 &&
        strcmp(g_apps[base_stack[base_count - 1].app_idx].id, "presenter") == 0);
    sync_view_aliases();
}

static void destroy_current_view(void)
{
    hw_touch_arb_reset();
    while(overlay_count) pop_overlay();
    while(base_count) destroy_frame(&base_stack[--base_count]);
    sync_view_aliases();
}

unsigned shell_base_depth(void) { return base_count; }
unsigned shell_overlay_depth(void) { return overlay_count; }
bool shell_pin_is_locked(void) { return pin_locked; }

void shell_app_push_page(lv_obj_t *page, void (*on_pop)(void *), void *user)
{
    if(!page || !base_count || g_active_app_idx < 0 || base_count >= BASE_STACK_MAX) return;
    lv_obj_set_parent(page, g_root);
    lv_obj_add_flag(base_stack[base_count - 1].obj, LV_OBJ_FLAG_HIDDEN);
    base_stack[base_count++] = (view_frame_t){
        .view = SHELL_VIEW_APP, .obj = page, .app_idx = -1, .on_pop = on_pop, .pop_user = user
    };
    lv_obj_remove_flag(page, LV_OBJ_FLAG_HIDDEN);
    reset_page_transform(page);
    sync_view_aliases();
    if(!g_suppress_push_anim && (!smoke_mode || stress_mode)) {
        if(g_active_app_idx >= 0 && strcmp(g_apps[g_active_app_idx].id, "recorder") == 0)
            animate_page_slide(page, 64);
        else
            animate_forward_enter(page);
    }
}

static bool shell_launch_app_arg(const char *app_id, const char *arg);

static void shell_navigate(shell_view_t target, bool animate)
{
    if(g_view == SHELL_VIEW_SHUTDOWN && target != SHELL_VIEW_SHUTDOWN) return;
    if((!smoke_mode || stress_mode) && !executing_action) {
        pending_action = (pending_action_t){ .kind = ACTION_NAVIGATE, .view = target, .animate = animate };
        return;
    }
    g_shell_cb.apps = g_apps;
    g_shell_cb.app_count = g_app_count;
    g_shell_cb.notifs = g_notifs;
    g_shell_cb.notif_count = g_notif_count;

    hw_snapshot_t snap;
    hw_snapshot(&snap);

    bool overlay = target == SHELL_VIEW_QUICK_SETTINGS || target == SHELL_VIEW_NOTIFICATIONS ||
                   target == SHELL_VIEW_POWER_MENU || target == SHELL_VIEW_POWER_ADV ||
                   target == SHELL_VIEW_VOLUME_HUD || target == SHELL_VIEW_SHUTDOWN;
    if(!overlay && overlay_count) {
        /* A shade/menu Back never destroys its underlying base page. */
        pop_overlay();
        return;
    }
    if(target == SHELL_VIEW_POWER_MENU && overlay_count &&
       overlay_stack[overlay_count - 1].view == SHELL_VIEW_POWER_ADV) {
        pop_overlay(); return;
    }
    if(overlay && overlay_count && overlay_stack[overlay_count - 1].view == target) return;
    if(!overlay && base_count && base_stack[base_count - 1].view == target) return;
    if(target == SHELL_VIEW_WATCHFACE && base_count) {
        while(base_count > 1) pop_base();
        return;
    }
    if((overlay && overlay_count >= OVERLAY_STACK_MAX) ||
       (!overlay && base_count >= BASE_STACK_MAX)) return;
    lv_obj_t *parent = overlay ? lv_layer_top() : g_root;
    lv_obj_t *obj = NULL;
    switch(target) {
    case SHELL_VIEW_WATCHFACE:
        obj = shell_build_watchface(parent, &g_shell_cb);
        shell_update_watchface(obj, &snap, smoke_mode);
        break;
    case SHELL_VIEW_STATUS_TILE:
        if(tile_index == 2) obj = shell_build_shortcuts_tile(parent);
        else {
            obj = shell_build_status_tile(parent, &g_shell_cb);
            shell_update_status_tile(obj, &snap, smoke_mode);
        }
        break;
    case SHELL_VIEW_QUICK_SETTINGS:
        obj = shell_build_quick_settings(parent, &g_shell_cb);
        shell_update_quick_settings(obj, &snap, smoke_mode);
        break;
    case SHELL_VIEW_NOTIFICATIONS:
        obj = shell_build_notifications(parent, &g_shell_cb);
        break;
    case SHELL_VIEW_LAUNCHER:
        obj = shell_build_launcher(parent, &g_shell_cb);
        break;
    case SHELL_VIEW_POWER_MENU:
        obj = shell_build_power_menu(parent, &g_shell_cb);
        break;
    case SHELL_VIEW_POWER_ADV:
        obj = shell_build_power_advanced(parent, &g_shell_cb);
        break;
    case SHELL_VIEW_VOLUME_HUD:
        obj = shell_build_volume_hud(parent, &g_shell_cb);
        shell_update_volume_hud(obj, &snap);
        g_volume_deadline_ms = ui_millis() + VOLUME_DISMISS_MS;
        break;
    case SHELL_VIEW_SHUTDOWN:
        obj = shell_build_shutdown(parent, "正在关机…");
        break;
    default:
        break;
    }

    if(!obj) return;
    view_frame_t frame = { .view = target, .obj = obj, .app_idx = -1 };
    if(overlay) overlay_stack[overlay_count++] = frame;
    else {
        if(base_count) lv_obj_add_flag(base_stack[base_count - 1].obj, LV_OBJ_FLAG_HIDDEN);
        base_stack[base_count++] = frame;
        hw_presenter_set_active(false);
    }
    sync_view_aliases();
    if(animate && (!smoke_mode || stress_mode)) {
        if(target == SHELL_VIEW_STATUS_TILE) animate_page_slide(obj, 64);
        else animate_forward_enter(obj);
    }
}

static bool shell_launch_app_arg(const char *app_id, const char *arg)
{
    if(!app_id) return false;
    if(g_view == SHELL_VIEW_SHUTDOWN) return false;
    int found = -1;
    for(int i = 0; i < g_app_count; i++) {
        if(strcmp(g_apps[i].id, app_id) == 0) { found = i; break; }
    }
    if(found < 0) return false;
    if((!smoke_mode || stress_mode) && !executing_action) {
        pending_action = (pending_action_t){ .kind = ACTION_APP };
        snprintf(pending_action.app_id, sizeof(pending_action.app_id), "%s", app_id);
        snprintf(pending_action.app_arg, sizeof(pending_action.app_arg), "%s", arg ? arg : "");
        return true;
    }
    if(!ensure_plugin_loaded(&g_apps[found])) return false;

    hw_route_set_arg(arg ? arg : "");
    while(overlay_count) pop_overlay();
    /* Only one active plugin at a time. Home and optional launcher survive. */
    while(base_count > 1 && base_stack[base_count - 1].view == SHELL_VIEW_APP) pop_base();
    if(base_count >= BASE_STACK_MAX) return false;
    if(base_count) lv_obj_add_flag(base_stack[base_count - 1].obj, LV_OBJ_FLAG_HIDDEN);

    const m3_theme_t *th = m3_theme_get();
    g_view_obj = m3_create_clean_obj(g_root);
    lv_obj_set_size(g_view_obj, SOGOU_SCREEN_W, SOGOU_SCREEN_H);
    lv_obj_set_pos(g_view_obj, 0, 0);
    lv_obj_set_style_bg_color(g_view_obj, th->bg, 0);
    lv_obj_set_style_bg_opa(g_view_obj, LV_OPA_COVER, 0);

    lv_obj_t *app_root = g_view_obj;
    unsigned frame_index = base_count++;
    base_stack[frame_index] = (view_frame_t){
        .view = SHELL_VIEW_APP, .obj = app_root, .app_idx = found
    };
    /* Publish the app frame before on_create: deep links may push a retained
     * subpage immediately, and its parent must already be on the stack. */
    sync_view_aliases();
    if(g_apps[found].desc->on_create)
        base_stack[frame_index].ctx = g_apps[found].desc->on_create(app_root, &g_app_host);
    sync_view_aliases();
    hw_presenter_set_active(strcmp(app_id, "presenter") == 0);
    if((!smoke_mode || stress_mode) && g_view_obj == app_root) {
        animate_forward_enter(app_root);
    }
    return true;
}

static bool shell_launch_app(const char *app_id)
{
    return shell_launch_app_arg(app_id, "");
}

static void shell_open_notification(int index)
{
    if(index < 0 || index >= g_notif_count) return;
    char app_id[32], arg[32];
    snprintf(app_id, sizeof(app_id), "%s", g_notifs[index].target_app);
    snprintf(arg, sizeof(arg), "%s", g_notifs[index].target_arg);
    if(app_id[0]) {
        shell_launch_app_arg(app_id, arg);
    }
}

static void shell_trigger_power(hw_power_cmd_t cmd)
{
    /* Only ordinary power commands are accepted. A/B activation belongs to
     * OTA, never to a manual UI request (including older plugin commands). */
    if((cmd < HW_POWER_REBOOT || cmd > HW_POWER_SUSPEND) && cmd != HW_POWER_MINIMAL) return;
    if(g_view == SHELL_VIEW_SHUTDOWN) return;
    if(cmd == HW_POWER_MINIMAL) {
        hw_snapshot_t snap; hw_snapshot(&snap);
        if(snap.dsp.recording) {
            hw_post_notice("录音中无法进入极简模式");
            return;
        }
    }
    if((!smoke_mode || stress_mode) && !executing_action) {
        pending_action = (pending_action_t){ .kind = ACTION_POWER, .power = cmd };
        return;
    }
    if(cmd == HW_POWER_SUSPEND) {
        while(overlay_count && (g_view == SHELL_VIEW_POWER_MENU || g_view == SHELL_VIEW_POWER_ADV))
            pop_overlay();
        hw_power_action(HW_POWER_SUSPEND);
        return;
    }
    const char *msg = (cmd == HW_POWER_POWEROFF) ? "正在关机…"
                     : (cmd == HW_POWER_LOADER)   ? "正在进入 Loader…"
                     : (cmd == HW_POWER_MINIMAL)  ? "正在进入极简模式…"
                                                  : "正在重启…";
    if(overlay_count >= OVERLAY_STACK_MAX) return;
    g_view = SHELL_VIEW_SHUTDOWN;
    g_view_obj = shell_build_shutdown(lv_layer_top(), msg);
    overlay_stack[overlay_count++] = (view_frame_t){
        .view = SHELL_VIEW_SHUTDOWN, .obj = g_view_obj, .app_idx = -1
    };
    sync_view_aliases();
    shutdown_cmd = cmd;
    shutdown_started_ms = ui_millis();
    shutdown_requested = false;
}

static void shell_clear_notifications(void)
{
    if((!smoke_mode || stress_mode) && !executing_action) {
        pending_action = (pending_action_t){ .kind = ACTION_CLEAR };
        return;
    }
    g_notif_count = 0;
    g_shell_cb.notif_count = 0;
    if(g_view == SHELL_VIEW_NOTIFICATIONS) {
        pop_overlay();
        shell_navigate(SHELL_VIEW_NOTIFICATIONS, false);
    }
}

static void shell_bump_volume_timer(void)
{
    g_volume_deadline_ms = ui_millis() + VOLUME_DISMISS_MS;
}

void shell_request_back(void)
{
    if(g_view == SHELL_VIEW_SHUTDOWN || g_view == VIEW_PIN) return;
    if((!smoke_mode || stress_mode) && !executing_action) {
        pending_action = (pending_action_t){ .kind = ACTION_BACK }; return;
    }
    if(overlay_count) {
        if(g_view == VIEW_PASSKEY) {
            hw_bt_reply_passkey(pair_request.mac, false);
            snprintf(pair_replied_mac, sizeof(pair_replied_mac), "%s", pair_request.mac);
            snprintf(pair_replied_key, sizeof(pair_replied_key), "%s", pair_request.passkey);
        }
        pop_overlay();
    } else if(base_count > 1 && base_stack[base_count - 1].view == SHELL_VIEW_APP &&
              base_stack[base_count - 1].app_idx < 0) pop_base();
    else if(g_active_app_idx >= 0 && g_apps[g_active_app_idx].desc->on_key) {
        if(!g_apps[g_active_app_idx].desc->on_key(g_active_app_ctx, KEY_BACK, 1)) pop_base();
    } else pop_base();
}

/* Host callbacks exposed to app plugins */
static void host_exit_home(void)     { shell_navigate(SHELL_VIEW_WATCHFACE, true); }
static void host_exit_launcher(void)
{
    if((!smoke_mode || stress_mode) && !executing_action) {
        pending_action = (pending_action_t){ .kind = ACTION_NAVIGATE, .view = SHELL_VIEW_APP };
        return;
    }
    pop_base();
}
static void host_notify(const char *t, const char *b) { push_notification(t, b); }
static bool host_open_app(const char *id) { return shell_launch_app(id); }
static bool host_is_smoke(void) { return smoke_mode && !stress_mode; }
static void host_set_palette(m3_palette_id_t p)
{
    if(g_view == SHELL_VIEW_SHUTDOWN) return;
    if((!smoke_mode || stress_mode) && !executing_action) {
        pending_action = (pending_action_t){ .kind = ACTION_PALETTE, .palette = p };
        return;
    }
    hw_ui_prefs_t prefs; hw_ui_prefs_get(&prefs);
    prefs.theme = p; hw_ui_prefs_save(&prefs);
}

static void process_pending_action(void)
{
    pending_action_t action = pending_action;
    pending_action.kind = ACTION_NONE;
    executing_action = true;
    switch(action.kind) {
    case ACTION_NAVIGATE:
        if(action.view == SHELL_VIEW_APP) pop_base();
        else shell_navigate(action.view, action.animate);
        break;
    case ACTION_APP: (void)shell_launch_app_arg(action.app_id, action.app_arg); break;
    case ACTION_POWER: shell_trigger_power(action.power); break;
    case ACTION_CLEAR: shell_clear_notifications(); break;
    case ACTION_PALETTE: host_set_palette(action.palette); break;
    case ACTION_BACK: {
        lv_obj_t *old = g_view_obj;
        shell_request_back();
        /* Legacy plugin subpages may handle Back in place. Restore that
         * surviving root only after their handler runs. */
        if(old && g_view_obj == old) lv_obj_set_x(old, 0);
        break;
    }
    case ACTION_UNLOCK: finish_pin_unlock(); break;
    case ACTION_PAIR_REPLY: finish_pair_reply(); break;
    case ACTION_NONE: break;
    }
    executing_action = false;
}

/* =========================================================================
 * Bulletproof Wear OS Navigation Swipe Router (Fed on Release by Touch Arb)
 * ========================================================================= */

static lv_obj_t *find_first_scrollable(lv_obj_t *obj)
{
    if(!obj) return NULL;
    if(!lv_obj_check_type(obj, &lv_label_class) &&
       lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLLABLE) &&
       (lv_obj_get_scroll_dir(obj) & LV_DIR_VER)) {
        return obj;
    }
    for(uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
        lv_obj_t *f = find_first_scrollable(lv_obj_get_child(obj, i));
        if(f) return f;
    }
    return NULL;
}

static bool swipe_back_allowed(void)
{
    /* Blocklist: desktop Watch Face/Tiles navigate horizontally; system
     * Quick Settings/Notifications drawers dismiss vertically; Shutdown and
     * PIN lock out back. Everything else allows right-swipe back by default. */
    if(g_view == SHELL_VIEW_WATCHFACE || g_view == SHELL_VIEW_STATUS_TILE ||
       g_view == SHELL_VIEW_QUICK_SETTINGS || g_view == SHELL_VIEW_NOTIFICATIONS ||
       g_view == SHELL_VIEW_SHUTDOWN || g_view == VIEW_PIN)
        return false;
    return overlay_count > 0 || base_count > 1;
}

static void shell_on_swipe(lv_dir_t dir, int32_t down_x, int32_t down_y, int32_t dx, int32_t dy)
{
    (void)down_y;
    hw_touch_activity();
    if(g_view == SHELL_VIEW_SHUTDOWN || pin_locked) return;
    int32_t ady = abs(dy), adx = abs(dx);
    if((g_view == SHELL_VIEW_WATCHFACE || g_view == SHELL_VIEW_STATUS_TILE) && !overlay_count &&
       (dir == LV_DIR_LEFT || dir == LV_DIR_RIGHT)) {
        tile_index = (tile_index + (dir == LV_DIR_LEFT ? 1u : 2u)) % 3u;
        bool was = executing_action; executing_action = true;
        while(base_count > 1) pop_base();
        if(tile_index) shell_navigate(SHELL_VIEW_STATUS_TILE, false);
        animate_page_slide(g_view_obj, dir == LV_DIR_LEFT ? 64 : -64);
        executing_action = was;
        hw_haptic_tap();
    } else if(swipe_back_allowed() && !overlay_count && g_active_app_idx >= 0 &&
              strcmp(g_apps[g_active_app_idx].id, "recorder") == 0 &&
              (dir == LV_DIR_LEFT || dir == LV_DIR_RIGHT)) {
        if(dir == LV_DIR_RIGHT && base_stack[base_count - 1].app_idx < 0) shell_request_back();
        else if(g_apps[g_active_app_idx].desc->on_key) {
            bool handled = g_apps[g_active_app_idx].desc->on_key(g_active_app_ctx,
                           dir == LV_DIR_LEFT ? KEY_LEFT : KEY_RIGHT, 1);
            if(!handled && dir == LV_DIR_RIGHT) shell_request_back();
        }
    } else if(swipe_back_allowed() && dir == LV_DIR_RIGHT && down_x < 44 &&
              dx >= 90 && adx * 10 > ady * 13)
        shell_request_back();
}

typedef enum {
    DRAG_NONE,
    DRAG_BACK,
    DRAG_QUICK_OPEN,
    DRAG_QUICK_CLOSE,
    DRAG_NOTIF_OPEN,
    DRAG_NOTIF_CLOSE,
    DRAG_TILE_LEFT,
    DRAG_TILE_RIGHT,
    DRAG_REC_OPEN,
    DRAG_REC_CLOSE
} drag_kind_t;

static struct {
    drag_kind_t kind;
    lv_obj_t *obj, *under, *adj, *scrim;
    bool under_was_hidden, adj_is_home;
    unsigned next_tile;
    bool settling, commit;
    uint32_t started;
} gesture;

static bool is_recorder_active(void)
{
    return !overlay_count && g_active_app_idx >= 0 &&
           strcmp(g_apps[g_active_app_idx].id, "recorder") == 0;
}

static bool is_recorder_settings_top(void)
{
    return is_recorder_active() && base_count > 1 &&
           base_stack[base_count - 1].app_idx < 0;
}

static int32_t drag_clamp(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void apply_back_progress(int32_t raw_x)
{
    int32_t x = drag_clamp(raw_x, 0, 320);
    if(gesture.obj && lv_obj_is_valid(gesture.obj)) lv_obj_set_x(gesture.obj, x);
    if(gesture.under && lv_obj_is_valid(gesture.under)) {
        int32_t ux = -32 + (32 * x) / 320;
        int32_t us = 246 + (10 * x) / 320;
        lv_obj_set_x(gesture.under, ux);
        lv_obj_set_style_transform_scale_x(gesture.under, us, 0);
        lv_obj_set_style_transform_scale_y(gesture.under, us, 0);
    }
    if(gesture.scrim && lv_obj_is_valid(gesture.scrim)) {
        lv_obj_set_style_bg_opa(gesture.scrim, (lv_opa_t)((LV_OPA_50 * (320 - x)) / 320), 0);
    }
}

static void apply_horiz_pair(int32_t raw_d)
{
    bool to_left = (gesture.kind == DRAG_TILE_LEFT || gesture.kind == DRAG_REC_OPEN);
    int32_t d = to_left ? drag_clamp(raw_d, -320, 0) : drag_clamp(raw_d, 0, 320);
    if(gesture.obj && lv_obj_is_valid(gesture.obj)) lv_obj_set_x(gesture.obj, d);
    if(gesture.adj && lv_obj_is_valid(gesture.adj)) {
        lv_obj_set_x(gesture.adj, to_left ? (320 + d) : (-320 + d));
    }
}

static void cancel_gesture(void)
{
    drag_kind_t kind = gesture.kind;
    lv_obj_t *obj = gesture.obj;
    lv_obj_t *under = gesture.under;
    lv_obj_t *adj = gesture.adj;
    lv_obj_t *scrim = gesture.scrim;
    bool under_was_hidden = gesture.under_was_hidden;
    bool adj_is_home = gesture.adj_is_home;
    memset(&gesture, 0, sizeof(gesture));

    if(obj && lv_obj_is_valid(obj)) reset_page_transform(obj);
    if(under && lv_obj_is_valid(under)) {
        reset_page_transform(under);
        if(under_was_hidden) lv_obj_add_flag(under, LV_OBJ_FLAG_HIDDEN);
    }
    if(adj && lv_obj_is_valid(adj)) {
        if((kind == DRAG_TILE_LEFT || kind == DRAG_TILE_RIGHT) && !adj_is_home) {
            lv_anim_delete(adj, NULL);
            lv_obj_delete(adj);
        } else {
            reset_page_transform(adj);
            if(adj_is_home && base_count > 1) lv_obj_add_flag(adj, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if(scrim && lv_obj_is_valid(scrim)) lv_obj_delete(scrim);
}

static void drag_back_exec(void *obj, int32_t value) { (void)obj; apply_back_progress(value); }
static void drag_pair_exec(void *obj, int32_t value) { (void)obj; apply_horiz_pair(value); }
static void drag_y(void *obj, int32_t value) { lv_obj_set_y(obj, drag_clamp(value, -320, 320)); }

static void drag_complete(lv_anim_t *anim)
{
    (void)anim;
    drag_kind_t kind = gesture.kind;
    bool commit = gesture.commit;
    lv_obj_t *obj = gesture.obj;
    lv_obj_t *under = gesture.under;
    lv_obj_t *adj = gesture.adj;
    bool under_was_hidden = gesture.under_was_hidden;
    bool adj_is_home = gesture.adj_is_home;
    unsigned next_tile = gesture.next_tile;
    if(gesture.scrim && lv_obj_is_valid(gesture.scrim)) lv_obj_delete(gesture.scrim);
    memset(&gesture, 0, sizeof(gesture));

    if(kind == DRAG_BACK) {
        if(commit) {
            if(obj && lv_obj_is_valid(obj)) lv_obj_set_x(obj, 320);
            if(under && lv_obj_is_valid(under)) reset_page_transform(under);
            shell_request_back();
        } else {
            if(obj && lv_obj_is_valid(obj)) reset_page_transform(obj);
            if(under && lv_obj_is_valid(under)) {
                reset_page_transform(under);
                if(under_was_hidden) lv_obj_add_flag(under, LV_OBJ_FLAG_HIDDEN);
            }
        }
    } else if(kind == DRAG_TILE_LEFT || kind == DRAG_TILE_RIGHT) {
        if(commit) {
            tile_index = next_tile;
            if(adj_is_home) {
                while(base_count > 1) destroy_frame(&base_stack[--base_count]);
                if(base_count) {
                    lv_obj_remove_flag(base_stack[0].obj, LV_OBJ_FLAG_HIDDEN);
                    reset_page_transform(base_stack[0].obj);
                }
                sync_view_aliases();
            } else {
                while(base_count > 1) destroy_frame(&base_stack[--base_count]);
                if(base_count) {
                    lv_obj_add_flag(base_stack[0].obj, LV_OBJ_FLAG_HIDDEN);
                    reset_page_transform(base_stack[0].obj);
                }
                if(adj && lv_obj_is_valid(adj) && base_count < BASE_STACK_MAX) {
                    reset_page_transform(adj);
                    base_stack[base_count++] = (view_frame_t){
                        .view = SHELL_VIEW_STATUS_TILE, .obj = adj, .app_idx = -1
                    };
                }
                hw_presenter_set_active(false);
                sync_view_aliases();
            }
            hw_haptic_tap();
        } else {
            if(obj && lv_obj_is_valid(obj)) reset_page_transform(obj);
            if(adj && lv_obj_is_valid(adj)) {
                if(adj_is_home) {
                    reset_page_transform(adj);
                    lv_obj_add_flag(adj, LV_OBJ_FLAG_HIDDEN);
                } else {
                    lv_obj_delete(adj);
                }
            }
        }
    } else if(kind == DRAG_REC_OPEN) {
        if(commit) {
            if(obj && lv_obj_is_valid(obj)) {
                reset_page_transform(obj);
                lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
            }
            if(adj && lv_obj_is_valid(adj)) reset_page_transform(adj);
        } else {
            if(obj && lv_obj_is_valid(obj)) reset_page_transform(obj);
            if(adj && lv_obj_is_valid(adj)) lv_obj_set_x(adj, 320);
            shell_request_back();
        }
    } else if(kind == DRAG_REC_CLOSE) {
        if(commit) {
            if(obj && lv_obj_is_valid(obj)) lv_obj_set_x(obj, 320);
            if(adj && lv_obj_is_valid(adj)) reset_page_transform(adj);
            shell_request_back();
        } else {
            if(obj && lv_obj_is_valid(obj)) reset_page_transform(obj);
            if(adj && lv_obj_is_valid(adj)) {
                reset_page_transform(adj);
                lv_obj_add_flag(adj, LV_OBJ_FLAG_HIDDEN);
            }
        }
    } else if((kind == DRAG_QUICK_OPEN || kind == DRAG_NOTIF_OPEN) ? !commit : commit) {
        pop_overlay();
    }
}

static void drag_settle(int32_t target, bool commit)
{
    gesture.settling = true; gesture.commit = commit;
    lv_anim_t anim; lv_anim_init(&anim);
    lv_anim_set_var(&anim, gesture.obj);
    bool is_back = gesture.kind == DRAG_BACK;
    bool is_pair = (gesture.kind == DRAG_TILE_LEFT || gesture.kind == DRAG_TILE_RIGHT ||
                    gesture.kind == DRAG_REC_OPEN || gesture.kind == DRAG_REC_CLOSE);
    lv_anim_set_exec_cb(&anim, is_back ? drag_back_exec : is_pair ? drag_pair_exec : drag_y);
    int32_t start = (is_back || is_pair) ? lv_obj_get_x(gesture.obj) : lv_obj_get_y(gesture.obj);
    lv_anim_set_values(&anim, start, target);
    lv_anim_set_duration(&anim, is_back ? (commit ? 140 : 160) : is_pair ? 160 : 200);
    lv_anim_set_path_cb(&anim, m3_spring_effects);
    lv_anim_set_completed_cb(&anim, drag_complete);
    lv_anim_start(&anim);
}

static bool shell_on_drag(int32_t sx, int32_t sy, int32_t dx, int32_t dy, bool release)
{
    if(g_view == SHELL_VIEW_SHUTDOWN || g_view == VIEW_PIN || gesture.settling) return gesture.settling;
    if(gesture.kind == DRAG_NONE) {
        int32_t adx = abs(dx), ady = abs(dy);
        if(!overlay_count && g_view == SHELL_VIEW_WATCHFACE && sy < 60 && dy > 12 && ady > adx)
            gesture.kind = DRAG_QUICK_OPEN;
        else if(!overlay_count && g_view == SHELL_VIEW_WATCHFACE && sy > 260 && dy < -12 && ady > adx)
            gesture.kind = DRAG_NOTIF_OPEN;
        else if(g_view == SHELL_VIEW_QUICK_SETTINGS && dy < -12 && ady > adx)
            gesture.kind = DRAG_QUICK_CLOSE;
        else if(g_view == SHELL_VIEW_NOTIFICATIONS && dy > 12 && ady > adx) {
            lv_obj_t *sc = find_first_scrollable(g_view_obj);
            if(sc && lv_obj_get_scroll_y(sc) > 4) return false;
            gesture.kind = DRAG_NOTIF_CLOSE;
        } else if(!overlay_count && (g_view == SHELL_VIEW_WATCHFACE || g_view == SHELL_VIEW_STATUS_TILE) &&
                  adx > 12 && adx * 10 > ady * 13)
            gesture.kind = (dx < 0) ? DRAG_TILE_LEFT : DRAG_TILE_RIGHT;
        else if(is_recorder_settings_top() && dx > 12 && adx * 10 > ady * 13)
            gesture.kind = DRAG_REC_CLOSE;
        else if(is_recorder_active() && !is_recorder_settings_top() && dx < -12 && adx * 10 > ady * 13)
            gesture.kind = DRAG_REC_OPEN;
        else if(swipe_back_allowed() && sx < 44 && dx > 12 && adx * 10 > ady * 13)
            gesture.kind = DRAG_BACK;
        else return false;

        gesture.started = ui_millis();
        if(gesture.kind == DRAG_QUICK_OPEN || gesture.kind == DRAG_NOTIF_OPEN) {
            bool was = executing_action; executing_action = true;
            shell_navigate(gesture.kind == DRAG_QUICK_OPEN ? SHELL_VIEW_QUICK_SETTINGS : SHELL_VIEW_NOTIFICATIONS, false);
            executing_action = was;
            gesture.obj = g_view_obj;
            reset_page_transform(gesture.obj);
        } else if(gesture.kind == DRAG_QUICK_CLOSE || gesture.kind == DRAG_NOTIF_CLOSE) {
            gesture.obj = g_view_obj;
            reset_page_transform(gesture.obj);
        } else if(gesture.kind == DRAG_TILE_LEFT || gesture.kind == DRAG_TILE_RIGHT) {
            gesture.obj = g_view_obj;
            reset_page_transform(gesture.obj);
            gesture.next_tile = (tile_index + (gesture.kind == DRAG_TILE_LEFT ? 1u : 2u)) % 3u;
            hw_snapshot_t snap; hw_snapshot(&snap);
            if(gesture.next_tile == 0 && base_count > 0) {
                gesture.adj = base_stack[0].obj;
                gesture.adj_is_home = true;
                lv_obj_remove_flag(gesture.adj, LV_OBJ_FLAG_HIDDEN);
                shell_update_watchface(gesture.adj, &snap, smoke_mode);
            } else {
                gesture.adj_is_home = false;
                if(gesture.next_tile == 2) gesture.adj = shell_build_shortcuts_tile(g_root);
                else {
                    gesture.adj = shell_build_status_tile(g_root, &g_shell_cb);
                    shell_update_status_tile(gesture.adj, &snap, smoke_mode);
                }
            }
            if(!gesture.adj) { memset(&gesture, 0, sizeof(gesture)); return false; }
            reset_page_transform(gesture.adj);
            lv_obj_move_foreground(gesture.adj);
        } else if(gesture.kind == DRAG_REC_OPEN) {
            lv_obj_t *main_obj = g_view_obj;
            g_suppress_push_anim = true;
            if(g_apps[g_active_app_idx].desc && g_apps[g_active_app_idx].desc->on_key)
                g_apps[g_active_app_idx].desc->on_key(g_active_app_ctx, KEY_LEFT, 1);
            g_suppress_push_anim = false;
            if(!g_view_obj || g_view_obj == main_obj) { memset(&gesture, 0, sizeof(gesture)); return false; }
            gesture.obj = main_obj;
            gesture.adj = g_view_obj;
            lv_obj_remove_flag(gesture.obj, LV_OBJ_FLAG_HIDDEN);
            reset_page_transform(gesture.obj);
            reset_page_transform(gesture.adj);
            lv_obj_move_foreground(gesture.adj);
        } else if(gesture.kind == DRAG_REC_CLOSE) {
            gesture.obj = g_view_obj;
            gesture.adj = base_stack[base_count - 2].obj;
            lv_obj_remove_flag(gesture.adj, LV_OBJ_FLAG_HIDDEN);
            reset_page_transform(gesture.obj);
            reset_page_transform(gesture.adj);
            lv_obj_move_foreground(gesture.obj);
        } else if(gesture.kind == DRAG_BACK) {
            gesture.obj = g_view_obj;
            reset_page_transform(gesture.obj);
            if(!overlay_count && base_count > 1) {
                gesture.under = base_stack[base_count - 2].obj;
                gesture.under_was_hidden = true;
                lv_obj_remove_flag(gesture.under, LV_OBJ_FLAG_HIDDEN);
            } else if(overlay_count > 1) {
                gesture.under = overlay_stack[overlay_count - 2].obj;
                gesture.under_was_hidden = false;
            } else if(overlay_count == 1 && base_count > 0) {
                gesture.under = base_stack[base_count - 1].obj;
                gesture.under_was_hidden = false;
            }
            if(gesture.under && lv_obj_is_valid(gesture.under)) {
                lv_anim_delete(gesture.under, NULL);
                lv_obj_set_style_transform_pivot_x(gesture.under, LV_PCT(50), 0);
                lv_obj_set_style_transform_pivot_y(gesture.under, LV_PCT(50), 0);
            }
            gesture.scrim = m3_create_clean_obj(lv_obj_get_parent(gesture.obj));
            lv_obj_set_size(gesture.scrim, 320, 320);
            lv_obj_set_style_bg_color(gesture.scrim, lv_color_black(), 0);
            lv_obj_set_style_bg_opa(gesture.scrim, LV_OPA_50, 0);
            lv_obj_move_foreground(gesture.obj);
        }
    }

    int32_t distance = 0;
    switch(gesture.kind) {
    case DRAG_BACK:        distance = dx;  apply_back_progress(dx); break;
    case DRAG_TILE_LEFT:   distance = -dx; apply_horiz_pair(dx); break;
    case DRAG_TILE_RIGHT:  distance = dx;  apply_horiz_pair(dx); break;
    case DRAG_REC_OPEN:    distance = -dx; apply_horiz_pair(dx); break;
    case DRAG_REC_CLOSE:   distance = dx;  apply_horiz_pair(dx); break;
    case DRAG_QUICK_OPEN:  distance = dy;  drag_y(gesture.obj, -320 + drag_clamp(dy, 0, 320)); break;
    case DRAG_QUICK_CLOSE: distance = -dy; drag_y(gesture.obj, drag_clamp(dy, -320, 0)); break;
    case DRAG_NOTIF_OPEN:  distance = -dy; drag_y(gesture.obj, 320 + drag_clamp(dy, -320, 0)); break;
    case DRAG_NOTIF_CLOSE: distance = dy;  drag_y(gesture.obj, drag_clamp(dy, 0, 320)); break;
    case DRAG_NONE: break;
    }

    if(release) {
        bool is_pair = (gesture.kind == DRAG_TILE_LEFT || gesture.kind == DRAG_TILE_RIGHT ||
                        gesture.kind == DRAG_REC_OPEN || gesture.kind == DRAG_REC_CLOSE);
        bool commit = distance >= (is_pair ? 72 : 90);
        if(gesture.kind != DRAG_BACK && distance >= (is_pair ? 36 : 40) &&
           ui_millis() - gesture.started < (is_pair ? 180u : 160u))
            commit = true;
        int32_t target = 0;
        if(gesture.kind == DRAG_BACK) target = commit ? 320 : 0;
        else if(gesture.kind == DRAG_TILE_LEFT || gesture.kind == DRAG_REC_OPEN) target = commit ? -320 : 0;
        else if(gesture.kind == DRAG_TILE_RIGHT || gesture.kind == DRAG_REC_CLOSE) target = commit ? 320 : 0;
        else if(gesture.kind == DRAG_QUICK_OPEN) target = commit ? 0 : -320;
        else if(gesture.kind == DRAG_QUICK_CLOSE) target = commit ? -320 : 0;
        else if(gesture.kind == DRAG_NOTIF_OPEN) target = commit ? 0 : 320;
        else if(gesture.kind == DRAG_NOTIF_CLOSE) target = commit ? 320 : 0;
        drag_settle(target, commit);
    }
    return true;
}

/* =========================================================================
 * Physical Button Handler
 * ========================================================================= */

static void shell_on_key(unsigned code, int value)
{
    if(g_view == SHELL_VIEW_SHUTDOWN) return;

    /* POWER sleeps/wakes; holding for 700ms opens the 2x2 Power Menu. */
    if(code == KEY_POWER) {
        if(value == 1) {
            g_power_pressed = true;
            g_power_long_fired = false;
            g_power_down_ms = ui_millis();
            g_power_woke = hw_is_asleep();
            if(g_power_woke) hw_screen_sleep(false);
        } else if(value == 0) {
            if(!g_power_pressed) return;
            bool was_long = g_power_long_fired;
            bool was_wake = g_power_woke;
            g_power_pressed = false;
            g_power_long_fired = false;
            g_power_woke = false;
            if(was_wake) {
                if(ui_millis() - g_power_down_ms < POWER_LONGPRESS_MS)
                    hw_screen_sleep(false);
            } else if(!was_long) hw_screen_sleep(true);
        }
        return;
    }

    if(hw_is_asleep()) return; /* Only physical POWER wakes. */
    if(pin_locked) return;
    if(code == KEY_BACK && value == 1) { shell_request_back(); return; }
    if(g_view == VIEW_PASSKEY) return;

    /* Physical Vol+ / Vol- -> Full-Screen Wear OS 6 Volume HUD */
    if((code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN) && value >= 1) {
        if(g_view != SHELL_VIEW_VOLUME_HUD) {
            shell_navigate(SHELL_VIEW_VOLUME_HUD, true);
        }
        hw_snapshot_t snap;
        hw_snapshot(&snap);
        int delta = (code == KEY_VOLUMEUP) ? 13 : -13;
        int next = snap.volume + delta;
        if(next < 0) next = 0;
        if(next > 100) next = 100;
        hw_volume_set(next);
        hw_haptic_tap();
        snap.volume = next;
        if(g_view == SHELL_VIEW_VOLUME_HUD) shell_update_volume_hud(g_view_obj, &snap);
        g_volume_deadline_ms = ui_millis() + VOLUME_DISMISS_MS;
        return;
    }

    /* Idle STOP is the only Launcher entry route, and STOP again returns Home.
     * Recording STOP belongs to Recorder if it consumes the event. */
    if(code == KEY_MICMUTE && value == 1) {
        hw_snapshot_t snap; hw_snapshot(&snap);
        if(!snap.dsp.recording) {
            bool was = executing_action; executing_action = true;
            bool launcher_open = g_view == SHELL_VIEW_LAUNCHER ||
                                 (base_count > 1 && base_stack[1].view == SHELL_VIEW_LAUNCHER);
            while(overlay_count) pop_overlay();
            while(base_count > 1) pop_base();
            tile_index = 0;
            if(!launcher_open) shell_navigate(SHELL_VIEW_LAUNCHER, true);
            executing_action = was;
            hw_haptic_tap(); return;
        }
    }

    /* Forward to active app plugin (Recorder handles MODE down/up and STOP). */
    if(g_view == SHELL_VIEW_APP && g_active_app_idx >= 0 &&
       g_apps[g_active_app_idx].desc && g_apps[g_active_app_idx].desc->on_key) {
        if(g_apps[g_active_app_idx].desc->on_key(g_active_app_ctx, code, value)) {
            return;
        }
    }

    /* Global STOP (KEY_MICMUTE): stop background recording OR toggle App Launcher when idle */
    if(code == KEY_MICMUTE && value == 1) {
        hw_snapshot_t snap;
        hw_snapshot(&snap);
        if(snap.dsp.recording) {
            hw_rec_stop();
            push_notification_ex("录音已保存", "点击前往录音库播放", M3_ICON_MIC, "library", "");
        }
        return;
    }

    /* Physical REC key (KEY_PLAY / KEY_RECORD) launches Recorder app */
    if((code == KEY_PLAY || code == KEY_RECORD) && value == 1) {
        if(shell_launch_app("recorder")) {
            hw_rec_start();
        }
    }
}

bool shell_pin_submit(const char *pin)
{
    if(!pin_locked || !hw_pin_verify(pin)) return false;
    pending_action = (pending_action_t){ .kind = ACTION_UNLOCK };
    return true;
}
static void finish_pin_unlock(void)
{
    pin_locked = false;
    for(unsigned i = overlay_count; i > 0; i--) {
        if(overlay_stack[i - 1].view == VIEW_PIN) {
            destroy_frame(&overlay_stack[i - 1]);
            memmove(&overlay_stack[i - 1], &overlay_stack[i],
                    (overlay_count - i) * sizeof(overlay_stack[0]));
            overlay_count--; break;
        }
    }
    sync_view_aliases();
}
static void show_pin_lock(void)
{
    if(pin_locked) return;
    pin_locked = true;
    if(overlay_count >= OVERLAY_STACK_MAX) pop_overlay();
    lv_obj_t *obj = shell_build_pin_lock(lv_layer_top(), shell_pin_submit);
    if(obj) {
        overlay_stack[overlay_count++] = (view_frame_t){ .view = VIEW_PIN, .obj = obj, .app_idx = -1 };
        sync_view_aliases();
    }
}
static void reply_passkey(bool accept)
{
    if(!hw_bt_reply_passkey(pair_request.mac, accept)) return;
    snprintf(pair_replied_mac, sizeof(pair_replied_mac), "%s", pair_request.mac);
    snprintf(pair_replied_key, sizeof(pair_replied_key), "%s", pair_request.passkey);
    pending_action = (pending_action_t){ .kind = ACTION_PAIR_REPLY };
}
static void finish_pair_reply(void) { if(g_view == VIEW_PASSKEY) pop_overlay(); }
static void poll_pair_overlay(void)
{
    hw_bt_pair_request_t request; hw_bt_get_pair_request(&request);
    if(!request.pending) {
        pair_replied_mac[0] = pair_replied_key[0] = 0;
        if(g_view == VIEW_PASSKEY) pop_overlay();
        return;
    }
    if(pin_locked || hw_is_asleep() || g_view == SHELL_VIEW_POWER_MENU ||
       g_view == SHELL_VIEW_POWER_ADV || g_view == SHELL_VIEW_SHUTDOWN) return;
    if(g_view == VIEW_PASSKEY && strcmp(request.mac, pair_request.mac) == 0 &&
       strcmp(request.passkey, pair_request.passkey) == 0) return;
    if(strcmp(request.mac, pair_replied_mac) == 0 && strcmp(request.passkey, pair_replied_key) == 0) return;
    if(overlay_count >= OVERLAY_STACK_MAX) return;
    if(g_view == VIEW_PASSKEY) pop_overlay();
    pair_request = request;
    lv_obj_t *obj = shell_build_bt_passkey(lv_layer_top(), &pair_request, reply_passkey);
    if(obj) {
        overlay_stack[overlay_count++] = (view_frame_t){ .view = VIEW_PASSKEY, .obj = obj, .app_idx = -1 };
        sync_view_aliases();
    }
}

static void on_screen_wake(void)
{
    screen_off_tracked = auto_suspend_requested = false;
    g_power_pressed = g_power_long_fired = g_power_woke = false;
    hw_snapshot_t wake_snap; hw_snapshot(&wake_snap);
    hw_ui_prefs_t prefs; hw_ui_prefs_get(&prefs);
    if(hw_pin_is_set() && !(wake_snap.dsp.recording && prefs.never_lock_recording)) show_pin_lock();
    if(g_view == SHELL_VIEW_WATCHFACE && g_view_obj && lv_obj_is_valid(g_view_obj)) {
        hw_snapshot_t snap;
        hw_snapshot(&snap);
        shell_update_watchface(g_view_obj, &snap, smoke_mode && !stress_mode);
        shell_animate_watchface_wake(g_view_obj);
    }
}

static void maybe_auto_suspend(uint32_t now)
{
    if(smoke_mode || stress_mode) return;
    if(!hw_is_asleep()) {
        screen_off_tracked = auto_suspend_requested = false;
        return;
    }
    if(!screen_off_tracked) {
        screen_off_tracked = true;
        screen_off_since_ms = now;
    }
    if(auto_suspend_requested || now - screen_off_since_ms < 15000u ||
       g_view == SHELL_VIEW_SHUTDOWN) return;
    hw_snapshot_t snap; hw_snapshot(&snap);
    if(snap.suspend_busy || snap.usb_online || snap.ac_online || snap.charging ||
       snap.dsp.recording || snap.bt_mic.running || hw_presenter_is_active() ||
       hw_playback_is_active(NULL, 0)) return;
    hw_ota_status_t ota; hw_ota_get_status(&ota);
    if(strcmp(ota.state, "downloading") == 0 || strcmp(ota.state, "verifying") == 0 ||
       strcmp(ota.state, "installing") == 0) return;
    glob_t sessions = {0};
    int rc = glob("/dev/pts/[0-9]*", 0, NULL, &sessions);
    bool active_terminal = rc != GLOB_NOMATCH; /* Also defer on an unreadable PTY set. */
    globfree(&sessions);
    if(active_terminal || access("/run/sogou/inhibit-suspend", F_OK) == 0) return;
    auto_suspend_requested = true;
    hw_power_action(HW_POWER_SUSPEND);
}

static void shell_tick(void)
{
    uint32_t now = ui_millis();
    hw_screen_tick(now); /* Wake hook and eased backlight steps, outside LVGL. */
    maybe_auto_suspend(now);
    if(g_view == SHELL_VIEW_SHUTDOWN) {
        if(!shutdown_requested && now - shutdown_started_ms >= 500u) {
            shutdown_requested = true;
            if(shutdown_cmd == HW_POWER_MINIMAL) hw_enter_minimal_mode();
            else hw_power_action(shutdown_cmd);
        }
        /* A failed fw_setenv/reboot must leave the spinner and expose the HAL
         * error notice, so the user can retry rather than getting stuck. */
        if(!smoke_mode && shutdown_requested && shutdown_cmd == HW_POWER_MINIMAL &&
           !hw_minimal_is_switching()) {
            pop_overlay();
        }
        return;
    }

    /* Power button long-press -> 2x2 Pure Power Menu */
    if(g_power_pressed && !g_power_woke && !g_power_long_fired && (now - g_power_down_ms >= POWER_LONGPRESS_MS)) {
        g_power_long_fired = true;
        hw_haptic_power();
        shell_navigate(SHELL_VIEW_POWER_MENU, true);
    }

    /* Volume HUD auto-dismiss after 2.5s */
    if(g_view == SHELL_VIEW_VOLUME_HUD && g_volume_deadline_ms && (int32_t)(now - g_volume_deadline_ms) >= 0) {
        if(!gesture.kind) { g_volume_deadline_ms = 0; pop_overlay(); }
    }

    /* Active app plugin tick */
    if(g_active_app_idx >= 0 &&
       g_apps[g_active_app_idx].desc && g_apps[g_active_app_idx].desc->on_tick) {
        g_apps[g_active_app_idx].desc->on_tick(g_active_app_ctx, now);
    }

    /* Consume cable/charger changes on the existing UI tick, not the clock refresh cadence. */
    bool periodic = now - g_last_ui_refresh_ms >= 500u;
    bool screen_awake = !hw_is_asleep();
    if(periodic || (!smoke_mode && screen_awake)) {
        hw_snapshot_t snap;
        hw_snapshot(&snap);
        bool power_changed = snap.usb_online != g_usb_online || snap.ac_online != g_ac_online ||
                             snap.charging != g_charging;
        if(periodic || power_changed) {
            observe_usb(&snap);
            g_ac_online = snap.ac_online;
            g_charging = snap.charging;
            if(base_count) shell_update_watchface(base_stack[0].obj, &snap, smoke_mode);
            if(g_view == SHELL_VIEW_STATUS_TILE && tile_index != 2)
                shell_update_status_tile(g_view_obj, &snap, smoke_mode);
            else if(g_view == SHELL_VIEW_QUICK_SETTINGS)
                shell_update_quick_settings(g_view_obj, &snap, smoke_mode);
            if(power_changed && screen_awake && !smoke_mode) lv_refr_now(lv_display_get_default());
        }

        /* Auto-sleep check */
        if(periodic) {
            g_last_ui_refresh_ms = now;
            hw_ui_prefs_t prefs; hw_ui_prefs_get(&prefs);
            if(!smoke_mode && screen_awake &&
               !(snap.dsp.recording && prefs.never_lock_recording) &&
               (now - hw_last_activity_ms() >= (uint32_t)prefs.auto_lock_sec * 1000u)) {
                hw_screen_sleep(true);
            }
        }
    }
    if(now - last_modal_poll >= 200u) { last_modal_poll = now; poll_pair_overlay(); }
}

/* =========================================================================
 * Host Smoke-Test Renderer (All Screens + Subpages)
 * ========================================================================= */

static void memory_flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    int width = lv_area_get_width(area);
    for(int y = area->y1; y <= area->y2; y++) {
        for(int x = area->x1; x <= area->x2; x++) {
            size_t src = ((size_t)(y - area->y1) * (size_t)width + (size_t)(x - area->x1)) * 4u;
            size_t dst = ((size_t)y * SOGOU_SCREEN_W + (size_t)x) * 3u;
            preview_pixels[dst + 0] = pixels[src + 2];
            preview_pixels[dst + 1] = pixels[src + 1];
            preview_pixels[dst + 2] = pixels[src + 0];
        }
    }
    flush_count++;
    lv_display_flush_ready(display);
}

static bool write_ppm(const char *path, lv_display_t *display)
{
    lv_obj_update_layout(lv_screen_active());
    lv_obj_invalidate(lv_screen_active());
    unsigned before = flush_count;
    lv_refr_now(display);
    if(flush_count == before) {
        fprintf(stderr, "ERROR: no frame flushed for %s\n", path);
        return false;
    }
    FILE *f = fopen(path, "wb");
    if(!f) { perror(path); return false; }
    bool ok = fprintf(f, "P6\n%d %d\n255\n", SOGOU_SCREEN_W, SOGOU_SCREEN_H) > 0;
    if(fwrite(preview_pixels, 1, sizeof(preview_pixels), f) != sizeof(preview_pixels)) ok = false;
    if(fclose(f) != 0) ok = false;
    if(ok) printf("Rendered 320x320 preview: %s\n", path);
    return ok;
}

static lv_obj_t *stress_label(lv_obj_t *obj, const char *text);

static bool smoke_click_label(const char *text)
{
    lv_obj_t *obj = stress_label(g_view_obj, text);
    while(obj && !lv_obj_has_flag(obj, LV_OBJ_FLAG_CLICKABLE)) obj = lv_obj_get_parent(obj);
    if(!obj || obj == g_root) {
        fprintf(stderr, "SMOKE: missing clickable label: %s\n", text);
        return false;
    }
    lv_obj_send_event(obj, LV_EVENT_CLICKED, NULL);
    return true;
}

static int run_smoke_suite(lv_display_t *display, const char *preview_dir)
{
    mkdir(preview_dir, 0755);
    char out[512];

    /* Seed interactive notifications for 04_notifications */
    push_notification_ex("USB 模式", "文件传输，点击管理 USB", M3_ICON_USB, "settings", "usb");
    push_notification_ex("电池保护", "充电上限已设为 90% · 平滑充电", M3_ICON_SHIELD, "settings", "battery");
    push_notification_ex("录音已保存", "14:08 录音 (3 标记) · 点击播放", M3_ICON_MIC, "library", "");

    /* 01: Watch Face */
    shell_navigate(SHELL_VIEW_WATCHFACE, false);
    snprintf(out, sizeof(out), "%s/01_watchface.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;

    /* 02: Dynamic Launcher */
    shell_navigate(SHELL_VIEW_LAUNCHER, false);
    snprintf(out, sizeof(out), "%s/02_app_launcher.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    pop_base();

    /* 03: Quick Settings */
    shell_navigate(SHELL_VIEW_QUICK_SETTINGS, false);
    snprintf(out, sizeof(out), "%s/03_quick_settings.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    pop_overlay();

    /* 04: Interactive Notifications */
    shell_navigate(SHELL_VIEW_NOTIFICATIONS, false);
    snprintf(out, sizeof(out), "%s/04_notifications.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    pop_overlay();

    /* 05: Status Tile */
    shell_navigate(SHELL_VIEW_STATUS_TILE, false);
    snprintf(out, sizeof(out), "%s/05_status_tile.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    pop_base();

    /* 06: Pixel Recorder x M3 + Recorder Settings (96k|48k|16k + dual-save) */
    if(!shell_launch_app("recorder")) {
        fprintf(stderr, "ERROR: failed to load recorder plugin\n");
        return 1;
    }
    snprintf(out, sizeof(out), "%s/06_recorder_status.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    if(g_active_app_idx >= 0 && g_apps[g_active_app_idx].desc && g_apps[g_active_app_idx].desc->on_key) {
        g_apps[g_active_app_idx].desc->on_key(g_active_app_ctx, KEY_LEFT, 1);
    }
    snprintf(out, sizeof(out), "%s/recorder_settings.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;

    /* Open the same deep links that live notifications and shell actions use. */
    static const struct { const char *route, *name; } settings_previews[] = {
        { "", "settings_main" }, { "usb", "settings_usb" },
        { "battery", "settings_battery" }, { "ota", "settings_ota" },
        { "about", "settings_about" }, { "network", "13_settings_network" }
    };
    for(size_t i = 0; i < sizeof(settings_previews) / sizeof(settings_previews[0]); i++) {
        if(!shell_launch_app_arg("settings", settings_previews[i].route)) return 1;
        snprintf(out, sizeof(out), "%s/%s.ppm", preview_dir, settings_previews[i].name);
        if(!write_ppm(out, display)) return 1;
    }

    /* Official Android 16 / Wear OS 6 WLAN previews: Main, Detail, Mini QWERTY Keyboard */
    snprintf(out, sizeof(out), "%s/wlan_main.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    if(!smoke_click_label("Studio-5G")) return 1;
    snprintf(out, sizeof(out), "%s/wlan_detail.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    pop_base();
    if(!smoke_click_label("Pixel-Hotspot")) return 1;
    snprintf(out, sizeof(out), "%s/wlan_keyboard.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    while(base_count > 1) pop_base();

    /* 09: Pure Symmetric 2x2 Power Menu */
    shell_navigate(SHELL_VIEW_POWER_MENU, false);
    snprintf(out, sizeof(out), "%s/09_power_menu.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    pop_overlay();

    /* 10: Full-Screen Wear OS 6 Volume HUD */
    shell_navigate(SHELL_VIEW_VOLUME_HUD, false);
    snprintf(out, sizeof(out), "%s/10_volume_hud.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    pop_overlay();

    /* 11: Library App Plugin */
    if(!shell_launch_app("library")) return 1;
    snprintf(out, sizeof(out), "%s/library.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;

    /* 12: BT + USB Mic App Plugin */
    if(!shell_launch_app("bt-mic")) return 1;
    snprintf(out, sizeof(out), "%s/pc_audio.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    while(base_count > 1) pop_base();

    show_pin_lock();
    if(g_view != VIEW_PIN) return 1;
    snprintf(out, sizeof(out), "%s/pin_lock.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    finish_pin_unlock();

    hw_bt_pair_request_t preview_request = {
        .pending = true, .mac = "01:23:45:67:89:AB", .name = "Pixel Watch", .passkey = "123456"
    };
    hw_bt_set_test_pair_request(&preview_request);
    poll_pair_overlay();
    if(g_view != VIEW_PASSKEY) return 1;
    snprintf(out, sizeof(out), "%s/bt_passkey.ppm", preview_dir);
    if(!write_ppm(out, display)) return 1;
    hw_bt_set_test_pair_request(NULL);
    poll_pair_overlay();

    printf("Smoke test passed: loaded %d app plugins and rendered 22 Wear OS 6 M3 Expressive screens.\n", g_app_count);
    return 0;
}

/* =========================================================================
 * Pointer-Driven Stress & Anti-Mistouch Regression Harness (ASan + UBSan)
 * Routes EVERY pointer sample through hw_touch_arb_feed()!
 * ========================================================================= */

static lv_indev_data_t stress_pointer;
static unsigned stress_clicks, stress_swipes, stress_antimistouch_swipes;
static unsigned stress_wakes;
static void stress_wake_cb(void) { stress_wakes++; }
static uint32_t stress_clock(void) { return stress_ms; }

static void stress_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    *data = stress_pointer;
    if(hw_screen_filter_touch(data->point.x, data->point.y,
                              data->state == LV_INDEV_STATE_PRESSED, stress_ms))
        data->state = LV_INDEV_STATE_RELEASED;
    hw_touch_arb_feed(indev, data);
}

static void stress_frames(unsigned count)
{
    for(unsigned i = 0; i < count; i++) {
        stress_ms += 17;
        lv_timer_handler();
        process_pending_action();
        shell_tick();
    }
}

static void stress_sample(lv_indev_t *indev, int x, int y, bool down)
{
    stress_pointer.point = (lv_point_t){ x, y };
    stress_pointer.state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    lv_indev_read(indev);
    lv_timer_pause(lv_indev_get_read_timer(indev));
    stress_frames(1);
}

static void stress_clicked_cb(lv_event_t *e)
{
    (void)e;
    stress_clicks++;
}

static bool stress_click_obj(lv_indev_t *indev, lv_obj_t *obj)
{
    if(!obj) return false;
    lv_obj_scroll_to_view_recursive(obj, LV_ANIM_OFF);
    lv_obj_update_layout(g_root);
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    int x = (a.x1 + a.x2) / 2, y = (a.y1 + a.y2) / 2;
    if(x < 0 || x >= 320 || y < 0 || y >= 320) {
        fprintf(stderr, "STRESS: control outside screen: [%d,%d]-[%d,%d]\n",
                (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2);
        return false;
    }
    lv_obj_add_event_cb(obj, stress_clicked_cb, LV_EVENT_CLICKED, NULL);
    unsigned before = stress_clicks;
    stress_sample(indev, x, y, true);
    stress_sample(indev, x, y, false);
    stress_frames(2);
    /* A synchronous page rebuild can delete the clicked button before our
     * trailing LV_EVENT_CLICKED observer runs (e.g. Change PIN). */
    if(stress_clicks == before && !lv_obj_is_valid(obj)) stress_clicks++;
    return stress_clicks > before;
}

static lv_obj_t *stress_label(lv_obj_t *obj, const char *text)
{
    if(!obj) return NULL;
    if(lv_obj_check_type(obj, &lv_label_class) && strcmp(lv_label_get_text(obj), text) == 0) return obj;
    for(uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
        lv_obj_t *found = stress_label(lv_obj_get_child(obj, i), text);
        if(found) return found;
    }
    return NULL;
}

static unsigned stress_label_count(lv_obj_t *obj, const char *text)
{
    if(!obj) return 0;
    unsigned count = (lv_obj_check_type(obj, &lv_label_class) && strcmp(lv_label_get_text(obj), text) == 0) ? 1u : 0u;
    for(uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
        count += stress_label_count(lv_obj_get_child(obj, i), text);
    }
    return count;
}

static bool stress_click_label(lv_indev_t *indev, const char *text)
{
    lv_obj_t *obj = stress_label(g_view_obj, text);
    while(obj && !lv_obj_has_flag(obj, LV_OBJ_FLAG_CLICKABLE)) obj = lv_obj_get_parent(obj);
    bool ok = obj && obj != g_root && stress_click_obj(indev, obj);
    if(!ok) fprintf(stderr, "STRESS: unclickable/missing control: %s\n", text);
    return ok;
}

static void stress_drag_line(lv_indev_t *indev, int x0, int y0, int x1, int y1, int steps)
{
    stress_sample(indev, x0, y0, true);
    for(int i = 1; i <= steps; i++) {
        int x = x0 + ((x1 - x0) * i) / steps;
        int y = y0 + ((y1 - y0) * i) / steps;
        stress_sample(indev, x, y, true);
    }
    stress_sample(indev, x1, y1, false);
    stress_frames(24);
}

static bool stress_swipe(lv_indev_t *indev, lv_dir_t dir, shell_view_t expected)
{
    int x0 = 160, y0 = 160, x1 = 160, y1 = 160;
    if(dir == LV_DIR_RIGHT)  { x0 = 20;  y0 = 160; x1 = 220; y1 = 160; }
    if(dir == LV_DIR_LEFT)   { x0 = 290; y0 = 160; x1 = 60;  y1 = 160; }
    if(dir == LV_DIR_BOTTOM) { x0 = 160; y0 = 20;  x1 = 160; y1 = 220; }
    if(dir == LV_DIR_TOP)    { x0 = 160; y0 = 290; x1 = 160; y1 = 40;  }
    stress_drag_line(indev, x0, y0, x1, y1, 8);
    stress_swipes++;
    if(g_view != expected) {
        fprintf(stderr, "STRESS: swipe %d reached view %d, expected %d\n", dir, g_view, expected);
        return false;
    }
    return true;
}

static void stress_nav(shell_view_t view)
{
    bool was = executing_action; executing_action = true;
    while(overlay_count) pop_overlay();
    if(view == SHELL_VIEW_WATCHFACE || view == SHELL_VIEW_LAUNCHER || view == SHELL_VIEW_STATUS_TILE) {
        while(base_count > 1) pop_base();
        tile_index = view == SHELL_VIEW_STATUS_TILE ? 1 : 0;
    }
    shell_navigate(view, false);
    executing_action = was;
    process_pending_action();
    stress_frames(24);
}

static bool stress_app(const char *id)
{
    if(!shell_launch_app(id)) return false;
    process_pending_action();
    stress_frames(24);
    return g_view == SHELL_VIEW_APP && g_active_app_ctx;
}

static lv_obj_t *stress_control(lv_obj_t *obj, unsigned *index)
{
    bool control = lv_obj_get_event_count(obj) > 0 && !lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    if(control && lv_obj_has_flag(obj, LV_OBJ_FLAG_CLICKABLE)) {
        if((*index)-- == 0) return obj;
    }
    for(uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
        lv_obj_t *found = stress_control(lv_obj_get_child(obj, i), index);
        if(found) return found;
    }
    return NULL;
}

static int run_stress_suite(lv_display_t *display)
{
    lv_tick_set_cb(stress_clock);
    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(indev, display);
    lv_indev_set_read_cb(indev, stress_read);
    lv_indev_set_mode(indev, LV_INDEV_MODE_EVENT);
    lv_indev_set_scroll_limit(indev, 10);
#define REQUIRE(test) do { if(!(test)) { fprintf(stderr, "STRESS failed at line %d: %s\n", __LINE__, #test); return 1; } } while(0)

    /* Screen-off touch is ignored completely, including double taps. Only
     * physical POWER wakes, without passing touch through to LVGL. */
    stress_nav(SHELL_VIEW_WATCHFACE);
    hw_screen_set_wake_cb(stress_wake_cb);
    unsigned haptics = hw_test_haptic_count(), clicks = stress_clicks;
    REQUIRE(hw_screen_sleep(true));
    stress_sample(indev, 160, 160, true);
    stress_sample(indev, 160, 160, false);
    REQUIRE(hw_is_asleep());
    stress_frames(24);
    stress_sample(indev, 160, 160, true);
    stress_sample(indev, 160, 160, false);
    REQUIRE(hw_is_asleep()); /* >380ms since first tap */
    stress_drag_line(indev, 160, 160, 240, 160, 8);
    REQUIRE(hw_is_asleep());
    REQUIRE(g_view == SHELL_VIEW_WATCHFACE);
    shell_on_key(KEY_VOLUMEUP, 1);
    REQUIRE(hw_is_asleep());
    shell_on_key(KEY_POWER, 1);
    REQUIRE(!hw_is_asleep()); /* The FIRST press wakes, no release prerequisite. */
    stress_frames(42);
    shell_on_key(KEY_POWER, 0);
    REQUIRE(!hw_is_asleep());
    REQUIRE(g_view == SHELL_VIEW_WATCHFACE);
    REQUIRE(hw_test_haptic_count() == haptics);
    REQUIRE(hw_screen_sleep(true));

    /* Former 64px/380ms double-tap boundary must also remain asleep. */
    uint32_t t = stress_ms;
    hw_screen_filter_touch(100, 100, true, t);
    hw_screen_filter_touch(100, 100, false, t + 20);
    hw_screen_filter_touch(165, 100, true, t + 100);
    hw_screen_filter_touch(165, 100, false, t + 120);
    REQUIRE(hw_is_asleep());
    hw_screen_filter_touch(165, 100, true, t + 500);
    hw_screen_filter_touch(165, 100, false, t + 880);
    REQUIRE(hw_is_asleep()); /* Hold is not a second completed fast tap. */
    hw_screen_filter_touch(100, 100, true, t + 1000);
    hw_screen_filter_touch(100, 100, false, t + 1020);
    hw_screen_filter_touch(164, 100, true, t + 1340);
    REQUIRE(hw_is_asleep());
    hw_screen_filter_touch(164, 100, false, t + 1380);
    REQUIRE(hw_is_asleep());
    REQUIRE(stress_wakes == 1);
    shell_on_key(KEY_POWER, 1);
    shell_on_key(KEY_POWER, 0);
    REQUIRE(!hw_is_asleep());
    REQUIRE(hw_screen_test_backlight() == 0);
    hw_screen_tick(stress_ms);
    REQUIRE(stress_wakes == 2);
    int last_level = 0, ramp_changes = 0;
    for(unsigned step = 1; step <= 10; step++) {
        hw_screen_tick(stress_ms + step * 20u);
        int level = hw_screen_test_backlight();
        REQUIRE(level > last_level);
        ramp_changes++;
        last_level = level;
    }
    hw_snapshot_t wake_snap;
    hw_snapshot(&wake_snap);
    REQUIRE(last_level == (wake_snap.brightness * 255 + 99) / 100);
    REQUIRE(ramp_changes == 10);
    REQUIRE(hw_test_haptic_count() == haptics);
    REQUIRE(stress_clicks == clicks);
    REQUIRE(hw_screen_sleep(true));
    shell_on_key(KEY_POWER, 1);
    shell_on_key(KEY_POWER, 0);
    REQUIRE(!hw_is_asleep());
    stress_frames(14);
    REQUIRE(stress_wakes == 3);
    REQUIRE(hw_test_haptic_count() == haptics);
    hw_screen_set_wake_cb(on_screen_wake);
    printf("WAKE PASS: all screen-off touch including double-tap ignored; "
            "ONLY FIRST POWER press wakes; 0 wake haptics; "
            "10 monotonic eased backlight steps in 200ms; UI-thread hook three times.\n");

    /* Inspect the DURING-drag coordinates, not just release-only routing. */
    stress_nav(SHELL_VIEW_WATCHFACE);
    lv_obj_t *home_root = g_view_obj;
    stress_sample(indev, 160, 14, true);
    stress_sample(indev, 160, 174, true);
    REQUIRE(g_view == SHELL_VIEW_QUICK_SETTINGS && overlay_count == 1);
    REQUIRE(lv_obj_get_y(g_view_obj) == -160);
    REQUIRE(base_stack[0].obj == home_root && lv_obj_is_valid(home_root));
    stress_sample(indev, 160, 174, false); stress_frames(24);
    REQUIRE(lv_obj_get_y(g_view_obj) == 0);
    lv_obj_t *quick_root = g_view_obj;
    stress_sample(indev, 20, 160, true);
    stress_sample(indev, 180, 160, true);
    REQUIRE(gesture.kind == DRAG_NONE && lv_obj_get_x(quick_root) == 0);
    stress_sample(indev, 180, 160, false); stress_frames(24);
    REQUIRE(g_view == SHELL_VIEW_QUICK_SETTINGS && g_view_obj == quick_root && overlay_count == 1);
    shell_on_swipe(LV_DIR_RIGHT, 20, 160, 160, 0); process_pending_action();
    REQUIRE(g_view == SHELL_VIEW_QUICK_SETTINGS && g_view_obj == quick_root && overlay_count == 1);
    stress_sample(indev, 160, 180, true);
    stress_sample(indev, 160, 20, true);
    REQUIRE(lv_obj_get_y(g_view_obj) == -160);
    stress_sample(indev, 160, 20, false); stress_frames(24);
    REQUIRE(g_view_obj == home_root && overlay_count == 0);

    stress_sample(indev, 160, 14, true);
    stress_sample(indev, 160, 46, true);
    REQUIRE(lv_obj_get_y(g_view_obj) == -288);
    stress_sample(indev, 160, 46, false); stress_frames(24);
    REQUIRE(g_view_obj == home_root); /* Short pull springs closed. */

    stress_sample(indev, 160, 306, true);
    stress_sample(indev, 160, 146, true);
    REQUIRE(g_view == SHELL_VIEW_NOTIFICATIONS && lv_obj_get_y(g_view_obj) == 160);
    stress_sample(indev, 160, 146, false); stress_frames(24);
    REQUIRE(lv_obj_get_y(g_view_obj) == 0);
    lv_obj_t *notif_root = g_view_obj;
    stress_sample(indev, 20, 160, true);
    stress_sample(indev, 180, 160, true);
    REQUIRE(gesture.kind == DRAG_NONE && lv_obj_get_x(notif_root) == 0);
    stress_sample(indev, 180, 160, false); stress_frames(24);
    REQUIRE(g_view == SHELL_VIEW_NOTIFICATIONS && g_view_obj == notif_root && overlay_count == 1);
    shell_on_swipe(LV_DIR_RIGHT, 20, 160, 160, 0); process_pending_action();
    REQUIRE(g_view == SHELL_VIEW_NOTIFICATIONS && g_view_obj == notif_root && overlay_count == 1);
    stress_sample(indev, 160, 30, true);
    stress_sample(indev, 160, 190, true);
    REQUIRE(lv_obj_get_y(g_view_obj) == 160);
    stress_sample(indev, 160, 190, false); stress_frames(24);
    REQUIRE(g_view_obj == home_root && overlay_count == 0);

    stress_nav(SHELL_VIEW_LAUNCHER);
    lv_obj_t *launcher_root = g_view_obj;
    stress_sample(indev, 20, 140, true);
    stress_sample(indev, 70, 140, true);
    REQUIRE(lv_obj_get_x(g_view_obj) == 50 && base_count == 2);
    REQUIRE(!lv_obj_has_flag(home_root, LV_OBJ_FLAG_HIDDEN));
    REQUIRE(lv_obj_get_x(home_root) == -32 + (32 * 50) / 320);
    stress_sample(indev, 70, 140, false); stress_frames(24);
    REQUIRE(g_view_obj == launcher_root && lv_obj_get_x(g_view_obj) == 0);
    REQUIRE(lv_obj_has_flag(home_root, LV_OBJ_FLAG_HIDDEN));
    stress_sample(indev, 20, 140, true);
    stress_sample(indev, 180, 140, true);
    REQUIRE(lv_obj_get_x(g_view_obj) == 160);
    REQUIRE(lv_obj_get_x(home_root) == -16);
    REQUIRE(lv_obj_get_style_transform_scale_x(home_root, 0) == 251);
    stress_sample(indev, 180, 140, false); stress_frames(24);
    REQUIRE(g_view_obj == home_root && base_count == 1);
    REQUIRE(lv_obj_get_x(home_root) == 0 && lv_obj_get_style_transform_scale_x(home_root, 0) == 256);

    /* 1:1 finger-tracking horizontal swipe on Watch Face <-> Status Tile */
    stress_sample(indev, 280, 160, true);
    stress_sample(indev, 160, 160, true);
    REQUIRE(gesture.kind == DRAG_TILE_LEFT && lv_obj_get_x(home_root) == -120);
    REQUIRE(gesture.adj && lv_obj_get_x(gesture.adj) == 200);
    stress_sample(indev, 160, 160, false); stress_frames(24);
    REQUIRE(g_view == SHELL_VIEW_STATUS_TILE && tile_index == 1 && lv_obj_get_x(g_view_obj) == 0);
    stress_sample(indev, 40, 160, true);
    stress_sample(indev, 180, 160, true);
    REQUIRE(gesture.kind == DRAG_TILE_RIGHT && lv_obj_get_x(g_view_obj) == 140);
    REQUIRE(lv_obj_get_x(home_root) == -180);
    stress_sample(indev, 180, 160, false); stress_frames(24);
    REQUIRE(g_view_obj == home_root && tile_index == 0 && lv_obj_get_x(home_root) == 0);
    printf("DRAG PASS: live half-open QS -160px and Notifications +160px; "
           "QS/Notifications right-swipe blocked (drag + release router), vertical reverse dismiss; "
           "32px shade cancel; app-only predictive back parallax -32->0 & 246->256; "
           "1:1 horizontal Watch Face <-> Status Tile; retained Home.\n");

    /* Volume is a separate Z-layer; returning must preserve the real page,
     * its app context, its controls and its scroll position. */
    stress_nav(SHELL_VIEW_LAUNCHER);
    REQUIRE(stress_app("settings"));
    lv_obj_t *settings_root = g_view_obj;
    REQUIRE(stress_click_label(indev, "已连接的设备"));
    lv_obj_t *connected_page = g_view_obj;
    REQUIRE(stress_click_label(indev, "USB"));
    lv_obj_t *settings_page = g_view_obj;
    void *settings_ctx = g_active_app_ctx;
    unsigned settings_depth = base_count;
    lv_obj_t *settings_control = stress_label(settings_page, "USB 调试 (ADB)");
    lv_obj_t *settings_list = find_first_scrollable(settings_page);
    int32_t settings_scroll = settings_list ? lv_obj_get_scroll_y(settings_list) : 0;
    shell_on_key(KEY_VOLUMEUP, 1); process_pending_action(); stress_frames(4);
    REQUIRE(g_view == SHELL_VIEW_VOLUME_HUD && overlay_count == 1);
    REQUIRE(base_count == settings_depth && g_active_app_ctx == settings_ctx);
    REQUIRE(lv_obj_is_valid(settings_page) && lv_obj_is_valid(settings_control));
    REQUIRE(lv_obj_get_parent(g_view_obj) == lv_layer_top());
    shell_on_key(KEY_BACK, 1); process_pending_action(); stress_frames(4);
    REQUIRE(g_view_obj == settings_page && g_active_app_ctx == settings_ctx && overlay_count == 0);
    REQUIRE(!settings_list || lv_obj_get_scroll_y(settings_list) == settings_scroll);
    shell_on_key(KEY_VOLUMEDOWN, 1); process_pending_action(); stress_frames(160);
    REQUIRE(g_view_obj == settings_page && g_active_app_ctx == settings_ctx && overlay_count == 0);
    stress_sample(indev, 20, 140, true);
    stress_sample(indev, 70, 140, true);
    REQUIRE(lv_obj_get_x(settings_page) == 50 && base_count == settings_depth);
    stress_sample(indev, 70, 140, false); stress_frames(24);
    REQUIRE(g_view_obj == settings_page && lv_obj_get_x(settings_page) == 0);
    REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_APP));
    REQUIRE(g_view_obj == connected_page && base_count == settings_depth - 1);
    REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_APP));
    REQUIRE(g_view_obj == settings_root && base_count == settings_depth - 2);
    for(unsigned back = 0; back < BASE_STACK_MAX && base_count > 1; back++) {
        shell_on_key(KEY_BACK, 1); process_pending_action(); stress_frames(2);
    }
    REQUIRE(base_count == 1 && g_view_obj == home_root);

    /* PIN storage/validation and the wake gate are functional without writing
     * host /var or /run. The designer supplies the actual keypad builder. */
    hw_ui_prefs_t original_prefs; hw_ui_prefs_get(&original_prefs);
    REQUIRE(original_prefs.sound_mode == HW_SOUND_RING);
    REQUIRE(!hw_pin_set("123") && !hw_pin_set("1234567") && !hw_pin_set("12x4"));
    REQUIRE(hw_pin_set("1234") && hw_pin_verify("1234") && !hw_pin_verify("1235"));
    hw_rec_start();
    REQUIRE(hw_screen_sleep(true)); shell_on_key(KEY_POWER, 1); shell_on_key(KEY_POWER, 0);
    stress_frames(14);
    REQUIRE(!shell_pin_is_locked()); /* Recording exemption, default on. */
    hw_rec_stop();
    REQUIRE(hw_screen_sleep(true)); shell_on_key(KEY_POWER, 1); shell_on_key(KEY_POWER, 0);
    stress_frames(14);
    REQUIRE(shell_pin_is_locked());
    shell_on_key(KEY_BACK, 1); process_pending_action();
    REQUIRE(shell_pin_is_locked());
    REQUIRE(g_view == VIEW_PIN && overlay_count == 1);
    for(unsigned digit = 0; digit < 4; digit++) REQUIRE(stress_click_label(indev, "0"));
    REQUIRE(stress_click_label(indev, M3_ICON_CHECK));
    REQUIRE(shell_pin_is_locked());
    stress_frames(30);
    REQUIRE(stress_click_label(indev, "1"));
    REQUIRE(stress_click_label(indev, "0"));
    REQUIRE(stress_click_label(indev, M3_ICON_BACKSPACE));
    REQUIRE(stress_click_label(indev, "2"));
    REQUIRE(stress_click_label(indev, "3"));
    REQUIRE(stress_click_label(indev, "4"));
    REQUIRE(stress_click_label(indev, M3_ICON_CHECK));
    REQUIRE(!shell_pin_is_locked() && g_view_obj == home_root);
    REQUIRE(hw_pin_set("123456") && hw_pin_verify("123456"));
    REQUIRE(hw_pin_set("") && !hw_pin_is_set());
    REQUIRE(hw_ui_prefs_save(&original_prefs));
    printf("PIN PASS: 4/6 digits accepted, bad-length/non-digit rejected; "
           "first-Power wake locks, wrong PIN/Back stay locked, correct PIN restores exact Home.\n");

    hw_usb_config_t original_usb, usb_check; hw_usb_get_config(&original_usb);
    const char *functions[] = { "charge", "mtp", "audio" };
    hw_usb_set_test_online(false);
    for(unsigned function = 0; function < 3; function++) {
        hw_usb_set_function(functions[function]);
        hw_usb_set_adb(true); hw_usb_get_config(&usb_check);
        REQUIRE(strcmp(usb_check.function, functions[function]) == 0 && usb_check.adb);
        hw_usb_set_adb(false); hw_usb_get_config(&usb_check);
        REQUIRE(strcmp(usb_check.function, functions[function]) == 0 && !usb_check.adb);
    }
    hw_usb_set_function("hid"); hw_usb_get_config(&usb_check);
    REQUIRE(strcmp(usb_check.function, "audio") == 0); /* Invalid fourth function rejected. */
    hw_usb_set_function(original_usb.function); hw_usb_set_adb(original_usb.adb);
    hw_bt_pair_request_t fixture = { .pending = true, .mac = "01:23:45:67:89:AB",
                                    .name = "Pixel Watch", .passkey = "123456" };
    hw_bt_set_test_pair_request(&fixture);
    poll_pair_overlay();
    REQUIRE(g_view == VIEW_PASSKEY && overlay_count == 1);
    stress_frames(2);
    REQUIRE(stress_label(g_view_obj, "Pixel Watch") != NULL);
    REQUIRE(stress_label(g_view_obj, "123 456") != NULL);
    REQUIRE(stress_click_label(indev, "配对"));
    REQUIRE(g_view_obj == home_root && overlay_count == 0);
    fixture.passkey[5] = '7'; hw_bt_set_test_pair_request(&fixture);
    poll_pair_overlay(); REQUIRE(g_view == VIEW_PASSKEY);
    REQUIRE(stress_click_label(indev, "取消"));
    REQUIRE(g_view_obj == home_root && overlay_count == 0);
    hw_bt_get_pair_request(&fixture); REQUIRE(!fixture.pending);
    hw_bt_set_test_pair_request(NULL); poll_pair_overlay();
    printf("SERVICES PASS: unplugged USB charge/mtp/audio + independent ADB; "
           "invalid HID rejected; six-digit Passkey overlay accept/cancel retains Home.\n");

    /* =====================================================================
     * TEST 1: 50+ Anti-Mistouch Swipe Tests ending/starting directly on buttons
     * ===================================================================== */
    hw_bt_set_enabled(false);
    hw_wifi_set_enabled(true);

    /* 1a. 20x Watch Face -> Swipe Down landing DIRECTLY on Quick Settings Bluetooth tile (160, 81) */
    for(int i = 0; i < 20; i++) {
        stress_nav(SHELL_VIEW_WATCHFACE);
        hw_snapshot_t before; hw_snapshot(&before);
        stress_drag_line(indev, 160, 14, 160, 81, 8);
        stress_antimistouch_swipes++;
        REQUIRE(g_view == SHELL_VIEW_QUICK_SETTINGS);
        hw_snapshot_t after; hw_snapshot(&after);
        REQUIRE(after.bt_enabled == before.bt_enabled);
        REQUIRE(after.wifi_enabled == before.wifi_enabled);
    }

    /* 1b. 10x Quick Settings -> Swipe Up starting DIRECTLY on Bluetooth tile (160, 81) */
    for(int i = 0; i < 10; i++) {
        stress_nav(SHELL_VIEW_QUICK_SETTINGS);
        hw_snapshot_t before; hw_snapshot(&before);
        stress_drag_line(indev, 160, 81, 160, 12, 8);
        stress_antimistouch_swipes++;
        REQUIRE(g_view == SHELL_VIEW_WATCHFACE);
        hw_snapshot_t after; hw_snapshot(&after);
        REQUIRE(after.bt_enabled == before.bt_enabled);
    }

    /* 1c. 10x Launcher -> interactive edge Back, zero app-row clicks. */
    for(int i = 0; i < 10; i++) {
        stress_nav(SHELL_VIEW_LAUNCHER);
        stress_drag_line(indev, 20, 140, 220, 140, 8);
        stress_antimistouch_swipes++;
        REQUIRE(g_view == SHELL_VIEW_WATCHFACE); /* ZERO accidental app launches! */
    }

    /* 1d. 10x Settings Root -> Left-Edge Swipe Right starting over a Settings card (20, 120) -> (220, 120) */
    for(int i = 0; i < 10; i++) {
        stress_nav(SHELL_VIEW_LAUNCHER);
        REQUIRE(stress_app("settings"));
        stress_drag_line(indev, 20, 120, 220, 120, 8);
        stress_antimistouch_swipes++;
        REQUIRE(g_view == SHELL_VIEW_LAUNCHER); /* ZERO accidental clicks into Settings subpage! */
    }

    /* =====================================================================
     * TEST 2: App Launcher Smooth Vertical Scroll (changes scroll_y, ZERO clicks!)
     * ===================================================================== */
    stress_nav(SHELL_VIEW_LAUNCHER);
    lv_obj_t *launcher_list = find_first_scrollable(g_view_obj);
    REQUIRE(launcher_list != NULL);
    lv_obj_update_layout(g_root);
    int32_t sy_before = lv_obj_get_scroll_y(launcher_list);
    stress_drag_line(indev, 160, 240, 160, 100, 10);
    REQUIRE(g_view == SHELL_VIEW_LAUNCHER); /* ZERO app row clicked! */
    int32_t sy_after = lv_obj_get_scroll_y(launcher_list);
    REQUIRE(sy_after > sy_before);

    /* =====================================================================
     * TEST 3: Recorder Physical Keys (MARK short vs long press, STOP) & Live DOA
     * ===================================================================== */
    hw_rec_stop();
    REQUIRE(stress_app("recorder"));
    lv_obj_t *rec_main_obj = g_view_obj;
    hw_snapshot_t standby;
    hw_snapshot(&standby);
    REQUIRE(!standby.dsp.recording && stress_label(g_view_obj, "待命 · 按录音键开始"));
    REQUIRE(stress_label(g_view_obj, "00:00:00"));
    /* 1:1 finger-tracking horizontal swipe Recorder Main -> Recorder Settings */
    stress_sample(indev, 280, 160, true);
    stress_sample(indev, 160, 160, true);
    REQUIRE(gesture.kind == DRAG_REC_OPEN && lv_obj_get_x(rec_main_obj) == -120);
    REQUIRE(gesture.adj && lv_obj_get_x(gesture.adj) == 200);
    stress_sample(indev, 160, 160, false);
    stress_frames(24);
    REQUIRE(stress_label(g_view_obj, "录音设置"));
    hw_rec_config_t config;
    hw_rec_config_get(&config);
    REQUIRE(config.sample_rate == 96000 && !config.dual_save);
    REQUIRE(stress_label(g_view_obj, "仅保存降噪成品 WAV") != NULL);
    REQUIRE(stress_click_label(indev, "同时保存原始8麦"));
    REQUIRE(stress_label(g_view_obj, "额外存一份 8 通道无损原声") != NULL);
    hw_rec_config_get(&config);
    REQUIRE(config.sample_rate == 96000 && config.dual_save);
    REQUIRE(stress_click_label(indev, "16k"));
    hw_rec_config_get(&config);
    REQUIRE(config.sample_rate == 16000);
    REQUIRE(stress_click_label(indev, "48k"));
    hw_rec_config_get(&config);
    REQUIRE(config.sample_rate == 48000);
    REQUIRE(stress_click_label(indev, "96k"));
    hw_rec_config_get(&config);
    REQUIRE(config.sample_rate == 96000);
    REQUIRE(stress_click_label(indev, "同时保存原始8麦"));
    /* 1:1 finger-tracking horizontal swipe Recorder Settings -> Recorder Main */
    stress_sample(indev, 40, 160, true);
    stress_sample(indev, 180, 160, true);
    REQUIRE(gesture.kind == DRAG_REC_CLOSE && lv_obj_get_x(g_view_obj) == 140);
    REQUIRE(lv_obj_get_x(rec_main_obj) == -180);
    stress_sample(indev, 180, 160, false);
    stress_frames(24);
    REQUIRE(g_view_obj == rec_main_obj && lv_obj_get_x(rec_main_obj) == 0);
    REQUIRE(stress_label(g_view_obj, "待命 · 按录音键开始"));
    printf("RECORDER READY PASS: no auto-start; 1:1 swipe settings, default 96k/48k/16k and clear dual-save copy; return retains standby.\n");
    hw_rec_start();
    lv_obj_t *recorder_page = g_view_obj;
    void *recorder_ctx = g_active_app_ctx;
    shell_on_key(KEY_VOLUMEUP, 1); process_pending_action(); stress_frames(4);
    REQUIRE(g_view == SHELL_VIEW_VOLUME_HUD && overlay_count == 1);
    REQUIRE(g_active_app_ctx == recorder_ctx && lv_obj_is_valid(recorder_page));
    shell_on_key(KEY_BACK, 1); process_pending_action(); stress_frames(4);
    REQUIRE(g_view_obj == recorder_page && g_active_app_ctx == recorder_ctx && overlay_count == 0);
    hw_snapshot_t retained_rec; hw_snapshot(&retained_rec);
    REQUIRE(retained_rec.dsp.recording);
    printf("STACK PASS: Volume over Settings USB (Back + timeout) and live Recorder (Back) "
           "preserves exact page/context; repeated Back reaches anchored Home.\n");
    hw_dsp_telemetry_t tel;
    REQUIRE(hw_rec_poll_telemetry(&tel));
    REQUIRE(tel.recording);
    /* Initial DOA MUST be 0.0 deg (Top Center), NEVER 42 deg! */
    REQUIRE(fabsf(tel.doa_deg - 0.0f) < 0.01f);

    /* Short press KEY_MODE (<600ms) -> increments mark_count WITHOUT stopping recording! */
    int marks_before = tel.mark_count;
    shell_on_key(KEY_MODE, 1);
    stress_frames(6); /* ~102ms */
    shell_on_key(KEY_MODE, 0);
    stress_frames(2);
    REQUIRE(hw_rec_poll_telemetry(&tel));
    REQUIRE(tel.recording);
    REQUIRE(tel.mark_count == marks_before + 1);

    /* Long press KEY_MODE (>=600ms) -> cycles recording mode WITHOUT incrementing mark or stopping! */
    shell_on_key(KEY_MODE, 1);
    stress_frames(42); /* ~714ms >= 600ms */
    shell_on_key(KEY_MODE, 0);
    stress_frames(2);
    REQUIRE(hw_rec_poll_telemetry(&tel));
    REQUIRE(tel.recording);
    REQUIRE(strcmp(tel.rec_mode, "directional") == 0);
    REQUIRE(tel.mark_count == marks_before + 1);

    /* Live DOA updates smoothly across 0 -> 90 -> 180 -> 270 deg */
    const float test_angles[4] = { 0.0f, 90.0f, 180.0f, 270.0f };
    for(int a = 0; a < 4; a++) {
        hw_rec_set_test_doa(test_angles[a], 0.90f);
        stress_frames(15);
        REQUIRE(hw_rec_poll_telemetry(&tel));
        REQUIRE(fabsf(tel.doa_deg - test_angles[a]) < 0.5f);
    }
    hw_rec_set_test_doa(0.0f, 0.90f);

    /* Short press KEY_MICMUTE (STOP) -> stops & saves recording cleanly! */
    shell_on_key(KEY_MICMUTE, 1);
    stress_frames(4);
    REQUIRE(hw_rec_poll_telemetry(&tel));
    REQUIRE(!tel.recording);

    /* =====================================================================
     * TEST 4: Interactive Notification Routing (Tap -> Library / Battery / USB)
     * ===================================================================== */
    shell_clear_notifications();
    process_pending_action();
    push_notification_ex("录音已保存", "REC_TEST.wav · 点击播放", M3_ICON_MIC, "library", "");
    stress_nav(SHELL_VIEW_NOTIFICATIONS);
    REQUIRE(stress_click_label(indev, "录音已保存"));
    REQUIRE(g_view == SHELL_VIEW_APP && g_active_app_idx >= 0 && strcmp(g_apps[g_active_app_idx].id, "library") == 0);

    shell_clear_notifications();
    process_pending_action();
    push_notification_ex("电池保护", "充电上限 90%", M3_ICON_SHIELD, "settings", "battery");
    stress_nav(SHELL_VIEW_NOTIFICATIONS);
    REQUIRE(stress_click_label(indev, "电池保护"));
    REQUIRE(g_view == SHELL_VIEW_APP && strcmp(g_apps[g_active_app_idx].id, "settings") == 0);
    REQUIRE(stress_label(g_view_obj, "充电上限") != NULL);

    shell_clear_notifications();
    process_pending_action();
    push_notification_ex("USB 模式", "点击管理电脑音频", M3_ICON_USB, "settings", "usb");
    stress_nav(SHELL_VIEW_NOTIFICATIONS);
    REQUIRE(stress_click_label(indev, "USB 模式"));
    REQUIRE(g_view == SHELL_VIEW_APP && strcmp(g_apps[g_active_app_idx].id, "settings") == 0);
    REQUIRE(stress_label(g_view_obj, "用作电脑音频") != NULL);
    REQUIRE(stress_label(g_view_obj, "USB 调试 (ADB)") != NULL);

    /* =====================================================================
     * TEST 5: Multi-pass Full Navigation, Controls, Subpages & Shutdown Spinner
     * ===================================================================== */
    for(int pass = 0; pass < 4; pass++) {
        stress_nav(SHELL_VIEW_WATCHFACE);
        REQUIRE(stress_swipe(indev, LV_DIR_BOTTOM, SHELL_VIEW_QUICK_SETTINGS));
        const int xs[] = { 61, 160, 259, 61, 160 };
        for(int i = 0; i < 5; i++) {
            stress_sample(indev, xs[i], i < 3 ? 118 : 216, true);
            stress_sample(indev, xs[i], i < 3 ? 118 : 216, false);
        }
        /* Brightness slider horizontal drag must NOT trigger swipe or fail */
        stress_sample(indev, 60, 56, true);
        for(int x = 70; x < 260; x += 15) stress_sample(indev, x, 56, true);
        stress_sample(indev, 260, 56, false);
        REQUIRE(g_view == SHELL_VIEW_QUICK_SETTINGS);
        REQUIRE(stress_click_label(indev, M3_ICON_SETTINGS));
        REQUIRE(g_view == SHELL_VIEW_APP);
        REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_WATCHFACE));

        push_notification_ex("录音已保存", "测试录音", M3_ICON_MIC, "library", "");
        REQUIRE(stress_swipe(indev, LV_DIR_TOP, SHELL_VIEW_NOTIFICATIONS));
        REQUIRE(stress_click_label(indev, "全部清除"));
        REQUIRE(g_notif_count == 0);
        REQUIRE(stress_swipe(indev, LV_DIR_BOTTOM, SHELL_VIEW_WATCHFACE));

        REQUIRE(stress_swipe(indev, LV_DIR_LEFT, SHELL_VIEW_STATUS_TILE));
        REQUIRE(tile_index == 1);
        REQUIRE(stress_click_label(indev, "蓝牙降噪麦"));
        REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_STATUS_TILE));
        REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_WATCHFACE));
        REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_STATUS_TILE));
        REQUIRE(tile_index == 2 && stress_label(g_view_obj, "存储空间"));
        REQUIRE(stress_swipe(indev, LV_DIR_LEFT, SHELL_VIEW_WATCHFACE));
        hw_rec_stop();
        shell_on_key(KEY_MICMUTE, 1); process_pending_action(); stress_frames(24);
        REQUIRE(g_view == SHELL_VIEW_LAUNCHER);

        for(int app = 0; app < g_app_count; app++) {
            stress_nav(SHELL_VIEW_LAUNCHER);
            const char *launcher_title = strcmp(g_apps[app].id, "bt-mic") == 0 ? "电脑音频" :
                                         strcmp(g_apps[app].id, "presenter") == 0 ? "翻页笔" :
                                         g_apps[app].title;
            REQUIRE(stress_click_label(indev, launcher_title));
            REQUIRE(g_view == SHELL_VIEW_APP);
            for(unsigned n = 0; n < 12; n++) {
                REQUIRE(stress_app(g_apps[app].id));
                unsigned index = n;
                lv_obj_t *control = stress_control(g_view_obj, &index);
                if(!control) break;
                REQUIRE(stress_click_obj(indev, control));
            }
        }

        const char *pages[] = { "网络与互联网", "已连接的设备", "提示音和震动", "显示",
                               "存储空间", "电池", "系统", "关于本机" };
        for(unsigned p = 0; p < 8; p++) {
            for(unsigned n = 0; n < 10; n++) {
                REQUIRE(stress_app("settings"));
                REQUIRE(stress_click_label(indev, pages[p]));
                unsigned index = n;
                lv_obj_t *control = stress_control(g_view_obj, &index);
                if(!control) break;
                REQUIRE(stress_click_obj(indev, control));
            }
        }

        /* Exercise the nested Android 16 pages, not just the eight hub cards. */
    stress_nav(SHELL_VIEW_LAUNCHER);
    REQUIRE(stress_app("settings"));
    REQUIRE(stress_click_label(indev, "已连接的设备"));
    REQUIRE(stress_click_label(indev, "蓝牙"));
    REQUIRE(stress_label(g_view_obj, "启用蓝牙") && stress_label(g_view_obj, "已配对设备"));
    REQUIRE(stress_click_label(indev, "配对新设备"));
    REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_APP));
    REQUIRE(stress_click_label(indev, "USB"));
    hw_usb_config_t saved_usb; hw_usb_get_config(&saved_usb);
    static const char *usb_titles[] = { "仅充电", "文件传输", "用作电脑音频" };
    for(unsigned i = 0; i < 3; i++) {
        REQUIRE(stress_click_label(indev, usb_titles[i]));
        hw_usb_config_t actual; hw_usb_get_config(&actual);
        REQUIRE(strcmp(actual.function, functions[i]) == 0);
        REQUIRE(stress_click_label(indev, "USB 调试 (ADB)"));
        hw_usb_get_config(&actual);
        REQUIRE(strcmp(actual.function, functions[i]) == 0);
    }
    hw_usb_set_function(saved_usb.function); hw_usb_set_adb(saved_usb.adb);
    REQUIRE(stress_label(g_view_obj, M3_ICON_BACK) == NULL);

    REQUIRE(stress_app("settings"));
    REQUIRE(stress_click_label(indev, "提示音和震动"));
    REQUIRE(stress_label(g_view_obj, "响铃") && stress_label(g_view_obj, "按键触感"));
    REQUIRE(stress_label(g_view_obj, "录音震动") && stress_label(g_view_obj, "录音提示音"));
    REQUIRE(stress_click_label(indev, "中"));
    REQUIRE(stress_click_label(indev, "轻"));
    REQUIRE(stress_label(g_view_obj, M3_ICON_BACK) == NULL);

    REQUIRE(stress_app("settings"));
    REQUIRE(stress_click_label(indev, "显示"));
    lv_obj_t *display_page = g_view_obj;
    REQUIRE(stress_label(g_view_obj, "自动锁屏") && stress_label(g_view_obj, "录音时永不锁屏"));
    REQUIRE(stress_click_label(indev, "屏幕锁定 (PIN)"));
    REQUIRE(stress_click_label(indev, "1"));
    REQUIRE(stress_click_label(indev, "2"));
    REQUIRE(stress_click_label(indev, "3"));
    REQUIRE(stress_click_label(indev, "4"));
    REQUIRE(stress_click_label(indev, M3_ICON_CHECK));
    REQUIRE(hw_pin_verify("1234") && g_view_obj == display_page);
    REQUIRE(stress_click_label(indev, "屏幕锁定 (PIN)"));
    REQUIRE(stress_click_label(indev, "更改 PIN"));
    REQUIRE(stress_click_label(indev, "1"));
    REQUIRE(stress_click_label(indev, "2"));
    REQUIRE(stress_click_label(indev, "3"));
    REQUIRE(stress_click_label(indev, "4"));
    REQUIRE(stress_click_label(indev, "5"));
    REQUIRE(stress_click_label(indev, "6"));
    REQUIRE(stress_click_label(indev, M3_ICON_CHECK));
    REQUIRE(hw_pin_verify("123456") && g_view_obj == display_page);
    REQUIRE(stress_click_label(indev, "屏幕锁定 (PIN)"));
    REQUIRE(stress_click_label(indev, "清除 PIN"));
    REQUIRE(!hw_pin_is_set());
    REQUIRE(stress_label(g_view_obj, M3_ICON_BACK) == NULL);

    REQUIRE(stress_app("settings"));
    REQUIRE(stress_click_label(indev, "存储空间"));
    REQUIRE(stress_label(g_view_obj, "录音文件") && stress_label(g_view_obj, "可用空间"));
    REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_APP));
    REQUIRE(stress_click_label(indev, "电池"));
    REQUIRE(stress_label(g_view_obj, "充电上限") && stress_label(g_view_obj, "平滑充电"));
    REQUIRE(stress_label(g_view_obj, "电量百分比") && stress_label(g_view_obj, "省电模式"));
    REQUIRE(stress_click_label(indev, "98%"));

    REQUIRE(stress_app("settings"));
    REQUIRE(stress_click_label(indev, "系统"));
    bool saved_ssh = hw_ssh_is_enabled();
    REQUIRE(stress_click_label(indev, "SSH 调试"));
    REQUIRE(hw_ssh_is_enabled() != saved_ssh);
    REQUIRE(stress_click_label(indev, "SSH 调试"));
    REQUIRE(hw_ssh_is_enabled() == saved_ssh);
    REQUIRE(stress_click_label(indev, "系统更新"));
    REQUIRE(stress_label(g_view_obj, "系统更新") && stress_label(g_view_obj, "更新日志"));
    REQUIRE(stress_click_label(indev, "下载并安装")); /* Host never launches system commands. */
    REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_APP));
    REQUIRE(stress_click_label(indev, "日期和时间"));
    REQUIRE(stress_label(g_view_obj, "自动设置时间 (NTP)") && stress_label(g_view_obj, "应用时间"));
    REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_APP));
    REQUIRE(stress_click_label(indev, "硬件自检"));
    REQUIRE(stress_click_label(indev, "测试音"));
    REQUIRE(stress_click_label(indev, "震动测试"));
    REQUIRE(stress_click_label(indev, "灯效测试"));
    stress_frames(124); /* One-shot expiry must release its timer state. */
    REQUIRE(stress_click_label(indev, "灯效测试")); /* Teardown with a pending timer. */
    REQUIRE(stress_label(g_view_obj, M3_ICON_BACK) == NULL);

    REQUIRE(stress_app("settings"));
    REQUIRE(stress_click_label(indev, "关于本机"));
    REQUIRE(stress_label(g_view_obj, "序列号"));
    REQUIRE(stress_click_label(indev, "版本"));
    REQUIRE(stress_label(g_view_obj, SOGOU_BUILD_ID) && stress_label(g_view_obj, "当前槽位"));
    hw_build_info_t build_info;
    hw_build_get_info(&build_info);
    REQUIRE(strcmp(build_info.os_name, "Alpine Linux") == 0);
    REQUIRE(strcmp(build_info.base_system, "Alpine Linux") == 0 &&
            stress_label(g_view_obj, build_info.base_system));
    REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_APP));
    REQUIRE(stress_click_label(indev, "设备标识符"));
    REQUIRE(stress_label(g_view_obj, "WLAN MAC") && stress_label(g_view_obj, "蓝牙地址"));
    REQUIRE(stress_label(g_view_obj, "已运行时间") && stress_label(g_view_obj, M3_ICON_BACK) == NULL);

    REQUIRE(stress_app("library"));
    lv_obj_t *library_root = g_view_obj;
    REQUIRE(stress_click_label(indev, M3_ICON_PLAY));
    REQUIRE(g_view_obj != library_root && stress_label(g_view_obj, "扬声器"));
    REQUIRE(stress_label(g_view_obj, "00:00") && stress_label(g_view_obj, M3_ICON_BACK) == NULL);
    REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_APP));
    REQUIRE(g_view_obj == library_root);
    REQUIRE(stress_app("bt-mic"));
    REQUIRE(stress_label(g_view_obj, "电脑音频") && stress_label(g_view_obj, "AI 降噪"));
    REQUIRE(stress_click_label(indev, "用作电脑音频"));
    REQUIRE(stress_label(g_view_obj, M3_ICON_BACK) == NULL);
    REQUIRE(stress_app("presenter"));
    REQUIRE(stress_label(g_view_obj, "翻页笔") && stress_label(g_view_obj, M3_ICON_BACK) == NULL);
    REQUIRE(hw_presenter_is_active());
    REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_LAUNCHER));
    REQUIRE(!hw_presenter_is_active());
    printf("SETTINGS PASS: eight sections, nested Wi-Fi/BT/USB3+1/PIN/Storage/Battery/"
           "OTA/SSH/Time/Self-test/About/Version/Identifiers; Library detail, PC Audio and Presenter.\n");

    REQUIRE(stress_app("settings"));
        hw_wifi_set_enabled(true);
        REQUIRE(stress_click_label(indev, "网络与互联网"));
        REQUIRE(stress_click_label(indev, "WLAN"));
        REQUIRE(stress_label(g_view_obj, "启用 WLAN") && stress_label(g_view_obj, "当前已连接"));
        if(pass == 0) {
            REQUIRE(stress_label_count(g_view_obj, "Studio-5G") == 1);
            REQUIRE(stress_click_label(indev, "Studio-5G"));
            REQUIRE(stress_label(g_view_obj, "WLAN 详情"));
            REQUIRE(stress_label(g_view_obj, "极好 (-55 dBm)") && stress_label(g_view_obj, "2.4 GHz"));
            REQUIRE(stress_label(g_view_obj, "WPA2-PSK") && stress_label(g_view_obj, "DHCP"));
            REQUIRE(stress_label(g_view_obj, "192.168.1.244") && stress_label(g_view_obj, "192.168.1.1"));
            REQUIRE(stress_label(g_view_obj, "断开连接") && stress_label(g_view_obj, "忘记网络"));
            REQUIRE(stress_click_label(indev, "固定设备 MAC"));
            REQUIRE(stress_label(g_view_obj, "随机 MAC") != NULL);
            REQUIRE(stress_click_label(indev, "随机 MAC"));
            REQUIRE(stress_label(g_view_obj, "固定设备 MAC") != NULL);
            REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_APP));
            REQUIRE(stress_click_label(indev, "Pixel-Hotspot"));
            REQUIRE(stress_click_label(indev, "a"));
            REQUIRE(stress_click_label(indev, "b"));
            REQUIRE(stress_click_label(indev, "123"));
            REQUIRE(stress_click_label(indev, "1"));
            REQUIRE(stress_click_label(indev, "连接"));
        } else {
            REQUIRE(stress_click_label(indev, "Sogou-Lab"));
        }

        REQUIRE(stress_app("settings"));
        REQUIRE(stress_click_label(indev, "电池"));
        REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_APP));
        REQUIRE(stress_label(g_view_obj, "网络与互联网") != NULL);
        REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_LAUNCHER));

        REQUIRE(stress_app("library"));
        REQUIRE(stress_click_label(indev, M3_ICON_TRASH));
        REQUIRE(stress_click_label(indev, "取消"));
        REQUIRE(stress_click_label(indev, M3_ICON_TRASH));
        REQUIRE(stress_click_label(indev, "删除"));

        stress_nav(SHELL_VIEW_VOLUME_HUD);
        for(unsigned n = 0; n < 5; n++) {
            unsigned index = n;
            REQUIRE(stress_click_obj(indev, stress_control(g_view_obj, &index)));
        }

        stress_nav(SHELL_VIEW_WATCHFACE);
        shell_on_key(KEY_POWER, 1); shell_on_key(KEY_POWER, 0);
        REQUIRE(hw_is_asleep());
        shell_on_key(KEY_POWER, 1); shell_on_key(KEY_POWER, 0);
        REQUIRE(!hw_is_asleep());
        stress_frames(14); /* Finish wake hook/fade before a new held press. */
        shell_on_key(KEY_POWER, 1);
        stress_frames(42);
        REQUIRE(g_power_long_fired);
        process_pending_action();
        REQUIRE(g_view == SHELL_VIEW_POWER_MENU);
        shell_on_key(KEY_POWER, 0);
        REQUIRE(!hw_is_asleep());

        stress_nav(SHELL_VIEW_WATCHFACE);
        hw_rec_stop();
        shell_on_key(KEY_MICMUTE, 1); process_pending_action();
        REQUIRE(g_view == SHELL_VIEW_LAUNCHER);
        shell_on_key(KEY_MICMUTE, 1); process_pending_action();
        REQUIRE(g_view == SHELL_VIEW_WATCHFACE);

        stress_nav(SHELL_VIEW_POWER_MENU);
        REQUIRE(stress_click_label(indev, "高级"));
        REQUIRE(g_view == SHELL_VIEW_POWER_ADV);
        REQUIRE(stress_label(g_view_obj, "Loader 刷机模式") != NULL);
        REQUIRE(stress_label(g_view_obj, "极简模式") != NULL);
        REQUIRE(stress_label(g_view_obj, "切换 RAUC 槽位") == NULL);
        REQUIRE(stress_swipe(indev, LV_DIR_RIGHT, SHELL_VIEW_POWER_MENU));
        REQUIRE(g_view == SHELL_VIEW_POWER_MENU);
    }

    REQUIRE(stress_app("settings"));
    REQUIRE(stress_click_label(indev, "关于本机"));
    REQUIRE(stress_click_label(indev, "版本"));
    REQUIRE(stress_label(g_view_obj, "当前槽位") != NULL);
    REQUIRE(stress_label(g_view_obj, "切换备用 RAUC 分区槽位") == NULL);
    REQUIRE(stress_label(g_view_obj, "切换 RAUC 槽位") == NULL);
    lv_obj_t *system_view = g_view_obj;
    unsigned before_rejected_haptics = hw_test_haptic_count();
    shell_trigger_power((hw_power_cmd_t)4); /* Retired manual RAUC command. */
    hw_power_action((hw_power_cmd_t)4);
    REQUIRE(pending_action.kind == ACTION_NONE);
    REQUIRE(g_view_obj == system_view);
    REQUIRE(hw_test_haptic_count() == before_rejected_haptics);
    printf("RAUC PASS: slot info remains read-only; Settings switch button absent; "
           "retired manual activation command rejected by shell and HAL.\n");

    /* USB hotplug while a pointer is held must preserve view, plugin context,
     * labels and a Library modal. Notification indices must not be shuffled. */
    shell_clear_notifications();
    process_pending_action();
    push_notification_ex("稳定通知", "保持索引", M3_ICON_MIC, "library", "");
    const char *usb_labels[] = { NULL, NULL, "稳定通知", "WLAN", "USB", "取消" };
    for(int page = 0; page < 6; page++) {
        if(page == 0) stress_nav(SHELL_VIEW_WATCHFACE);
        else if(page == 1) stress_nav(SHELL_VIEW_QUICK_SETTINGS);
        else if(page == 2) stress_nav(SHELL_VIEW_NOTIFICATIONS);
        else if(page == 3 || page == 4) {
            REQUIRE(stress_app("settings"));
            REQUIRE(stress_click_label(indev, page == 3 ? "网络与互联网" : "已连接的设备"));
            REQUIRE(stress_click_label(indev, page == 3 ? "WLAN" : "USB"));
        } else {
            REQUIRE(stress_app("library"));
            REQUIRE(stress_click_label(indev, M3_ICON_TRASH));
        }
        lv_obj_t *view = g_view_obj;
        void *context = g_active_app_ctx;
        lv_obj_t *anchor = usb_labels[page] ? stress_label(view, usb_labels[page]) : lv_obj_get_child(view, 0);
        REQUIRE(anchor != NULL);
        shell_view_t view_id = g_view;
        for(int edge = 0; edge < 4; edge++) {
            stress_sample(indev, 160, 8, true);
            hw_usb_set_test_online(edge % 2 != 0);
            stress_frames(34);
            REQUIRE(g_view_obj == view && g_view == view_id);
            REQUIRE(g_active_app_ctx == context && lv_obj_is_valid(anchor));
            REQUIRE(pending_action.kind == ACTION_NONE);
            REQUIRE(strcmp(g_notifs[0].title, "稳定通知") == 0);
            stress_sample(indev, 160, 8, false);
            REQUIRE(g_view_obj == view && lv_obj_is_valid(anchor));
            if(page == 4) {
                REQUIRE(stress_label(view, "USB 调试 (ADB)") != NULL);
            }
        }
    }
    printf("USB PASS: 24 plug/unplug transitions across Watch Face, Quick Settings, "
           "Notifications, Network, USB Settings and Library modal; "
           "held-pointer views/contexts/labels preserved; stable notification indices.\n");

    /* Power-saver sets brightness 1% (raw backlight >= 1) and restores cleanly */
    hw_set_power_saver(false);
    hw_snapshot_t ps_before, ps_on;
    hw_snapshot(&ps_before);
    hw_set_power_saver(true);
    hw_snapshot(&ps_on);
    REQUIRE(ps_on.power_saver_enabled && ps_on.brightness == 1 && hw_screen_test_backlight() >= 1);
    hw_set_power_saver(false);

    stress_nav(SHELL_VIEW_POWER_MENU);
    unsigned haptics_before_poweroff = hw_test_haptic_count();
    REQUIRE(stress_click_label(indev, "关机"));
    REQUIRE(hw_test_haptic_count() == haptics_before_poweroff);
    REQUIRE(g_view == SHELL_VIEW_SHUTDOWN);
    REQUIRE(!shutdown_requested);
    lv_obj_t *arc = lv_obj_get_child(g_view_obj, 0);
    unsigned rotation = lv_arc_get_rotation(arc), changes = 0;
    for(unsigned i = 0; i < 60; i++) {
        stress_frames(1);
        if(ui_millis() - shutdown_started_ms < 500u) REQUIRE(!shutdown_requested);
        unsigned next = lv_arc_get_rotation(arc);
        if(next != rotation) changes++;
        rotation = next;
    }
    REQUIRE(changes >= 50);
    REQUIRE(shutdown_requested);
    /* The unchanged spinner is reused for Minimal Mode; the UI callback must
     * reject recording before entering the shutdown overlay. */
    stress_nav(SHELL_VIEW_POWER_MENU);
    REQUIRE(stress_click_label(indev, "高级"));
    hw_rec_start();
    REQUIRE(stress_click_label(indev, "极简模式"));
    REQUIRE(g_view == SHELL_VIEW_POWER_ADV && pending_action.kind == ACTION_NONE);
    hw_rec_stop();
    REQUIRE(stress_click_label(indev, "极简模式"));
    REQUIRE(g_view == SHELL_VIEW_SHUTDOWN && shutdown_cmd == HW_POWER_MINIMAL);
    REQUIRE(stress_label(g_view_obj, "正在进入极简模式…"));
    REQUIRE(!shutdown_requested);
    stress_frames(32);
    REQUIRE(shutdown_requested);
    REQUIRE(hw_minimal_is_switching());
    printf("MINIMAL PASS: Power > Advanced action5 refuses active recording, "
           "then shows original spinner and dispatches Minimal Mode after 500ms.\n");
    printf("STRESS PASS: %u anti-mistouch swipes (0 mistouches), scroll_y %d->%d, "
           "recorder MARK/MODE/STOP & DOA 0->90->180->270 OK, notif routing OK, "
           "%u pointer clicks, %u swipes, spinner %u/60 frames.\n",
           stress_antimistouch_swipes, (int)sy_before, (int)sy_after,
           stress_clicks, stress_swipes, changes);
    lv_indev_delete(indev);
    return 0;
#undef REQUIRE
}

static void stop_hung_bootanim(void)
{
    pid_t pids[8];
    int count = 0;
    DIR *proc = opendir("/proc");
    if(!proc) return;
    struct dirent *ent;
    while((ent = readdir(proc)) != NULL && count < 8) {
        if(ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
        char cpath[64];
        snprintf(cpath, sizeof(cpath), "/proc/%.16s/comm", ent->d_name);
        FILE *f = fopen(cpath, "r");
        if(!f) continue;
        char comm[32] = "";
        if(fgets(comm, sizeof(comm), f)) {
            comm[strcspn(comm, "\r\n")] = 0;
            if(strcmp(comm, "sogou-bootanim") == 0) {
                pid_t p = (pid_t)strtol(ent->d_name, NULL, 10);
                if(p > 1 && p != getpid()) pids[count++] = p;
            }
        }
        fclose(f);
    }
    closedir(proc);
    if(count == 0) return;

    for(int i = 0; i < count; i++) kill(pids[i], SIGTERM);
    for(int step = 0; step < 30; step++) {
        if(access(BOOTANIM_DONE_PATH, F_OK) == 0) return;
        bool any_alive = false;
        for(int i = 0; i < count; i++) {
            if(kill(pids[i], 0) == 0) any_alive = true;
        }
        if(!any_alive) return;
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 10000000L };
        nanosleep(&ts, NULL);
    }
    for(int i = 0; i < count; i++) kill(pids[i], SIGKILL);
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 50000000L };
    nanosleep(&ts, NULL);
}

int main(int argc, char **argv)
{
    const char *apps_dir = "/opt/sogou/apps";
    const char *preview_dir = getenv("SOGOU_PREVIEW_DIR");
    if(!preview_dir || !preview_dir[0]) preview_dir = "./build/previews";

    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "--smoke-test") == 0) smoke_mode = true;
        else if(strcmp(argv[i], "--stress-test") == 0) { smoke_mode = true; stress_mode = true; }
        else if(strcmp(argv[i], "--apps-dir") == 0 && i + 1 < argc) apps_dir = argv[++i];
        else if(strcmp(argv[i], "--preview-dir") == 0 && i + 1 < argc) preview_dir = argv[++i];
        else if(strcmp(argv[i], "--boot-anim") == 0 && i + 1 < argc) { ++i; } /* accepted for CLI compat */
        else if(strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--smoke-test|--stress-test] [--apps-dir DIR] [--preview-dir DIR]\n", argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    signal(SIGINT, sig_stop);
    signal(SIGTERM, sig_stop);

    if(hw_init(smoke_mode, shell_on_key) != 0) {
        fprintf(stderr, "hw_init failed\n");
        return 1;
    }
    hw_touch_set_swipe_cb(shell_on_swipe);
    hw_touch_set_drag_cb(shell_on_drag);
    hw_screen_set_wake_cb(on_screen_wake);

    /* Zero-race boot handshake with early independent sogou-bootanim.service:
     * NEVER self-play boot_anim.sba inside sogou-m3-ui! */
    bool handoff_active = false;
    int tty_fd = -1;
    if(!smoke_mode) {
        mkdir("/run/sogou", 0755);
        g_fb_lock_fd = open(BOOTANIM_LOCK_PATH, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if(g_fb_lock_fd < 0) {
            perror(BOOTANIM_LOCK_PATH);
            hw_shutdown();
            return 1;
        }
        handoff_active = bootanim_active();
        if(!handoff_active) {
            tty_fd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
            if(tty_fd < 0) tty_fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
            if(tty_fd >= 0 && ioctl(tty_fd, KDSETMODE, KD_GRAPHICS) < 0) {
                close(tty_fd);
                tty_fd = -1;
            }
        }
    }

    lv_init();
    lv_tick_set_cb(hw_millis);

    lv_display_t *display = NULL;
    if(smoke_mode) {
        display = lv_display_create(SOGOU_SCREEN_W, SOGOU_SCREEN_H);
        lv_display_set_color_format(display, LV_COLOR_FORMAT_XRGB8888);
        lv_display_set_buffers(display, draw_buffer, NULL, sizeof(draw_buffer), LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_display_set_flush_cb(display, memory_flush);
    } else {
        display = lv_linux_fbdev_create();
        if(!display) {
            fprintf(stderr, "Cannot create fbdev display\n");
            hw_shutdown();
            close(g_fb_lock_fd);
            if(tty_fd >= 0) { ioctl(tty_fd, KDSETMODE, KD_TEXT); close(tty_fd); }
            return 1;
        }
        lv_linux_fbdev_set_file(display, "/dev/fb0");
        g_real_fb_flush = display->flush_cb;
        g_fb_flush_gated = handoff_active;
        lv_display_set_flush_cb(display, gated_fb_flush_cb);
    }
    lv_display_set_dpi(display, 160);

    g_shell_cb = (shell_cb_t){
        .navigate = shell_navigate,
        .launch_app = shell_launch_app,
        .launch_app_arg = shell_launch_app_arg,
        .trigger_power = shell_trigger_power,
        .clear_notifications = shell_clear_notifications,
        .open_notification = shell_open_notification,
        .bump_volume_timer = shell_bump_volume_timer,
        .apps = g_apps,
        .app_count = 0,
        .notifs = g_notifs,
        .notif_count = 0,
        .smoke_mode = smoke_mode
    };
    g_app_host = (SogouAppHost){
        .api_version = SOGOU_APP_API_VERSION,
        .exit_to_home = host_exit_home,
        .exit_to_launcher = host_exit_launcher,
        .notify = host_notify,
        .open_app = host_open_app,
        .set_palette = host_set_palette,
        .request_power = shell_trigger_power,
        .is_smoke_mode = host_is_smoke
    };

    scan_app_plugins(apps_dir);

    g_root = lv_screen_active();
    lv_obj_remove_style_all(g_root);
    lv_obj_set_style_bg_color(g_root, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(g_root, LV_OPA_COVER, 0);
    lv_obj_remove_flag(g_root, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);

    int rc = 0;
    if(smoke_mode) {
        rc = stress_mode ? run_stress_suite(display) : run_smoke_suite(display, preview_dir);
    } else {
        lv_indev_t *indev = lv_indev_create();
        lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
        lv_indev_set_display(indev, display);
        lv_indev_set_read_cb(indev, hw_pointer_read);
        lv_indev_set_scroll_limit(indev, 10);

        /* Initialize Watch Face off-screen (gated from /dev/fb0 if bootanim is active) */
        shell_navigate(SHELL_VIEW_WATCHFACE, false);
        process_pending_action();
        lv_obj_update_layout(g_root);

        /* Signal ui-ready to sogou-bootanim */
        create_marker_atomic(UI_READY_PATH);

        if(handoff_active || bootanim_active()) {
            /* Wait for the player to release the framebuffer (8000ms bounded wait). */
            g_fb_flush_gated = true;
            uint32_t wait_start = hw_millis();
            while(running && bootanim_active() && (hw_millis() - wait_start < BOOTANIM_WAIT_MAX_MS)) {
                struct timespec ts = { .tv_sec = 0, .tv_nsec = 10000000L };
                nanosleep(&ts, NULL);
            }
            if(running && bootanim_active()) {
                /* Hung bootanim safeguard: ensure it stops before ungating /dev/fb0 */
                stop_hung_bootanim();
                if(flock(g_fb_lock_fd, LOCK_EX | LOCK_NB) == 0) {
                    unlink(BOOTANIM_ACTIVE_PATH);
                    flock(g_fb_lock_fd, LOCK_UN);
                }
            }
            if(tty_fd < 0) {
                tty_fd = open("/dev/tty1", O_RDWR | O_CLOEXEC);
                if(tty_fd < 0) tty_fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
                if(tty_fd >= 0 && ioctl(tty_fd, KDSETMODE, KD_GRAPHICS) < 0) {
                    close(tty_fd);
                    tty_fd = -1;
                }
            }
            /* Ungate /dev/fb0 flushes & present Watch Face immediately with ZERO black gap */
            g_fb_flush_gated = false;
            lv_obj_invalidate(g_root);
            lv_refr_now(display);
        }

        if(access("/run/sogou-boot-anim.done", F_OK) != 0) {
            create_marker_atomic("/run/sogou-boot-anim.done");
        }
        if(g_view_obj) m3_animate_bloom(g_view_obj, 224, 256, 380);

        while(running) {
            hw_poll_input();
            shell_tick();
            uint32_t wait = lv_timer_handler();
            process_pending_action();
            if(hw_is_asleep()) wait = 250u;
            else if(wait > 8u) wait = 8u;
            if(wait < 1u) wait = 1u;
            struct timespec ts = { .tv_sec = 0, .tv_nsec = (long)wait * 1000000L };
            nanosleep(&ts, NULL);
        }
    }

    if(!smoke_mode && g_view == SHELL_VIEW_SHUTDOWN) return rc;
    destroy_current_view();
    unload_all_plugins();
    hw_shutdown();
    lv_deinit();
    if(g_fb_lock_fd >= 0) close(g_fb_lock_fd);
    if(tty_fd >= 0) { ioctl(tty_fd, KDSETMODE, KD_TEXT); close(tty_fd); }
    return rc;
}
