#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments
"""Factory wavetables for the wavetable oscillator: a C header of band-limited mip chains.

Five 16-frame tables. BASIC is a usable morph: sine -> soft triangle -> triangle -> soft saw ->
saw -> bright saw -> square -> 25 / 12.5 / 6.25 / 50 % pulse -> double, hollow, bright variants.
SPECTRAL gives 16 different characters: organ, hollow odd, reed, brass, glass, bell, vowel
formants (A / E / O), metallic highs, bright and dark spectra. ANALOG, DIGITAL and PRISM are
imported from tools/wavetables/ (mono 16-bit, 16 x 1024 samples): each frame becomes harmonics
1..256 of its DFT, the rest of the source's spectrum dropped at the 512-sample base's Nyquist. Their
phases are snapped to 0 or pi (odd_phases) so they store folded, about half the size.

Each frame is an additive spectrum (harmonic, signed amplitude, phase) synthesised at 512,
256, 128, 64, 32, 16 and 8 samples, harmonics limited to size / 2, so no mip level aliases.
The mean is removed; one gain per table (from the peak across the 512-sample frames, 0.90 of
full scale) is used for every frame and every mip level, so morphs do not jump in level.

The C header stores each table compactly: a finer mip level that is exactly the decimation of the
one above is not stored (its entry shifts into the stored cycle), and a symmetric cycle keeps only
its first half or quarter. The firmware rebuilds every sample at read time; the generator decodes
the packed table and asserts it equals the uncompressed chain.

  tools/gen_wavetables.py [OUT.h]        default: build/gen/felucca_wt.h
"""
import math
import struct
import sys
import wave
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cgen  # noqa: E402

FRAMES = 16
BASE_LOG2 = 9
MIP_LAST_LOG2 = 3
LEVELS = BASE_LOG2 - MIP_LAST_LOG2 + 1                            # 7: 512 .. 8
FRAME_SAMPLES = (1 << (BASE_LOG2 + 1)) - (1 << MIP_LAST_LOG2)     # 1016
TARGET = 0.90 * 32767


def harm(ks, amp, phase=0.0):
    """(harmonic, amplitude, phase) rows; amp and phase are constants, sequences or callables of the harmonic"""
    ks = list(ks)
    amps = list(amp) if isinstance(amp, (list, tuple)) else [amp] * len(ks)
    phases = list(phase) if isinstance(phase, (list, tuple)) else [phase] * len(ks)
    return [(k, a(k) if callable(a) else a, p(k) if callable(p) else p) for k, a, p in zip(ks, amps, phases)]


def odd(n):
    return range(1, n + 1, 2)


def saw(n, roll=1.0):
    return [(k, 1.0 / k ** roll, 0.0) for k in range(1, n + 1)]


def triangle(n):
    """Fourier triangle: odd harmonics, 1/k^2, every other one inverted"""
    return [(k, (1.0 if k % 4 == 1 else -1.0) / (k * k), 0.0) for k in odd(n)]


def square(n):
    return [(k, 1.0 / k, 0.0) for k in odd(n)]


def pulse(duty, n):
    """rectangular pulse of the given duty, as a cosine series: 2 sin(pi k d) / (pi k)"""
    out = []
    for k in range(1, n + 1):
        a = 2.0 * math.sin(math.pi * k * duty) / (math.pi * k)
        if abs(a) > 1e-9:
            out.append((k, a, math.pi / 2 - math.pi * k * duty))
    return out


def damp(spec, fc, order=2.0):
    return [(k, a / (1.0 + (k / fc) ** order), ph) for k, a, ph in spec]


def formants(peaks, n=32):
    """1/k source through Gaussian formant peaks: (harmonic centre, width, gain)"""
    return [(k, (1.0 / k) * (0.2 + sum(g * math.exp(-0.5 * ((k - c) / w) ** 2) for c, w, g in peaks)), 0.0)
            for k in range(1, n + 1)]


def _fft(a, inverse):
    """in-place radix-2 FFT of a complex list (pure Python); inverse includes the 1/N"""
    n = len(a)
    j = 0
    for i in range(1, n):
        bit = n >> 1
        while j & bit:
            j ^= bit
            bit >>= 1
        j |= bit
        if i < j:
            a[i], a[j] = a[j], a[i]
    length = 2
    sign = 1.0 if inverse else -1.0
    while length <= n:
        wl = complex(math.cos(sign * 2.0 * math.pi / length), math.sin(sign * 2.0 * math.pi / length))
        half = length >> 1
        for i in range(0, n, length):
            w = 1.0 + 0.0j
            for k in range(i, i + half):
                u = a[k]
                v = a[k + half] * w
                a[k] = u + v
                a[k + half] = u - v
                w *= wl
        length <<= 1
    if inverse:
        inv = 1.0 / n
        for i in range(n):
            a[i] *= inv


def _corr(a, b):
    """Pearson correlation of two equal-length sequences"""
    n = len(a)
    ma = sum(a) / n
    mb = sum(b) / n
    num = sum((x - ma) * (y - mb) for x, y in zip(a, b))
    da = math.sqrt(sum((x - ma) ** 2 for x in a))
    db = math.sqrt(sum((y - mb) ** 2 for y in b))
    return num / (da * db)


def read_wav(name):
    """the source table's 16 frames of 1024 samples, mono 16-bit (struct-unpacked ints)"""
    path = Path(__file__).resolve().parent / "wavetables" / f"{name.lower()}.wav"
    if not path.is_file():
        raise SystemExit(f"gen_wavetables: {path}: missing wavetable source")
    with wave.open(str(path), "rb") as w:
        n = w.getnframes()
        if w.getnchannels() != 1 or w.getsampwidth() != 2:
            raise SystemExit(f"gen_wavetables: {path}: not mono 16-bit")
        if n != FRAMES * 1024:
            raise SystemExit(f"gen_wavetables: {path}: {n} samples, expected {FRAMES} x 1024")
        raw = w.readframes(n)
    v = struct.unpack(f"<{n}h", raw)
    return [list(v[f * 1024:(f + 1) * 1024]) for f in range(FRAMES)]


def imported(name):
    """a source table's frames as harmonics 1..256: c_k = (2/N) sum x[n] e^-2 pi i k n / N,
    amplitude |c_k|, phase arg(c_k) + pi/2 for synth()'s a*sin(w*i + ph)"""
    frames = read_wav(name)
    specs = []
    for fi, frame in enumerate(frames):
        if not any(frame):                        # a silent source frame stays an empty spectrum
            specs.append([])
            continue
        a = [complex(x, 0.0) for x in frame]
        _fft(a, False)
        spec = []
        for k in range(1, 257):
            c = a[k] * (2.0 / len(frame))
            amp = abs(c)
            if amp > 1e-9:
                spec.append((k, amp, math.atan2(c.imag, c.real) + math.pi / 2))
        r = _corr([float(x) for x in frame], synth(spec, 1024))
        assert r > 0.98, f"{name} frame {fi + 1}: resynthesis correlation {r:.4f}"
        specs.append(spec)
    return specs


def odd_phases(frames):
    """snap every phase to 0 or pi, so each cycle is odd-symmetric and stores folded as half + 1;
    each harmonic takes the nearer of the two; a frame that then peaks above the loudest source frame
    flips the sign that lowers the peak most, until it does not, so the table gain stays where the source put it"""
    n = 1 << BASE_LOG2
    lim = max(max(abs(v) for v in synth(spec, n)) for spec in frames if spec)
    sinrows = {k: [math.sin(2.0 * math.pi * k * i / n) for i in range(n)] for k in range(1, n // 2)}
    out = []
    for spec in frames:
        if not spec:                                # a silent frame stays an empty spectrum
            out.append([])
            continue
        sign = {k: (1 if math.cos(ph) >= 0 else -1) for k, _, ph in spec}
        x = synth([(k, a, 0.0 if sign[k] > 0 else math.pi) for k, a, _ in spec], n)
        peak = max(abs(v) for v in x)
        while peak > lim:
            best = None
            for k, a, _ in sorted(spec):            # ascending k: ties keep the lower harmonic
                row = sinrows.get(k)
                if row is None:
                    continue
                g = 2.0 * sign[k] * a
                p = max(abs(v - g * r) for v, r in zip(x, row))
                if best is None or p < best[0]:
                    best = (p, k, g)
            if best is None or best[0] >= peak:     # no flip lowers the peak: done
                break
            peak, k, g = best
            x = [v - g * r for v, r in zip(x, sinrows[k])]
            sign[k] = -sign[k]
        out.append([(k, a, 0.0 if sign[k] > 0 else math.pi) for k, a, _ in spec])
    return out


BASIC = [
    harm([1], 1.0),                                                        # 1 sine
    damp(triangle(31), 14.0),                                              # 2 soft triangle
    triangle(63),                                                          # 3 triangle
    damp(saw(48), 8.0),                                                    # 4 soft saw
    saw(48),                                                               # 5 saw
    saw(128),                                                              # 6 bright saw (full upper octave)
    damp(square(63), 18.0),                                                # 7 soft square
    square(63),                                                            # 8 square
    pulse(0.25, 96),                                                       # 9 pulse 25 %
    pulse(0.125, 160),                                                     # 10 pulse 12.5 %
    pulse(0.0625, 192),                                                    # 11 pulse 6.25 %
    pulse(0.5, 64),                                                        # 12 pulse 50 %
    [(1, 1.0, 0.0), (2, 0.7, 0.0), (4, 0.3, 0.0),                          # 13 double (octave rich)
     (6, 0.12, 0.0), (8, 0.06, 0.0)],
    [(1, 1.0, 0.0), (3, 0.55, 0.0), (5, 0.10, 0.0),                        # 14 hollow (notch at 5)
     (7, 0.35, 0.0), (9, 0.15, 0.0), (11, 0.06, 0.0)],
    [(k, (1.0 / k) * (1.0 + 0.8 * math.exp(-0.5 * ((k - 12) / 4.0) ** 2)), 0.0)  # 15 bright
     for k in range(1, 65)],
    [(k, (1.25 if k % 2 else 0.85) / k, 0.0) for k in range(1, 97)],       # 16 full (odd-leaning)
]

SPECTRAL = [
    harm([1, 2, 3, 4], (1.0, 0.6, 0.4, 0.28)),                             # 1 organ 1,2,3,4
    harm([1, 2, 3, 4, 6, 8], (1.0, 0.6, 0.4, 0.28, 0.16, 0.10)),           # 2 full organ
    harm(odd(15), lambda k: 1.0 / k ** 1.2),                               # 3 hollow odd
    harm(range(1, 25), lambda k: (1.2 if k % 2 else 0.6) / k ** 0.9),      # 4 reed
    harm(range(1, 29), lambda k: (1.4 if 3 <= k <= 6 else 1.0) / k),       # 5 brass
    formants([(6, 1.6, 1.0), (11, 2.0, 0.7), (18, 3.0, 0.25)], 28),        # 6 vowel A
    formants([(4, 1.3, 1.0), (16, 2.5, 0.8), (24, 3.0, 0.3)], 32),         # 7 vowel E
    formants([(3, 1.2, 1.0), (8, 1.8, 0.55), (14, 2.5, 0.2)], 24),         # 8 vowel O
    formants([(5, 1.3, 1.0), (9, 1.6, 0.7), (14, 2.0, 0.3)], 20),          # 9 nasal
    [(1, 0.60, 0.0), (5, 0.50, 0.3), (9, 0.35, 0.7),                       # 10 glass
     (13, 0.25, 1.1), (17, 0.18, 0.2), (23, 0.12, 0.9)],
    [(1, 1.00, 0.0), (2, 0.55, 0.4), (3, 0.35, 0.9), (5, 0.28, 1.4),       # 11 bell
     (7, 0.20, 0.2), (9, 0.15, 2.1), (13, 0.10, 1.0), (17, 0.07, 2.6)],
    [(1, 0.35, 0.0), (6, 0.50, 0.7), (11, 0.35, 1.9), (17, 0.40, 0.3),     # 12 metallic
     (23, 0.25, 2.4), (31, 0.18, 1.2), (41, 0.12, 0.5), (53, 0.08, 2.8)],
    [(1, 0.35, 0.0), (2, 0.15, 0.2), (3, 0.10, 0.5), (7, 0.08, 1.0),       # 13 airy
     (11, 0.12, 0.4), (17, 0.10, 1.7), (23, 0.07, 2.2), (31, 0.05, 0.9),
     (43, 0.04, 2.6)],
    [(k, (1.2 if k % 2 else 0.85) / k, 0.0) for k in range(1, 97)],         # 14 bright
    harm(range(1, 11), lambda k: 1.0 / k ** 1.8),                           # 15 dark
    harm(range(1, 7), lambda k: 1.0 / k ** 1.5),                            # 16 deep
]


def synth(spec, size):
    """one band-limited cycle from (harmonic, amplitude, phase), mean removed: inverse FFT"""
    x = [0.0 + 0.0j] * size
    half = size // 2
    for k, a, ph in spec:
        if k > half:                            # nothing above Nyquist: no mip aliases
            continue
        if k == half:                           # Nyquist: its pair is itself, so real and sin-only
            x[k] = complex(size * a * math.sin(ph), 0.0)
        else:
            c = -1j * (size / 2.0) * a * complex(math.cos(ph), math.sin(ph))
            x[k] = c
            x[size - k] = c.conjugate()
    _fft(x, True)
    s = [v.real for v in x]
    mean = sum(s) / size
    return [v - mean for v in s]


TABLES = [("BASIC", BASIC), ("SPECTRAL", SPECTRAL),
          ("ANALOG", odd_phases(imported("ANALOG"))), ("DIGITAL", odd_phases(imported("DIGITAL"))),
          ("PRISM", odd_phases(imported("PRISM")))]


def build(frames):
    """frame-major mip chain (512, 256, ... 8) and the table's common gain"""
    base = [synth(spec, 1 << BASE_LOG2) for spec in frames]
    peak = max(max(abs(v) for v in s) for s in base)
    gain = TARGET / peak
    data = []
    for spec in frames:
        for lg in range(BASE_LOG2, MIP_LAST_LOG2 - 1, -1):
            for v in synth(spec, 1 << lg):
                v *= gain
                assert -32767.0 <= v <= 32767.0, "a mip level overflows the common gain"
                data.append(round(v))
    return data


def check(name, frames, data, strict=True):
    assert len(frames) == FRAMES, f"{name}: {len(frames)} frames"
    assert len(data) == FRAMES * FRAME_SAMPLES, f"{name}: {len(data)} samples"
    assert min(data) >= -32767 and max(data) <= 32767, f"{name}: out of range"
    assert max(abs(v) for v in data) >= int(TARGET) - 1, f"{name}: peak {max(abs(v) for v in data)}"
    off = 0
    for fi, spec in enumerate(frames):
        quiet = not any(a for _, a, _ in spec)      # only an all-zero source frame imports this way
        if not quiet:
            assert spec, f"{name} frame {fi + 1}: empty spectrum"
        for lg in range(BASE_LOG2, MIP_LAST_LOG2 - 1, -1):
            n = 1 << lg
            blk = data[off:off + n]
            off += n
            if quiet:
                assert not any(blk), f"{name} frame {fi + 1} mip {n}: silent source not silent"
            elif strict:
                assert max(abs(v) for v in blk) >= 1000, f"{name} frame {fi + 1} mip {n}: silent"
            else:                                   # an imported impulse / blip loses its peak when band-limited
                assert any(blk), f"{name} frame {fi + 1} mip {n}: silent"
            assert abs(sum(blk) / n) <= 1.0, f"{name} frame {fi + 1} mip {n}: DC"
    assert off == len(data)


def fold_mode(d):
    """0 full, 1 odd-symmetric (store half + 1), 2 odd and half-wave antisymmetric (store quarter + 1)"""
    n = len(d)
    if d[0] != 0 or any(d[k] != -d[n - k] for k in range(1, n)):
        return 0
    if all(d[k] == -d[k + n // 2] for k in range(n // 2)):
        return 2
    return 1


def encode(data):
    """compact the frame-major chain: (pack, levels), a level is (start, shift, fold) a frame per mip level"""
    pack, levels = [], []
    off = 0
    for _ in range(FRAMES):
        prev = None
        start, shift, fold = 0, 0, 0
        for lg in range(BASE_LOG2, MIP_LAST_LOG2 - 1, -1):
            n = 1 << lg
            d = data[off:off + n]
            off += n
            if lg < BASE_LOG2 and d == prev[::2]:     # the level above, decimated: reuse its stored cycle
                levels.append((start, shift + 1, fold))
                shift += 1
            else:
                mode = fold_mode(d)
                start = len(pack)
                assert start <= 0xFFFF, "pack offset overflows uint16"
                if mode == 2:
                    pack.extend(d[:n // 4 + 1])
                elif mode == 1:
                    pack.extend(d[:n // 2 + 1])
                else:
                    pack.extend(d)
                levels.append((start, 0, mode))
                shift, fold = 0, mode
            prev = d
    assert off == len(data), "chain length"
    return pack, levels


def decode(pack, levels):
    """the chain the packed entries rebuild: every frame's levels large to small, sample by sample"""
    out = []
    for fi in range(FRAMES):
        for li in range(LEVELS):
            start, shift, mode = levels[fi * LEVELS + li]
            n = 1 << (BASE_LOG2 - li)
            for k in range(n):
                kk, sign = k, 1
                if mode and kk > n // 2:
                    kk = n - kk
                    sign = -1
                if mode == 2 and kk > n // 4:
                    kk = n // 2 - kk
                out.append(sign * pack[start + (kk << shift)])
    return out


def verify(name, data, pack, levels):
    """assert the packed table decodes to the uncompressed chain, naming the first wrong sample"""
    got = decode(pack, levels)
    bad = next((i for i, (a, b) in enumerate(zip(got, data)) if a != b), None)
    assert len(got) == len(data) and bad is None, \
        f"{name}: decoded {len(got)} of {len(data)} samples, first mismatch at chain index {bad}"


def header(tables):
    L = ["/* SPDX-License-Identifier: GPL-3.0-only",
         " * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */",
         "/* generated by tools/gen_wavetables.py; do not edit */",
         "#ifndef FELUCCA_WT_H",
         "#define FELUCCA_WT_H",
         "#include <stdint.h>",
         "",
         f"#define WT_NFACTORY {len(tables)}",
         f"#define WT_FRAMES {FRAMES}",
         f"#define WT_BASE_LOG2 {BASE_LOG2}              /* 512 samples */",
         f"#define WT_MIP_LAST_LOG2 {MIP_LAST_LOG2}          /* the chain ends at 8 samples */",
         f"#define WT_LEVELS {LEVELS}                  /* WT_BASE_LOG2 - WT_MIP_LAST_LOG2 + 1 */",
         "#define WT_FRAME_SAMPLES ((1u << (WT_BASE_LOG2 + 1u)) - (1u << WT_MIP_LAST_LOG2))  /* 1016 */",
         '#define WT_NAMES_INIT ' + ", ".join(f'"{n}"' for n, *_ in tables),
         "",
         "typedef struct {",
         "    uint16_t start;             /* offset into pack */",
         "    uint8_t shift;              /* sample spacing (a reused finer level), else 0 */",
         "    uint8_t fold;               /* 0 / 1 / 2 = full / half / quarter stored */",
         "} wt_level_t;",
         "",
         "typedef struct {",
         "    const char *name;",
         "    const int16_t *pack;",
         "    const wt_level_t *level;    /* frames x WT_LEVELS, frame-major, level 0 = 512 */",
         "    uint16_t frames;",
         "    uint8_t base_log2;",
         "    uint8_t mip_last_log2;",
         "} wt_table_t;",
         ""]
    for n, _d, pack, levels, _crc in tables:
        L.append(f"static const int16_t WT_{n}_PACK[] = {{")
        L.append(cgen.c_rows(pack, 16) + ",")
        L.append("};")
        L.append(f"static const wt_level_t WT_{n}_LEVEL[WT_FRAMES * WT_LEVELS] = {{")
        L.append(",\n".join("    " + ", ".join("{%d, %d, %d}" % e for e in levels[i:i + 4])
                            for i in range(0, len(levels), 4)))
        L.append("};")
    L.append("#define WT_REF_CRC32_INIT " + ", ".join(f"0x{t[4]:08X}u" for t in tables) +
             "   /* zlib CRC-32 of each table's uncompressed chain, for tests/wt_test.c */")
    L.append("")
    L.append("static const wt_table_t WT_TABLES[WT_NFACTORY] = {")
    L += [f'    {{"{t[0]}", WT_{t[0]}_PACK, WT_{t[0]}_LEVEL, WT_FRAMES, WT_BASE_LOG2, WT_MIP_LAST_LOG2}},'
          for t in tables]
    L += ["};", "#endif"]
    return "\n".join(L) + "\n"


def main(argv):
    out = Path(argv[1]) if len(argv) > 1 else Path("build/gen/felucca_wt.h")
    tables = []
    for ti, (name, frames) in enumerate(TABLES):
        data = build(frames)
        check(name, frames, data, strict=ti < 2)
        pack, levels = encode(data)
        verify(name, data, pack, levels)
        if ti >= 2:
            for fi in range(FRAMES):
                if not any(data[fi * FRAME_SAMPLES:(fi + 1) * FRAME_SAMPLES]):
                    continue
                for li in range(LEVELS):
                    fold = levels[fi * LEVELS + li][2]
                    assert fold, f"{name} frame {fi + 1} mip {1 << (BASE_LOG2 - li)}: not stored folded"
        crc = zlib.crc32(struct.pack(f"<{len(data)}h", *data))
        tables.append((name, data, pack, levels, crc))
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(header(tables))
    print(f"wrote {out}: {len(tables)} tables, {FRAMES} frames, {1 << BASE_LOG2} base; packed " +
          ", ".join(f"{t[0]} {len(t[2]) * 2} B" for t in tables))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
