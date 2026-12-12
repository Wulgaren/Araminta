#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments
"""YIN pitch of hostsim renders (4000 samples from 0.25 s, the held note).

  tests/pitch.py build/host/render.wav ...
"""
import sys
from operator import sub
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from wavetableio import read_any_wav  # noqa: E402


def _diff_py(w, W, hi):
    """d[tau] = sum((w[i] - w[i + tau]) ** 2 for i in range(W)), tau = 1..hi+1"""
    head, two = w[:W], [2] * W
    return [0.0] + [sum(map(pow, map(sub, head, w[tau:tau + W]), two)) for tau in range(1, hi + 2)]


def _diff_np(w, W, hi):
    """_diff_py with numpy, all lags at once. Python >= 3.12 sums floats with Neumaier
    compensation (Objects/bltinmodule.c builtin_sum); this runs the same steps in the same
    order per lag, so the results are the same doubles."""
    a = np.asarray(w, dtype=np.float64)
    taus = np.arange(1, hi + 2)
    f = (a[0] - a[taus]) ** 2                      # sum() starts at int 0: 0 + x == x for x >= 0
    c = np.zeros_like(f)
    for i in range(1, W):
        x = (a[i] - a[i + taus]) ** 2
        t = f + x
        c += np.where(np.abs(f) >= np.abs(x), (f - t) + x, (x - t) + f)
        f = t
    f = np.where(c != 0, f + c, f)
    return [0.0] + f.tolist()


try:
    import numpy as np
    if sys.version_info < (3, 12):               # plain left-to-right sum() there
        raise ImportError
    _diff = _diff_np
except ImportError:
    _diff = _diff_py


def yin(w, sr, fmax=2000, fmin=30, threshold=0.15, interpolate=True):
    """YIN (cumulative-mean-normalised difference) over the window w: the first dip under
    the threshold between the periods of fmax and fmin, else the deepest -> Hz"""
    W = len(w) // 2
    lo, hi = max(2, int(sr / fmax)), min(W - 1, int(sr / fmin))
    d = _diff(w, W, hi)
    cm, run = [1.0] * (hi + 2), 0.0
    for tau in range(1, hi + 2):
        run += d[tau]
        cm[tau] = d[tau] * tau / run if run else 1.0
    tau = next((t for t in range(lo, hi) if cm[t] < threshold and cm[t] <= cm[t + 1]), None)
    if tau is None:
        tau = min(range(lo, hi), key=lambda t: cm[t])
    if interpolate and 1 <= tau < hi:
        y0, y1, y2 = cm[tau - 1], cm[tau], cm[tau + 1]
        den = y0 - 2 * y1 + y2
        tau = tau + (0.5 * (y0 - y2) / den if den else 0)
    return sr / tau


for f in sys.argv[1:]:
    sr, x = read_any_wav(Path(f))
    a = int(0.25 * sr)
    print(f"{f}: {yin(x[a:a + 4000], sr, interpolate=False):.1f} Hz")
