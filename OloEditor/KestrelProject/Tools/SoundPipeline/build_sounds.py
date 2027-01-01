#!/usr/bin/env python3
"""Generate KESTREL's ambience beds: Assets/Audio/Beds/*.wav (#1756).

Every clip is synthesised here from seeded noise and oscillators, so it is KESTREL's own work and
needs no third-party licence. No recording goes in and nothing is downloaded.

Each clip loops without a seam because everything in it is periodic over the clip's length: noise
is shaped as a spectrum and transformed back, events are added with wrap-around, and every steady
tone completes a whole number of cycles. All clips are normalised to the same loudness (TARGET_DB
RMS), so the levels in Assets/Audio/ResortSound.yaml compare directly.

    python build_sounds.py            write the clips and print the report
    python build_sounds.py --check    only measure the clips on disk

Needs numpy. Never plays a sound.
"""

from __future__ import annotations

import argparse
import sys
import wave
from pathlib import Path

import numpy as np

OUT = Path(__file__).resolve().parents[2] / "Assets" / "Audio" / "Beds"
TARGET_DB = -23.0
PEAK_LIMIT_DB = -3.0


class Clip:
    def __init__(self, name: str, seconds: int, rate: int, seed: int):
        self.name, self.seconds, self.rate = name, seconds, rate
        self.n = seconds * rate
        self.rng = np.random.default_rng(seed)
        self.freqs = np.fft.rfftfreq(self.n, 1.0 / rate)
        self.t = np.arange(self.n) / rate

    # ── periodic building blocks ──

    def noise(self, shape) -> np.ndarray:
        """Unit-RMS noise whose spectrum magnitude is shape(frequency)."""
        phase = self.rng.uniform(0.0, 2.0 * np.pi, self.freqs.size)
        spread = self.rng.rayleigh(1.0, self.freqs.size)
        magnitude = np.asarray(shape(np.maximum(self.freqs, 1e-3)), dtype=float) * spread
        magnitude[0] = 0.0
        return unit(np.fft.irfft(magnitude * np.exp(1j * phase), self.n))

    def filtered(self, x: np.ndarray, shape) -> np.ndarray:
        return np.fft.irfft(np.fft.rfft(x) * shape(np.maximum(self.freqs, 1e-3)), self.n)

    def slow(self, low: float, high: float) -> np.ndarray:
        """A slow random curve in 0..1 with movement between two frequencies (Hz)."""
        x = self.noise(lambda f: ((f >= low) & (f <= high)).astype(float))
        return 0.5 + 0.5 * np.tanh(1.2 * x)

    def tone(self, hertz: float, phase: float = 0.0, bend: np.ndarray | None = None) -> np.ndarray:
        """A sine whose frequency is rounded to a whole number of cycles per clip."""
        cycles = max(round(hertz * self.seconds), 1)
        angle = 2.0 * np.pi * cycles * self.t / self.seconds + phase
        return np.sin(angle if bend is None else angle + bend)

    def add(self, into: np.ndarray, at: float, event: np.ndarray, gain: float = 1.0) -> None:
        """Adds an event starting at `at` seconds, wrapping past the end to the start."""
        index = (int(at * self.rate) + np.arange(event.size)) % self.n
        np.add.at(into, index, gain * event)

    def seconds_axis(self, length: float) -> np.ndarray:
        return np.arange(int(length * self.rate)) / self.rate


def unit(x: np.ndarray) -> np.ndarray:
    return x / max(float(np.sqrt(np.mean(x * x))), 1e-12)


def band(low: float, high: float, order: float = 4.0):
    """A smooth band-pass magnitude."""
    return lambda f: 1.0 / np.sqrt(1.0 + (low / f) ** (2 * order)) / np.sqrt(1.0 + (f / high) ** (2 * order))


def peak(centre: float, q: float):
    """A resonance."""
    return lambda f: 1.0 / np.sqrt(1.0 + (q * (f / centre - centre / f)) ** 2)


# ── the clips ──


def wind(c: Clip) -> np.ndarray:
    """The steady wind: a dark, wide rush that breathes a little."""
    body = c.noise(lambda f: band(35, 900, 2)(f) / f**0.55)
    air = c.noise(lambda f: band(500, 3500, 2)(f) / f**0.5)
    return body * (0.8 + 0.2 * c.slow(0.05, 0.3)) + 0.22 * air * (0.6 + 0.4 * c.slow(0.05, 0.4))


def gusts(c: Clip) -> np.ndarray:
    """Gusts: swells with a hollow whistle around ridges and ropes that rises with them."""
    swell = 0.12 + 0.88 * c.slow(0.06, 0.22) ** 1.5
    out = 0.9 * c.noise(lambda f: band(120, 2200, 2)(f) / f**0.4) * swell
    for centre, q, gain in ((410, 9, 0.35), (640, 12, 0.28), (930, 14, 0.16)):
        whistle = c.noise(peak(centre, q))
        higher = c.noise(peak(centre * 1.12, q))
        out += gain * (whistle * (1.0 - swell) + higher * swell) * swell**1.3
    return out


def snowfall(c: Clip) -> np.ndarray:
    """Falling snow: a close, very soft hush with single flakes ticking on cloth."""
    out = c.noise(lambda f: band(900, 7000, 1.5)(f) / f**0.35) * (0.85 + 0.15 * c.slow(0.1, 0.6))
    ticks = np.zeros(c.n)
    axis = c.seconds_axis(0.012)
    for _ in range(26 * c.seconds):
        hertz = c.rng.uniform(1800, 5200)
        grain = c.rng.standard_normal(axis.size) * np.sin(2 * np.pi * hertz * axis) * np.exp(-axis / 0.0025)
        c.add(ticks, c.rng.uniform(0, c.seconds), grain, c.rng.exponential(0.5))
    return out + 0.35 * unit(ticks)


def rain(c: Clip) -> np.ndarray:
    """Rain on snow and roofs: a bright wash over many soft drops."""
    out = c.noise(lambda f: band(500, 9000, 1.5)(f) / f**0.25)
    drops = np.zeros(c.n)
    axis = c.seconds_axis(0.03)
    for _ in range(170 * c.seconds):
        hertz = c.rng.uniform(700, 3800)
        drop = np.sin(2 * np.pi * hertz * axis * (1 + 1.5 * axis)) * np.exp(-axis / c.rng.uniform(0.002, 0.007))
        c.add(drops, c.rng.uniform(0, c.seconds), drop, c.rng.exponential(0.4))
    return out + 0.8 * unit(c.filtered(drops, band(400, 8000, 1.5)))


# First three formants (Hz) of open and closed vowels.
VOWELS = ((730, 1090, 2440), (530, 1840, 2480), (270, 2290, 3010), (570, 840, 2410), (440, 1020, 2240), (300, 870, 2240))


def crowd(c: Clip) -> np.ndarray:
    """A murmuring crowd: many voices, each a buzzing source through moving vowel formants, talking
    in phrases with pauses. Too many to follow, so no word can be heard: none is there."""
    out = np.zeros(c.n)
    for voice in range(26):
        low_voice = voice % 2 == 0
        pitch = c.rng.uniform(95, 140) if low_voice else c.rng.uniform(175, 245)
        tract = 1.0 if low_voice else 1.16
        distance = c.rng.uniform(0.35, 1.0)
        at = c.rng.uniform(0, 1.5)
        while at < c.seconds:
            phrase = c.rng.uniform(0.8, 2.6)
            fall = c.rng.uniform(0.82, 0.95)
            end = at + phrase
            while at < end:
                length = c.rng.uniform(0.11, 0.24)
                axis = c.seconds_axis(length)
                hertz = pitch * (1 + (fall - 1) * (1 - (end - at) / phrase)) * c.rng.uniform(0.94, 1.08)
                formants = VOWELS[c.rng.integers(len(VOWELS))]
                syllable = np.zeros(axis.size)
                bend = 0.02 * np.sin(2 * np.pi * 5.2 * axis + c.rng.uniform(0, 6.28))
                for harmonic in range(1, int(3600 / hertz)):
                    f = harmonic * hertz
                    strength = sum(g * float(peak(tract * F, 7)(f)) for F, g in zip(formants, (1.0, 0.55, 0.3)))
                    syllable += strength / harmonic**0.6 * np.sin(2 * np.pi * f * (axis + bend / hertz) + harmonic)
                breath = c.rng.standard_normal(axis.size) * 0.05
                envelope = np.sin(np.pi * np.minimum(axis / length, 1.0)) ** 0.7
                c.add(out, at, (syllable + breath) * envelope, distance * c.rng.uniform(0.6, 1.1))
                at += length * c.rng.uniform(0.85, 1.15)
            at += c.rng.uniform(0.3, 2.2)
    room = c.filtered(out, band(160, 3200, 2))
    # Outdoors, over snow: soft and dull, with the general shuffle of people under it.
    return unit(c.filtered(room, lambda f: 1.0 / np.sqrt(1.0 + (f / 1500) ** 2))) + 0.12 * c.noise(band(200, 2500, 1.5))


def skis(c: Clip) -> np.ndarray:
    """Skis on snow: overlapping carved turns, a scrape that opens and closes, over a steady glide."""
    out = 0.35 * c.noise(lambda f: band(700, 5500, 1.5)(f) / f**0.4)
    turns = np.zeros(c.n)
    count = 11 * c.seconds
    for turn in range(count):
        length = c.rng.uniform(0.5, 1.3)
        axis = c.seconds_axis(length)
        spectrum = np.fft.rfft(c.rng.standard_normal(axis.size))
        f = np.maximum(np.fft.rfftfreq(axis.size, 1 / c.rate), 1e-3)
        centre = c.rng.uniform(1300, 3000)
        carve = np.fft.irfft(spectrum * (peak(centre, 0.9)(f) + 0.4 * band(250, 800, 2)(f)), axis.size)
        envelope = np.sin(np.pi * axis / length) ** 2 * (0.75 + 0.25 * np.sin(2 * np.pi * c.rng.uniform(18, 34) * axis))
        # Evenly spread with jitter: random starts leave holes that would pulse in a bed.
        at = c.seconds * (turn + c.rng.uniform(-0.5, 0.5)) / count
        c.add(turns, at % c.seconds, unit(carve) * envelope, c.rng.uniform(0.6, 1.0))
    return out + unit(turns)


def lift_motor(c: Clip) -> np.ndarray:
    """A 1950s drive: mains hum, the motor's turning, gear mesh and the big wheel's slow beat."""
    turning = 24.5
    wobble = 0.35 * c.tone(0.5) + 0.2 * c.tone(1.5, 1.1)
    out = 0.55 * c.tone(50, 0.3) + 0.9 * c.tone(100) + 0.35 * c.tone(200, 0.7) + 0.16 * c.tone(300, 1.9)
    for harmonic, gain in ((1, 0.5), (2, 0.6), (3, 0.25), (4, 0.3), (6, 0.14)):
        out += gain * c.tone(turning * harmonic, 0.6 * harmonic, wobble * harmonic * 0.3)
    mesh = c.tone(392, 0.2, wobble * 2.2) + 0.5 * c.tone(784, 1.3, wobble * 4.4)
    out += 0.26 * mesh * (0.8 + 0.2 * c.tone(turning / 4))
    grind = c.noise(lambda f: band(90, 1600, 1.5)(f) / f**0.5)
    return out * (0.93 + 0.07 * c.tone(0.75, 0.4)) + 0.7 * grind * (0.85 + 0.15 * c.tone(turning / 2))


def soft_roller(c: Clip, length: float, modes: tuple, decay: float) -> np.ndarray:
    """A damped roller pass over a rubber-lined sheave: soft attack, low warm modes, no sharp knock."""
    axis = c.seconds_axis(length)
    hit = 0.25 * c.rng.standard_normal(axis.size) * np.exp(-axis / 0.012)
    for i, mode in enumerate(modes):
        hit += np.sin(2 * np.pi * mode * c.rng.uniform(0.96, 1.04) * axis + c.rng.uniform(0, 6.28)) * np.exp(-axis / (decay / (1 + 0.4 * i))) / (1 + 0.8 * i)
    attack = np.minimum(axis / 0.008, 1.0) ** 2
    return hit * attack


def lift_sheaves(c: Clip) -> np.ndarray:
    """The rope over the tower wheels: a warm rolling rumble with soft, varied grip passes."""
    roll = c.noise(lambda f: band(65, 620, 2)(f) / f**0.45) * (0.85 + 0.15 * c.tone(5.5))
    strands = 0.10 * c.tone(148, 0.0, 0.5 * c.tone(1.0)) + 0.06 * c.tone(222, 1.0, 0.7 * c.tone(1.5))
    clacks = np.zeros(c.n)
    at = c.rng.uniform(1.2, 2.8)
    while at < c.seconds - 1.5:
        wheels = int(c.rng.integers(3, 6))
        step = c.rng.uniform(0.19, 0.26)
        for wheel in range(wheels):
            modes = (c.rng.uniform(145, 185), c.rng.uniform(310, 390), c.rng.uniform(520, 660))
            c.add(clacks, at + step * wheel + c.rng.uniform(-0.02, 0.02),
                  soft_roller(c, 0.22, modes, 0.045), c.rng.uniform(0.45, 0.9))
        at += c.rng.uniform(5.8, 8.2)
    return roll + strands + 0.22 * unit(c.filtered(clacks, band(90, 1400, 2)))


def lift_clatter(c: Clip) -> np.ndarray:
    """A station: bullwheel rumble with soft, varied carrier passes and subtle chair rattle."""
    out = np.zeros(c.n)
    at = c.rng.uniform(1.4, 3.0)
    while at < c.seconds - 2.2:
        c.add(out, at, soft_roller(c, 0.45, (140, 320, 640), 0.08), 0.5)  # the grip on the wheel
        knocks = int(c.rng.integers(4, 7))
        for knock in range(knocks):
            late = at + 0.38 + 0.26 * knock + c.rng.uniform(-0.06, 0.06)
            modes = (c.rng.uniform(280, 420), c.rng.uniform(680, 960), c.rng.uniform(1200, 1650))
            c.add(out, late, soft_roller(c, 0.22, modes, 0.04), 0.38 * 0.84**knock)
        c.add(out, at + 1.8 + c.rng.uniform(-0.15, 0.2), soft_roller(c, 0.35, (190, 440, 860), 0.065), 0.35)
        at += c.rng.uniform(6.8, 9.6)
    wheel = c.noise(lambda f: band(60, 460, 2)(f) / f**0.35) * (0.85 + 0.15 * c.tone(0.5))
    return wheel + 0.20 * unit(c.filtered(out, band(110, 2400, 1.5)))


def groomer(c: Clip) -> np.ndarray:
    """A tracked snow vehicle working in the distance: a slow six-cylinder engine and its tracks."""
    firing = 62.0
    load = 2.2 * (c.slow(0.05, 0.25) - 0.5)
    out = np.zeros(c.n)
    for harmonic, gain in ((0.5, 0.35), (1, 1.0), (1.5, 0.3), (2, 0.65), (3, 0.35), (4, 0.2), (5, 0.12)):
        out += gain * c.tone(firing * harmonic, 0.9 * harmonic, load * harmonic)
    exhaust = c.noise(lambda f: band(60, 500, 1.5)(f) / f**0.3) * (0.6 + 0.4 * c.tone(firing, 0.0, load))
    tracks = c.noise(band(300, 1500, 1.5)) * np.maximum(c.tone(9.0), 0.0) ** 3
    return out + 0.7 * exhaust + 0.2 * tracks


CLIPS = (
    # name, seconds, rate, seed, synthesiser
    ("Wind", 20, 16000, 1950, wind),
    ("Gusts", 24, 16000, 1951, gusts),
    ("Snowfall", 10, 24000, 1952, snowfall),
    ("Rain", 10, 24000, 1953, rain),
    ("Crowd", 20, 16000, 1954, crowd),
    ("Skis", 12, 24000, 1955, skis),
    ("LiftMotor", 8, 16000, 1956, lift_motor),
    ("LiftSheaves", 20, 16000, 1957, lift_sheaves),
    ("LiftClatter", 20, 16000, 1958, lift_clatter),
    ("Groomer", 12, 16000, 1959, groomer),
)


def finish(x: np.ndarray) -> np.ndarray:
    """No DC, TARGET_DB loud, and peaks rounded off (not cut) under PEAK_LIMIT_DB."""
    x = unit(x - np.mean(x))
    target = 10 ** (TARGET_DB / 20)
    gain = target
    # Rounding the peaks off takes loudness away, so the gain is raised until the result has it.
    for _ in range(100):
        out = rounded(x * gain)
        level = float(np.sqrt(np.mean(out * out)))
        if abs(level / target - 1) < 1e-5:
            return out
        gain *= target / level
    raise ValueError(f"{TARGET_DB} dB RMS cannot be reached with peaks under {PEAK_LIMIT_DB} dB")


def rounded(x: np.ndarray) -> np.ndarray:
    """Peaks above a knee bent under PEAK_LIMIT_DB; everything below the knee unchanged."""
    limit = 10 ** (PEAK_LIMIT_DB / 20)
    knee = 0.6 * limit
    over = np.abs(x) > knee
    out = x.copy()
    out[over] = np.sign(x[over]) * (knee + (limit - knee) * np.tanh((np.abs(x[over]) - knee) / (limit - knee)))
    return out


def decibels(value: float) -> float:
    return 20 * float(np.log10(max(value, 1e-9)))


def measure(path: Path) -> str:
    with wave.open(str(path), "rb") as clip:
        rate, n = clip.getframerate(), clip.getnframes()
        x = np.frombuffer(clip.readframes(n), dtype="<i2").astype(float) / 32768.0
    step = np.abs(np.diff(x))
    seam = abs(float(x[0] - x[-1])) / max(float(np.percentile(step, 99.9)), 1e-9)
    window = int(0.4 * rate)
    loud = np.sqrt(np.mean(x[: n // window * window].reshape(-1, window) ** 2, axis=1))
    power = np.abs(np.fft.rfft(x)) ** 2
    centroid = float(np.sum(np.fft.rfftfreq(n, 1 / rate) * power) / np.sum(power))
    return (
        f"{path.stem:<12} {n / rate:5.1f} s {rate:6d} Hz  rms {decibels(float(np.sqrt(np.mean(x * x)))):6.1f} dB  "
        f"peak {decibels(float(np.max(np.abs(x)))):5.1f} dB  400 ms range {decibels(float(loud.max() / loud.min())):4.1f} dB  "
        f"centroid {centroid:6.0f} Hz  seam {seam:4.2f} of a loud step"
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true", help="measure the clips on disk, write nothing")
    options = parser.parse_args()
    OUT.mkdir(parents=True, exist_ok=True)
    for name, seconds, rate, seed, synthesise in CLIPS:
        path = OUT / f"{name}.wav"
        if not options.check:
            samples = finish(synthesise(Clip(name, seconds, rate, seed)))
            with wave.open(str(path), "wb") as clip:
                clip.setnchannels(1)
                clip.setsampwidth(2)
                clip.setframerate(rate)
                clip.writeframes(np.round(samples * 32767).astype("<i2").tobytes())
        print(measure(path))
    return 0


if __name__ == "__main__":
    sys.exit(main())
