#!/usr/bin/env python3
"""Finds the 16-step octave patterns (-12 / 0 / +12) of a pitch sequencer in a recording of power chords or single notes.

  python3 tools/pitch_patterns.py "guitar.wav" [--steps 16] [--max-patterns 5] [--csv out.csv]

Needs numpy and ffmpeg. How: a tempo grid that follows the playing, the chord of each bar, then for each step which harmonics
are there. With u = half the root, a chord has all the multiples of u, one octave up only the even ones, one octave down also the
halves. The bars are then grouped by what their steps look like; no pattern is given in advance."""
import argparse, subprocess, sys
import numpy as np

SR = 24000
NAMES = "C Db D Eb E F Gb G Ab A Bb B".split()
A_C1 = 32.703  # Hz


def load(path):  # left, right at SR
    r = subprocess.run(["ffmpeg", "-v", "error", "-i", path, "-ac", "2", "-ar", str(SR), "-f", "f32le", "-"],
                       stdin=subprocess.DEVNULL, capture_output=True)
    if r.returncode or not r.stdout:
        sys.exit("cannot read %s: %s" % (path, r.stderr.decode(errors="replace").strip()))
    return np.frombuffer(r.stdout, np.float32).reshape(-1, 2)


def onset_strength(x, hop=60, n=480):  # spectral flux, its own level evened out
    f = np.lib.stride_tricks.sliding_window_view(np.pad(x, n // 2), n)[::hop] * np.hanning(n)
    m = np.log1p(100 * np.abs(np.fft.rfft(f, axis=1)))
    v = np.r_[0, np.maximum(np.diff(m, axis=0), 0).sum(1)]
    g = v - np.convolve(v, np.ones(400) / 400, "same")
    return np.arange(len(v)) * hop / SR, g / (np.sqrt(np.convolve(g * g, np.ones(1600) / 1600, "same")) + 1)


def step_grid(x, tempo):  # time of every 16th note, following slow drifts of the tempo
    t, g = onset_strength(x)
    if not tempo:
        s = np.abs(np.fft.rfft(g * np.hanning(len(g)), 2 ** 20)); f = np.fft.rfftfreq(2 ** 20, t[1]); s[(f < 5) | (f > 12)] = 0
        tempo = 15 * f[s.argmax()]
    p = 15 / tempo; k = 60; c = np.arange(0, t[-1], 1.0); e = []
    for s in c:
        m = np.abs(t - s) < 3
        h = np.histogram(t[m] / p % 1, k, (0, 1), weights=g[m] * np.hanning(m.sum()))[0]
        h = np.roll(h, 1) / 2 + h + np.roll(h, -1) / 2; e.append(h / (np.abs(h).max() + 1e-6))
    d = np.abs(np.arange(k)[:, None] - np.arange(k)); cost = .02 * np.minimum(d, k - d) ** 2
    best, back = e[0], []
    for h in e[1:]:
        q = best[None] - cost; back.append(q.argmax(1)); best = q.max(1) + h
    path = [best.argmax()]
    for b in back[::-1]: path.append(b[path[-1]])
    ph = np.unwrap(np.array(path[::-1]) / k * 2 * np.pi) / 2 / np.pi
    ph -= np.round(ph[0])  # the first step is the one nearest the start of the file
    n = np.arange(int(t[-1] / p) - 2)
    return tempo, (n + np.interp(n * p, c, ph)) * p


class Spectra:  # magnitude of both channels around a point of the grid
    N, NF = int(.11 * SR), 2 ** 15

    def __init__(self, x, on):
        self.x = np.pad((x[:, 0] + x[:, 1]) / 2, self.N), np.pad((x[:, 0] - x[:, 1]) / 2, self.N); self.on = on; self.w = np.hanning(self.N)

    def at(self, s):
        i = int(np.interp(s, np.arange(len(self.on)), self.on) * SR) + self.N // 2
        return [np.abs(np.fft.rfft(v[i:i + self.N] * self.w, self.NF)) for v in self.x]


def peaks(a, f):  # dB of the highest bin around each frequency
    i = np.round(np.asarray(f) * Spectra.NF / SR).astype(int)
    return 20 * np.log10(np.max([a[i + d] for d in range(-2, 3)], 0) + .02)


def harmonics(a, root):  # mean level of the even, odd and half multiples of u
    u = A_C1 * 2 ** ((root - 12) / 12); m = int(2200 / u)
    return [peaks(a, np.arange(s, m, d) * u).mean() for s, d in ((2, 2), (3, 2), (2.5, 1))]


def chord_score(p, r):  # root, fifth, their octaves and the difference tone
    return p[r] + p[r + 7] + .7 * p[r - 12] + .5 * p[r + 12] + .5 * p[r + 19]


def find_bars(steps, n):  # first step of the bars: where the spectrum changes most
    d = np.r_[0, np.linalg.norm(np.diff(steps[:, 12:48], axis=0), axis=1)]
    w = [np.linalg.norm(steps[b:b + n].mean(0) - steps[b - n:b].mean(0)) if n <= b <= len(steps) - n else 0 for b in range(len(steps))]
    return int(np.argmax([np.mean(np.asarray(w)[o::n]) for o in range(n)])), d


def features(sp, b0, root, n):  # bars x steps x (odd, half): how much each family stands out, against the rest of the bar
    v = np.zeros((len(root), n, 2))
    for b, r in enumerate(root):
        for k in range(n):
            s = b0 + b * n + k; spec = [a for q in (.4, .6) for a in sp.at(s + q)]
            h = np.mean([harmonics(a, r) for a in spec], 0)
            if k >= n - 3 and b + 1 < len(root):  # the next chord is often played early
                g = np.mean([harmonics(a, root[b + 1]) for a in spec], 0)
                if g[0] > h[0]: h = g
            v[b, k] = h[1] - h[0], h[2] - h[0]
        v[b] = np.clip(v[b] - np.median(v[b], 0), -12, 8)
    return v


def classify(f, k, rng, tries=60, iters=60):  # mixture of k patterns: log likelihood, pattern means, weights, spread
    x = f.reshape(len(f), -1); best = None
    for _ in range(tries):
        mu = x[rng.choice(len(x), k, replace=False)] * .7; w = np.ones(k) / k; s2 = np.full(x.shape[1], x.var())
        for _ in range(iters):
            l = np.log(w) - .5 * (((x[:, None] - mu) ** 2) / s2 + np.log(2 * np.pi * s2)).sum(2)
            t = np.logaddexp.reduce(l, 1); p = np.exp(l - t[:, None]); c = p.sum(0) + 1e-9
            mu = p.T @ x / (c[:, None] + 2); w = np.maximum(c / c.sum(), 1e-4)
            s2 = np.maximum((p[..., None] * (x[:, None] - mu) ** 2).sum((0, 1)) / len(x), 1)
        if best is None or t.sum() > best[0]: best = t.sum(), mu, w, s2
    return best


def likelihood(f, m):
    x = f.reshape(len(f), -1); _, mu, w, s2 = m
    return np.log(w) - .5 * (((x[:, None] - mu) ** 2) / s2 + np.log(2 * np.pi * s2)).sum(2)


LOW, SAME, HIGH = 0, 1, 2
TEXT = {LOW: "-12", SAME: "0", HIGH: "+12"}
STATES = np.array([[1.0, 2.6], [0.4, -0.8], [-5.0, -2.7]])  # usual (odd, half) levels of the three, dB; the fit scales them per bar


def read_steps(m):  # the state of each step of an averaged pattern
    return [HIGH if o < -2.5 else LOW if h > 1.7 else SAME for o, h in m]


def find_cell(m, n, w):  # shortest cell that repeats in a pattern: (length, states)
    best = None
    for l in range(2, n + 1):
        c = np.array([np.average(m[i::l], axis=0, weights=w[i::l]) for i in range(l)])
        r = (((m - c[np.arange(n) % l]) ** 2).sum(1) * w).sum() / w.sum() / 2
        s = 2 * n * np.log(r + .3) + 2 * l * np.log(2 * n)  # fit against the number of free steps
        if best is None or s < best[0]: best = s, l, read_steps(c)
    return best[1], best[2]


def bar_scores(v, patterns, w):  # how well each pattern explains a bar: 1 = exactly, 0 = not at all
    t = STATES[np.array(patterns)]; x = v - np.average(v, axis=0, weights=w); out = []
    for p in t:
        p = p - np.average(p, axis=0, weights=w); out.append((w[:, None] * x * p).sum() / np.sqrt((w[:, None] * x * x).sum() * (w[:, None] * p * p).sum() + 1e-9))
    return np.array(out)


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("file"); a.add_argument("--tempo", type=float, help="BPM (found when absent)")
    a.add_argument("--steps", type=int, default=16, help="16th notes in a bar"); a.add_argument("--max-patterns", type=int, default=5)
    a.add_argument("--cycle", type=int, default=4, help="bars of the chord cycle, averaged per --section")
    a.add_argument("--section", action="append", default=[], metavar="FIRST-LAST", help="bars to average over the cycle (several allowed)")
    a.add_argument("--csv", help="also write the bars to this file")
    o = a.parse_args(); n = o.steps; rng = np.random.default_rng(1)
    x = load(o.file); tempo, on = step_grid(x.mean(1), o.tempo); sp = Spectra(x, on)
    semis = A_C1 * 2 ** (np.arange(64) / 12)
    spec = np.array([np.mean([peaks(s, semis) for s in sp.at(k + .5)], 0) for k in range(len(on) - 1)])
    b0, _ = find_bars(spec, n); nb = (len(on) - 1 - b0) // n; power = 10 ** (spec / 10)
    level = 10 * np.log10(np.array([power[b0 + b * n:b0 + (b + 1) * n].sum(1).mean() for b in range(nb)]) + 1e-9)
    while nb > 1 and level[nb - 1] < level.max() - 20: nb -= 1  # the silence at the end
    root = []
    for b in range(nb):
        p = 10 * np.log10(power[b0 + b * n:b0 + (b + 1) * n - 3].mean(0)); root.append(24 + int(np.argmax([chord_score(p, r) for r in range(24, 36)])))
    f = features(sp, b0, root, n); w = np.ones(n); w[-2:] = .3  # the last steps often hold the next chord already

    # 1. nothing assumed: groups of bars that look alike; the one with the sharpest steps gives the pattern
    k = min(3, o.max_patterns, nb); m = classify(f, k, rng); means = m[1].reshape(k, n, 2); lab = likelihood(f, m).argmax(1)
    g = max((j for j in range(k) if (lab == j).sum() >= 3), key=lambda j: means[j][:, 0].std()); mean = f[lab == g].mean(0)
    length, cell = find_cell(mean, n, w)
    print("tempo %.2f BPM, %d bars of %d steps, the first at %.2f s" % (tempo, nb, n, on[b0]))
    print("sharpest group: %d bars; its steps repeat every %d: %s" % ((lab == g).sum(), length, " ".join(TEXT[c] for c in cell)))

    # 2. the same cell started on each of its steps: which start does each bar have (A = the most heard)
    starts = {}
    for s in range(length): starts.setdefault(tuple(cell[(s + i) % length] for i in range(n)), s)
    pats = list(starts); sc = np.array([bar_scores(v, pats, w) for v in f]); win = sc.argmax(1); q = np.sort(sc, 1)
    sure = (q[:, -1] > .45) & (q[:, -1] - q[:, -2] > .12) if len(pats) > 1 else q[:, -1] > .45
    count = [int((sure & (win == i)).sum()) for i in range(len(pats))]
    keep = [i for i in np.argsort(count)[::-1] if count[i] >= max(3, .04 * sure.sum())][:o.max_patterns]
    name = {i: chr(65 + j) for j, i in enumerate(keep)}
    print("\npatterns (bars read with confidence: %d of %d)" % (sure.sum(), nb))
    for i in keep: print("  %s  %2d bars  %s" % (name[i], count[i], " ".join("%3s" % TEXT[c] for c in pats[i])))
    lost = [(starts[pats[i]], count[i]) for i in range(len(pats)) if i not in keep]
    if lost: print("  starts tried and not kept (step: bars): " + ", ".join("%d: %d" % l for l in lost))

    print("\nbars (lower case = not sure)")
    for r in range(0, nb, 16):
        print("%4d  %5.1fs  " % (r + 1, on[b0 + r * n]) + " ".join("%2s:%s" % (NAMES[root[b] % 12], (name.get(win[b], "?") if sure[b] else name.get(win[b], "?").lower())) for b in range(r, min(r + 16, nb))))
    for s in o.section:  # 3. weak bars: the same place of the chord cycle averaged, with a bootstrap
        p, e = (int(v) for v in s.split("-")); print("\nbars %s, averaged every %d bars (share of the bootstrap that agrees)" % (s, o.cycle))
        for c in range(o.cycle):
            bb = np.arange(p - 1 + c, min(e, nb), o.cycle)
            if not len(bb): continue
            j = [bar_scores(f[rng.choice(bb, len(bb))].mean(0), [pats[i] for i in keep], w).argmax() for _ in range(1000)]; j = np.bincount(j, minlength=len(keep)) / 1000
            print("  bar %d (%s, %d bars): %s" % (c + 1, NAMES[np.bincount([root[b] % 12 for b in bb]).argmax()], len(bb), "  ".join("%s %3.0f%%" % (name[i], 100 * v) for i, v in zip(keep, j))))
    if o.csv:
        with open(o.csv, "w") as h:
            h.write("bar,time_s,chord,pattern,sure,score\n")
            for b in range(nb): h.write("%d,%.3f,%s,%s,%d,%.2f\n" % (b + 1, on[b0 + b * n], NAMES[root[b] % 12], name.get(win[b], "?"), sure[b], q[b, -1]))


if __name__ == "__main__":
    main()
