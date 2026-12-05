#ifndef HW_HAL_H
#define HW_HAL_H
#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    HW_MIC_VOICE_NR = 0,   /* 人声降噪 · 8麦 (voice-nr) */
    HW_MIC_DIR_2MIC = 1,   /* 顶部双指向 · AC107 (directional) */
    HW_MIC_ARRAY_6MIC = 2, /* 360° 全向 · 6麦 (conference) */
    HW_MIC_HIRES = 3       /* Hi-Res · 96kHz 24bit (hires) */
} hw_mic_mode_t;

typedef enum {
    HW_REC_IDLE = 0,
    HW_REC_RECORDING = 1,
    HW_REC_PAUSED = 2
} hw_rec_state_t;

typedef struct {
    int battery;
    int battery_ma;
    int brightness;
    int volume;
    int cpu_mhz;
    int mic_peak;
    int last_test_peak;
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
    bool asleep;
    bool suspend_busy;
    bool volume_pending;
    bool audio_test_busy;
    hw_rec_state_t rec_state;
    hw_mic_mode_t mic_mode;
    uint32_t rec_elapsed_ms;
    uint32_t wake_count;
    char battery_status[32];
    char os[96];
    char kernel[96];
    char hostname[64];
    char ip[64];
    char wifi_ssid[64];
    char usb_mode[80];
    char rauc_slot[32];
    char audio[1600];
    char audio_test_status[96];
    char last_rec_file[128];
    char wifi_list[1024];
    char notice[160];
    char input_names[256];
    uint32_t revision;
} hw_snapshot_t;

typedef void (*hw_key_cb_t)(unsigned code, int value);

int hw_init(bool smoke, hw_key_cb_t callback);
void hw_shutdown(void);
void hw_poll_input(void);
void hw_pointer_read(lv_indev_t *indev, lv_indev_data_t *data);
void hw_snapshot(hw_snapshot_t *out);
void hw_refresh(void);

bool hw_set_brightness(int percent);
bool hw_screen_sleep(bool sleep);
bool hw_is_asleep(void);

bool hw_set_rgb(int red, int green, int blue);
bool hw_set_record_led(bool enabled);
bool hw_set_record_led_level(int level_0_to_255);
bool hw_haptic(void);

void hw_volume_set(int percent);
void hw_audio_list(void);
void hw_audio_beep(void);
void hw_audio_rec_play(void);

void hw_rec_set_mic_mode(hw_mic_mode_t mode);
void hw_rec_start(void);
void hw_rec_pause(void);
void hw_rec_resume(void);
void hw_rec_stop(void);

void hw_wifi_scan(void);
void hw_wifi_set_enabled(bool enabled);
void hw_bt_set_enabled(bool enabled);
void hw_power_action(int action);
uint32_t hw_millis(void);
#endif
