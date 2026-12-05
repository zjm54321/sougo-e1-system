#include "hw_hal.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <ifaddrs.h>
#include <linux/input.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define BACKLIGHT "/sys/class/backlight/backlight/"
#define KEY_LED_DIR "/sys/class/leds/key_led/"
#define BITS_PER_WORD (8 * sizeof(unsigned long))
#define BIT_WORDS(n) (((n) + BITS_PER_WORD - 1) / BITS_PER_WORD)
#define HAS_BIT(a, b) (((a)[(b) / BITS_PER_WORD] >> ((b) % BITS_PER_WORD)) & 1UL)

enum {
    JOB_STATS     = 1 << 0,
    JOB_AUDIO     = 1 << 1,
    JOB_WIFI      = 1 << 2,
    JOB_VOLUME    = 1 << 3,
    JOB_BEEP      = 1 << 4,
    JOB_REC_PLAY  = 1 << 5,
    JOB_POWER     = 1 << 6,
    JOB_WIFI_TOG  = 1 << 7,
    JOB_BT_TOG    = 1 << 8
};

typedef struct {
    int fd;
    bool touch, mt, tracking, contact, dropped;
    int slot, xmin, xmax, ymin, ymax;
} input_device_t;

typedef struct { int x, y; bool down; } touch_point_t;

static input_device_t devices[32];
static int device_count, vibrator_fd = -1, effect_id = -1;
static int backlight_max = 255, key_led_max = 1;
static bool smoke_mode, sleeping, wake_touch;
static int brightness_saved = 70, desired_volume = 75, power_action;
static bool desired_wifi_en = true, desired_bt_en = true;
static touch_point_t slots[16], pointer, queue[128];
static unsigned qread, qwrite;
static hw_key_cb_t key_callback;

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t condition = PTHREAD_COND_INITIALIZER;
static pthread_cond_t volume_condition = PTHREAD_COND_INITIALIZER;
static pthread_t worker, volume_worker, rec_worker;
static atomic_bool stopping;
static atomic_bool rec_stop_flag;
static atomic_bool rec_pause_flag;
static bool worker_started, volume_worker_started, rec_worker_started;
static bool volume_requested;
static unsigned jobs;
static hw_snapshot_t state;

uint32_t hw_millis(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static int clamp(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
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

static bool write_text(const char *path, const char *text)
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

static const char *mic_mode_cli_name(hw_mic_mode_t mode)
{
    switch(mode) {
    case HW_MIC_DIR_2MIC:   return "directional";
    case HW_MIC_ARRAY_6MIC: return "conference";
    case HW_MIC_HIRES:      return "hires";
    case HW_MIC_VOICE_NR:
    default:                return "voice-nr";
    }
}

static bool parse_dsp_status_json(const char *path, int *out_peak, uint32_t *out_elapsed_ms)
{
    FILE *f = fopen(path, "r");
    if(!f) return false;
    char buf[512];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    bool got = false;
    char *p = strstr(buf, "\"peak_pct\":");
    if(p && out_peak) {
        double v = strtod(p + 11, NULL);
        *out_peak = clamp((int)(v + 0.5), 0, 100);
        got = true;
    }
    char *e = strstr(buf, "\"elapsed_ms\":");
    if(e && out_elapsed_ms) {
        *out_elapsed_ms = (uint32_t)strtoull(e + 13, NULL, 10);
        got = true;
    }
    return got;
}

static void notice(const char *text)
{
    pthread_mutex_lock(&mutex);
    snprintf(state.notice, sizeof(state.notice), "%s", text);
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

static int command(char *const argv[], char *output, size_t size, unsigned timeout)
{
    int pipes[2];
    if(size) output[0] = 0;
    if(pipe2(pipes, O_CLOEXEC) < 0) return -1;
    pid_t child = fork();
    if(child == 0) {
        setpgid(0, 0);
        dup2(pipes[1], STDOUT_FILENO);
        dup2(pipes[1], STDERR_FILENO);
        int null = open("/dev/null", O_RDONLY);
        if(null >= 0) dup2(null, STDIN_FILENO);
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
                output[used++] = (c == '\n' || c == '\t' || c >= 32) ? (char)c : '?';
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
            output[used++] = (c == '\n' || c == '\t' || (c >= 32 && c < 127)) ? (char)c : '?';
        }
    }
    if(size) output[used] = 0;
    close(pipes[0]);
    return status >= 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int shell_command(const char *script, char *output, size_t size, unsigned timeout)
{
    char *argv[] = { "/bin/sh", "-c", (char *)script, NULL };
    return command(argv, output, size, timeout);
}

static void write_wav_header(FILE *f, uint32_t sample_rate, uint16_t channels, uint32_t data_bytes)
{
    uint8_t hdr[44];
    uint32_t byte_rate = sample_rate * channels * 2;
    uint16_t block_align = channels * 2;
    uint32_t chunk_size = 36 + data_bytes;
    memcpy(hdr + 0, "RIFF", 4);
    memcpy(hdr + 4, &chunk_size, 4);
    memcpy(hdr + 8, "WAVE", 4);
    memcpy(hdr + 12, "fmt ", 4);
    uint32_t fmt_size = 16; uint16_t audio_fmt = 1; uint16_t bps = 16;
    memcpy(hdr + 16, &fmt_size, 4);
    memcpy(hdr + 20, &audio_fmt, 2);
    memcpy(hdr + 22, &channels, 2);
    memcpy(hdr + 24, &sample_rate, 4);
    memcpy(hdr + 28, &byte_rate, 4);
    memcpy(hdr + 32, &block_align, 2);
    memcpy(hdr + 34, &bps, 2);
    memcpy(hdr + 36, "data", 4);
    memcpy(hdr + 40, &data_bytes, 4);
    fseek(f, 0, SEEK_SET);
    fwrite(hdr, 1, sizeof(hdr), f);
}

static void prepare_speaker_mixer(void)
{
    char out[256];
    char *c1[] = { "/usr/bin/amixer", "-q", "-c", "0", "sset", "spk switch", "on", NULL };
    char *c2[] = { "/usr/bin/amixer", "-q", "-c", "0", "sset", "Line Out Playback Volume", "3,3", NULL };
    char *c3[] = { "/usr/bin/amixer", "-q", "-c", "0", "sset", "DAC HPMIX", "1,1", NULL };
    char *c4[] = { "/usr/bin/amixer", "-q", "-c", "0", "sset", "Headphone Playback Switch", "on,on", NULL };
    command(c1, out, sizeof(out), 1500);
    command(c2, out, sizeof(out), 1500);
    command(c3, out, sizeof(out), 1500);
    command(c4, out, sizeof(out), 1500);
}

static void parse_rauc_slot(char *out, size_t size)
{
    char cmdline[1024] = {0};
    snprintf(out, size, "槽位 A");
    if(!read_text("/proc/cmdline", cmdline, sizeof(cmdline))) return;
    char *pos = strstr(cmdline, "rauc.slot=");
    if(!pos) { snprintf(out, size, "默认槽位"); return; }
    pos += 10;
    char slot[24] = {0};
    size_t n = 0;
    while(pos[n] && pos[n] != ' ' && pos[n] != '\t' && n + 1 < sizeof(slot)) {
        slot[n] = pos[n];
        n++;
    }
    if(slot[0]) snprintf(out, size, "槽位 %.20s", slot);
}

static void probe_usb_gadget(char *out, size_t size)
{
    char udc_state[48] = {0};
    glob_t paths = {0};
    if(glob("/sys/class/udc/*/state", 0, NULL, &paths) == 0 && paths.gl_pathc)
        read_text(paths.gl_pathv[0], udc_state, sizeof(udc_state));
    globfree(&paths);

    bool has_adb = false, has_mtp = false, has_ncm = false;
    memset(&paths, 0, sizeof(paths));
    if(glob("/sys/kernel/config/usb_gadget/*/functions/ffs.adb", 0, NULL, &paths) == 0 && paths.gl_pathc)
        has_adb = true;
    globfree(&paths);

    memset(&paths, 0, sizeof(paths));
    if(glob("/sys/kernel/config/usb_gadget/*/functions/*mtp*", 0, NULL, &paths) == 0 && paths.gl_pathc)
        has_mtp = true;
    globfree(&paths);

    memset(&paths, 0, sizeof(paths));
    if(glob("/sys/kernel/config/usb_gadget/*/functions/ncm.*", 0, NULL, &paths) == 0 && paths.gl_pathc)
        has_ncm = true;
    globfree(&paths);

    char modes[48] = {0};
    if(has_adb) strncat(modes, "ADB", sizeof(modes) - strlen(modes) - 1);
    if(has_mtp) {
        if(modes[0]) strncat(modes, " + ", sizeof(modes) - strlen(modes) - 1);
        strncat(modes, "MTP", sizeof(modes) - strlen(modes) - 1);
    }
    if(has_ncm) {
        if(modes[0]) strncat(modes, " + ", sizeof(modes) - strlen(modes) - 1);
        strncat(modes, "NCM", sizeof(modes) - strlen(modes) - 1);
    }
    const char *st_zh = (strcmp(udc_state, "configured") == 0) ? "已就绪"
                      : (strcmp(udc_state, "suspended") == 0) ? "已挂起"
                      : (strcmp(udc_state, "not attached") == 0) ? "未连接"
                      : (udc_state[0] ? udc_state : "就绪");
    if(modes[0]) {
        snprintf(out, size, "%.32s (%.24s)", modes, st_zh);
    } else if(udc_state[0]) {
        snprintf(out, size, "USB UDC (%.24s)", st_zh);
    } else {
        snprintf(out, size, "USB 待机");
    }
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
    if(glob("/sys/class/rfkill/rfkill*/type", 0, NULL, &paths) == 0) {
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
    if(*present && !*enabled) {
        /* If hci0 exists and no rfkill block found, assume ready */
        struct stat st;
        if(stat("/sys/class/bluetooth/hci0", &st) == 0 && paths.gl_pathc == 0) *enabled = true;
    }
}

static void update_stats(void)
{
    hw_snapshot_t next;
    hw_snapshot(&next);

    next.battery = -1;
    next.charging = false;
    next.usb_online = read_int("/sys/class/power_supply/usb/online", 0) > 0;
    next.ac_online  = read_int("/sys/class/power_supply/ac/online", 0) > 0;
    next.battery_volts = -1.0f;
    next.battery_ma = 0;
    snprintf(next.battery_status, sizeof(next.battery_status), "未知");

    const char *batt_base = "/sys/class/power_supply/battery";
    char found_base[512] = {0};
    if(read_int("/sys/class/power_supply/battery/capacity", -1) >= 0) {
        snprintf(found_base, sizeof(found_base), "%s", batt_base);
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
        if(cap >= 0) next.battery = clamp(cap, 0, 100);

        snprintf(path, sizeof(path), "%s/status", found_base);
        if(read_text(path, text, sizeof(text))) {
            const char *zh = strcmp(text, "Full") == 0 ? "已充满"
                           : strcmp(text, "Charging") == 0 ? "充电中"
                           : strcmp(text, "Discharging") == 0 ? "使用电池"
                           : strcmp(text, "Not charging") == 0 ? "未充电"
                           : text;
            snprintf(next.battery_status, sizeof(next.battery_status), "%.31s", zh);
            if(strcmp(text, "Charging") == 0) next.charging = true;
        }
        if(next.usb_online || next.ac_online) {
            if(strcmp(next.battery_status, "使用电池") != 0) next.charging = true;
        }

        snprintf(path, sizeof(path), "%s/voltage_now", found_base);
        int uv = read_int(path, -1);
        if(uv > 0) next.battery_volts = (uv > 100000) ? (uv / 1000000.0f) : (uv / 1000.0f);

        snprintf(path, sizeof(path), "%s/current_now", found_base);
        int ua = read_int(path, 0);
        next.battery_ma = (abs(ua) > 5000) ? (ua / 1000) : ua;
    }

    next.cpu_mhz = read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", -1000) / 1000;
    next.temperature = -1;
    glob_t paths = {0};
    if(glob("/sys/class/thermal/thermal_zone*/temp", 0, NULL, &paths) == 0 && paths.gl_pathc) {
        int temp = read_int(paths.gl_pathv[0], -1);
        if(temp >= 0) next.temperature = temp / 1000.0f;
    }
    globfree(&paths);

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
    if(statvfs("/", &fs) == 0) {
        next.disk_total_gib = (double)fs.f_blocks * fs.f_frsize / 1073741824.0;
        next.disk_used_gib  = (double)(fs.f_blocks - fs.f_bavail) * fs.f_frsize / 1073741824.0;
    }

    snprintf(next.ip, sizeof(next.ip), "未连接");
    next.wifi = false;
    struct ifaddrs *addresses;
    if(getifaddrs(&addresses) == 0) {
        for(struct ifaddrs *p = addresses; p; p = p->ifa_next) {
            if(!p->ifa_addr || p->ifa_addr->sa_family != AF_INET || strcmp(p->ifa_name, "lo") == 0) continue;
            struct sockaddr_in *addr = (struct sockaddr_in *)p->ifa_addr;
            if(strcmp(p->ifa_name, "wlan0") == 0 || strcmp(next.ip, "未连接") == 0)
                inet_ntop(AF_INET, &addr->sin_addr, next.ip, sizeof(next.ip));
            if(strcmp(p->ifa_name, "wlan0") == 0) next.wifi = true;
        }
        freeifaddrs(addresses);
    }
    /* Check wlan0 operstate/rfkill for wifi_enabled */
    char wstate[32] = {0};
    if(read_text("/sys/class/net/wlan0/operstate", wstate, sizeof(wstate))) {
        next.wifi_enabled = next.wifi || strcmp(wstate, "down") != 0;
    }

    probe_bluetooth(&next.bt_present, &next.bt_enabled);
    probe_usb_gadget(next.usb_mode, sizeof(next.usb_mode));
    parse_rauc_slot(next.rauc_slot, sizeof(next.rauc_slot));

    pthread_mutex_lock(&mutex);
    state.battery = next.battery;
    state.battery_ma = next.battery_ma;
    state.charging = next.charging;
    state.usb_online = next.usb_online;
    state.ac_online = next.ac_online;
    state.battery_volts = next.battery_volts;
    snprintf(state.battery_status, sizeof(state.battery_status), "%s", next.battery_status);
    state.temperature = next.temperature;
    state.cpu_mhz = next.cpu_mhz;
    state.ram_total_mib = next.ram_total_mib;
    state.ram_used_mib = next.ram_used_mib;
    state.disk_total_gib = next.disk_total_gib;
    state.disk_used_gib = next.disk_used_gib;
    state.wifi = next.wifi;
    state.wifi_enabled = next.wifi_enabled;
    state.bt_present = next.bt_present;
    state.bt_enabled = next.bt_enabled;
    snprintf(state.ip, sizeof(state.ip), "%s", next.ip);
    snprintf(state.usb_mode, sizeof(state.usb_mode), "%s", next.usb_mode);
    snprintf(state.rauc_slot, sizeof(state.rauc_slot), "%s", next.rauc_slot);
    state.revision++;
    pthread_mutex_unlock(&mutex);
}

static char mixer_control[128];
static bool find_mixer(void)
{
    if(mixer_control[0]) return true;
    char output[4096];
    char *argv[] = { "/usr/bin/amixer", "-c", "0", "scontrols", NULL };
    if(command(argv, output, sizeof(output), 2000) != 0) {
        char *argv2[] = { "/usr/bin/amixer", "scontrols", NULL };
        if(command(argv2, output, sizeof(output), 2000) != 0) return false;
    }
    const char *preferred[] = { "DAC HPMIX", "Headphone", "Line Out", "Master", "Playback", "Speaker", "DAC", "PCM" };
    for(size_t k = 0; k < sizeof(preferred) / sizeof(preferred[0]); k++) {
        char *line = output;
        while(line && *line) {
            char *start = strchr(line, '\'');
            char *end = start ? strchr(start + 1, '\'') : NULL;
            char *newline = strchr(line, '\n');
            if(start && end && (!newline || end < newline)) {
                size_t length = (size_t)(end - start - 1);
                if(length < sizeof(mixer_control)) {
                    char name[128];
                    memcpy(name, start + 1, length); name[length] = 0;
                    if(strstr(name, preferred[k]) && !strstr(name, "Switch")) {
                        char *get[] = { "/usr/bin/amixer", "-c", "0", "sget", name, NULL };
                        char description[2048];
                        if(command(get, description, sizeof(description), 2000) == 0 && strstr(description, "pvolume")) {
                            snprintf(mixer_control, sizeof(mixer_control), "%s", name);
                            return true;
                        }
                    }
                }
            }
            line = newline ? newline + 1 : NULL;
        }
    }
    return false;
}

static void mixer_volume(bool set)
{
    char output[2048], value[16];
    pthread_mutex_lock(&mutex);
    int requested = desired_volume;
    pthread_mutex_unlock(&mutex);
    if(!find_mixer()) {
        pthread_mutex_lock(&mutex);
        if(set && requested == desired_volume) state.volume_pending = false;
        pthread_mutex_unlock(&mutex);
        return;
    }
    snprintf(value, sizeof(value), "%d%%", requested);
    char *argv[] = { "/usr/bin/amixer", "-c", "0", set ? "sset" : "sget", mixer_control, set ? value : NULL, NULL };
    int rc = command(argv, output, sizeof(output), 2000);
    if(rc != 0) {
        pthread_mutex_lock(&mutex);
        if(set && requested == desired_volume) state.volume_pending = false;
        pthread_mutex_unlock(&mutex);
        return;
    }
    char *percent = strchr(output, '%');
    if(percent) {
        char *start = percent;
        while(start > output && start[-1] >= '0' && start[-1] <= '9') start--;
        int volume = clamp((int)strtol(start, NULL, 10), 0, 100);
        pthread_mutex_lock(&mutex);
        state.volume = volume;
        if(!set && !state.volume_pending) desired_volume = volume;
        if(set && requested == desired_volume) state.volume_pending = false;
        state.revision++;
        pthread_mutex_unlock(&mutex);
    } else {
        pthread_mutex_lock(&mutex);
        if(set && requested == desired_volume) state.volume_pending = false;
        pthread_mutex_unlock(&mutex);
    }
}

static void audio_list(void)
{
    char output[1600];
    int rc = shell_command("printf '播放设备\n'; /usr/bin/aplay -l 2>/dev/null | grep '^card' || true; printf '\n录音设备\n'; /usr/bin/arecord -l 2>/dev/null | grep '^card' || true", output, sizeof(output), 5000);
    pthread_mutex_lock(&mutex);
    snprintf(state.audio, sizeof(state.audio), "%s", output[0] ? output : "ALSA 工具不可用");
    state.revision++;
    pthread_mutex_unlock(&mutex);
    if(rc != 0) notice("声卡扫描未完成");
}

static void audio_beep(void)
{
    prepare_speaker_mixer();
    char path[] = "/tmp/sogou-chime-XXXXXX";
    int fd = mkstemp(path);
    if(fd < 0) { notice("无法创建测试音文件"); return; }

    /* 0.7s @ 48kHz stereo S16_LE pleasant two-note Material chime */
    const int rate = 48000;
    const int frames = (rate * 7) / 10; /* 33600 stereo frames = 0.7s */
    int16_t *pcm = malloc((size_t)frames * 2 * sizeof(int16_t));
    if(!pcm) { close(fd); unlink(path); return; }

    const int half = frames / 2;
    for(int i = 0; i < frames; i++) {
        int j = i < half ? i : i - half;
        int len = i < half ? half : frames - half;
        double attack = fmin(1.0, j / 600.0);
        double decay = fmin(1.0, (len - 1 - j) / 4800.0);
        double env = attack * decay;
        double f1 = i < half ? 523.25 : 659.25;  /* C5 -> E5 */
        double f2 = i < half ? 783.99 : 1046.50; /* G5 -> C6 */
        double t = (double)j / rate;
        double sample = (0.65 * sin(6.283185307179586 * f1 * t) +
                         0.35 * sin(6.283185307179586 * f2 * t)) * env * 14000.0;
        int16_t s = (int16_t)sample;
        pcm[i * 2] = s;
        pcm[i * 2 + 1] = s;
    }
    size_t total_bytes = (size_t)frames * 2 * sizeof(int16_t);
    bool written = write(fd, pcm, total_bytes) == (ssize_t)total_bytes;
    free(pcm);
    close(fd);

    char out[256];
    char *argv[] = { "/usr/bin/aplay", "-q", "-D", "plughw:0,0", "-t", "raw", "-f", "S16_LE", "-r", "48000", "-c", "2", path, NULL };
    int rc = written ? command(argv, out, sizeof(out), 5000) : -1;
    if(rc != 0 && written) {
        char *fallback[] = { "/usr/bin/aplay", "-q", "-t", "raw", "-f", "S16_LE", "-r", "48000", "-c", "2", path, NULL };
        rc = command(fallback, out, sizeof(out), 5000);
    }
    unlink(path);
    notice(rc == 0 ? "已播放 48kHz 测试音" : "扬声器播放失败 (plughw:0,0)");
}

static void audio_rec_play(void)
{
    pthread_mutex_lock(&mutex);
    if(state.rec_state != HW_REC_IDLE) {
        pthread_mutex_unlock(&mutex);
        notice("请先停止当前录音");
        return;
    }
    hw_mic_mode_t mode = state.mic_mode;
    state.audio_test_busy = true;
    snprintf(state.audio_test_status, sizeof(state.audio_test_status), "正在录制 3 秒...");
    state.revision++;
    pthread_mutex_unlock(&mutex);

    hw_set_record_led(true);

    const char *raw_path = "/tmp/sogou-selftest.raw";
    const char *wav_path = "/tmp/sogou-selftest-play.wav";
    const char *dsp_status = "/tmp/sogou-dsp-selftest.json";
    char out[256];
    int peak_pct = 0;
    bool wav_ok = false;

    const char *dsp_bin = find_dsp_binary();
    if(dsp_bin) {
        unlink(wav_path);
        unlink(dsp_status);
        const char *mstr = mic_mode_cli_name(mode);
        char *dsp_argv[] = {
            (char *)dsp_bin, "--mode", (char *)mstr,
            "--out", (char *)wav_path,
            "--duration", "3",
            "--status-file", (char *)dsp_status,
            NULL
        };
        int drc = command(dsp_argv, out, sizeof(out), 8000);
        struct stat st;
        if(drc == 0 && stat(wav_path, &st) == 0 && st.st_size > 44) {
            wav_ok = true;
            if(!parse_dsp_status_json(dsp_status, &peak_pct, NULL)) peak_pct = 60;
        }
        unlink(dsp_status);
    }

    const char *dev = (mode == HW_MIC_DIR_2MIC) ? "plughw:2,0" : "plughw:1,0";
    if(!wav_ok) {
        int ch = (mode == HW_MIC_DIR_2MIC) ? 2 : 8;
        char ch_str[8];
        snprintf(ch_str, sizeof(ch_str), "%d", ch);
        char *rec_argv[] = { "/usr/bin/arecord", "-q", "-D", (char *)dev, "-d", "3", "-t", "raw", "-f", "S16_LE", "-r", "16000", "-c", ch_str, (char *)raw_path, NULL };
        int rc = command(rec_argv, out, sizeof(out), 6000);
        if(rc != 0) {
            dev = (ch == 8) ? "plughw:2,0" : "plughw:1,0";
            ch = (ch == 8) ? 2 : 8;
            snprintf(ch_str, sizeof(ch_str), "%d", ch);
            char *rec_fb[] = { "/usr/bin/arecord", "-q", "-D", (char *)dev, "-d", "3", "-t", "raw", "-f", "S16_LE", "-r", "16000", "-c", ch_str, (char *)raw_path, NULL };
            rc = command(rec_fb, out, sizeof(out), 6000);
        }

        if(rc == 0) {
            FILE *in = fopen(raw_path, "rb");
            FILE *wf = fopen(wav_path, "wb");
            if(in && wf) {
                write_wav_header(wf, 16000, 1, 0);
                int16_t frame_buf[8 * 256];
                int16_t mono_buf[256];
                int max_abs = 0;
                uint32_t data_bytes = 0;
                size_t nframes;
                while((nframes = fread(frame_buf, (size_t)ch * sizeof(int16_t), 256, in)) > 0) {
                    for(size_t i = 0; i < nframes; i++) {
                        int32_t sum = 0;
                        int active_ch = (ch == 8) ? 6 : ch;
                        for(int c = 0; c < active_ch; c++) sum += frame_buf[i * (size_t)ch + (size_t)c];
                        int32_t avg = sum / active_ch;
                        if(avg > 32767) avg = 32767;
                        if(avg < -32768) avg = -32768;
                        int a = abs((int)avg);
                        if(a > max_abs) max_abs = a;
                        mono_buf[i] = (int16_t)avg;
                    }
                    fwrite(mono_buf, sizeof(int16_t), nframes, wf);
                    data_bytes += (uint32_t)(nframes * sizeof(int16_t));
                }
                write_wav_header(wf, 16000, 1, data_bytes);
                peak_pct = clamp((max_abs * 100) / 32767, 0, 100);
                wav_ok = data_bytes > 0;
            }
            if(in) fclose(in);
            if(wf) fclose(wf);
        }
        unlink(raw_path);
    }

    hw_set_record_led(false);

    if(wav_ok) {
        pthread_mutex_lock(&mutex);
        state.last_test_peak = peak_pct;
        state.mic_peak = peak_pct;
        snprintf(state.audio_test_status, sizeof(state.audio_test_status), "正在回放 (峰值 %d%%)...", peak_pct);
        state.revision++;
        pthread_mutex_unlock(&mutex);

        prepare_speaker_mixer();
        char *play_argv[] = { "/usr/bin/aplay", "-q", "-D", "plughw:0,0", (char *)wav_path, NULL };
        int prc = command(play_argv, out, sizeof(out), 8000);
        if(prc != 0) {
            char *play_fb[] = { "/usr/bin/aplay", "-q", (char *)wav_path, NULL };
            prc = command(play_fb, out, sizeof(out), 8000);
        }
        unlink(wav_path);

        pthread_mutex_lock(&mutex);
        state.audio_test_busy = false;
        snprintf(state.audio_test_status, sizeof(state.audio_test_status),
                 prc == 0 ? "自检通过 · 峰值 %d%%" : "已录制 %d%% · 回放失败", peak_pct);
        state.revision++;
        pthread_mutex_unlock(&mutex);
        notice(prc == 0 ? "3秒录放自检完成" : "录音成功，扬声器回放失败");
    } else {
        unlink(wav_path);
        pthread_mutex_lock(&mutex);
        state.audio_test_busy = false;
        snprintf(state.audio_test_status, sizeof(state.audio_test_status), "麦克风采集失败 (%s)", dev);
        state.revision++;
        pthread_mutex_unlock(&mutex);
        notice("麦克风采集失败，请检查声卡");
    }
}

static void wifi_scan(void)
{
    pthread_mutex_lock(&mutex);
    state.wifi_scanning = true;
    state.revision++;
    pthread_mutex_unlock(&mutex);

    char output[1024];
    char *argv[] = { "/usr/bin/nmcli", "-t", "-f", "SSID,SIGNAL,SECURITY", "dev", "wifi", "list", "ifname", "wlan0", "--rescan", "yes", NULL };
    int rc = command(argv, output, sizeof(output), 12000);
    char formatted[1024] = "";
    if(rc == 0) {
        char *save, *line = strtok_r(output, "\n", &save);
        int networks = 0;
        size_t used = 0;
        while(line && networks < 5) {
            char *security = strrchr(line, ':');
            if(security) {
                *security++ = 0;
                char *sig = strrchr(line, ':');
                if(sig) {
                    *sig++ = 0;
                    int strength = clamp((int)strtol(sig, NULL, 10), 0, 100);
                    const char *bars[] = { "|...", "||..", "|||.", "||||" };
                    int count = snprintf(formatted + used, sizeof(formatted) - used,
                                         "%.18s  [%s] %d%% %.8s\n",
                                         line[0] ? line : "隐藏网络",
                                         bars[clamp(strength / 25, 0, 3)],
                                         strength,
                                         security[0] ? security : "开放");
                    if(count > 0 && (size_t)count < sizeof(formatted) - used) used += (size_t)count;
                    networks++;
                }
            }
            line = strtok_r(NULL, "\n", &save);
        }
    }

    pthread_mutex_lock(&mutex);
    state.wifi_scanning = false;
    snprintf(state.wifi_list, sizeof(state.wifi_list), "%s",
             rc == 0 ? (formatted[0] ? formatted : "未发现无线网络")
                     : "扫描不可用 (请检查 wlan0)");
    state.revision++;
    pthread_mutex_unlock(&mutex);
    notice(rc == 0 ? "Wi-Fi 扫描完成" : rc == -2 ? "Wi-Fi 扫描超时" : "Wi-Fi 扫描不可用");
}

/* Dedicated live recording worker: uses sogou-audio-dsp when installed, else arecord fallback */
static void *rec_worker_main(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&mutex);
    hw_mic_mode_t mode = state.mic_mode;
    pthread_mutex_unlock(&mutex);

    const char *dir = "/data/Sogou-E1/Recordings";
    mkdir("/data", 0755);
    mkdir("/data/Sogou-E1", 0755);
    if(mkdir(dir, 0755) != 0 && errno != EEXIST) {
        dir = "/tmp/sogou-recordings";
        mkdir(dir, 0755);
    }

    time_t now_t = time(NULL);
    struct tm lt;
    localtime_r(&now_t, &lt);
    char fname[64], fullpath[160];
    strftime(fname, sizeof(fname), "REC_%Y%m%d_%H%M%S.wav", &lt);
    snprintf(fullpath, sizeof(fullpath), "%s/%s", dir, fname);

    const char *dsp_bin = find_dsp_binary();
    if(dsp_bin) {
        const char *mstr = mic_mode_cli_name(mode);
        const char *st_path = "/tmp/sogou-dsp-status.json";
        unlink(st_path);
        /* Ensure unique path (sogou-audio-dsp refuses to overwrite) */
        struct stat st_exist;
        if(stat(fullpath, &st_exist) == 0) {
            snprintf(fname, sizeof(fname), "REC_%04d%02d%02d_%02d%02d%02d_%u.wav",
                     lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                     lt.tm_hour, lt.tm_min, lt.tm_sec, (unsigned)(hw_millis() % 1000));
            snprintf(fullpath, sizeof(fullpath), "%s/%s", dir, fname);
        }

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
                "--mode", (char *)mstr,
                "--out", fullpath,
                "--status-file", (char *)st_path,
                NULL
            };
            execv(argv[0], argv);
            _exit(127);
        }
        if(child > 0) {
            setpgid(child, child);
            bool sent_pause = false;
            uint32_t elapsed_ms = 0;
            uint32_t last_ms = hw_millis();
            int st = 0;
            while(!atomic_load(&stopping) && !atomic_load(&rec_stop_flag)) {
                pid_t wr = waitpid(child, &st, WNOHANG);
                if(wr == child) break;

                bool paused = atomic_load(&rec_pause_flag);
                if(paused != sent_pause) {
                    kill(child, paused ? SIGUSR1 : SIGUSR2);
                    sent_pause = paused;
                }

                uint32_t cur = hw_millis();
                if(!paused) elapsed_ms += (cur - last_ms);
                last_ms = cur;

                int peak_pct = paused ? 0 : state.mic_peak;
                uint32_t dsp_elapsed = elapsed_ms;
                if(parse_dsp_status_json(st_path, &peak_pct, &dsp_elapsed)) {
                    elapsed_ms = dsp_elapsed;
                }
                if(paused) peak_pct = 0;

                pthread_mutex_lock(&mutex);
                state.mic_peak = peak_pct;
                state.rec_elapsed_ms = elapsed_ms;
                state.rec_state = paused ? HW_REC_PAUSED : HW_REC_RECORDING;
                pthread_mutex_unlock(&mutex);

                usleep(80000);
            }

            if(waitpid(child, &st, WNOHANG) == 0) {
                kill(child, SIGTERM);
                uint32_t wait_start = hw_millis();
                while(hw_millis() - wait_start < 1500) {
                    if(waitpid(child, &st, WNOHANG) == child) break;
                    usleep(25000);
                }
                if(waitpid(child, &st, WNOHANG) == 0) {
                    kill(-child, SIGKILL);
                    while(waitpid(child, &st, 0) < 0 && errno == EINTR) {}
                }
            }
            unlink(st_path);

            unsigned kb = 0;
            struct stat st_out;
            if(stat(fullpath, &st_out) == 0 && st_out.st_size > 0) {
                kb = (unsigned)(st_out.st_size / 1024);
            }
            pthread_mutex_lock(&mutex);
            state.rec_state = HW_REC_IDLE;
            state.mic_peak = 0;
            snprintf(state.last_rec_file, sizeof(state.last_rec_file), "%s", fname);
            state.revision++;
            pthread_mutex_unlock(&mutex);

            char msg[128];
            if(kb > 0) snprintf(msg, sizeof(msg), "已保存 %.48s (%u KB)", fname, kb);
            else snprintf(msg, sizeof(msg), "录音已结束");
            notice(msg);
            return NULL;
        }
    }

    /* Fallback path: direct ALSA arecord */
    FILE *wf = fopen(fullpath, "wb");
    if(!wf) {
        snprintf(fullpath, sizeof(fullpath), "/tmp/%s", fname);
        wf = fopen(fullpath, "wb");
    }
    if(!wf) {
        pthread_mutex_lock(&mutex);
        state.rec_state = HW_REC_IDLE;
        state.mic_peak = 0;
        pthread_mutex_unlock(&mutex);
        notice("无法创建录音文件");
        return NULL;
    }
    const uint32_t fb_rate = (mode == HW_MIC_HIRES) ? 48000 : 16000;
    write_wav_header(wf, fb_rate, 1, 0);

    const char *dev = (mode == HW_MIC_DIR_2MIC) ? "plughw:2,0" : "plughw:1,0";
    int ch = (mode == HW_MIC_DIR_2MIC) ? 2 : 8;
    char ch_str[8], rate_str[12];
    snprintf(ch_str, sizeof(ch_str), "%d", ch);
    snprintf(rate_str, sizeof(rate_str), "%u", fb_rate);

    int pipes[2];
    if(pipe2(pipes, O_CLOEXEC) < 0) {
        fclose(wf);
        pthread_mutex_lock(&mutex);
        state.rec_state = HW_REC_IDLE;
        pthread_mutex_unlock(&mutex);
        return NULL;
    }
    pid_t child = fork();
    if(child == 0) {
        setpgid(0, 0);
        dup2(pipes[1], STDOUT_FILENO);
        int null = open("/dev/null", O_WRONLY);
        if(null >= 0) dup2(null, STDERR_FILENO);
        close(pipes[0]);
        close(pipes[1]);
        char *argv[] = { "/usr/bin/arecord", "-q", "-D", (char *)dev, "-t", "raw", "-f", "S16_LE", "-r", rate_str, "-c", ch_str, NULL };
        execv(argv[0], argv);
        _exit(127);
    }
    close(pipes[1]);
    if(child < 0) {
        close(pipes[0]);
        fclose(wf);
        pthread_mutex_lock(&mutex);
        state.rec_state = HW_REC_IDLE;
        pthread_mutex_unlock(&mutex);
        return NULL;
    }
    setpgid(child, child);

    uint32_t data_bytes = 0;
    uint32_t elapsed_ms = 0;
    uint32_t last_ms = hw_millis();
    int32_t prev_in = 0, prev_out = 0;
    int16_t raw[8 * 512];
    int16_t mono[512];
    size_t frame_bytes = (size_t)ch * sizeof(int16_t);
    size_t chunk_bytes = frame_bytes * 512;

    while(!atomic_load(&stopping) && !atomic_load(&rec_stop_flag)) {
        struct pollfd pfd = { .fd = pipes[0], .events = POLLIN };
        int pr = poll(&pfd, 1, 80);
        uint32_t cur = hw_millis();
        bool paused = atomic_load(&rec_pause_flag);
        if(!paused) elapsed_ms += (cur - last_ms);
        last_ms = cur;

        if(pr > 0 && (pfd.revents & POLLIN)) {
            ssize_t got = read(pipes[0], raw, chunk_bytes);
            if(got <= 0) break;
            size_t nframes = (size_t)got / frame_bytes;
            int active_ch = (ch == 8) ? 6 : ch;
            int max_abs = 0;
            for(size_t i = 0; i < nframes; i++) {
                int32_t sum = 0;
                for(int c = 0; c < active_ch; c++) sum += raw[i * (size_t)ch + (size_t)c];
                int32_t s = sum / active_ch;
                if(mode == HW_MIC_VOICE_NR) {
                    int32_t hp = s - prev_in + (int32_t)((prev_out * 98) / 100);
                    prev_in = s;
                    prev_out = hp;
                    if(abs((int)hp) < 180) hp = hp / 4;
                    s = hp;
                }
                if(s > 32767) s = 32767;
                if(s < -32768) s = -32768;
                int a = abs((int)s);
                if(a > max_abs) max_abs = a;
                mono[i] = (int16_t)s;
            }
            if(!paused && nframes > 0) {
                fwrite(mono, sizeof(int16_t), nframes, wf);
                data_bytes += (uint32_t)(nframes * sizeof(int16_t));
            }
            int peak_pct = paused ? 0 : clamp((max_abs * 100) / 16384, 0, 100);
            pthread_mutex_lock(&mutex);
            state.mic_peak = peak_pct;
            state.rec_elapsed_ms = elapsed_ms;
            state.rec_state = paused ? HW_REC_PAUSED : HW_REC_RECORDING;
            pthread_mutex_unlock(&mutex);
        } else {
            pthread_mutex_lock(&mutex);
            state.rec_elapsed_ms = elapsed_ms;
            state.rec_state = paused ? HW_REC_PAUSED : HW_REC_RECORDING;
            if(paused) state.mic_peak = 0;
            pthread_mutex_unlock(&mutex);
        }
    }

    kill(-child, SIGTERM);
    usleep(50000);
    kill(-child, SIGKILL);
    int st;
    while(waitpid(child, &st, 0) < 0 && errno == EINTR) {}
    close(pipes[0]);

    write_wav_header(wf, fb_rate, 1, data_bytes);
    fclose(wf);

    pthread_mutex_lock(&mutex);
    state.rec_state = HW_REC_IDLE;
    state.mic_peak = 0;
    snprintf(state.last_rec_file, sizeof(state.last_rec_file), "%s", fname);
    state.revision++;
    pthread_mutex_unlock(&mutex);

    char msg[128];
    snprintf(msg, sizeof(msg), "已保存 %.48s (%u KB)", fname, (unsigned)(data_bytes / 1024));
    notice(msg);
    return NULL;
}

static void do_suspend_to_ram(void)
{
    pthread_mutex_lock(&mutex);
    if(state.rec_state != HW_REC_IDLE) {
        pthread_mutex_unlock(&mutex);
        notice("录音中无法休眠");
        return;
    }
    state.suspend_busy = true;
    pthread_mutex_unlock(&mutex);

    hw_screen_sleep(true);
    hw_set_rgb(0, 0, 0);
    hw_set_record_led(false);
    sync();

    bool ok = false;
    if(access("/bin/systemctl", X_OK) == 0) {
        pid_t child = fork();
        if(child == 0) {
            int null_fd = open("/dev/null", O_RDWR);
            if(null_fd >= 0) {
                dup2(null_fd, STDIN_FILENO);
                dup2(null_fd, STDOUT_FILENO);
                dup2(null_fd, STDERR_FILENO);
                if(null_fd > 2) close(null_fd);
            }
            char *argv[] = { "/bin/systemctl", "suspend", NULL };
            execv(argv[0], argv);
            _exit(127);
        }
        if(child > 0) {
            int st = 0;
            while(waitpid(child, &st, 0) < 0 && errno == EINTR) {}
            if(WIFEXITED(st) && WEXITSTATUS(st) == 0) ok = true;
        }
    }
    if(!ok) {
        ok = write_text("/sys/power/state", "mem\n");
        if(!ok) ok = write_text("/sys/power/state", "freeze\n");
    }

    /* Immediately upon resume (RK816 Power Key wake!) */
    hw_screen_sleep(false);
    pthread_mutex_lock(&mutex);
    state.suspend_busy = false;
    state.wake_count++;
    state.revision++;
    pthread_mutex_unlock(&mutex);
    update_stats();
    notice(ok ? "已从休眠秒醒" : "休眠失败，需要 root 权限");
}

static void *worker_main(void *unused)
{
    (void)unused;
    while(!atomic_load(&stopping)) {
        pthread_mutex_lock(&mutex);
        while(!jobs && !atomic_load(&stopping)) pthread_cond_wait(&condition, &mutex);
        unsigned pending = jobs; jobs = 0;
        int action = power_action;
        bool wifi_en = desired_wifi_en;
        bool bt_en = desired_bt_en;
        pthread_mutex_unlock(&mutex);
        if(atomic_load(&stopping)) break;
        if(pending & JOB_STATS) update_stats();
        if(pending & JOB_AUDIO) audio_list();
        if(pending & JOB_BEEP) audio_beep();
        if(pending & JOB_REC_PLAY) audio_rec_play();
        if(pending & JOB_WIFI) wifi_scan();
        if(pending & JOB_WIFI_TOG) {
            char out[128];
            char *argv[] = { "/usr/bin/nmcli", "radio", "wifi", wifi_en ? "on" : "off", NULL };
            int rc = command(argv, out, sizeof(out), 4000);
            update_stats();
            notice(rc == 0 ? (wifi_en ? "Wi-Fi 已开启" : "Wi-Fi 已关闭") : "Wi-Fi 开关不可用");
        }
        if(pending & JOB_BT_TOG) {
            char out[128];
            char *argv[] = { "/usr/sbin/rfkill", bt_en ? "unblock" : "block", "bluetooth", NULL };
            int rc = command(argv, out, sizeof(out), 3000);
            if(rc != 0) {
                char *argv2[] = { "/usr/bin/bluetoothctl", "power", bt_en ? "on" : "off", NULL };
                rc = command(argv2, out, sizeof(out), 3000);
            }
            update_stats();
            notice(rc == 0 ? (bt_en ? "蓝牙已开启" : "蓝牙已关闭") : "蓝牙开关不可用");
        }
        if(pending & JOB_POWER) {
            if(action == 3) {
                do_suspend_to_ram();
            } else {
                char output[256];
                char *argv[] = { action == 2 ? "/sbin/poweroff" : "/sbin/reboot", action == 1 ? "loader" : NULL, NULL };
                sync();
                int rc = command(argv, output, sizeof(output), 5000);
                notice(rc == 0 ? "电源指令已执行" : "电源操作失败，需要 root 权限");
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

static void enqueue(touch_point_t point)
{
    if(wake_touch) {
        if(!point.down) wake_touch = false;
        return;
    }
    if(sleeping && point.down) {
        hw_screen_sleep(false);
        wake_touch = true;
        return;
    }
    unsigned next = (qwrite + 1) % 128;
    if(next == qread) qread = (qread + 1) % 128;
    queue[qwrite] = point;
    qwrite = next;
}

static int scaled(int value, int min, int max)
{
    return max > min ? clamp((int)(((int64_t)value - min) * 319 / (max - min)), 0, 319) : clamp(value, 0, 319);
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
        } else close(fd);
    }
    globfree(&paths);
}

int hw_init(bool smoke, hw_key_cb_t callback)
{
    smoke_mode = smoke;
    key_callback = callback;
    memset(&state, 0, sizeof(state));
    state.battery = -1;
    state.temperature = -1.0f;
    state.volume = 75;
    state.brightness = 70;
    state.mic_mode = HW_MIC_VOICE_NR;
    state.rec_state = HW_REC_IDLE;
    snprintf(state.os, sizeof(state.os), "Debian 13");
    snprintf(state.rauc_slot, sizeof(state.rauc_slot), "槽位 A");
    snprintf(state.usb_mode, sizeof(state.usb_mode), "ADB + MTP + NCM");
    snprintf(state.audio, sizeof(state.audio), "正在检测 ALSA 声卡...");
    snprintf(state.audio_test_status, sizeof(state.audio_test_status), "就绪 · 点击播放测试音或录3秒");
    snprintf(state.wifi_list, sizeof(state.wifi_list), "点击扫描搜索附近 Wi-Fi");

    struct utsname sys;
    if(uname(&sys) == 0) snprintf(state.kernel, sizeof(state.kernel), "%.95s", sys.release);
    gethostname(state.hostname, sizeof(state.hostname) - 1);

    FILE *release = fopen("/etc/os-release", "r");
    if(release) {
        char line[256];
        while(fgets(line, sizeof(line), release)) {
            if(strncmp(line, "PRETTY_NAME=", 12) == 0) {
                char *val = line + 12;
                if(*val == '"') val++;
                val[strcspn(val, "\"\r\n")] = 0;
                snprintf(state.os, sizeof(state.os), "%.95s", val);
            }
        }
        fclose(release);
    }

    if(smoke) {
        state.battery = 100;
        state.battery_volts = 4.35f;
        state.battery_ma = 216;
        state.charging = true;
        state.usb_online = true;
        snprintf(state.battery_status, sizeof(state.battery_status), "已充满");
        state.temperature = 38.2f;
        state.cpu_mhz = 1008;
        state.volume = 75;
        state.brightness = 70;
        state.wifi = true;
        state.wifi_enabled = true;
        state.bt_present = true;
        state.bt_enabled = true;
        state.mic_peak = 68;
        state.last_test_peak = 72;
        state.ram_used_mib = 137;
        state.ram_total_mib = 512;
        state.disk_used_gib = 1.2;
        state.disk_total_gib = 7.3;
        snprintf(state.os, sizeof(state.os), "Debian 13");
        snprintf(state.kernel, sizeof(state.kernel), "6.12.69");
        snprintf(state.hostname, sizeof(state.hostname), "sogou-e1");
        snprintf(state.ip, sizeof(state.ip), "192.168.1.85");
        snprintf(state.wifi_ssid, sizeof(state.wifi_ssid), "Studio-5G");
        snprintf(state.usb_mode, sizeof(state.usb_mode), "ADB + MTP + NCM (已就绪)");
        snprintf(state.rauc_slot, sizeof(state.rauc_slot), "槽位 A");
        snprintf(state.input_names, sizeof(state.input_names), "st1633i, adc-keys, rk816-pwrkey");
        snprintf(state.audio_test_status, sizeof(state.audio_test_status), "自检通过 · 峰值 72%%");
        snprintf(state.audio, sizeof(state.audio), "声卡 0: rk3308-acodec (扬声器)\n声卡 1: pdm-6mic (6麦阵列)\n声卡 2: ac107-2mic (双指向)");
        snprintf(state.wifi_list, sizeof(state.wifi_list),
                 "Studio-5G   [||||] 92%% WPA2\nSogou-Lab   [|||.] 76%% WPA2\nOffice-IoT  [||..] 54%% 开放");
        return 0;
    }

    backlight_max = read_int(BACKLIGHT "max_brightness", 255);
    if(backlight_max <= 0) backlight_max = 255;
    int current = read_int(BACKLIGHT "brightness", -1);
    if(current >= 0) state.brightness = clamp(current * 100 / backlight_max, 1, 100);
    brightness_saved = state.brightness;

    key_led_max = read_int(KEY_LED_DIR "max_brightness", 1);
    if(key_led_max <= 0) key_led_max = 1;

    discover_inputs();
    atomic_store(&stopping, false);
    jobs = JOB_STATS | JOB_AUDIO;
    if(pthread_create(&worker, NULL, worker_main, NULL) != 0) return -1;
    worker_started = true;
    if(pthread_create(&volume_worker, NULL, volume_main, NULL) != 0) return -1;
    volume_worker_started = true;
    return 0;
}

void hw_poll_input(void)
{
    for(int i = 0; i < device_count; i++) {
        input_device_t *dev = &devices[i];
        struct input_event event;
        int budget = 256;
        while(budget-- > 0 && read(dev->fd, &event, sizeof(event)) == sizeof(event)) {
            if(dev->dropped) {
                if(event.type != EV_SYN || event.code != SYN_REPORT) continue;
                dev->dropped = false;
                unsigned long keys[BIT_WORDS(KEY_CNT)] = {0};
                ioctl(dev->fd, EVIOCGKEY(sizeof(keys)), keys);
                dev->contact = HAS_BIT(keys, BTN_TOUCH);
                struct input_absinfo info;
                if(ioctl(dev->fd, EVIOCGABS(dev->mt ? ABS_MT_POSITION_X : ABS_X), &info) == 0)
                    pointer.x = scaled(info.value, dev->xmin, dev->xmax);
                if(ioctl(dev->fd, EVIOCGABS(dev->mt ? ABS_MT_POSITION_Y : ABS_Y), &info) == 0)
                    pointer.y = scaled(info.value, dev->ymin, dev->ymax);
                pointer.down = dev->contact;
                enqueue(pointer);
                continue;
            }
            if(event.type == EV_KEY) {
                if(dev->touch && event.code == BTN_TOUCH) { dev->contact = event.value != 0; pointer.down = dev->contact; }
                else if(key_callback) key_callback(event.code, event.value);
            }
            if(!dev->touch) continue;
            if(event.type == EV_ABS) {
                if(event.code == ABS_MT_SLOT) dev->slot = clamp(event.value, 0, 15);
                if(event.code == ABS_MT_TRACKING_ID) slots[dev->slot].down = event.value >= 0;
                if(event.code == ABS_MT_POSITION_X) slots[dev->slot].x = scaled(event.value, dev->xmin, dev->xmax);
                if(event.code == ABS_MT_POSITION_Y) slots[dev->slot].y = scaled(event.value, dev->ymin, dev->ymax);
                if(event.code == ABS_X) pointer.x = scaled(event.value, dev->xmin, dev->xmax);
                if(event.code == ABS_Y) pointer.y = scaled(event.value, dev->ymin, dev->ymax);
            }
            if(event.type == EV_SYN && event.code == SYN_DROPPED) {
                memset(slots, 0, sizeof(slots)); pointer.down = false;
                dev->dropped = true;
                enqueue(pointer);
            }
            if(event.type == EV_SYN && event.code == SYN_REPORT) {
                touch_point_t point = pointer;
                if(dev->mt) {
                    bool any = false;
                    for(int s = 0; s < 16; s++) if(slots[s].down) { point = slots[s]; any = true; break; }
                    if(!any && !dev->tracking && dev->contact) { point = slots[dev->slot]; point.down = true; }
                    else if(!any) point.down = false;
                }
                pointer = point;
                enqueue(point);
            }
        }
    }
}

void hw_pointer_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    static touch_point_t last;
    if(qread != qwrite) { last = queue[qread]; qread = (qread + 1) % 128; }
    data->point.x = last.x; data->point.y = last.y;
    data->state = last.down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->continue_reading = qread != qwrite;
}

void hw_snapshot(hw_snapshot_t *out)
{
    pthread_mutex_lock(&mutex);
    *out = state;
    pthread_mutex_unlock(&mutex);
}

void hw_refresh(void) { schedule(JOB_STATS); }

bool hw_set_brightness(int percent)
{
    percent = clamp(percent, 1, 100);
    brightness_saved = percent;
    bool ok = sleeping || write_int(BACKLIGHT "brightness", (percent * backlight_max + 99) / 100);
    pthread_mutex_lock(&mutex); state.brightness = percent; pthread_mutex_unlock(&mutex);
    return ok;
}

bool hw_screen_sleep(bool sleep)
{
    bool ok = write_int(BACKLIGHT "brightness", sleep ? 0 : (brightness_saved * backlight_max + 99) / 100);
    if(ok) sleeping = sleep;
    pthread_mutex_lock(&mutex); state.asleep = sleeping; pthread_mutex_unlock(&mutex);
    return ok;
}

bool hw_is_asleep(void) { return sleeping; }

bool hw_set_rgb(int red, int green, int blue)
{
    bool r = write_int("/sys/class/leds/red/brightness", clamp(red, 0, 255));
    bool g = write_int("/sys/class/leds/green/brightness", clamp(green, 0, 255));
    bool b = write_int("/sys/class/leds/blue/brightness", clamp(blue, 0, 255));
    return r && g && b;
}

bool hw_set_record_led_level(int level_0_to_255)
{
    level_0_to_255 = clamp(level_0_to_255, 0, 255);
    int hw_val = (key_led_max > 1) ? (level_0_to_255 * key_led_max / 255) : (level_0_to_255 > 40 ? 1 : 0);
    return write_int(KEY_LED_DIR "brightness", hw_val);
}

bool hw_set_record_led(bool enabled)
{
    return hw_set_record_led_level(enabled ? 255 : 0);
}

bool hw_haptic(void)
{
    if(smoke_mode) return true;
    if(vibrator_fd < 0) return false;
    struct ff_effect effect = {0};
    effect.type = FF_RUMBLE; effect.id = effect_id;
    effect.u.rumble.strong_magnitude = 0x8000;
    effect.u.rumble.weak_magnitude = 0x8000;
    effect.replay.length = 70;
    if(ioctl(vibrator_fd, EVIOCSFF, &effect) < 0) return false;
    effect_id = effect.id;
    struct input_event event = { .type = EV_FF, .code = (uint16_t)effect_id, .value = 1 };
    return write(vibrator_fd, &event, sizeof(event)) == sizeof(event);
}

void hw_volume_set(int percent)
{
    pthread_mutex_lock(&mutex);
    desired_volume = clamp(percent, 0, 100);
    if(smoke_mode) state.volume = desired_volume;
    else state.volume_pending = true;
    pthread_mutex_unlock(&mutex);
    schedule(JOB_VOLUME);
}

void hw_audio_list(void) { schedule(JOB_AUDIO); }
void hw_audio_beep(void) { schedule(JOB_BEEP); }
void hw_audio_rec_play(void) { schedule(JOB_REC_PLAY); }

void hw_rec_set_mic_mode(hw_mic_mode_t mode)
{
    pthread_mutex_lock(&mutex);
    state.mic_mode = mode;
    state.revision++;
    pthread_mutex_unlock(&mutex);
}

void hw_rec_start(void)
{
    pthread_mutex_lock(&mutex);
    if(state.rec_state != HW_REC_IDLE) { pthread_mutex_unlock(&mutex); return; }
    state.rec_state = HW_REC_RECORDING;
    state.rec_elapsed_ms = 0;
    state.mic_peak = smoke_mode ? 64 : 0;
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
    } else {
        pthread_mutex_lock(&mutex);
        state.rec_state = HW_REC_IDLE;
        pthread_mutex_unlock(&mutex);
        notice("启动录音线程失败");
    }
}

void hw_rec_pause(void)
{
    pthread_mutex_lock(&mutex);
    if(state.rec_state == HW_REC_RECORDING) {
        state.rec_state = HW_REC_PAUSED;
        atomic_store(&rec_pause_flag, true);
        state.revision++;
    }
    pthread_mutex_unlock(&mutex);
}

void hw_rec_resume(void)
{
    pthread_mutex_lock(&mutex);
    if(state.rec_state == HW_REC_PAUSED) {
        state.rec_state = HW_REC_RECORDING;
        atomic_store(&rec_pause_flag, false);
        state.revision++;
    }
    pthread_mutex_unlock(&mutex);
}

void hw_rec_stop(void)
{
    atomic_store(&rec_stop_flag, true);
    atomic_store(&rec_pause_flag, false);
    if(smoke_mode) {
        pthread_mutex_lock(&mutex);
        state.rec_state = HW_REC_IDLE;
        state.mic_peak = 0;
        state.revision++;
        pthread_mutex_unlock(&mutex);
        return;
    }
    if(rec_worker_started) {
        pthread_join(rec_worker, NULL);
        rec_worker_started = false;
    }
    hw_set_record_led(false);
}

void hw_wifi_scan(void)
{
    if(!smoke_mode) {
        pthread_mutex_lock(&mutex);
        snprintf(state.wifi_list, sizeof(state.wifi_list), "正在扫描 wlan0...");
        state.revision++;
        pthread_mutex_unlock(&mutex);
    }
    schedule(JOB_WIFI);
}

void hw_wifi_set_enabled(bool enabled)
{
    pthread_mutex_lock(&mutex);
    desired_wifi_en = enabled;
    if(smoke_mode) { state.wifi_enabled = enabled; state.wifi = enabled; }
    pthread_mutex_unlock(&mutex);
    schedule(JOB_WIFI_TOG);
}

void hw_bt_set_enabled(bool enabled)
{
    pthread_mutex_lock(&mutex);
    desired_bt_en = enabled;
    if(smoke_mode) { state.bt_enabled = enabled; }
    pthread_mutex_unlock(&mutex);
    schedule(JOB_BT_TOG);
}

void hw_power_action(int action)
{
    if(smoke_mode) { notice("预览模式：已模拟电源操作"); return; }
    pthread_mutex_lock(&mutex);
    power_action = clamp(action, 0, 3);
    pthread_mutex_unlock(&mutex);
    schedule(JOB_POWER);
}

void hw_shutdown(void)
{
    atomic_store(&stopping, true);
    atomic_store(&rec_stop_flag, true);
    pthread_mutex_lock(&mutex);
    pthread_cond_signal(&condition);
    pthread_cond_signal(&volume_condition);
    pthread_mutex_unlock(&mutex);
    if(rec_worker_started) { pthread_join(rec_worker, NULL); rec_worker_started = false; }
    if(worker_started) { pthread_join(worker, NULL); worker_started = false; }
    if(volume_worker_started) { pthread_join(volume_worker, NULL); volume_worker_started = false; }
    if(vibrator_fd >= 0) {
        if(effect_id >= 0) {
            struct input_event event = { .type = EV_FF, .code = (uint16_t)effect_id, .value = 0 };
            ssize_t r = write(vibrator_fd, &event, sizeof(event));
            (void)r;
            ioctl(vibrator_fd, EVIOCRMFF, effect_id);
        }
        close(vibrator_fd);
    }
    for(int i = 0; i < device_count; i++) close(devices[i].fd);
    if(sleeping) hw_screen_sleep(false);
    if(!smoke_mode) { hw_set_rgb(0, 0, 0); hw_set_record_led(false); }
}
