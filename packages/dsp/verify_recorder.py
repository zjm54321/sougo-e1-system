#!/usr/bin/env python3
"""Verify 96 kHz RNNoise, ultrasonic bypass, recording format and headroom."""

import json
import math
import os
import shlex
import subprocess
import wave
from pathlib import Path

import numpy as np
from scipy.signal import correlate

ROOT = Path(__file__).resolve().parent
WORK = Path(os.environ.get("DSP_OUT", os.environ.get("SOGOU_OUT_DIR", ROOT.parents[1] / "out"))) / "recorder-004"
BINARY = Path(os.environ.get("SOGOU_DSP_BINARY", ROOT / "sogou-audio-dsp-host"))
RATE = 96000
FRAMES = RATE + 137  # Exercise final partial 10 ms processing frame.


def fixture(path: Path, top_amplitude: float) -> None:
    """Write deterministic eight-channel packed signed 24-bit PCM."""
    packed = bytearray()
    for i in range(FRAMES):
        for channel in range(8):
            amplitude = top_amplitude if channel >= 6 else top_amplitude / 8
            frequency = 1700 if channel == 7 else 1000
            value = round(amplitude * math.sin(2 * math.pi * frequency * i / RATE) * 2**23)
            packed.extend((value & 0xFFFFFF).to_bytes(3, "little"))
    with wave.open(str(path), "wb") as stream:
        stream.setparams((8, 3, RATE, 0, "NONE", "not compressed"))
        stream.writeframes(packed)


def run(mode: str, source: Path, name: str, gain: str | None, nr: str = "on") -> tuple[list[float], dict]:
    """Run the production host engine and validate exact WAV format/length."""
    output = WORK / f"{name}.wav"
    status = WORK / f"{name}.json"
    # The engine deliberately refuses existing output/sidecar files.
    for path in (output, status, Path(f"{output}.marks.json")):
        path.unlink(missing_ok=True)
    command = [
        str(BINARY),
        "--mode", mode, "--rate", str(RATE), "--in", str(source),
        "--out", str(output), "--status-file", str(status),
        "--nr", nr,
    ]
    if gain is not None:
        command.extend(("--gain-db", gain))
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    print(f"COMMAND: {shlex.join(command)}\nEXIT: {result.returncode}", flush=True)
    if result.returncode:
        raise RuntimeError(result.stderr)
    channels = 2 if mode in ("directional", "hires") else 1
    with wave.open(str(output), "rb") as stream:
        assert stream.getparams()[:4] == (channels, 3, RATE, FRAMES), stream.getparams()
        packed = stream.readframes(FRAMES)
    values = [
        int.from_bytes(packed[i:i + 3], "little", signed=True) / 2**23
        for i in range(0, len(packed), 3)
    ]
    assert all(math.isfinite(value) for value in values)
    assert max(map(abs, values)) < 0.98, "fixture unexpectedly hits limiter"
    report = json.loads(status.read_text())
    assert report["rate"] == RATE
    print(f"NATIVE96: mode={mode} 24-bit channels={channels} frames={FRAMES} PASS", flush=True)
    return values, report


def write_audio(path: Path, mono: np.ndarray) -> None:
    """Write coherent eight-channel 24-bit fixtures for the real AUTO mixer."""
    pcm = np.rint(np.clip(mono, -1, 1 - 2**-23) * 2**23).astype(np.int32)
    pcm = np.repeat(pcm[:, None], 8, axis=1).reshape(-1)
    packed = np.empty((len(pcm), 3), dtype=np.uint8)
    for byte in range(3):
        packed[:, byte] = (pcm >> (8 * byte)) & 255
    with wave.open(str(path), "wb") as stream:
        stream.setparams((8, 3, RATE, 0, "NONE", "not compressed"))
        stream.writeframes(packed.tobytes())


def verify_noise() -> None:
    """Measure stationary-noise rejection with speech retention and 30 kHz off."""
    global FRAMES
    FRAMES = RATE * 10 + 137
    time = np.arange(FRAMES) / RATE
    phase = 2 * np.pi * (302 * time + 0.7 * np.sin(2 * np.pi * 1.3 * time))
    speech = np.zeros(FRAMES)
    for harmonic in range(1, 9):
        frequency = harmonic * 302
        formant = (np.exp(-((frequency - 650) / 220)**2)
                   + 0.6 * np.exp(-((frequency - 1450) / 320)**2)
                   + 0.35 * np.exp(-((frequency - 2350) / 350)**2))
        speech += (0.1 + formant) * np.sin(harmonic * phase) / harmonic
    envelope = np.zeros(FRAMES)
    for burst in range(7):
        begin = int((2 + burst * 0.9) * RATE)
        end = begin + int(0.62 * RATE)
        envelope[begin:end] = np.sin(np.linspace(0, np.pi, end - begin))**0.4
    speech *= envelope
    active = envelope > 0.3
    speech *= 0.025 / np.sqrt(np.mean(speech[active]**2))
    noisy = speech + np.random.default_rng(3308).normal(0, 0.008, FRAMES)
    source = WORK / "speech-noise96.wav"
    write_audio(source, noisy)
    processed, report = run("auto", source, "noise96-on", "0", "on")
    bypass, _ = run("auto", source, "noise96-off", "0", "off")
    processed, bypass = np.asarray(processed), np.asarray(bypass)
    center = FRAMES - 1
    correlation = correlate(processed, speech, mode="full", method="fft")
    lag = int(np.argmax(correlation[center - 4800:center + 4801])) - 4800
    aligned = np.roll(processed, -lag)
    gain = np.dot(aligned[active], speech[active]) / np.dot(speech[active], speech[active])
    speech_correlation = np.corrcoef(aligned[active], speech[active])[0, 1]
    quiet = slice(RATE // 2, RATE + RATE // 2)
    suppression = 10 * np.log10(np.mean(bypass[quiet]**2) /
                                max(np.mean(aligned[quiet]**2), 1e-20))
    normalized = suppression + 20 * np.log10(abs(gain))
    assert report["nr_on"] and gain > 0.1 and speech_correlation > 0.7, (report, gain, speech_correlation)
    assert normalized > 15, normalized
    print(f"NR96=PASS: stationary floor={suppression:.3f}dB normalized={normalized:.3f}dB "
          f"speech_gain={gain:.4f} speech_correlation={speech_correlation:.4f} lag={lag}", flush=True)
    FRAMES = RATE + 137
    time = np.arange(FRAMES) / RATE
    write_audio(WORK / "ultrasound96.wav", 0.05 * np.sin(2 * np.pi * 30000 * time))
    high, report = run("auto", WORK / "ultrasound96.wav", "ultrasound96-off", "0", "off")
    window = np.asarray(high)[RATE // 2:RATE]
    amplitude = 2 * abs(np.dot(window, np.exp(-2j * np.pi * 30000 *
                                             np.arange(len(window)) / RATE))) / len(window)
    assert not report["nr_on"] and abs(amplitude - 0.05) < 0.0001, (report, amplitude)
    print(f"NR96_OFF_ULTRASONIC=PASS: 30kHz amplitude={amplitude:.8f} expected=0.05", flush=True)


def main() -> None:
    """Check all four recording modes and measure the top-pair pad."""
    WORK.mkdir(parents=True, exist_ok=True)
    source = WORK / "input96.wav"
    fixture(source, 0.064)
    for mode in ("auto", "voice-nr", "directional", "conference"):
        run(mode, source, mode, "0")
    hot = WORK / "hot-ac107.wav"
    fixture(hot, 0.4)
    directional, report = run("directional", hot, "directional-default-gain", None, "off")
    reference, _ = run("hires", hot, "top-pair-reference", "0", "off")
    directional = directional[RATE:2 * RATE]
    reference = reference[RATE:2 * RATE]
    rms = lambda values: math.sqrt(sum(value * value for value in values) / len(values))
    ratio = rms(directional) / rms(reference) / 10**(22 / 20)
    pad_db = 20 * math.log10(ratio)
    assert abs(pad_db - 20 * math.log10(0.125)) < 0.06, pad_db
    peak = max(map(abs, directional))
    assert 0.60 < peak < 0.65, peak
    assert report["db_fs"] < -6, report
    print(
        f"DIRECTIONAL_HEADROOM=PASS: AC107 pad={pad_db:.3f}dB "
        f"default_preamp=22dB peak={peak:.6f} db_fs={report['db_fs']:.3f}; "
        "0.4FS top pair stays below limiter",
        flush=True,
    )
    verify_noise()


if __name__ == "__main__":
    main()
