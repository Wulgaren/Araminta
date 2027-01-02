#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Measure how a rendered sound differs from a reference recording.

  build/ear-venv/bin/python tools/ear_compare.py REF.wav OURS.wav [MORE.wav ...] [--f0 HZ] [--png OUT.png]

One candidate: prints its differences, biggest first, a frequency-band table, and writes a picture (spectrograms,
their difference, envelope, spectrum). Several: ranks them by distance, then reports on the
closest. Clips are aligned at their onset and matched in loudness first.
Setup: python3.13 -m venv build/ear-venv && build/ear-venv/bin/pip install -r tools/requirements-ear.txt
"""
import argparse
import sys
from dataclasses import dataclass
from pathlib import Path

try:
    import librosa
    import matplotlib
    import numpy as np
    from scipy.ndimage import median_filter
    from scipy.signal import welch
except ImportError as e:
    sys.exit(f"ear_compare: {e}. Set up build/ear-venv: see the top of tools/ear_compare.py")

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

N_FFT, HOP, N_MELS = 2048, 256, 96
FLOOR_DB = -70.0                      # below the reference's loudest cell: treated as silence
SEGMENTS = (("attack 0-60 ms", 0.0, 0.06), ("60-300 ms", 0.06, 0.3), ("after 300 ms", 0.3, None))
BAND_EDGES = (20, 90, 180, 355, 710, 1400, 2800, 5600, 11200, 22050)
N_HARMONICS = 16


@dataclass(frozen=True)
class Clip:
    name: str
    mono: np.ndarray                  # from the onset on, scaled by gain_db
    sr: int
    gain_db: float                    # what the loudness match added
    peak_db: float                    # as recorded
    width_db: float                   # side against mid; -inf = mono


@dataclass(frozen=True)
class Difference:
    severity: float                   # in rough "just audible" steps
    text: str


def db(power):
    return 10 * np.log10(np.maximum(power, 1e-14))


def envelope(x, sr):
    """RMS level in dB, one value per millisecond over a 10 ms window."""
    win, hop = sr // 100, sr // 1000
    power = np.convolve(x ** 2, np.ones(win) / win, mode="same")
    return db(power[::hop]), hop / sr


def read_audio(path):
    if not path.is_file():
        raise ValueError(f"{path}: no such file")
    data, sr = librosa.load(path, sr=None, mono=False)
    return np.atleast_2d(data), int(sr)


def make_clip(path, data, native_sr, sr, target_rms=None):
    if native_sr != sr:
        data = librosa.resample(data, orig_sr=native_sr, target_sr=sr)
    mono = data.mean(axis=0)
    peak = float(np.abs(data).max(initial=0))
    if peak < 1e-4 or np.abs(mono).max() < 1e-4:
        raise ValueError(f"{path}: silent (or its channels cancel out in mono)")
    mono = np.pad(mono, (sr // 50, 0))    # so a clip cut right at its onset aligns like any other
    level, step = envelope(mono, sr)
    loud = np.flatnonzero(level > level.max() - 40)
    mono = mono[int(loud[0] * step * sr):]
    if len(mono) < sr // 10:
        raise ValueError(f"{path}: under 0.1 s of sound")
    side = (data[0] - data[1]) / 2 if len(data) == 2 else np.zeros(1)
    side_power = float(np.mean(side ** 2))
    width = float(db(side_power / np.mean(data.mean(axis=0) ** 2))) if side_power > 1e-12 else -np.inf
    rms = active_rms(mono, sr)
    gain = target_rms / rms if target_rms else 1.0
    return Clip(path.name, mono * gain, sr, 20 * np.log10(gain), 20 * np.log10(peak), width)


def active_rms(x, sr):
    level, _ = envelope(x, sr)
    return float(np.sqrt(np.mean(10 ** (level[level > level.max() - 40] / 10))))


def log_mel(clip):
    mel = librosa.feature.melspectrogram(y=clip.mono, sr=clip.sr, n_fft=N_FFT, hop_length=HOP,
                                         n_mels=N_MELS, fmin=30)
    return db(mel)


def paired_mels(ref, ours):
    """Both log-mel pictures at one length (padded with silence) over one floor."""
    a, b = log_mel(ref), log_mel(ours)
    floor, frames = a.max() + FLOOR_DB, max(a.shape[1], b.shape[1])
    return tuple(np.maximum(np.pad(m, ((0, 0), (0, frames - m.shape[1])), constant_values=floor), floor)
                 for m in (a, b))


def distance(ref, ours):
    """Mean difference in dB over every mel cell where either clip sounds; 0 = same spectrogram."""
    a, b = paired_mels(ref, ours)
    sounding = np.maximum(a, b) > a.max() + FLOOR_DB
    return float(np.abs(a - b)[sounding].mean())


def spectrum(clip):
    x = clip.mono[int(0.05 * clip.sr):]
    n = min(16384, len(x))
    return welch(x, clip.sr, nperseg=n, nfft=max(n, 16384), scaling="spectrum")


def find_pitch(clip, hint):
    """(Hz, cents from the first to the last quarter), or None when the clip has no steady pitch."""
    lo, hi = (hint * 0.8, hint * 1.25) if hint else (30, 2000)
    f0, voiced, _ = librosa.pyin(clip.mono, sr=clip.sr, fmin=lo, fmax=hi, frame_length=4096)
    track = f0[voiced]
    if len(track) < 5 or voiced.mean() < 0.3:
        return None
    centre = np.median(track)
    if np.median(np.abs(1200 * np.log2(track / centre))) > 60:
        return None
    freqs, power = spectrum(clip)
    tries = centre * 2 ** (np.arange(-40, 41) / 1200)
    k = np.arange(1, N_HARMONICS + 1)
    refined = max(tries, key=lambda f: np.interp(f * k, freqs, np.sqrt(power), right=0).sum())
    quarter = max(1, len(track) // 4)
    drift = 1200 * np.log2(np.median(track[-quarter:]) / np.median(track[:quarter]))
    return float(refined), float(drift)


def harmonic_levels(clip, f0):
    """(level of each harmonic in dB, share of the power that lies between harmonics in dB)."""
    freqs, power = spectrum(clip)
    bin_hz = freqs[1]
    levels, on_harmonic = [], np.zeros(len(freqs), bool)
    for k in range(1, int(clip.sr / 2 / f0) + 1):
        reach = min(0.25 * f0, 4 * bin_hz + 0.01 * k * f0)
        near = np.abs(freqs - k * f0) <= reach
        on_harmonic |= near
        if k <= N_HARMONICS and near.any():
            levels.append(float(db(power[near].max())))
    audible = freqs > 20
    between = power[audible & ~on_harmonic].sum() / power[audible].sum()
    return levels, float(db(between))


def clicks(clip):
    """Times in seconds where the waveform jumps far more than it does around that moment."""
    size = clip.sr // 500
    jump = np.abs(np.diff(clip.mono, 2))
    jump = jump[:len(jump) // size * size].reshape(-1, size).max(axis=1)
    usual = median_filter(jump, 51)
    hit = (jump > 8 * usual) & (jump > 0.01 * np.abs(clip.mono).max())
    hit[:10] = False                  # the attack itself
    first = hit & ~np.roll(hit, 1)
    return np.flatnonzero(first) * size / clip.sr


def envelope_times(clip):
    """(ms to within 1 dB of the peak, seconds until it stays 20 dB under it, or None if it never does)."""
    level, step = envelope(clip.mono, clip.sr)
    peak = level.max()
    attack = np.flatnonzero(level > peak - 1)[0] * step * 1000
    last = np.flatnonzero(level > peak - 20)[-1]
    return float(attack), None if last >= len(level) - 15 else float(last * step)


def band_table(ref, ours):
    """Ours minus reference in dB, [segment][band]; None where both are near silence or absent."""
    tables = []
    for clip in (ref, ours):
        power = np.abs(librosa.stft(clip.mono, n_fft=N_FFT, hop_length=HOP)) ** 2
        freqs = librosa.fft_frequencies(sr=clip.sr, n_fft=N_FFT)
        times = np.arange(power.shape[1]) * HOP / clip.sr
        tables.append([[power[np.ix_((freqs >= lo) & (freqs < hi), (times >= t0) & (times < (t1 or 1e9)))]
                        for lo, hi in zip(BAND_EDGES, BAND_EDGES[1:])] for _, t0, t1 in SEGMENTS])
    rows = []
    for ref_row, our_row in zip(*tables):
        if not ref_row[0].shape[1] or not our_row[0].shape[1]:
            rows.append([None] * len(ref_row))
            continue
        a, b = (db(np.array([cell.sum(axis=0).mean() for cell in row])) for row in (ref_row, our_row))
        floor = max(a.max(), b.max()) - 60
        rows.append([None if max(x, y) < floor else float(max(y, floor) - max(x, floor)) for x, y in zip(a, b)])
    return rows


def print_bands(ref, ours):
    print("\nours minus reference in dB, by moment and frequency band (- = both near silence):")
    print(f"  {'from Hz':<16}" + "".join(f"{lo:>7}" for lo in BAND_EDGES[:-1]))
    for (segment, _, _), row in zip(SEGMENTS, band_table(ref, ours)):
        print(f"  {segment:<16}" + "".join(f"{'-':>7}" if d is None else f"{d:>+7.1f}" for d in row))


def more(value, up, down):
    return up if value > 0 else down


def compare(ref, ours, f0_hint=None):
    """(differences, biggest first; notes on what could not be measured)."""
    found, notes = [], []

    def add(size, just_audible, text):
        if abs(size) >= just_audible:
            found.append(Difference(abs(size) / just_audible, text))

    (attack_a, decay_a), (attack_b, decay_b) = envelope_times(ref), envelope_times(ours)
    if abs(attack_b - attack_a) >= 3:
        add(np.log2((attack_b + 2) / (attack_a + 2)), 0.3,
            f"attack: ours peaks at {attack_b:.0f} ms, the reference at {attack_a:.0f} ms")
    if decay_a and decay_b:
        add(np.log2(decay_b / decay_a), 0.15,
            f"decay by 20 dB: ours takes {decay_b:.2f} s, the reference {decay_a:.2f} s")
    elif decay_a or decay_b:
        holder, falls, when = ("ours", "the reference", decay_a) if decay_a else ("the reference", "ours", decay_b)
        add(1, 0.3, f"decay: {falls} falls 20 dB by {when:.2f} s, {holder} never does within its clip")

    pitch_a, pitch_b = find_pitch(ref, f0_hint), find_pitch(ours, f0_hint)
    if pitch_a and pitch_b:
        (f_a, drift_a), (f_b, drift_b) = pitch_a, pitch_b
        cents = 1200 * np.log2(f_b / f_a)
        notes.append(f"pitch: reference {f_a:.1f} Hz, ours {f_b:.1f} Hz")
        add(cents, 5, f"pitch: ours is {abs(cents):.0f} cents {more(cents, 'sharp', 'flat')}")
        add(drift_b - drift_a, 8, f"pitch drift start to end: ours {drift_b:+.0f} cents, reference {drift_a:+.0f}")
        if abs(cents) > 100:
            notes.append("harmonics not compared: the pitches differ by over a semitone. "
                         "Render the same note, or pass --f0 if the pitch above is wrong")
        else:
            (h_a, noise_a), (h_b, noise_b) = harmonic_levels(ref, f_a), harmonic_levels(ours, f_b)
            floor = max(h_a + h_b) - 60
            for k, (a, b) in enumerate(zip(h_a, h_b), 1):
                if max(a, b) > floor:
                    d = max(b, floor) - max(a, floor)
                    add(d, 2.5, f"harmonic {k} ({k * f_a:.0f} Hz): ours is {abs(d):.1f} dB "
                                f"{more(d, 'louder', 'quieter')}")
            if max(noise_a, noise_b) > -50:
                add(noise_b - noise_a, 3, f"power between the harmonics (noise, aliasing, detune): "
                                          f"ours {noise_b:.0f} dB, reference {noise_a:.0f} dB of the total")
    else:
        which = " and ".join(n for n, p in (("the reference", pitch_a), ("ours", pitch_b)) if not p)
        notes.append(f"pitch and harmonics not compared: no steady single pitch in {which}")

    click_a, click_b = clicks(ref), clicks(ours)
    if len(click_a) != len(click_b):
        times = ", ".join(f"{t:.3f}" for t in click_b[:8]) or "none"
        add(len(click_b) - len(click_a), 1,
            f"sudden jumps in the waveform: ours {len(click_b)}, reference {len(click_a)} (ours at s: {times})")

    if np.isinf(ref.width_db) != np.isinf(ours.width_db):
        notes.append(f"stereo: {'the reference' if np.isinf(ref.width_db) else 'ours'} is mono, the other is not")
    elif not np.isinf(ref.width_db):
        add(ours.width_db - ref.width_db, 3,
            f"stereo width (side against mid): ours {ours.width_db:.0f} dB, reference {ref.width_db:.0f} dB")
    if ours.peak_db > -0.1:
        notes.append(f"ours peaks at {ours.peak_db:.1f} dBFS: check it for clipping")
    notes.append(f"ours was turned {more(ours.gain_db, 'up', 'down')} {abs(ours.gain_db):.1f} dB "
                 "to match the reference's loudness")
    return sorted(found, key=lambda d: -d.severity), notes


def draw(ref, ours, out):
    a, b = paired_mels(ref, ours)
    top, seconds = a.max(), a.shape[1] * HOP / ref.sr
    fig, axes = plt.subplots(5, 1, figsize=(12, 17), layout="constrained")
    mel_hz = librosa.mel_frequencies(n_mels=N_MELS, fmin=30, fmax=ref.sr / 2)
    ticks = [200, 500, 1000, 2000, 5000, 10000]
    for ax, picture, title, style in (
            (axes[0], a, f"reference: {ref.name}", dict(cmap="magma", vmin=top + FLOOR_DB, vmax=top)),
            (axes[1], b, f"ours: {ours.name}", dict(cmap="magma", vmin=top + FLOOR_DB, vmax=top)),
            (axes[2], b - a, "ours minus reference (red = ours louder)", dict(cmap="RdBu_r", vmin=-24, vmax=24))):
        shown = ax.imshow(picture, origin="lower", aspect="auto", extent=(0, seconds, 0, N_MELS), **style)
        ax.set(title=title, ylabel="Hz", yticks=np.interp(ticks, mel_hz, np.arange(N_MELS)), yticklabels=ticks)
        fig.colorbar(shown, ax=ax, label="dB")
    for clip, label in ((ref, "reference"), (ours, "ours")):
        level, step = envelope(clip.mono, clip.sr)
        axes[3].plot(np.arange(len(level)) * step, level, label=label, lw=1)
        freqs, power = spectrum(clip)
        axes[4].semilogx(freqs[1:], db(power[1:]), label=label, lw=0.8)
    peak = max(line.get_ydata().max() for line in axes[4].lines)
    axes[3].set(title="loudness", xlabel="s", ylabel="dB", xlim=(0, seconds), ylim=(-90, 0))
    axes[4].set(title="average spectrum after the first 50 ms", xlabel="Hz", ylabel="dB", xlim=(30, ref.sr / 2),
                ylim=(peak - 90, peak + 5))
    for ax in axes[3:]:
        ax.legend()
        ax.grid(alpha=0.3)
    out.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(out, dpi=80)
    plt.close(fig)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ref", type=Path)
    ap.add_argument("ours", type=Path, nargs="+")
    ap.add_argument("--f0", type=float, help="the note's pitch in Hz, when the detected one is wrong")
    ap.add_argument("--png", type=Path, help="default: build/ear/<closest candidate>.png")
    ap.add_argument("--top", type=int, default=15, help="how many differences to print")
    args = ap.parse_args()

    audio = {path: read_audio(path) for path in (args.ref, *args.ours)}
    sr = min(rate for _, rate in audio.values())
    ref = make_clip(args.ref, *audio[args.ref], sr)
    target = active_rms(ref.mono, sr)
    ranked = sorted(((distance(ref, clip), path, clip) for path in args.ours
                     for clip in [make_clip(path, *audio[path], sr, target)]), key=lambda r: r[0])
    for score, path, _ in ranked:
        print(f"distance {score:6.2f} dB  {path}")
    _, path, best = ranked[0]
    found, notes = compare(ref, best, args.f0)
    print(f"\n{path} against {args.ref}, biggest difference first:")
    for d in found[:args.top]:
        print(f"  {d.text}")
    if not found:
        print("  nothing over the just-audible limits in timing, pitch, harmonics, noise, jumps or width")
    elif len(found) > args.top:
        print(f"  ({len(found) - args.top} smaller ones: --top {len(found)})")
    print_bands(ref, best)
    print("\nnotes:")
    for note in notes:
        print(f"  {note}")
    png = args.png or Path("build/ear") / f"{path.stem}.png"
    draw(ref, best, png)
    print(f"picture: {png}")


if __name__ == "__main__":
    try:
        main()
    except ValueError as e:
        sys.exit(f"ear_compare: {e}")
