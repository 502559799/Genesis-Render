#!/usr/bin/env python3
"""Generate license-clean, deterministic built-in MP3 & WAV assets for Genesis Audio v8.

All tracks are synthesized mathematically using NumPy with exact loop-boundary
tail folding and encoded via ffmpeg (libmp3lame, gapless LAME Xing info tag)
so minimp3_ex decodes sample-accurate loops without encoder-delay drift.

Usage:
    python3 scripts/gen_audio_assets.py [--out assets/audio]
"""
from __future__ import annotations

import argparse
import math
import subprocess
import tempfile
import wave
from pathlib import Path

import numpy as np

SR = 48000


def midi_hz(note: float) -> float:
    return 440.0 * (2.0 ** ((note - 69.0) / 12.0))


def add_looped(buf: np.ndarray, start_sec: float, mono: np.ndarray, pan: float = 0.0) -> None:
    """Mix a mono grain into a stereo loop buffer, wrapping release tails seamlessly."""
    total = len(buf)
    idx0 = int(round(start_sec * SR)) % total
    angle = (max(-1.0, min(1.0, pan)) + 1.0) * (math.pi * 0.25)
    gl = math.cos(angle)
    gr = math.sin(angle)
    n = len(mono)
    pos = 0
    while pos < n:
        dst = (idx0 + pos) % total
        chunk = min(n - pos, total - dst)
        seg = mono[pos : pos + chunk]
        buf[dst : dst + chunk, 0] += seg * gl
        buf[dst : dst + chunk, 1] += seg * gr
        pos += chunk


def synth_kick(dur: float = 0.42) -> np.ndarray:
    t = np.arange(int(dur * SR), dtype=np.float64) / SR
    freq = 46.0 + 128.0 * np.exp(-t / 0.028)
    phase = 2.0 * np.pi * np.cumsum(freq) / SR
    sub = np.sin(phase) * np.exp(-t * 7.8)
    punch = np.sin(2.0 * np.pi * 190.0 * t) * np.exp(-t * 65.0) * 0.32
    return ((sub + punch) * 0.92).astype(np.float32)


def synth_snare(rng: np.random.Generator, dur: float = 0.28) -> np.ndarray:
    t = np.arange(int(dur * SR), dtype=np.float64) / SR
    noise = rng.standard_normal(len(t))
    hp = np.concatenate([[0.0], np.diff(noise)])
    body = np.sin(2.0 * np.pi * 192.0 * t) * np.exp(-t * 26.0) * 0.42
    wires = hp * np.exp(-t * 19.0) * 0.48
    return ((body + wires) * 0.78).astype(np.float32)


def synth_hat(rng: np.random.Generator, open_hat: bool = False) -> np.ndarray:
    dur = 0.22 if open_hat else 0.075
    t = np.arange(int(dur * SR), dtype=np.float64) / SR
    noise = rng.standard_normal(len(t))
    metallic = np.sin(2.0 * np.pi * 6320.0 * t) * 0.3 + np.sin(2.0 * np.pi * 9410.0 * t) * 0.25
    hp = np.concatenate([[0.0], np.diff(noise)]) * 0.65 + metallic
    env = np.exp(-t * (11.0 if open_hat else 58.0))
    return (hp * env * 0.26).astype(np.float32)


def synth_pluck(note: float, dur: float, brightness: float = 1.0) -> np.ndarray:
    t = np.arange(int(dur * SR), dtype=np.float64) / SR
    f = midi_hz(note)
    sig = (
        np.sin(2.0 * np.pi * f * t) * 0.62
        + np.sin(2.0 * np.pi * 2.0 * f * t) * 0.26 * brightness
        + np.sin(2.0 * np.pi * 3.0 * f * t) * 0.14 * brightness
        + np.sin(2.0 * np.pi * 4.0 * f * t) * 0.07 * brightness
    )
    attack = np.clip(t / 0.006, 0.0, 1.0)
    decay = np.exp(-t * 5.2)
    return (sig * attack * decay * 0.42).astype(np.float32)


def synth_bass_note(note: float, dur: float) -> np.ndarray:
    t = np.arange(int(dur * SR), dtype=np.float64) / SR
    f = midi_hz(note)
    saw = 2.0 * ((t * f) % 1.0) - 1.0
    sub = np.sin(2.0 * np.pi * f * t)
    # Warm resonant-like harmonic envelope
    harm = np.sin(2.0 * np.pi * 2.0 * f * t) * np.exp(-t * 9.0) * 0.45
    env = np.clip(t / 0.008, 0.0, 1.0) * np.exp(-t * 3.2)
    env[-min(256, len(env)) :] *= np.linspace(1.0, 0.0, min(256, len(env)))
    return ((sub * 0.68 + saw * 0.20 + harm) * env * 0.50).astype(np.float32)


def normalize_soft(buf: np.ndarray, peak: float = 0.88) -> np.ndarray:
    m = float(np.max(np.abs(buf)))
    if m > 1e-6:
        buf = np.tanh(buf / m * 1.25) / math.tanh(1.25) * peak
    return buf.astype(np.float32)


def make_neon_pulse() -> np.ndarray:
    """120 BPM, 8 bars = 16.0s exact synthwave loop with clear kick/bass/arp/hats."""
    dur = 16.0
    buf = np.zeros((int(dur * SR), 2), dtype=np.float32)
    rng = np.random.default_rng(20261208)
    beat = 0.5  # 120 BPM
    kick = synth_kick()
    chords = [
        [57, 60, 64, 69, 72, 69, 64, 60],  # Am
        [53, 57, 60, 65, 69, 65, 60, 57],  # F
        [48, 55, 60, 64, 67, 64, 60, 55],  # C
        [55, 59, 62, 67, 71, 67, 62, 59],  # G
    ]
    roots = [33, 29, 36, 31]

    for bar in range(8):
        chord = chords[bar % 4]
        root = roots[bar % 4]
        t_bar = bar * 4.0 * beat
        for b in range(4):
            tb = t_bar + b * beat
            add_looped(buf, tb, kick, pan=0.0)
            if b in (1, 3):
                add_looped(buf, tb, synth_snare(rng), pan=0.04 if b == 1 else -0.04)
            # Off-beat + driving 8th bass
            add_looped(buf, tb + 0.0 * beat, synth_bass_note(root, 0.24), pan=0.0)
            add_looped(buf, tb + 0.5 * beat, synth_bass_note(root + 12, 0.22), pan=0.0)
            # 16th hi-hats & stereo arp
            for s in range(4):
                ts = tb + s * (beat * 0.25)
                add_looped(buf, ts, synth_hat(rng, open_hat=(s == 2)), pan=-0.28 if s % 2 == 0 else 0.28)
                arp_note = chord[(b * 2 + s) % len(chord)] + (12 if bar >= 4 and s == 3 else 0)
                pan = 0.55 * math.sin((bar * 16 + b * 4 + s) * 0.55)
                add_looped(buf, ts, synth_pluck(arp_note, 0.30, brightness=1.15), pan=pan)

    return normalize_soft(buf, 0.86)


def make_crystal_drift() -> np.ndarray:
    """12.0s lush stereo ambient pad + shimmering harmonic bells."""
    dur = 12.0
    n = int(dur * SR)
    t = np.arange(n, dtype=np.float64) / SR
    buf = np.zeros((n, 2), dtype=np.float32)

    # Seamless periodic pad harmonics (all frequencies integer multiples of 1/dur!)
    pad_notes = [48, 55, 60, 64, 67, 71]
    for idx, note in enumerate(pad_notes):
        f_raw = midi_hz(note)
        # Quantize frequency to exact integer cycles over `dur` for zero-click loop
        cycles = max(1, int(round(f_raw * dur)))
        f = cycles / dur
        lfo = 0.65 + 0.35 * np.sin(2.0 * np.pi * ((idx + 1) / dur) * t + idx * 0.9)
        wave_l = np.sin(2.0 * np.pi * f * t + idx * 0.4) * lfo
        wave_r = np.sin(2.0 * np.pi * f * t + idx * 0.4 + 0.35 * np.sin(2.0 * np.pi * (2.0 / dur) * t)) * lfo
        buf[:, 0] += (wave_l * 0.14).astype(np.float32)
        buf[:, 1] += (wave_r * 0.14).astype(np.float32)

    bell_notes = [72, 76, 79, 83, 84, 79, 76, 74, 72, 79, 84, 88]
    for i, bn in enumerate(bell_notes):
        ts = i * (dur / len(bell_notes))
        pan = 0.68 * math.cos(i * 1.1)
        add_looped(buf, ts, synth_pluck(bn, 1.35, brightness=1.4), pan=pan)

    return normalize_soft(buf, 0.82)


def make_deep_bass() -> np.ndarray:
    """8.0s heavy sub-bass & mid-growl groove for filter/EQ/compressor testing."""
    dur = 8.0
    buf = np.zeros((int(dur * SR), 2), dtype=np.float32)
    rng = np.random.default_rng(99)
    kick = synth_kick(0.48)
    pattern = [28, 28, 31, 28, 33, 31, 26, 28]
    for step in range(16):
        ts = step * 0.5
        if step % 2 == 0:
            add_looped(buf, ts, kick, pan=0.0)
        else:
            add_looped(buf, ts, synth_hat(rng, open_hat=True), pan=0.25)
        note = pattern[step % len(pattern)]
        add_looped(buf, ts + 0.125, synth_bass_note(note, 0.42), pan=-0.12 if step % 2 == 0 else 0.12)
        add_looped(buf, ts + 0.25, synth_bass_note(note + 12, 0.28), pan=0.18)

    return normalize_soft(buf, 0.88)


def make_spatial_chime() -> np.ndarray:
    """4.0s crisp bright metallic chime motif ideal for 3D orbiting point sources."""
    dur = 4.0
    buf = np.zeros((int(dur * SR), 2), dtype=np.float32)
    notes = [76, 79, 83, 88, 83, 79, 84, 91]
    for i, note in enumerate(notes):
        ts = i * 0.5
        t = np.arange(int(0.65 * SR), dtype=np.float64) / SR
        f = midi_hz(note)
        bell = (
            np.sin(2.0 * np.pi * f * t) * 0.65
            + np.sin(2.0 * np.pi * f * 2.756 * t) * 0.25 * np.exp(-t * 12.0)
            + np.sin(2.0 * np.pi * f * 5.404 * t) * 0.12 * np.exp(-t * 22.0)
        ) * np.exp(-t * 5.8)
        add_looped(buf, ts, (bell * 0.65).astype(np.float32), pan=0.0)
    return normalize_soft(buf, 0.85)


def make_ui_blip() -> np.ndarray:
    """0.22s crisp two-tone UI confirmation blip (saved as 16-bit WAV)."""
    dur = 0.22
    t = np.arange(int(dur * SR), dtype=np.float64) / SR
    f = np.where(t < 0.08, 660.0, 990.0)
    phase = 2.0 * np.pi * np.cumsum(f) / SR
    mono = (np.sin(phase) * np.exp(-t * 14.0) * 0.75).astype(np.float32)
    fade = min(96, len(mono))
    mono[:fade] *= np.linspace(0.0, 1.0, fade, dtype=np.float32)
    return np.stack([mono, mono], axis=1)


def write_wav16(path: Path, stereo: np.ndarray, sr: int = SR) -> None:
    pcm = np.clip(np.round(stereo * 32767.0), -32768, 32767).astype("<i2")
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(pcm.tobytes())


def encode_mp3(path: Path, stereo: np.ndarray, bitrate: str = "192k") -> None:
    with tempfile.NamedTemporaryFile(suffix=".wav", delete=True) as tmp:
        write_wav16(Path(tmp.name), stereo, SR)
        subprocess.run(
            [
                "ffmpeg",
                "-y",
                "-loglevel",
                "error",
                "-i",
                tmp.name,
                "-codec:a",
                "libmp3lame",
                "-b:a",
                bitrate,
                "-write_xing",
                "1",
                str(path),
            ],
            check=True,
        )


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="assets/audio", help="Output asset directory")
    args = ap.parse_args()

    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)

    tracks = {
        "neon_pulse.mp3": (make_neon_pulse(), "192k"),
        "crystal_drift.mp3": (make_crystal_drift(), "192k"),
        "deep_bass.mp3": (make_deep_bass(), "160k"),
        "spatial_chime.mp3": (make_spatial_chime(), "160k"),
    }
    for name, (buf, br) in tracks.items():
        dst = out_dir / name
        encode_mp3(dst, buf, bitrate=br)
        print(f"Generated {dst} ({dst.stat().st_size / 1024:.1f} KB)")

    blip_path = out_dir / "ui_blip.wav"
    write_wav16(blip_path, make_ui_blip(), SR)
    print(f"Generated {blip_path} ({blip_path.stat().st_size / 1024:.1f} KB)")


if __name__ == "__main__":
    main()
