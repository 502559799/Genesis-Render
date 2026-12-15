"""Render Ion Overpass's original score and SFX. Run: python3 -B tools/ion_overpass/sound.py"""

import wave
from pathlib import Path

import numpy as np


OUTPUT = Path(__file__).resolve().parents[2] / "games/ion_overpass/audio"
RATE = 16_000
BEAT = 7200  # 133 1/3 BPM, exact sample boundaries even for sixteenths
TAU = 2 * np.pi


def clock(seconds):
    return np.arange(round(seconds * RATE)) / RATE


def sine(cycles):
    return np.sin(TAU * cycles)


def hz(note):
    return 440 * 2 ** ((note - 69) / 12)


def ramp(x):
    x = np.clip(x, 0, 1)
    return x * x * (3 - 2 * x)


def envelope(t, attack, release):
    return ramp(t / attack) * ramp((t[-1] - t) / release)


def noise(rng, t, low, high):
    """Unit-RMS band noise. Filtering on the Fourier grid also makes it periodic."""
    f = np.fft.rfftfreq(len(t), 1 / RATE)
    spectrum = np.fft.rfft(rng.standard_normal(len(t)))
    spectrum *= ramp(f / low - 0.5) * ramp(2.5 - 2 * f / high)
    x = np.fft.irfft(spectrum, n=len(t))
    return x / x.std()


def put(track, beat, mono, pan=0):
    """Mix into a stereo ring so releases and pickup notes cross the downbeat."""
    start = round(beat * BEAT) % len(track)
    audio = mono[:, None] * np.sqrt([1 - pan, 1 + pan])
    split = min(len(audio), len(track) - start)
    track[start:start + split] += audio[:split]
    track[:len(audio) - split] += audio[split:]


def drums(rng, track):
    t = clock(0.32)
    kick = sine(51 * t + 3.0 * (1 - np.exp(-52 * t)))
    kick += 0.15 * noise(rng, t, 950, 3400) * np.exp(-200 * t)
    kick *= 0.75 * envelope(t, 0.002, 0.09) * np.exp(-11 * t)
    for beat in range(32):
        put(track, beat, kick)
        if beat % 2:
            # Drum shell, staggered clap, and a short gated stereo wash.
            shell = sine(176 * t + 1.4 * (1 - np.exp(-48 * t)))
            put(track, beat, 0.31 * shell * np.exp(-22 * t) * envelope(t, 0.001, 0.02))
            for pan in (-0.65, 0.65):
                clap = noise(rng, t, 650, 4100) * envelope(t, 0.002, 0.055)
                bursts = 1 + 0.55 * sine(84 * t) * np.exp(-42 * t)
                put(track, beat + 0.012, 0.13 * clap * bursts * np.exp(-12 * t), pan)
        for offset in (0, 0.5, 0.77):
            if offset == 0.77 and beat % 4 not in (1, 3):
                continue
            h = clock(0.16 if offset == 0.5 else 0.065)
            hat = noise(rng, h, 3300, 6100) * envelope(h, 0.0015, 0.02)
            hat *= 0.075 * np.exp(-21 * h) if offset == 0.5 else 0.047 * np.exp(-58 * h)
            put(track, beat + offset, hat, 0.4 if offset == 0.5 else -0.36)


# F# minor. MIDI bass and upper voices, followed by the answering lead phrases.
# Lead events are (start in eighths, note, length in eighths).
CHORDS = [
    (30, (54, 57, 61, 68)), (38, (54, 57, 61, 64)),
    (33, (52, 57, 61, 71)), (28, (52, 56, 59, 66)),
    (30, (54, 57, 61, 68)), (38, (54, 57, 61, 64)),
    (35, (54, 57, 62, 66)), (28, (52, 56, 59, 66)),
]
LEAD = [
    [(0, 73, 1.4), (1.5, 76, 0.5), (2, 78, 2.6), (5, 76, 0.8), (6, 73, 1.5)],
    [(0, 69, 2.4), (3, 73, 0.8), (4, 71, 1.3), (5.5, 69, 0.5), (6, 66, 1.6)],
    [(0.5, 69, 0.9), (1.5, 71, 0.5), (2, 73, 1.6), (4, 76, 1.7), (6, 73, 0.9)],
    [(0, 71, 2.7), (3, 68, 1.5), (5, 64, 1.1), (7, 71, 0.8)],
    [(0, 73, 1.4), (1.5, 76, 0.5), (2, 78, 1.7), (4, 80, 0.9), (5, 81, 2.6)],
    [(0, 78, 2.4), (3, 76, 0.8), (4, 73, 1.4), (5.5, 69, 1.7)],
    [(0, 71, 1.4), (1.5, 73, 0.5), (2, 74, 1.6), (4, 78, 1.4), (5.5, 76, 0.5), (6, 74, 1.7)],
    [(0, 71, 2.7), (3, 69, 0.9), (4, 68, 1.4), (6, 71, 0.8), (7, 76, 0.75)],
]


def drive(rng):
    mix = np.zeros((32 * BEAT, 2))
    pads, bass, keys = (np.zeros_like(mix) for _ in range(3))
    drums(rng, mix)
    for bar, (root, chord) in enumerate(CHORDS):
        down = 4 * bar
        t = clock(4 * BEAT / RATE + 0.29)
        for i, note in enumerate(chord):
            for side in (-1, 1):
                p = hz(note) * t * (1 + side * 0.003) + i * 0.21
                p += 0.08 * sine(0.72 * t + i * 0.38)
                saw = sine(p) + 0.38 * sine(2 * p) + 0.21 * sine(3 * p) + 0.12 * sine(4 * p)
                put(pads, down - 0.12, 0.045 * saw * envelope(t, 0.25, 0.36), side * 0.87)

        for step, voice in enumerate((0, 2, 1, 3, 2, 1, 3, 2)):
            beat = down + step / 2
            t = clock(0.21)
            p = hz(root + (12 if step in (3, 6) else 0)) * t
            pulse = sine(p) + (0.48 * sine(2 * p) + 0.26 * sine(3 * p)) * np.exp(-8 * t)
            put(bass, beat, 0.37 * pulse * envelope(t, 0.006, 0.042) * np.exp(-2 * t))
            t = clock(0.27)
            p = hz(chord[voice]) * t
            bell = sine(p) + 0.47 * sine(2 * p) + 0.2 * sine(4 * p) * np.exp(-22 * t)
            put(keys, beat + 0.25, 0.11 * bell * envelope(t, 0.005, 0.09) * np.exp(-12 * t),
                (-1) ** step * 0.63)

        for start, note, length in LEAD[bar]:
            t = clock(length * BEAT / (2 * RATE) + 0.08)
            # A small upward scoop and delayed vibrato on held notes.
            p = hz(note) * (t + 0.0007 * np.exp(-45 * t))
            p += 0.053 * sine(5.4 * t) * ramp(t / 0.25)
            reed = sine(p) + 0.32 * sine(2 * p) + 0.19 * sine(3 * p) + 0.085 * sine(5 * p)
            reed += 0.18 * sine(0.5 * p) + 0.22 * sine(p + 1.6 * t)
            amp = 0.21 * envelope(t, 0.013, 0.11) * (0.78 + 0.22 * np.exp(-10 * t))
            put(keys, down + start / 2, amp * reed)

    # Stereo dotted-eighth echoes and kick-keyed ducking, both period-locked.
    for delay, gain, pan in ((0.75, 0.25, 0.65), (1.5, 0.15, -0.65), (2.25, 0.08, 0.3)):
        mix += gain * np.roll(keys[:, ::-1], round(BEAT * delay), axis=0) * [1 - pan, 1 + pan]
    phase = (np.arange(len(mix)) % BEAT)[:, None] / BEAT
    duck = np.exp(-6 * phase) + 0.9975 * ramp((phase - 0.96) / 0.04)
    mix += (pads + keys) * (1 - 0.22 * duck) + bass * (1 - 0.8 * duck)
    return np.tanh(1.18 * mix)


def motor(rng):
    t = clock(1.5)
    u = t / 1.5
    # Integer shaft cycles, with periodic torque ripple rather than a fixed buzz.
    p = 57 * u + 0.067 * sine(2 * u) + 0.023 * sine(7 * u)
    body = 0.19 * sine(p) + 0.51 * sine(2 * p) + 0.27 * sine(3 * p + 0.2)
    body += 0.25 * sine(4 * p) + 0.12 * sine(6 * p) + 0.07 * sine(9 * p + 0.1)
    exhaust = noise(rng, t, 83, 360) * (0.14 + 0.075 * sine(2 * p))
    air = 0.047 * noise(rng, t, 410, 1350) * (1 + 0.2 * sine(5 * u))
    return np.tanh(body + exhaust + air)


def surge(rng):
    t = clock(1.12)
    wind = 0.32 * noise(rng, t, 85, 440) + 0.18 * noise(rng, t, 350, 1350)
    wind += 0.13 * ramp(t / 0.33) * noise(rng, t, 1300, 3900)
    p = 78 * t + 137 * t**2
    turbine = (0.26 * sine(p) + 0.1 * sine(2.02 * p)) * np.exp(-2.4 * t)
    return np.tanh((wind + turbine) * envelope(t, 0.13, 0.84))


def flyby(rng):
    t = clock(0.48)
    x = t - 0.197
    # Smooth Doppler drop through the closest approach, with a wake behind it.
    p = 146 * x - 64 * np.sqrt(x * x + 0.0014)
    engine = 0.37 * sine(p) + 0.24 * sine(2 * p) + 0.12 * sine(3 * p)
    wind = 0.34 * noise(rng, t, 160, 940) + 0.14 * noise(rng, t, 880, 3200)
    return np.tanh((engine + wind) / (1 + (x / 0.08)**2))


def impact(rng):
    t = clock(0.6)
    thud = sine(49 * t + 4.2 * (1 - np.exp(-41 * t))) * np.exp(-13 * t)
    metal = sum(sine(f * t) for f in (231, 377, 623, 942)) * 0.12 * np.exp(-11 * t)
    grit = 0.58 * noise(rng, t, 190, 2700) * np.exp(-24 * t)
    for delay, gain in ((0.038, 0.45), (0.094, 0.26), (0.156, 0.14)):
        x = np.maximum(0, t - delay)
        grit += gain * noise(rng, t, 430, 3600) * ramp(x / 0.002) * np.exp(-39 * x)
    return np.tanh(thud + metal + grit)


def render(name, synth, peak, loop, seed):
    audio = synth(np.random.default_rng(seed))
    audio -= audio.mean(axis=0)
    if loop:
        # Rotate, never crossfade the beat. Pick a quiet, low-slope entry close
        # to the downbeat so starting playback from silence is gentle too.
        end = audio[-321:].reshape(321, -1)
        cost = np.abs(end[1:]) + np.abs(np.diff(end, axis=0))
        audio = np.roll(audio, 320 - cost.max(axis=1).argmin(), axis=0)
    else:
        audio *= envelope(clock(len(audio) / RATE), 0.002, 0.055)
    pcm = np.rint(audio * (peak * 32767 / np.abs(audio).max())).astype("<i2")
    path = OUTPUT / (name + ".wav")
    channels = 1 if pcm.ndim == 1 else pcm.shape[1]
    with wave.open(str(path), "wb") as wav:
        wav.setparams((channels, 2, RATE, len(pcm), "NONE", "not compressed"))
        wav.writeframes(pcm.tobytes())

    with wave.open(str(path), "rb") as wav:
        assert wav.getparams()[:5] == (channels, 2, RATE, len(pcm), "NONE")
        samples = np.frombuffer(wav.readframes(len(pcm)), dtype="<i2")
        x = samples.reshape(len(pcm), channels) / 32768.0
    level = np.abs(x).max()
    assert abs(level - peak) < 0.0001 and level < 0.9
    if loop:
        jump = np.abs(x[0] - x[-1]).max()
        assert jump < np.diff(x, axis=0).std(), (name, jump)
    else:
        assert not x[[0, -1]].any()
    size = path.stat().st_size
    print(f"{name:6s} {RATE} Hz PCM16 x{channels} {len(x) / RATE:5.2f}s {size:6d} B "
          f"peak {20 * np.log10(level):5.2f} dBFS  RMS {10 * np.log10(np.mean(x*x)):6.2f} dBFS  "
          + (f"seam {jump:.6f}" if loop else "silent ends"))
    return size


if __name__ == "__main__":
    OUTPUT.mkdir(parents=True, exist_ok=True)
    total = render("drive", drive, 0.77, True, 101)
    total += render("motor", motor, 0.65, True, 102)
    total += render("surge", surge, 0.74, False, 103)
    total += render("pass", flyby, 0.72, False, 104)
    total += render("impact", impact, 0.84, False, 105)
    assert total < 1024**2
    print(f"Total: {total} bytes ({total / 1024:.1f} KiB)")
