/* Sogou E1 audio capture/processing engine. SPDX-License-Identifier: MIT */
#define _POSIX_C_SOURCE 200809L
#include <alloca.h>
#include <alsa/asoundlib.h>
#include <rnnoise.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/i2c-dev.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Recent build toolchains have glibc 2.43+ libm default-version changes.
 * Bind the unchanged AArch64 scalar APIs to their baseline ABI so the target
 * runs on Debian 13 (glibc 2.41), without bundling a replacement libc. */
#if defined(__aarch64__) && defined(__GLIBC__)
__asm__(".symver log10f,log10f@GLIBC_2.17");
__asm__(".symver sqrtf,sqrtf@GLIBC_2.17");
__asm__(".symver remainder,remainder@GLIBC_2.17");
#endif

#define PI 3.14159265358979323846
#define FFT_N 1024
#define RING_N 2048
#define MAX_FRAME 960
#define MAX_LAG 16 /* 88 mm vertical aperture: up to 12.4 samples at 48 kHz. */
#define NR_DELAY_FRAMES 2 /* Effective lookahead of the pinned Xiph RNNoise 0.2 model. */
#define CEILING 0.891250938f /* -1 dBFS */
#define FIR_N 127
#define NR_FIR_N 63

typedef enum { AUTO, VOICE, DIRECTIONAL, CONFERENCE, HIRES } Mode;
typedef enum { SINGLE_VOICE, OUTDOOR_WIND, MULTI_VOICE, MUSIC_LIVE } Scene;
static const char *const scene_names[] = {
    "single_voice", "outdoor_wind", "conference", "music_live"
};
typedef struct {
    Mode mode;
    const char *name, *out, *in, *raw, *status, *device, *stream_alsa;
    double duration, gain_db;
    bool nr, stream_stdout, realtime;
    unsigned rate, output_rate, channels, stream_rate, stream_bits;
} Options;
typedef struct {
    FILE *f;
    uint64_t bytes;
    unsigned channels, rate;
} Writer;
typedef struct {
    FILE *f;
    uint64_t remaining;
    unsigned bits, valid_bits, rate, align;
} Reader;
typedef struct { double re, im; } Complex;
typedef struct { float b0, b1, b2, a1, a2, z1, z2; } Biquad;
typedef struct { double x, y; } Mic;
/* Metres, ALSA channel order: left/right PDM at top, middle, bottom; AC107.
 * +x = screen right, +y = top/front. Arrival delay = -position dot source / c.
 * Azimuth is screen-clockwise: Top 0, Right 90, Bottom 180, Left 270. */
static const Mic default_geometry[8] = {
    {-0.017, 0.028}, {0.017, 0.028},
    {-0.017, 0.000}, {0.017, 0.000},
    {-0.017,-0.028}, {0.017,-0.028},
    {-0.011, 0.044}, {0.011, 0.044}
};
typedef struct {
    float ring[RING_N][8], rms[8], delays[8];
    uint64_t samples;
    Biquad hp[2];
    DenoiseState *rn[2];
    float gain, vad, doa, confidence, noise_db, peak, db_fs;
    float preamp, wet, wide, cutoff, low_ratio, pitch, high_ratio, flatness, agc_gate;
    float dry[NR_DELAY_FRAMES][2][MAX_FRAME];
    float fir[FIR_N], fir_history[FIR_N];
    float file_fir_history[2][FIR_N];
    unsigned file_fir_pos, file_decimate_phase;
    float nr_fir[NR_FIR_N], nr_history[2][NR_FIR_N], nr_previous[2];
    unsigned nr_pos[2];
    unsigned dry_slot, fir_pos, decimate_phase, candidate_count, marks;
    Scene scene, candidate;
    char *mark_json;
    double previous_energy;
    unsigned sustained;
    unsigned speech_hold;
    bool top_active;
    bool geometry_calibrated;
    Mic geometry[8];
} DSP;
static volatile sig_atomic_t stopping, paused, toggle_nr, mark_requested;
static volatile sig_atomic_t mode_requested;
static struct timespec mark_time;

static void on_signal(int sig)
{
    if (sig == SIGUSR1) paused = 1;
    else if (sig == SIGUSR2) paused = 0;
    else if (sig == SIGHUP) {
        clock_gettime(CLOCK_MONOTONIC, &mark_time);
        mark_requested = 1;
    }
    else if (sig == SIGRTMIN+1) toggle_nr ^= 1;
    else stopping = 1;
}
static void on_mode_signal(int sig, siginfo_t *info, void *context)
{
    (void)sig; (void)context;
    if(info->si_code == SI_QUEUE && info->si_value.sival_int >= 0 && info->si_value.sival_int < 4)
        mode_requested = info->si_value.sival_int + 1;
}
static void nap(void)
{
    struct timespec t = {0, 1000000};
    nanosleep(&t, NULL);
}
static unsigned u16(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t u32(const unsigned char *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void put16(unsigned char *p, unsigned x) { p[0] = x; p[1] = x >> 8; }
static void put32(unsigned char *p, uint32_t x)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = x >> (8 * i);
}
static float clampf(float x, float lo, float hi) { return fminf(hi, fmaxf(lo, x)); }

static bool json_token(char **p, char token)
{
    while (isspace((unsigned char)**p)) ++*p;
    if (**p != token) return false;
    ++*p;
    return true;
}
/* Strict JSON array of eight [x_metres,y_metres] pairs in ALSA channel order.
 * Optional file is loaded at process startup; malformed calibration is an error. */
static int geometry_load(DSP *d, const char *path)
{
    memcpy(d->geometry, default_geometry, sizeof d->geometry);
    FILE *f = fopen(path, "r");
    if (!f) {
        if (errno == ENOENT) return 0;
        perror(path); return -1;
    }
    char text[4096];
    size_t n = fread(text, 1, sizeof text-1, f);
    bool failed = ferror(f) || !feof(f);
    fclose(f); text[n] = '\0';
    Mic geometry[8];
    char *p = text;
    if (failed || !json_token(&p, '[')) goto invalid;
    for (unsigned c = 0; c < 8; ++c) {
        if (!json_token(&p, '[')) goto invalid;
        double *coordinate[2] = {&geometry[c].x, &geometry[c].y};
        for (unsigned axis = 0; axis < 2; ++axis) {
            while (isspace((unsigned char)*p)) ++p;
            /* JSON numbers: optional minus, integer, optional fraction/exponent. */
            char *start = p;
            if (*p == '-') ++p;
            if (*p == '0') ++p;
            else if (*p >= '1' && *p <= '9')
                while (isdigit((unsigned char)*p)) ++p;
            else goto invalid;
            if (*p == '.') {
                ++p;
                if (!isdigit((unsigned char)*p)) goto invalid;
                while (isdigit((unsigned char)*p)) ++p;
            }
            if (*p == 'e' || *p == 'E') {
                ++p;
                if (*p == '+' || *p == '-') ++p;
                if (!isdigit((unsigned char)*p)) goto invalid;
                while (isdigit((unsigned char)*p)) ++p;
            }
            char *end;
            errno = 0;
            *coordinate[axis] = strtod(start, &end);
            if (errno || end != p || !isfinite(*coordinate[axis]) ||
                fabs(*coordinate[axis]) > 0.06) goto invalid;
            if (axis == 0 && !json_token(&p, ',')) goto invalid;
        }
        if (!json_token(&p, ']') || (c < 7 && !json_token(&p, ','))) goto invalid;
    }
    if (!json_token(&p, ']')) goto invalid;
    while (isspace((unsigned char)*p)) ++p;
    if (*p) goto invalid;
    /* Reject degenerate calibration that cannot resolve both screen axes. */
    double xx = 0, xy = 0, yy = 0;
    for (unsigned a = 0; a < 6; ++a) for (unsigned b = a+1; b < 6; ++b) {
        double x = geometry[b].x-geometry[a].x, y = geometry[b].y-geometry[a].y;
        xx += x*x; xy += x*y; yy += y*y;
    }
    if (xx*yy-xy*xy <= 1e-12) goto invalid;
    memcpy(d->geometry, geometry, sizeof geometry);
    d->geometry_calibrated = true;
    fprintf(stderr, "Loaded microphone geometry: %s\n", path);
    return 0;
invalid:
    fprintf(stderr, "%s: expected eight nondegenerate [x,y] metre pairs within +/-0.06 m\n", path);
    return -1;
}

static int wav_header(Writer *w)
{
    unsigned char h[44] = {0};
    memcpy(h, "RIFF", 4); put32(h + 4, 36 + (uint32_t)w->bytes);
    memcpy(h + 8, "WAVEfmt ", 8); put32(h + 16, 16); put16(h + 20, 1);
    put16(h + 22, w->channels); put32(h + 24, w->rate);
    put32(h + 28, w->rate * w->channels * 3); put16(h + 32, w->channels * 3);
    put16(h + 34, 24); memcpy(h + 36, "data", 4); put32(h + 40, (uint32_t)w->bytes);
    return fseeko(w->f, 0, SEEK_SET) || fwrite(h, 1, sizeof h, w->f) != sizeof h ? -1 : 0;
}
static int writer_open(Writer *w, const char *path, unsigned rate, unsigned channels)
{
    /* Exclusive creation prevents accidental destruction of recordings or input. */
    int fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) { perror(path); return -1; }
    w->f = fdopen(fd, "w+b"); w->channels = channels; w->rate = rate;
    if (!w->f) { close(fd); return -1; }
    if (wav_header(w)) { perror("WAV header"); fclose(w->f); w->f = NULL; return -1; }
    return 0;
}
static int writer_write(Writer *w, const float *samples, unsigned frames)
{
    unsigned char bytes[MAX_FRAME * 8 * 3];
    size_t n = (size_t)frames * w->channels;
    if (w->bytes + n * 3 > UINT32_MAX - 37u) {
        fprintf(stderr, "RIFF size limit reached; start a new recording\n"); return -1;
    }
    for (size_t i = 0; i < n; ++i) {
        int32_t v = (int32_t)lrintf(clampf(samples[i], -1.0f, 0.99999988f) * 8388608.0f);
        bytes[3*i] = (uint32_t)v; bytes[3*i+1] = (uint32_t)v >> 8;
        bytes[3*i+2] = (uint32_t)v >> 16;
    }
    size_t got = fwrite(bytes, 1, n * 3, w->f);
    w->bytes += got;
    if (got != n * 3) { perror("WAV write"); return -1; }
    return 0;
}
static int writer_close(Writer *w)
{
    if (!w->f) return 0;
    /* RIFF chunks must be word aligned; pad is not part of the data size. */
    int result = 0;
    if ((w->bytes & 1) && fputc(0, w->f) == EOF) result = -1;
    if (wav_header(w)) result = -1;
    if (w->bytes & 1) {
        unsigned char size[4]; put32(size, (uint32_t)(37 + w->bytes));
        if (fseeko(w->f, 4, SEEK_SET) || fwrite(size, 1, 4, w->f) != 4) result = -1;
    }
    if (fflush(w->f) || fsync(fileno(w->f))) result = -1;
    if (fclose(w->f)) result = -1;
    w->f = NULL;
    if (result) perror("WAV finalization");
    return result;
}
static int reader_open(Reader *r, const char *path, unsigned rate)
{
    unsigned char h[12], chunk[8], fmt[40];
    r->f = fopen(path, "rb");
    if (!r->f) { perror(path); return -1; }
    if (fread(h, 1, 12, r->f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h+8, "WAVE", 4))
        goto invalid;
    uint64_t boundary = (uint64_t)u32(h + 4) + 8;
    bool have_fmt = false;
    while ((uint64_t)ftello(r->f) + 8 <= boundary && fread(chunk, 1, 8, r->f) == 8) {
        uint32_t size = u32(chunk + 4);
        off_t start = ftello(r->f);
        if ((uint64_t)start + size > boundary) goto invalid;
        if (!memcmp(chunk, "fmt ", 4)) {
            size_t count = size < sizeof fmt ? size : sizeof fmt;
            if (count < 16 || fread(fmt, 1, count, r->f) != count) goto invalid;
            unsigned format = u16(fmt);
            r->bits = u16(fmt+14); r->valid_bits = r->bits;
            if (format == 0xfffe) {
                static const unsigned char pcm_guid[16] =
                    {1,0,0,0,0,0,0x10,0,0x80,0,0,0xaa,0,0x38,0x9b,0x71};
                if (count < 40 || u16(fmt+16) < 22 || memcmp(fmt+24, pcm_guid, 16)) goto invalid;
                format = 1; r->valid_bits = u16(fmt+18);
            }
            r->rate = u32(fmt+4); r->align = u16(fmt+12);
            if (format != 1 || u16(fmt+2) != 8 || r->rate != rate ||
                (r->bits != 16 && r->bits != 24 && r->bits != 32) ||
                r->align != 8 * r->bits / 8 || !r->valid_bits || r->valid_bits > r->bits ||
                u32(fmt+8) != r->rate * r->align) goto invalid;
            have_fmt = true;
        } else if (!memcmp(chunk, "data", 4)) {
            if (!have_fmt || size % r->align) goto invalid;
            struct stat st;
            if (fstat(fileno(r->f), &st) || (uint64_t)st.st_size < (uint64_t)start + size)
                goto invalid;
            r->remaining = size; return 0;
        }
        if (fseeko(r->f, start + size + (size & 1), SEEK_SET)) goto invalid;
    }
invalid:
    fprintf(stderr, "%s: expected bounded PCM 8-channel %u Hz WAV (16/24/32-bit)\n", path, rate);
    fclose(r->f); r->f = NULL; return -1;
}
static int reader_read(Reader *r, float out[][8], unsigned frames)
{
    unsigned char b[MAX_FRAME * 8 * 4];
    if ((uint64_t)frames * r->align > r->remaining) frames = r->remaining / r->align;
    size_t bytes = (size_t)frames * r->align;
    if (fread(b, 1, bytes, r->f) != bytes) { fprintf(stderr, "Truncated WAV input\n"); return -1; }
    r->remaining -= bytes;
    unsigned width = r->bits / 8;
    for (unsigned n = 0; n < frames; ++n) for (unsigned c = 0; c < 8; ++c) {
        unsigned char *p = b + ((size_t)n * 8 + c) * width;
        int32_t v;
        if (width == 2) v = (int16_t)u16(p);
        else if (width == 3) {
            uint32_t x = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
            v = (int32_t)(x | ((x & 0x800000) ? 0xff000000u : 0));
        } else v = (int32_t)u32(p);
        out[n][c] = (float)((double)v / ldexp(1.0, r->bits - 1));
    }
    return (int)frames;
}

static int ac107_config(unsigned rate)
{
    int fd = open("/dev/i2c-1", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("AC107 /dev/i2c-1"); return -1; }
    if (ioctl(fd, I2C_SLAVE_FORCE, 0x36) < 0 && ioctl(fd, I2C_SLAVE, 0x36) < 0) { perror("AC107 I2C_SLAVE_FORCE"); close(fd); return -1; }
    unsigned char regs[][2] = {
        {0x13, rate == 96000 ? 0x50 : 0xa0}, {0x60, 0x08},
        {0x20,0xa9}, {0x30,0x15}, {0x36,0x61}, {0x59,0x01},
        {0x61,0x07}, {0xa4,0x40}, {0xa9,0x40}
    };
    for (size_t i = 0; i < sizeof regs / sizeof regs[0]; ++i) {
        if (write(fd, regs[i], 2) != 2) { perror("AC107 register write"); close(fd); return -1; }
    }
    close(fd);
    struct timespec t = {0, 20000000}; nanosleep(&t, NULL);
    return 0;
}
static int capture_open(snd_pcm_t **pcm, const Options *o)
{
    int err = snd_pcm_open(pcm, o->device, SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);
    if (err < 0) goto fail;
    snd_pcm_hw_params_t *p; snd_pcm_hw_params_alloca(&p);
    unsigned rate = o->rate;
    snd_pcm_uframes_t period = rate / 100, buffer = period * 3;
    if ((err = snd_pcm_hw_params_any(*pcm, p)) < 0 ||
        (err = snd_pcm_hw_params_set_access(*pcm, p, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0 ||
        (err = snd_pcm_hw_params_set_format(*pcm, p, SND_PCM_FORMAT_S32_LE)) < 0 ||
        (err = snd_pcm_hw_params_set_channels(*pcm, p, 8)) < 0 ||
        (err = snd_pcm_hw_params_set_rate(*pcm, p, rate, 0)) < 0 ||
        (err = snd_pcm_hw_params_set_period_size_near(*pcm, p, &period, NULL)) < 0 ||
        (err = snd_pcm_hw_params_set_buffer_size_near(*pcm, p, &buffer)) < 0 ||
        (err = snd_pcm_hw_params(*pcm, p)) < 0 ||
        (err = snd_pcm_prepare(*pcm)) < 0) goto fail;
    fprintf(stderr, "Capture %s: %u Hz S32_LE 8ch, period=%lu buffer=%lu\n",
            o->device, rate, (unsigned long)period, (unsigned long)buffer);
    return 0;
fail:
    fprintf(stderr, "ALSA capture: %s\n", snd_strerror(err)); return -1;
}
static void fft(Complex *a, bool inverse)
{
    for (unsigned i = 1, j = 0; i < FFT_N; ++i) {
        unsigned bit = FFT_N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { Complex t = a[i]; a[i] = a[j]; a[j] = t; }
    }
    for (unsigned len = 2; len <= FFT_N; len <<= 1) {
        double angle = (inverse ? 2 : -2) * PI / len;
        Complex root = {cos(angle), sin(angle)};
        for (unsigned i = 0; i < FFT_N; i += len) {
            Complex w = {1, 0};
            for (unsigned j = 0; j < len/2; ++j) {
                Complex u = a[i+j], z = a[i+j+len/2];
                Complex v = {z.re*w.re - z.im*w.im, z.re*w.im + z.im*w.re};
                a[i+j] = (Complex){u.re+v.re, u.im+v.im};
                a[i+j+len/2] = (Complex){u.re-v.re, u.im-v.im};
                w = (Complex){w.re*root.re-w.im*root.im, w.re*root.im+w.im*root.re};
            }
        }
    }
    if (inverse) for (unsigned i = 0; i < FFT_N; ++i) { a[i].re /= FFT_N; a[i].im /= FFT_N; }
}
/* Return arrival delay of b relative to a, using a speech-band PHAT spectrum. */
static float gcc(const Complex *a, const Complex *b, float *confidence)
{
    Complex cross[FFT_N];
    for (unsigned k = 0; k < FFT_N; ++k) {
        double re = b[k].re*a[k].re + b[k].im*a[k].im;
        double im = b[k].im*a[k].re - b[k].re*a[k].im;
        double mag = hypot(re, im);
        unsigned bin = k < FFT_N/2 ? k : FFT_N-k;
        bool speech = bin >= 3 && bin <= 75; /* 141..3516 Hz at 48 kHz */
        cross[k] = speech && mag > 1e-12 ? (Complex){re/mag, im/mag} : (Complex){0,0};
    }
    fft(cross, true);
    double best = -1, mean = 0;
    int lag = 0;
    for (int l = -MAX_LAG; l <= MAX_LAG; ++l) {
        double x = cross[(l+FFT_N)%FFT_N].re;
        mean += fabs(x);
        if (x > best) { best = x; lag = l; }
    }
    *confidence = clampf((float)((best - mean/(2*MAX_LAG+1)) / (fabs(best) + 1e-9)), 0, 1);
    double left = cross[(lag-1+FFT_N)%FFT_N].re;
    double right = cross[(lag+1+FFT_N)%FFT_N].re;
    double denom = left - 2*best + right;
    float fractional = fabs(denom) > 1e-12 ? (float)(0.5*(left-right)/denom) : 0;
    return clampf(lag + clampf(fractional, -0.5f, 0.5f), -MAX_LAG, MAX_LAG);
}
static void classify(DSP *d, const Complex *spectrum)
{
    double total = 0, low = 0, high = 0, logs = 0, band = 0;
    Complex autocorrelation[FFT_N] = {{0}};
    for (unsigned k = 1; k < FFT_N/2; ++k) {
        double p = spectrum[k].re*spectrum[k].re + spectrum[k].im*spectrum[k].im;
        total += p;
        if (k*48000.0/FFT_N < 150) low += p;
        if (k*48000.0/FFT_N > 4000) high += p;
        if (k >= 4 && k <= 85) {
            band += p; logs += log(p + 1e-24);
            autocorrelation[k].re = autocorrelation[FFT_N-k].re = p;
        }
    }
    fft(autocorrelation, true);
    double periodicity = 0;
    for (unsigned lag = 120; lag < 480; ++lag)
        periodicity = fmax(periodicity, autocorrelation[lag].re /
                           (autocorrelation[0].re + 1e-24));
    d->low_ratio = low/(total+1e-24);
    d->high_ratio = high/(total+1e-24);
    /* A periodic remnant of a steep wind spectrum is not a reliable pitch. */
    d->pitch = periodicity*fmin(1, band/(total*0.25+1e-24));
    d->flatness = exp(logs/82)/(band/82+1e-24);
    double ratio = total/(d->previous_energy+1e-24);
    if (total > 1e-7 && ratio > 0.5 && ratio < 2) ++d->sustained;
    else d->sustained = 0;
    d->previous_energy = total;
    Scene candidate = d->confidence > 0.20f ? SINGLE_VOICE : MULTI_VOICE;
    if (d->low_ratio > 0.55f && d->pitch < 0.55f) candidate = OUTDOOR_WIND;
    else if (d->high_ratio > 0.08f && d->flatness < 0.5f && d->sustained >= 3)
        candidate = MUSIC_LIVE;
    /* Three consecutive 100 ms decisions, with silence holding the current scene. */
    if (total < 1e-7) return;
    if (candidate != d->candidate) { d->candidate = candidate; d->candidate_count = 1; }
    else if (d->candidate_count < 3) ++d->candidate_count;
    if (d->candidate_count >= 3) d->scene = candidate;
}
static void estimate(DSP *d)
{
    Complex spectra[8][FFT_N];
    for (unsigned c = 0; c < 8; ++c) {
        for (unsigned i = 0; i < FFT_N; ++i) {
            float x = d->ring[(d->samples - FFT_N + i) & (RING_N-1)][c];
            spectra[c][i] = (Complex){x * (0.5 - 0.5*cos(2*PI*i/(FFT_N-1))), 0};
        }
        fft(spectra[c], false);
    }
    float delay[8] = {0}, weight[8] = {0}, total = 0;
    for (unsigned c = 1; c < 8; ++c) {
        delay[c] = gcc(spectra[0], spectra[c], &weight[c]);
        if (weight[c] > 0.12f && d->rms[c] > 1e-10f)
            d->delays[c] = 0.4f*d->delays[c] + 0.6f*delay[c];
    }
    /* All active microphone pairs contribute to a plane-wave least squares fit. */
    double xx = 0, xy = 0, yy = 0, xt = 0, yt = 0;
    float pair_lag[28], pair_conf[28];
    unsigned active = d->top_active ? 8 : 6;
    unsigned pair = 0;
    for (unsigned a = 0; a < active; ++a) for (unsigned b = a+1; b < active; ++b) {
        float conf, lag = gcc(spectra[a], spectra[b], &conf);
        pair_lag[pair] = lag; pair_conf[pair++] = conf;
        double dx = d->geometry[b].x-d->geometry[a].x;
        double dy = d->geometry[b].y-d->geometry[a].y;
        double t = lag * 343.0 / 48000.0;
        xx += conf*dx*dx; xy += conf*dx*dy; yy += conf*dy*dy;
        xt += conf*dx*t; yt += conf*dy*t; total += conf;
    }
    double det = xx*yy-xy*xy;
    float confidence = 0;
    double angle = d->doa;
    if (det > 1e-12 && total > 2 && d->rms[0] > 1e-10f) {
        double x = (xt*yy-yt*xy)/det, y = (yt*xx-xt*xy)/det;
        /* Diffuse random pair peaks must agree with one plane-wave direction.
         * Peak prominence alone incorrectly labels independent noise as a speaker. */
        double residual = 0;
        pair = 0;
        for (unsigned a = 0; a < active; ++a) for (unsigned b = a+1; b < active; ++b) {
            double dx = d->geometry[b].x-d->geometry[a].x;
            double dy = d->geometry[b].y-d->geometry[a].y;
            double error = pair_lag[pair]-(dx*x+dy*y)*48000/343;
            residual += pair_conf[pair]*error*error; ++pair;
        }
        if (hypot(x,y) > 0.05) {
            angle = atan2(-x,-y)*180/PI;
            confidence = total/pair*exp(-residual/(2*total));
        }
    }
    float previous_confidence = d->confidence;
    d->confidence = confidence;
    if (d->vad > 0.35f && d->confidence > 0.22f && d->db_fs > -45.0f) {
        double delta = remainder(angle-d->doa, 360);
        d->doa = (float)fmod(d->doa + 0.16*delta + 360, 360);
    } else {
        /* 100 ms decisions: ~0.66 s half-life, exact hold of the last angle. */
        d->confidence = previous_confidence*0.90f;
    }
    classify(d, spectra[0]);
}
static Biquad highpass(float cutoff, unsigned rate)
{
    double k = tan(PI*cutoff/rate), norm = 1/(1+sqrt(2)*k+k*k);
    return (Biquad){norm, -2*norm, norm, 2*(k*k-1)*norm,
                    (1-sqrt(2)*k+k*k)*norm, 0, 0};
}
static float filter(Biquad *b, float x)
{
    float y = b->b0*x + b->z1;
    b->z1 = b->b1*x - b->a1*y + b->z2;
    b->z2 = b->b2*x - b->a2*y;
    return y;
}
static float limiter(float x)
{
    /* Unity gain below -3 dBFS, differentiable soft knee toward -1 dBFS. */
    float a = fabsf(x);
    if (a > 0.70794578f)
        a = 0.70794578f + (CEILING-0.70794578f)*tanhf((a-0.70794578f)/(CEILING-0.70794578f));
    return copysignf(fminf(a, CEILING), x);
}
static int dsp_init(DSP *d, const Options *o)
{
    d->gain = 1; d->noise_db = -120; d->db_fs = -120;
    if (geometry_load(d, "/etc/sogou/mic_geometry.json")) return -1;
    d->preamp = pow(10, o->gain_db/20);
    d->scene = o->mode == CONFERENCE ? MULTI_VOICE : SINGLE_VOICE;
    d->candidate = d->scene; d->wet = 1; d->cutoff = 80;
    /* 127-tap Blackman-windowed sinc: 7 kHz passband, 8 kHz Nyquist at 16 kHz.
     * State and decimation phase persist across processing frames. */
    double sum = 0;
    for (unsigned i = 0; i < FIR_N; ++i) {
        double x = (double)i-(FIR_N-1)/2;
        double sinc = x == 0 ? 2*7500.0/48000 : sin(2*PI*7500*x/48000)/(PI*x);
        d->fir[i] = sinc*(0.42-0.5*cos(2*PI*i/(FIR_N-1))+0.08*cos(4*PI*i/(FIR_N-1)));
        sum += d->fir[i];
    }
    for (unsigned i = 0; i < FIR_N; ++i) d->fir[i] /= sum;
    /* 96 -> 48 kHz anti-alias filter: voice band passes, ultrasonic input
     * cannot fold into RNNoise. History persists across every 10 ms frame. */
    sum = 0;
    for (unsigned i = 0; i < NR_FIR_N; ++i) {
        double x = (double)i-(NR_FIR_N-1)/2;
        double sinc = x == 0 ? 2*22000.0/96000 : sin(2*PI*22000*x/96000)/(PI*x);
        d->nr_fir[i] = sinc*(0.42-0.5*cos(2*PI*i/(NR_FIR_N-1))+
                            0.08*cos(4*PI*i/(NR_FIR_N-1)));
        sum += d->nr_fir[i];
    }
    for (unsigned i = 0; i < NR_FIR_N; ++i) d->nr_fir[i] /= sum;
    for (unsigned c = 0; c < 2; ++c) {
        d->hp[c] = highpass(o->mode == HIRES ? 20 : o->mode == DIRECTIONAL ? 60 : 80, o->rate);
        d->rn[c] = rnnoise_create(NULL);
        if (!d->rn[c]) { fprintf(stderr, "RNNoise allocation failed\n"); return -1; }
    }
    return 0;
}
static float aligned(const DSP *d, uint64_t at, unsigned c)
{
    /* A common MAX_LAG causal delay permits either sign of steering delay. */
    float pos = MAX_LAG - d->delays[c];
    unsigned back = (unsigned)floorf(pos);
    float f = pos - back;
    float a = at >= back ? d->ring[(at-back)&(RING_N-1)][c] : 0;
    float b = at > back ? d->ring[(at-back-1)&(RING_N-1)][c] : 0;
    return a*(1-f) + b*f;
}
static void mix_frame(DSP *d, const Options *o, float input[][8], unsigned n,
                      float signal[2][MAX_FRAME])
{
    double energy[8] = {0};
    for (unsigned i = 0; i < n; ++i) for (unsigned c = 0; c < 8; ++c)
        energy[c] += (double)input[i][c]*input[i][c];
    for (unsigned c = 0; c < 8; ++c)
        d->rms[c] = 0.9f*d->rms[c] + 0.1f*(float)(energy[c]/n);
    float array_power = 0;
    for (unsigned c = 0; c < 6; ++c) array_power += d->rms[c]/6;
    float top_power = (d->rms[6] + d->rms[7])*0.5f;
    /* Hysteresis distinguishes missing AC107 channels from active low-level audio. */
    if (top_power > fmaxf(1e-10f, array_power*0.01f)) d->top_active = true;
    else if (top_power < fmaxf(2.5e-11f, array_power*0.0025f)) d->top_active = false;
    float norm[2];
    for (unsigned c = 0; c < 2; ++c)
        norm[c] = clampf(sqrtf((array_power+1e-14f)/(d->rms[c+6]+1e-14f)), 0.005f, 4.0f);
    bool automatic = o->mode == AUTO;
    float target_wide = o->mode == CONFERENCE ||
        (automatic && (d->scene == MULTI_VOICE || d->scene == MUSIC_LIVE)) ? 1 : 0;
    d->wide += 0.05f*(target_wide-d->wide);
    float cutoff = automatic && d->scene == OUTDOOR_WIND ? 140 :
        automatic && d->scene == MUSIC_LIVE ? 20 :
        o->mode == HIRES ? 20 : o->mode == DIRECTIONAL ? 60 : 80;
    d->cutoff += 0.05f*(cutoff-d->cutoff);
    for (unsigned c = 0; c < o->channels; ++c) {
        Biquad next = highpass(d->cutoff, o->rate);
        next.z1 = d->hp[c].z1; next.z2 = d->hp[c].z2; d->hp[c] = next;
    }
    for (unsigned i = 0; i < n; ++i) {
        uint64_t at = d->samples;
        memcpy(d->ring[at & (RING_N-1)], input[i], 8*sizeof(float));
        ++d->samples;
        if (o->rate == 48000 && d->samples >= FFT_N && d->samples % 4800 == 0)
            estimate(d);
        if (automatic || o->mode == VOICE || o->mode == CONFERENCE) {
            float array = 0;
            for (unsigned c = 0; c < 6; ++c) array += aligned(d, at, c)/6;
            float x = array;
            if (o->mode == VOICE && d->top_active) {
                float top = (aligned(d, at, 6)*norm[0] + aligned(d, at, 7)*norm[1])*0.5f;
                x = 0.5f*(array+top);
            }
            if (automatic || o->mode == CONFERENCE) {
                float beam = 0, omni = 0;
                unsigned active = d->top_active ? 8 : 6;
                for (unsigned c = 0; c < active; ++c) {
                    beam += aligned(d, at, c)/active;
                    /* Same causal base delay as the steered path. */
                    omni += at >= MAX_LAG ? d->ring[(at-MAX_LAG)&(RING_N-1)][c]/active : 0;
                }
                x = beam*(1-d->wide)+omni*d->wide;
            }
            signal[0][i] = (o->rate == 96000 && !o->nr ? x : filter(&d->hp[0], x))*d->preamp;
            if(o->channels == 2) signal[1][i] = signal[0][i];
        } else {
            for (unsigned c = 0; c < 2; ++c) {
                float x = input[i][6+c];
                /* AC107's top pair is ~18 dB hotter than the PDM array.
                 * Pad before the filter/preamp; preserve unprocessed hires. */
                if (o->mode == DIRECTIONAL && d->top_active) x *= 0.125f;
                /* Missing AC107 must not produce silence/VAD=0 in directional
                 * mode: use the steered PDM array until the top pair is active. */
                if(!d->top_active) {
                    x = 0;
                    for(unsigned mic = 0; mic < 6; mic++) x += aligned(d, at, mic)/6;
                }
                signal[c][i] = (o->mode == HIRES || (o->rate == 96000 && !o->nr) ?
                                x : filter(&d->hp[c], x))*d->preamp;
            }
        }
    }
}
static void finish_frame(DSP *d, const Options *o, float signal[2][MAX_FRAME],
                         unsigned n, unsigned frame, float *output)
{
    float input_rms = 0;
    for (unsigned i = 0; i < n; ++i) input_rms += signal[0][i]*signal[0][i]/n;
    for (unsigned c = 0; c < o->channels; ++c)
        for (unsigned i = n; i < frame; ++i) signal[c][i] = 0;
    d->vad = 0;
    bool neural = o->nr && o->mode != HIRES;
    float target_wet = !neural ? 0 : o->mode == AUTO && d->scene == MUSIC_LIVE ? 0.15f :
        (o->mode == CONFERENCE || (o->mode == AUTO && d->scene == MULTI_VOICE)) ? 0.65f : 1;
    /* Explicit off is a true neural bypass, not a residual wet blend. */
    if (!neural) d->wet = 0;
    else d->wet += 0.1f*(target_wet-d->wet);
    if (o->rate == 48000) {
        for (unsigned c = 0; c < o->channels; ++c) {
            for (unsigned i = n; i < frame; ++i) signal[c][i] = 0;
            float delayed[MAX_FRAME];
            memcpy(delayed, d->dry[d->dry_slot][c], frame*sizeof(float));
            memcpy(d->dry[d->dry_slot][c], signal[c], frame*sizeof(float));
            for (unsigned i = 0; i < frame; ++i) signal[c][i] *= 32768;
            float vad = rnnoise_process_frame(d->rn[c], signal[c], signal[c]);
            d->vad = fmaxf(d->vad, clampf(vad, 0, 1));
            for (unsigned i = 0; i < frame; ++i)
                signal[c][i] = d->wet*signal[c][i]/32768+(1-d->wet)*delayed[i];
            if (o->nr && o->mode == AUTO && d->scene == OUTDOOR_WIND) {
                float wind_gain = 0.65f+0.35f*d->vad;
                for (unsigned i = 0; i < frame; ++i) signal[c][i] *= wind_gain;
            }
        }
        d->dry_slot = (d->dry_slot+1)%NR_DELAY_FRAMES;
    } else {
        for (unsigned c = 0; c < o->channels; ++c) {
            float reduced[480], delayed[MAX_FRAME];
            memcpy(delayed, d->dry[d->dry_slot][c], frame*sizeof(float));
            memcpy(d->dry[d->dry_slot][c], signal[c], frame*sizeof(float));
            for (unsigned i = 0; i < frame; ++i) {
                d->nr_history[c][d->nr_pos[c]] = signal[c][i];
                if (i % 2 == 0) {
                    float x = 0;
                    for (unsigned tap = 0; tap < NR_FIR_N; ++tap)
                        x += d->nr_fir[tap] *
                             d->nr_history[c][(d->nr_pos[c]+NR_FIR_N-tap)%NR_FIR_N];
                    reduced[i/2] = x*32768;
                }
                d->nr_pos[c] = (d->nr_pos[c]+1)%NR_FIR_N;
            }
            if (o->mode != HIRES) {
                float vad = rnnoise_process_frame(d->rn[c], reduced, reduced);
                d->vad = fmaxf(d->vad, clampf(vad, 0, 1));
            }
            /* Causal 2x linear interpolation, continuous across frame edges.
             * Explicit off/hires returns the untouched delayed 96k signal. */
            for (unsigned i = 0; i < frame/2; ++i) {
                float current = reduced[i]/32768;
                float even = 0.5f*(d->nr_previous[c]+current);
                signal[c][2*i] = neural ? d->wet*even+(1-d->wet)*delayed[2*i] : delayed[2*i];
                signal[c][2*i+1] = neural ? d->wet*current+(1-d->wet)*delayed[2*i+1] : delayed[2*i+1];
                d->nr_previous[c] = current;
            }
        }
        d->dry_slot = (d->dry_slot+1)%NR_DELAY_FRAMES;
    }
    if (n && (!o->nr || d->vad < 0.2f)) {
        float db = 10*log10f(fmaxf(input_rms, 1e-12f));
        d->noise_db = d->noise_db == -120 ? db : 0.95f*d->noise_db + 0.05f*db;
    }
    float old_gain = d->gain;
    if (o->mode == AUTO || o->mode == VOICE || o->mode == CONFERENCE) {
        double energy = 0;
        for (unsigned i = 0; i < frame; ++i) energy += signal[0][i]*signal[0][i]/frame;
        float target = clampf(0.15848932f/sqrtf((float)energy+1e-12f),
                              0.01f, 63.0957344f/d->preamp);
        /* VAD from the continuously warm neural state also gates bypass AGC.
         * Never raise silence or wind; slowly return to the fixed preamp. */
        if (d->vad >= 0.4f) d->speech_hold = 20;
        else if (d->speech_hold) --d->speech_hold;
        bool speech = d->speech_hold && input_rms > 1e-7f &&
            !(o->mode == AUTO && (d->scene == OUTDOOR_WIND || d->scene == MUSIC_LIVE));
        if (!speech && target > d->gain) target = d->gain;
        if (speech) d->gain += (target < d->gain ? 0.02f : 0.025f)*(target-d->gain);
        /* Hold the learned speech gain across pauses, but apply no extra gain to
         * settled silence. Smooth transitions avoid boosting the pause floor. */
        d->agc_gate += (speech ? 0.2f : 0.1f)*((speech ? 1 : 0)-d->agc_gate);
    }
    d->peak = 0;
    double output_energy = 0;
    for (unsigned i = 0; i < frame; ++i) for (unsigned c = 0; c < o->channels; ++c) {
        float gain = old_gain + (d->gain-old_gain)*(i+1)/frame;
        if (o->mode == AUTO || o->mode == VOICE || o->mode == CONFERENCE)
            gain = 1+(gain-1)*d->agc_gate;
        float x = limiter(signal[c][i]*gain);
        output[i*o->channels+c] = x;
        d->peak = fmaxf(d->peak, fabsf(x));
        output_energy += (double)x*x/(frame*o->channels);
    }
    d->db_fs = 10*log10f(fmaxf(output_energy, 1e-12f));
}
static int atomic_text(const char *path, const char *text)
{
    size_t len = strlen(path)+40;
    char *temp = malloc(len);
    if (!temp) return -1;
    snprintf(temp, len, "%s.tmp.%ld", path, (long)getpid());
    int fd = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) { perror("Status temporary file"); free(temp); return -1; }
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(temp); free(temp); return -1; }
    int result = fputs(text, f) == EOF ? -1 : 0;
    if (fflush(f) || fsync(fd)) result = -1;
    if (fclose(f)) result = -1;
    if (!result && rename(temp, path)) { perror("Atomic rename"); result = -1; }
    if (result) unlink(temp);
    free(temp); return result;
}
static int telemetry(const Options *o, const DSP *d, uint64_t samples)
{
    char json[1024];
    snprintf(json, sizeof json,
        "{\"scene\":\"%s\",\"doa_deg\":%.1f,\"doa_conf\":%.3f,\"db_fs\":%.1f,"
        "\"peak_pct\":%.2f,\"nr_on\":%s,\"paused\":%s,\"elapsed_ms\":%llu,\"mark_count\":%u,"
        "\"mode\":\"%s\",\"rate\":%u,\"bits\":24,\"channels\":%u,\"vad\":%.4f,"
        "\"noise_db\":%.1f,\"hires\":%s,\"geometry_calibrated\":%s,\"ac107_active\":%s,"
        "\"gain_db\":%.2f,\"wind_ratio\":%.3f,\"pitch\":%.3f,\"spectral_high_ratio\":%.3f,"
        "\"nr_wet\":%.3f,\"spatial_width\":%.3f,\"hpf_hz\":%.1f}\n",
        scene_names[d->scene], d->doa, d->confidence, d->db_fs, d->peak*100,
        o->nr ? "true" : "false", paused ? "true" : "false",
        (unsigned long long)(samples*1000/o->rate), d->marks,
        o->name, o->rate, o->channels, d->vad, d->noise_db,
        o->mode == HIRES ? "true" : "false", d->geometry_calibrated ? "true" : "false",
        d->top_active ? "true" : "false",
        20*log10f(d->preamp*d->gain), d->low_ratio, d->pitch, d->high_ratio,
        d->wet, d->wide, d->cutoff);
    FILE *f = o->stream_stdout ? stderr : stdout;
    if (fputs(json, f) == EOF || fflush(f)) return -1;
    return o->status ? atomic_text(o->status, json) : 0;
}
static int mark_append(const Options *o, DSP *d, uint64_t elapsed_ms)
{
    if (!o->out) {
        fprintf(stderr, "MARK ignored: no recording output sidecar\n"); return 0;
    }
    size_t path_len = strlen(o->out)+12;
    char *path = malloc(path_len);
    size_t old_len = strlen(d->mark_json);
    char *json = malloc(old_len+160);
    if (!path || !json) { free(path); free(json); return -1; }
    snprintf(path, path_len, "%s.marks.json", o->out);
    memcpy(json, d->mark_json, old_len-2); /* replace closing ] and newline */
    snprintf(json+old_len-2, 162, "%s{\"id\":%u,\"ms\":%llu,\"scene\":\"%s\",\"doa_deg\":%.1f}]\n",
             d->marks ? "," : "", d->marks+1,
             (unsigned long long)elapsed_ms, scene_names[d->scene], d->doa);
    int result = atomic_text(path, json);
    free(path);
    if (result) free(json);
    else { free(d->mark_json); d->mark_json = json; ++d->marks; }
    return result;
}
static int stream_open(snd_pcm_t **pcm, const Options *o)
{
    if (!o->stream_alsa) return 0;
    int err = snd_pcm_open(pcm, o->stream_alsa, SND_PCM_STREAM_PLAYBACK, 0);
    if (err >= 0)
        err = snd_pcm_set_params(*pcm, o->stream_bits == 24 ? SND_PCM_FORMAT_S24_3LE : SND_PCM_FORMAT_S16_LE,
                                SND_PCM_ACCESS_RW_INTERLEAVED, 1, o->stream_rate, 0, 10000);
    if (err < 0) { fprintf(stderr, "ALSA stream: %s\n", snd_strerror(err)); return -1; }
    return 0;
}
static int stream_write(snd_pcm_t *pcm, const Options *o, DSP *d,
                        const float *output, unsigned frames)
{
    if (!pcm && !o->stream_stdout) return 0;
    unsigned char bytes[MAX_FRAME*3];
    unsigned sample_bytes = o->stream_bits/8;
    unsigned count = 0;
    for (unsigned i = 0; i < frames; ++i) {
        float x = 0;
        for (unsigned c = 0; c < o->channels; ++c) x += output[i*o->channels+c]/o->channels;
        if (o->stream_rate == 16000) {
            d->fir_history[d->fir_pos] = x;
            d->fir_pos = (d->fir_pos+1)%FIR_N;
            if (++d->decimate_phase < 3) continue;
            d->decimate_phase = 0; x = 0;
            for (unsigned tap = 0; tap < FIR_N; ++tap)
                x += d->fir[tap]*d->fir_history[(d->fir_pos+FIR_N-1-tap)%FIR_N];
        }
        unsigned char *packed = bytes+count*sample_bytes;
        if (o->stream_bits == 24) {
            int32_t value = (int32_t)lrintf(clampf(x, -1, 0.99999988f)*8388608.0f);
            packed[0] = (uint32_t)value;
            packed[1] = (uint32_t)value >> 8;
            packed[2] = (uint32_t)value >> 16;
        } else {
            int16_t value = (int16_t)lrintf(clampf(x, -1, 0.99996948f)*32768);
            put16(packed, (uint16_t)value);
        }
        ++count;
    }
    if (o->stream_stdout && (fwrite(bytes, sample_bytes, count, stdout) != count || fflush(stdout))) {
        perror("PCM stdout"); return -1;
    }
    unsigned offset = 0;
    while (pcm && offset < count && !stopping) {
        snd_pcm_sframes_t got = snd_pcm_writei(pcm, bytes+offset*sample_bytes, count-offset);
        if (got == -EINTR) continue;
        if (got < 0) {
            fprintf(stderr, "ALSA stream discontinuity: %s\n", snd_strerror((int)got));
            if (snd_pcm_recover(pcm, (int)got, 1) < 0) return -1;
        } else if (!got) return -1;
        else offset += (unsigned)got;
    }
    return 0;
}
static int deliver(Writer *out, snd_pcm_t *pcm, const Options *o, DSP *d,
                   const float *output, unsigned count)
{
    if(out->f) {
        if(o->output_rate == 16000) {
            float reduced[MAX_FRAME*2];
            unsigned frames = 0;
            for(unsigned i = 0; i < count; i++) {
                for(unsigned c = 0; c < o->channels; c++)
                    d->file_fir_history[c][d->file_fir_pos] = output[i*o->channels+c];
                if(d->file_decimate_phase == 0) {
                    for(unsigned c = 0; c < o->channels; c++) {
                        float sample = 0;
                        for(unsigned tap = 0; tap < FIR_N; tap++)
                            sample += d->fir[tap]*d->file_fir_history[c][(d->file_fir_pos+FIR_N-tap)%FIR_N];
                        reduced[frames*o->channels+c] = sample;
                    }
                    frames++;
                }
                d->file_fir_pos = (d->file_fir_pos+1)%FIR_N;
                d->file_decimate_phase = (d->file_decimate_phase+1)%3;
            }
            if(writer_write(out, reduced, frames)) return -1;
        } else if(writer_write(out, output, count)) return -1;
    }
    return stream_write(pcm, o, d, output, count);
}
static uint64_t monotonic_ns(struct timespec time)
{
    return (uint64_t)time.tv_sec*1000000000ULL+(uint64_t)time.tv_nsec;
}
static void usage(FILE *f)
{
    fprintf(f, "sogou-audio-dsp [--mode auto|voice-nr|directional|conference|hires] [--output NEW.wav]\n"
        "  [--duration SEC] [--device hw:1,0] [--in 8ch.wav] [--raw-out NEW.wav]\n"
        "  [--status-file PATH] [--nr on|off] [--gain-db DB] [--raw-8ch NEW.wav]\n"
        "  [--stream-alsa PCM] [--stream-stdout] [--stream-rate 16000|48000] [--realtime]\n"
        "  [--stream-bits 16|24] (default 16; 24 is packed S24_3LE for USB UAC2)\n"
        "  [--rate 16000|48000|96000] (24-bit WAV; live recorder defaults 96k; files/bridge 48k)\n"
        "  96k NR: anti-alias 2x decimation -> 48k RNNoise -> 2x interpolation.\n"
        "  16k uses 48k neural DSP; 96k --nr off / hires preserves ultrasonic audio.\n"
        "SIGINT/SIGTERM: finalize; SIGUSR1/2: pause/resume; SIGHUP: MARK; SIGRTMIN+1: NR toggle.\n"
        "Telemetry: stdout, or stderr with --stream-stdout (stdout remains pure PCM).\n");
}
static unsigned output_count(unsigned pending[NR_DELAY_FRAMES], unsigned incoming)
{
    unsigned count = pending[0];
    for (unsigned i = 1; i < NR_DELAY_FRAMES; ++i) pending[i-1] = pending[i];
    pending[NR_DELAY_FRAMES-1] = incoming;
    return count;
}
static bool same_path(const char *a, const char *b)
{
    if (!a || !b) return false;
    if (!strcmp(a,b)) return true;
    struct stat x,y;
    return !stat(a,&x) && !stat(b,&y) && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}
static int options(int argc, char **argv, Options *o)
{
    *o = (Options){.device="hw:1,0", .name="auto", .nr=true, .gain_db=22,
                   .stream_rate=48000, .stream_bits=16};
    static const struct option opts[] = {
        {"mode",required_argument,0,'m'}, {"out",required_argument,0,'o'},
        {"duration",required_argument,0,'t'}, {"device",required_argument,0,'d'},
        {"in",required_argument,0,'i'}, {"raw-out",required_argument,0,'r'},
        {"status-file",required_argument,0,'s'}, {"no-nr",no_argument,0,'n'},
        {"output",required_argument,0,'o'}, {"input",required_argument,0,'i'},
        {"raw-8ch",required_argument,0,'r'}, {"nr",required_argument,0,'N'},
        {"gain-db",required_argument,0,'g'}, {"stream-alsa",required_argument,0,'a'},
        {"stream-rate",required_argument,0,'R'}, {"stream-stdout",no_argument,0,'S'},
        {"stream-bits",required_argument,0,'B'},
        {"rate",required_argument,0,'q'},
        {"realtime",no_argument,0,'T'},
        {"help",no_argument,0,'h'}, {0,0,0,0}
    };
    int c;
    while ((c = getopt_long(argc, argv, "", opts, NULL)) != -1) {
        switch (c) {
        case 'm': o->name=optarg; break;
        case 'q':
            if(!strcmp(optarg,"16000")) o->output_rate=16000;
            else if(!strcmp(optarg,"48000")) o->output_rate=48000;
            else if(!strcmp(optarg,"96000")) o->output_rate=96000;
            else return -1;
            break;
        case 'o': o->out=optarg; break;
        case 'd': o->device=optarg; break;
        case 'i': o->in=optarg; break;
        case 'r': o->raw=optarg; break;
        case 's': o->status=optarg; break;
        case 'n': o->nr=false; break;
        case 'N':
            if (!strcmp(optarg,"on")) o->nr=true;
            else if (!strcmp(optarg,"off")) o->nr=false;
            else return -1;
            break;
        case 'g': {
            char *end; errno=0; o->gain_db=strtod(optarg,&end);
            if (errno || end == optarg || *end || !isfinite(o->gain_db) ||
                o->gain_db < -24 || o->gain_db > 36) return -1;
            break;
        }
        case 'a': o->stream_alsa=optarg; break;
        case 'R':
            if (!strcmp(optarg,"16000")) o->stream_rate=16000;
            else if (!strcmp(optarg,"48000")) o->stream_rate=48000;
            else return -1;
            break;
        case 'S': o->stream_stdout=true; break;
        case 'B':
            if (!strcmp(optarg,"16")) o->stream_bits=16;
            else if (!strcmp(optarg,"24")) o->stream_bits=24;
            else return -1;
            break;
        case 'T': o->realtime=true; break;
        case 't': {
            char *end; errno=0; o->duration=strtod(optarg,&end);
            if (errno || end == optarg || *end || !isfinite(o->duration) || o->duration <= 0 ||
                o->duration > UINT32_MAX/96000.0) return -1;
            break;
        }
        case 'h': usage(stdout); exit(0);
        default: return -1;
        }
    }
    if ((!o->out && !o->stream_alsa && !o->stream_stdout) || optind != argc) return -1;
    if (!strcmp(o->name,"auto")) o->mode=AUTO;
    else if (!strcmp(o->name,"voice-nr")) o->mode=VOICE;
    else if (!strcmp(o->name,"directional")) o->mode=DIRECTIONAL;
    else if (!strcmp(o->name,"conference")) o->mode=CONFERENCE;
    else if (!strcmp(o->name,"hires")) o->mode=HIRES;
    else return -1;
    if(!o->output_rate) {
        /* Native 96k is the recorder default. Preserve the established 48k
         * file-fixture/stream-bridge contract unless --rate is explicit. */
        bool recorder = !o->in && !o->stream_alsa && !o->stream_stdout;
        o->output_rate = o->mode == HIRES || recorder ? 96000 : 48000;
    }
    o->rate = o->output_rate == 96000 ? 96000 : 48000;
    o->channels = o->mode == AUTO || o->mode == VOICE || o->mode == CONFERENCE ? 1 : 2;
    if (o->mode == HIRES) o->nr=false;
    if (o->rate == 96000 && (o->stream_alsa || o->stream_stdout)) {
        fprintf(stderr,"Stream bridge requires 48 kHz capture; hires records at 96 kHz\n"); return -1;
    }
    if (same_path(o->out,o->in) || same_path(o->raw,o->in) || same_path(o->raw,o->out) ||
        same_path(o->status,o->in) || same_path(o->status,o->out) || same_path(o->status,o->raw)) {
        fprintf(stderr,"Input, output, raw and status paths must be distinct\n"); return -1;
    }
    if (o->out) {
        size_t len = strlen(o->out)+12;
        char *path = malloc(len);
        if (!path) return -1;
        snprintf(path, len, "%s.marks.json", o->out);
        bool conflict = same_path(path, o->in) || same_path(path, o->raw) || same_path(path, o->status);
        free(path);
        if (conflict) { fprintf(stderr,"MARK sidecar path conflicts with audio/status\n"); return -1; }
    }
    return 0;
}
int main(int argc, char **argv)
{
    Options o;
    if (options(argc,argv,&o)) { usage(stderr); return 2; }
    struct sigaction sa = {.sa_handler=on_signal}; sigemptyset(&sa.sa_mask);
    sigaction(SIGINT,&sa,NULL); sigaction(SIGTERM,&sa,NULL);
    sigaction(SIGUSR1,&sa,NULL); sigaction(SIGUSR2,&sa,NULL);
    sigaction(SIGHUP,&sa,NULL); sigaction(SIGRTMIN+1,&sa,NULL);
    struct sigaction mode_sa = {.sa_sigaction=on_mode_signal, .sa_flags=SA_SIGINFO};
    sigemptyset(&mode_sa.sa_mask);
    sigaction(SIGRTMIN+2,&mode_sa,NULL);
    struct sigaction ignore = {.sa_handler=SIG_IGN}; sigemptyset(&ignore.sa_mask);
    sigaction(SIGPIPE,&ignore,NULL);
    Writer out={0}, raw={0}; Reader reader={0}; snd_pcm_t *pcm=NULL, *playback=NULL;
    DSP *d=calloc(1,sizeof *d);
    int result=1;
    uint64_t captured=0, written=0;
    struct timespec start, end, cpu_start, cpu_end;
    clock_gettime(CLOCK_MONOTONIC,&start); clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&cpu_start);
    if (!d || rnnoise_get_frame_size() != 480) {
        fprintf(stderr,"Allocation failed or incompatible RNNoise frame size\n"); goto done;
    }
    if (dsp_init(d,&o)) goto done;
    if (o.in) { if (reader_open(&reader,o.in,o.rate)) goto done; }
    else if (ac107_config(o.rate) || capture_open(&pcm,&o)) goto done;
    if ((o.out && writer_open(&out,o.out,o.output_rate,o.channels)) ||
        (o.raw && writer_open(&raw,o.raw,o.rate,8))) goto done;
    if (o.out) {
        size_t len = strlen(o.out)+12;
        char *path = malloc(len);
        d->mark_json = strdup("[]\n");
        if (!path || !d->mark_json) { free(path); goto done; }
        snprintf(path, len, "%s.marks.json", o.out);
        int fd = open(path, O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC, 0644);
        free(path);
        if (fd < 0) { perror("MARK sidecar create"); goto done; }
        bool failed = write(fd, "[]\n", 3) != 3;
        if (fsync(fd)) failed = true;
        if (close(fd)) failed = true;
        if (failed) goto done;
    }
    if (stream_open(&playback,&o)) goto done;
    if (telemetry(&o,d,0)) goto done;
    unsigned frame=o.rate/100, pending[NR_DELAY_FRAMES]={0}, filled=0;
    uint64_t limit = o.duration ? (uint64_t)llround(o.duration*o.rate) : UINT64_MAX;
    float input[MAX_FRAME][8], signal[2][MAX_FRAME], output[MAX_FRAME*2];
    int32_t capture[MAX_FRAME][8];
    bool was_paused=false;
    bool timeline_paused=false;
    struct timespec audio_start;
    clock_gettime(CLOCK_MONOTONIC,&audio_start);
    uint64_t paused_ns=0, pause_start_ns=0;
    unsigned ticks=0;
    result=0;
    while (!stopping && captured < limit) {
        sigset_t controls, previous;
        sigemptyset(&controls); sigaddset(&controls,SIGHUP); sigaddset(&controls,SIGRTMIN+1);
        sigaddset(&controls,SIGRTMIN+2);
        sigprocmask(SIG_BLOCK,&controls,&previous);
        bool toggle = toggle_nr, mark = mark_requested;
        int mode = mode_requested;
        struct timespec event_time = mark_time;
        toggle_nr=0; mark_requested=0; mode_requested=0;
        sigprocmask(SIG_SETMASK,&previous,NULL);
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC,&now);
        if (paused && !timeline_paused) {
            timeline_paused=true; pause_start_ns=monotonic_ns(now);
        } else if (!paused && timeline_paused) {
            timeline_paused=false; paused_ns+=monotonic_ns(now)-pause_start_ns;
        }
        if (toggle && o.mode != HIRES) o.nr = !o.nr;
        if(mode) {
            static const Mode modes[] = { AUTO, DIRECTIONAL, CONFERENCE, HIRES };
            static const char *const names[] = { "auto", "directional", "conference", "hires" };
            o.mode = modes[mode-1]; o.name = names[mode-1];
            /* File channel count/rate stay fixed until STOP; scene is live. */
            d->scene = o.mode == CONFERENCE ? MULTI_VOICE :
                       o.mode == HIRES ? MUSIC_LIVE : SINGLE_VOICE;
        }
        if (mark) {
            uint64_t ms=captured*1000/o.rate;
            if (!reader.f || o.realtime) {
                uint64_t event_ns=monotonic_ns(event_time);
                if (timeline_paused && event_ns > pause_start_ns) event_ns=pause_start_ns;
                uint64_t origin=monotonic_ns(audio_start)+paused_ns;
                ms=event_ns > origin ? (event_ns-origin)/1000000 : 0;
            }
            if (mark_append(&o,d,ms)) { result=1; break; }
        }
        if ((mark || toggle) && telemetry(&o,d,written)) { result=1; break; }
        if (paused) {
            if (!was_paused && pcm) snd_pcm_drop(pcm);
            was_paused=true;
            if (++ticks % 100 == 0 && telemetry(&o,d,written)) { result=1; break; }
            nap(); continue;
        }
        if (was_paused) {
            was_paused=false;
            if (pcm && snd_pcm_prepare(pcm) < 0) { result=1; break; }
            /* Preserve pending audio, discard steering history spanning the pause. */
            memset(d->ring,0,sizeof d->ring); memset(d->delays,0,sizeof d->delays);
            if (telemetry(&o,d,written)) { result=1; break; }
        }
        unsigned want=frame-filled;
        if (limit-captured < want) want=(unsigned)(limit-captured);
        int got;
        if (reader.f && o.realtime) {
            uint64_t ns=monotonic_ns(audio_start)+paused_ns+
                (captured+want)*1000000000ULL/o.rate;
            struct timespec deadline={(time_t)(ns/1000000000ULL),(long)(ns%1000000000ULL)};
            int sleep_result=clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&deadline,NULL);
            if (sleep_result == EINTR) continue;
            if (sleep_result) {
                fprintf(stderr,"Offline pacing: %s\n",strerror(sleep_result)); result=1; break;
            }
        }
        if (reader.f) got=reader_read(&reader,input+filled,want);
        else {
            snd_pcm_sframes_t n=snd_pcm_readi(pcm,capture,want);
            if (n == -EAGAIN) { nap(); continue; }
            if (n == -EINTR) continue;
            if (n < 0) {
                if (n == -EPIPE) fprintf(stderr,"ALSA overrun: recording has a discontinuity\n");
                int err=snd_pcm_recover(pcm,(int)n,1);
                if (err < 0) { fprintf(stderr,"ALSA read: %s\n",snd_strerror(err)); result=1; break; }
                memset(d->ring,0,sizeof d->ring); memset(d->delays,0,sizeof d->delays);
                continue;
            }
            got=(int)n;
            for (int i=0;i<got;++i) for (unsigned c=0;c<8;++c)
                input[filled+i][c]=(float)((double)capture[i][c]/2147483648.0);
        }
        if (got < 0) { result=1; break; }
        captured+=(unsigned)got; filled+=(unsigned)got;
        if (filled && (filled == frame || !got || captured == limit)) {
            if (raw.f && writer_write(&raw,&input[0][0],filled)) { result=1; break; }
            mix_frame(d,&o,input,filled,signal);
            finish_frame(d,&o,signal,filled,frame,output);
            /* Drop neural lookahead startup and retain frame lengths for tail flushing. */
            unsigned count=output_count(pending,filled);
            if (count && deliver(&out,playback,&o,d,output,count)) { result=1; break; }
            written+=count; filled=0;
            if (++ticks % 10 == 0 && telemetry(&o,d,written)) { result=1; break; }
        }
        if (!got) break;
    }
    /* A stop can interrupt a partial ALSA frame; never silently discard it. */
    if (!result && filled) {
        if (raw.f && writer_write(&raw,&input[0][0],filled)) result=1;
        mix_frame(d,&o,input,filled,signal); finish_frame(d,&o,signal,filled,frame,output);
        unsigned count=output_count(pending,filled);
        if (count && deliver(&out,playback,&o,d,output,count)) result=1;
        written+=count;
    }
    for (unsigned flush=0; !result && flush<NR_DELAY_FRAMES; ++flush) {
        memset(signal,0,sizeof signal);
        finish_frame(d,&o,signal,0,frame,output);
        unsigned count=output_count(pending,0);
        if (count && deliver(&out,playback,&o,d,output,count)) result=1;
        written+=count;
    }
    if (telemetry(&o,d,written)) result=1;
done:
    if (pcm) { snd_pcm_drop(pcm); snd_pcm_close(pcm); }
    if (playback) {
        if (!result && !stopping) {
            int err=snd_pcm_drain(playback);
            if (err < 0) { fprintf(stderr,"ALSA stream drain: %s\n",snd_strerror(err)); result=1; }
        } else snd_pcm_drop(playback);
        snd_pcm_close(playback);
    }
    if (reader.f) fclose(reader.f);
    if (writer_close(&out)) result=1;
    if (writer_close(&raw)) result=1;
    if (d) { for (unsigned c=0;c<2;++c) if (d->rn[c]) rnnoise_destroy(d->rn[c]);
        free(d->mark_json); free(d); }
    clock_gettime(CLOCK_MONOTONIC,&end); clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&cpu_end);
    double wall=end.tv_sec-start.tv_sec+(end.tv_nsec-start.tv_nsec)*1e-9;
    double cpu=cpu_end.tv_sec-cpu_start.tv_sec+(cpu_end.tv_nsec-cpu_start.tv_nsec)*1e-9;
    fprintf(stderr,"mode=%s frames=%llu audio_s=%.3f wall_s=%.3f cpu_s=%.3f cpu_realtime_pct=%.2f exit=%d\n",
            o.name,(unsigned long long)written,(double)written/o.rate,wall,cpu,
            written ? cpu*o.rate/written*100 : 0,result);
    return result;
}
