#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments
"""Fitted PHYS instruments and CR-78 drums (tools/synth/) as one C header of const tables.

The reference scripts tools/synth/keys.py, tenor.py and drums.py define what the numbers mean;
this generator only reads their JSON (voices.json, tenor.json, parameters.json) and quantises it
for a fixed-point renderer. guitar.json uses the keys.py format. No recorded audio, no NumPy.

  python3 tools/gen_synth.py build/gen/felucca_synth.h   write the header
  python3 tools/gen_synth.py --verify                    decode the quantised tables and check them

Levels are log encoded: 0 is silence, otherwise amp = 2^((v - 255) / 16) * full_scale, a step of
0.375 dB over a 96 dB range. Phase is turns Q12. Partials are stored partial-major, p * nknot + k.
The CR-78 lanes are drums.py's eight lanes, quantised as linear curves and a 2-pole cascade (below).
"""
import cmath
import json
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cgen  # noqa: E402

HERE = Path(__file__).resolve().parent
SYNTH = HERE / "synth"
FS = 44100
PIANO_MS = [0, 3, 7, 12, 18, 26, 38, 53, 75, 100, 130, 165, 200, 245, 290, 340, 390, 440,
            490, 540, 590, 625, 660, 700, 745, 750]
FLUTE_MS = sorted([0, 5, 11, 19, 28, 38, 49, 61, 75] + list(range(90, 951, 20)) + [400])
GUITAR_MS = [0, 4, 10, 19, 35, 60, 100, 150, 230, 340, 505, 770, 1150, 1720, 2300, 3350]
NOISE_BANDS = [0, 500, 1300, 3000, 6000, 10000]
SAX_MS = [0, 12, 26, 41, 60, 85, 115, 150, 210, 300, 420, 550, 690, 780, 880, 940]
SAX_PARTIALS = 32
# tenor.py's breath colour, np.interp over these knots; three band-passes cover its ranges
SAX_COLOR_HZ = [0, 320, 900, 1700, 3500, 6500, 10500, 14500]
SAX_COLOR = [0.0, 0.2, 0.6, 1.4, 1.0, 0.6, 0.18, 0.0]
SAX_NOISE_BANDS = [0, 3000, 6000, 14500]
MAX_BYTES = 40 * 1024  # original 16 KiB plus 24 KiB for the three guitar fits

ROOTS = {"Piano": [36, 48, 60, 72, 84], "Flute": [72, 84, 96], "Sax": [46, 58, 70],
         "Guitar": [40, 43, 46, 48, 52, 55, 57, 60, 64, 67],
         "Strat": [42, 46, 49, 52, 55, 57, 60, 63, 66, 69], "Bass": [28, 31, 34, 37, 40, 43]}


def fail(msg):
    raise SystemExit(f"gen_synth: {msg}")


def need(d, key, where):
    if key not in d:
        fail(f"{where}: missing key {key!r}")
    return d[key]


def iround(x):
    """nearest integer, halves away from zero (a plain round() is half-to-even)"""
    return int(math.floor(x + 0.5)) if x >= 0 else -int(math.floor(-x + 0.5))


def level_code(amp, full, where):
    if amp <= 0:
        return 0
    v = iround(255 + 16 * math.log2(amp / full))
    if not 0 <= v <= 255:
        fail(f"{where}: level {amp!r} does not fit uint8 (code {v})")
    return v


def q16(x, where):
    v = iround(x * 65536)
    if not 0 <= v <= 0xFFFFFFFF:
        fail(f"{where}: full scale {x!r} does not fit uint32 Q16")
    return v


def q12_turns(turns, where):
    v = iround(turns * 4096)
    if not -32768 <= v <= 32767:
        fail(f"{where}: phase {turns!r} turns does not fit int16 Q12")
    return v


def u16(x, where):
    v = iround(x)
    if not 0 <= v <= 0xFFFF:
        fail(f"{where}: {x!r} does not fit uint16")
    return v


def u32(x, where):
    v = iround(x)
    if not 0 <= v <= 0xFFFFFFFF:
        fail(f"{where}: {x!r} does not fit uint32")
    return v


def interp(xs, ys, x):
    if x <= xs[0]:
        return ys[0]
    for i in range(1, len(xs)):
        if x <= xs[i]:
            t = (x - xs[i - 1]) / (xs[i] - xs[i - 1])
            return ys[i - 1] + t * (ys[i] - ys[i - 1])
    return ys[-1]


def band_gain(hz, q):
    """std out of a unit-std white-noise input through the band-pass, and the gain to the target"""
    n = 8192
    power = 0.0
    for i in range(n):
        f = (i + 0.5) * (FS / 2) / n
        u = f / hz
        d = (u / q) ** 2
        power += d / ((1 - u * u) ** 2 + d)
    return math.sqrt(power / n)


def brick_rms(lo, hi):
    return math.sqrt(2 * (hi - lo) / FS)


def onepole_k(hz):
    """Q16 coefficient of the one-pole y += k (x - y), its pole at exp(-2 pi hz / FS)"""
    return int(round((1 - math.exp(-2 * math.pi * hz / FS)) * 65536))


def sax_bands():
    """one 2-pole band-pass per range of tenor.py's colour: gain = that range's share of the
    colour rms / the filter's rms, so unit white noise comes out with the FFT-coloured noise's
    spectrum up to 9 kHz and its total power"""
    n = 8192
    targets = []
    for lo, hi in zip(SAX_NOISE_BANDS, SAX_NOISE_BANDS[1:]):
        power = 0.0
        for i in range(n):
            f = (i + 0.5) * (FS / 2) / n
            if lo <= f < hi:
                c = interp(SAX_COLOR_HZ, SAX_COLOR, f)
                power += c * c
        targets.append(math.sqrt(power / n))
    power = 0.0
    for i in range(n):
        c = interp(SAX_COLOR_HZ, SAX_COLOR, (i + 0.5) * (FS / 2) / n)
        power += c * c
    scale = math.sqrt(power / n) / math.sqrt(sum(t * t for t in targets))   # the 9 kHz top leaves out a little
    bands = []
    for (lo, hi), target in zip(zip(SAX_NOISE_BANDS, SAX_NOISE_BANDS[1:]), targets):
        hz = (lo + hi) / 2
        q = hz / (hi - lo)
        gain = scale * target / band_gain(hz, q)
        bands.append({"hz": u16(hz, "Sax band"), "q8": u16(q * 256, "Sax band Q"),
                      "gain_q12": u16(gain * 4096, "Sax band gain")})
    return bands


# --- CR-78 (drums.py, parameters.json) -----------------------------------------------------------
# Eight lanes in DRUM-X order: kick, snare, high bongo, closed hat, cymbal / open hat, conga, rim,
# cowbell. Each lane is [modes, noise]; either may be empty. A mode's curve is drums.py's
# np.interp over [0, *amps, 0] on the knot frames. A noise lane's all-pole filter
# 1 / (1 - sum a_k z^-k) becomes a cascade of 2-pole sections (a real pair is one section too),
# as drums.py's unit-energy kernel.
CR78_JSON = SYNTH / "parameters.json"
CR78_NLANE = 8
CR78_WIN = ((0, 882), (882, 3528), (3528, 13230))     # 0..20, 20..80, 80..300 ms at 44.1 kHz
CR78_TARGET = 0.85 * 32767.0                          # the loudest hit's peak, Q15
CR78_Q28 = 1 << 28


def cr_roots(coef):
    """the roots of z^n - c[0] z^(n-1) - ... - c[n-1] (Durand-Kerner, cmath)"""
    n = len(coef)

    def f(z):
        s = z ** n
        for i, c in enumerate(coef):
            s -= c * z ** (n - 1 - i)
        return s

    rts = [0.4 * cmath.exp(2j * math.pi * k / n + 0.7j) for k in range(n)]
    for _ in range(500):
        worst = 0.0
        for i in range(n):
            p = rts[i]
            d = 1.0 + 0j
            for j in range(n):
                if i != j:
                    d *= p - rts[j]
            step = f(p) / (d if abs(d) > 1e-300 else 1e-300)
            rts[i] = p - step
            worst = max(worst, abs(step))
        if worst < 1e-13:
            break
    return rts


def cr_sections(poles, where):
    """(a1, a2) of the 2-pole sections, Q28: y = x + a1 y1 + a2 y2, and the roots"""
    rts = cr_roots(poles)
    for r in rts:
        if abs(r) >= 1.0:
            fail(f"{where}: pole {r!r} not inside the unit circle")
    used = [False] * len(rts)
    complex_pairs, real = [], []
    for i, r in enumerate(rts):
        if used[i]:
            continue
        used[i] = True
        if abs(r.imag) < 1e-7:
            real.append(r.real)
            continue
        j = min((j for j in range(len(rts)) if not used[j]), key=lambda j: abs(rts[j] - r.conjugate()))
        used[j] = True
        complex_pairs.append((r, rts[j]))
    real.sort()
    secs = [(2 * p.real, -abs(p) ** 2) for p, _ in complex_pairs]
    i = 0
    while i + 1 < len(real):
        secs.append((real[i] + real[i + 1], -real[i] * real[i + 1]))
        i += 2
    if i < len(real):
        secs.append((real[i], 0.0))
    out = []
    for a1, a2 in secs:
        q1, q2 = iround(a1 * CR78_Q28), iround(a2 * CR78_Q28)
        if not -0x80000000 <= q1 <= 0x7FFFFFFF or not -0x80000000 <= q2 <= 0x7FFFFFFF:
            fail(f"{where}: section coefficient does not fit int32 Q28")
        out.append((q1, q2))
    return out, rts


def cr_kernel(poles, n=512):
    """the all-pole impulse response of 1 / (1 - sum a_k z^-k) (drums.py's irfft kernel, to 512)"""
    h = [0.0] * n
    h[0] = 1.0
    for i in range(1, n):
        h[i] = sum(a * h[i - 1 - k] for k, a in enumerate(poles) if i - 1 - k >= 0)
    return h


def cr_interp(knots, vals, t):
    """np.interp(t, knots, [0, *vals, 0])"""
    nk, nv = len(knots), len(vals)
    if t <= knots[0]:
        return 0.0
    for k in range(1, nk):
        if t <= knots[k]:
            a = vals[k - 2] if k - 1 >= 1 and k - 2 < nv else 0.0
            b = vals[k - 1] if k - 1 < nv else 0.0
            f = (t - knots[k - 1]) / (knots[k] - knots[k - 1])
            return a + (b - a) * f
    return 0.0


def cr_model(modes, noise, where):
    """drums.py's strike() at 44.1 kHz: the mode part, and the noise part's expected variance
    (unit white noise through the unit-energy kernel, its envelope at 22.05 kHz, then linearly
    interpolated up: the adjacent 22.05 kHz samples are independent, so an even output sample is
    (e[k]^2 + e[k-1]^2) / 4 and an odd one e[k]^2)"""
    n = FS // 2
    y = [0.0] * n
    if modes:
        hz, knots, levels = modes
        for mi, f in enumerate(hz):
            c, s = levels[mi], levels[mi + len(hz)]
            for t in range(n):
                ph = 2 * math.pi * f * t / FS
                y[t] += math.cos(ph) * cr_interp(knots, c, t) + math.sin(ph) * cr_interp(knots, s, t)
    nv = [0.0] * n
    if noise:
        poles, knots, levels = noise
        norm = math.sqrt(sum(v * v for v in cr_kernel(poles)))
        if not norm > 0.0:
            fail(f"{where}: the noise kernel is silent")
        e = [cr_interp(knots, levels, 2 * k + 1) for k in range(n // 2)]   # (the kernel is already unit)  # noqa: E501
        for k in range(n // 2):
            ek = e[k]
            ep = e[k - 1] if k else ek
            nv[2 * k] = (ek * ek + ep * ep) / 4.0
            if 2 * k + 1 < n:
                nv[2 * k + 1] = ek * ek
    return y, nv


def build_cr78():
    data = json.loads(CR78_JSON.read_text())
    if len(data) != CR78_NLANE:
        fail(f"CR-78: {len(data)} lanes, expected {CR78_NLANE}")
    lanes = []
    for li, (modes, noise) in enumerate(data):
        where = f"CR-78 lane {li}"
        m = None
        if modes:
            hz, knots, levels = modes
            if len(levels) != 2 * len(hz):
                fail(f"{where}: {len(levels)} level rows, expected {2 * len(hz)}")
            for row in levels:
                if len(row) != len(knots) - 2:
                    fail(f"{where}: a curve has {len(row)} values, expected {len(knots) - 2}")
            m = {"hz": [float(h) for h in hz], "knots": [int(k) for k in knots],
                 "cos": levels[:len(hz)], "sin": levels[len(hz):], "nknot": len(knots)}
        n = None
        if noise:
            poles, knots, levels = noise
            if len(levels) != len(knots) - 2:
                fail(f"{where}: the noise envelope has {len(levels)} values, expected {len(knots) - 2}")
            secs, rts = cr_sections([float(a) for a in poles], where)
            norm = math.sqrt(sum(v * v for v in cr_kernel([float(a) for a in poles])))
            n = {"poles": [float(a) for a in poles], "knots": [int(k) for k in knots],
                 "levels": list(levels), "sec": secs, "roots": rts, "nknot": len(knots),
                 "fg_q16": iround(65536.0 / norm), "norm": norm}
        knot = m["knots"] if m else []
        kn = n["knots"] if n else []
        peak = 0.0
        if m:
            peak = max(peak, max(abs(v) for row in m["cos"] + m["sin"] for v in row))
        if n:
            peak = max(peak, max(abs(v) for v in n["levels"]))
        if peak <= 0.0:
            fail(f"{where}: every curve is silent")
        amp_q12 = iround(peak * 4096)
        if not 1 <= amp_q12 <= 0x7FFFFFFF:
            fail(f"{where}: the lane's peak {peak!r} does not fit Q12")
        y, nv = cr_model(modes, noise, where)
        est = max(abs(v) for v in y) + 4.0 * max(math.sqrt(v) for v in nv)
        if est <= 0.0:
            fail(f"{where}: the hit is silent")
        lg = CR78_TARGET / est
        refs = []
        for a, b in CR78_WIN:
            e = sum(y[t] * y[t] + nv[t] for t in range(a, b)) / (b - a)
            refs.append(iround(math.sqrt(e) * lg))
        for r in refs:
            if not 0 <= r <= 32767:
                fail(f"{where}: reference rms {r} does not fit int16")
        cos = [iround(v * 32767.0 / peak) for row in (m["cos"] if m else []) for v in row]
        sin = [iround(v * 32767.0 / peak) for row in (m["sin"] if m else []) for v in row]
        lev = [iround(v * 32767.0 / peak) for v in (n["levels"] if n else [])]
        for v in cos + sin + lev:
            if not -32767 <= v <= 32767:
                fail(f"{where}: a curve value {v} does not fit int16")
        lanes.append({
            "where": where, "nmodes": len(m["hz"]) if m else 0, "nsec": len(n["sec"]) if n else 0,
            "nknot": len(knot), "nknotn": len(kn), "peak": peak, "amp_q12": amp_q12,
            "hz_q8": [u32(f * 256, f"{where} mode Hz") for f in (m["hz"] if m else [])],
            "knot": knot, "kn": kn, "cos": cos, "sin": sin, "nlev": lev,
            "sec": n["sec"] if n else [], "fg_q16": n["fg_q16"] if n else 0,
            "lg_q15": iround(lg), "ref": refs, "raw": (m, n),
        })
    return lanes


def cr78_bytes(lanes):
    n = 8 * 3 * 2                                       # SYN_CR78_REF_RMS
    for L in lanes:
        n += 4 * L["nmodes"] + 2 * L["nknot"] + 2 * L["nknotn"]
        n += 2 * 2 * L["nmodes"] * (L["nknot"] - 2) + 2 * len(L["nlev"])
        n += 8 * L["nsec"]
    return n


def raw_bank(name, data, roots, nknot):
    """keys.py format: levels squared to amplitudes, phases in turns, knots from the fixed grids"""
    nband = len(NOISE_BANDS) - 1
    zones, top = [], 0.0
    for root in roots:
        where = f"{name} root {root}"
        body = need(data, str(root), name)
        modes = need(body, "modes", where)
        if not 1 <= len(modes) <= 32:  # phys_add.c PX_ADD_MAXP
            fail(f"{where}: expected 1..32 partials, got {len(modes)}")
        noise = need(body, "noise", where)
        if len(noise) != nband:
            fail(f"{where}: {len(noise)} noise bands, expected {nband}")
        hz, amp, ph = [], [], []
        for i, mode in enumerate(modes):
            if len(mode) != 3:
                fail(f"{where}: mode {i} is not [hz, level, phase]")
            m_hz, m_lev, m_ph = mode
            if len(m_lev) != nknot or len(m_ph) != nknot:
                fail(f"{where}: mode {i} has {len(m_lev)}/{len(m_ph)} knots, expected {nknot}")
            a = [v * v for v in m_lev]
            hz.append(float(m_hz))
            amp.append(a)
            ph.append([v * 0.025 / (2 * math.pi) for v in m_ph])
            top = max(top, max(a))
        nz = []
        for b, row in enumerate(noise):
            if len(row) != nknot:
                fail(f"{where}: noise band {b} has {len(row)} knots, expected {nknot}")
            a = [v * v for v in row]
            nz.append(a)
            top = max(top, max(a))
        zones.append({"root": root, "hz": hz, "amp": amp, "ph": ph, "noise": nz, "cents": None,
                      "nknot": nknot, "nband": nband})
    return zones, top


def raw_sax(data, roots):
    nknot = len(SAX_MS)
    zones, top = [], 0.0
    for root in roots:
        where = f"Sax root {root}"
        body = need(data, str(root), "Sax")
        half = need(body, "half_db_down", where)
        phase = need(body, "phase", where)
        cents = need(body, "cents", where)
        air = need(body, "air", where)
        if len(half) != nknot:
            fail(f"{where}: {len(half)} half_db_down rows, expected {nknot}")
        if len(phase) != SAX_PARTIALS:
            fail(f"{where}: {len(phase)} phases, expected {SAX_PARTIALS}")
        if len(cents) != nknot or len(air) != nknot:
            fail(f"{where}: cents/air lengths {len(cents)}/{len(air)}, expected {nknot}")
        froot = 440.0 * 2 ** ((root - 69) / 12)
        hz = [h * froot for h in range(1, SAX_PARTIALS + 1)]
        amp, ph = [], []
        for h in range(SAX_PARTIALS):
            row = []
            for k, downs in enumerate(half):
                if len(downs) != SAX_PARTIALS:
                    fail(f"{where}: half_db_down knot {k} has {len(downs)} partials, expected {SAX_PARTIALS}")
                row.append(10 ** (-downs[h] / 40))
            amp.append(row)
            ph.append([phase[h] * math.pi / 127 / (2 * math.pi)] * nknot)
            top = max(top, max(row))
        nband = len(SAX_NOISE_BANDS) - 1
        nz = [[v / 2400 for v in air] for _ in range(nband)]   # every band carries the air level
        top = max(top, max(nz[0]))
        zones.append({"root": root, "hz": hz, "amp": amp, "ph": ph, "noise": nz,
                      "cents": list(cents), "nknot": nknot, "nband": nband})
    return zones, top


def quantise(name, zones, full):
    out = []
    for z in zones:
        nknot, npart = z["nknot"], len(z["hz"])
        where = f"{name} root {z['root']}"
        hz_q8 = [u32(h * 256, f"{where} partial {p} hz") for p, h in enumerate(z["hz"])]
        # the zone's fundamental: the first partial within 50 cents of a harmonic of the root's
        # equal-tempered pitch, over that harmonic number, so a fitted partial off the series (piano root
        # 36: 74.8 Hz over a 65 Hz series) does not retune the zone
        et = 440.0 * 2.0 ** ((z["root"] - 69) / 12.0)
        on = [(h, max(1, round(h / et))) for h in z["hz"]]
        on = [(h, n) for h, n in on if abs(1200.0 * math.log2(h / (n * et))) <= 50.0]
        if not on:
            fail(f"{where}: no partial within 50 cents of a harmonic of {et:.1f} Hz")
        f0_q8 = u32(on[0][0] / on[0][1] * 256, f"{where} fundamental")
        lvl = []
        for p in range(npart):
            for k in range(nknot):
                lvl.append(level_code(z["amp"][p][k], full, f"{where} partial {p} knot {k}"))
        ph = []
        for p in range(npart):
            for k in range(nknot):
                ph.append(q12_turns(z["ph"][p][k], f"{where} partial {p} knot {k}"))
        noise = []
        for b in range(z["nband"]):
            for k in range(nknot):
                noise.append(level_code(z["noise"][b][k], full, f"{where} noise {b} knot {k}"))
        cents = None
        if z["cents"] is not None:
            cents = []
            for k, c in enumerate(z["cents"]):
                v = iround(c * 16)
                if not -32768 <= v <= 32767:
                    fail(f"{where}: cents {c!r} does not fit int16 Q4")
                cents.append(v)
        out.append({"root": z["root"], "npart": npart, "f0_q8": f0_q8, "hz_q8": hz_q8, "lvl": lvl,
                    "ph": ph, "noise": noise, "cents": cents, "nknot": nknot, "nband": z["nband"]})
    return out


def build():
    voices = json.loads((SYNTH / "voices.json").read_text())
    voices.update(json.loads((SYNTH / "guitar.json").read_text()))
    tenor = json.loads((SYNTH / "tenor.json").read_text())
    out = []

    for name, knots in (("Piano", PIANO_MS), ("Flute", FLUTE_MS), ("Guitar", GUITAR_MS),
                        ("Strat", GUITAR_MS), ("Bass", GUITAR_MS)):
        raw, full = raw_bank(name, voices[name], ROOTS[name], len(knots))
        bands = []
        for lo, hi in zip(NOISE_BANDS, NOISE_BANDS[1:]):
            hz = (lo + hi) / 2
            q = hz / (hi - lo)
            gain = brick_rms(lo, hi) / band_gain(hz, q)
            bands.append({"hz": u16(hz, f"{name} band"), "q8": u16(q * 256, f"{name} band Q"),
                          "gain_q12": u16(gain * 4096, f"{name} band gain")})
        loop_a, loop_b = (400, 950) if name == "Flute" else (0, 0)
        out.append({"name": name, "raw": raw, "zones": quantise(name, raw, full),
                    "full": full, "knots": knots, "loop_a": loop_a, "loop_b": loop_b,
                    "bands": bands, "nband": len(bands), "lp_k": 0})

    raw, full = raw_sax(tenor, ROOTS["Sax"])
    bands = sax_bands()
    # tenor.py's colour is zero above 14.5 kHz; a band-pass skirt reaches Nyquist, so the white
    # noise takes a 14.5 kHz two-pole low-pass first
    out.append({"name": "Sax", "raw": raw, "zones": quantise("Sax", raw, full), "full": full,
                "knots": SAX_MS, "loop_a": 420, "loop_b": 940, "bands": bands, "nband": len(bands),
                "lp_k": onepole_k(14500)})

    for v in out:
        v["full_q16"] = q16(v["full"], f"{v['name']} full scale")
    lanes = build_cr78()
    total = sum(voice_bytes(v) for v in out) + cr78_bytes(lanes)
    if total >= MAX_BYTES:
        fail(f"{total} table bytes, over the {MAX_BYTES} budget")
    return out, lanes


def voice_bytes(v):
    n = 2 * len(v["knots"]) + 6 * len(v["bands"])
    for z in v["zones"]:
        n += 4 * len(z["hz_q8"]) + len(z["lvl"]) + 2 * len(z["ph"]) + len(z["noise"])
        if z["cents"] is not None:
            n += 2 * len(z["cents"])
    return n


def header(voices, lanes):
    nbytes = sum(voice_bytes(v) for v in voices) + cr78_bytes(lanes)
    L = ["/* generated by tools/gen_synth.py; do not edit */",
         "#ifndef FELUCCA_SYNTH_H",
         "#define FELUCCA_SYNTH_H",
         "#include <stdint.h>",
         "",
         "/* Fitted PHYS instruments and CR-78 drum models from tools/synth/ (keys.py, tenor.py,",
         " * drums.py). No recorded audio: the renderer builds the sound from these tables.",
         " *",
         " * Levels: 0 is silent; otherwise amp = 2^((v - 255) / 16) * full_scale (0.375 dB steps,",
         " * 96 dB range). Half of a level's log step is under 0.2 dB, so a rounded table value",
         " * stays inside the generator's own check.",
         " *",
         " * Partials are partial-major: value p * nknot + knot. Phase is a turn in Q12",
         " * (4096 = one cycle); the renderer adds 2 * pi * ph / 4096 to that partial's phase.",
         " * Cents is the sax pitch curve, cents * 16, interpolated over the knots (NULL otherwise).",
         " *",
         " * A syn_band_t is a 2-pole state-variable band-pass, H(f) = (u/Q) / sqrt((1 - u^2)^2 +",
         " * (u/Q)^2), u = f / hz, so the peak gain is 1. hz is the centre at the zone root's",
         " * speed (the renderer scales it with playback). gain_q12 = 4096 * target_rms / rms(H),",
         " * where rms(H) is the std a unit-std white noise gets from H at 44.1 kHz, integrated",
         " * over 0..FS/2; target_rms is sqrt(2 * bandwidth / FS) for the brick-wall bands of piano",
         " * and flute, and the rms of tenor.py's colour curve for the sax. So a band's output is",
         " * unit std for unit white noise before its noise envelope multiplies it.",
         " *",
         " * The piano/flute bands take the arithmetic midpoint of each brick-wall range and",
         " * Q = centre / (hi - lo). The sax takes three sections, one per range of the colour",
         " * curve. Each section's skirt still reaches Nyquist, where the colour is zero, so the sax",
         " * voice takes lp_k: two one-pole low-passes at 14.5 kHz on the white noise before the",
         " * bands. 0 for the piano and the guitar.",
         " *",
         " * loop_b_ms == 0 means no loop and the last knot holds; otherwise an age at loop_b_ms",
         " * wraps to loop_a_ms. Piano holds at 750 ms, flute loops 400..950 ms, sax 420..940 ms.",
         " *",
         " * The CR-78 lanes (syn_cr78_t, in DRUM-X lane order) are drums.py's strike(): a lane's modes",
         " * sum cos(2 pi hz t) * coscurve(t) + sin(2 pi hz t) * sincurve(t); its noise is unit white",
         " * noise through the all-pole filter, its unit-energy kernel, times its envelope. Knots are",
         " * 44.1 kHz frames. Curves are int16, one lane-wide scale: amplitude = value * amp_q12 / 4096",
         " * / 32767. A noise lane's filter is a cascade of 2-pole sections, each y = x + a1 y1 + a2 y2",
         " * with a1 a2 Q28 (int64 accumulation), and fg_q16 scales the whole cascade: 65536 / the",
         " * kernel's norm, so a unit-variance input keeps the unit-energy normalisation. lg_q15 takes",
         " * the lane to Q15 (the loudest hit's peak 0.85 of full scale). SYN_CR78_REF_RMS is the Q15",
         " * rms drums.py's model gives over 0..20, 20..80 and 80..300 ms (a noise lane's from its",
         " * envelope, the random sample being free).",
         " *",
         f" * SYN_TABLE_BYTES counts the numeric tables below (not the descriptor structs): {nbytes} bytes.",
         " */",
         f"#define SYN_TABLE_BYTES {nbytes}",
         "",
         "typedef struct {",
         "    uint16_t hz;            /* band-pass centre, Hz at speed 1 */",
         "    uint16_t q8;            /* Q * 256 */",
         "    uint16_t gain_q12;      /* 4096 * target std / filter std */",
         "} syn_band_t;",
         "",
         "typedef struct {",
         "    uint8_t root, npart;",
         "    uint32_t f0_q8;         /* fundamental Hz * 256 at the root: hz_q8 / f0_q8 is a partial's ratio */",
         "    const uint32_t *hz_q8;  /* [npart] partial Hz * 256 at the root */",
         "    const uint8_t *lvl;     /* [npart * nknot] log level */",
         "    const int16_t *ph;      /* [npart * nknot] turn Q12 */",
         "    const uint8_t *noise;   /* [nband * nknot] log level */",
         "    const int16_t *cents;   /* [nknot] cents * 16, or 0 */",
         "} syn_zone_t;",
         "",
         "typedef struct {",
         "    const syn_zone_t *zone; uint8_t nzone, nknot, nband;",
         "    const uint16_t *knot_ms;    /* [nknot] */",
         "    uint16_t loop_a_ms, loop_b_ms;  /* loop_b_ms 0: no loop */",
         "    const syn_band_t *band;     /* [nband] */",
         "    uint32_t full_scale_q16;    /* the amplitude level 255 means */",
         "    uint16_t lp_k;              /* two one-pole low-passes on the noise, Q16 (0 = off) */",
         "} syn_voice_t;",
         "",
         "typedef struct { int32_t a1, a2; } syn_ap_t;    /* Q28: y = x + a1 y1 + a2 y2 */",
         "",
         "typedef struct {",
         "    uint8_t nmodes, nsec, nknot, nknotn;",
         "    int32_t amp_q12;            /* one curve unit: amplitude * 4096 / 32767 */",
         "    const uint32_t *hz_q8;      /* [nmodes] mode Hz * 256, or 0 */",
         "    const uint16_t *knot;       /* [nknot] mode knots, frames at 44.1 kHz, or 0 */",
         "    const uint16_t *kn;         /* [nknotn] noise knots, or 0 */",
         "    const int16_t *mcos;        /* [nmodes * (nknot - 2)], or 0 */",
         "    const int16_t *msin;        /* [nmodes * (nknot - 2)], or 0 */",
         "    const int16_t *nlev;        /* [nknotn - 2] noise envelope, or 0 */",
         "    const syn_ap_t *sec;        /* [nsec] all-pole cascade, or 0 */",
         "    int32_t fg_q16;             /* the cascade's 65536 / norm */",
         "    int32_t lg_q15;             /* the lane's Q15 gain */",
         "} syn_cr78_t;",
         ""]

    for v in voices:
        nm = v["name"].upper()
        for zi, z in enumerate(v["zones"]):
            pre = f"SYN_{nm}_Z{zi}"
            L.append(cgen.c_array(pre + "_HZ", "uint32_t", z["hz_q8"], 12))
            L.append(cgen.c_array(pre + "_LVL", "uint8_t", z["lvl"], 26))
            L.append(cgen.c_array(pre + "_PH", "int16_t", z["ph"], 14))
            L.append(cgen.c_array(pre + "_NOISE", "uint8_t", z["noise"], 26))
            if z["cents"] is not None:
                L.append(cgen.c_array(pre + "_CENTS", "int16_t", z["cents"], 16))
        L.append(f"static const syn_zone_t SYN_{nm}_ZONE[{len(v['zones'])}] = {{")
        for zi, z in enumerate(v["zones"]):
            pre = f"SYN_{nm}_Z{zi}"
            cents = pre + "_CENTS" if z["cents"] is not None else "0"
            L.append(f"    {{{z['root']}, {z['npart']}, {z['f0_q8']}, {pre}_HZ, {pre}_LVL, {pre}_PH, "
                     f"{pre}_NOISE, {cents}}},")
        L += ["};", ""]

        L.append(cgen.c_array(f"SYN_{nm}_KNOT", "uint16_t", v["knots"], 16))
        L.append(f"static const syn_band_t SYN_{nm}_BAND[{len(v['bands'])}] = {{")
        rows = [f"{{{b['hz']}, {b['q8']}, {b['gain_q12']}}}" for b in v["bands"]]
        L.append(cgen.c_rows(rows, 4) + ",")
        L += ["};", ""]

        L += [f"static const syn_voice_t SYN_{nm} = {{",
              f"    SYN_{nm}_ZONE, {len(v['zones'])}, {len(v['knots'])}, {v['nband']},",
              f"    SYN_{nm}_KNOT, {v['loop_a']}, {v['loop_b']},",
              f"    SYN_{nm}_BAND, {v['full_q16']}u, {v['lp_k']}",
              "};", ""]

    for li, Ln in enumerate(lanes):
        pre = f"SYN_CR78_L{li}"
        if Ln["nmodes"]:
            L.append(cgen.c_array(pre + "_HZ", "uint32_t", Ln["hz_q8"], 12))
            L.append(cgen.c_array(pre + "_COS", "int16_t", Ln["cos"], 16))
            L.append(cgen.c_array(pre + "_SIN", "int16_t", Ln["sin"], 16))
            L.append(cgen.c_array(pre + "_KNOT", "uint16_t", Ln["knot"], 16))
        if Ln["nknotn"]:
            L.append(cgen.c_array(pre + "_KN", "uint16_t", Ln["kn"], 16))
        if Ln["nlev"]:
            L.append(cgen.c_array(pre + "_NL", "int16_t", Ln["nlev"], 16))
        if Ln["nsec"]:
            rows = [f"{{{a}, {b}}}" for a, b in Ln["sec"]]
            L.append(f"static const syn_ap_t {pre}_SEC[{len(rows)}] = {{")
            L.append(cgen.c_rows(rows, 4) + ",")
            L += ["};", ""]

    L.append(f"static const syn_cr78_t SYN_CR78[{CR78_NLANE}] = {{")
    for li, Ln in enumerate(lanes):
        pre = f"SYN_CR78_L{li}"
        hz = pre + "_HZ" if Ln["nmodes"] else "0"
        knot = pre + "_KNOT" if Ln["nknot"] else "0"
        kn = pre + "_KN" if Ln["nknotn"] else "0"
        mcos = pre + "_COS" if Ln["nmodes"] else "0"
        msin = pre + "_SIN" if Ln["nmodes"] else "0"
        nlev = pre + "_NL" if Ln["nlev"] else "0"
        sec = pre + "_SEC" if Ln["nsec"] else "0"
        L.append(f"    {{{Ln['nmodes']}, {Ln['nsec']}, {Ln['nknot']}, {Ln['nknotn']}, {Ln['amp_q12']}, {hz},")
        L.append(f"      {knot}, {kn}, {mcos}, {msin}, {nlev}, {sec}, {Ln['fg_q16']}, {Ln['lg_q15']}}},")
    L += ["};", ""]

    refs = [r for Ln in lanes for r in Ln["ref"]]
    L.append(cgen.c_array("SYN_CR78_REF_RMS", "int16_t", refs, 12))

    L.append("#endif")
    return "\n".join(L) + "\n"


def cr78_verify(lanes):
    """the decoded curves against drums.py's, and each cascade's 512-sample impulse response against
    the unit-energy kernel (both from the quantised numbers), with every section's poles inside"""
    curve_err = 0.0
    ir_err = 0.0
    for li, Ln in enumerate(lanes):
        m, n = Ln["raw"]
        nk2, nk2n, peak = Ln["nknot"] - 2, Ln["nknotn"] - 2, Ln["peak"]
        amp = Ln["amp_q12"] / 4096.0
        if m:
            for mi in range(Ln["nmodes"]):
                for k in range(nk2):
                    for vals, key in ((m["cos"][mi], "cos"), (m["sin"][mi], "sin")):
                        q = Ln["cos"][mi * nk2 + k] if key == "cos" else Ln["sin"][mi * nk2 + k]
                        true = vals[k]
                        dec = q * amp / 32767.0
                        curve_err = max(curve_err, abs(dec - true) / peak)
        if n:
            for k in range(nk2n):
                true = n["levels"][k]
                dec = Ln["nlev"][k] * amp / 32767.0
                curve_err = max(curve_err, abs(dec - true) / peak)
        if n:
            target = [v / n["norm"] for v in cr_kernel(n["poles"])]
            h = [1.0] + [0.0] * 511
            for a1, a2 in Ln["sec"]:
                a1, a2 = a1 / CR78_Q28, a2 / CR78_Q28
                y = [0.0] * 512
                for k in range(512):
                    y[k] = h[k] + (a1 * y[k - 1] if k >= 1 else 0) + (a2 * y[k - 2] if k >= 2 else 0)
                h = y
            out = [v * Ln["fg_q16"] / 65536.0 for v in h]
            err = math.sqrt(sum((a - b) ** 2 for a, b in zip(out, target)) / 512)
            ref = math.sqrt(sum(b * b for b in target) / 512)
            ir_err = max(ir_err, err / ref)
            for a1, a2 in Ln["sec"]:
                for r in cr_roots([a1 / CR78_Q28, a2 / CR78_Q28]):
                    if abs(r) >= 1.0:
                        fail(f"{Ln['where']}: a quantised section's pole {r!r} is not inside")
    print(f"CR78: curves {curve_err * 100:.4f} % of the lane peak, cascade IR {ir_err * 100:.3f} % rms, "
          f"poles inside")
    return not (curve_err <= 0.005 and ir_err <= 0.01)


def verify(voices, lanes):
    bad = False
    for v in voices:
        full = v["full_q16"] / 65536.0
        amp_err = ph_err = cents_err = 0.0
        for zq, zr in zip(v["zones"], v["raw"]):
            nknot, npart = zq["nknot"], zq["npart"]
            for p in range(npart):
                for k in range(nknot):
                    true = zr["amp"][p][k]
                    if true > full * 1e-4:      # above -80 dB relative to the voice full scale
                        code = zq["lvl"][p * nknot + k]
                        dec = 0.0 if code == 0 else full * 2 ** ((code - 255) / 16.0)
                        err = float("inf") if dec <= 0 else abs(20 * math.log10(dec / true))
                        amp_err = max(amp_err, err)
                    ph_err = max(ph_err, abs(zr["ph"][p][k] - zq["ph"][p * nknot + k] / 4096.0))
                for b in range(zq["nband"]):
                    for k in range(nknot):
                        true = zr["noise"][b][k]
                        if true > full * 1e-4:
                            code = zq["noise"][b * nknot + k]
                            dec = 0.0 if code == 0 else full * 2 ** ((code - 255) / 16.0)
                            err = float("inf") if dec <= 0 else abs(20 * math.log10(dec / true))
                            amp_err = max(amp_err, err)
            if zq["cents"] is not None:
                for k in range(nknot):
                    cents_err = max(cents_err, abs(zr["cents"][k] - zq["cents"][k] / 16.0))
        cents_txt = "n/a" if v["zones"][0]["cents"] is None else f"{cents_err:.4f} cent"
        print(f"{v['name']}: amp {amp_err:.4f} dB, phase {ph_err:.6f} turn, cents {cents_txt}")
        if amp_err > 0.2 or ph_err > 1 / 4096 or cents_err > 1 / 16:
            bad = True
    bad |= cr78_verify(lanes)
    if bad:
        print("gen_synth: verify FAILED")
        return 1
    print("gen_synth: verify OK")
    return 0


def main(argv):
    voices, lanes = build()
    if len(argv) > 1 and argv[1] == "--verify":
        return verify(voices, lanes)
    out = Path(argv[1]) if len(argv) > 1 else Path("build/gen/felucca_synth.h")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(header(voices, lanes))
    for v in voices:
        print(f"{v['name']}: {voice_bytes(v)} B")
    print(f"CR78: {cr78_bytes(lanes)} B")
    print(f"total: {sum(voice_bytes(v) for v in voices) + cr78_bytes(lanes)} B -> {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
