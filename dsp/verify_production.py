# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy", "scipy"]
# ///
"""Focused production DSP bench; fixtures remain in the DSP write scope."""

import json
import signal
import subprocess
import tempfile
import time
import wave
from collections import Counter
from pathlib import Path

import numpy as np
from scipy.signal import butter, correlate, resample_poly, sosfilt

ROOT = Path(__file__).resolve().parent
BINARY = ROOT / "sogou-audio-dsp-host"
RATE = 48000
RNG = np.random.default_rng(3308)
REPORT: dict[str, object] = {}
FAILURES: list[str] = []


def check(condition: bool, message: str) -> None:
    """Collect acceptance failures while retaining all assigned metrics."""
    if not condition:
        FAILURES.append(message)
        print("FAIL:", message, flush=True)


def write_wav(path: Path, audio: np.ndarray) -> None:
    """Write exact packed 24-bit multichannel PCM."""
    values = np.rint(np.clip(audio, -1, 1 - 2**-23) * 2**23).astype(np.int32).reshape(-1)
    packed = np.column_stack([(values >> (8 * i)) & 255 for i in range(3)]).astype(np.uint8)
    with wave.open(str(path), "wb") as stream:
        stream.setparams((audio.shape[1], 3, RATE, 0, "NONE", "not compressed"))
        stream.writeframes(packed.tobytes())


def read_wav(path: Path) -> np.ndarray:
    """Decode the produced lossless WAV and verify sample format."""
    with wave.open(str(path), "rb") as stream:
        check(stream.getsampwidth() == 3 and stream.getframerate() == RATE, f"format: {path}")
        channels = stream.getnchannels()
        packed = np.frombuffer(stream.readframes(stream.getnframes()), np.uint8).reshape(-1, 3)
    values = packed[:, 0].astype(np.int32) | packed[:, 1].astype(np.int32) << 8 | packed[:, 2].astype(np.int32) << 16
    return ((values ^ 0x800000) - 0x800000).reshape(-1, channels) / 2**23


def telemetry(data: bytes) -> list[dict[str, object]]:
    """Extract single-line telemetry separately from diagnostic stderr."""
    return [json.loads(line) for line in data.decode().splitlines() if line.startswith("{")]


def run(source: Path, output: Path | None, *extra: str) -> tuple[bytes, list[dict[str, object]]]:
    """Run the actual engine and record its command, status and telemetry."""
    command = [str(BINARY), "--in", str(source)]
    if output:
        command += ["--output", str(output)]
    command += list(extra)
    print("COMMAND:", " ".join(command), flush=True)
    result = subprocess.run(command, capture_output=True, check=False)
    print("EXIT:", result.returncode, flush=True)
    diagnostics = result.stderr.decode()
    print("\n".join(line for line in diagnostics.splitlines() if not line.startswith("{")), flush=True)
    check(result.returncode == 0, f"engine exit {result.returncode}: {command}")
    records = telemetry(result.stderr if "--stream-stdout" in extra else result.stdout)
    check(bool(records), "telemetry missing")
    return result.stdout, records


def db(audio: np.ndarray) -> float:
    """Return RMS dBFS without removing DC or normalizing gain."""
    return float(10 * np.log10(max(np.mean(audio**2), 1e-24)))


def si_sdr(observed: np.ndarray, reference: np.ndarray) -> float:
    """Measure global scale-invariant SDR, counting AGC envelope distortion."""
    gain = np.dot(observed, reference) / max(np.dot(reference, reference), 1e-24)
    target = gain * reference
    return float(10 * np.log10(max(np.dot(target, target), 1e-24) /
                              max(np.dot(observed - target, observed - target), 1e-24)))


def align(observed: np.ndarray, reference: np.ndarray) -> tuple[np.ndarray, int]:
    """Find only a bounded physical latency, not arbitrary time warping."""
    corr = correlate(observed, reference, mode="full", method="fft")
    center = len(reference) - 1
    lag = int(np.argmax(corr[center - 1440:center + 1441])) - 1440
    return np.roll(observed, -lag), lag


def speech_fixture(seconds: int = 12) -> tuple[np.ndarray, np.ndarray]:
    """Create harmonic voiced bursts with leading/trailing silence."""
    t = np.arange(RATE * seconds) / RATE
    phase = 2 * np.pi * (302 * t + 0.7 * np.sin(2 * np.pi * 1.3 * t))
    speech = np.zeros(len(t))
    for harmonic in range(1, 9):
        f = harmonic * 302
        formant = (np.exp(-((f - 650) / 220)**2) + 0.6 * np.exp(-((f - 1450) / 320)**2)
                   + 0.35 * np.exp(-((f - 2350) / 350)**2))
        speech += (0.1 + formant) * np.sin(harmonic * phase) / harmonic
    envelope = np.zeros(len(t))
    for burst in range(10):
        begin = int((2 + burst * 0.9) * RATE)
        end = min(begin + int(0.62 * RATE), len(t))
        envelope[begin:end] = np.sin(np.linspace(0, np.pi, end - begin))**0.4
    speech *= envelope
    active = envelope > 0.3
    speech *= 10**(-50 / 20) / np.sqrt(np.mean(speech[active]**2))
    return speech, active


def load_speech(path: Path) -> np.ndarray:
    """Read real Chinese speech PCM, downmix and resample for this bench."""
    with wave.open(str(path), "rb") as stream:
        width, rate, channels = stream.getsampwidth(), stream.getframerate(), stream.getnchannels()
        data = stream.readframes(stream.getnframes())
    if width == 2:
        audio = np.frombuffer(data, "<i2").astype(float) / 32768
    elif width == 3:
        packed = np.frombuffer(data, np.uint8).reshape(-1, 3)
        values = packed[:, 0].astype(np.int32) | packed[:, 1].astype(np.int32) << 8 | packed[:, 2].astype(np.int32) << 16
        audio = ((values ^ 0x800000) - 0x800000) / 2**23
    else:
        raise ValueError(f"Unsupported real fixture width {width}: {path}")
    return resample_poly(audio.reshape(-1, channels).mean(axis=1), RATE, rate)


def nr_bench(work: Path, speech: np.ndarray, active: np.ndarray, name: str) -> None:
    """Measure NR on/off SI-SDR, silence suppression and preamp/AGC level."""
    audio = np.zeros((len(speech), 8))
    delays = [0, 2, 3, 2, 0, -1, 0, 2]
    for channel, delay in enumerate(delays):
        noise = RNG.normal(size=len(speech))
        noise *= np.sqrt(np.mean(speech[active]**2) / 10**0.3)
        audio[:, channel] = np.roll(speech, delay) + noise
    source = work / f"{name}-8ch.wav"
    write_wav(source, audio)
    metrics: dict[str, object] = {"input_rms_dbfs": db(speech[active])}
    clean = sosfilt(butter(2, 80, btype="highpass", fs=RATE, output="sos"), speech)
    quiet = np.zeros(len(speech), dtype=bool)
    quiet[RATE // 2:RATE * 3 // 2] = True
    quiet[-int(0.8 * RATE):-RATE // 2] = True
    results = {}
    for nr in ("off", "on"):
        output = work / f"{name}-{nr}.wav"
        extra = ["--raw-8ch", str(work / f"{name}-raw.wav")] if nr == "on" else []
        _, records = run(source, output, "--mode", "voice-nr", "--nr", nr, *extra)
        observed = read_wav(output)[:, 0]
        check(len(observed) == len(speech), f"{name} exact NR {nr} frame count")
        aligned, lag = align(observed, clean)
        results[nr] = aligned
        metrics[f"{nr}_rms_dbfs"] = db(aligned[active])
        metrics[f"{nr}_si_sdr_db"] = si_sdr(aligned, clean)
        metrics[f"{nr}_noise_dbfs"] = db(aligned[quiet])
        metrics[f"{nr}_latency_samples_file_compensated"] = lag
        metrics[f"{nr}_peak"] = float(np.max(np.abs(observed)))
        check(np.max(np.abs(observed)) <= 10**(-1 / 20) + 2**-23, f"{name} limiter")
        check(records[-1]["nr_on"] == (nr == "on"), f"{name} NR telemetry")
        check(max(record["gain_db"] for record in records) <= 36.01, f"{name} +36 dB cap")
    check(np.array_equal(read_wav(work / f"{name}-raw.wav"), read_wav(source)),
          f"{name} untouched 8ch archive")
    input_si = si_sdr(audio[:, 0], clean)
    metrics["input_si_sdr_db"] = input_si
    metrics["si_sdr_improvement_db"] = metrics["on_si_sdr_db"] - input_si
    # Normalize floor by measured speech gain so +22 dB preamp cannot hide suppression.
    gain = np.dot(results["on"], clean) / np.dot(clean, clean)
    suppression = db(audio[quiet, 0]) - db(results["on"][quiet]) + 20 * np.log10(abs(gain))
    metrics["gain_normalized_noise_suppression_db"] = float(suppression)
    check(metrics["si_sdr_improvement_db"] >= 8 or suppression >= 8, f"{name} NR >=8 dB")
    check(-18 <= metrics["off_rms_dbfs"] <= -14, f"{name} -50 speech AGC off target")
    check(-18 <= metrics["on_rms_dbfs"] <= -14, f"{name} -50 speech AGC on target")
    REPORT[name] = metrics
    print("METRICS:", name, json.dumps(metrics), flush=True)


def main() -> None:
    """Run only the requested scene, gain, NR, mark and stream checks."""
    work = Path(tempfile.mkdtemp(prefix=".verify-production-", dir=ROOT))
    REPORT["fixtures"] = str(work)
    speech, active = speech_fixture()
    nr_bench(work, speech, active, "synthetic")
    t = np.arange(RATE * 4) / RATE
    voice = sum(np.sin(2 * np.pi * f * t) / (i + 1) for i, f in enumerate((302, 604, 906, 1208)))
    voice *= 0.01 / np.std(voice)
    wind = sosfilt(butter(4, 110, fs=RATE, output="sos"), RNG.normal(size=len(t)))
    wind *= 0.01 / np.std(wind)
    music = sum(np.sin(2 * np.pi * f * t) for f in (220, 329.63, 440, 659.26, 880, 1320, 5500, 6300))
    music *= 0.01 / np.std(music)
    for name, mono in (("single_voice", voice), ("outdoor_wind", wind), ("music_live", music)):
        source = work / f"scene-{name}.wav"
        write_wav(source, np.tile(mono[:, None], (1, 8)))
        _, records = run(source, work / f"scene-{name}-out.wav")
        steady = [record["scene"] for record in records if record["elapsed_ms"] >= 1000]
        counts = Counter(steady)
        REPORT[f"scene_{name}"] = dict(counts)
        check(counts[name] / max(len(steady), 1) >= 0.9, f"scene {name}: {counts}")
        if name == "music_live":
            check(abs(records[-1]["nr_wet"] - 0.15) < 0.002, "music wet mix 0.15")
            check(records[-1]["spatial_width"] > 0.99, "music wide capture")
        if name == "outdoor_wind":
            check(abs(records[-1]["hpf_hz"] - 140) < 1, "wind 140 Hz Butterworth")
    # Incoherent eight-channel speech-band signals exercise diffuse/conference capture.
    diffuse = sosfilt(butter(2, [200, 3000], btype="bandpass", fs=RATE, output="sos"),
                      RNG.normal(size=(len(t), 8)), axis=0) * 0.02
    source = work / "scene-conference.wav"
    write_wav(source, diffuse)
    _, records = run(source, work / "scene-conference-out.wav")
    REPORT["scene_conference"] = dict(Counter(record["scene"] for record in records[10:]))
    check(records[-1]["scene"] == "conference", "diffuse conference scene")
    # True bypass: with fixed gain and omni mix, output matches the linear HPF.
    source = work / "bypass-8ch.wav"
    write_wav(source, np.tile(voice[:, None], (1, 8)))
    output = work / "bypass.wav"
    run(source, output, "--mode", "directional", "--nr", "off", "--gain-db", "0")
    observed = read_wav(output)[:, 0]
    reference = sosfilt(butter(2, 60, fs=RATE, btype="highpass", output="sos"), voice)
    aligned, lag = align(observed, reference)
    bypass_sdr = si_sdr(aligned[RATE:-RATE], reference[RATE:-RATE])
    REPORT["bypass_si_sdr_db"] = bypass_sdr
    check(bypass_sdr >= 45, f"NR-off linear bypass SI-SDR {bypass_sdr}")
    # 16 kHz stream remains pure PCM; telemetry is separately valid stderr JSON.
    stream, records = run(source, None, "--nr", "off", "--gain-db", "0",
                          "--stream-stdout", "--stream-rate", "16000")
    pcm = np.frombuffer(stream, "<i2").astype(float) / 32768
    check(len(pcm) == len(voice) // 3, "16 kHz PCM exact sample count")
    required = {"doa_deg", "db_fs", "scene", "nr_on", "doa_conf", "elapsed_ms", "mark_count"}
    check(all(required <= record.keys() for record in records), "stream telemetry fields")
    REPORT["stream"] = {"samples": len(pcm), "rate": 16000, "bytes": len(stream),
                        "rms_dbfs": db(pcm), "telemetry_records": len(records)}
    (work / "stream16000.s16le").write_bytes(stream)
    # Measure uncompensated sample-domain pipeline latency using production DSP code.
    latency = {}
    for nr in ("off", "on"):
        uncompensated = work / f"latency-{nr}.wav"
        command = [str(ROOT / "test-latency-host"), "--in", str(work / "synthetic-8ch.wav"),
                   "--out", str(uncompensated), "--mode", "voice-nr", "--nr", nr]
        print("COMMAND:", " ".join(command), flush=True)
        result = subprocess.run(command, capture_output=True, check=False)
        print("EXIT:", result.returncode, flush=True)
        check(result.returncode == 0, f"latency {nr} exit")
        reference = sosfilt(butter(2, 80, fs=RATE, btype="highpass", output="sos"), speech)
        _, delay = align(read_wav(uncompensated)[:, 0], reference)
        check(950 <= delay <= 990, f"uncompensated {nr} delay {delay}")
        latency[nr] = {"samples_48k": delay, "sample_domain_ms": delay / RATE * 1000,
                       "with_max_10ms_frame_collection_ms": delay / RATE * 1000 + 10,
                       "16k_fir_additional_ms": 63 / RATE * 1000}
    REPORT["software_latency"] = latency
    # A 12 kHz input would alias to 4 kHz without the clean decimation filter.
    alias_source = work / "alias-input.wav"
    tone = 0.05 * np.sin(2 * np.pi * 1000 * t) + 0.05 * np.sin(2 * np.pi * 12000 * t)
    write_wav(alias_source, np.tile(tone[:, None], (1, 8)))
    alias_stream, _ = run(alias_source, work / "simultaneous-stream.wav",
                          "--mode", "directional", "--nr", "off", "--gain-db", "0",
                          "--stream-stdout", "--stream-rate", "16000")
    pcm = np.frombuffer(alias_stream, "<i2").astype(float) / 32768
    window = pcm[16000:48000]
    def amplitude(frequency: int) -> float:
        """Measure settled coherent sinusoid amplitude in the output stream."""
        return float(2 * abs(np.dot(window, np.exp(-2j * np.pi * frequency *
                                                  np.arange(len(window)) / 16000))) / len(window))
    alias_db = 20 * np.log10(max(amplitude(4000), 1e-12) / amplitude(1000))
    REPORT["stream_alias_rejection_db"] = float(-alias_db)
    check(alias_db <= -60, f"16 kHz low-pass alias rejection {alias_db} dB")
    check(abs(amplitude(1000) - 0.05) < 0.001, "16 kHz passband retention")
    check(len(read_wav(work / "simultaneous-stream.wav")) == len(tone), "record plus stream length")
    # USB UAC2 c_ssize=3: exact packed 24-bit payload and clean 48 kHz signal.
    packed_stream, records = run(alias_source, work / "stream24-reference.wav",
                                 "--mode", "directional", "--nr", "off", "--gain-db", "0",
                                 "--stream-stdout", "--stream-rate", "48000", "--stream-bits", "24")
    check(len(packed_stream) == RATE * 3 * 4, "48 kHz/24-bit exact 576000-byte payload")
    packed = np.frombuffer(packed_stream, np.uint8).reshape(-1, 3)
    values = packed[:, 0].astype(np.int32) | packed[:, 1].astype(np.int32) << 8 | packed[:, 2].astype(np.int32) << 16
    decoded = ((values ^ 0x800000) - 0x800000) / 2**23
    recorded = read_wav(work / "stream24-reference.wav")[:, 0]
    check(np.array_equal(decoded, recorded), "24-bit PCM bit-exact with simultaneous lossless WAV")
    check(all(required <= record.keys() for record in records), "24-bit stream telemetry on stderr")
    reference = sosfilt(butter(2, 60, fs=RATE, btype="highpass", output="sos"), tone)
    settled = slice(2 * RATE, 3 * RATE)
    clean_si = si_sdr(decoded[settled], reference[settled])
    clean_snr = db(reference[settled]) - db(decoded[settled] - reference[settled])
    # Includes production float-biquad rounding versus the double-precision
    # reference, not just PCM quantization; payload preservation is checked exactly.
    check(clean_snr >= 80, f"24-bit settled clean SNR {clean_snr} dB")
    REPORT["stream24"] = {"rate": RATE, "bits": 24, "seconds": 4, "samples": len(decoded),
                          "bytes": len(packed_stream), "wav_bit_exact": bool(np.array_equal(decoded, recorded)),
                          "clean_snr_db": clean_snr, "clean_si_sdr_db": clean_si,
                          "telemetry_records": len(records)}
    (work / "stream48000.s24le").write_bytes(packed_stream)
    print("METRICS: stream24", json.dumps(REPORT["stream24"]), flush=True)
    # Controlled real-time signals run against the actual executable.
    output = work / "signals.wav"
    command = [str(BINARY), "--in", str(source), "--output", str(output), "--realtime",
               "--status-file", str(work / "signals-status.json")]
    print("COMMAND:", " ".join(command), flush=True)
    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
        time.sleep(0.4)
        process.send_signal(signal.SIGHUP)
        time.sleep(0.3)
        process.send_signal(signal.SIGRTMIN + 1)
        time.sleep(0.3)
        process.send_signal(signal.SIGUSR1)
        time.sleep(0.2)
        process.send_signal(signal.SIGHUP)
        time.sleep(0.2)
        process.send_signal(signal.SIGUSR2)
        time.sleep(0.2)
        process.send_signal(signal.SIGRTMIN + 1)
        stdout, stderr = process.communicate(timeout=10)
    records = telemetry(stdout)
    print("EXIT:", process.returncode, flush=True)
    check(process.returncode == 0, f"signals exit {process.returncode}: {stderr.decode()}")
    marks = json.loads(Path(str(output) + ".marks.json").read_text())
    check(len(marks) == 2 and marks[0]["id"] == 1 and marks[1]["id"] == 2, "valid MARK sidecar")
    check(300 <= marks[0]["ms"] <= 500 and marks[1]["ms"] >= marks[0]["ms"], "MARK audio ms")
    check(any(record["paused"] for record in records), "pause telemetry")
    check(any(not record["nr_on"] for record in records) and records[-1]["nr_on"], "runtime NR toggle")
    REPORT["signals"] = {"exit": process.returncode, "marks": marks,
                         "telemetry_records": len(records)}
    # Requested existing noisy Chinese recording: process as provided, no fake clean reference.
    noisy = Path("/mnt/c/tmp/sogou_noisy_speech.wav")
    clean_path = Path("/mnt/c/tmp/sogou_clean_speech.wav")
    if noisy.exists():
        real = load_speech(noisy)
        real *= 0.01 / max(np.std(real), 1e-12)
        source = work / "real-noisy-Chinese-8ch.wav"
        write_wav(source, np.tile(real[:, None], (1, 8)))
        for nr in ("off", "on"):
            run(source, work / f"real-noisy-{nr}.wav", "--nr", nr)
        REPORT["real_noisy_source"] = str(noisy)
    else:
        REPORT["real_noisy_skip"] = f"fixture unavailable: {noisy}"
    if clean_path.exists():
        spoken = load_speech(clean_path)
        spoken *= 10**(-50 / 20) / np.sqrt(np.mean(spoken**2))
        padded = np.pad(spoken, (RATE * 2, RATE * 2))
        active = np.zeros(len(padded), dtype=bool)
        active[RATE * 2:-RATE * 2] = True
        nr_bench(work, padded, active, "real_Chinese")
        REPORT["real_clean_reference"] = str(clean_path)
    else:
        REPORT["real_si_sdr_skip"] = f"clean reference unavailable: {clean_path}"
    REPORT["failures"] = FAILURES
    (ROOT / "validation-report.json").write_text(json.dumps(REPORT, indent=2) + "\n")
    print("REPORT:", ROOT / "validation-report.json", flush=True)
    print("FAILURES:", json.dumps(FAILURES), flush=True)
    raise SystemExit(bool(FAILURES))


if __name__ == "__main__":
    main()
