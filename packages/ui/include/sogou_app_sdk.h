#ifndef SOGOU_APP_SDK_H
#define SOGOU_APP_SDK_H

#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SOGOU_APP_API_VERSION 1
#define SOGOU_SCREEN_W 320
#define SOGOU_SCREEN_H 320

/* =========================================================================
 * 1. Wear OS 6 Material 3 Expressive Shape & Color Tokens (Dark-Only OLED)
 * ========================================================================= */

#define M3_CORNER_XS     4
#define M3_CORNER_SM     8
#define M3_CORNER_MD    18   /* IconToggleButton ON squircle */
#define M3_CORNER_CARD  20   /* Settings / Waveform / Notification card */
#define M3_CORNER_LG    26   /* Power tile / Wear Slider */
#define M3_CORNER_PILL  28   /* App row stadium pill */
#define M3_CORNER_FULL  LV_RADIUS_CIRCLE

typedef enum {
    M3_PALETTE_PIXEL_BLUE  = 0, /* Pixel 蓝: #A8C7FA / #062E6F / #004A77 */
    M3_PALETTE_WEAR_PURPLE = 1, /* Wear 默认紫: #D0BCFF / #381E72 / #4F378B */
    M3_PALETTE_SAGE_GREEN  = 2, /* 鼠尾草绿: #B7F397 / #133800 / #244F11 */
    M3_PALETTE_COUNT       = 3
} m3_palette_id_t;

typedef struct {
    m3_palette_id_t id;
    const char *name;
    lv_color_t bg;                   /* Pure #000000 OLED */
    lv_color_t surface_low;          /* #1C1D22 */
    lv_color_t surface;              /* #26282E */
    lv_color_t surface_high;         /* #32353D */
    lv_color_t waveform_bg;          /* #181A20 */
    lv_color_t primary;              /* Accent fill */
    lv_color_t on_primary;           /* High-contrast foreground on primary */
    lv_color_t primary_container;    /* Tonal container */
    lv_color_t on_primary_container; /* Foreground on primary_container */
    lv_color_t tertiary;             /* Marker/secondary accent (#D0BCFF) */
    lv_color_t on_surface;           /* #E8EAED */
    lv_color_t on_surface_variant;   /* #9AA0A6 */
    lv_color_t outline;              /* #5F6368 */
    lv_color_t outline_variant;      /* #3C4043 */
    lv_color_t error;                /* #F2B8B5 (Error80) */
    lv_color_t error_container;      /* #8C1D18 (Error30) */
    lv_color_t on_error_container;   /* #FCEEEE */
} m3_theme_t;

/* Active theme accessors (exported by libsogou_m3.so) */
const m3_theme_t *m3_theme_get(void);
const m3_theme_t *m3_theme_palette(m3_palette_id_t id);
void m3_theme_set_palette(m3_palette_id_t id);
m3_palette_id_t m3_theme_get_palette(void);

/* =========================================================================
 * 2. Fonts & Crisp 4-bpp Material Symbols Rounded Icons
 * ========================================================================= */

LV_FONT_DECLARE(font_cjk_12);
LV_FONT_DECLARE(font_cjk_14);
LV_FONT_DECLARE(font_cjk_16);
LV_FONT_DECLARE(font_cjk_20);
LV_FONT_DECLARE(font_cjk_22);

LV_FONT_DECLARE(font_num_28);
LV_FONT_DECLARE(font_num_36);
LV_FONT_DECLARE(font_num_50);
LV_FONT_DECLARE(font_num_116);

LV_FONT_DECLARE(font_icon_16);
LV_FONT_DECLARE(font_icon_20);
LV_FONT_DECLARE(font_icon_26);
LV_FONT_DECLARE(font_icon_38);

/* Private-Use-Area UTF-8 codepoints (U+E100..U+E129) rasterized from official Google Material Symbols Rounded */
#define M3_ICON_WIFI         "\xEE\x84\x80" /* U+E100 wifi */
#define M3_ICON_BLUETOOTH    "\xEE\x84\x81" /* U+E101 bluetooth */
#define M3_ICON_LIGHTBULB    "\xEE\x84\x82" /* U+E102 lightbulb (灯效) */
#define M3_ICON_SPARKLES     M3_ICON_LIGHTBULB
#define M3_ICON_VIBRATE      "\xEE\x84\x83" /* U+E103 vibration */
#define M3_ICON_RING         "\xEE\x84\x84" /* U+E104 notifications_active */
#define M3_ICON_MUTE         "\xEE\x84\x85" /* U+E105 notifications_off */
#define M3_ICON_BATT_SAVER   "\xEE\x84\x86" /* U+E106 battery_saver */
#define M3_ICON_SETTINGS     "\xEE\x84\x87" /* U+E107 settings */
#define M3_ICON_SUN          "\xEE\x84\x88" /* U+E108 light_mode */
#define M3_ICON_VOLUME       "\xEE\x84\x89" /* U+E109 volume_up */
#define M3_ICON_MIC          "\xEE\x84\x8A" /* U+E10A mic */
#define M3_ICON_GRAPHIC_EQ   "\xEE\x84\x8B" /* U+E10B graphic_eq */
#define M3_ICON_HEADSET_MIC  "\xEE\x84\x8C" /* U+E10C headset_mic */
#define M3_ICON_MOON         "\xEE\x84\x8D" /* U+E10D bedtime */
#define M3_ICON_POWER        "\xEE\x84\x8E" /* U+E10E power_settings_new */
#define M3_ICON_RESTART      "\xEE\x84\x8F" /* U+E10F restart_alt */
#define M3_ICON_TUNE         "\xEE\x84\x90" /* U+E110 tune */
#define M3_ICON_BOLT         "\xEE\x84\x91" /* U+E111 bolt */
#define M3_ICON_MINUS        "\xEE\x84\x92" /* U+E112 remove */
#define M3_ICON_PLUS         "\xEE\x84\x93" /* U+E113 add */
#define M3_ICON_PLAY         "\xEE\x84\x94" /* U+E114 play_arrow */
#define M3_ICON_STOP         "\xEE\x84\x95" /* U+E115 stop */
#define M3_ICON_TRASH        "\xEE\x84\x96" /* U+E116 delete */
#define M3_ICON_BACK         "\xEE\x84\x97" /* U+E117 arrow_back */
#define M3_ICON_CHEVRON_R    "\xEE\x84\x98" /* U+E118 chevron_right */
#define M3_ICON_CHECK        "\xEE\x84\x99" /* U+E119 check */
#define M3_ICON_PALETTE      "\xEE\x84\x9A" /* U+E11A palette */
#define M3_ICON_SHIELD       "\xEE\x84\x9B" /* U+E11B shield */
#define M3_ICON_CHECK_CIRCLE "\xEE\x84\x9C" /* U+E11C check_circle */
#define M3_ICON_UPDATE       "\xEE\x84\x9D" /* U+E11D system_update */
#define M3_ICON_NOTIF        "\xEE\x84\x9E" /* U+E11E notifications */
#define M3_ICON_STORAGE      "\xEE\x84\x9F" /* U+E11F sd_storage */
#define M3_ICON_PRESENTER    "\xEE\x84\xA0" /* U+E120 present_to_all */
#define M3_ICON_USB          "\xEE\x84\xA1" /* U+E121 usb */
#define M3_ICON_FOLDER       "\xEE\x84\xA2" /* U+E122 folder */
#define M3_ICON_PAUSE        "\xEE\x84\xA3" /* U+E123 pause */
#define M3_ICON_BOOKMARK     "\xEE\x84\xA4" /* U+E124 bookmark */
#define M3_ICON_BATTERY      "\xEE\x84\xA5" /* U+E125 battery_5_bar */
#define M3_ICON_LOCK         "\xEE\x84\xA6" /* U+E126 lock */
#define M3_ICON_BACKSPACE    "\xEE\x84\xA7" /* U+E127 backspace */
#define M3_ICON_BT_SEARCH    "\xEE\x84\xA8" /* U+E128 bluetooth_searching */
#define M3_ICON_REFRESH      "\xEE\x84\xA9" /* U+E129 refresh */

/* =========================================================================
 * 3. Google MotionScheme.expressive() Damped Springs & Touch Ripple
 * ========================================================================= */

/* Fast Spatial: stiffness=800, damping=0.70 (recommended duration ~280ms) */
int32_t m3_spring_fast_spatial(const lv_anim_t *a);
/* Default Spatial: stiffness=350, damping=0.75 (recommended duration ~420ms) */
int32_t m3_spring_default_spatial(const lv_anim_t *a);
/* Slow Spatial: stiffness=200, damping=0.80 (recommended duration ~560ms) */
int32_t m3_spring_slow_spatial(const lv_anim_t *a);
/* Effects (no overshoot): critically damped (recommended duration ~240ms) */
int32_t m3_spring_effects(const lv_anim_t *a);

/* Attach pointer-origin Material 3 Touch Ripple to any clickable widget */
void m3_attach_ripple(lv_obj_t *obj, lv_color_t ripple_color, lv_opa_t peak_opa);

/* Expressive shape morph (border radius) & scale bloom helpers */
void m3_morph_radius(lv_obj_t *obj, int32_t from_r, int32_t to_r, uint32_t duration_ms);
void m3_animate_bloom(lv_obj_t *obj, int32_t from_scale, int32_t to_scale, uint32_t duration_ms);

/* Tag for continuous horizontal sliders so OS touch arbitrator permits scrubbing */
#define M3_FLAG_SLIDER LV_OBJ_FLAG_USER_1

/* Shared UI widget helpers */
lv_obj_t *m3_create_clean_obj(lv_obj_t *parent);
lv_obj_t *m3_create_card(lv_obj_t *parent, int32_t w, int32_t h, int32_t radius);
lv_obj_t *m3_create_group(lv_obj_t *parent, int32_t w);
lv_obj_t *m3_create_group_item(lv_obj_t *group, int32_t h);
lv_obj_t *m3_create_section_label(lv_obj_t *parent, const char *text);
lv_obj_t *m3_create_radio(lv_obj_t *parent, bool selected);
void      m3_radio_set_selected(lv_obj_t *radio, bool selected);
lv_obj_t *m3_create_pill_btn(lv_obj_t *parent, const char *icon, const char *label,
                             lv_color_t bg, lv_color_t fg, int32_t w, int32_t h);
lv_obj_t *m3_create_switch(lv_obj_t *parent, bool checked);
void m3_switch_set_checked(lv_obj_t *sw, bool checked, bool animate);
lv_obj_t *m3_create_app_topbar(lv_obj_t *parent, const char *title,
                               lv_event_cb_t on_back, void *user_data);

/* =========================================================================
 * 4. Hardware Abstraction Layer (hw_hal)
 * ========================================================================= */

typedef enum {
    HW_SOUND_RING    = 0, /* 响铃 */
    HW_SOUND_VIBRATE = 1, /* 震动 */
    HW_SOUND_SILENT  = 2  /* 静音 */
} hw_sound_mode_t;

typedef struct {
    hw_sound_mode_t sound_mode;
    m3_palette_id_t theme;
    int brightness;
    int haptic_level;          /* 0=轻, 1=中, 2=强 */
    bool key_haptic;
    bool rec_haptic;
    bool rec_tone;
    int auto_lock_sec;         /* 15, 30, 60, 120 */
    bool never_lock_recording;
    bool show_battery_pct;
    char pin_code[8];          /* empty or 4–6 decimal digits */
} hw_ui_prefs_t;

void hw_ui_prefs_get(hw_ui_prefs_t *out);
bool hw_ui_prefs_save(const hw_ui_prefs_t *prefs);

typedef enum {
    HW_POWER_REBOOT      = 0,
    HW_POWER_LOADER      = 1,
    HW_POWER_POWEROFF    = 2,
    HW_POWER_SUSPEND     = 3,
    HW_POWER_RAUC_SWITCH = 4,
    HW_POWER_MINIMAL     = 5 /* Shell spinner dispatches hw_enter_minimal_mode(). */
} hw_power_cmd_t;

typedef struct {
    int charge_limit_pct;      /* 80, 90, 98 (or 100) */
    int hysteresis_pct;        /* default 5 */
    bool smooth_charge;        /* stepped current protection */
    int low_power_pct;         /* default 15 */
    int critical_shutdown_pct; /* default 3 */
    int critical_voltage_mv;   /* default 3450 */
} hw_battery_cfg_t;

typedef struct {
    bool recording;
    bool paused;
    bool nr_on;
    char rec_mode[24];     /* auto, directional, conference, music_live */
    char scene[32];        /* single_voice, conference, outdoor_wind, music_live */
    float doa_deg;         /* 0..360 deg (0 = top center) */
    float doa_conf;        /* 0..1 */
    float db_fs;           /* e.g. -14.2 */
    int peak_pct;          /* 0..100 */
    uint32_t elapsed_ms;
    int mark_count;
    char current_file[160];
} hw_dsp_telemetry_t;

#define HW_MAX_WIFI_NETS 10

typedef struct {
    char ssid[64];
    int signal_pct;
    bool secured;
    bool saved;
    bool connected;
} hw_wifi_net_t;

typedef struct {
    bool connected;
    int signal_dbm, signal_pct, frequency_mhz;
    char ssid[64], security[48], network_type[24];
    char ip[64], gateway[64], dns[160], mac_mode[16];
} hw_wifi_detail_t;

typedef struct {
    bool running;
    bool nr_on;
    bool mode2_active;
    bool pairing;
    char phase[32];
    char device[48];
    char codec[32];
    int stream_rate;
    char error[128];
} hw_bt_mic_status_t;

typedef struct {
    char filename[128];
    char fullpath[256];
    uint32_t size_bytes;
    uint32_t duration_sec;
    int mark_count;
    char date_str[32];
} hw_recording_item_t;

typedef struct {
    int battery;
    int battery_ma;
    int brightness;
    int volume;
    int cpu_mhz;
    float temperature;
    float battery_volts;
    unsigned long ram_total_mib;
    unsigned long ram_used_mib;
    double disk_total_gib;
    double disk_used_gib;
    bool charging;
    bool usb_online;
    bool ac_online;
    bool wifi;
    bool wifi_enabled;
    bool wifi_scanning;
    bool bt_present;
    bool bt_enabled;
    bool bt_discoverable;
    bool led_effects_enabled;
    bool power_saver_enabled;
    bool asleep;
    bool suspend_busy;
    bool volume_pending;
    bool audio_test_busy;
    int last_test_peak;
    hw_sound_mode_t sound_mode;
    hw_battery_cfg_t battery_cfg;
    hw_dsp_telemetry_t dsp;
    hw_bt_mic_status_t bt_mic;
    uint32_t wake_count;
    char battery_status[32];
    char os[96];
    char kernel[96];
    char hostname[64];
    char ip[64];
    char wifi_ssid[64];
    char wifi_status[96];
    char usb_mode[80];
    char usb_mode_id[24];   /* composite, uac2-hid, mtp, charge-only */
    char rauc_slot[32];
    char audio[1024];
    char audio_test_status[96];
    char wifi_list[1024];
    char notice[160];
    char input_names[256];
    uint32_t revision;
} hw_snapshot_t;

typedef void (*hw_key_cb_t)(unsigned code, int value);
typedef void (*hw_swipe_cb_t)(lv_dir_t dir, int32_t down_x, int32_t down_y, int32_t dx, int32_t dy);

int  hw_init(bool smoke, hw_key_cb_t callback);
void hw_shutdown(void);
void hw_poll_input(void);
void hw_pointer_read(lv_indev_t *indev, lv_indev_data_t *data);
void hw_touch_set_swipe_cb(hw_swipe_cb_t cb);
void hw_touch_arb_feed(lv_indev_t *indev, lv_indev_data_t *data);
void hw_touch_arb_reset(void);
bool hw_touch_arb_is_dragging(void);
void hw_snapshot(hw_snapshot_t *out);
void hw_refresh(void);
uint32_t hw_millis(void);
uint32_t hw_last_activity_ms(void);
void hw_touch_activity(void);

/* Deep-link route argument passed from Notifications -> target App/Subpage */
void hw_route_set_arg(const char *arg);
bool hw_route_take_arg(char *out, size_t sz);

/* Display & Backlight */
bool hw_set_brightness(int percent);
bool hw_screen_sleep(bool sleep);
bool hw_is_asleep(void);
/* Call on the UI thread before LVGL dispatch. Wake callback runs here, never
 * from input/worker callbacks; attach Watch Face bloom with this hook. */
typedef void (*hw_wake_cb_t)(void);
void hw_screen_set_wake_cb(hw_wake_cb_t cb);
void hw_screen_tick(uint32_t now_ms);
bool hw_screen_filter_touch(int x, int y, bool down, uint32_t now_ms);
/* Deterministic host-only injection through the same USB snapshot path. */
void hw_usb_set_test_online(bool online);
int hw_screen_test_backlight(void);
unsigned hw_test_haptic_count(void);

/* Haptics & LEDs (direct evdev FF_RUMBLE + sogou-led-haptic) */
bool hw_haptic_ms(uint16_t duration_ms, uint16_t strength);
bool hw_haptic_force_ms(uint16_t duration_ms, uint16_t strength); /* ignores silent mode for boot/shutdown */
void hw_haptic_tap(void);
void hw_haptic_confirm(void);
void hw_haptic_mark(void);
void hw_led_state(const char *state); /* idle|sleep|recording|paused|bt_mic|charging */
void hw_set_led_effects_enabled(bool enabled);
void hw_set_power_saver(bool enabled);

/* Audio & Volume (Headphone 31-step prioritized BEFORE DAC HPMIX) */
void hw_volume_set(int percent);
void hw_set_sound_mode(hw_sound_mode_t mode);
void hw_audio_list(void);
void hw_audio_beep(void);
void hw_audio_rec_play(void);

typedef struct {
    char mode[24];          /* auto, directional, conference, music_live */
    unsigned sample_rate; /* 96000 (default), 48000, 16000; WAV is 24-bit */
    bool dual_save;         /* companion unprocessed eight-channel .raw8.wav */
} hw_rec_config_t;
void hw_rec_config_get(hw_rec_config_t *out);
bool hw_rec_config_save(const hw_rec_config_t *config);

/* DSP Recorder (--mode, --rate, --raw-out, telemetry + SIGHUP mark) */
void hw_rec_start(void);
void hw_rec_pause(void);
void hw_rec_resume(void);
void hw_rec_stop(void);
void hw_rec_mark(void);
void hw_rec_toggle_nr(void);
void hw_rec_set_mode(const char *mode);
void hw_rec_set_test_doa(float deg, float conf);
bool hw_rec_poll_telemetry(hw_dsp_telemetry_t *out);

/* Recordings Library (/data/recordings WAV files + playback via plughw:0,0) */
int  hw_recordings_scan(hw_recording_item_t *items, int max_items);
bool hw_playback_start(const char *wav_path);
void hw_playback_stop(void);
bool hw_playback_is_active(char *out_path, size_t size);
bool hw_recording_delete(const char *wav_path);

/* Bluetooth Mic & Presenter Mode 2 */
void hw_bt_mic_cmd(const char *cmd); /* start|stop|toggle-nr|pair|status */
void hw_bt_mic_refresh(void);
bool hw_mode2_set(bool active);
bool hw_mode2_get(void);

/* Battery Protection (/var/lib/sogou/battery.json) */
bool hw_battery_cfg_load(hw_battery_cfg_t *out);
bool hw_battery_cfg_save(const hw_battery_cfg_t *cfg);

/* Connectivity, USB Gadget & Power */
void hw_wifi_scan(void);
void hw_wifi_set_enabled(bool enabled);
int  hw_wifi_get_networks(hw_wifi_net_t *out, int max_count);
void hw_wifi_connect(const char *ssid, const char *password);
void hw_wifi_get_detail(hw_wifi_detail_t *out);
void hw_wifi_disconnect(void);
void hw_wifi_forget(const char *ssid);
void hw_wifi_set_mac_mode(const char *ssid, const char *mode); /* permanent | random */
void hw_bt_set_enabled(bool enabled);
void hw_bt_set_discoverable(bool enabled);
void hw_usb_set_mode(const char *mode_id);
void hw_usb_get_mode_id(char *out, size_t sz);
void hw_power_action(hw_power_cmd_t cmd);
void hw_post_notice(const char *text);

/* =========================================================================
 * 5. Modular Hot-Upgradable App Plugin ABI (SOGOU_APP_API_VERSION = 1)
 * ========================================================================= */

typedef struct SogouAppHost {
    uint32_t api_version;
    void (*exit_to_home)(void);
    void (*exit_to_launcher)(void);
    void (*notify)(const char *title, const char *body);
    bool (*open_app)(const char *app_id);
    void (*set_palette)(m3_palette_id_t palette);
    void (*request_power)(hw_power_cmd_t cmd);
    bool (*is_smoke_mode)(void);
} SogouAppHost;

typedef struct SogouAppDescriptor {
    uint32_t api_version;
    const char *id;         /* e.g. "recorder", "library", "bt-mic", "settings" */
    const char *title;      /* e.g. "录音机" */
    const char *icon_glyph; /* M3_ICON_* UTF-8 string */
    void *(*on_create)(lv_obj_t *root, const SogouAppHost *host);
    void  (*on_destroy)(void *ctx);
    bool  (*on_key)(void *ctx, unsigned code, int value); /* returns true if consumed */
    void  (*on_tick)(void *ctx, uint32_t now_ms);
} SogouAppDescriptor;

/* Every app plugin .so MUST export this symbol */
typedef const SogouAppDescriptor *(*sogou_app_entry_fn)(void);
#define SOGOU_APP_ENTRY_SYMBOL "sogou_app_entry"

/* Extended SogouOS 1.0 hardware/service contracts. All calls are host-safe:
 * smoke mode changes in-memory state without touching hardware/service files. */
#define SOGOU_OS_NAME "SogouOS 1.0"
#ifndef SOGOU_BUILD_ID
#define SOGOU_BUILD_ID "SE1A.unversioned"
#endif

typedef struct {
    uint64_t recordings_bytes, system_bytes, other_bytes, free_bytes, total_bytes;
    bool valid;
} hw_storage_info_t;
typedef struct {
    char os_name[64], build_id[64], kernel_ver[160], serial[64], ota_repo[160];
    char base_system[96];
} hw_build_info_t;
typedef struct {
    char wifi_ip[64], wifi_mac[32], bt_mac[32], rauc_slot[32];
    uint64_t uptime_sec;
} hw_identifiers_t;
typedef struct {
    char state[32], latest_build[64], notes[2048], message[256];
    int progress_pct;
} hw_ota_status_t;
typedef struct {
    bool pending;
    char mac[32], name[128], passkey[7];
} hw_bt_pair_request_t;
typedef struct {
    char function[16]; /* charge | mtp | audio */
    bool adb;
} hw_usb_config_t;
typedef struct {
    int est_remain_min; /* -1 if unavailable */
    int charge_limit_pct;
    bool smooth_charge, power_save;
} hw_battery_info_t;
typedef struct {
    char mac[32], name[128];
    bool connected;
    bool paired;
} hw_bt_device_t;

bool hw_pin_is_set(void);
bool hw_pin_verify(const char *pin);
bool hw_pin_set(const char *pin);
void hw_haptic_rec(void);
void hw_haptic_double(void);
void hw_haptic_power(void);
/* Called on UI thread before LVGL dispatch; return true to claim a drag.
 * release=true always arrives for claimed drags, including cancelled drags. */
typedef bool (*hw_drag_cb_t)(int32_t start_x, int32_t start_y,
                             int32_t dx, int32_t dy, bool release);
void hw_touch_set_drag_cb(hw_drag_cb_t cb);
void hw_usb_get_config(hw_usb_config_t *out);
void hw_usb_set_function(const char *function);
void hw_usb_set_adb(bool enabled);
void hw_bt_set_pair_mode(bool enabled);
void hw_bt_connect(const char *mac);
void hw_bt_disconnect(const char *mac);
void hw_bt_remove(const char *mac);
int hw_bt_get_devices(hw_bt_device_t *out, int max_count);
void hw_bt_get_pair_request(hw_bt_pair_request_t *out);
/* Host stress fixture only; ignored on the device. NULL clears the request. */
void hw_bt_set_test_pair_request(const hw_bt_pair_request_t *request);
bool hw_bt_reply_passkey(const char *mac, bool accept);
void hw_presenter_set_active(bool active);
bool hw_presenter_is_active(void);
void hw_storage_get(hw_storage_info_t *out);
void hw_battery_get_info(hw_battery_info_t *out);
bool hw_battery_set_limit(int pct);
bool hw_battery_set_smooth(bool enabled);
void hw_time_set_ntp(bool enabled);
bool hw_time_get_ntp(void);
bool hw_time_set_manual(int year, int month, int day, int hour, int minute);
void hw_build_get_info(hw_build_info_t *out);
void hw_identifiers_get(hw_identifiers_t *out);
void hw_ota_get_status(hw_ota_status_t *out);
void hw_ota_check(void);
void hw_ota_install(void);
bool hw_ssh_is_enabled(void);
/* Returns true once the preference was saved and the service change queued. */
bool hw_ssh_set_enabled(bool enable);
/* Requests a reboot into Minimal Mode. Refuses while recording. */
void hw_enter_minimal_mode(void);
bool hw_minimal_is_switching(void);

#ifdef __cplusplus
}
#endif

#endif /* SOGOU_APP_SDK_H */
