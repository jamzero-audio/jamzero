#!/usr/bin/env python3
"""Sets the timing of a sequence file (.seq) on its audio file: writes its 'tempo' and 'bar N at SECONDS' lines, the rest is kept.

  python3 tools/song_sync.py sequences/song.seq --audio song.mp3 [--first SECONDS] [--follow]

Needs numpy and ffmpeg. The attacks of the whole file give the tempo and the sixteenth grid; the first bar is the line of that grid
nearest to --first (about where it starts, to half a sixteenth) or to the time already in the file. --follow writes a time every 4
bars, for a recording whose tempo moves. Times are those of JamZero's player, which keeps the encoder's silence at the start."""
import argparse, re, subprocess, sys
import numpy as np

SR, HOP, N = 44100, 64, 512
LATE = .009  # how late the attacks put the grid: measured on one song against the steps of its guitar, ASSUMED elsewhere (then set offset by ear)


def load(path):  # mono at SR, nothing skipped at the start, as the player decodes it
    r = subprocess.run(["ffmpeg", "-v", "error", "-flags2", "+skip_manual", "-i", path, "-ac", "1", "-ar", str(SR), "-f", "f32le", "-"],
                       stdin=subprocess.DEVNULL, capture_output=True)
    if r.returncode or not r.stdout: sys.exit("cannot read %s: %s" % (path, r.stderr.decode(errors="replace").strip()))
    return np.frombuffer(r.stdout, np.float32)


def attacks(x):  # time and strength of what starts (spectral flux)
    f = np.lib.stride_tricks.sliding_window_view(np.pad(x, N // 2), N)[::HOP] * np.hanning(N).astype(np.float32)
    m = np.log1p(100 * np.abs(np.fft.rfft(f, axis=1))); v = np.r_[0, np.maximum(np.diff(m, axis=0), 0).sum(1)]
    return np.arange(len(v)) * HOP / SR, v - np.convolve(v, np.ones(800) / 800, "same")


def phase(t, g, step):  # offset of the grid of that step, and how well it fits (0 to 1)
    z = (g * np.exp(-2j * np.pi * t / step)).sum()
    return (-np.angle(z) / 2 / np.pi) % 1 * step, abs(z) / np.abs(g).sum()


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("sequence"); a.add_argument("--audio", required=True); a.add_argument("--first", type=float, help="about when bar 1 starts (s)")
    a.add_argument("--tempo", type=float, help="about the tempo (BPM), else the one in the file"); a.add_argument("--follow", action="store_true"); a.add_argument("--dry-run", action="store_true")
    o = a.parse_args(); text = open(o.sequence, encoding="ascii").read()
    old = lambda k, d: float(m.group(1)) if (m := re.search(k, text, re.M)) else d
    near = o.tempo or old(r"^\s*tempo\s+([\d.]+)", None); first = o.first if o.first is not None else old(r"^\s*bar\s+1\s+at\s+([\d.]+)", None); per_bar = int(old(r"^\s*steps\s+(\d+)", 16))
    if near is None or first is None: sys.exit("give --tempo and --first (about), or have them in the file")
    t, g = attacks(load(o.audio))
    tempos = np.arange(near - 1.5, near + 1.5, .002); fit = [phase(t, g, 15 / b)[1] for b in tempos]; tempo = tempos[int(np.argmax(fit))]
    step = 15 / tempo; p, q = phase(t, g, step); p -= LATE
    bar1 = p + round((first - p) / step) * step
    if bar1 < 0: bar1 += step
    print("tempo %.3f BPM, bar 1 at %.4f s, fit %.2f" % (tempo, bar1, q))
    drift = []
    for s in np.arange(0, t[-1] - 10, 10):
        m = (t >= s) & (t < s + 20); d, c = phase(t[m], g[m], step); d = (d - LATE - p + step / 2) % step - step / 2; drift.append((s + 10, d, c))
    good = [(s, d) for s, d, c in drift if c > .6 * np.median([c for *_, c in drift])]
    print("distance to that grid, ms, every 10 s: " + " ".join("%+.0f" % (d * 1e3) for _, d in good))
    worst = max(abs(d) for _, d in good)
    if worst > .012 and not o.follow: print("the tempo moves: try --follow")
    lines = ["tempo %.3f" % tempo, "bar 1 at %.4f" % bar1]
    if o.follow:
        c, d = np.array(good).T; bar = step * per_bar; last = 0
        lines = lines[:1]
        for b in range(0, int((t[-1] - bar1) / bar), 4): lines.append("bar %d at %.4f" % (b + 1, bar1 + b * bar + np.interp(bar1 + b * bar, c, d)))
    kept = [l for l in text.splitlines() if not re.match(r"\s*(tempo|bar)\s", l)]
    at = next((i + 1 for i, l in enumerate(kept) if re.match(r"\s*file\s", l)), 0)
    if not o.dry_run: open(o.sequence, "w", encoding="ascii").write("\n".join(kept[:at] + lines + kept[at:]) + "\n")


if __name__ == "__main__":
    main()
