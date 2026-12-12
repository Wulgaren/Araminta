#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Compare a rendered VIOLA phrase with docs/viola-solo/solo.wav.

    python docs/viola-solo/analyze.py RENDER.wav [RENDER2.wav ...]

Prints the README's two measures per window (third harmonic vs fundamental, and the
fundamental's share of the first ten harmonics; 80 ms Hann windows every 10 ms, both
channels' power averaged, bins within 60 Hz of each harmonic), plus an approximate
integrated loudness. Writes <name>_lm.wav next to each input, brought to the reference
loudness so the files can be A/B'd by ear.
"""
import sys
import wave

import numpy as np
from scipy import signal

REF = "docs/viola-solo/solo.wav"
WINDOWS = [(0.50, 1.25, 330.0), (2.30, 3.00, 330.0), (3.70, 5.50, 350.0)]


def read(path):
    with wave.open(path, "rb") as w:
        assert w.getsampwidth() == 2, path
        n, ch = w.getnframes(), w.getnchannels()
        a = np.frombuffer(w.readframes(n), dtype="<i2").astype(np.float64) / 32768.0
    return a.reshape(-1, ch)


def lufs(x, fs=44100):
    """ITU-R BS.1770-4 integrated loudness: K-weighting and gated 400 ms blocks. The standard's
    coefficients are digital at 48 kHz, so the render is resampled there before filtering."""
    fs = 48000
    y = signal.resample_poly(x, 160, 147, axis=0)           # 44.1 -> 48 kHz
    b1, a1 = [1.53512485958697, -2.69169618940638, 1.19839281085285], [1, -1.69065929318241, 0.73248077421585]
    b2, a2 = [1, -2, 1], [1, -1.99004745483398, 0.99007225036621]
    y = signal.lfilter(b2, a2, signal.lfilter(b1, a1, y, axis=0), axis=0)
    blk, hop = int(0.4 * fs), int(0.1 * fs)
    if len(y) < blk:
        return -70.0
    ms = np.array([np.mean(y[i:i + blk] ** 2) for i in range(0, len(y) - blk + 1, hop)])
    lz = -0.691 + 10 * np.log10(ms + 1e-30)
    ms = ms[lz > -70.0]
    if not len(ms):
        return -70.0
    rel = -0.691 + 10 * np.log10(np.mean(ms)) - 10.0
    ms = ms[-0.691 + 10 * np.log10(ms) > rel]
    return -0.691 + 10 * np.log10(np.mean(ms)) if len(ms) else -70.0


def harmonic_metrics(x, fs=44100):
    n = int(0.080 * fs)
    hop = int(0.010 * fs)
    win = np.hanning(n)
    freqs = np.fft.rfftfreq(n, 1.0 / fs)
    mono_psd = []
    for c in range(x.shape[1]):
        frames = np.lib.stride_tricks.sliding_window_view(x[:, c], n)[::hop] * win
        mono_psd.append(np.abs(np.fft.rfft(frames, axis=1)) ** 2)
    psd = np.mean(mono_psd, axis=0)
    t = np.arange(psd.shape[0]) * hop / fs + n / 2 / fs
    out = []
    for lo, hi, f0 in WINDOWS:
        sel = (t >= lo) & (t < hi)
        rows = psd[sel]
        h = []
        for k in range(1, 11):
            f = k * f0
            m = np.abs(freqs - f) <= 60.0
            h.append(rows[:, m].sum(axis=1))
        h = np.array(h).T
        h3_db = 10 * np.log10((h[:, 2] + 1e-30) / (h[:, 0] + 1e-30))
        share = h[:, 0] / (h.sum(axis=1) + 1e-30)
        out.append((np.median(h3_db), np.median(share)))
    return out


def main(paths):
    ref = read(REF)
    ref_l = lufs(ref)
    print(f"reference {REF}: {ref_l:.1f} LUFS")
    m = harmonic_metrics(ref)
    print("  window            h3/f0 dB   f0 share")
    for (lo, hi, _), (d, s) in zip(WINDOWS, m):
        print(f"  {lo:.2f}-{hi:.2f} s      {d:+6.1f}      {100*s:5.0f}%")
    for p in paths:
        x = read(p)
        l = lufs(x)
        m = harmonic_metrics(x)
        print(f"{p}: {l:.1f} LUFS  ({l - ref_l:+.1f} vs ref)")
        for (lo, hi, _), (d, s) in zip(WINDOWS, m):
            print(f"  {lo:.2f}-{hi:.2f} s      {d:+6.1f}      {100*s:5.0f}%")
        y = x * (10 ** ((ref_l - l) / 20.0))
        y = np.clip(y, -1.0, 1.0)
        dst = p.rsplit(".", 1)[0] + "_lm.wav"
        with wave.open(dst, "wb") as w:
            w.setnchannels(2)
            w.setsampwidth(2)
            w.setframerate(44100)
            w.writeframes((y * 32767.0).astype("<i2").tobytes())
        print(f"  loudness-matched -> {dst}")


if __name__ == "__main__":
    main(sys.argv[1:])
