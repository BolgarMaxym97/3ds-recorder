"""The HOME Menu banner's sound, synthesised (no samples): 16-bit mono WAV, under 3 s.

A camera's shutter and a two-note glass chime rising out of it, in a small room.

    python3 tools/banner3d/sounds.py OUT.wav
"""

from __future__ import annotations

import math
import random
import struct
import sys
import wave
from pathlib import Path

RATE = 32000
PEAK = 0.6
TAU = 2 * math.pi
A4 = 440.0


def note(name: str) -> float:
    """'E5' -> its frequency."""
    steps = {"C": -9, "D": -7, "E": -5, "F": -4, "G": -2, "A": 0, "B": 2}
    semi = steps[name[0]] + name.count("#") + 12 * (int(name[-1]) - 4)
    return A4 * 2 ** (semi / 12)


class Track:
    def __init__(self, seconds: float) -> None:
        self.dry = [0.0] * int(seconds * RATE)
        self.wet = [0.0] * len(self.dry)      # goes to the room as well
        self.rnd = random.Random(7)

    def add(self, start: float, dur: float, fn, room: float = 0.3) -> None:
        at = int(start * RATE)
        for i in range(max(0, min(int(dur * RATE), len(self.dry) - at))):
            s = fn(i / RATE)
            self.dry[at + i] += s
            self.wet[at + i] += s * room

    def partials(self, start: float, freq: float, level: float, parts, attack: float, room: float) -> None:
        """Sines at freq * ratio, each with its own level and decay (1/s)."""
        parts = [p for p in parts if p[0] * freq < RATE * 0.45]
        longest = 6.0 / min(p[2] for p in parts)

        def fn(t: float) -> float:
            return level * min(1.0, t / attack) * sum(a * math.exp(-d * t) * math.sin(TAU * freq * r * t) for r, a, d in parts)
        self.add(start, longest, fn, room)

    def glass(self, start: float, n: str, level: float) -> None:
        """A soft bell: slightly detuned pairs shimmer."""
        self.partials(start, note(n), level, ((1, 0.6, 3.0), (1.003, 0.4, 3.2), (2.002, 0.2, 5), (3.01, 0.09, 8), (5.4, 0.03, 18)), 0.004, 0.5)

    def pad(self, start: float, dur: float, names, level: float) -> None:
        """A warm chord under the chime."""
        fs = [(note(n) * d) for n in names for d in (0.998, 1.002)]
        ph = [self.rnd.random() for _ in fs]

        def fn(t: float) -> float:
            s = 0.0
            for i, f in enumerate(fs):
                ph[i] += f / RATE
                a = TAU * ph[i]
                s += math.sin(a) + 0.28 * math.sin(2 * a) + 0.1 * math.sin(3 * a)
            return level * s / len(fs) * min(1.0, t / 0.12) * min(1.0, (dur - t) / 0.7) ** 2
        self.add(start, dur, fn, 0.4)

    def air(self, start: float, dur: float, level: float, low: float, high: float, shape) -> None:
        """Noise between two corners, its loudness shape(t)."""
        a, b = (1 - math.exp(-TAU * f / RATE) for f in (high, low))
        s = [0.0] * 4

        def fn(t: float) -> float:
            s[0] += a * (self.rnd.uniform(-1, 1) - s[0])
            s[1] += a * (s[0] - s[1])
            s[2] += b * (s[1] - s[2])
            return level * (s[1] - s[2]) * shape(t)
        self.add(start, dur, fn, 0.25)

    def shutter(self, start: float, level: float) -> None:
        """A camera's shutter: the curtain opens, and closes a moment later."""
        for dt, k in ((0.0, 1.0), (0.075, 0.75)):
            self.air(start + dt, 0.05, level * k * 2.2, 900, 5200, lambda t: min(1.0, t / 0.001) * math.exp(-95 * t))
            self.partials(start + dt, 235, level * k * 0.45, ((1, 1, 60), (2.7, 0.4, 90)), 0.001, 0.2)

    def room(self) -> list[float]:
        """A small room: four damped echoes in parallel, two all-passes to blur them."""
        out = [0.0] * len(self.wet)
        for ms, back in ((29.7, 0.74), (37.1, 0.72), (41.1, 0.70), (43.7, 0.68)):
            size = int(ms * RATE / 1000)
            line, low = [0.0] * size, 0.0
            for i, s in enumerate(self.wet):
                y = line[i % size]
                low += 0.55 * (y - low)
                line[i % size] = s + back * low
                out[i] += y * 0.25
        for ms in (5.0, 1.7):
            size = int(ms * RATE / 1000)
            line = [0.0] * size
            for i, s in enumerate(out):
                y = line[i % size]
                line[i % size] = s + 0.6 * y
                out[i] = y - 0.6 * line[i % size]
        return out

    def save(self, path: Path) -> None:
        mix = [d + w for d, w in zip(self.dry, self.room())]
        # under ~140 Hz the console's speakers only buzz
        k, low = 1 - math.exp(-TAU * 140 / RATE), 0.0
        for i, s in enumerate(mix):
            low += k * (s - low)
            mix[i] = s - low
        tail = int(0.25 * RATE)
        for i in range(tail):
            mix[-1 - i] *= (i / tail) ** 1.5
        top = max(abs(s) for s in mix)
        mix = [math.tanh(1.4 * s / top) / math.tanh(1.4) * PEAK for s in mix]
        with wave.open(str(path), "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(RATE)
            w.writeframes(b"".join(struct.pack("<h", round(s * 32767)) for s in mix))
        rms = math.sqrt(sum(s * s for s in mix) / len(mix))
        print(f"{path.name}: {len(mix) / RATE:.2f} s, rms {20 * math.log10(rms):.1f} dB")


def shutter() -> Track:
    """A shutter, and a two-note glass chime rising out of it."""
    t = Track(2.3)
    t.shutter(0.02, 0.22)
    t.glass(0.2, "E5", 0.30)
    t.glass(0.36, "B5", 0.32)
    t.pad(0.2, 1.9, ("E4", "B4"), 0.09)
    return t


if __name__ == "__main__":
    shutter().save(Path(sys.argv[1]))
