#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
export DSP_OUT=${DSP_OUT:-${BUILD:-/tmp/opencode/sogou-e1-build}/out}
export DSP_TARGET_FLAGS="-march=armv8-a+crc+crypto -mtune=cortex-a35 -O3 -flto -fno-math-errno"
if [[ ${SOGOU_USE_SYSTEM_TOOLS:-0} == 1 ]] || ! command -v nix-shell >/dev/null; then
    case "${1:-cross}" in
        cross|all) ;;
        *) echo "System-tool production build supports cross; host validation uses the local Nix path." >&2; exit 2 ;;
    esac
    PROJECT=$(cd .. && pwd)
    source "$PROJECT/sources.lock"
    RN_SOURCE=${RNNOISE_SOURCE:-${BUILD:-/tmp/opencode/sogou-e1-build}/rnnoise}
    RN_PREFIX=${BUILD:-/tmp/opencode/sogou-e1-build}/rnnoise-install
    [[ $(git -C "$RN_SOURCE" rev-parse HEAD) == "$RNNOISE_REV" ]] || {
        echo "RNNoise checkout must match sources.lock ($RNNOISE_REV)." >&2; exit 1;
    }
    # Match the compile fix already used by the local Nix rnnoise v0.2 package.
    git -C "$RN_SOURCE" fetch --depth=2 origin "$RNNOISE_FIX_REV"
    git -C "$RN_SOURCE" diff "$RNNOISE_FIX_REV^" "$RNNOISE_FIX_REV" > "$RN_SOURCE/sogou-compile-fix.patch"
    if ! git -C "$RN_SOURCE" apply --reverse --check "$RN_SOURCE/sogou-compile-fix.patch" 2>/dev/null; then
        git -C "$RN_SOURCE" apply --check "$RN_SOURCE/sogou-compile-fix.patch"
        git -C "$RN_SOURCE" apply "$RN_SOURCE/sogou-compile-fix.patch"
    fi
    model=$RN_SOURCE/$(basename "$RNNOISE_MODEL_URL")
    [[ -s $model ]] || curl --fail --location --retry 3 "$RNNOISE_MODEL_URL" -o "$model"
    printf '%s  %s\n' "$RNNOISE_MODEL_SHA256" "$model" | sha256sum -c -
    cc=${CC:-aarch64-linux-gnu-gcc}
    prefix=${CROSS_COMPILE:-aarch64-linux-gnu-}
    (
        cd "$RN_SOURCE"
        ./autogen.sh
        CC="$cc" AR="${prefix}ar" RANLIB="${prefix}ranlib" \
            CFLAGS="$DSP_TARGET_FLAGS" LDFLAGS="-flto" \
            ./configure --host=aarch64-linux-gnu --prefix="$RN_PREFIX" \
            --enable-shared --disable-static
        make -j"${JOBS:-4}"
        make install
    )
    mkdir -p "$DSP_OUT/lib"
    "$cc" -std=c11 $DSP_TARGET_FLAGS -Wall -Wextra -Wpedantic -Werror \
        -fPIE -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
        -I"$RN_PREFIX/include" sogou_audio_dsp.c -L"$RN_PREFIX/lib" \
        -lasound -lrnnoise -lm -pie -Wl,-z,relro,-z,now \
        -Wl,-rpath,/opt/sogou/lib,--dynamic-linker=/lib/ld-linux-aarch64.so.1 \
        -o "$DSP_OUT/sogou-audio-dsp"
    install -m 0644 "$(readlink -f "$RN_PREFIX/lib/librnnoise.so.0")" "$DSP_OUT/lib/librnnoise.so.0"
    patchelf --set-rpath /opt/sogou/lib "$DSP_OUT/lib/librnnoise.so.0"
    "${prefix}strip" --strip-unneeded "$DSP_OUT/lib/librnnoise.so.0" "$DSP_OUT/sogou-audio-dsp"
    printf 'Built: %s (RNNoise %s + %s)\n' "$DSP_OUT/sogou-audio-dsp" "$RNNOISE_REV" "$RNNOISE_FIX_REV"
    exit 0
fi
# Rebuild RNNoise itself for Cortex-A35 rather than copying the generic cached ELF.
RN_CROSS=$(nix-build --no-out-link -E '
  let pkgs = import <nixpkgs> {}; in
  pkgs.pkgsCross.aarch64-multiplatform.rnnoise.overrideAttrs (old: {
    NIX_CFLAGS_COMPILE = (old.NIX_CFLAGS_COMPILE or "") +
      " -march=armv8-a+crc+crypto -mtune=cortex-a35 -O3 -flto -fno-math-errno";
    NIX_LDFLAGS = (old.NIX_LDFLAGS or "") + " -flto";
  })')
RN_HOST=$(nix-build '<nixpkgs>' -A rnnoise --no-out-link)
ALSA_CROSS=$(nix-build '<nixpkgs>' -A pkgsCross.aarch64-multiplatform.alsa-lib.dev --no-out-link)
ALSA_CROSS_LIB=$(sed -n 's/^libdir=//p' "$ALSA_CROSS/lib/pkgconfig/alsa.pc")
export RN_CROSS RN_HOST ALSA_CROSS ALSA_CROSS_LIB
mkdir -p -- "$DSP_OUT/lib"

cross() {
    nix-shell -p pkgsCross.aarch64-multiplatform.stdenv.cc patchelf --run '
        set -eu
        export NIX_DONT_SET_RPATH=1 NIX_LDFLAGS= NIX_LDFLAGS_FOR_TARGET=
        aarch64-unknown-linux-gnu-gcc -std=c11 $DSP_TARGET_FLAGS -Wall -Wextra -Wpedantic -Werror \
          -fPIE -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
          -isystem "$RN_CROSS/include" -isystem "$ALSA_CROSS/include" sogou_audio_dsp.c \
          -L"$ALSA_CROSS_LIB" -L"$RN_CROSS/lib" -lasound -lrnnoise -lm \
          -pie -Wl,-z,relro,-z,now -Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1 \
          -o "$DSP_OUT/sogou-audio-dsp"
        cp -- "$RN_CROSS/lib/librnnoise.so.0.4.1" "$DSP_OUT/lib/librnnoise.so.0"
        chmod u+w "$DSP_OUT/lib/librnnoise.so.0"
        patchelf --remove-rpath "$DSP_OUT/sogou-audio-dsp"
        patchelf --set-rpath /opt/sogou/lib "$DSP_OUT/sogou-audio-dsp"
        patchelf --set-rpath /opt/sogou/lib "$DSP_OUT/lib/librnnoise.so.0"
        aarch64-unknown-linux-gnu-strip --strip-unneeded "$DSP_OUT/lib/librnnoise.so.0"
        aarch64-unknown-linux-gnu-strip --strip-unneeded "$DSP_OUT/sogou-audio-dsp"
        test "$(patchelf --print-rpath "$DSP_OUT/sogou-audio-dsp")" = /opt/sogou/lib
        test "$(patchelf --print-rpath "$DSP_OUT/lib/librnnoise.so.0")" = /opt/sogou/lib
        test "$(patchelf --print-interpreter "$DSP_OUT/sogou-audio-dsp")" = /lib/ld-linux-aarch64.so.1
        for f in "$DSP_OUT/sogou-audio-dsp" "$DSP_OUT/lib/librnnoise.so.0"; do
          aarch64-unknown-linux-gnu-readelf -h "$f" | grep -E "Machine: +AArch64$"
          aarch64-unknown-linux-gnu-readelf -d "$f" | grep -E "NEEDED|RPATH|RUNPATH"
          if aarch64-unknown-linux-gnu-readelf -d "$f" | grep -E "RPATH|RUNPATH" | grep -q /nix/store; then exit 1; fi
          maximum="$(aarch64-unknown-linux-gnu-readelf --version-info "$f" |
            sed -n "s/.*Name: \\(GLIBC_[0-9.]*\\).*/\\1/p" | sort -V | tail -1)"
          echo "ABI: $f maximum=$maximum"
          test "$(printf "%s\n" "$maximum" GLIBC_2.38 | sort -V | tail -1)" = GLIBC_2.38 ||
            { echo "ERROR: $f needs $maximum (maximum allowed GLIBC_2.38)" >&2; exit 1; }
        done
    '
}
host() {
    nix-shell -p stdenv.cc alsa-lib --run '
        set -eu
        cc -std=c11 -O3 -Wall -Wextra -Wpedantic -Werror \
          -fPIE -fstack-protector-strong -D_FORTIFY_SOURCE=2 \
          -isystem "$RN_HOST/include" sogou_audio_dsp.c -L"$RN_HOST/lib" \
          -Wl,-rpath,"$RN_HOST/lib" -lasound -lrnnoise -lm -pie \
          -Wl,-z,relro,-z,now -o ./sogou-audio-dsp-host
        cc -std=c11 -O3 -Wall -Wextra -Wpedantic -Werror \
          -isystem "$RN_HOST/include" test_latency.c -L"$RN_HOST/lib" \
          -Wl,-rpath,"$RN_HOST/lib" -lasound -lrnnoise -lm -o ./test-latency-host
    '
}
doa_tests() {
    cat > "$DSP_OUT/test-doa.c" <<'C'
#define main production_main
#include "sogou_audio_dsp.c"
#undef main

static void fixture(DSP *d, double degrees, bool silence)
{
    double angle = degrees*PI/180;
    d->samples = FFT_N;
    d->top_active = true;
    for (unsigned c = 0; c < 8; ++c) {
        double delay = -(d->geometry[c].x*sin(angle)+d->geometry[c].y*cos(angle))*48000/343;
        d->rms[c] = silence ? 0 : 0.001;
        for (unsigned i = 0; i < FFT_N; ++i) {
            double value = 0;
            if (!silence) for (unsigned k = 0; k < 31; ++k)
                value += 0.003*sin(2*PI*(180+101*k)*(i-delay)/48000 + k*k*0.731);
            d->ring[i][c] = value;
        }
    }
}
int main(void)
{
    unsigned checks = 0;
    for (unsigned cardinal = 0; cardinal < 4; ++cardinal) {
        DSP d = {0};
        memcpy(d.geometry, default_geometry, sizeof d.geometry);
        d.vad = 0.9f; d.db_fs = -20; d.doa = 359;
        fixture(&d, cardinal*90, false);
        for (unsigned i = 0; i < 50; ++i) estimate(&d);
        double error = fabs(remainder(d.doa-cardinal*90, 360));
        printf("DOA: target=%u measured=%.4f error=%.4f confidence=%.4f\n",
               cardinal*90, d.doa, error, d.confidence);
        if (error > 15 || d.confidence <= 0.22f) return 1;
        ++checks;
        float held = d.doa, before = d.confidence;
        fixture(&d, 0, true);
        d.vad = 0; d.db_fs = -120;
        double jitter = 0;
        for (unsigned i = 0; i < 50; ++i) {
            estimate(&d);
            jitter = fmax(jitter, fabs(remainder(d.doa-held, 360)));
        }
        printf("SILENCE: target=%u decisions=50 jitter=%.6f confidence=%.6f -> %.6f\n",
               cardinal*90, jitter, before, d.confidence);
        if (jitter != 0 || d.confidence >= before || d.confidence <= 0) return 1;
        ++checks;
        /* Coherent sound below either speech/level threshold must also hold. */
        fixture(&d, (cardinal*90+90)%360, false);
        d.vad = 0.35f; d.db_fs = -20;
        estimate(&d);
        if (d.doa != held) return 1;
        d.vad = 0.9f; d.db_fs = -45;
        estimate(&d);
        if (d.doa != held) return 1;
        ++checks;
    }
    DSP calibrated = {0};
    if (geometry_load(&calibrated, "../../system/rootfs/overlay/etc/sogou/mic_geometry.json.example") ||
        !calibrated.geometry_calibrated) return 1;
    ++checks;
    printf("DOA UNIT TESTS: %u passed, 0 failed (4 cardinal, 4 silence, 4 gates, 1 calibration)\n", checks);
    Options o;
    char *args16[] = { "dsp", "--mode", "auto", "--rate", "16000", "--out", "new.wav", NULL };
    optind = 0;
    if(options(7, args16, &o) || o.rate != 48000 || o.output_rate != 16000 || !o.nr) return 1;
    DSP resampler = {0};
    if(dsp_init(&resampler, &o)) return 1;
    Writer wav = { .f=tmpfile(), .channels=o.channels, .rate=o.output_rate };
    if(!wav.f || wav_header(&wav)) return 1;
    float audio[480] = {0};
    if(deliver(&wav, NULL, &o, &resampler, audio, 480) || wav.bytes != 160*3) return 1;
    if(writer_close(&wav)) return 1;
    for(unsigned c=0; c<2; c++) if(resampler.rn[c]) rnnoise_destroy(resampler.rn[c]);
    char *args96[] = { "dsp", "--mode", "auto", "--rate", "96000", "--out", "new.wav", NULL };
    optind = 0;
    if(options(7, args96, &o) || o.rate != 96000 || o.output_rate != 96000 || o.nr) return 1;
    siginfo_t info = { .si_code=SI_QUEUE };
    info.si_value.sival_int = 1;
    on_mode_signal(SIGRTMIN+2, &info, NULL);
    if(mode_requested != 2) return 1;
    mode_requested = 0;
    printf("RECORDER DSP PASS: 16k WAV decimates 48k neural DSP to 160 frames/10ms; native96 bypasses RNNoise; live scene signal validated\n");
    return 0;
}
C
    nix-shell -p stdenv.cc alsa-lib --run '
        set -eu
        cc -std=c11 -O3 -Wall -Wextra -Wpedantic -Werror \
          -I. -isystem "$RN_HOST/include" "$DSP_OUT/test-doa.c" \
          -L"$RN_HOST/lib" -Wl,-rpath,"$RN_HOST/lib" \
          -lasound -lrnnoise -lm -o "$DSP_OUT/test-doa-host"
        "$DSP_OUT/test-doa-host"
    '
}
legacy_verify() {
    nix-shell -p python3Packages.numpy python3Packages.scipy --run 'python3 -' <<'PY'
import json
import os
import subprocess
import tempfile
import wave
from pathlib import Path

import numpy as np
from scipy.signal import butter, correlate, resample_poly, sosfilt

BINARY = Path.cwd() / "sogou-audio-dsp-host"
RATE = 48000
RNG = np.random.default_rng(3308)


def write_wav(path: Path, audio: np.ndarray, rate: int) -> None:
    """Write a packed signed 24-bit PCM fixture."""
    pcm = np.rint(np.clip(audio, -1, 1 - 2**-23) * 2**23).astype(np.int32).reshape(-1)
    packed = np.empty((len(pcm), 3), dtype=np.uint8)
    for byte in range(3):
        packed[:, byte] = (pcm >> (8 * byte)) & 255
    with wave.open(str(path), "wb") as stream:
        stream.setparams((audio.shape[1], 3, rate, 0, "NONE", "not compressed"))
        stream.writeframes(packed.tobytes())


def read_wav(path: Path, channels: int, rate: int, frames: int) -> np.ndarray:
    """Check the exact digital format and decode signed packed PCM."""
    with wave.open(str(path), "rb") as stream:
        assert stream.getparams()[:4] == (channels, 3, rate, frames), stream.getparams()
        packed = np.frombuffer(stream.readframes(frames), dtype=np.uint8).reshape(-1, 3)
    values = packed[:, 0].astype(np.int32) | packed[:, 1].astype(np.int32) << 8 | packed[:, 2].astype(np.int32) << 16
    values = (values ^ 0x800000) - 0x800000
    return values.reshape(-1, channels) / 2**23


def run(mode: str, source: Path, output: Path, status: Path, *extra: str) -> None:
    """Run the actual host engine and report the exact command and CPU metrics."""
    command = [str(BINARY), "--mode", mode, "--in", str(source), "--out", str(output),
               "--status-file", str(status), "--gain-db", "0", *extra]
    print("COMMAND:", " ".join(command), flush=True)
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    print(result.stderr, end="", flush=True)
    print("EXIT:", result.returncode, flush=True)
    assert result.returncode == 0


def reference_snr(audio: np.ndarray, clean: np.ndarray, segments: list[tuple[int, int]]) -> float:
    """Gain-compensated reference SNR over voiced bursts, including distortion as error."""
    signal_power = error_power = 0.0
    for begin, end in segments:
        reference = clean[begin:end]
        observed = audio[begin:end]
        gain = np.dot(reference, observed) / np.dot(reference, reference)
        target = gain * reference
        signal_power += np.dot(target, target)
        error = observed - target
        error_power += np.dot(error, error)
    return float(10 * np.log10(signal_power / error_power))


# Fixtures live only in the owned dsp directory; TemporaryDirectory removes its
# own freshly-created, bounded target set after all checks (including failures).
with tempfile.TemporaryDirectory(prefix=".verify-", dir=Path.cwd()) as temporary:
    work = Path(temporary)
    length = RATE * 12
    time = np.arange(length) / RATE
    phase = 2 * np.pi * (302 * time + 0.7 * np.sin(2 * np.pi * 1.3 * time))
    speech = np.zeros(length)
    for harmonic in range(1, 9):
        frequency = harmonic * 302
        formant = (np.exp(-((frequency - 650) / 220)**2)
                   + 0.6 * np.exp(-((frequency - 1450) / 320)**2)
                   + 0.35 * np.exp(-((frequency - 2350) / 350)**2))
        speech += (0.1 + formant) * np.sin(harmonic * phase) / harmonic
    envelope = np.zeros(length)
    segments = []
    for burst in range(10):
        begin = int((2 + burst * 0.9) * RATE)
        end = begin + int(0.62 * RATE)
        envelope[begin:end] = np.sin(np.linspace(0, np.pi, end - begin))**0.4
        segments.append((begin + int(0.04 * RATE), end - int(0.04 * RATE)))
    speech *= envelope
    active = envelope > 0.3
    real_fixture = os.environ.get("DSP_REAL_SPEECH")
    if real_fixture:
        with wave.open(real_fixture, "rb") as stream:
            assert stream.getnchannels() == 1 and stream.getsampwidth() == 2
            original_rate = stream.getframerate()
            original = np.frombuffer(stream.readframes(stream.getnframes()), dtype="<i2") / 32768
        spoken = resample_poly(original, RATE, original_rate)
        speech = np.pad(spoken, (2 * RATE, 2 * RATE))
        length = len(speech)
        block = 960
        power = np.array([np.mean(speech[i:i + block]**2) for i in range(0, length, block)])
        frame_active = power > max(np.max(power) * 0.001, 1e-10)
        active = np.repeat(frame_active, block)[:length]
        # Evaluate speech in fixed 200 ms blocks. A global SI-SDR is also reported
        # below, so local gain compensation cannot conceal AGC envelope changes.
        segments = [(i, min(i + RATE // 5, length)) for i in range(0, length, RATE // 5)
                    if np.mean(active[i:i + RATE // 5]) > 0.8]
        print(f"REAL FIXTURE: {real_fixture}, {original_rate} Hz -> {RATE} Hz polyphase; "
              f"speech={len(spoken) / RATE:.3f}s with 2s leading/trailing noise-only pauses", flush=True)
    speech *= 0.025 / np.sqrt(np.mean(speech[active]**2))
    delays = [0, 2, 3, 2, 0, -1, 0, 2]
    gains = [1, 1, 1, 1, 1, 1, 8, 8]
    audio = np.zeros((length, 8))
    for channel, (delay, gain) in enumerate(zip(delays, gains, strict=True)):
        white = RNG.normal(size=length)
        spectrum = np.fft.rfft(RNG.normal(size=length))
        frequency = np.maximum(np.fft.rfftfreq(length, 1 / RATE), 40)
        pink = np.fft.irfft(spectrum / np.sqrt(frequency), n=length)
        pink /= np.std(pink)
        noise = 0.75 * white + 0.65 * pink
        noise *= np.sqrt(np.mean(speech[active]**2) / 10**0.3) / np.std(noise[active])
        audio[:, channel] = gain * (np.roll(speech, delay) + noise)
    if real_fixture and np.max(np.abs(audio)) >= 0.95:
        scale = 0.95 / np.max(np.abs(audio))
        audio *= scale
        speech *= scale
    assert np.max(np.abs(audio)) < 1
    source, output, status = work / "input48.wav", work / "voice.wav", work / "status.json"
    write_wav(source, audio, RATE)
    run("voice-nr", source, output, status, "--raw-out", str(work / "raw.wav"))
    processed = read_wav(output, 1, RATE, length)[:, 0]
    read_wav(work / "raw.wav", 8, RATE, length)
    report = json.loads(status.read_text())
    assert report["mode"] == "voice-nr" and report["rate"] == RATE and report["bits"] == 24
    assert report["channels"] == 1 and report["elapsed_ms"] == length * 1000 // RATE and not report["hires"]
    assert 0 <= report["vad"] <= 1 and 0 <= report["doa_deg"] < 360
    assert np.max(np.abs(processed)) <= 10**(-0.5 / 20) + 2**-23
    # Measure cross-correlation lag, including the beamformer and neural delay.
    correlation = correlate(processed, speech, mode="full", method="fft")
    center = len(speech) - 1
    max_lag = 2 * 480
    lag = int(np.argmax(correlation[center - max_lag:center + max_lag + 1])) - max_lag
    aligned = np.roll(processed, -lag)
    input_snr = reference_snr(audio[:, 0], speech, segments)
    output_snr = reference_snr(aligned, speech, segments)
    improvement = output_snr - input_snr
    print(f"SNR: input={input_snr:.3f} dB output={output_snr:.3f} dB improvement={improvement:.3f} dB",
          flush=True)
    actual_input_snr = 10 * np.log10(np.mean(speech[active]**2)
                                    / np.mean((audio[active, 0] - speech[active])**2))
    print(f"FIXTURE CLEAN/NOISE ACTIVE SNR: {actual_input_snr:.3f} dB", flush=True)
    all_active = [(0, length)]
    input_si = reference_snr(audio[:, 0], speech, all_active)
    output_si = reference_snr(aligned, speech, all_active)
    filtered_reference = sosfilt(butter(2, 80, btype="highpass", fs=RATE, output="sos"), speech)
    filtered_correlation = correlate(processed, filtered_reference, mode="full", method="fft")
    filtered_lag = int(np.argmax(filtered_correlation[center - max_lag:center + max_lag + 1])) - max_lag
    filtered_aligned = np.roll(processed, -filtered_lag)
    input_filtered_si = reference_snr(audio[:, 0], filtered_reference, all_active)
    output_filtered_si = reference_snr(filtered_aligned, filtered_reference, all_active)
    # Exclude filter/GRU speech tails by measuring only deep inside the explicitly
    # padded pauses. Report unnormalized floor AND gain-normalized suppression.
    quiet = np.zeros(length, dtype=bool)
    quiet[RATE // 2:RATE + RATE // 2] = True
    if real_fixture:
        quiet[-RATE - RATE // 2:-RATE // 2] = True
    else:
        quiet[-int(0.8 * RATE):-RATE // 2] = True
    before_noise = np.mean(audio[quiet, 0]**2)
    after_noise = np.mean(aligned[quiet]**2)
    speech_gain = np.dot(speech, aligned) / np.dot(speech, speech)
    floor_reduction = 10 * np.log10(before_noise / max(after_noise, 1e-20))
    gain_adjusted_floor = floor_reduction + 20 * np.log10(abs(speech_gain))
    input_pause_snr = 10 * np.log10(np.mean(audio[active, 0]**2) / before_noise)
    output_pause_snr = 10 * np.log10(np.mean(aligned[active]**2) / max(after_noise, 1e-20))
    print(f"ALIGNMENT: cross-correlation lag={lag} samples; HPF-reference lag={filtered_lag} samples",
          flush=True)
    print(f"GLOBAL SI-SDR: input={input_si:.3f} dB output={output_si:.3f} dB "
          f"improvement={output_si - input_si:.3f} dB; HPF-reference input={input_filtered_si:.3f} dB "
          f"output={output_filtered_si:.3f} dB improvement={output_filtered_si - input_filtered_si:.3f} dB",
          flush=True)
    print(f"NOISE FLOOR: reduction={floor_reduction:.3f} dB, speech-gain-normalized={gain_adjusted_floor:.3f} dB; "
          f"speech_gain={speech_gain:.4f}; speech-active/noise-pause SNR "
          f"{input_pause_snr:.3f} -> {output_pause_snr:.3f} dB "
          f"(improvement={output_pause_snr - input_pause_snr:.3f} dB)", flush=True)
    print("STATUS:", json.dumps(report, sort_keys=True), flush=True)
    if improvement < 10:
        run("voice-nr", source, work / "no-nr.wav", work / "no-nr-status.json", "--no-nr")
        bypass = read_wav(work / "no-nr.wav", 1, RATE, length)[:, 0]
        bypass_corr = correlate(bypass, filtered_reference, mode="full", method="fft")
        bypass_lag = int(np.argmax(bypass_corr[center - max_lag:center + max_lag + 1])) - max_lag
        bypass = np.roll(bypass, -bypass_lag)
        print(f"DIAGNOSTIC no-nr HPF-reference SNR={reference_snr(bypass, filtered_reference, segments):.3f} dB "
              f"at lag={bypass_lag} samples", flush=True)
        candidates = []
        for lag in range(-32, 33):
            shifted = np.roll(aligned, -lag)
            candidates.append(reference_snr(shifted, speech, segments))
        best_lag = int(np.argmax(candidates)) - 32
        print(f"DIAGNOSTIC best extra latency={best_lag} samples SNR={max(candidates):.3f} dB", flush=True)

    hires_rate = 96000
    hires_length = hires_rate * 2 + 137  # includes a final partial processing frame
    hires_time = np.arange(hires_length) / hires_rate
    hires = np.zeros((hires_length, 8))
    hires[:, 6] = 0.1 * np.sin(2 * np.pi * 1000 * hires_time) + 0.05 * np.sin(2 * np.pi * 30000 * hires_time)
    hires[:, 7] = 0.08 * np.sin(2 * np.pi * 1700 * hires_time) + 0.04 * np.sin(2 * np.pi * 27000 * hires_time)
    write_wav(work / "input96.wav", hires, hires_rate)
    run("hires", work / "input96.wav", work / "hires.wav", work / "hires-status.json")
    high = read_wav(work / "hires.wav", 2, hires_rate, hires_length)
    hires_report = json.loads((work / "hires-status.json").read_text())
    assert hires_report["hires"] and hires_report["rate"] == 96000 and hires_report["vad"] == 0
    # Measure above-20-kHz retention over exactly one second after filter settling.
    amplitudes = []
    for channel, frequency in [(0, 30000), (1, 27000)]:
        window = high[hires_rate:2 * hires_rate, channel]
        amplitude = 2 * abs(np.dot(window, np.exp(-2j * np.pi * frequency * np.arange(hires_rate) / hires_rate))) / hires_rate
        amplitudes.append(float(amplitude))
    assert abs(amplitudes[0] - 0.05) < 0.0001 and abs(amplitudes[1] - 0.04) < 0.0001
    print("HIRES: 96000 Hz / 24-bit / stereo, exact partial-frame length; 30/27 kHz amplitudes:", amplitudes,
          flush=True)
    if not real_fixture:
        si_improvement = output_si - input_si
        assert si_improvement >= 10, f"Global lag-aligned SI-SDR acceptance failed: {si_improvement:.3f} dB < 10 dB"
    print("REAL-SPEECH MEASUREMENTS AND FORMAT CHECKS COMPLETE" if real_fixture
          else "ALL ASSIGNED SYNTHETIC CHECKS PASSED", flush=True)
PY
}
verify() {
    nix-shell -p python3Packages.numpy python3Packages.scipy --run 'python3 ./verify_production.py'
}
case "${1:-all}" in
    all) cross; host; doa_tests ;;
    cross) cross ;;
    host) host ;;
    test-doa) doa_tests ;;
    verify) verify ;;
    verify-speech) verify ;;
    *) echo "Usage: $0 [all|cross|host|test-doa|verify|verify-speech]" >&2; exit 2 ;;
esac
