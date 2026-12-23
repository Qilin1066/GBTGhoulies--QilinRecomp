#!/usr/bin/env python3
"""Measures how much the projected shadows flicker over consecutive frames.

    python3 tools/check/shadow_flicker.py WITH WITHOUT [--csv FILE] [--worst DIR]

WITH and WITHOUT are two --dump-frames folders of one run made twice, the
second with QILIN_FLOOR_PROJECTIONS=off. With --virtual-rate N (or
--virtual-time) the game goes the same way both times, so what differs between
two frames of one number is the shadows and pools of light alone:

    qilin_run GAME --headless --virtual-rate 60 --data-dir A --visit challenges_mindthepots/150
        --press "scene:30:lu/60" --dump-frames WITH --dump-scene 60/30

A pixel blinks when its shadow changes by more than --step from one
frame to the next and most of that is undone in the frame after. A shadow that
moves passes over a pixel once and doesn't count. The total's jumps show a
whole shadow that comes and goes. Needs Pillow and NumPy.
"""
import argparse
import pathlib
import sys

try:
    import numpy as np
    from PIL import Image
except ImportError:
    sys.exit("shadow_flicker.py needs Pillow and NumPy (pip install pillow numpy)")


DARKEST = 32  # of 255: a level's rounding is 8 of 255 there


def luminance(path):
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.float32) @ np.array([0.299, 0.587, 0.114], dtype=np.float32)


def darkness(with_shadows, without):
    """The share of each pixel's light the shadows take, 0 to 255 (below 0: a pool of light adds).

    A share, not the difference: under a moving camera the floor's own pattern
    passes below a shadow, and the difference goes up and down with it. Where
    the floor is nearly black there's no telling."""
    return np.where(without >= DARKEST, 255 * (without - with_shadows) / np.maximum(without, DARKEST), 0)


def blinks(before, now, after, step):
    """The pixels that jump at `now` and jump back after it."""
    there, back = now - before, after - now
    return (np.abs(there) > step) & (there * back < 0) & (np.abs(back) > np.abs(there) / 2)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("with_shadows", type=pathlib.Path)
    p.add_argument("without", type=pathlib.Path)
    p.add_argument("--step", type=float, default=20, help="how much of a pixel's light, of 255, its shadow must change by (20)")
    p.add_argument("--csv", type=pathlib.Path, help="every frame's figures")
    p.add_argument("--worst", type=pathlib.Path, help="a folder for pictures of the frame that blinks most: the frame, blinking pixels red")
    a = p.parse_args()
    if a.step <= 0:
        p.error("--step must be above 0")
    names = sorted(f.name for f in a.with_shadows.glob("frame_*.png") if (a.without / f.name).is_file())
    if len(names) < 3:
        sys.exit("fewer than three frames of the same number in both folders")
    if any(int(y[6:-4]) != int(x[6:-4]) + 1 for x, y in zip(names, names[1:])):
        sys.exit("the frames aren't consecutive: dump every one (no --dump-every)")
    rows, last, worst = [], [], (0, None, None)
    for name in names:
        # How much darker (above zero) or lighter the shadows make each pixel.
        try:
            last = last[-2:] + [darkness(luminance(a.with_shadows / name), luminance(a.without / name))]
        except OSError:  # a run stopped from outside leaves its last pictures cut off
            print(f"{name} is cut off: measured up to there")
            break
        layer = last[-1]
        row = {"frame": name[6:-4], "covered": int((np.abs(layer) > a.step).sum()), "dark": float(layer.sum()), "blinking": 0}
        rows.append(row)
        if len(last) == 3:
            mask = blinks(*last, a.step)
            rows[-2]["blinking"] = int(mask.sum())
            if mask.sum() > worst[0]:
                worst = (int(mask.sum()), names[len(rows) - 2], mask)
    if len(rows) < 3:
        sys.exit("fewer than three whole frames")
    if not any(r["covered"] for r in rows):
        sys.exit("no shadow in any frame: nothing was measured (is WITHOUT made with QILIN_FLOOR_PROJECTIONS=off?)")
    inner = rows[1:-1]
    covered = sum(r["covered"] for r in inner)
    dark = np.array([r["dark"] for r in rows])
    jumps = np.diff(dark)
    # A total that goes up and back down, as a share of the average total.
    undone = np.where(jumps[:-1] * jumps[1:] < 0, np.minimum(np.abs(jumps[:-1]), np.abs(jumps[1:])), 0)
    level = float(np.abs(dark).mean()) or 1.0
    print(f"{len(rows)} frames, {covered // max(len(inner), 1)} shadowed pixels a frame")
    print(f"blinking: {100 * sum(r['blinking'] for r in inner) / max(covered, 1):.3f}% of the shadowed pixels, at most {worst[0]} in a frame ({worst[1]})")
    print(f"the shadows' total goes up and back by {100 * undone.mean() / level:.3f}% a frame, at most {100 * undone.max() / level:.3f}%")
    if a.csv:
        a.csv.write_text("frame,covered,dark,blinking\n" + "".join(f"{r['frame']},{r['covered']},{r['dark']:.0f},{r['blinking']}\n" for r in rows))
    if a.worst and worst[1]:
        a.worst.mkdir(parents=True, exist_ok=True)
        picture = np.array(Image.open(a.with_shadows / worst[1]).convert("RGB"))
        picture[worst[2]] = (255, 0, 0)
        Image.fromarray(picture).save(a.worst / worst[1])


if __name__ == "__main__":
    main()
