#include "sogou_app_sdk.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <ifaddrs.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/netlink.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BACKLIGHT_DIR     "/sys/class/backlight/backlight/"
#define DSP_STATUS_PATH   "/run/sogou/dsp_status.json"
#define DOA_STATUS_PATH   "/run/sogou/doa_status.json"
#define SOUND_MODE_PATH   "/run/sogou/sound_mode"
#define UI_PREFS_PATH     "/var/lib/sogou/ui_prefs.json"
#define MODE2_FLAG_PATH   "/run/sogou/mode2_active"
#define USB_MODE_PATH     "/run/sogou/usb_mode"
#define USB_FUNCS_PATH    "/run/sogou/usb_functions"
#define BT_MIC_STATE_PATH "/run/sogou/bt_mic_state.json"
#define BATT_CFG_VAR      "/var/lib/sogou/battery.json"
#define BATT_CFG_ETC      "/etc/sogou/battery.json"
#define REC_CFG_PATH      "/var/lib/sogou/recorder.json"
#define BATT_SYSFS        "/sys/class/power_supply/battery/"
#define LED_SYSFS         "/sys/class/leds/"
#define BT_MIC_BIN        "/usr/local/sbin/sogou-bt-mic"
#define BT_CTL_BIN        "/usr/local/sbin/sogou-bt-ctl"
#define WIFI_CTL_BIN      "/usr/local/sbin/sogou-wifi-ctl"
#define OTA_BIN           "/usr/local/sbin/sogou-ota"
#define SSH_ENABLED_PATH  "/var/lib/sogou/ssh_enabled"
#define SSH_CTL_BIN       "/usr/local/sbin/sogou-ssh-ctl"
#define MINIMAL_MODE_BIN  "/usr/local/sbin/sogou-mode-switch"
#define USB_GADGET_BIN    "/usr/local/sbin/sogou-usb-gadget"
#define REC_DIR_PRIMARY   "/data/recordings"
#define REC_DIR_LEGACY    "/data/Sogou-E1/Recordings"

#define BITS_PER_WORD (8 * sizeof(unsigned long))
#define BIT_WORDS(n) (((n) + BITS_PER_WORD - 1) / BITS_PER_WORD)
#define HAS_BIT(a, b) (((a)[(b) / BITS_PER_WORD] >> ((b) % BITS_PER_WORD)) & 1UL)

enum {
    JOB_STATS      = 1u << 0,
    JOB_AUDIO      = 1u << 1,
    JOB_WIFI       = 1u << 2,
    JOB_VOLUME     = 1u << 3,
    JOB_BEEP       = 1u << 4,
    JOB_REC_PLAY   = 1u << 5,
    JOB_POWER      = 1u << 6,
    JOB_WIFI_TOG   = 1u << 7,
    JOB_BT_TOG     = 1u << 8,
    JOB_BT_MIC     = 1u << 10,
    JOB_WIFI_CONN  = 1u << 11,
    JOB_BT_DISC    = 1u << 12,
    JOB_USB_MODE   = 1u << 13,
    JOB_MARK_TICK2 = 1u << 14,
    JOB_CONTROL    = 1u << 15,
    JOB_SSH        = 1u << 16,
    JOB_MINIMAL    = 1u << 17,
    JOB_WIFI_ACTION = 1u << 18
};

typedef struct {
    int fd;
    bool touch, mt, tracking, contact, dropped, has_btn_touch;
    int slot, xmin, xmax, ymin, ymax;
} input_device_t;

typedef struct { int x, y; bool down; } touch_point_t;

static input_device_t devices[32];
static int device_count = 0;
static int vibrator_fd = -1;
static int effect_id = -1;
static int backlight_max = 255;
static bool smoke_mode = false;
static bool sleeping = false;
static atomic_bool wake_touch = false;
static hw_wake_cb_t wake_callback;
static bool wake_pending, ramp_active, ramp_started;
static uint32_t ramp_start_ms;
static unsigned ramp_step, test_haptic_count;
static int backlight_level;
static int brightness_saved = 78;
static int brightness_before_saver = 78;
static int desired_volume = 75;
static hw_power_cmd_t pending_power_cmd = HW_POWER_REBOOT;
static bool desired_wifi_en = true;
static bool desired_bt_en = false;
static bool desired_bt_disc = false;
static char desired_led_state[32] = "idle";
static char charging_led_state[32] = "idle";
static char desired_bt_mic_cmd[32] = "";
static char desired_wifi_ssid[64] = "";
static char desired_wifi_pass[128] = "";
static char desired_usb_mode[24] = "composite";
static char desired_rec_mode[24] = "auto";
static unsigned desired_rec_rate = 96000;
static bool desired_rec_dual_save;
static char route_arg[64] = "";
static hw_wifi_net_t wifi_nets[HW_MAX_WIFI_NETS];
static int wifi_net_count = 0;
static hw_wifi_detail_t wifi_detail;
static char wifi_profile_uuid[40];
typedef struct {
    char action[16], ssid[64], mode[16];
} wifi_action_t;
static wifi_action_t wifi_actions[8];
static unsigned wifi_action_read, wifi_action_write;
static touch_point_t slots[16], pointer_pt, queue[128];
static unsigned qread = 0, qwrite = 0;
static bool pointer_reset_pending;
static hw_key_cb_t key_callback = NULL;
static hw_swipe_cb_t swipe_callback = NULL;
static hw_drag_cb_t drag_callback;
static atomic_uint last_activity_ms = 0;
static atomic_uint ignore_power_key_until_ms = 0;
static atomic_bool pointer_down = false;
static atomic_bool suspend_input_paused = false;
static pthread_mutex_t input_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t prefs_mutex = PTHREAD_MUTEX_INITIALIZER;
static hw_ui_prefs_t ui_prefs;

/* Bulletproof OS-level Touch Input Arbitrator state */
typedef struct {
    bool active;
    int32_t down_x;
    int32_t down_y;
    int32_t cur_x;
    int32_t cur_y;
    int32_t max_dist_sq;
    bool is_dragging;
    bool suppressed;
    bool slider_capture;
    bool on_scrollable;
    bool drag_claimed;
} touch_arb_state_t;

static touch_arb_state_t touch_arb;

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t haptic_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t led_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t battery_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t power_stats_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t audio_mutex = PTHREAD_MUTEX_INITIALIZER;
static char applied_led_state[32];
static pthread_cond_t condition = PTHREAD_COND_INITIALIZER;
static pthread_cond_t volume_condition = PTHREAD_COND_INITIALIZER;
static pthread_cond_t led_condition = PTHREAD_COND_INITIALIZER;
static pthread_t worker, volume_worker, rec_worker, led_worker, stats_worker;
static int stats_stop_fd = -1;
static atomic_bool stopping = false;
static atomic_bool rec_stop_flag = false;
static atomic_bool rec_pause_flag = false;
static atomic_int dsp_child_pid = -1;
static atomic_int play_child_pid = -1;
static char play_active_path[256] = "";
static bool worker_started = false, volume_worker_started = false, rec_worker_started = false;
static bool led_worker_started, led_requested;
static bool volume_requested = false;
static unsigned jobs = 0;
static hw_snapshot_t state;
typedef struct {
    char bin[96], arg1[64], arg2[96];
    int timeout_ms;
} control_command_t;
static control_command_t control_queue[32];
static unsigned control_read, control_write;
static hw_usb_config_t usb_config = { .function = "charge", .adb = false };
static unsigned usb_config_pending;
static int battery_full_uah = -1;
static int battery_empty_seconds = -1;
static hw_bt_pair_request_t test_pair_request;
static char bt_adapter_mac[32];
static hw_bt_device_t bt_devices[32];
static int bt_device_count;
static bool presenter_active, time_ntp = true;
static bool ssh_default_enabled, desired_ssh_enabled, minimal_switching;
static int ssh_service_state = -1;

uint32_t hw_millis(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

void hw_touch_activity(void)
{
    atomic_store(&last_activity_ms, hw_millis());
}

uint32_t hw_last_activity_ms(void)
{
    return atomic_load(&last_activity_ms);
}

static int clamp_i(int value, int low, int high)
{
    return value < low ? low : (value > high ? high : value);
}

static void ensure_dir(const char *path)
{
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for(char *p = tmp + 1; *p; p++) {
        if(*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static bool read_text(const char *path, char *text, size_t size)
{
    FILE *file = fopen(path, "r");
    if(!file) return false;
    bool ok = fgets(text, (int)size, file) != NULL;
    fclose(file);
    if(ok) text[strcspn(text, "\r\n")] = 0;
    return ok;
}

static int read_int(const char *path, int fallback)
{
    char text[64];
    return read_text(path, text, sizeof(text)) ? (int)strtol(text, NULL, 10) : fallback;
}

static bool read_ssh_preference(bool *enabled)
{
    char value[16];
    if(!read_text(SSH_ENABLED_PATH, value, sizeof(value))) return false;
    if(strcmp(value, "1") == 0 || strcmp(value, "on") == 0) *enabled = true;
    else if(strcmp(value, "0") == 0 || strcmp(value, "off") == 0) *enabled = false;
    else return false;
    return true;
}

static bool ssh_build_default(void)
{
    if(smoke_mode) return true; /* Host fixture models the userdebug build. */
    FILE *f = fopen("/etc/sogou/build.prop", "r");
    if(!f) return false;
    char line[256];
    bool debug = false;
    while(fgets(line, sizeof(line), f)) {
        static const char key[] = "ro.sogou.build.type=";
        if(strncmp(line, key, sizeof(key) - 1) != 0) continue;
        line[strcspn(line, "\r\n")] = 0;
        debug = strcmp(line + sizeof(key) - 1, "userdebug") == 0;
        break;
    }
    fclose(f);
    return debug;
}

static bool write_int(const char *path, int value)
{
    if(smoke_mode) return true;
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if(fd < 0) return false;
    char text[24];
    int len = snprintf(text, sizeof(text), "%d\n", value);
    bool ok = write(fd, text, (size_t)len) == len;
    close(fd);
    return ok;
}

static bool write_text_atomic(const char *path, const char *text)
{
    if(smoke_mode) return true;
    char dir[256];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if(slash && slash != dir) {
        *slash = 0;
        ensure_dir(dir);
    }
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.%d.tmp", path, (int)getpid());
    mode_t mode = strcmp(path, UI_PREFS_PATH) == 0 ? 0600 : 0644;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if(fd < 0) return false;
    size_t len = strlen(text);
    bool ok = (write(fd, text, len) == (ssize_t)len);
    if(ok) ok = fsync(fd) == 0;
    close(fd);
    if(ok && rename(tmp, path) != 0) ok = false;
    if(ok && slash) {
        int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if(dfd >= 0) { ok = fsync(dfd) == 0; close(dfd); }
    }
    if(!ok) unlink(tmp);
    return ok;
}

static bool write_sysfs_text(const char *path, const char *text)
{
    if(smoke_mode) return true;
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if(fd < 0) return false;
    size_t len = strlen(text);
    bool ok = write(fd, text, len) == (ssize_t)len;
    close(fd);
    return ok;
}

static const char *find_dsp_binary(void)
{
    static const char *candidates[] = {
        "/opt/sogou/bin/sogou-audio-dsp",
        "/opt/sogou/sogou-audio-dsp"
    };
    for(size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        if(access(candidates[i], X_OK) == 0) return candidates[i];
    }
    return NULL;
}

void hw_post_notice(const char *text)
{
    pthread_mutex_lock(&mutex);
    snprintf(state.notice, sizeof(state.notice), "%s", text ? text : "");
    state.revision++;
    pthread_mutex_unlock(&mutex);
}

static void schedule(unsigned job)
{
    if(smoke_mode) return;
    pthread_mutex_lock(&mutex);
    if(job == JOB_VOLUME) {
        volume_requested = true;
        pthread_cond_signal(&volume_condition);
    } else {
        jobs |= job;
        pthread_cond_signal(&condition);
    }
    pthread_mutex_unlock(&mutex);
}

static int run_command(char *const argv[], char *output, size_t size, unsigned timeout)
{
    int pipes[2];
    if(size) output[0] = 0;
    if(pipe2(pipes, O_CLOEXEC) < 0) return -1;
    pid_t child = fork();
    if(child == 0) {
        setpgid(0, 0);
        dup2(pipes[1], STDOUT_FILENO);
        dup2(pipes[1], STDERR_FILENO);
        int null_fd = open("/dev/null", O_RDONLY);
        if(null_fd >= 0) {
            dup2(null_fd, STDIN_FILENO);
            if(null_fd > 2) close(null_fd);
        }
        close(pipes[0]);
        close(pipes[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(pipes[1]);
    if(child < 0) { close(pipes[0]); return -1; }
    setpgid(child, child);
    fcntl(pipes[0], F_SETFL, O_NONBLOCK);
    size_t used = 0;
    int status = 0;
    uint32_t start = hw_millis();
    for(;;) {
        char buffer[512];
        ssize_t count;
        while((count = read(pipes[0], buffer, sizeof(buffer))) > 0) {
            for(ssize_t i = 0; i < count && used + 1 < size; i++) {
                unsigned char c = (unsigned char)buffer[i];
                output[used++] = (c == '\n' || c == '\t' || c >= 32) ? (char)c : ' ';
            }
        }
        if(size) output[used] = 0;
        pid_t result = waitpid(child, &status, WNOHANG);
        if(result == child) break;
        if(result < 0 && errno != EINTR) { status = -1; break; }
        if(atomic_load(&stopping) || hw_millis() - start >= timeout) {
            kill(-child, SIGKILL);
            while(waitpid(child, &status, 0) < 0 && errno == EINTR) {}
            close(pipes[0]);
            return -2;
        }
        struct pollfd pfd = { .fd = pipes[0], .events = POLLIN };
        poll(&pfd, 1, 25);
    }
    char buffer[512];
    ssize_t count;
    while((count = read(pipes[0], buffer, sizeof(buffer))) > 0) {
        for(ssize_t i = 0; i < count && used + 1 < size; i++) {
            unsigned char c = (unsigned char)buffer[i];
            output[used++] = (c == '\n' || c == '\t' || c >= 32) ? (char)c : ' ';
        }
    }
    if(size) output[used] = 0;
    close(pipes[0]);
    return status >= 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int run_shell(const char *script, char *output, size_t size, unsigned timeout)
{
    char *argv[] = { "/bin/sh", "-c", (char *)script, NULL };
    return run_command(argv, output, size, timeout);
}

static bool systemd_running(void)
{
    return access("/run/systemd/system", F_OK) == 0;
}

static int ssh_service_toggle(bool enabled, char *output, size_t size)
{
    if(access(SSH_CTL_BIN, X_OK) == 0) {
        char *argv[] = { SSH_CTL_BIN, enabled ? "enable" : "disable", NULL };
        return run_command(argv, output, size, 12000);
    }
    if(systemd_running()) {
        char *argv[] = { "/bin/systemctl", enabled ? "enable" : "disable",
                         "--now", "ssh.service", NULL };
        return run_command(argv, output, size, 12000);
    }
    char *argv[] = { "/usr/bin/s6-svc", enabled ? "-u" : "-d", "/run/service/sshd", NULL };
    return run_command(argv, output, size, 12000);
}

static int system_power(hw_power_cmd_t command, char *output, size_t size)
{
    if(command == HW_POWER_LOADER) {
        char *argv[] = { "/sbin/reboot", "loader", NULL };
        return run_command(argv, output, size, 5000);
    }
    if(systemd_running()) {
        char *argv[] = { "/bin/systemctl", "--no-block",
                         command == HW_POWER_POWEROFF ? "poweroff" : "reboot", NULL };
        return run_command(argv, output, size, 5000);
    }
    char *argv[] = { command == HW_POWER_POWEROFF ? "/sbin/poweroff" : "/sbin/reboot", NULL };
    return run_command(argv, output, size, 5000);
}

/* =========================================================================
 * Lightweight JSON helpers
 * ========================================================================= */

static bool json_get_double(const char *buf, const char *key, double *out)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(buf, pat);
    if(!p) return false;
    p += strlen(pat);
    while(*p == ' ' || *p == '\t') p++;
    char *end = NULL;
    double v = strtod(p, &end);
    if(end == p) return false;
    *out = v;
    return true;
}

static bool json_get_bool(const char *buf, const char *key, bool *out)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(buf, pat);
    if(!p) return false;
    p += strlen(pat);
    while(*p == ' ' || *p == '\t') p++;
    if(strncmp(p, "true", 4) == 0) { *out = true; return true; }
    if(strncmp(p, "false", 5) == 0) { *out = false; return true; }
    return false;
}

static int json_hex4(const char *p)
{
    int cp = 0;
    for(int i = 0; i < 4; i++) {
        unsigned char c = (unsigned char)p[i];
        int digit = c >= '0' && c <= '9' ? c - '0' :
                    c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                    c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if(digit < 0) return -1;
        cp = cp * 16 + digit;
    }
    return cp;
}

static bool json_get_str(const char *buf, const char *key, char *out, size_t out_sz)
{
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(buf, pat);
    if(!p) return false;
    p += strlen(pat);
    while(*p == ' ' || *p == '\t') p++;
    if(*p != '"') return false;
    p++;
    size_t n = 0;
    while(*p && *p != '"' && n + 1 < out_sz) {
        if(*p == '\\' && p[1]) {
            p++;
            if(*p == 'u') {
                int cp = json_hex4(p + 1);
                if(cp < 0) break;
                p += 5;
                if(cp >= 0xD800 && cp <= 0xDBFF && p[0] == '\\' && p[1] == 'u') {
                    int tail = json_hex4(p + 2);
                    if(tail >= 0xDC00 && tail <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + tail - 0xDC00;
                        p += 6;
                    }
                }
                if(cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
                unsigned len = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
                if(n + len >= out_sz) break;
                for(unsigned i = len - 1; i > 0; i--) {
                    out[n + i] = (char)(0x80 | (cp & 0x3F));
                    cp >>= 6;
                }
                static const unsigned char prefix[] = { 0, 0, 0xC0, 0xE0, 0xF0 };
                out[n] = (char)(prefix[len] | cp);
                n += len;
                continue;
            }
            if(*p == 'n') { out[n++] = '\n'; p++; continue; }
            if(*p == 'r') { out[n++] = '\r'; p++; continue; }
            if(*p == 't') { out[n++] = '\t'; p++; continue; }
            out[n++] = *p++;
            continue;
        }
        unsigned char lead = (unsigned char)*p;
        size_t len = lead < 0xC0 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
        if(n + len >= out_sz || strnlen(p, len) < len) break;
        memcpy(out + n, p, len);
        n += len;
        p += len;
    }
    out[n] = 0;
    return true;
}

static bool valid_pin(const char *pin)
{
    size_t n = strnlen(pin, 8);
    if(n == 0) return true;
    if(n < 4 || n > 6) return false;
    for(size_t i = 0; i < n; i++)
        if(pin[i] < '0' || pin[i] > '9') return false;
    return true;
}

void hw_ui_prefs_get(hw_ui_prefs_t *out)
{
    if(!out) return;
    pthread_mutex_lock(&mutex);
    *out = ui_prefs;
    pthread_mutex_unlock(&mutex);
}

bool hw_ui_prefs_save(const hw_ui_prefs_t *prefs)
{
    if(!prefs || !valid_pin(prefs->pin_code) ||
       prefs->sound_mode < HW_SOUND_RING || prefs->sound_mode > HW_SOUND_SILENT ||
       prefs->theme < 0 || prefs->theme >= M3_PALETTE_COUNT ||
       prefs->brightness < 1 || prefs->brightness > 100 ||
       prefs->haptic_level < 0 || prefs->haptic_level > 2 ||
       (prefs->auto_lock_sec != 15 && prefs->auto_lock_sec != 30 &&
        prefs->auto_lock_sec != 60 && prefs->auto_lock_sec != 120)) return false;
    char json[768];
    snprintf(json, sizeof(json),
             "{\n\"sound_mode\": %d,\n\"theme\": %d,\n\"brightness\": %d,\n"
             "\"haptic_level\": %d,\n\"key_haptic\": %s,\n\"rec_haptic\": %s,\n"
             "\"rec_tone\": %s,\n\"auto_lock_sec\": %d,\n"
             "\"never_lock_recording\": %s,\n\"show_battery_pct\": %s,\n"
             "\"pin_code\": \"%s\"\n}\n",
             prefs->sound_mode, prefs->theme, prefs->brightness, prefs->haptic_level,
             prefs->key_haptic ? "true" : "false", prefs->rec_haptic ? "true" : "false",
             prefs->rec_tone ? "true" : "false", prefs->auto_lock_sec,
             prefs->never_lock_recording ? "true" : "false",
             prefs->show_battery_pct ? "true" : "false", prefs->pin_code);
    pthread_mutex_lock(&prefs_mutex);
    bool ok = write_text_atomic(UI_PREFS_PATH, json);
    if(ok) {
        pthread_mutex_lock(&mutex);
        ui_prefs = *prefs;
        state.sound_mode = prefs->sound_mode;
        state.brightness = prefs->brightness;
        brightness_saved = prefs->brightness;
        state.revision++;
        pthread_mutex_unlock(&mutex);
        m3_theme_set_palette(prefs->theme);
        pthread_mutex_lock(&mutex);
        if(!sleeping && !ramp_active) {
            int raw = (prefs->brightness * backlight_max + 99) / 100;
            if(write_int(BACKLIGHT_DIR "brightness", raw)) backlight_level = raw;
        }
        pthread_mutex_unlock(&mutex);
        const char *mode = prefs->sound_mode == HW_SOUND_RING ? "ring\n" :
                           prefs->sound_mode == HW_SOUND_VIBRATE ? "vibrate\n" : "silent\n";
        write_text_atomic(SOUND_MODE_PATH, mode);
    }
    pthread_mutex_unlock(&prefs_mutex);
    if(!ok) hw_post_notice("无法保存界面偏好");
    return ok;
}

static void load_ui_prefs(void)
{
    ui_prefs = (hw_ui_prefs_t){
        .sound_mode = HW_SOUND_RING, .theme = M3_PALETTE_PIXEL_BLUE,
        .brightness = 78, .haptic_level = 0, .key_haptic = true,
        .rec_haptic = true, .rec_tone = true, .auto_lock_sec = 30,
        .never_lock_recording = true, .show_battery_pct = true, .pin_code = ""
    };
    if(!smoke_mode) {
        FILE *f = fopen(UI_PREFS_PATH, "r");
        if(f) {
            char buf[1024];
            size_t n = fread(buf, 1, sizeof(buf) - 1, f);
            fclose(f);
            buf[n] = 0;
            double v;
            if(json_get_double(buf, "sound_mode", &v) && v >= 0 && v <= 2)
                ui_prefs.sound_mode = (hw_sound_mode_t)v;
            if(json_get_double(buf, "theme", &v) && v >= 0 && v < M3_PALETTE_COUNT)
                ui_prefs.theme = (m3_palette_id_t)v;
            if(json_get_double(buf, "brightness", &v) && v >= 1 && v <= 100)
                ui_prefs.brightness = (int)v;
            if(json_get_double(buf, "haptic_level", &v) && v >= 0 && v <= 2)
                ui_prefs.haptic_level = (int)v;
            if(json_get_double(buf, "auto_lock_sec", &v) && (v == 15 || v == 30 || v == 60 || v == 120))
                ui_prefs.auto_lock_sec = (int)v;
            json_get_bool(buf, "key_haptic", &ui_prefs.key_haptic);
            json_get_bool(buf, "rec_haptic", &ui_prefs.rec_haptic);
            json_get_bool(buf, "rec_tone", &ui_prefs.rec_tone);
            json_get_bool(buf, "never_lock_recording", &ui_prefs.never_lock_recording);
            json_get_bool(buf, "show_battery_pct", &ui_prefs.show_battery_pct);
            char pin[16] = "";
            if(json_get_str(buf, "pin_code", pin, sizeof(pin)) && strlen(pin) <= 6 && valid_pin(pin))
                memcpy(ui_prefs.pin_code, pin, strlen(pin) + 1);
        }
    }
    state.sound_mode = ui_prefs.sound_mode;
    state.brightness = brightness_saved = ui_prefs.brightness;
    m3_theme_set_palette(ui_prefs.theme);
    if(!smoke_mode) {
        const char *mode = ui_prefs.sound_mode == HW_SOUND_RING ? "ring\n" :
                           ui_prefs.sound_mode == HW_SOUND_VIBRATE ? "vibrate\n" : "silent\n";
        write_text_atomic(SOUND_MODE_PATH, mode);
    }
}

/* =========================================================================
 * Haptics & LEDs
 * ========================================================================= */

static void discover_vibrator(void)
{
    glob_t paths = {0};
    if(glob("/dev/input/event*", 0, NULL, &paths) == 0) {
        for(size_t i = 0; i < paths.gl_pathc; i++) {
            int fd = open(paths.gl_pathv[i], O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if(fd < 0) continue;
            unsigned long bits[BIT_WORDS(FF_CNT)] = {0};
            if(ioctl(fd, EVIOCGBIT(EV_FF, sizeof(bits)), bits) >= 0 && HAS_BIT(bits, FF_RUMBLE)) {
                vibrator_fd = fd;
                break;
            }
            close(fd);
        }
    }
    globfree(&paths);
}

bool hw_haptic_force_ms(uint16_t duration_ms, uint16_t strength)
{
    if(smoke_mode) { test_haptic_count++; return true; }
    pthread_mutex_lock(&haptic_mutex);
    /* Early UI can precede the vibrator's evdev registration. Retry only that
     * device on demand, without duplicating the touch/key descriptors. */
    if(vibrator_fd < 0) discover_vibrator();
    bool ok = false;
    if(vibrator_fd >= 0) {
        struct ff_effect effect;
        memset(&effect, 0, sizeof(effect));
        effect.type = FF_RUMBLE;
        effect.id = (int16_t)effect_id;
        effect.u.rumble.strong_magnitude = strength;
        effect.u.rumble.weak_magnitude = strength;
        effect.replay.length = duration_ms;
        if(ioctl(vibrator_fd, EVIOCSFF, &effect) == 0) {
            effect_id = effect.id;
            struct input_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = EV_FF;
            ev.code = (uint16_t)effect_id;
            ev.value = 1;
            ok = (write(vibrator_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev));
        }
    }
    pthread_mutex_unlock(&haptic_mutex);
    return ok;
}

bool hw_haptic_ms(uint16_t duration_ms, uint16_t strength)
{
    pthread_mutex_lock(&mutex);
    hw_sound_mode_t sm = state.sound_mode;
    int level = ui_prefs.haptic_level;
    pthread_mutex_unlock(&mutex);
    if(sm == HW_SOUND_SILENT) return false;
    /* On/off ERM: a 20ms base tap becomes an unmistakable 20/42/80ms. */
    static const unsigned scale[3] = { 100, 210, 400 };
    unsigned duration = clamp_i((int)((unsigned)duration_ms * scale[level] / 100u), 20, 95);
    return hw_haptic_force_ms((uint16_t)duration, strength);
}

void hw_haptic_tap(void)
{
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    if(prefs.key_haptic) hw_haptic_ms(20, 0xC000);
}
void hw_haptic_confirm(void) { hw_haptic_ms(35, 0xC000); }
void hw_haptic_rec(void)
{
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    if(prefs.rec_haptic) hw_haptic_ms(35, 0xC000);
    if(prefs.rec_tone && prefs.sound_mode == HW_SOUND_RING) hw_audio_beep();
}
void hw_haptic_double(void)
{
    hw_haptic_ms(22, 0xC000);
    schedule(JOB_MARK_TICK2);
}
void hw_haptic_power(void) { hw_haptic_ms(40, 0xC000); }
void hw_haptic_mark(void)
{
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    if(prefs.rec_haptic) hw_haptic_ms(24, 0xC000);
}

static bool led_write(const char *name, int brightness, const char *pattern)
{
    char path[128];
    snprintf(path, sizeof(path), LED_SYSFS "%s/trigger", name);
    bool ok = write_sysfs_text(path, "none\n");
    snprintf(path, sizeof(path), LED_SYSFS "%s/brightness", name);
    if(!write_int(path, pattern ? 0 : brightness)) ok = false;
    if(pattern) {
        snprintf(path, sizeof(path), LED_SYSFS "%s/trigger", name);
        if(!write_sysfs_text(path, "pattern\n")) ok = false;
        snprintf(path, sizeof(path), LED_SYSFS "%s/repeat", name);
        if(!write_int(path, -1)) ok = false;
        snprintf(path, sizeof(path), LED_SYSFS "%s/hw_pattern", name);
        if(access(path, W_OK) != 0)
            snprintf(path, sizeof(path), LED_SYSFS "%s/pattern", name);
        if(!write_sysfs_text(path, pattern)) ok = false;
    }
    return ok;
}

static bool apply_led_state(const char *st)
{
    int red = 0, green = 0, blue = 0, key = 0;
    const char *red_pattern = NULL, *green_pattern = NULL, *key_pattern = NULL;
    if(strcmp(st, "recording") == 0) {
        red_pattern = "4 900 16 900 4 200\n";
        key_pattern = "40 900 255 900 40 200\n";
    }
    else if(strcmp(st, "paused") == 0 || strcmp(st, "recording_pause") == 0)
        key_pattern = "255 120 255 0 0 120 0 0 255 120 255 0 0 650 0 0\n";
    else if(strcmp(st, "bt_mic") == 0) blue = 16;
    else if(strcmp(st, "charging") == 0) {
        red_pattern = "16 900 48 900 16 400\n";
        green_pattern = "5 900 16 900 5 400\n";
    }
    else if(strcmp(st, "full") == 0) green = 28;
    else if(strcmp(st, "test") == 0) { red = 32; green = 24; blue = 32; key = 255; }
    else if(strcmp(st, "idle") != 0 && strcmp(st, "sleep") != 0) return false;

    pthread_mutex_lock(&led_mutex);
    if(strcmp(applied_led_state, st) == 0) {
        pthread_mutex_unlock(&led_mutex);
        return true;
    }
    bool ok = led_write("red", red, red_pattern);
    if(!led_write("green", green, green_pattern)) ok = false;
    if(!led_write("blue", blue, NULL)) ok = false;
    if(!led_write("key_led", key, key_pattern)) ok = false;
    if(ok) snprintf(applied_led_state, sizeof(applied_led_state), "%s", st);
    pthread_mutex_unlock(&led_mutex);
    if(!ok) fprintf(stderr, "sogou: LED state %s could not be applied\n", st);
    return ok;
}

static void refresh_charging_led(void)
{
    char status[32] = "";
    bool online = read_int("/sys/class/power_supply/ac/online", 0) == 1 ||
                  read_int("/sys/class/power_supply/usb/online", 0) == 1;
    read_text(BATT_SYSFS "status", status, sizeof(status));
    int limit = read_int(BATT_SYSFS "charge_control_end_threshold", 90);
    int capacity = read_int(BATT_SYSFS "capacity", -1);
    const char *st = online && (strcmp(status, "Full") == 0 || capacity >= limit) ? "full" :
                     online && strcmp(status, "Charging") == 0 ? "charging" : "idle";
    pthread_mutex_lock(&mutex);
    snprintf(charging_led_state, sizeof(charging_led_state), "%s", st);
    led_requested = true;
    pthread_cond_signal(&led_condition);
    pthread_mutex_unlock(&mutex);
}

/* UI callbacks only publish state. A dedicated thread owns every normal LED
 * sysfs write, so a slow AW2015 I2C transfer cannot block LVGL or snapshots. */
static void *led_main(void *unused)
{
    (void)unused;
    while(!atomic_load(&stopping)) {
        char effect[32];
        pthread_mutex_lock(&mutex);
        while(!led_requested && !atomic_load(&stopping))
            pthread_cond_wait(&led_condition, &mutex);
        led_requested = false;
        const char *st = sleeping || !state.led_effects_enabled ? "sleep" :
                         strcmp(desired_led_state, "idle") == 0 ? charging_led_state :
                         desired_led_state;
        snprintf(effect, sizeof(effect), "%s", st);
        pthread_mutex_unlock(&mutex);
        if(atomic_load(&stopping)) break;
        apply_led_state(effect);
    }
    return NULL;
}

void hw_led_state(const char *st)
{
    if(!st || !st[0]) return;
    pthread_mutex_lock(&mutex);
    snprintf(desired_led_state, sizeof(desired_led_state), "%s", st);
    led_requested = true;
    pthread_cond_signal(&led_condition);
    pthread_mutex_unlock(&mutex);
}

void hw_set_led_effects_enabled(bool enabled)
{
    pthread_mutex_lock(&mutex);
    state.led_effects_enabled = enabled;
    state.revision++;
    led_requested = true;
    pthread_cond_signal(&led_condition);
    pthread_mutex_unlock(&mutex);
}

void hw_set_power_saver(bool enabled)
{
    pthread_mutex_lock(&mutex);
    bool changed = state.power_saver_enabled != enabled;
    if(enabled && changed) brightness_before_saver = brightness_saved;
    int restore = brightness_before_saver;
    state.power_saver_enabled = enabled;
    state.revision++;
    pthread_mutex_unlock(&mutex);
    if(changed) hw_set_brightness(enabled ? 1 : restore);
    hw_post_notice(enabled ? "已开启省电模式" : "已关闭省电模式");
}

/* =========================================================================
 * Battery Protection Config (/var/lib/sogou/battery.json)
 * ========================================================================= */

bool hw_battery_cfg_load(hw_battery_cfg_t *out)
{
    if(!out) return false;
    *out = (hw_battery_cfg_t){
        .charge_limit_pct = 90,
        .hysteresis_pct = 5,
        .smooth_charge = true,
        .low_power_pct = 15,
        .critical_shutdown_pct = 3,
        .critical_voltage_mv = 3450
    };
    if(smoke_mode) return true;

    const char *path = (access(BATT_CFG_VAR, R_OK) == 0) ? BATT_CFG_VAR : BATT_CFG_ETC;
    FILE *f = fopen(path, "r");
    if(!f) return false;
    char buf[1024];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;

    double v = 0;
    bool b = true;
    if(json_get_double(buf, "charge_limit_pct", &v)) {
        int lim = (int)llround(v);
        if(lim == 80 || lim == 90 || lim == 98 || lim == 100) out->charge_limit_pct = lim;
    }
    if(json_get_double(buf, "hysteresis_pct", &v)) out->hysteresis_pct = clamp_i((int)llround(v), 1, 20);
    if(json_get_bool(buf, "smooth_charge", &b)) out->smooth_charge = b;
    if(json_get_double(buf, "low_power_pct", &v)) out->low_power_pct = clamp_i((int)llround(v), 5, 30);
    if(json_get_double(buf, "critical_shutdown_pct", &v)) out->critical_shutdown_pct = clamp_i((int)llround(v), 1, 10);
    if(json_get_double(buf, "critical_voltage_mv", &v)) out->critical_voltage_mv = clamp_i((int)llround(v), 3200, 3600);
    return true;
}

bool hw_battery_cfg_save(const hw_battery_cfg_t *cfg)
{
    if(!cfg || (cfg->charge_limit_pct != 80 && cfg->charge_limit_pct != 90 &&
                cfg->charge_limit_pct != 98 && cfg->charge_limit_pct != 100)) return false;

    char json[512];
    snprintf(json, sizeof(json),
             "{\n"
             "  \"charge_limit_pct\": %d,\n"
             "  \"hysteresis_pct\": %d,\n"
             "  \"smooth_charge\": %s,\n"
             "  \"low_power_pct\": %d,\n"
             "  \"critical_shutdown_pct\": %d,\n"
             "  \"critical_voltage_mv\": %d\n"
             "}\n",
             cfg->charge_limit_pct,
             cfg->hysteresis_pct,
             cfg->smooth_charge ? "true" : "false",
             cfg->low_power_pct,
             cfg->critical_shutdown_pct,
             cfg->critical_voltage_mv);

    pthread_mutex_lock(&battery_mutex);
    bool limit_ok = write_int(BATT_SYSFS "charge_control_end_threshold", cfg->charge_limit_pct);
    bool smooth_ok = write_int(BATT_SYSFS "smooth_charge", cfg->smooth_charge);
    bool saved = write_text_atomic(BATT_CFG_VAR, json);
    bool ok = limit_ok && smooth_ok && saved;
    if(saved) {
        pthread_mutex_lock(&mutex);
        state.battery_cfg = *cfg;
        state.revision++;
        pthread_mutex_unlock(&mutex);
    }
    pthread_mutex_unlock(&battery_mutex);
    hw_post_notice(!saved ? "无法写入 battery.json" : ok ? "电池保护策略已生效" : "设置已保存，但无法应用电池 sysfs");
    schedule(JOB_STATS);
    return ok;
}

/* =========================================================================
 * ALSA Mixer (Headphone 31-step prioritized BEFORE 2-step DAC HPMIX!)
 * ========================================================================= */

static void prepare_speaker_mixer(void)
{
    char out[256];
    pthread_mutex_lock(&mutex);
    bool audible = desired_volume > 0;
    pthread_mutex_unlock(&mutex);
    /* Speaker DAPM is enabled at boot; never bypass DAC settling by driving
     * the legacy raw PA GPIO mixer switch around a playback operation. */
    char *c1[] = { "/usr/bin/amixer", "-q", "-c", "0", "cset", "name='Line Out Playback Switch'", "on,on", NULL };
    char *c2[] = { "/usr/bin/amixer", "-q", "-c", "0", "cset", "name='Line Out Playback Volume'", "3,3", NULL };
    char *c3[] = { "/usr/bin/amixer", "-q", "-c", "0", "cset", "name='DAC HPMIX Playback Volume'", "1,1", NULL }; /* range 0..1 -> hw 1..2 (0 dB) */
    char *c4[] = { "/usr/bin/amixer", "-q", "-c", "0", "cset", "name='Headphone Playback Switch'", audible ? "on,on" : "off,off", NULL };
    char *c5[] = { "/usr/bin/amixer", "-q", "-c", "0", "cset", "name='Speaker Switch'", "on", NULL };
    run_command(c1, out, sizeof(out), 1500);
    run_command(c2, out, sizeof(out), 1500);
    run_command(c3, out, sizeof(out), 1500);
    run_command(c4, out, sizeof(out), 1500);
    run_command(c5, out, sizeof(out), 1500);
}

static void mixer_volume(bool set)
{
    char output[2048], value[16];
    pthread_mutex_lock(&mutex);
    int requested = desired_volume;
    pthread_mutex_unlock(&mutex);
    int raw = (clamp_i(requested, 0, 100) * 30 + 50) / 100;
    snprintf(value, sizeof(value), "%d,%d", raw, raw);
    char *argv[] = { "/usr/bin/amixer", "-c", "0", set ? "cset" : "cget",
                     "name='Headphone Playback Volume'", set ? value : NULL, NULL };
    int rc = run_command(argv, output, sizeof(output), 2000);
    char *values = strstr(output, ": values=");
    char *end = NULL;
    long observed = values ? strtol(values + 9, &end, 10) : -1;
    bool valid = rc == 0 && values && end != values + 9 &&
                 (*end == ',' || *end == '\n' || *end == 0) &&
                 observed >= 0 && observed <= 30;
    if(set && rc == 0) {
        char route_output[256];
        char *sw[] = { "/usr/bin/amixer", "-q", "-c", "0", "cset",
                       "name='Headphone Playback Switch'", requested > 0 ? "on,on" : "off,off", NULL };
        char *line[] = { "/usr/bin/amixer", "-q", "-c", "0", "cset",
                         "name='Line Out Playback Volume'", "3,3", NULL };
        char *speaker[] = { "/usr/bin/amixer", "-q", "-c", "0", "cset",
                            "name='Speaker Switch'", "on", NULL };
        if(run_command(sw, route_output, sizeof(route_output), 1500) != 0) valid = false;
        if(run_command(line, route_output, sizeof(route_output), 1500) != 0) valid = false;
        if(run_command(speaker, route_output, sizeof(route_output), 1500) != 0) valid = false;
    }
    if(valid) {
        int vol = ((int)observed * 100 + 15) / 30;
        pthread_mutex_lock(&mutex);
        state.volume = vol;
        if(!set && !state.volume_pending) desired_volume = vol;
        if(set && requested == desired_volume) state.volume_pending = false;
        state.revision++;
        pthread_mutex_unlock(&mutex);
    } else {
        pthread_mutex_lock(&mutex);
        if(set && requested == desired_volume) state.volume_pending = false;
        pthread_mutex_unlock(&mutex);
    }
}

void hw_set_sound_mode(hw_sound_mode_t mode)
{
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    prefs.sound_mode = mode;
    hw_ui_prefs_save(&prefs);
}

/* =========================================================================
 * System Stats, Wi-Fi, Bluetooth, Audio Self-Test
 * ========================================================================= */

static void parse_rauc_slot(char *out, size_t size)
{
    char cmdline[1024] = {0};
    snprintf(out, size, "槽位 A");
    if(!read_text("/proc/cmdline", cmdline, sizeof(cmdline))) return;
    char *pos = strstr(cmdline, "rauc.slot=");
    if(!pos) { snprintf(out, size, "槽位 A"); return; }
    pos += 10;
    char slot[24] = {0};
    size_t n = 0;
    while(pos[n] && pos[n] != ' ' && pos[n] != '\t' && n + 1 < sizeof(slot)) {
        slot[n] = pos[n];
        n++;
    }
    if(slot[0]) snprintf(out, size, "槽位 %.20s", slot);
}

static const char *usb_mode_label_zh(const char *mode_id)
{
    if(strcmp(mode_id, "audio") == 0 || strcmp(mode_id, "uac2-hid") == 0)
        return "用作电脑音频";
    if(strcmp(mode_id, "mtp") == 0 || strcmp(mode_id, "composite") == 0)
        return "文件传输";
    return "仅充电";
}

static void probe_usb_gadget(char *out, size_t size, char *out_id, size_t id_size)
{
    char mode_id[32] = {0};
    if(!read_text(USB_MODE_PATH, mode_id, sizeof(mode_id)) || !mode_id[0] ||
       strcmp(mode_id, "start") == 0) {
        snprintf(mode_id, sizeof(mode_id), "charge");
    } else if(strcmp(mode_id, "stop") == 0) {
        snprintf(mode_id, sizeof(mode_id), "charge");
    }
    if(out_id && id_size) snprintf(out_id, id_size, "%.23s", mode_id);

    char udc_state[48] = {0};
    glob_t paths = {0};
    if(glob("/sys/class/udc/*/state", 0, NULL, &paths) == 0 && paths.gl_pathc)
        read_text(paths.gl_pathv[0], udc_state, sizeof(udc_state));
    globfree(&paths);

    const char *st_zh = (strcmp(udc_state, "configured") == 0) ? "已连接"
                      : (strcmp(udc_state, "suspended") == 0) ? "已挂起"
                      : (strcmp(udc_state, "not attached") == 0) ? "未连接" : "就绪";
    snprintf(out, size, "%s (%s)", usb_mode_label_zh(mode_id), st_zh);
}

static void probe_bluetooth(bool *present, bool *enabled)
{
    *present = false;
    *enabled = false;
    glob_t paths = {0};
    if(glob("/sys/class/bluetooth/hci*", 0, NULL, &paths) == 0 && paths.gl_pathc > 0)
        *present = true;
    globfree(&paths);

    memset(&paths, 0, sizeof(paths));
    size_t rf_cnt = 0;
    if(glob("/sys/class/rfkill/rfkill*/type", 0, NULL, &paths) == 0) {
        rf_cnt = paths.gl_pathc;
        for(size_t i = 0; i < paths.gl_pathc; i++) {
            char type[32] = {0};
            if(read_text(paths.gl_pathv[i], type, sizeof(type)) && strcmp(type, "bluetooth") == 0) {
                *present = true;
                char spath[256];
                snprintf(spath, sizeof(spath), "%s", paths.gl_pathv[i]);
                char *slash = strrchr(spath, '/');
                if(slash) {
                    snprintf(slash + 1, sizeof(spath) - (size_t)(slash + 1 - spath), "state");
                    *enabled = read_int(spath, 0) == 1;
                }
                break;
            }
        }
    }
    globfree(&paths);
    if(*present && !*enabled && rf_cnt == 0) *enabled = true;
}

static void refresh_bt_mic_state_locked_free(void)
{
    hw_bt_mic_status_t st;
    memset(&st, 0, sizeof(st));
    st.mode2_active = (access(MODE2_FLAG_PATH, F_OK) == 0);
    snprintf(st.phase, sizeof(st.phase), "stopped");

    FILE *f = fopen(BT_MIC_STATE_PATH, "r");
    if(f) {
        char buf[1024];
        size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = 0;
        json_get_bool(buf, "running", &st.running);
        json_get_bool(buf, "nr", &st.nr_on);
        json_get_str(buf, "phase", st.phase, sizeof(st.phase));
        json_get_str(buf, "device", st.device, sizeof(st.device));
        json_get_str(buf, "codec", st.codec, sizeof(st.codec));
        json_get_str(buf, "error", st.error, sizeof(st.error));
        double sr = 0;
        if(json_get_double(buf, "stream_rate", &sr)) st.stream_rate = (int)llround(sr);
    }
    pthread_mutex_lock(&mutex);
    bool was_pairing = state.bt_mic.pairing;
    state.bt_mic = st;
    state.bt_mic.pairing = was_pairing;
    state.revision++;
    pthread_mutex_unlock(&mutex);
}

static bool json_get_string_list(const char *buf, const char *key, char *out, size_t size)
{
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    const char *p = strstr(buf, pattern);
    if(!p || size == 0) return false;
    p += strlen(pattern);
    while(isspace((unsigned char)*p)) p++;
    if(*p++ != '[') return false;
    size_t used = 0;
    out[0] = 0;
    for(;;) {
        while(isspace((unsigned char)*p)) p++;
        if(*p == ']') return true;
        if(*p++ != '"') return false;
        const char *end = strchr(p, '"');
        if(!end) return false;
        size_t len = (size_t)(end - p);
        size_t separator = used ? 2 : 0;
        if(used + separator + len >= size) return true;
        if(separator) { out[used++] = ','; out[used++] = ' '; }
        memcpy(out + used, p, len);
        used += len;
        out[used] = 0;
        p = end + 1;
        while(isspace((unsigned char)*p)) p++;
        if(*p == ']') return true;
        if(*p++ != ',') return false;
    }
}

/* No rescan is needed to discover a boot-time auto-connection. Query the
 * init-agnostic helper's live link JSON entirely off the UI thread. */
static void poll_wifi(hw_snapshot_t *next, hw_wifi_detail_t *detail, char uuid[40])
{
    memset(detail, 0, sizeof(*detail));
    detail->signal_dbm = -127;
    detail->signal_pct = -1;
    snprintf(detail->security, sizeof(detail->security), "未知");
    snprintf(detail->network_type, sizeof(detail->network_type), "未知");
    uuid[0] = 0;
    next->wifi = false;
    next->wifi_enabled = false;
    next->wifi_ssid[0] = 0;
    snprintf(next->ip, sizeof(next->ip), "未连接");

    char output[4096] = "", value[64] = "", operstate[32] = "";
    if(read_text("/sys/class/net/wlan0/operstate", operstate, sizeof(operstate)))
        next->wifi_enabled = strcmp(operstate, "down") != 0;
    char *status[] = { WIFI_CTL_BIN, "status", NULL };
    if(run_command(status, output, sizeof(output), 5000) != 0) return;
    json_get_bool(output, "enabled", &next->wifi_enabled);
    json_get_bool(output, "connected", &detail->connected);
    json_get_str(output, "ssid", detail->ssid, sizeof(detail->ssid));
    json_get_str(output, "ip", detail->ip, sizeof(detail->ip));
    double number;
    if(json_get_double(output, "signal", &number) && number >= 0 && number <= 100)
        detail->signal_pct = (int)number;

    if(detail->connected) {
        /* No SSID argument: details must describe the currently active link,
         * including a disconnect/reconnect that happened after status. */
        char *details[] = { WIFI_CTL_BIN, "details", NULL };
        if(run_command(details, output, sizeof(output), 5000) == 0) {
            json_get_bool(output, "enabled", &next->wifi_enabled);
            json_get_bool(output, "connected", &detail->connected);
            detail->ssid[0] = detail->ip[0] = 0;
            detail->signal_dbm = -127;
            detail->signal_pct = -1;
            json_get_str(output, "ssid", detail->ssid, sizeof(detail->ssid));
            json_get_str(output, "ip", detail->ip, sizeof(detail->ip));
            json_get_str(output, "profile_uuid", uuid, 40);
            json_get_str(output, "gateway", detail->gateway, sizeof(detail->gateway));
            json_get_string_list(output, "dns", detail->dns, sizeof(detail->dns));
            if(json_get_double(output, "signal", &number) && number >= 0 && number <= 100)
                detail->signal_pct = (int)number;
            if(json_get_double(output, "signal_dbm", &number) && number >= -126 && number < 0)
                detail->signal_dbm = (int)number;
            if(json_get_double(output, "frequency_mhz", &number) && number > 0 && number <= 100000)
                detail->frequency_mhz = (int)number;
            if(json_get_str(output, "security", value, sizeof(value)) && value[0])
                snprintf(detail->security, sizeof(detail->security), "%.47s",
                         strcmp(value, "open") == 0 ? "开放" : value);
            json_get_str(output, "network_type", detail->network_type, sizeof(detail->network_type));
            if(json_get_str(output, "mac_mode", value, sizeof(value)) ||
               json_get_str(output, "cloned-mac-address", value, sizeof(value))) {
                if(strcmp(value, "random") == 0 || strcmp(value, "stable") == 0 ||
                   strcmp(value, "stable-ssid") == 0)
                    snprintf(detail->mac_mode, sizeof(detail->mac_mode), "random");
                else if(strcmp(value, "permanent") == 0)
                    snprintf(detail->mac_mode, sizeof(detail->mac_mode), "permanent");
            }
        }
    }
    if(detail->signal_dbm != -127)
        detail->signal_pct = clamp_i((detail->signal_dbm + 100) * 2, 0, 100);
    next->wifi = detail->connected;
    if(detail->connected) {
        next->wifi_enabled = true;
        snprintf(next->wifi_ssid, sizeof(next->wifi_ssid), "%s", detail->ssid);
        if(detail->ip[0]) snprintf(next->ip, sizeof(next->ip), "%s", detail->ip);
    } else {
        detail->ssid[0] = detail->ip[0] = detail->gateway[0] = detail->dns[0] = 0;
        detail->signal_dbm = -127;
        detail->signal_pct = -1;
        detail->frequency_mhz = 0;
    }
}

static void update_power_stats(void)
{
    pthread_mutex_lock(&power_stats_mutex);
    hw_snapshot_t next = {0};

    next.battery = -1;
    next.usb_online = read_int("/sys/class/power_supply/usb/online", 0) > 0;
    next.ac_online  = read_int("/sys/class/power_supply/ac/online", 0) > 0;
    next.charging = next.ac_online || next.usb_online;
    next.battery_volts = -1.0f;
    next.battery_ma = 0;
    snprintf(next.battery_status, sizeof(next.battery_status), "未知");

    int full_uah = -1, empty_seconds = -1;
    char found_base[512] = {0};
    if(read_int("/sys/class/power_supply/battery/capacity", -1) >= 0) {
        snprintf(found_base, sizeof(found_base), "/sys/class/power_supply/battery");
    } else {
        glob_t paths = {0};
        if(glob("/sys/class/power_supply/*/capacity", 0, NULL, &paths) == 0) {
            for(size_t i = 0; i < paths.gl_pathc; i++) {
                if(read_int(paths.gl_pathv[i], -1) >= 0) {
                    snprintf(found_base, sizeof(found_base), "%s", paths.gl_pathv[i]);
                    char *slash = strrchr(found_base, '/');
                    if(slash) *slash = 0;
                    break;
                }
            }
        }
        globfree(&paths);
    }

    if(found_base[0]) {
        char path[560], text[64];
        snprintf(path, sizeof(path), "%s/capacity", found_base);
        int cap = read_int(path, -1);
        if(cap >= 0) next.battery = clamp_i(cap, 0, 100);

        snprintf(path, sizeof(path), "%s/status", found_base);
        if(read_text(path, text, sizeof(text))) {
            const char *zh = strcmp(text, "Full") == 0 ? "已充满"
                           : strcmp(text, "Charging") == 0 ? "充电中"
                           : strcmp(text, "Discharging") == 0 ? "使用电池"
                           : strcmp(text, "Not charging") == 0 ? "未充电" : text;
            snprintf(next.battery_status, sizeof(next.battery_status), "%.31s", zh);
            next.charging = strcmp(text, "Charging") == 0 ||
                            ((next.ac_online || next.usb_online) && strcmp(text, "Discharging") != 0);
        }

        snprintf(path, sizeof(path), "%s/voltage_now", found_base);
        int uv = read_int(path, -1);
        if(uv > 0) next.battery_volts = uv / 1000000.0f;

        snprintf(path, sizeof(path), "%s/current_now", found_base);
        int ua = read_int(path, 0);
        next.battery_ma = ua / 1000;
        snprintf(path, sizeof(path), "%s/time_to_empty_now", found_base);
        empty_seconds = read_int(path, -1);
        snprintf(path, sizeof(path), "%s/charge_full", found_base);
        full_uah = read_int(path, -1);
        if(full_uah <= 0) {
            snprintf(path, sizeof(path), "%s/charge_full_design", found_base);
            full_uah = read_int(path, -1);
        }
    }

    probe_usb_gadget(next.usb_mode, sizeof(next.usb_mode), next.usb_mode_id, sizeof(next.usb_mode_id));

    pthread_mutex_lock(&mutex);
    state.battery = next.battery;
    battery_full_uah = full_uah;
    battery_empty_seconds = empty_seconds;
    state.battery_ma = next.battery_ma;
    state.charging = next.charging;
    state.usb_online = next.usb_online;
    state.ac_online = next.ac_online;
    state.battery_volts = next.battery_volts;
    snprintf(state.battery_status, sizeof(state.battery_status), "%s", next.battery_status);
    snprintf(state.usb_mode, sizeof(state.usb_mode), "%s", next.usb_mode);
    snprintf(state.usb_mode_id, sizeof(state.usb_mode_id), "%s", next.usb_mode_id);
    state.revision++;
    pthread_mutex_unlock(&mutex);
    refresh_charging_led();
    pthread_mutex_unlock(&power_stats_mutex);
}

static void update_stats(void)
{
    hw_snapshot_t next;
    hw_snapshot(&next);

    next.cpu_mhz = read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", -1000) / 1000;
    next.temperature = -1.0f;
    glob_t tpaths = {0};
    if(glob("/sys/class/thermal/thermal_zone*/temp", 0, NULL, &tpaths) == 0 && tpaths.gl_pathc) {
        int temp = read_int(tpaths.gl_pathv[0], -1);
        if(temp >= 0) next.temperature = temp / 1000.0f;
    }
    globfree(&tpaths);

    FILE *mem = fopen("/proc/meminfo", "r");
    unsigned long total = 0, available = 0;
    if(mem) {
        char line[160];
        while(fgets(line, sizeof(line), mem)) {
            if(strncmp(line, "MemTotal:", 9) == 0) total = strtoul(line + 9, NULL, 10);
            if(strncmp(line, "MemAvailable:", 13) == 0) available = strtoul(line + 13, NULL, 10);
        }
        fclose(mem);
    }
    next.ram_total_mib = total / 1024;
    next.ram_used_mib = total >= available ? (total - available) / 1024 : 0;

    struct statvfs fs;
    const char *fs_target = (access("/data", F_OK) == 0) ? "/data" : "/";
    if(statvfs(fs_target, &fs) == 0) {
        next.disk_total_gib = (double)fs.f_blocks * fs.f_frsize / 1073741824.0;
        next.disk_used_gib  = (double)(fs.f_blocks - fs.f_bavail) * fs.f_frsize / 1073741824.0;
    }

    hw_wifi_detail_t detail;
    char profile_uuid[40];
    poll_wifi(&next, &detail, profile_uuid);

    probe_bluetooth(&next.bt_present, &next.bt_enabled);
    parse_rauc_slot(next.rauc_slot, sizeof(next.rauc_slot));

    hw_battery_cfg_t bcfg;
    hw_battery_cfg_load(&bcfg);

    /* Some UDC state transitions only notify sysfs, not the uevent socket. */
    pthread_mutex_lock(&power_stats_mutex);
    probe_usb_gadget(next.usb_mode, sizeof(next.usb_mode), next.usb_mode_id, sizeof(next.usb_mode_id));
    pthread_mutex_lock(&mutex);
    state.temperature = next.temperature;
    state.cpu_mhz = next.cpu_mhz;
    state.ram_total_mib = next.ram_total_mib;
    state.ram_used_mib = next.ram_used_mib;
    state.disk_total_gib = next.disk_total_gib;
    state.disk_used_gib = next.disk_used_gib;
    state.wifi = next.wifi;
    state.wifi_enabled = next.wifi_enabled;
    wifi_detail = detail;
    snprintf(wifi_profile_uuid, sizeof(wifi_profile_uuid), "%s", profile_uuid);
    snprintf(state.wifi_ssid, sizeof(state.wifi_ssid), "%s", next.wifi_ssid);
    if(next.wifi)
        snprintf(state.wifi_status, sizeof(state.wifi_status), "已连接 %.63s", next.wifi_ssid);
    else if(!state.wifi_scanning)
        snprintf(state.wifi_status, sizeof(state.wifi_status), "%s",
                 next.wifi_enabled ? "未连接" : "WLAN 已关闭");
    for(int i = 0; i < wifi_net_count; i++)
        wifi_nets[i].connected = next.wifi && strcmp(wifi_nets[i].ssid, next.wifi_ssid) == 0;
    state.bt_present = next.bt_present;
    state.bt_enabled = next.bt_enabled;
    state.battery_cfg = bcfg;
    snprintf(state.ip, sizeof(state.ip), "%s", next.ip);
    snprintf(state.usb_mode, sizeof(state.usb_mode), "%s", next.usb_mode);
    snprintf(state.usb_mode_id, sizeof(state.usb_mode_id), "%s", next.usb_mode_id);
    snprintf(state.rauc_slot, sizeof(state.rauc_slot), "%s", next.rauc_slot);
    state.revision++;
    pthread_mutex_unlock(&mutex);
    pthread_mutex_unlock(&power_stats_mutex);

    refresh_bt_mic_state_locked_free();
}

static int open_power_uevents(void)
{
    int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    if(fd < 0) return -1;
    struct sockaddr_nl address = { .nl_family = AF_NETLINK, .nl_groups = 1 };
    if(bind(fd, (struct sockaddr *)&address, sizeof(address)) == 0) return fd;
    close(fd);
    return -1;
}

static bool power_uevent(const char *message, size_t size)
{
    while(size) {
        size_t len = strnlen(message, size);
        if(len == size) break;
        if(strcmp(message, "SUBSYSTEM=power_supply") == 0 || strcmp(message, "SUBSYSTEM=udc") == 0)
            return true;
        message += len + 1;
        size -= len + 1;
    }
    return false;
}

static void *stats_main(void *unused)
{
    (void)unused;
    enum { STATS_PERIOD_MS = 5000 };
    struct pollfd fds[] = {
        { .fd = stats_stop_fd, .events = POLLIN },
        { .fd = open_power_uevents(), .events = POLLIN },
    };
    if(fds[1].fd < 0) fprintf(stderr, "sogou: power uevents unavailable; using periodic refresh\n");
    update_power_stats();
    uint32_t next_stats = hw_millis() + STATS_PERIOD_MS;
    while(!atomic_load(&stopping)) {
        int remaining = (int32_t)(next_stats - hw_millis());
        int rc = poll(fds, 2, remaining > 0 ? remaining : 0);
        if(rc < 0) {
            if(errno == EINTR) continue;
            break;
        }
        if(fds[0].revents) break;

        bool refresh_power = false;
        if(fds[1].revents) {
            for(;;) {
                char message[4096];
                struct sockaddr_nl sender = {0};
                socklen_t addrlen = sizeof(sender);
                ssize_t len = recvfrom(fds[1].fd, message, sizeof(message), 0,
                                       (struct sockaddr *)&sender, &addrlen);
                if(len >= 0) {
                    if(sender.nl_pid == 0 && power_uevent(message, (size_t)len))
                        refresh_power = true;
                    continue;
                }
                if(errno == EINTR) continue;
                if(errno == ENOBUFS) { refresh_power = true; continue; }
                if(errno != EAGAIN || (fds[1].revents & (POLLHUP | POLLNVAL))) {
                    close(fds[1].fd);
                    fds[1].fd = -1;
                    refresh_power = true;
                }
                break;
            }
        }
        if((int32_t)(hw_millis() - next_stats) >= 0) {
            next_stats = hw_millis() + STATS_PERIOD_MS;
            if(fds[1].fd < 0) refresh_power = true;
            hw_refresh();
        }
        // Do not wait for the command worker, which may be blocked in Wi-Fi or Bluetooth.
        if(refresh_power) update_power_stats();
    }
    if(fds[1].fd >= 0) close(fds[1].fd);
    return NULL;
}

static void audio_list(void)
{
    char output[1024];
    int rc = run_shell(
        "printf '播放设备\\n'; /usr/bin/aplay -l 2>/dev/null | grep '^card' || true; "
        "printf '\\n录音设备\\n'; /usr/bin/arecord -l 2>/dev/null | grep '^card' || true",
        output, sizeof(output), 4000);
    pthread_mutex_lock(&mutex);
    snprintf(state.audio, sizeof(state.audio), "%s", output[0] ? output : "ALSA 声卡就绪");
    state.revision++;
    pthread_mutex_unlock(&mutex);
    if(rc != 0) hw_post_notice("声卡检测未完成");
}

static void audio_beep_play(void)
{
    prepare_speaker_mixer();
    char path[] = "/tmp/sogou-chime-XXXXXX";
    int fd = mkstemp(path);
    if(fd < 0) { hw_post_notice("无法创建测试音"); return; }

    const int rate = 48000;
    const int frames = (rate * 6) / 10;
    int16_t *pcm = malloc((size_t)frames * 2 * sizeof(int16_t));
    if(!pcm) { close(fd); unlink(path); return; }

    const int half = frames / 2;
    for(int i = 0; i < frames; i++) {
        int j = i < half ? i : i - half;
        int len = i < half ? half : frames - half;
        double attack = fmin(1.0, j / 600.0);
        double decay = fmin(1.0, (len - 1 - j) / 4800.0);
        double f1 = i < half ? 523.25 : 659.25;
        double f2 = i < half ? 783.99 : 1046.50;
        double t = (double)j / rate;
        double s = (0.65 * sin(6.283185307179586 * f1 * t) + 0.35 * sin(6.283185307179586 * f2 * t)) * attack * decay * 14000.0;
        pcm[i * 2] = (int16_t)s;
        pcm[i * 2 + 1] = (int16_t)s;
    }
    size_t bytes = (size_t)frames * 2 * sizeof(int16_t);
    bool written = (write(fd, pcm, bytes) == (ssize_t)bytes);
    free(pcm);
    close(fd);

    char out[256];
    char *argv[] = { "/usr/bin/aplay", "-q", "-D", "plughw:0,0", "-t", "raw", "-f", "S16_LE", "-r", "48000", "-c", "2", path, NULL };
    int rc = written ? run_command(argv, out, sizeof(out), 5000) : -1;
    unlink(path);
    hw_post_notice(rc == 0 ? "扬声器自检通过" : "扬声器播放失败");
}

static void audio_beep(void)
{
    pthread_mutex_lock(&audio_mutex);
    pthread_mutex_lock(&mutex);
    bool recording = state.dsp.recording;
    pthread_mutex_unlock(&mutex);
    if(!recording) audio_beep_play();
    pthread_mutex_unlock(&audio_mutex);
}

static void audio_rec_play(void)
{
    pthread_mutex_lock(&audio_mutex);
    pthread_mutex_lock(&mutex);
    if(state.dsp.recording) {
        pthread_mutex_unlock(&mutex);
        pthread_mutex_unlock(&audio_mutex);
        hw_post_notice("请先停止当前录音");
        return;
    }
    state.audio_test_busy = true;
    snprintf(state.audio_test_status, sizeof(state.audio_test_status), "正在录制 3 秒测试…");
    state.revision++;
    pthread_mutex_unlock(&mutex);

    hw_playback_stop();
    const char *wav_path = "/tmp/sogou-selftest.wav";
    const char *st_path = "/tmp/sogou-selftest.json";
    unlink(wav_path);
    unlink(st_path);
    char out[256];
    int peak = 0;
    bool ok = false;

    const char *dsp = find_dsp_binary();
    if(dsp) {
        char *argv[] = { (char *)dsp, "--mode", "auto", "--out", (char *)wav_path,
                         "--duration", "3", "--nr", "on", "--status-file", (char *)st_path, NULL };
        int rc = run_command(argv, out, sizeof(out), 8000);
        struct stat st;
        if(rc == 0 && stat(wav_path, &st) == 0 && st.st_size > 44) {
            ok = true;
            FILE *f = fopen(st_path, "r");
            if(f) {
                char buf[512];
                size_t n = fread(buf, 1, sizeof(buf) - 1, f);
                fclose(f);
                buf[n] = 0;
                double v = 0;
                if(json_get_double(buf, "peak_pct", &v)) peak = clamp_i((int)llround(v), 0, 100);
            }
        }
        unlink(st_path);
    }

    if(ok) {
        prepare_speaker_mixer();
        char *play_argv[] = { "/usr/bin/aplay", "-q", "-D", "plughw:0,0", (char *)wav_path, NULL };
        int prc = run_command(play_argv, out, sizeof(out), 8000);
        unlink(wav_path);
        pthread_mutex_lock(&mutex);
        state.audio_test_busy = false;
        state.last_test_peak = peak;
        snprintf(state.audio_test_status, sizeof(state.audio_test_status),
                 prc == 0 ? "录放自检通过 · 峰值 %d%%" : "录音正常 · 回放失败", peak);
        state.revision++;
        pthread_mutex_unlock(&mutex);
    } else {
        unlink(wav_path);
        pthread_mutex_lock(&mutex);
        state.audio_test_busy = false;
        snprintf(state.audio_test_status, sizeof(state.audio_test_status), "麦克风自检失败");
        state.revision++;
        pthread_mutex_unlock(&mutex);
    }
    pthread_mutex_unlock(&audio_mutex);
}

static bool is_saved_ssid(const char *saved_buf, const char *ssid)
{
    if(!saved_buf || !saved_buf[0] || !ssid || !ssid[0]) return false;
    char needle[72];
    snprintf(needle, sizeof(needle), "\n%s:", ssid);
    if(strstr(saved_buf, needle)) return true;
    size_t slen = strlen(ssid);
    return strncmp(saved_buf, ssid, slen) == 0 && saved_buf[slen] == ':';
}

static void wifi_scan(void)
{
    pthread_mutex_lock(&mutex);
    state.wifi_scanning = true;
    snprintf(state.wifi_status, sizeof(state.wifi_status), "正在扫描 WLAN…");
    state.revision++;
    pthread_mutex_unlock(&mutex);

    char saved_out[2048] = {0};
    char *sargv[] = { "/usr/bin/nmcli", "-t", "-f", "NAME,TYPE", "connection", "show", NULL };
    run_command(sargv, saved_out, sizeof(saved_out), 4000);

    char output[2048] = {0};
    char *argv[] = { "/usr/bin/nmcli", "-t", "--escape", "no", "-f", "IN-USE,SSID,SIGNAL,SECURITY", "dev", "wifi", "list", "ifname", "wlan0", "--rescan", "yes", NULL };
    int rc = run_command(argv, output, sizeof(output), 10000);
    char formatted[1024] = "";
    hw_wifi_net_t found[HW_MAX_WIFI_NETS];
    int found_cnt = 0;
    char active_ssid[64] = "";

    if(rc == 0) {
        char *save = NULL, *line = strtok_r(output, "\n", &save);
        size_t used = 0;
        while(line && found_cnt < HW_MAX_WIFI_NETS) {
            /* Format: IN-USE:SSID:SIGNAL:SECURITY (parse from right to keep colons in SSID safe) */
            char *sec = strrchr(line, ':');
            if(sec) {
                *sec++ = 0;
                char *sig = strrchr(line, ':');
                if(sig) {
                    *sig++ = 0;
                    char *first_colon = strchr(line, ':');
                    if(first_colon) {
                        *first_colon = 0;
                        bool in_use = (strcmp(line, "*") == 0);
                        const char *ssid = first_colon + 1;
                        if(ssid[0]) {
                             int s = clamp_i((int)strtol(sig, NULL, 10), 0, 100);
                             if(in_use) snprintf(active_ssid, sizeof(active_ssid), "%.63s", ssid);
                            bool dup = false;
                            for(int k = 0; k < HW_MAX_WIFI_NETS && k < found_cnt; k++) {
                                if(strcmp(found[k].ssid, ssid) == 0) {
                                    if(s > found[k].signal_pct) found[k].signal_pct = s;
                                    if(in_use) found[k].connected = true;
                                    dup = true;
                                    break;
                                }
                            }
                            if(!dup) {
                                hw_wifi_net_t *net = &found[found_cnt++];
                                memset(net, 0, sizeof(*net));
                                snprintf(net->ssid, sizeof(net->ssid), "%.63s", ssid);
                                net->signal_pct = s;
                                net->secured = (sec[0] != 0 && strcmp(sec, "--") != 0);
                                net->connected = in_use;
                                net->saved = in_use || is_saved_ssid(saved_out, ssid);
                                if(in_use) snprintf(active_ssid, sizeof(active_ssid), "%.63s", ssid);
                                int n = snprintf(formatted + used, sizeof(formatted) - used,
                                                 "%.18s  %d%%  %.8s\n",
                                                 net->ssid, s, net->secured ? sec : "开放");
                                if(n > 0 && (size_t)n < sizeof(formatted) - used) used += (size_t)n;
                            }
                        }
                    }
                }
            }
            line = strtok_r(NULL, "\n", &save);
        }
    }
    pthread_mutex_lock(&mutex);
    state.wifi_scanning = false;
    wifi_net_count = found_cnt;
    if(found_cnt > 0) memcpy(wifi_nets, found, (size_t)found_cnt * sizeof(found[0]));
    if(active_ssid[0]) snprintf(state.wifi_ssid, sizeof(state.wifi_ssid), "%s", active_ssid);
    snprintf(state.wifi_list, sizeof(state.wifi_list), "%s",
              rc == 0 ? (formatted[0] ? formatted : "未发现无线网络") : "WLAN 扫描不可用");
    snprintf(state.wifi_status, sizeof(state.wifi_status),
              rc == 0 ? (found_cnt > 0 ? "扫描完成" : "未发现附近网络") : "WLAN 扫描不可用");
    state.revision++;
    pthread_mutex_unlock(&mutex);
}

static void wifi_connect_job(const char *ssid, const char *pass)
{
    if(!ssid || !ssid[0]) return;
    pthread_mutex_lock(&mutex);
    snprintf(state.wifi_status, sizeof(state.wifi_status), "正在连接 %.32s…", ssid);
    state.revision++;
    pthread_mutex_unlock(&mutex);

    char out[256] = {0};
    int rc = -1;
    if(!pass || !pass[0]) {
        /* Try saved profile first, then open Wi-Fi connect */
        char *argv_up[] = { "/usr/bin/nmcli", "connection", "up", (char *)ssid, NULL };
        rc = run_command(argv_up, out, sizeof(out), 15000);
        if(rc != 0) {
            char *argv_open[] = { "/usr/bin/nmcli", "dev", "wifi", "connect", (char *)ssid, "ifname", "wlan0", NULL };
            rc = run_command(argv_open, out, sizeof(out), 15000);
        }
    } else {
        char *argv_psk[] = { "/usr/bin/nmcli", "dev", "wifi", "connect", (char *)ssid, "password", (char *)pass, "ifname", "wlan0", NULL };
        rc = run_command(argv_psk, out, sizeof(out), 15000);
    }

    pthread_mutex_lock(&mutex);
    if(rc == 0) {
        state.wifi = true;
        state.wifi_enabled = true;
        snprintf(state.wifi_ssid, sizeof(state.wifi_ssid), "%.63s", ssid);
        snprintf(state.wifi_status, sizeof(state.wifi_status), "已连接 %.32s", ssid);
        for(int i = 0; i < wifi_net_count; i++) {
            bool match = (strcmp(wifi_nets[i].ssid, ssid) == 0);
            wifi_nets[i].connected = match;
            if(match) wifi_nets[i].saved = true;
        }
    } else {
        snprintf(state.wifi_status, sizeof(state.wifi_status), "连接失败，请检查密码");
    }
    state.revision++;
    pthread_mutex_unlock(&mutex);
    update_stats();
}

int hw_wifi_get_networks(hw_wifi_net_t *out, int max_count)
{
    if(!out || max_count <= 0) return 0;
    pthread_mutex_lock(&mutex);
    int n = wifi_net_count < max_count ? wifi_net_count : max_count;
    if(n > 0) memcpy(out, wifi_nets, (size_t)n * sizeof(out[0]));
    pthread_mutex_unlock(&mutex);
    return n;
}

void hw_wifi_connect(const char *ssid, const char *password)
{
    if(!ssid || !ssid[0]) return;
    pthread_mutex_lock(&mutex);
    snprintf(desired_wifi_ssid, sizeof(desired_wifi_ssid), "%.63s", ssid);
    snprintf(desired_wifi_pass, sizeof(desired_wifi_pass), "%.127s", password ? password : "");
    if(smoke_mode) {
        state.wifi = true;
        state.wifi_enabled = true;
        snprintf(state.wifi_ssid, sizeof(state.wifi_ssid), "%.63s", ssid);
        snprintf(state.wifi_status, sizeof(state.wifi_status), "已连接 %.32s", ssid);
        wifi_detail.connected = true;
        snprintf(wifi_detail.ssid, sizeof(wifi_detail.ssid), "%.63s", ssid);
        snprintf(wifi_detail.ip, sizeof(wifi_detail.ip), "%s", state.ip);
        for(int i = 0; i < wifi_net_count; i++) {
            bool match = (strcmp(wifi_nets[i].ssid, ssid) == 0);
            wifi_nets[i].connected = match;
            if(match) wifi_nets[i].saved = true;
        }
        state.revision++;
        pthread_mutex_unlock(&mutex);
        return;
    }
    snprintf(state.wifi_status, sizeof(state.wifi_status), "正在连接 %.32s…", ssid);
    state.revision++;
    pthread_mutex_unlock(&mutex);
    schedule(JOB_WIFI_CONN);
}

void hw_wifi_get_detail(hw_wifi_detail_t *out)
{
    if(!out) return;
    pthread_mutex_lock(&mutex);
    *out = wifi_detail;
    pthread_mutex_unlock(&mutex);
}

static void queue_wifi_action(const char *action, const char *ssid, const char *mode)
{
    pthread_mutex_lock(&mutex);
    if(smoke_mode) {
        if(strcmp(action, "mac-mode") == 0) {
            snprintf(wifi_detail.mac_mode, sizeof(wifi_detail.mac_mode), "%s", mode);
        } else {
            for(int i = 0; i < wifi_net_count; i++) {
                if(strcmp(action, "forget") == 0 && ssid && strcmp(wifi_nets[i].ssid, ssid) == 0)
                    wifi_nets[i].saved = false;
                wifi_nets[i].connected = false;
            }
            state.wifi = false;
            state.wifi_ssid[0] = 0;
            snprintf(state.ip, sizeof(state.ip), "未连接");
            snprintf(state.wifi_status, sizeof(state.wifi_status), "未连接");
            wifi_detail.connected = false;
            wifi_detail.ssid[0] = wifi_detail.ip[0] = 0;
        }
        state.revision++;
        pthread_mutex_unlock(&mutex);
        return;
    }
    unsigned next = (wifi_action_write + 1u) % 8u;
    if(next == wifi_action_read) {
        pthread_mutex_unlock(&mutex);
        hw_post_notice("WLAN 操作队列已满");
        return;
    }
    wifi_action_t *cmd = &wifi_actions[wifi_action_write];
    snprintf(cmd->action, sizeof(cmd->action), "%s", action);
    snprintf(cmd->ssid, sizeof(cmd->ssid), "%s", ssid ? ssid : "");
    snprintf(cmd->mode, sizeof(cmd->mode), "%s", mode ? mode : "");
    wifi_action_write = next;
    jobs |= JOB_WIFI_ACTION;
    pthread_cond_signal(&condition);
    pthread_mutex_unlock(&mutex);
}

void hw_wifi_disconnect(void) { queue_wifi_action("disconnect", NULL, NULL); }
void hw_wifi_forget(const char *ssid)
{
    if(ssid && ssid[0]) queue_wifi_action("forget", ssid, NULL);
}
void hw_wifi_set_mac_mode(const char *ssid, const char *mode)
{
    if(!ssid || !ssid[0] || !mode || (strcmp(mode, "permanent") && strcmp(mode, "random"))) return;
    queue_wifi_action("mac-mode", ssid, mode);
}

static void run_wifi_actions(void)
{
    for(;;) {
        wifi_action_t cmd;
        char uuid[40] = "";
        pthread_mutex_lock(&mutex);
        if(wifi_action_read == wifi_action_write) {
            pthread_mutex_unlock(&mutex);
            break;
        }
        cmd = wifi_actions[wifi_action_read];
        wifi_action_read = (wifi_action_read + 1u) % 8u;
        if(strcmp(cmd.ssid, wifi_detail.ssid) == 0)
            snprintf(uuid, sizeof(uuid), "%s", wifi_profile_uuid);
        pthread_mutex_unlock(&mutex);

        char out[256] = "";
        int rc = -1;
        if(strcmp(cmd.action, "disconnect") == 0) {
            char *argv[] = { "/usr/bin/nmcli", "device", "disconnect", "wlan0", NULL };
            rc = run_command(argv, out, sizeof(out), 5000);
        } else if(strcmp(cmd.action, "mac-mode") == 0 && access(WIFI_CTL_BIN, X_OK) == 0) {
            char *argv[] = { WIFI_CTL_BIN, "mac-mode", cmd.ssid, cmd.mode, NULL };
            rc = run_command(argv, out, sizeof(out), 15000);
        } else {
            /* The detail page acts on the active SSID. Use the active profile's
             * UUID, not its arbitrary connection name, for NM operations. */
            if(!uuid[0]) {
                char profiles[2048];
                char *list[] = { "/usr/bin/nmcli", "-t", "-f", "UUID,TYPE",
                                 "connection", "show", NULL };
                if(run_command(list, profiles, sizeof(profiles), 2000) == 0) {
                    char *save = NULL;
                    for(char *line = strtok_r(profiles, "\n", &save); line;
                        line = strtok_r(NULL, "\n", &save)) {
                        char *type = strchr(line, ':');
                        if(!type) continue;
                        *type++ = 0;
                        if(strcmp(type, "802-11-wireless") && strcmp(type, "wifi")) continue;
                        char *ssid[] = { "/usr/bin/nmcli", "--escape", "no", "-g", "802-11-wireless.ssid",
                                         "connection", "show", "uuid", line, NULL };
                        if(run_command(ssid, out, sizeof(out), 2000) != 0) continue;
                        out[strcspn(out, "\r\n")] = 0;
                        if(strcmp(out, cmd.ssid) == 0) {
                            snprintf(uuid, sizeof(uuid), "%.39s", line);
                            break;
                        }
                    }
                }
            }
            if(uuid[0] && strcmp(cmd.action, "forget") == 0) {
                char *argv[] = { "/usr/bin/nmcli", "connection", "delete", "uuid", uuid, NULL };
                rc = run_command(argv, out, sizeof(out), 5000);
            } else if(uuid[0] && strcmp(cmd.action, "mac-mode") == 0) {
                char *modify[] = { "/usr/bin/nmcli", "connection", "modify", "uuid", uuid,
                                   "802-11-wireless.cloned-mac-address", cmd.mode, NULL };
                rc = run_command(modify, out, sizeof(out), 5000);
                if(rc == 0) {
                    char *up[] = { "/usr/bin/nmcli", "connection", "up", "uuid", uuid,
                                   "ifname", "wlan0", NULL };
                    rc = run_command(up, out, sizeof(out), 15000);
                }
            }
        }
        if(rc != 0) {
            fprintf(stderr, "sogou: WLAN %s failed (exit %d): %s\n", cmd.action, rc, out);
            hw_post_notice("WLAN 操作失败");
        } else if(strcmp(cmd.action, "mac-mode") == 0) {
            hw_post_notice(strcmp(cmd.mode, "random") == 0 ? "已使用随机 MAC" : "已使用固定设备 MAC");
        } else {
            hw_post_notice(strcmp(cmd.action, "forget") == 0 ? "已忘记网络" : "已断开连接");
        }
        update_stats();
        if(rc == 0 && strcmp(cmd.action, "forget") == 0) {
            pthread_mutex_lock(&mutex);
            for(int i = 0; i < wifi_net_count; i++)
                if(strcmp(wifi_nets[i].ssid, cmd.ssid) == 0) wifi_nets[i].saved = false;
            pthread_mutex_unlock(&mutex);
        }
    }
}

/* =========================================================================
 * Live 10Hz DSP Telemetry & Recorder Worker
 * ========================================================================= */

static bool parse_dsp_status_file(const char *path, hw_dsp_telemetry_t *out)
{
    FILE *f = fopen(path, "r");
    if(!f) return false;
    char buf[1024];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;

    bool got = false;
    double v = 0;
    bool b = false;
    if(json_get_str(buf, "scene", out->scene, sizeof(out->scene))) got = true;
    if(json_get_double(buf, "doa_deg", &v)) { out->doa_deg = (float)v; got = true; }
    if(json_get_double(buf, "doa_conf", &v)) { out->doa_conf = (float)v; got = true; }
    if(json_get_double(buf, "db_fs", &v)) { out->db_fs = (float)v; got = true; }
    if(json_get_double(buf, "peak_pct", &v)) { out->peak_pct = clamp_i((int)llround(v), 0, 100); got = true; }
    if(json_get_bool(buf, "nr_on", &b)) { out->nr_on = b; got = true; }
    if(json_get_bool(buf, "paused", &b)) { out->paused = b; got = true; }
    if(json_get_double(buf, "elapsed_ms", &v)) { out->elapsed_ms = (uint32_t)v; got = true; }
    if(json_get_double(buf, "mark_count", &v)) { out->mark_count = (int)llround(v); got = true; }
    return got;
}

static bool parse_any_dsp_status(hw_dsp_telemetry_t *out)
{
    /* The recorder's own telemetry wins over any stale BT/legacy DOA process. */
    if(parse_dsp_status_file(DSP_STATUS_PATH, out)) return true;
    return parse_dsp_status_file(DOA_STATUS_PATH, out);
}

void hw_rec_config_get(hw_rec_config_t *out)
{
    if(!out) return;
    pthread_mutex_lock(&mutex);
    snprintf(out->mode, sizeof(out->mode), "%s", desired_rec_mode);
    out->sample_rate = desired_rec_rate;
    out->dual_save = desired_rec_dual_save;
    pthread_mutex_unlock(&mutex);
}

bool hw_rec_config_save(const hw_rec_config_t *config)
{
    if(!config || (config->sample_rate != 48000 && config->sample_rate != 96000 &&
                  config->sample_rate != 16000)) return false;
    static const char *const modes[] = { "auto", "directional", "conference", "music_live" };
    int mode = -1;
    for(int i = 0; i < 4; i++) if(strcmp(config->mode, modes[i]) == 0) mode = i;
    if(mode < 0) return false;
    pthread_mutex_lock(&mutex);
    bool busy = state.dsp.recording && (config->sample_rate != desired_rec_rate ||
                                       config->dual_save != desired_rec_dual_save);
    pthread_mutex_unlock(&mutex);
    if(busy) { hw_post_notice("请先停止录音再更改采样或保存设置"); return false; }
    char json[160];
    snprintf(json, sizeof(json), "{\"mode\":\"%s\",\"sample_rate\":%u,\"dual_save\":%s}\n",
             config->mode, config->sample_rate, config->dual_save ? "true" : "false");
    if(!write_text_atomic(REC_CFG_PATH, json)) {
        hw_post_notice("无法保存录音设置");
        return false;
    }
    pthread_mutex_lock(&mutex);
    snprintf(desired_rec_mode, sizeof(desired_rec_mode), "%s", config->mode);
    desired_rec_rate = config->sample_rate;
    desired_rec_dual_save = config->dual_save;
    snprintf(state.dsp.rec_mode, sizeof(state.dsp.rec_mode), "%s", config->mode);
    state.revision++;
    pthread_mutex_unlock(&mutex);
    int pid = atomic_load(&dsp_child_pid);
    if(pid > 0 && sigqueue((pid_t)pid, SIGRTMIN + 2, (union sigval){ .sival_int = mode }) != 0) {
        hw_post_notice("录音场景切换失败");
        return false;
    }
    return true;
}

bool hw_rec_poll_telemetry(hw_dsp_telemetry_t *out)
{
    if(!out) return false;
    if(smoke_mode) {
        pthread_mutex_lock(&mutex);
        *out = state.dsp;
        pthread_mutex_unlock(&mutex);
        return true;
    }
    hw_dsp_telemetry_t cur;
    pthread_mutex_lock(&mutex);
    cur = state.dsp;
    pthread_mutex_unlock(&mutex);
    if(cur.recording && parse_any_dsp_status(&cur)) {
        pthread_mutex_lock(&mutex);
        state.dsp = cur;
        pthread_mutex_unlock(&mutex);
    }
    *out = cur;
    return cur.recording;
}

static void *rec_worker_main(void *unused)
{
    (void)unused;
    ensure_dir("/run/sogou");
    ensure_dir(REC_DIR_PRIMARY);
    const char *dir = (access(REC_DIR_PRIMARY, W_OK) == 0) ? REC_DIR_PRIMARY : "/tmp/sogou-recordings";
    ensure_dir(dir);

    time_t now_t = time(NULL);
    struct tm lt;
    localtime_r(&now_t, &lt);
    char fname[64], fullpath[160];
    strftime(fname, sizeof(fname), "REC_%Y%m%d_%H%M%S.wav", &lt);
    snprintf(fullpath, sizeof(fullpath), "%s/%s", dir, fname);

    struct stat st_exist;
    if(stat(fullpath, &st_exist) == 0) {
        snprintf(fname, sizeof(fname), "REC_%04d%02d%02d_%02d%02d%02d_%u.wav",
                 lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                 lt.tm_hour, lt.tm_min, lt.tm_sec, (unsigned)(hw_millis() % 1000u));
        snprintf(fullpath, sizeof(fullpath), "%s/%s", dir, fname);
    }

    char mode_arg[24], rate_arg[16], rawpath[176];
    bool dual_save;
    pthread_mutex_lock(&mutex);
    snprintf(state.dsp.current_file, sizeof(state.dsp.current_file), "%s", fname);
    state.dsp.recording = true;
    state.dsp.paused = false;
    state.dsp.elapsed_ms = 0;
    state.dsp.mark_count = 0;
    state.dsp.nr_on = true;
    state.dsp.doa_deg = 0.0f;
    state.dsp.doa_conf = 0.0f;
    snprintf(state.dsp.rec_mode, sizeof(state.dsp.rec_mode), "%.23s", desired_rec_mode);
    snprintf(mode_arg, sizeof(mode_arg), "%.23s",
             strcmp(desired_rec_mode, "music_live") == 0 ? "hires" : desired_rec_mode);
    snprintf(rate_arg, sizeof(rate_arg), "%u", desired_rec_rate);
    dual_save = desired_rec_dual_save;
    snprintf(rawpath, sizeof(rawpath), "%.*s.raw8.wav", (int)strlen(fullpath) - 4, fullpath);
    snprintf(state.dsp.scene, sizeof(state.dsp.scene), "%.31s",
             strcmp(desired_rec_mode, "auto") == 0 ? "single_voice" : desired_rec_mode);
    state.revision++;
    pthread_mutex_unlock(&mutex);

    hw_led_state("recording");

    const char *dsp_bin = find_dsp_binary();
    if(!dsp_bin) {
        hw_post_notice("未找到 sogou-audio-dsp");
        pthread_mutex_lock(&mutex);
        state.dsp.recording = false;
        pthread_mutex_unlock(&mutex);
        hw_led_state("idle");
        return NULL;
    }

    unlink(DSP_STATUS_PATH);
    /* A chime already playing before REC must finish before the mics open.
     * New UI/MARK/PAUSE tones are suppressed for the entire active recording. */
    pthread_mutex_lock(&audio_mutex);
    pid_t child = fork();
    if(child == 0) {
        setpgid(0, 0);
        int null_fd = open("/dev/null", O_RDWR);
        if(null_fd >= 0) {
            dup2(null_fd, STDIN_FILENO);
            dup2(null_fd, STDOUT_FILENO);
            dup2(null_fd, STDERR_FILENO);
            if(null_fd > 2) close(null_fd);
        }
        char *argv[] = {
            (char *)dsp_bin,
            "--mode", mode_arg,
            "--rate", rate_arg,
            "--out", fullpath,
            "--status-file", DSP_STATUS_PATH,
            dual_save ? "--raw-out" : NULL, rawpath, NULL
        };
        execv(argv[0], argv);
        _exit(127);
    }
    pthread_mutex_unlock(&audio_mutex);
    if(child < 0) {
        pthread_mutex_lock(&mutex);
        state.dsp.recording = false;
        pthread_mutex_unlock(&mutex);
        hw_led_state("idle");
        return NULL;
    }

    setpgid(child, child);
    atomic_store(&dsp_child_pid, (int)child);

    bool sent_pause = false;
    int st = 0;
    uint32_t last_ms = hw_millis();
    uint32_t local_elapsed = 0;

    while(!atomic_load(&stopping) && !atomic_load(&rec_stop_flag)) {
        if(waitpid(child, &st, WNOHANG) == child) break;

        bool paused = atomic_load(&rec_pause_flag);
        if(paused != sent_pause) {
            kill(child, paused ? SIGUSR1 : SIGUSR2);
            hw_led_state(paused ? "paused" : "recording");
            sent_pause = paused;
        }

        uint32_t cur_ms = hw_millis();
        if(!paused) local_elapsed += (cur_ms - last_ms);
        last_ms = cur_ms;

        hw_dsp_telemetry_t tel;
        pthread_mutex_lock(&mutex);
        tel = state.dsp;
        pthread_mutex_unlock(&mutex);

        if(!parse_any_dsp_status(&tel)) {
            tel.elapsed_ms = local_elapsed;
            tel.paused = paused;
        } else {
            local_elapsed = tel.elapsed_ms;
        }
        tel.recording = true;
        if(paused) tel.peak_pct = 0;

        pthread_mutex_lock(&mutex);
        state.dsp = tel;
        pthread_mutex_unlock(&mutex);

        usleep(95000); /* ~10Hz telemetry */
    }

    if(waitpid(child, &st, WNOHANG) == 0) {
        kill(child, SIGTERM);
        uint32_t ws = hw_millis();
        while(hw_millis() - ws < 1500) {
            if(waitpid(child, &st, WNOHANG) == child) break;
            usleep(25000);
        }
        if(waitpid(child, &st, WNOHANG) == 0) {
            kill(-child, SIGKILL);
            while(waitpid(child, &st, 0) < 0 && errno == EINTR) {}
        }
    }
    atomic_store(&dsp_child_pid, -1);

    pthread_mutex_lock(&mutex);
    state.dsp.recording = false;
    state.dsp.paused = false;
    state.dsp.peak_pct = 0;
    state.revision++;
    pthread_mutex_unlock(&mutex);

    hw_led_state("idle");
    char msg[128];
    snprintf(msg, sizeof(msg), "已保存 %.48s", fname);
    hw_post_notice(msg);
    return NULL;
}

void hw_rec_start(void)
{
    pthread_mutex_lock(&mutex);
    if(minimal_switching) {
        pthread_mutex_unlock(&mutex);
        hw_post_notice("正在进入极简模式，无法录音");
        return;
    }
    if(state.dsp.recording && !smoke_mode) {
        pthread_mutex_unlock(&mutex);
        return;
    }
    state.dsp.recording = true;
    state.dsp.paused = false;
    if(smoke_mode) {
        state.dsp.elapsed_ms = 868000;
        state.dsp.doa_deg = 0.0f;
        state.dsp.doa_conf = 0.88f;
        state.dsp.db_fs = -14.0f;
        state.dsp.peak_pct = 68;
        state.dsp.mark_count = 3;
        snprintf(state.dsp.rec_mode, sizeof(state.dsp.rec_mode), "%.23s", desired_rec_mode);
        snprintf(state.dsp.scene, sizeof(state.dsp.scene), "%.31s",
                 strcmp(desired_rec_mode, "auto") == 0 ? "single_voice" : desired_rec_mode);
    }
    state.revision++;
    pthread_mutex_unlock(&mutex);

    if(smoke_mode) return;
    if(rec_worker_started) {
        pthread_join(rec_worker, NULL);
        rec_worker_started = false;
    }
    atomic_store(&rec_stop_flag, false);
    atomic_store(&rec_pause_flag, false);
    if(pthread_create(&rec_worker, NULL, rec_worker_main, NULL) == 0) {
        rec_worker_started = true;
        hw_haptic_rec();
    } else {
        pthread_mutex_lock(&mutex);
        state.dsp.recording = false;
        pthread_mutex_unlock(&mutex);
    }
}

void hw_rec_pause(void)
{
    atomic_store(&rec_pause_flag, true);
    pthread_mutex_lock(&mutex);
    if(state.dsp.recording) state.dsp.paused = true;
    state.revision++;
    pthread_mutex_unlock(&mutex);
}

void hw_rec_resume(void)
{
    atomic_store(&rec_pause_flag, false);
    pthread_mutex_lock(&mutex);
    if(state.dsp.recording) state.dsp.paused = false;
    state.revision++;
    pthread_mutex_unlock(&mutex);
}

void hw_rec_stop(void)
{
    atomic_store(&rec_stop_flag, true);
    atomic_store(&rec_pause_flag, false);
    if(smoke_mode) {
        pthread_mutex_lock(&mutex);
        state.dsp.recording = false;
        state.dsp.paused = false;
        state.revision++;
        pthread_mutex_unlock(&mutex);
        return;
    }
    if(rec_worker_started) {
        pthread_join(rec_worker, NULL);
        rec_worker_started = false;
    }
    hw_haptic_rec();
}

void hw_rec_mark(void)
{
    int pid = atomic_load(&dsp_child_pid);
    if(pid > 0) {
        kill((pid_t)pid, SIGHUP);
    }
    pthread_mutex_lock(&mutex);
    if(state.dsp.recording) {
        state.dsp.mark_count++;
        state.revision++;
    }
    pthread_mutex_unlock(&mutex);
    hw_haptic_mark();
}

void hw_rec_toggle_nr(void)
{
    int pid = atomic_load(&dsp_child_pid);
    if(pid > 0) {
        kill((pid_t)pid, SIGRTMIN + 1);
    }
    pthread_mutex_lock(&mutex);
    state.dsp.nr_on = !state.dsp.nr_on;
    state.revision++;
    pthread_mutex_unlock(&mutex);
    hw_haptic_tap();
}

void hw_rec_set_mode(const char *mode)
{
    if(!mode || !mode[0]) return;
    hw_rec_config_t config;
    hw_rec_config_get(&config);
    snprintf(config.mode, sizeof(config.mode), "%s", mode);
    hw_rec_config_save(&config);
}

void hw_rec_set_test_doa(float deg, float conf)
{
    pthread_mutex_lock(&mutex);
    while(deg < 0.0f) deg += 360.0f;
    while(deg >= 360.0f) deg -= 360.0f;
    state.dsp.doa_deg = deg;
    state.dsp.doa_conf = conf;
    state.revision++;
    pthread_mutex_unlock(&mutex);
}

/* =========================================================================
 * Recordings Library Scanner & Playback
 * ========================================================================= */

static uint32_t wav_duration_sec(const char *path, uint32_t file_size)
{
    FILE *f = fopen(path, "rb");
    if(!f) return 0;
    uint8_t hdr[44];
    size_t n = fread(hdr, 1, sizeof(hdr), f);
    fclose(f);
    if(n < 44 || memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) return 0;
    uint32_t byte_rate = (uint32_t)hdr[28] | ((uint32_t)hdr[29] << 8) |
                         ((uint32_t)hdr[30] << 16) | ((uint32_t)hdr[31] << 24);
    if(byte_rate == 0) return 0;
    uint32_t data_bytes = (file_size > 44) ? (file_size - 44) : 0;
    return data_bytes / byte_rate;
}

static int count_marks_sidecar(const char *wav_path)
{
    char mpath[280];
    snprintf(mpath, sizeof(mpath), "%s.marks.json", wav_path);
    FILE *f = fopen(mpath, "r");
    if(!f) return 0;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    int cnt = 0;
    const char *p = buf;
    while((p = strstr(p, "\"id\"")) != NULL) {
        cnt++;
        p += 4;
    }
    return cnt;
}

typedef struct {
    hw_recording_item_t item;
    time_t mtime;
} recording_scan_entry_t;

static int scan_one_dir(const char *dir, recording_scan_entry_t *entries, int count, int max_items)
{
    DIR *d = opendir(dir);
    if(!d) return count;
    struct dirent *ent;
    while((ent = readdir(d)) != NULL) {
        size_t len = strlen(ent->d_name);
        if(len < 5 || strcasecmp(ent->d_name + len - 4, ".wav") != 0) continue;
        recording_scan_entry_t candidate = {0};
        hw_recording_item_t *it = &candidate.item;
        snprintf(it->filename, sizeof(it->filename), "%.127s", ent->d_name);
        snprintf(it->fullpath, sizeof(it->fullpath), "%.120s/%.127s", dir, ent->d_name);
        struct stat st;
        if(stat(it->fullpath, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        candidate.mtime = st.st_mtime;
        int pos = 0;
        while(pos < count &&
              (entries[pos].mtime > candidate.mtime ||
               (entries[pos].mtime == candidate.mtime &&
                strcmp(entries[pos].item.filename, it->filename) >= 0))) pos++;
        if(pos >= max_items) continue;
        it->size_bytes = (uint32_t)st.st_size;
        it->duration_sec = wav_duration_sec(it->fullpath, it->size_bytes);
        struct tm lt;
        localtime_r(&st.st_mtime, &lt);
        strftime(it->date_str, sizeof(it->date_str), "%m/%d %H:%M", &lt);
        it->mark_count = count_marks_sidecar(it->fullpath);
        if(count < max_items) count++;
        memmove(entries + pos + 1, entries + pos,
                (size_t)(count - pos - 1) * sizeof(*entries));
        entries[pos] = candidate;
    }
    closedir(d);
    return count;
}

int hw_recordings_scan(hw_recording_item_t *items, int max_items)
{
    if(!items || max_items <= 0) return 0;
    if(smoke_mode) {
        int n = max_items < 3 ? max_items : 3;
        static const hw_recording_item_t samples[3] = {
            { "REC_20261203_140812.wav", "/data/recordings/REC_20261203_140812.wav", 4280000, 868, 3, "12/03 14:08" },
            { "REC_20261203_102205.wav", "/data/recordings/REC_20261203_102205.wav", 1920000, 312, 1, "12/03 10:22" },
            { "REC_20261202_184530.wav", "/data/recordings/REC_20261202_184530.wav", 6400000, 1420, 5, "12/02 18:45" },
        };
        memcpy(items, samples, (size_t)n * sizeof(*items));
        return n;
    }
    recording_scan_entry_t *entries = calloc((size_t)max_items, sizeof(*entries));
    if(!entries) return 0;
    /* Keep the newest N across both directories, not the first N readdir
     * happens to return; MIN_* and REC_* share the same mtime ordering. */
    int count = scan_one_dir(REC_DIR_PRIMARY, entries, 0, max_items);
    count = scan_one_dir(REC_DIR_LEGACY, entries, count, max_items);
    for(int i = 0; i < count; i++) items[i] = entries[i].item;
    free(entries);
    return count;
}

bool hw_playback_start(const char *wav_path)
{
    if(!wav_path || !wav_path[0]) return false;
    hw_playback_stop();
    if(smoke_mode) {
        pthread_mutex_lock(&mutex);
        snprintf(play_active_path, sizeof(play_active_path), "%s", wav_path);
        pthread_mutex_unlock(&mutex);
        return true;
    }
    prepare_speaker_mixer();
    pid_t child = fork();
    if(child == 0) {
        setpgid(0, 0);
        int null_fd = open("/dev/null", O_RDWR);
        if(null_fd >= 0) {
            dup2(null_fd, STDIN_FILENO);
            dup2(null_fd, STDOUT_FILENO);
            dup2(null_fd, STDERR_FILENO);
            if(null_fd > 2) close(null_fd);
        }
        char *argv[] = { "/usr/bin/aplay", "-q", "-D", "plughw:0,0", (char *)wav_path, NULL };
        execv(argv[0], argv);
        _exit(127);
    }
    if(child < 0) return false;
    setpgid(child, child);
    atomic_store(&play_child_pid, (int)child);
    pthread_mutex_lock(&mutex);
    snprintf(play_active_path, sizeof(play_active_path), "%s", wav_path);
    pthread_mutex_unlock(&mutex);
    return true;
}

void hw_playback_stop(void)
{
    int pid = atomic_exchange(&play_child_pid, -1);
    if(pid > 0) {
        kill((pid_t)pid, SIGTERM);
        int st = 0;
        waitpid((pid_t)pid, &st, 0);
    }
    pthread_mutex_lock(&mutex);
    play_active_path[0] = 0;
    pthread_mutex_unlock(&mutex);
}

bool hw_playback_is_active(char *out_path, size_t size)
{
    int pid = atomic_load(&play_child_pid);
    if(pid > 0) {
        int st = 0;
        if(waitpid((pid_t)pid, &st, WNOHANG) == (pid_t)pid) {
            atomic_store(&play_child_pid, -1);
            pthread_mutex_lock(&mutex);
            play_active_path[0] = 0;
            pthread_mutex_unlock(&mutex);
            pid = -1;
        }
    }
    pthread_mutex_lock(&mutex);
    bool active = smoke_mode ? (play_active_path[0] != 0) : (pid > 0);
    if(out_path && size) snprintf(out_path, size, "%s", active ? play_active_path : "");
    pthread_mutex_unlock(&mutex);
    return active;
}

bool hw_recording_delete(const char *wav_path)
{
    if(!wav_path || !wav_path[0]) return false;
    char cur[256];
    if(hw_playback_is_active(cur, sizeof(cur)) && strcmp(cur, wav_path) == 0) {
        hw_playback_stop();
    }
    if(smoke_mode) return true;
    bool ok = (unlink(wav_path) == 0);
    char mpath[280];
    snprintf(mpath, sizeof(mpath), "%s.marks.json", wav_path);
    unlink(mpath);
    return ok;
}

/* =========================================================================
 * Bluetooth Mic & Presenter Mode 2
 * ========================================================================= */

void hw_bt_mic_cmd(const char *cmd)
{
    if(!cmd || !cmd[0]) return;
    if(smoke_mode) {
        pthread_mutex_lock(&mutex);
        if(strcmp(cmd, "start") == 0) {
            state.bt_mic.running = true;
            state.bt_mic.nr_on = true;
            snprintf(state.bt_mic.phase, sizeof(state.bt_mic.phase), "streaming");
        } else if(strcmp(cmd, "stop") == 0) {
            state.bt_mic.running = false;
            snprintf(state.bt_mic.phase, sizeof(state.bt_mic.phase), "stopped");
        } else if(strcmp(cmd, "toggle-nr") == 0) {
            state.bt_mic.nr_on = !state.bt_mic.nr_on;
        } else if(strcmp(cmd, "pair") == 0) {
            state.bt_mic.pairing = !state.bt_mic.pairing;
        }
        state.revision++;
        pthread_mutex_unlock(&mutex);
        return;
    }
    pthread_mutex_lock(&mutex);
    snprintf(desired_bt_mic_cmd, sizeof(desired_bt_mic_cmd), "%s", cmd);
    if(strcmp(cmd, "pair") == 0) state.bt_mic.pairing = true;
    pthread_mutex_unlock(&mutex);
    schedule(JOB_BT_MIC);
}

void hw_bt_mic_refresh(void)
{
    if(!smoke_mode) refresh_bt_mic_state_locked_free();
}

bool hw_mode2_set(bool active)
{
    pthread_mutex_lock(&mutex);
    state.bt_mic.mode2_active = active;
    state.revision++;
    pthread_mutex_unlock(&mutex);
    if(smoke_mode) return true;
    ensure_dir("/run/sogou");
    if(active) {
        return write_text_atomic(MODE2_FLAG_PATH, "1\n");
    } else {
        return (unlink(MODE2_FLAG_PATH) == 0 || errno == ENOENT);
    }
}

bool hw_mode2_get(void)
{
    pthread_mutex_lock(&mutex);
    bool a = state.bt_mic.mode2_active;
    pthread_mutex_unlock(&mutex);
    return a;
}

/* =========================================================================
 * Power & Suspend Worker
 * ========================================================================= */

static void do_suspend_to_ram(void)
{
    pthread_mutex_lock(&mutex);
    if(state.dsp.recording) {
        pthread_mutex_unlock(&mutex);
        hw_post_notice("录音中无法休眠");
        return;
    }
    state.suspend_busy = true;
    pthread_mutex_unlock(&mutex);

    uint32_t lift_start = hw_millis();
    while(atomic_load(&pointer_down) && hw_millis() - lift_start < 250u)
        usleep(5000);
    atomic_store(&suspend_input_paused, true);
    if(!hw_screen_sleep(true)) {
        pthread_mutex_lock(&mutex);
        state.suspend_busy = false;
        pthread_mutex_unlock(&mutex);
        atomic_store(&suspend_input_paused, false);
        hw_post_notice("无法关闭背光，休眠已取消");
        return;
    }
    apply_led_state("sleep");
    sync();

    bool ok = write_sysfs_text("/sys/power/state", "mem\n");
    if(!ok) ok = write_sysfs_text("/sys/power/state", "freeze\n");
    atomic_store(&ignore_power_key_until_ms, hw_millis() + 700u);
    pthread_mutex_lock(&input_mutex);
    for(int i = 0; i < device_count; i++) {
        struct input_event ev;
        while(read(devices[i].fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {}
        devices[i].contact = false;
        devices[i].dropped = false;
    }
    memset(slots, 0, sizeof(slots));
    pointer_pt.down = false;
    atomic_store(&pointer_down, false);
    qread = qwrite = 0;
    pointer_reset_pending = true;
    pthread_mutex_unlock(&input_mutex);
    hw_touch_activity();
    pthread_mutex_lock(&mutex);
    state.suspend_busy = false;
    state.revision++;
    pthread_mutex_unlock(&mutex);
    hw_screen_sleep(false);
    atomic_store(&suspend_input_paused, false);
    if(!ok) hw_post_notice("休眠失败");
    update_stats();
}

static bool load_json(const char *path, char *buf, size_t size)
{
    FILE *f = fopen(path, "r");
    if(!f) return false;
    size_t n = fread(buf, 1, size - 1, f);
    bool ok = !ferror(f);
    fclose(f);
    buf[n] = 0;
    return ok && n > 0;
}

static bool valid_mac(const char *mac)
{
    if(!mac || strlen(mac) != 17) return false;
    for(int i = 0; i < 17; i++)
        if(i % 3 == 2 ? mac[i] != ':' : !isxdigit((unsigned char)mac[i])) return false;
    return true;
}

static void queue_control(const char *bin, const char *arg1, const char *arg2, int timeout_ms)
{
    if(smoke_mode) return;
    pthread_mutex_lock(&mutex);
    unsigned next = (control_write + 1u) % 32u;
    if(next == control_read) {
        pthread_mutex_unlock(&mutex);
        hw_post_notice("操作队列已满");
        return;
    }
    control_command_t *cmd = &control_queue[control_write];
    snprintf(cmd->bin, sizeof(cmd->bin), "%s", bin);
    snprintf(cmd->arg1, sizeof(cmd->arg1), "%s", arg1);
    snprintf(cmd->arg2, sizeof(cmd->arg2), "%s", arg2 ? arg2 : "");
    cmd->timeout_ms = timeout_ms;
    control_write = next;
    if(strcmp(bin, USB_GADGET_BIN) == 0) usb_config_pending++;
    jobs |= JOB_CONTROL;
    pthread_cond_signal(&condition);
    pthread_mutex_unlock(&mutex);
}

static void run_controls(void)
{
    for(;;) {
        pthread_mutex_lock(&mutex);
        if(control_read == control_write || atomic_load(&stopping)) {
            pthread_mutex_unlock(&mutex);
            break;
        }
        control_command_t cmd = control_queue[control_read];
        control_read = (control_read + 1u) % 32u;
        pthread_mutex_unlock(&mutex);
        char output[8192] = "";
        char *argv[] = { cmd.bin, cmd.arg1, cmd.arg2[0] ? cmd.arg2 : NULL, NULL };
        /* OTA must outlive UI restarts and leave the hardware worker responsive
         * throughout download/verification/install. Use one transient unit. */
        char *ota_argv[] = { "/bin/systemd-run", "--no-block", "--collect",
                             "--unit=sogou-ota-ui", OTA_BIN, cmd.arg1, NULL };
        int rc = run_command(strcmp(cmd.bin, OTA_BIN) == 0 && systemd_running() ? ota_argv : argv,
                             output, sizeof(output), (unsigned)cmd.timeout_ms);
        if(strcmp(cmd.bin, USB_GADGET_BIN) == 0) {
            pthread_mutex_lock(&mutex);
            usb_config_pending--;
            pthread_mutex_unlock(&mutex);
        }
        if(strcmp(cmd.bin, "/bin/timedatectl") == 0 && strcmp(cmd.arg1, "show") == 0 && rc == 0) {
            pthread_mutex_lock(&mutex);
            time_ntp = strstr(output, "NTP=yes") != NULL;
            state.revision++;
            pthread_mutex_unlock(&mutex);
        }
        if(rc != 0) {
            char message[160];
            snprintf(message, sizeof(message), "操作失败：%.40s (退出 %d)", cmd.arg1, rc);
            hw_post_notice(message);
        }
        if(strcmp(cmd.bin, BT_CTL_BIN) == 0 && strcmp(cmd.arg1, "status") == 0 && rc == 0) {
            char address[32] = "";
            if(json_get_str(output, "adapter_mac", address, sizeof(address)) && valid_mac(address)) {
                pthread_mutex_lock(&mutex);
                snprintf(bt_adapter_mac, sizeof(bt_adapter_mac), "%s", address);
                state.revision++;
                pthread_mutex_unlock(&mutex);
            }
        }
        if(strcmp(cmd.bin, BT_CTL_BIN) == 0 && rc == 0 &&
           (strcmp(cmd.arg1, "devices") == 0 || strcmp(cmd.arg1, "scan") == 0)) {
            hw_bt_device_t found[32];
            int count = 0;
            const char *p = output;
            while((p = strchr(p, '{')) != NULL && count < 32) {
                const char *end = strchr(p, '}');
                if(!end) break;
                char item[512];
                size_t len = (size_t)(end - p + 1);
                if(len >= sizeof(item)) { p = end + 1; continue; }
                memcpy(item, p, len); item[len] = 0;
                hw_bt_device_t *d = &found[count];
                memset(d, 0, sizeof(*d));
                json_get_str(item, "address", d->mac, sizeof(d->mac));
                if(!d->mac[0]) json_get_str(item, "mac", d->mac, sizeof(d->mac));
                json_get_str(item, "name", d->name, sizeof(d->name));
                json_get_bool(item, "connected", &d->connected);
                json_get_bool(item, "paired", &d->paired);
                if(valid_mac(d->mac)) count++;
                p = end + 1;
            }
            pthread_mutex_lock(&mutex);
            memcpy(bt_devices, found, (size_t)count * sizeof(found[0]));
            bt_device_count = count;
            state.revision++;
            pthread_mutex_unlock(&mutex);
        }
        if(strcmp(cmd.bin, "/bin/date") == 0 && rc == 0) {
            char *clock_argv[] = { "/sbin/hwclock", "-w", NULL };
            if(run_command(clock_argv, output, sizeof(output), 4000) != 0)
                hw_post_notice("硬件时钟写入失败");
        }
    }
}

static void probe_ssh_service(void)
{
    bool saved;
    if(read_ssh_preference(&saved)) return;
    char out[128];
    bool systemd = systemd_running();
    char *argv[] = { systemd ? "/bin/systemctl" : "/usr/bin/s6-svstat",
                     systemd ? "is-active" : "-o", systemd ? "ssh.service" : "up",
                     systemd ? NULL : "/run/service/sshd", NULL };
    int rc = run_command(argv, out, sizeof(out), 2000);
    int observed = systemd ? (rc == 0 ? 1 :
                   strncmp(out, "inactive\n", 9) == 0 ||
                   strncmp(out, "failed\n", 7) == 0 ? 0 : -1) :
                   rc != 0 ? -1 : strncmp(out, "true", 4) == 0 ? 1 :
                   strncmp(out, "false", 5) == 0 ? 0 : -1;
    pthread_mutex_lock(&mutex);
    if(ssh_service_state != observed) {
        ssh_service_state = observed;
        state.revision++;
    }
    pthread_mutex_unlock(&mutex);
}

static void do_enter_minimal_mode(void)
{
    pthread_mutex_lock(&mutex);
    bool recording = state.dsp.recording;
    pthread_mutex_unlock(&mutex);
    if(recording) {
        pthread_mutex_lock(&mutex);
        minimal_switching = false;
        pthread_mutex_unlock(&mutex);
        hw_post_notice("录音中无法进入极简模式");
        return;
    }
    char out[256];
    char *argv[] = { MINIMAL_MODE_BIN, "minimal", NULL };
    int rc = run_command(argv, out, sizeof(out), 15000);
    if(rc != 0) {
        pthread_mutex_lock(&mutex);
        minimal_switching = false;
        pthread_mutex_unlock(&mutex);
        fprintf(stderr, "sogou: minimal mode failed (exit %d): %s\n", rc, out);
        char notice[160];
        snprintf(notice, sizeof(notice), "进入极简模式失败 (退出 %d)：%.96s", rc, out);
        hw_post_notice(notice);
    }
}

static void *worker_main(void *unused)
{
    (void)unused;
    while(!atomic_load(&stopping)) {
        pthread_mutex_lock(&mutex);
        while(!jobs && !atomic_load(&stopping)) pthread_cond_wait(&condition, &mutex);
        unsigned pending = jobs;
        jobs = 0;
        hw_power_cmd_t pcmd = pending_power_cmd;
        bool wifi_en = desired_wifi_en;
        bool bt_en = desired_bt_en;
        bool bt_disc = desired_bt_disc;
        bool ssh_en = desired_ssh_enabled;
        char btm_cmd[32];
        snprintf(btm_cmd, sizeof(btm_cmd), "%s", desired_bt_mic_cmd);
        desired_bt_mic_cmd[0] = 0;
        char w_ssid[64], w_pass[128], u_mode[24];
        snprintf(w_ssid, sizeof(w_ssid), "%s", desired_wifi_ssid);
        snprintf(w_pass, sizeof(w_pass), "%s", desired_wifi_pass);
        snprintf(u_mode, sizeof(u_mode), "%s", desired_usb_mode);
        pthread_mutex_unlock(&mutex);

        if(atomic_load(&stopping)) break;
        if(pending & JOB_MARK_TICK2) {
            usleep(77000); /* first 22ms pulse + 55ms gap */
            hw_haptic_ms(22, 0xC000);
        }
        if(pending & JOB_STATS) {
            update_stats();
            probe_ssh_service();
        }
        if(pending & JOB_SSH) {
            char out[128];
            int rc = ssh_service_toggle(ssh_en, out, sizeof(out));
            if(rc != 0)
                hw_post_notice("SSH 服务切换失败");
        }
        if(pending & JOB_MINIMAL) do_enter_minimal_mode();
        if(pending & JOB_CONTROL) run_controls();
        if(pending & JOB_AUDIO) audio_list();
        if(pending & JOB_BEEP) audio_beep();
        if(pending & JOB_REC_PLAY) audio_rec_play();
        if(pending & JOB_WIFI) wifi_scan();
        if(pending & JOB_WIFI_CONN) wifi_connect_job(w_ssid, w_pass);
        if(pending & JOB_WIFI_ACTION) run_wifi_actions();
        if(pending & JOB_BT_DISC) {
            char out[256];
            int rc = -1;
            if(access(BT_CTL_BIN, X_OK) == 0) {
                char *argv[] = { BT_CTL_BIN, "discoverable", bt_disc ? "on" : "off", NULL };
                rc = run_command(argv, out, sizeof(out), 4000);
            } else {
                if(bt_disc) {
                    char *rf[] = { "/usr/sbin/rfkill", "unblock", "bluetooth", NULL };
                    run_command(rf, out, sizeof(out), 2000);
                    char *c1[] = { "/usr/bin/bluetoothctl", "power", "on", NULL };
                    char *c2[] = { "/usr/bin/bluetoothctl", "system-alias", "Sogou E1", NULL };
                    char *c3[] = { "/usr/bin/bluetoothctl", "pairable", "on", NULL };
                    char *c4[] = { "/usr/bin/bluetoothctl", "discoverable", "on", NULL };
                    run_command(c1, out, sizeof(out), 3000);
                    run_command(c2, out, sizeof(out), 3000);
                    run_command(c3, out, sizeof(out), 3000);
                    rc = run_command(c4, out, sizeof(out), 3000);
                } else {
                    char *c4[] = { "/usr/bin/bluetoothctl", "discoverable", "off", NULL };
                    rc = run_command(c4, out, sizeof(out), 3000);
                }
            }
            pthread_mutex_lock(&mutex);
            state.bt_discoverable = bt_disc && (rc == 0);
            if(bt_disc && rc == 0) state.bt_enabled = true;
            state.revision++;
            pthread_mutex_unlock(&mutex);
            hw_post_notice(bt_disc ? "蓝牙已可被发现 (Sogou E1)" : "已关闭蓝牙可见");
        }
        if(pending & JOB_USB_MODE) {
            char out[256];
            int rc = -1;
            if(access(USB_GADGET_BIN, X_OK) == 0) {
                char *argv[] = { USB_GADGET_BIN, u_mode, NULL };
                rc = run_command(argv, out, sizeof(out), 8000);
            }
            update_power_stats();
            if(rc == 0) {
                char msg[96];
                snprintf(msg, sizeof(msg), "USB 已切换：%s", usb_mode_label_zh(u_mode));
                hw_post_notice(msg);
            } else {
                hw_post_notice("USB 模式切换失败");
            }
        }

        if(pending & JOB_BT_MIC) {
            if(btm_cmd[0] && access(BT_MIC_BIN, X_OK) == 0) {
                char out[256];
                if(strcmp(btm_cmd, "pair") == 0) {
                    char *argv[] = { BT_MIC_BIN, "pair", "60", NULL };
                    run_command(argv, out, sizeof(out), 62000);
                    pthread_mutex_lock(&mutex);
                    state.bt_mic.pairing = false;
                    pthread_mutex_unlock(&mutex);
                } else {
                    char *argv[] = { BT_MIC_BIN, btm_cmd, NULL };
                    int rc = run_command(argv, out, sizeof(out), 36000);
                    if(strcmp(btm_cmd, "start") == 0 && rc == 0) hw_led_state("bt_mic");
                    else if(strcmp(btm_cmd, "stop") == 0) hw_led_state("idle");
                }
                refresh_bt_mic_state_locked_free();
            }
        }
        if(pending & JOB_WIFI_TOG) {
            char out[128];
            char *argv[] = { "/usr/bin/nmcli", "radio", "wifi", wifi_en ? "on" : "off", NULL };
            char *ctl[] = { WIFI_CTL_BIN, "toggle", wifi_en ? "on" : "off", NULL };
            int rc = run_command(access(WIFI_CTL_BIN, X_OK) == 0 ? ctl : argv, out, sizeof(out), 4000);
            update_stats();
            hw_post_notice(rc == 0 ? (wifi_en ? "WLAN 已开启" : "WLAN 已关闭") : "WLAN 开关不可用");
        }
        if(pending & JOB_BT_TOG) {
            char out[128];
            char *argv[] = { "/usr/sbin/rfkill", bt_en ? "unblock" : "block", "bluetooth", NULL };
            char *ctl[] = { BT_CTL_BIN, "power", bt_en ? "on" : "off", NULL };
            int rc = run_command(access(BT_CTL_BIN, X_OK) == 0 ? ctl : argv, out, sizeof(out), 3000);
            if(rc != 0) {
                char *argv2[] = { "/usr/bin/bluetoothctl", "power", bt_en ? "on" : "off", NULL };
                rc = run_command(argv2, out, sizeof(out), 3000);
            }
            update_stats();
            hw_post_notice(rc == 0 ? (bt_en ? "蓝牙已开启" : "蓝牙已关闭") : "蓝牙开关不可用");
        }
        if(pending & JOB_POWER) {
            if(pcmd == HW_POWER_SUSPEND) {
                do_suspend_to_ram();
            } else {
                /* sogou-final-haptic owns the sole shutdown/reboot pulse. */
                apply_led_state("sleep");
                sync();
                char out[256];
                if(system_power(pcmd, out, sizeof(out)) != 0)
                    hw_post_notice("电源操作失败");
            }
        }
    }
    return NULL;
}

static void *volume_main(void *unused)
{
    (void)unused;
    mixer_volume(false);
    while(!atomic_load(&stopping)) {
        pthread_mutex_lock(&mutex);
        while(!volume_requested && !atomic_load(&stopping)) pthread_cond_wait(&volume_condition, &mutex);
        volume_requested = false;
        pthread_mutex_unlock(&mutex);
        if(atomic_load(&stopping)) break;
        mixer_volume(true);
    }
    return NULL;
}

/* =========================================================================
 * Input Discovery & Touch/Key Polling
 * ========================================================================= */

static void enqueue_touch(touch_point_t pt)
{
    atomic_store(&pointer_down, pt.down);
    if(hw_screen_filter_touch(pt.x, pt.y, pt.down, hw_millis())) return;
    if(pt.down) hw_touch_activity();
    unsigned next = (qwrite + 1) % 128;
    if(next == qread) qread = (qread + 1) % 128;
    queue[qwrite] = pt;
    qwrite = next;
}

static int scaled_coord(int value, int min, int max)
{
    return max > min ? clamp_i((int)(((int64_t)value - min) * 319 / (max - min)), 0, 319) : clamp_i(value, 0, 319);
}

static void discover_inputs(void)
{
    glob_t paths = {0};
    if(glob("/dev/input/event*", 0, NULL, &paths) != 0) { globfree(&paths); return; }
    bool found_touch = false;
    for(size_t i = 0; i < paths.gl_pathc; i++) {
        int fd = open(paths.gl_pathv[i], O_RDWR | O_NONBLOCK | O_CLOEXEC);
        bool writable = fd >= 0;
        if(fd < 0) fd = open(paths.gl_pathv[i], O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if(fd < 0) continue;

        unsigned long absbits[BIT_WORDS(ABS_CNT)] = {0};
        unsigned long keybits[BIT_WORDS(KEY_CNT)] = {0};
        unsigned long ffbits[BIT_WORDS(FF_CNT)] = {0};
        char name[128] = "Unknown input";
        ioctl(fd, EVIOCGNAME(sizeof(name)), name);
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits);
        ioctl(fd, EVIOCGBIT(EV_FF, sizeof(ffbits)), ffbits);

        bool mt = HAS_BIT(absbits, ABS_MT_POSITION_X) && HAS_BIT(absbits, ABS_MT_POSITION_Y);
        bool touch = mt || (HAS_BIT(absbits, ABS_X) && HAS_BIT(absbits, ABS_Y) && HAS_BIT(keybits, BTN_TOUCH));
        bool keys = HAS_BIT(keybits, KEY_VOLUMEUP) || HAS_BIT(keybits, KEY_VOLUMEDOWN) ||
                    HAS_BIT(keybits, KEY_POWER) || HAS_BIT(keybits, KEY_PLAY) ||
                    HAS_BIT(keybits, KEY_MODE) || HAS_BIT(keybits, KEY_MICMUTE);

        if(writable && HAS_BIT(ffbits, FF_RUMBLE) && vibrator_fd < 0) {
            vibrator_fd = fd;
            continue;
        }
        if((touch && !found_touch) || keys) {
            if(device_count >= 32) { close(fd); continue; }
            input_device_t *dev = &devices[device_count++];
            *dev = (input_device_t){
                .fd = fd, .touch = touch && !found_touch, .mt = mt,
                .tracking = HAS_BIT(absbits, ABS_MT_TRACKING_ID),
                .has_btn_touch = HAS_BIT(keybits, BTN_TOUCH),
                .xmax = 319, .ymax = 319
            };
            if(dev->touch) {
                struct input_absinfo info;
                if(ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_X : ABS_X), &info) == 0) { dev->xmin = info.minimum; dev->xmax = info.maximum; }
                if(ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_Y : ABS_Y), &info) == 0) { dev->ymin = info.minimum; dev->ymax = info.maximum; }
                found_touch = true;
            }
            size_t used = strlen(state.input_names);
            snprintf(state.input_names + used, sizeof(state.input_names) - used, "%s%s", used ? ", " : "", name);
        } else {
            close(fd);
        }
    }
    globfree(&paths);
}

int hw_init(bool smoke, hw_key_cb_t callback)
{
    smoke_mode = smoke;
    ssh_default_enabled = ssh_build_default();
    ssh_service_state = -1;
    minimal_switching = false;
    key_callback = callback;
    hw_touch_activity();
    memset(&state, 0, sizeof(state));
    state.battery = 86;
    state.temperature = -1.0f;
    state.volume = 75;
    state.brightness = 78;
    state.led_effects_enabled = true;
    state.sound_mode = HW_SOUND_RING;
    load_ui_prefs();
    state.battery_cfg = (hw_battery_cfg_t){
        .charge_limit_pct = 90, .hysteresis_pct = 5, .smooth_charge = true,
        .low_power_pct = 15, .critical_shutdown_pct = 3, .critical_voltage_mv = 3450
    };
    hw_build_info_t build;
    hw_build_get_info(&build);
    snprintf(state.os, sizeof(state.os), "%.95s", build.base_system);
    snprintf(state.rauc_slot, sizeof(state.rauc_slot), "槽位 A");
    snprintf(state.usb_mode_id, sizeof(state.usb_mode_id), "charge");
    snprintf(state.usb_mode, sizeof(state.usb_mode), "仅充电 (就绪)");
    snprintf(state.dsp.rec_mode, sizeof(state.dsp.rec_mode), "auto");
    desired_rec_rate = 96000;
    desired_rec_dual_save = false;
    snprintf(desired_rec_mode, sizeof(desired_rec_mode), "auto");
    if(!smoke) {
        char json[256], mode[24];
        double rate;
        if(load_json(REC_CFG_PATH, json, sizeof(json))) {
            if(json_get_str(json, "mode", mode, sizeof(mode)) &&
               (!strcmp(mode, "auto") || !strcmp(mode, "directional") ||
                !strcmp(mode, "conference") || !strcmp(mode, "music_live")))
                snprintf(desired_rec_mode, sizeof(desired_rec_mode), "%s", mode);
            if(json_get_double(json, "sample_rate", &rate) && (rate == 48000 || rate == 96000 || rate == 16000))
                desired_rec_rate = (unsigned)rate;
            json_get_bool(json, "dual_save", &desired_rec_dual_save);
        }
        snprintf(state.dsp.rec_mode, sizeof(state.dsp.rec_mode), "%s", desired_rec_mode);
    }
    state.dsp.doa_deg = 0.0f;
    snprintf(state.audio, sizeof(state.audio), "声卡检测中…");
    snprintf(state.audio_test_status, sizeof(state.audio_test_status), "点击开始扬声器与 8 麦自检");
    snprintf(state.wifi_list, sizeof(state.wifi_list), "点击扫描附近 WLAN");
    snprintf(state.wifi_status, sizeof(state.wifi_status), "点击扫描附近网络");

    struct utsname sys;
    if(uname(&sys) == 0) snprintf(state.kernel, sizeof(state.kernel), "%.95s", sys.release);
    gethostname(state.hostname, sizeof(state.hostname) - 1);

    if(smoke) {
        state.battery = 86;
        state.battery_volts = 4.18f;
        state.battery_ma = 420;
        state.charging = true;
        state.usb_online = true;
        snprintf(state.battery_status, sizeof(state.battery_status), "充电中");
        state.temperature = 36.4f;
        state.cpu_mhz = 1008;
        state.volume = 75;
        state.brightness = 78;
        state.wifi = true;
        state.wifi_enabled = true;
        state.bt_present = true;
        state.bt_enabled = false;
        state.led_effects_enabled = true;
        state.power_saver_enabled = false;
        state.sound_mode = HW_SOUND_RING;
        state.ram_used_mib = 138;
        state.ram_total_mib = 512;
        state.disk_used_gib = 2.6;
        state.disk_total_gib = 7.3;
        state.dsp = (hw_dsp_telemetry_t){
            .recording = true, .paused = false, .nr_on = true,
            .rec_mode = "auto",
            .scene = "single_voice", .doa_deg = 0.0f, .doa_conf = 0.88f,
            .db_fs = -14.0f, .peak_pct = 68, .elapsed_ms = 868000,
            .mark_count = 3, .current_file = "REC_20261203_140812.wav"
        };
        state.bt_mic = (hw_bt_mic_status_t){
            .running = false, .nr_on = true, .mode2_active = false,
            .pairing = false, .phase = "stopped", .device = "MacBook Pro",
            .codec = "mSBC", .stream_rate = 16000
        };
        snprintf(state.kernel, sizeof(state.kernel), "6.12.69-sogou-e1");
        snprintf(state.hostname, sizeof(state.hostname), "sogou-e1");
        snprintf(state.ip, sizeof(state.ip), "192.168.1.85");
        snprintf(state.wifi_ssid, sizeof(state.wifi_ssid), "Studio-5G");
        snprintf(state.wifi_status, sizeof(state.wifi_status), "已连接 Studio-5G");
        snprintf(state.usb_mode_id, sizeof(state.usb_mode_id), "composite");
        snprintf(state.usb_mode, sizeof(state.usb_mode), "文件传输 + ADB (已连接)");
        snprintf(state.rauc_slot, sizeof(state.rauc_slot), "槽位 A");
        snprintf(state.input_names, sizeof(state.input_names), "st1633i, adc-keys, rk816-pwrkey");
        snprintf(state.audio_test_status, sizeof(state.audio_test_status), "录放自检通过 · 峰值 72%%");
        snprintf(state.audio, sizeof(state.audio), "声卡 0: rk3308-acodec\n声卡 1: 6麦 PDM 阵列\n声卡 2: AC107 双指向");
        snprintf(state.wifi_list, sizeof(state.wifi_list), "Studio-5G  92%%  WPA2\nSogou-Lab  78%%  WPA2\nOffice-Guest  65%%  开放");
        wifi_net_count = 4;
        wifi_nets[0] = (hw_wifi_net_t){ "Studio-5G", 92, true, true, true };
        wifi_nets[1] = (hw_wifi_net_t){ "Sogou-Lab", 78, true, true, false };
        wifi_nets[2] = (hw_wifi_net_t){ "Office-Guest", 65, false, false, false };
        wifi_nets[3] = (hw_wifi_net_t){ "Pixel-Hotspot", 84, true, false, false };
        wifi_detail = (hw_wifi_detail_t){
            .connected = true, .signal_dbm = -55, .signal_pct = 90, .frequency_mhz = 2437,
            .ssid = "Studio-5G", .security = "WPA2-PSK", .network_type = "DHCP",
            .ip = "192.168.1.244", .gateway = "192.168.1.1",
            .dns = "192.168.1.1, 1.1.1.1", .mac_mode = "permanent"
        };
        snprintf(state.ip, sizeof(state.ip), "%s", wifi_detail.ip);
        return 0;
    }

    backlight_max = read_int(BACKLIGHT_DIR "max_brightness", 255);
    if(backlight_max <= 0) backlight_max = 255;
    brightness_saved = state.brightness;

    hw_battery_cfg_load(&state.battery_cfg);
    hw_ui_prefs_save(&ui_prefs);

    discover_inputs();
    atomic_store(&stopping, false);
    led_requested = true;
    if(pthread_create(&led_worker, NULL, led_main, NULL) != 0) return -1;
    led_worker_started = true;
    jobs = JOB_STATS | JOB_AUDIO;
    hw_presenter_set_active(false);
    if(pthread_create(&worker, NULL, worker_main, NULL) != 0) return -1;
    worker_started = true;
    queue_control(BT_CTL_BIN, "status", NULL, 8000);
    queue_control(BT_CTL_BIN, "devices", NULL, 8000);
    queue_control("/bin/timedatectl", "show", "--property=NTP", 8000);
    if(pthread_create(&volume_worker, NULL, volume_main, NULL) != 0) return -1;
    volume_worker_started = true;
    stats_stop_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if(stats_stop_fd < 0) {
        hw_shutdown();
        return -1;
    }
    if(pthread_create(&stats_worker, NULL, stats_main, NULL) != 0) {
        close(stats_stop_fd);
        stats_stop_fd = -1;
        hw_shutdown();
        return -1;
    }
    return 0;
}

void hw_poll_input(void)
{
    pthread_mutex_lock(&input_mutex);
    if(atomic_load(&suspend_input_paused)) {
        pthread_mutex_unlock(&input_mutex);
        return;
    }
    for(int i = 0; i < device_count; i++) {
        input_device_t *dev = &devices[i];
        struct input_event event;
        int budget = 256;
        while(budget-- > 0 && read(dev->fd, &event, sizeof(event)) == (ssize_t)sizeof(event)) {
            if(dev->dropped) {
                if(event.type != EV_SYN || event.code != SYN_REPORT) continue;
                dev->dropped = false;
                unsigned long keys[BIT_WORDS(KEY_CNT)] = {0};
                ioctl(dev->fd, EVIOCGKEY(sizeof(keys)), keys);
                dev->contact = HAS_BIT(keys, BTN_TOUCH);
                if(dev->tracking) {
                    int ids[17] = { ABS_MT_TRACKING_ID };
                    if(ioctl(dev->fd, EVIOCGMTSLOTS(sizeof(ids)), ids) == 0)
                        for(int s = 0; s < 16; s++) slots[s].down = ids[s + 1] >= 0;
                }
                struct input_absinfo info;
                if(ioctl(dev->fd, EVIOCGABS(dev->mt ? ABS_MT_POSITION_X : ABS_X), &info) == 0)
                    pointer_pt.x = scaled_coord(info.value, dev->xmin, dev->xmax);
                if(ioctl(dev->fd, EVIOCGABS(dev->mt ? ABS_MT_POSITION_Y : ABS_Y), &info) == 0)
                    pointer_pt.y = scaled_coord(info.value, dev->ymin, dev->ymax);
                pointer_pt.down = dev->contact;
                if(dev->tracking && !dev->has_btn_touch)
                    for(int s = 0; s < 16; s++) pointer_pt.down |= slots[s].down;
                enqueue_touch(pointer_pt);
                continue;
            }
            if(event.type == EV_KEY) {
                if(dev->touch && event.code == BTN_TOUCH) {
                    dev->contact = event.value != 0;
                    if(!dev->contact) memset(slots, 0, sizeof(slots));
                    pointer_pt.down = dev->contact;
                } else if(key_callback) {
                    if(event.code == KEY_POWER) {
                        uint32_t deadline = atomic_load(&ignore_power_key_until_ms);
                        uint32_t remaining = deadline - hw_millis();
                        if(deadline && remaining && remaining <= 700u) continue;
                        if(deadline) atomic_store(&ignore_power_key_until_ms, 0);
                    }
                    if(event.value != 0) hw_touch_activity();
                    key_callback(event.code, event.value);
                }
            }
            if(!dev->touch) continue;
            if(event.type == EV_ABS) {
                if(event.code == ABS_MT_SLOT) dev->slot = clamp_i(event.value, 0, 15);
                if(event.code == ABS_MT_TRACKING_ID) slots[dev->slot].down = event.value >= 0;
                if(event.code == ABS_MT_POSITION_X) slots[dev->slot].x = scaled_coord(event.value, dev->xmin, dev->xmax);
                if(event.code == ABS_MT_POSITION_Y) slots[dev->slot].y = scaled_coord(event.value, dev->ymin, dev->ymax);
                if(event.code == ABS_X) pointer_pt.x = scaled_coord(event.value, dev->xmin, dev->xmax);
                if(event.code == ABS_Y) pointer_pt.y = scaled_coord(event.value, dev->ymin, dev->ymax);
            }
            if(event.type == EV_SYN && event.code == SYN_DROPPED) {
                memset(slots, 0, sizeof(slots));
                pointer_pt.down = false;
                dev->dropped = true;
                enqueue_touch(pointer_pt);
            }
            if(event.type == EV_SYN && event.code == SYN_REPORT) {
                touch_point_t pt = pointer_pt;
                if(dev->mt) {
                    bool any = false;
                    for(int s = 0; s < 16; s++) if(slots[s].down) { pt = slots[s]; any = true; break; }
                    if(!any && !dev->tracking && dev->contact) { pt = slots[dev->slot]; pt.down = true; }
                    else if(!any) pt.down = false;
                    if(dev->has_btn_touch && !dev->contact) pt.down = false;
                }
                pointer_pt = pt;
                atomic_store(&pointer_down, pt.down);
                enqueue_touch(pt);
            }
        }
    }
    pthread_mutex_unlock(&input_mutex);
}

static bool hit_has_flag(lv_obj_t *obj, int32_t x, int32_t y, lv_obj_flag_t flag, bool check_scroll_ver)
{
    if(!obj || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return false;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    if(x < a.x1 || x > a.x2 || y < a.y1 || y > a.y2) return false;
    if(check_scroll_ver) {
        if(!lv_obj_check_type(obj, &lv_label_class) &&
           lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLLABLE) &&
           (lv_obj_get_scroll_dir(obj) & LV_DIR_VER) &&
           (lv_obj_get_scroll_top(obj) > 0 || lv_obj_get_scroll_bottom(obj) > 0)) {
            return true;
        }
    } else if(lv_obj_has_flag(obj, flag)) {
        return true;
    }
    uint32_t cnt = lv_obj_get_child_count(obj);
    for(uint32_t i = cnt; i > 0; i--) {
        if(hit_has_flag(lv_obj_get_child(obj, i - 1), x, y, flag, check_scroll_ver)) return true;
    }
    return false;
}

static lv_obj_t *touch_hit_root(int32_t x, int32_t y)
{
    lv_obj_t *layer = lv_layer_top();
    for(uint32_t i = lv_obj_get_child_count(layer); i > 0; i--) {
        lv_obj_t *child = lv_obj_get_child(layer, i - 1);
        if(lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) continue;
        lv_area_t bounds;
        lv_obj_get_coords(child, &bounds);
        if(x >= bounds.x1 && x <= bounds.x2 && y >= bounds.y1 && y <= bounds.y2)
            return child;
    }
    return lv_screen_active();
}

void hw_touch_set_swipe_cb(hw_swipe_cb_t cb)
{
    swipe_callback = cb;
}
void hw_touch_set_drag_cb(hw_drag_cb_t cb) { drag_callback = cb; }

void hw_touch_arb_reset(void)
{
    memset(&touch_arb, 0, sizeof(touch_arb));
}

bool hw_touch_arb_is_dragging(void)
{
    return touch_arb.is_dragging;
}

void hw_touch_arb_feed(lv_indev_t *indev, lv_indev_data_t *data)
{
    if(!data) return;
    int32_t x = data->point.x;
    int32_t y = data->point.y;

    if(data->state == LV_INDEV_STATE_PRESSED) {
        if(!touch_arb.active) {
            touch_arb.active = true;
            touch_arb.down_x = touch_arb.cur_x = x;
            touch_arb.down_y = touch_arb.cur_y = y;
            touch_arb.max_dist_sq = 0;
            touch_arb.is_dragging = false;
            touch_arb.suppressed = false;
            touch_arb.drag_claimed = false;
            lv_obj_t *scr = touch_hit_root(x, y);
            touch_arb.slider_capture = hit_has_flag(scr, x, y, M3_FLAG_SLIDER, false);
            touch_arb.on_scrollable = hit_has_flag(scr, x, y, 0, true);
        } else {
            touch_arb.cur_x = x;
            touch_arb.cur_y = y;
            int32_t dx = x - touch_arb.down_x;
            int32_t dy = y - touch_arb.down_y;
            int32_t adx = dx < 0 ? -dx : dx;
            int32_t ady = dy < 0 ? -dy : dy;
            int32_t dsq = dx * dx + dy * dy;
            if(dsq > touch_arb.max_dist_sq) touch_arb.max_dist_sq = dsq;

            /* Allow vertical dismiss swipe even if finger started on a bottom horizontal slider */
            if(touch_arb.slider_capture && ady > 28 && ady * 10 > adx * 15) {
                touch_arb.slider_capture = false;
            }

            /* GOLDEN RULE: the instant pointer travel exceeds 12px (dist_sq > 144),
             * flag is_dragging and cancel widget press unless LVGL is actively scrolling vertically. */
            if(!touch_arb.slider_capture && touch_arb.max_dist_sq > 144) {
                touch_arb.is_dragging = true;
                if(drag_callback && drag_callback(touch_arb.down_x, touch_arb.down_y, dx, dy, false))
                    touch_arb.drag_claimed = true;
                bool left_edge_back = (touch_arb.down_x < 44 && dx > 12 && adx * 10 > ady * 12);
                bool vert_scroll = touch_arb.on_scrollable && !left_edge_back &&
                                   !touch_arb.drag_claimed &&
                                   ((indev && lv_indev_get_scroll_obj(indev) != NULL) || ady >= adx);
                if(!vert_scroll && !touch_arb.suppressed) {
                    touch_arb.suppressed = true;
                    if(indev) lv_indev_wait_release(indev);
                }
            }
        }
    } else {
        if(touch_arb.active) {
            touch_arb.active = false;
            touch_arb.cur_x = x;
            touch_arb.cur_y = y;
            int32_t dx = x - touch_arb.down_x;
            int32_t dy = y - touch_arb.down_y;
            int32_t adx = dx < 0 ? -dx : dx;
            int32_t ady = dy < 0 ? -dy : dy;
            int32_t dsq = dx * dx + dy * dy;
            if(dsq > touch_arb.max_dist_sq) touch_arb.max_dist_sq = dsq;

            if(!touch_arb.slider_capture && touch_arb.max_dist_sq > 144) {
                touch_arb.is_dragging = true;
                /* Guarantee NO button/card/tile EVER receives LV_EVENT_CLICKED after >12px travel */
                if(indev && !touch_arb.suppressed && lv_indev_get_scroll_obj(indev) == NULL) {
                    touch_arb.suppressed = true;
                    lv_indev_wait_release(indev);
                }

                /* Classify intentional directional swipe (>42px, 1.3x axis dominance) */
                lv_dir_t dir = LV_DIR_NONE;
                if(dx > 42 && adx * 10 > ady * 13)       dir = LV_DIR_RIGHT;
                else if(dx < -42 && adx * 10 > ady * 13) dir = LV_DIR_LEFT;
                else if(dy > 42 && ady * 10 > adx * 13)  dir = LV_DIR_BOTTOM;
                else if(dy < -42 && ady * 10 > adx * 13) dir = LV_DIR_TOP;

                bool claimed = touch_arb.drag_claimed;
                if(drag_callback && drag_callback(touch_arb.down_x, touch_arb.down_y, dx, dy, true))
                    claimed = true;
                if(!claimed && dir != LV_DIR_NONE && swipe_callback) {
                    swipe_callback(dir, touch_arb.down_x, touch_arb.down_y, dx, dy);
                }
            }
            touch_arb.slider_capture = false;
        }
    }
}

void hw_pointer_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    static touch_point_t last;
    pthread_mutex_lock(&input_mutex);
    bool reset = pointer_reset_pending;
    if(reset) {
        pointer_reset_pending = false;
        last.down = false;
    }
    if(qread != qwrite) { last = queue[qread]; qread = (qread + 1) % 128; }
    if(hw_is_asleep() || wake_touch) last.down = false;
    data->point.x = last.x;
    data->point.y = last.y;
    data->state = last.down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->continue_reading = (qread != qwrite);
    pthread_mutex_unlock(&input_mutex);
    if(reset) {
        hw_touch_arb_reset();
        lv_indev_reset(indev, NULL);
    }
    hw_touch_arb_feed(indev, data);
}

void hw_snapshot(hw_snapshot_t *out)
{
    pthread_mutex_lock(&mutex);
    *out = state;
    pthread_mutex_unlock(&mutex);
}

void hw_refresh(void)
{
    schedule(JOB_STATS);
    queue_control(BT_CTL_BIN, "devices", NULL, 8000);
}

bool hw_set_brightness(int percent)
{
    percent = clamp_i(percent, 1, 100);
    hw_ui_prefs_t prefs;
    hw_ui_prefs_get(&prefs);
    prefs.brightness = percent;
    return hw_ui_prefs_save(&prefs);
}

bool hw_screen_sleep(bool sleep_now)
{
    pthread_mutex_lock(&mutex);
    if(!sleep_now && state.suspend_busy) { pthread_mutex_unlock(&mutex); return false; }
    if(sleeping == sleep_now) { pthread_mutex_unlock(&mutex); return true; }
    /* Keep wake dark until the UI-thread ramp has begun; never block LVGL
     * with sleeps and never vibrate on POWER wake. */
    bool ok = write_int(BACKLIGHT_DIR "brightness", 0);
    if(!ok) { pthread_mutex_unlock(&mutex); return false; }
    /* Screen-off only darkens the backlight. Kernel deep PM must own the one
     * atomic DRM/VOP suspend/resume; FBIOBLANK here double-suspends MCU-8080. */
    sleeping = sleep_now;
    backlight_level = 0;
    ramp_active = !sleep_now;
    ramp_started = false;
    ramp_step = 0;
    wake_pending = !sleep_now;
    if(!sleep_now) state.wake_count++;
    state.asleep = sleeping;
    state.revision++;
    led_requested = true;
    pthread_cond_signal(&led_condition);
    pthread_mutex_unlock(&mutex);
    if(!sleep_now) hw_touch_activity();
    return ok;
}

bool hw_is_asleep(void)
{
    pthread_mutex_lock(&mutex);
    bool asleep = sleeping;
    pthread_mutex_unlock(&mutex);
    return asleep;
}

void hw_screen_set_wake_cb(hw_wake_cb_t cb) { wake_callback = cb; }

void hw_screen_tick(uint32_t now_ms)
{
    pthread_mutex_lock(&mutex);
    bool notify = wake_pending;
    wake_pending = false;
    if(ramp_active) {
        if(!ramp_started) { ramp_start_ms = now_ms; ramp_started = true; }
        unsigned step = (now_ms - ramp_start_ms) / 20u;
        if(step > 10) step = 10;
        if(step > ramp_step) {
            float t = step / 10.0f;
            float eased = t * t * (3.0f - 2.0f * t);
            int target = (brightness_saved * backlight_max + 99) / 100;
            int level = (int)lroundf(target * eased);
            if(write_int(BACKLIGHT_DIR "brightness", level)) backlight_level = level;
            ramp_step = step;
            if(step == 10) ramp_active = false;
        }
    }
    pthread_mutex_unlock(&mutex);
    if(notify && wake_callback) wake_callback();
}

bool hw_screen_filter_touch(int x, int y, bool down, uint32_t now_ms)
{
    (void)x;
    (void)y;
    (void)now_ms;
    pthread_mutex_lock(&mutex);
    if(!sleeping) {
        bool consume = wake_touch;
        if(!down) wake_touch = false;
        pthread_mutex_unlock(&mutex);
        return consume;
    }
    wake_touch = down; /* Consume a contact spanning a POWER wake as well. */
    pthread_mutex_unlock(&mutex);
    return true; /* Screen-off touch never wakes or reaches an underlying widget. */
}

void hw_usb_set_test_online(bool online)
{
    if(!smoke_mode) return;
    pthread_mutex_lock(&mutex);
    state.usb_online = online;
    state.charging = online;
    snprintf(state.usb_mode, sizeof(state.usb_mode), "%s (%s)",
             usb_mode_label_zh(state.usb_mode_id), online ? "已连接" : "未连接");
    state.revision++;
    pthread_mutex_unlock(&mutex);
}

int hw_screen_test_backlight(void) { return smoke_mode ? backlight_level : -1; }
unsigned hw_test_haptic_count(void) { return smoke_mode ? test_haptic_count : 0; }

void hw_volume_set(int percent)
{
    pthread_mutex_lock(&mutex);
    desired_volume = clamp_i(percent, 0, 100);
    if(smoke_mode) state.volume = desired_volume;
    else state.volume_pending = true;
    state.revision++;
    pthread_mutex_unlock(&mutex);
    schedule(JOB_VOLUME);
}

void hw_audio_list(void)     { schedule(JOB_AUDIO); }
void hw_audio_beep(void)
{
    pthread_mutex_lock(&mutex);
    bool recording = state.dsp.recording;
    pthread_mutex_unlock(&mutex);
    if(!recording) schedule(JOB_BEEP);
}
void hw_audio_rec_play(void) { schedule(JOB_REC_PLAY); }
void hw_wifi_scan(void)      { schedule(JOB_WIFI); }

void hw_wifi_set_enabled(bool enabled)
{
    pthread_mutex_lock(&mutex);
    desired_wifi_en = enabled;
    if(smoke_mode) {
        state.wifi_enabled = enabled;
        state.wifi = enabled && state.wifi_ssid[0];
        wifi_detail.connected = state.wifi;
    }
    state.revision++;
    pthread_mutex_unlock(&mutex);
    schedule(JOB_WIFI_TOG);
}

void hw_bt_set_enabled(bool enabled)
{
    pthread_mutex_lock(&mutex);
    desired_bt_en = enabled;
    if(!enabled) state.bt_discoverable = false;
    if(smoke_mode) { state.bt_enabled = enabled; }
    state.revision++;
    pthread_mutex_unlock(&mutex);
    schedule(JOB_BT_TOG);
    if(enabled) queue_control(BT_CTL_BIN, "status", NULL, 8000);
}

void hw_bt_set_discoverable(bool enabled)
{
    pthread_mutex_lock(&mutex);
    desired_bt_disc = enabled;
    if(smoke_mode) {
        state.bt_discoverable = enabled;
        if(enabled) state.bt_enabled = true;
    }
    state.revision++;
    pthread_mutex_unlock(&mutex);
    schedule(JOB_BT_DISC);
}

void hw_usb_set_mode(const char *mode_id)
{
    if(!mode_id || !mode_id[0]) return;
    pthread_mutex_lock(&mutex);
    snprintf(desired_usb_mode, sizeof(desired_usb_mode), "%.23s", mode_id);
    snprintf(state.usb_mode_id, sizeof(state.usb_mode_id), "%.23s", mode_id);
    snprintf(state.usb_mode, sizeof(state.usb_mode), "%s (%s)",
             usb_mode_label_zh(mode_id), smoke_mode ? "已连接" : "切换中");
    state.revision++;
    pthread_mutex_unlock(&mutex);
    schedule(JOB_USB_MODE);
}

void hw_usb_get_mode_id(char *out, size_t sz)
{
    if(!out || !sz) return;
    pthread_mutex_lock(&mutex);
    snprintf(out, sz, "%s", state.usb_mode_id[0] ? state.usb_mode_id : "charge");
    pthread_mutex_unlock(&mutex);
}

void hw_route_set_arg(const char *arg)
{
    pthread_mutex_lock(&mutex);
    snprintf(route_arg, sizeof(route_arg), "%.63s", arg ? arg : "");
    pthread_mutex_unlock(&mutex);
}

bool hw_route_take_arg(char *out, size_t sz)
{
    if(!out || !sz) return false;
    pthread_mutex_lock(&mutex);
    bool has = (route_arg[0] != 0);
    if(has) {
        snprintf(out, sz, "%s", route_arg);
        route_arg[0] = 0;
    } else {
        out[0] = 0;
    }
    pthread_mutex_unlock(&mutex);
    return has;
}

void hw_power_action(hw_power_cmd_t cmd)
{
    /* Reject retired manual A/B activation rather than falling through to
     * reboot. OTA alone owns slot activation. */
    if(cmd < HW_POWER_REBOOT || cmd > HW_POWER_SUSPEND) return;
    if(smoke_mode) { hw_post_notice("预览模式：已模拟电源操作"); return; }
    pthread_mutex_lock(&mutex);
    pending_power_cmd = cmd;
    pthread_mutex_unlock(&mutex);
    schedule(JOB_POWER);
}

bool hw_pin_is_set(void)
{
    hw_ui_prefs_t prefs; hw_ui_prefs_get(&prefs);
    return prefs.pin_code[0] != 0;
}
bool hw_pin_verify(const char *pin)
{
    if(!pin || !valid_pin(pin)) return false;
    hw_ui_prefs_t prefs; hw_ui_prefs_get(&prefs);
    return prefs.pin_code[0] && strcmp(prefs.pin_code, pin) == 0;
}
bool hw_pin_set(const char *pin)
{
    if(!pin || !valid_pin(pin)) return false;
    hw_ui_prefs_t prefs; hw_ui_prefs_get(&prefs);
    snprintf(prefs.pin_code, sizeof(prefs.pin_code), "%s", pin);
    return hw_ui_prefs_save(&prefs);
}
void hw_usb_get_config(hw_usb_config_t *out)
{
    if(!out) return;
    pthread_mutex_lock(&mutex);
    *out = usb_config;
    bool pending = usb_config_pending != 0;
    pthread_mutex_unlock(&mutex);
    if(!smoke_mode && !pending) {
        /* The requested configuration is persisted even when UDC is offline.
         * The runtime JSON describes applied hardware, so can lag these files. */
        char function[16] = "";
        if(read_text("/var/lib/sogou/usb_function", function, sizeof(function)) &&
           (strcmp(function, "charge") == 0 || strcmp(function, "mtp") == 0 ||
            strcmp(function, "audio") == 0))
            snprintf(out->function, sizeof(out->function), "%s", function);
        else snprintf(out->function, sizeof(out->function), "charge");
        out->adb = read_int("/var/lib/sogou/usb_adb", 0) == 1;
        pthread_mutex_lock(&mutex);
        if(!usb_config_pending) usb_config = *out;
        else *out = usb_config;
        pthread_mutex_unlock(&mutex);
    }
}
void hw_usb_set_function(const char *function)
{
    if(!function || (strcmp(function, "charge") && strcmp(function, "mtp") &&
                     strcmp(function, "audio"))) return;
    pthread_mutex_lock(&mutex);
    snprintf(usb_config.function, sizeof(usb_config.function), "%s", function);
    snprintf(state.usb_mode_id, sizeof(state.usb_mode_id), "%s", function);
    const char *label = strcmp(function, "audio") == 0 ? "用作电脑音频" :
                        strcmp(function, "mtp") == 0 ? "文件传输" : "仅充电";
    snprintf(state.usb_mode, sizeof(state.usb_mode), "%s", label);
    state.revision++;
    pthread_mutex_unlock(&mutex);
    queue_control(USB_GADGET_BIN, "set-function", function, 12000);
}
void hw_usb_set_adb(bool enabled)
{
    pthread_mutex_lock(&mutex);
    usb_config.adb = enabled; state.revision++;
    pthread_mutex_unlock(&mutex);
    queue_control(USB_GADGET_BIN, "set-adb", enabled ? "on" : "off", 12000);
}
void hw_bt_set_pair_mode(bool enabled)
{
    queue_control(BT_CTL_BIN, "pair-mode", enabled ? "on" : "off", 8000);
    if(enabled) queue_control(BT_CTL_BIN, "scan", NULL, 10000);
}
static void bt_device_command(const char *command, const char *mac)
{
    if(!valid_mac(mac)) return;
    queue_control(BT_CTL_BIN, command, mac, 12000);
    queue_control(BT_CTL_BIN, "devices", NULL, 8000);
}
void hw_bt_connect(const char *mac) { bt_device_command("connect", mac); }
void hw_bt_disconnect(const char *mac) { bt_device_command("disconnect", mac); }
void hw_bt_remove(const char *mac) { bt_device_command("remove", mac); }
int hw_bt_get_devices(hw_bt_device_t *out, int max_count)
{
    if(!out || max_count <= 0) return 0;
    pthread_mutex_lock(&mutex);
    int n = bt_device_count < max_count ? bt_device_count : max_count;
    memcpy(out, bt_devices, (size_t)n * sizeof(*out));
    pthread_mutex_unlock(&mutex);
    return n;
}
void hw_bt_get_pair_request(hw_bt_pair_request_t *out)
{
    if(!out) return;
    memset(out, 0, sizeof(*out));
    if(smoke_mode) { *out = test_pair_request; return; }
    char json[1024];
    if(!load_json("/run/sogou/bt_pair_request.json", json, sizeof(json))) return;
    json_get_str(json, "mac", out->mac, sizeof(out->mac));
    json_get_str(json, "name", out->name, sizeof(out->name));
    char key[16] = "";
    json_get_str(json, "passkey", key, sizeof(key));
    out->pending = valid_mac(out->mac) && strlen(key) == 6;
    for(size_t i = 0; out->pending && i < 6; i++)
        if(!isdigit((unsigned char)key[i])) out->pending = false;
    if(out->pending) memcpy(out->passkey, key, sizeof(out->passkey));
}
bool hw_bt_reply_passkey(const char *mac, bool accept)
{
    if(!valid_mac(mac)) return false;
    if(smoke_mode) {
        if(strcasecmp(mac, test_pair_request.mac) == 0) test_pair_request.pending = false;
        return true;
    }
    char json[128];
    snprintf(json, sizeof(json), "{\"mac\":\"%s\",\"accept\":%s}\n", mac, accept ? "true" : "false");
    return write_text_atomic("/run/sogou/bt_pair_reply.json", json);
}
void hw_bt_set_test_pair_request(const hw_bt_pair_request_t *request)
{
    if(!smoke_mode) return;
    if(request) test_pair_request = *request;
    else memset(&test_pair_request, 0, sizeof(test_pair_request));
}
void hw_presenter_set_active(bool active)
{
    bool ok = true;
    if(!smoke_mode) {
        if(active) ok = write_text_atomic("/run/sogou/presenter_active", "1\n");
        else ok = unlink("/run/sogou/presenter_active") == 0 || errno == ENOENT;
    }
    if(ok) presenter_active = active;
    else hw_post_notice("演示模式切换失败");
}
bool hw_presenter_is_active(void) { return presenter_active; }

/* Allocated recording bytes; don't follow symlinks or walk across mounts. */
static uint64_t directory_bytes(const char *path, dev_t device, unsigned depth)
{
    if(depth > 32) return 0;
    DIR *dir = opendir(path);
    if(!dir) return 0;
    uint64_t bytes = 0;
    struct dirent *ent;
    while((ent = readdir(dir))) {
        if(strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char child[1024];
        int n = snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
        if(n < 0 || (size_t)n >= sizeof(child)) continue;
        struct stat st;
        if(lstat(child, &st) != 0 || st.st_dev != device) continue;
        if(S_ISDIR(st.st_mode)) bytes += directory_bytes(child, device, depth + 1);
        else if(S_ISREG(st.st_mode)) bytes += (uint64_t)st.st_blocks * 512u;
    }
    closedir(dir);
    return bytes;
}
void hw_storage_get(hw_storage_info_t *out)
{
    if(!out) return;
    memset(out, 0, sizeof(*out));
    if(smoke_mode) {
        const uint64_t mib = 1024u * 1024u;
        *out = (hw_storage_info_t){
            .recordings_bytes = 1320 * mib, .system_bytes = 1050 * mib,
            .other_bytes = 292 * mib, .free_bytes = 4813 * mib,
            .total_bytes = 7475 * mib, .valid = true
        };
        return;
    }
    struct statvfs root, data;
    struct stat root_st, data_st, rec_st;
    if(statvfs("/", &root) || statvfs("/data", &data) ||
       stat("/", &root_st) || stat("/data", &data_st)) return;
    uint64_t root_total = (uint64_t)root.f_blocks * root.f_frsize;
    uint64_t data_total = (uint64_t)data.f_blocks * data.f_frsize;
    uint64_t root_used = root_total - (uint64_t)root.f_bfree * root.f_frsize;
    bool same = root_st.st_dev == data_st.st_dev;
    out->total_bytes = same ? data_total : root_total + data_total;
    out->free_bytes = (uint64_t)data.f_bavail * data.f_frsize +
                      (same ? 0 : (uint64_t)root.f_bavail * root.f_frsize);
    if(stat(REC_DIR_PRIMARY, &rec_st) == 0)
        out->recordings_bytes = directory_bytes(REC_DIR_PRIMARY, rec_st.st_dev, 0);
    uint64_t used = out->total_bytes - out->free_bytes;
    if(out->recordings_bytes > used) out->recordings_bytes = used;
    /* Shared root/data has no independently measurable system partition. */
    out->system_bytes = same ? 0 : root_used;
    if(out->system_bytes > used - out->recordings_bytes)
        out->system_bytes = used - out->recordings_bytes;
    out->other_bytes = used - out->recordings_bytes - out->system_bytes;
    out->valid = true;
}
void hw_battery_get_info(hw_battery_info_t *out)
{
    if(!out) return;
    hw_snapshot_t snap; hw_snapshot(&snap);
    *out = (hw_battery_info_t){
        .est_remain_min = -1, .charge_limit_pct = snap.battery_cfg.charge_limit_pct,
        .smooth_charge = snap.battery_cfg.smooth_charge, .power_save = snap.power_saver_enabled
    };
    pthread_mutex_lock(&mutex);
    int capacity = battery_full_uah;
    int empty_seconds = battery_empty_seconds;
    pthread_mutex_unlock(&mutex);
    if(!snap.charging && empty_seconds > 0) {
        out->est_remain_min = empty_seconds / 60 + (empty_seconds % 60 != 0);
    } else if(capacity > 0 && !snap.charging && snap.battery >= 0 && snap.battery_ma != 0) {
        double minutes = (double)capacity / 1000.0 * snap.battery / 100.0 /
                         fabs((double)snap.battery_ma) * 60.0;
        out->est_remain_min = (int)fmin(minutes, 100000.0);
    }
}
bool hw_battery_set_limit(int pct)
{
    if(pct != 80 && pct != 90 && pct != 98 && pct != 100) return false;
    hw_snapshot_t snap; hw_snapshot(&snap);
    snap.battery_cfg.charge_limit_pct = pct;
    return hw_battery_cfg_save(&snap.battery_cfg);
}
bool hw_battery_set_smooth(bool enabled)
{
    hw_snapshot_t snap; hw_snapshot(&snap);
    snap.battery_cfg.smooth_charge = enabled;
    return hw_battery_cfg_save(&snap.battery_cfg);
}
void hw_time_set_ntp(bool enabled)
{
    pthread_mutex_lock(&mutex);
    time_ntp = enabled;
    state.revision++;
    pthread_mutex_unlock(&mutex);
    queue_control("/bin/timedatectl", "set-ntp", enabled ? "true" : "false", 8000);
    queue_control("/bin/timedatectl", "show", "--property=NTP", 8000);
}
bool hw_time_get_ntp(void)
{
    pthread_mutex_lock(&mutex);
    bool enabled = time_ntp;
    pthread_mutex_unlock(&mutex);
    return enabled;
}
bool hw_time_set_manual(int year, int month, int day, int hour, int minute)
{
    if(year < 1970 || year > 2099 || month < 1 || month > 12 ||
       hour < 0 || hour > 23 || minute < 0 || minute > 59) return false;
    static const int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    int max_day = days[month - 1] + (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
    if(day < 1 || day > max_day) return false;
    char value[64];
    snprintf(value, sizeof(value), "%04d-%02d-%02d %02d:%02d:00", year, month, day, hour, minute);
    queue_control("/bin/date", "-s", value, 8000);
    return true;
}
void hw_build_get_info(hw_build_info_t *out)
{
    if(!out) return;
    *out = (hw_build_info_t){ .os_name = SOGOU_OS_NAME, .build_id = SOGOU_BUILD_ID,
        .kernel_ver = "6.12.69-sogou-e1", .serial = "5304061010032971",
        .base_system = SOGOU_OS_NAME };
    if(smoke_mode) return;
    struct utsname sys;
    if(uname(&sys) == 0)
        snprintf(out->kernel_ver, sizeof(out->kernel_ver), "%s\n%s", sys.release, sys.version);
    FILE *f = fopen("/etc/sogou/build.prop", "r");
    char line[512];
    while(f && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *value = strchr(line, '=');
        if(!value) continue;
        *value++ = 0;
#define BUILD_PROP(key, field) if(strcmp(line, key) == 0) snprintf(out->field, sizeof(out->field), "%s", value)
        BUILD_PROP("ro.sogou.os", os_name);
        BUILD_PROP("ro.sogou.base", base_system);
        BUILD_PROP("ro.sogou.build.id", build_id);
        BUILD_PROP("serial", serial);
        BUILD_PROP("ro.sogou.ota.repo", ota_repo);
#undef BUILD_PROP
    }
    if(f) fclose(f);
    char alpine_release[48];
    if(read_text("/etc/alpine-release", alpine_release, sizeof(alpine_release)) && alpine_release[0]) {
        snprintf(out->os_name, sizeof(out->os_name), "%s %s", SOGOU_OS_NAME, alpine_release);
        snprintf(out->base_system, sizeof(out->base_system), "%s (edge, musl)", out->os_name);
    }
    f = fopen("/etc/os-release", "r");
    while(f && fgets(line, sizeof(line), f)) {
        if(strncmp(line, "PRETTY_NAME=", 12)) continue;
        char *value = line + 12;
        value[strcspn(value, "\r\n")] = 0;
        size_t len = strlen(value);
        if(len >= 2 && ((*value == '"' && value[len - 1] == '"') ||
                        (*value == '\'' && value[len - 1] == '\''))) {
            value[len - 1] = 0;
            value++;
        }
        if(*value) snprintf(out->base_system, sizeof(out->base_system), "%s", value);
        break;
    }
    if(f) fclose(f);
}
void hw_identifiers_get(hw_identifiers_t *out)
{
    if(!out) return;
    memset(out, 0, sizeof(*out));
    hw_snapshot_t snap; hw_snapshot(&snap);
    snprintf(out->rauc_slot, sizeof(out->rauc_slot), "%s", snap.rauc_slot);
    if(smoke_mode) {
        snprintf(out->wifi_ip, sizeof(out->wifi_ip), "%s", snap.ip);
        snprintf(out->wifi_mac, sizeof(out->wifi_mac), "02:00:00:00:00:01");
        snprintf(out->bt_mac, sizeof(out->bt_mac), "02:00:00:00:00:02");
        out->uptime_sec = 11040;
        return;
    }
    struct ifaddrs *interfaces = NULL;
    if(getifaddrs(&interfaces) == 0) {
        for(struct ifaddrs *p = interfaces; p; p = p->ifa_next) {
            if(p->ifa_addr && p->ifa_addr->sa_family == AF_INET &&
               strcmp(p->ifa_name, "wlan0") == 0) {
                const struct sockaddr_in *addr = (const struct sockaddr_in *)p->ifa_addr;
                inet_ntop(AF_INET, &addr->sin_addr, out->wifi_ip, sizeof(out->wifi_ip));
                break;
            }
        }
        freeifaddrs(interfaces);
    }
    read_text("/sys/class/net/wlan0/address", out->wifi_mac, sizeof(out->wifi_mac));
    pthread_mutex_lock(&mutex);
    snprintf(out->bt_mac, sizeof(out->bt_mac), "%s", bt_adapter_mac);
    pthread_mutex_unlock(&mutex);
    FILE *f = fopen("/proc/uptime", "r");
    double sec;
    if(f) { if(fscanf(f, "%lf", &sec) == 1 && sec >= 0) out->uptime_sec = (uint64_t)sec; fclose(f); }
}
void hw_ota_get_status(hw_ota_status_t *out)
{
    if(!out) return;
    *out = (hw_ota_status_t){ .state = "idle" };
    if(smoke_mode) {
        *out = (hw_ota_status_t){ .state = "available", .latest_build = "SE1A.261204.002",
            .notes = "改进休眠唤醒和系统稳定性。" };
        return;
    }
    char json[8192];
    if(!load_json("/run/sogou/ota_status.json", json, sizeof(json))) return;
    json_get_str(json, "state", out->state, sizeof(out->state));
    json_get_str(json, "latest_build", out->latest_build, sizeof(out->latest_build));
    json_get_str(json, "release_notes", out->notes, sizeof(out->notes));
    if(!json_get_str(json, "error", out->message, sizeof(out->message)))
        json_get_str(json, "message", out->message, sizeof(out->message));
    double progress;
    if(json_get_double(json, "progress_pct", &progress) && isfinite(progress))
        out->progress_pct = (int)fmax(0, fmin(progress, 100));
}
void hw_ota_check(void) { queue_control(OTA_BIN, "check", NULL, 8000); }
void hw_ota_install(void) { queue_control(OTA_BIN, "install", NULL, 8000); }

bool hw_ssh_is_enabled(void)
{
    bool enabled;
    if(!smoke_mode && read_ssh_preference(&enabled)) return enabled;
    pthread_mutex_lock(&mutex);
    enabled = ssh_service_state < 0 ? ssh_default_enabled : ssh_service_state != 0;
    pthread_mutex_unlock(&mutex);
    return enabled;
}

bool hw_ssh_set_enabled(bool enable)
{
    pthread_mutex_lock(&prefs_mutex);
    bool saved = write_text_atomic(SSH_ENABLED_PATH, enable ? "1\n" : "0\n");
    if(saved) {
        pthread_mutex_lock(&mutex);
        desired_ssh_enabled = enable;
        ssh_service_state = enable;
        state.revision++;
        if(!smoke_mode) {
            jobs |= JOB_SSH;
            pthread_cond_signal(&condition);
        }
        pthread_mutex_unlock(&mutex);
    }
    pthread_mutex_unlock(&prefs_mutex);
    if(!saved) hw_post_notice("无法保存 SSH 设置");
    return saved;
}

void hw_enter_minimal_mode(void)
{
    pthread_mutex_lock(&mutex);
    bool recording = state.dsp.recording;
    if(!recording && !minimal_switching) {
        minimal_switching = true;
        if(!smoke_mode) {
            jobs |= JOB_MINIMAL;
            pthread_cond_signal(&condition);
        }
    }
    pthread_mutex_unlock(&mutex);
    if(recording) hw_post_notice("录音中无法进入极简模式");
}

bool hw_minimal_is_switching(void)
{
    pthread_mutex_lock(&mutex);
    bool switching = minimal_switching;
    pthread_mutex_unlock(&mutex);
    return switching;
}

void hw_shutdown(void)
{
    hw_presenter_set_active(false);
    hw_playback_stop();
    atomic_store(&stopping, true);
    atomic_store(&rec_stop_flag, true);
    pthread_mutex_lock(&mutex);
    pthread_cond_signal(&condition);
    pthread_cond_signal(&volume_condition);
    pthread_cond_signal(&led_condition);
    pthread_mutex_unlock(&mutex);
    if(stats_stop_fd >= 0) {
        uint64_t wake = 1;
        ssize_t n;
        do { n = write(stats_stop_fd, &wake, sizeof(wake)); } while(n < 0 && errno == EINTR);
        pthread_join(stats_worker, NULL);
        close(stats_stop_fd);
        stats_stop_fd = -1;
    }
    if(rec_worker_started) { pthread_join(rec_worker, NULL); rec_worker_started = false; }
    if(worker_started) { pthread_join(worker, NULL); worker_started = false; }
    if(volume_worker_started) { pthread_join(volume_worker, NULL); volume_worker_started = false; }
    if(led_worker_started) { pthread_join(led_worker, NULL); led_worker_started = false; }
    if(vibrator_fd >= 0) {
        if(effect_id >= 0) {
            struct input_event ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = EV_FF;
            ev.code = (uint16_t)effect_id;
            ev.value = 0;
            ssize_t r = write(vibrator_fd, &ev, sizeof(ev));
            (void)r;
            ioctl(vibrator_fd, EVIOCRMFF, effect_id);
        }
        close(vibrator_fd);
        vibrator_fd = -1;
    }
    for(int i = 0; i < device_count; i++) close(devices[i].fd);
    device_count = 0;
    if(sleeping) hw_screen_sleep(false);
}

#ifdef SOGOU_FEEDBACK_TOOL
/* No UI initialization or resident thread: boot/shutdown use this C frontend. */
int main(int argc, char **argv)
{
    if(argc == 3 && strcmp(argv[1], "led") == 0)
        return apply_led_state(argv[2]) ? 0 : 1;
    if(argc == 3 && strcmp(argv[1], "battery") == 0 && strcmp(argv[2], "apply") == 0) {
        hw_battery_cfg_t cfg;
        if(!hw_battery_cfg_load(&cfg)) {
            fprintf(stderr, "sogou: cannot read saved battery configuration\n");
            return 1;
        }
        bool limit_ok = write_int(BATT_SYSFS "charge_control_end_threshold", cfg.charge_limit_pct);
        bool smooth_ok = write_int(BATT_SYSFS "smooth_charge", cfg.smooth_charge);
        if(!limit_ok || !smooth_ok) fprintf(stderr, "sogou: cannot restore battery sysfs controls\n");
        return limit_ok && smooth_ok ? 0 : 1;
    }
    if(argc == 3 && strcmp(argv[1], "haptic") == 0) {
        bool power = strcmp(argv[2], "power") == 0 || strcmp(argv[2], "boot") == 0 ||
                     strcmp(argv[2], "shutdown") == 0 || strcmp(argv[2], "final") == 0;
        uint16_t duration = power ? 80 :
                            strcmp(argv[2], "tap") == 0 ? 20 :
                            strcmp(argv[2], "confirm") == 0 || strcmp(argv[2], "mark") == 0 ? 24 :
                            strcmp(argv[2], "rec") == 0 || strcmp(argv[2], "start") == 0 ? 35 : 0;
        if(!duration) return 2;
        char mode[32] = "", prefs[1024];
        if(!power && read_text(SOUND_MODE_PATH, mode, sizeof(mode)) && strcmp(mode, "silent") == 0) return 0;
        unsigned level = 0;
        double value;
        if(load_json(UI_PREFS_PATH, prefs, sizeof(prefs)) &&
           json_get_double(prefs, "haptic_level", &value) && value >= 0 && value <= 2) level = (unsigned)value;
        static const unsigned scales[] = { 100, 210, 400 };
        if(!power) duration = (uint16_t)clamp_i(duration * (int)scales[level] / 100, 20, 95);
        discover_inputs();
        bool ok = hw_haptic_force_ms(duration, 0xC000);
        if(ok) usleep((unsigned)duration * 1000u);
        if(effect_id >= 0) ioctl(vibrator_fd, EVIOCRMFF, effect_id);
        if(vibrator_fd >= 0) close(vibrator_fd);
        for(int i = 0; i < device_count; i++) close(devices[i].fd);
        return ok ? 0 : 1;
    }
    fprintf(stderr, "Usage: sogou-led-haptic led STATE|haptic KIND|battery apply\n");
    return 2;
}
#endif
