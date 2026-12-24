#!/usr/bin/env python3
"""Looks for faults of a single moment in a recording of the game's sound.

    python3 tools/check/sound_steps.py SOUND.wav [--log SOUNDS.tsv] [--worst N]

SOUND.wav is what --dump-audio or --dump-heard wrote (16 bits, any number of
channels), SOUNDS.tsv the same run's --log-sounds:

    qilin_run GAME --headless --virtual-rate 60 --data-dir A --visit chapter1_scene3_1/500
        --play 10 --dump-audio SOUND.wav --log-sounds SOUNDS.tsv

It lists
  steps   two neighbouring samples much further apart than any others within
          10 ms before and after: a wave cut off, begun or changed at once;
  gaps    at least 0.3 ms of exact silence with sound right before and after it;
  full    samples in a row at full scale.
With the log each has the voices that started, ended, paused or went on there, else those
that were playing. A step may be the disc's own: compare the wave by itself.
One the mixing makes begins with one of the mixer's blocks of 32 frames (marked
"edge"), as one in 32 of the others does by chance.
Needs nothing but Python.
"""
import argparse
import array
import sys
import wave

BLOCK = 32          # frames, the mixer's own step
AROUND = 15         # blocks to each side a step is held against (10 ms)
DELAY = 72          # frames the stereo fold's limiter holds the sound back (5.1 isn't folded)


def read(path):
    with wave.open(path, "rb") as w:
        if w.getsampwidth() != 2:
            sys.exit(f"{path}: not 16 bits a sample")
        x = array.array("h", w.readframes(w.getnframes()))
        if sys.byteorder == "big":
            x.byteswap()
        return w.getframerate(), [x[c :: w.getnchannels()] for c in range(w.getnchannels())]


def steps(x, least, times):
    """(frame, size, how many times the largest other one nearby) of each step, a frame being the first sample after it."""
    d = array.array("i", (abs(b - a) for a, b in zip(x, x[1:])))
    top = [max(d[k : k + BLOCK]) for k in range(0, len(d), BLOCK)]
    found = []
    for k, size in enumerate(top):
        if size < least:
            continue
        near = top[max(0, k - AROUND) : k] + top[k + 1 : k + 1 + AROUND]
        # (A block next to it may hold the step's other half; one that is as large is another sound's.)
        if near and size < times * max(near):
            continue
        block = d[k * BLOCK : (k + 1) * BLOCK]
        at = block.index(size)
        rest = max((v for i, v in enumerate(block) if abs(i - at) > 1), default=0)
        other = max([rest] + near + [1])
        if size >= times * other:
            found.append((k * BLOCK + at + 1, size, size / other))
    return found


def runs(x, wanted, least):
    """(first frame, length) of each run of at least `least` samples for which wanted(sample)."""
    found, start = [], None
    for i, v in enumerate(x):
        if wanted(v):
            if start is None:
                start = i
        elif start is not None:
            if i - start >= least:
                found.append((start, i - start))
            start = None
    if start is not None and len(x) - start >= least:
        found.append((start, len(x) - start))
    return found


def gaps(x, least, loud):
    found = []
    for at, n in runs(x, lambda v: v == 0, least):
        before, after = x[max(0, at - BLOCK) : at], x[at + n : at + n + BLOCK]
        if before and after and max(map(abs, before)) >= loud and max(map(abs, after)) >= loud:
            found.append((at, n))
    return found


def read_log(path):
    sounds = []
    with open(path, encoding="utf-8", errors="replace") as f:
        head = f.readline().rstrip("\n").split("\t")
        for line in f:
            row = dict(zip(head, line.rstrip("\n").split("\t")))
            if row["what"] == "sound":
                row["from"], row["to"] = float(row["from"]), float(row["to"])
                stands = row.get("stands", "-")
                row["stands"] = [tuple(float(x) if x else row["to"] for x in s.split("-")) for s in stands.split(",")] if stands != "-" else []
                sounds.append(row)
    return sounds


def who(sounds, t):
    """The voices that started, ended, paused or went on within 2 ms of t, else the loudest that were playing."""
    name = lambda s: s["name"] or s["kind"] + " " + s["wave"]
    near = [f"{name(s)} starts" for s in sounds if abs(s["from"] - t) < 0.002]
    near += [f"{name(s)} {s['ended']} at {s['end level']}" for s in sounds if abs(s["to"] - t) < 0.002]
    near += [f"{name(s)} falls silent (paused or out of data)" for s in sounds if any(abs(a - t) < 0.002 for a, _ in s["stands"])]
    near += [f"{name(s)} goes on" for s in sounds if any(abs(b - t) < 0.002 and b < s["to"] for _, b in s["stands"])]
    if near:
        return "; ".join(near)
    on = sorted((s for s in sounds if s["from"] < t < s["to"] and not any(a < t < b for a, b in s["stands"])), key=lambda s: -float(s["loudest"]))
    return "during " + ", ".join(name(s) for s in on[:4]) if on else "nothing playing"


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("sound")
    p.add_argument("--log")
    p.add_argument("--worst", type=int, default=40, help="how many steps to list, the largest first (40)")
    p.add_argument("--least", type=float, default=0.01, help="the smallest step looked at, of full scale (0.01)")
    p.add_argument("--times", type=float, default=4.0, help="how many times the largest other one nearby (4)")
    a = p.parse_args()
    rate, channels = read(a.sound)
    sounds = read_log(a.log) if a.log else []
    print(f"{len(channels[0]) / rate:.2f} s, {len(channels)} channels")
    delay = DELAY if len(channels) == 2 else 0
    by_frame = {}
    for c, x in enumerate(channels):
        for at, size, times in steps(x, int(a.least * 32768), a.times):
            if at not in by_frame or by_frame[at][0] < size:
                by_frame[at] = (size, times, c)
    edge = {at for at in by_frame if (at - delay) % BLOCK == 0}
    print(f"steps: {len(by_frame)}, {len(edge)} of them at a block's edge")
    for at, (size, times, c) in sorted(sorted(by_frame.items(), key=lambda s: -s[1][0])[: a.worst]):
        print(f"  {at / rate:9.4f} s  {size / 32768:.3f}  {times:5.1f} times  {'edge' if at in edge else '    '}  channel {c}  {who(sounds, (at - delay) / rate) if sounds else ''}")
    for c, x in enumerate(channels):
        for at, n in gaps(x, int(rate * 0.0003), 0.005 * 32768):
            print(f"gap: {at / rate:9.4f} s  {1000 * n / rate:.2f} ms  channel {c}  {who(sounds, (at - delay) / rate) if sounds else ''}")
        full = runs(x, lambda v: v >= 32767 or v <= -32767, 2)
        print(f"full: channel {c}: {len(full)} runs" + "".join(f", {at / rate:.4f} s ({n})" for at, n in full[:10]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
