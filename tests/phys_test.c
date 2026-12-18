/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* PHYS engine test (src/eng_phys.c, src/phys_dsp.c, phys_symp.c) on the Mac, through hostsim.c
 * as regress.c.
 *   build/host/phys_test [DEMODIR]          (run_tests.sh: build/phys_demo)
 * 1. stability: every model over notes 0..127 (C-1 .. G9)
 *    and the corners of STRUC, TONE, RING, POS, BOW and EXC (full accent), one strike / pluck / hit each: the
 *    model output (Q20, before the engine's gain and knee) stays within +-16 (the strings +-24: they clip at
 *    +-20 by design, DaisySP's clamp; SYMP +-32: that string and its sympathetic strings), the mode states
 *    never reach their clamp; from C1 no DC above 2 % of the peak, and from C3 with RING 0 (not bowed) the
 *    sound has decayed by 20 dB in 1.5 s (SYMP 14 dB: its sympathetic strings ring on) (no hang; how
 *    fast is DaisySP's: a bright string rings on, its loop filter opens with BRIGHTNESS); then per model a
 *    6 s torture render: every parameter and the pitch swept over their whole range with a retrigger every
 *    0.1 s and the model switching under the notes.
 * 2. cost: the heaviest settings of each model (8 notes asked, the engine's 3 voices, as regress.c's CPU
 *    check: instructions per sample of the whole mix less the idle mix) against PHASE WIRE, the heaviest
 *    factory preset (tests/cpu_baseline.txt): at most that; the models added in 1.0 (MEMB, SYMP, BOWED) at
 *    most MODAL struck (the cost measured on the device, ~13 % per voice). The fitted additive voices
 *    (PIANO..GUITAR) take PHASE WIRE: they sum every partial of the reference fits and the sax's breath
 *    needs three noise bands, which costs more than MODAL struck (the factory sax is mono: one voice).
 * 3. demos: each factory preset playing a phrase, each model over C1 .. C7, into DEMODIR. (The drums, PHYS's
 *    MODEL DRUM before 1.0, are the DRUM engine: tests/drum_test.c.) */
#define main hostsim_main
#include "hostsim.c"
#undef main
#ifdef __APPLE__
#include <libproc.h>
#include <sys/resource.h>
#endif

static int fails;
static const char *const MN[PM_COUNT] = {"MODAL", "STRING", "MEMB", "SYMP", "BOWED", "PIANO", "FLUTE", "SAX",
                                         "GUITAR"};

/* ------------------------------------------------------------ stability --- */
typedef struct { int32_t peak; int64_t sum; uint32_t n, clamp; int32_t tail; } st_t;

/* one model, direct DSP calls (as eng_phys.c phys_render, without its gain): n samples of note at the params
 * (Q16 0..1: STRUC TONE RING POS ACC BOW EXC), struck / plucked at 0 */
static void stab_render(uint32_t md, uint32_t note, const int32_t *q, uint32_t n, st_t *r)
{
    static phys_slot_t S;
    uint32_t f0 = pitch_inc(note * 16u > 2047u ? 2047u : note * 16u), i, k, fs[PX_NSYMP];
    int32_t y[CTL], ax[CTL];
    memset(r, 0, sizeof *r);
    phys_reset(&S, md, 0x2468ACEu + note);
    if (md == PM_STRING || md == PM_SYMP) {
        S.u.s.trig = 1;
    } else if (md != PM_BOW) {
        S.u.m.trig = 1;
    }
    for (k = 0; k < PX_NSYMP; k++) {                    /* SYMP's strings, as phys_render (ROOT: C) */
        uint32_t c = (uint32_t)q[0] * 8u >> 16;
        int32_t p16 = PHYS_DETUNE[k] + (c < 7u ? (int32_t)note * 16 + ((PHYS_CHORDS[c][k] * 41) >> 8)
                             : (48 + (k == 1u ? 7 : k == 2u ? 12 : 0)) * 16);
        fs[k] = pitch_inc(p16 < 0 ? 0 : p16 > 2047 ? 2047 : p16);
    }
    for (i = 0; i < n; i += CTL) {
        for (k = 0; k < CTL; k++)
            ax[k] = 0;
        if (md == PM_MODAL || md == PM_MEMB) {
            px_modal_blk_t B;
            if (md == PM_MODAL)
                px_modal_block(&B, &S.u.m, f0, q[0], q[1], q[2], q[4], q[3] >> 2, q[5]);
            else
                px_memb_block(&B, &S.u.m, f0, q[0], q[1], q[2], q[4], q[3], q[5] ? 12 << 16 : 0);
            px_modal_run(&B, &S.u.m, y, ax, CTL);
            for (k = 0; k < B.n; k++)
                r->clamp += S.u.m.s[k][0] == (1 << 28) || S.u.m.s[k][0] == -(1 << 28) ||
                            S.u.m.s[k][1] == (1 << 28) || S.u.m.s[k][1] == -(1 << 28);
        } else if (md == PM_BOW) {                     /* bowed the first half, then lifted */
            px_bow_blk_t B;
            px_bow_block(&B, f0, q[0], q[1], q[2], q[3], q[4], q[5], q[6], i < n / 2u ? 32767 : 0);
            px_bow_run(&B, &S.u.b, y, ax, CTL);
        } else if (md == PM_STRING) {
            px_string_blk_t B;
            px_string_block(&B, &S.u.s, f0, q[0], q[1], q[2], q[4], q[5], q[3]);
            px_string_excite(&B, &S.u.s, ax, CTL);
            px_string_run(&B, &S.u.s, ax, y, CTL);
        } else if (md >= PM_PIANO) {                 /* NOIS TONE RING VIB ACC SCOOP EXC */
            px_add_blk_t B;
            px_add_block(&B, &S.u.a, md - PM_PIANO, note, f0, (int32_t)(q[0] >> 9), (int32_t)(q[1] >> 9),
                         (int32_t)(q[2] >> 9), (int32_t)(q[5] >> 9), (int32_t)(q[4] >> 9),
                         (int32_t)(q[3] >> 9), (int32_t)(q[6] >> 9), 0, 100, CTL);
            px_add_run(&B, &S.u.a, y, ax, CTL);
        } else {
            px_string_blk_t B;
            px_string_block(&B, &S.u.y.s, f0, q[5] ? 0 : 16384, q[1], q[2], q[4], 0, 0);
            px_string_excite(&B, &S.u.y.s, ax, CTL);
            px_string_run(&B, &S.u.y.s, ax, y, CTL);
            px_symp_block(&S.u.y, fs, q[1], q[2], q[3]);
            px_symp_run(&S.u.y, y, y, CTL);
        }
        for (k = 0; k < CTL; k++) {
            int32_t s = y[k] + px_m(ax[k], q[6] >> 1, 15), a = s < 0 ? -s : s;
            if (a > r->peak)
                r->peak = a;
            r->sum += s;
            r->n++;
            if (i + k >= n - n / 6u && a > r->tail)       /* the last sixth */
                r->tail = a;
        }
    }
}

static void stability(void)
{
    static const uint8_t NOTES[] = {0, 12, 24, 36, 48, 60, 72, 84, 96, 108, 120, 127};
    static const int32_t STRUC[] = {0, 16384, 17039, 39321, 65535}, C2[] = {0, 65535};
    uint32_t md, ni, a, b, c, d, e, cases = 0, bad = 0;
    int32_t worst[PM_COUNT] = {0};
    for (md = 0; md < PM_COUNT; md++)
        for (ni = 0; ni < sizeof NOTES; ni++)
            for (a = 0; a < 5u; a++)
                for (b = 0; b < 2u; b++)
                    for (c = 0; c < 3u; c++)
                        for (d = 0; d < 2u; d++)
                            for (e = 0; e < 2u; e++) {
                                /* STRUC, TONE, RING, POS, ACC, BOW, EXC */
                                int32_t q[7] = {STRUC[a], C2[b], (int32_t)c * 32767, C2[d], 65535, C2[e] * 2 / 5, 65535};
                                uint32_t note = NOTES[ni], strg = md == PM_STRING || md == PM_SYMP;
                                st_t r;
                                char why[160] = "";
                                uint32_t n = FS * 3u / 2u;
                                stab_render(md, note, q, n, &r);
                                cases++;
                                if (r.peak > worst[md])
                                    worst[md] = r.peak;
                                if (r.peak > (md == PM_SYMP ? 32 << 20 : strg ? 24 << 20 : 16 << 20))
                                    snprintf(why + strlen(why), sizeof why - strlen(why), " peak %.1f;",
                                             r.peak / 1048576.0);
                                if (r.clamp)
                                    snprintf(why + strlen(why), sizeof why - strlen(why), " %u states clamped;", r.clamp);
                                if (note >= 24u && llabs(r.sum / (int64_t)r.n) > r.peak / 50 + 64)
                                    snprintf(why + strlen(why), sizeof why - strlen(why), " DC %.4f (peak %.3f);",
                                             (double)(r.sum / (int64_t)r.n) / 1048576.0, r.peak / 1048576.0);
                                /* (PIANO / FLUTE / SAX: the flute and sax loops sustain by design) */
                                if (note >= 48u && !c && md < PM_PIANO && (!e || md >= PM_MEMB) &&
                                    r.tail * (md == PM_SYMP ? 5 : 10) > r.peak && r.tail > 64)
                                    snprintf(why + strlen(why), sizeof why - strlen(why), " not decayed (tail %.4f of %.4f);",
                                             r.tail / 1048576.0, r.peak / 1048576.0);
                                if (why[0]) {
                                    if (bad++ < 20u || getenv("ALLFAIL"))
                                        printf("phys_test: STABILITY FAIL %s note %u STRUC %d TONE %d RING %d POS %d BOW %d:%s\n",
                                               MN[md], note, q[0], q[1], q[2], q[3], q[5], why);
                                }
                            }
    printf("phys_test: stability: %u renders (%u models x notes 0..127 x STRUC, TONE, RING, POS, BOW corners), largest output",
           cases, (uint32_t)PM_COUNT);
    for (md = 0; md < PM_COUNT; md++)
        printf(" %s %.2f", MN[md], worst[md] / 1048576.0);
    printf(" (limit 16, strings 24, SYMP 32): %s\n", bad ? "FAIL" : "ok");
    fails += bad != 0;
}

/* a factory preset of each model (torture's starting sound) */
static uint32_t preset_of(uint32_t md)
{
    uint32_t i;
    for (i = 0; i < ENG_PHYS.npresets; i++)
        if ((uint32_t)ENG_PHYS.presets[i].e[0] == md)
            return i;
    return 0;
}

static uint32_t preset_by_name(const char *name)
{
    uint32_t i;
    for (i = 0; i < ENG_PHYS.npresets; i++)
        if (!strcmp(ENG_PHYS.presets[i].name, name))
            return i;
    return 0;
}

/* ------------------------------------------------- additive: pitch, table --- */
/* one model straight from the tables (phys_render's DSP, no voice gain, FX or ADSR) into out Q20 */
static void add_render(uint32_t md, uint32_t note, const int16_t *e, uint32_t vel, uint32_t frames, int32_t *out)
{
    static px_add_t A;
    uint32_t i, k, f0 = pitch_inc(note * 16u > 2047u ? 2047u : note * 16u);
    int32_t y[CTL], ax[CTL];
    px_add_init(&A, 0x13579u + note * 7u + md);
    for (i = 0; i < frames; i += CTL) {
        px_add_blk_t B;
        px_add_block(&B, &A, md - PM_PIANO, note, f0, e[1], e[2], e[3], e[4], e[5], e[6], e[7], 0, vel,
                     CTL);
        px_add_run(&B, &A, y, ax, CTL);
        for (k = 0; k < CTL; k++)
            out[i + k] = y[k];
    }
}

/* The fit's phase-offset curves move the partials' instantaneous frequency by several Hz (keys.py adds
 * shift(age) to 2 pi t hz), so a plain DFT peak reads both the amplitude and the pitch wrong. Demodulate by
 * the table's own offset first: z = x exp(-i shift(age)), then the partial is a clean tone at its nominal
 * frequency. The age follows the reference's speed and loop; the flute's per-wrap phase continuation is
 * not needed in these windows (the age stays below loop_b). */
static void demod(const int32_t *x, uint32_t n, const syn_voice_t *V, const syn_zone_t *Z, uint32_t p,
                  double speed, uint32_t start, double *zr, double *zi, double *wsum)
{
    uint32_t i;
    *wsum = 0.0;
    for (i = 0; i < n; i++) {
        double t = (double)(start + i) / FS, age = t * speed * 1000.0, win, shift;
        uint32_t k, fr;
        int32_t ph;
        if (V->loop_b_ms) {
            double lb = (double)V->loop_b_ms, per = (double)(V->loop_b_ms - V->loop_a_ms);
            while (age >= lb)
                age -= per;
        } else {
            double last = (double)V->knot_ms[V->nknot - 1u];
            if (age > last)
                age = last;
        }
        px_add_at(V, (uint32_t)(age * 65536.0 + 0.5), &k, &fr);
        ph = px_add_lerp16(Z->ph, V->nknot, p, k, fr);
        shift = 2.0 * M_PI * (double)ph / 4096.0;
        win = 0.5 - 0.5 * cos(2.0 * M_PI * (double)i / (double)(n - 1u));
        zr[i] = win * (double)x[start + i] * cos(shift);
        zi[i] = -win * (double)x[start + i] * sin(shift);
        *wsum += win;
    }
}

/* amplitude of the tone at f in a demodulated window (complex Goertzel), scaled like the signal */
static double zmag(const double *zr, const double *zi, uint32_t n, double f, double wsum)
{
    double w = 2.0 * M_PI * f / FS, c = 2.0 * cos(w), s1r = 0.0, s1i = 0.0, s2r = 0.0, s2i = 0.0;
    double re, im;
    uint32_t i;
    for (i = 0; i < n; i++) {
        double s0r = zr[i] + c * s1r - s2r, s0i = zi[i] + c * s1i - s2i;
        s2r = s1r;
        s1r = s0r;
        s2i = s1i;
        s1i = s0i;
    }
    re = s1r - cos(w) * s2r - sin(w) * s2i;
    im = s1i - cos(w) * s2i + sin(w) * s2r;
    return 2.0 * sqrt(re * re + im * im) / wsum;
}

/* For the guitars, +5 semitones can select a different root. Check all their actual roots. */
static void pitch_test(void)
{
    uint32_t vi, zi, oi, bad = 0, cases = 0, frames = (FS * 3u / 5u) / CTL * CTL;
    int32_t *buf = malloc(frames * sizeof(int32_t));
    uint32_t a = FS * 12u / 100u, len = FS * 2u / 5u;
    double *zr = malloc(4u * len * sizeof(double)), *zi2 = malloc(4u * len * sizeof(double));
    double wsum[4];
    for (vi = 0; vi < NELEM(PX_ADD_VOICES); vi++) {
        uint32_t md = vi < 3u ? PM_PIANO + vi : PM_GUITAR;
        const syn_voice_t *V = PX_ADD_VOICES[vi];
        int16_t e[8];
        uint32_t i;
        for (i = 0; i < 8u; i++)
            e[i] = ENG_PHYS.presets[preset_of(md)].e[i];
        e[1] = 0;                                       /* NOIS */
        e[4] = 0;                                       /* VIB */
        e[5] = 0;                                       /* ACC */
        e[6] = vi == 4u ? 64 : vi == 5u ? 127 : 0;      /* guitar TYPE, otherwise SCOOP off */
        e[7] = 0;                                       /* EXC */
        for (zi = 0; zi < V->nzone; zi++)
            for (oi = 0; oi < (md == PM_GUITAR ? 1u : 2u); oi++) {
                uint32_t note = (uint32_t)V->zone[zi].root + (oi ? 5u : 0u);
                double target = 440.0 * pow(2.0, ((double)note - 69.0) / 12.0);
                const syn_zone_t *Z = &V->zone[zi];
                double ratio = pow(2.0, ((double)note - (double)Z->root) / 12.0);
                double speed = md == PM_SAX ? ratio : floor(256.0 * ratio) / 256.0;
                double best = -1.0, bestc = 0.0, cents;
                uint32_t j, p, np = Z->npart < 4u ? Z->npart : 4u;
                if (note > 127u)
                    continue;
                add_render(md, note, e, 100, frames, buf);
                for (p = 0; p < np; p++)
                    demod(buf, len, V, Z, p, speed, a, zr + p * len, zi2 + p * len, &wsum[p]);
                /* the fitted fundamental can be far below the second partial (piano low zones), so the
                 * common pitch is the sum of the first partials' projections, not the fundamental alone */
                for (j = 0; j <= 100u; j++) {
                    double c = -5.0 + 10.0 * (double)j / 100.0, sum = 0.0;
                    for (p = 0; p < np; p++) {
                        double f = target * (double)Z->hz_q8[p] / (double)Z->f0_q8 *
                                   pow(2.0, c / 1200.0);
                        double m = zmag(zr + p * len, zi2 + p * len, len, f, wsum[p]);
                        sum += m * m;
                    }
                    if (sum > best) {
                        best = sum;
                        bestc = c;
                    }
                }
                cents = bestc;
                cases++;
                if (fabs(cents) > 3.0) {
                    bad++;
                    printf("phys_test: PITCH FAIL %s note %u: %+.2f cents\n", MN[md], note, cents);
                }
            }
    }
    printf("phys_test: pitch (%u notes including all guitar roots, VIB/SCOOP 0): %s\n", cases, bad ? "FAIL" : "ok");
    fails += bad != 0;
    free(buf);
    free(zr);
    free(zi2);
}

/* the ear's check on the zone tuning, independent of the tables: the loudest spectral peak of a PIANO or
 * FLUTE note lies on a whole harmonic of the note's equal-tempered pitch. A zone whose fitted first partial
 * is not its fundamental (piano root 36: 74.8 Hz over a 65 Hz series) plays every note of the zone off. */
static void harmonic_test(void)
{
    uint32_t md, zi, oi, i, bad = 0, cases = 0, frames = (FS * 3u / 5u) / CTL * CTL;
    uint32_t a = FS * 12u / 100u, len = FS * 2u / 5u;
    int32_t *buf = malloc(frames * sizeof(int32_t));
    for (md = PM_PIANO; md <= PM_FLUTE; md++) {
        const syn_voice_t *V = PX_ADD_VOICES[md - PM_PIANO];
        int16_t e[8];
        for (i = 0; i < 8u; i++)
            e[i] = ENG_PHYS.presets[preset_of(md)].e[i];
        e[1] = e[4] = e[5] = e[6] = e[7] = 0;           /* NOIS, VIB, ACC, SCOOP, EXC */
        for (zi = 0; zi < V->nzone; zi++)
            for (oi = 0; oi < 2u; oi++) {
                uint32_t note = (uint32_t)V->zone[zi].root + oi * 5u;
                double target = 440.0 * pow(2.0, ((double)note - 69.0) / 12.0), f, best = -1.0, bestf = 0.0;
                double n, cents;
                add_render(md, note, e, 100, frames, buf);
                for (f = 40.0; f < 6000.0; f *= 1.002) {        /* ~3.5 cent steps */
                    double re = 0.0, im = 0.0, m;
                    for (i = 0; i < len; i++) {
                        double w = 0.5 - 0.5 * cos(2.0 * M_PI * i / len), ph = 2.0 * M_PI * f * i / FS;
                        re += w * buf[a + i] * cos(ph);
                        im += w * buf[a + i] * sin(ph);
                    }
                    m = re * re + im * im;
                    if (m > best) {
                        best = m;
                        bestf = f;
                    }
                }
                n = floor(bestf / target + 0.5);
                cents = n < 1.0 ? 1200.0 : 1200.0 * log2(bestf / (n * target));
                cases++;
                if (fabs(cents) > 50.0) {
                    bad++;
                    printf("phys_test: HARMONIC FAIL %s note %u: loudest peak %.1f Hz is %+.0f cents off "
                           "harmonic %.0f of %.1f Hz\n", MN[md], note, bestf, cents, n, target);
                }
            }
    }
    printf("phys_test: harmonic (%u PIANO/FLUTE notes, loudest peak on a harmonic): %s\n", cases,
           bad ? "FAIL" : "ok");
    fails += bad != 0;
    free(buf);
}

/* PIANO / FLUTE / SAX share a 130 ms knot. Compare their first four partials over 80..180 ms (NOIS 0). */
static void table_test(void)
{
    uint32_t md, zi, bad = 0, cases = 0, frames = (FS * 3u / 10u) / CTL * CTL;
    int32_t *buf = malloc(frames * sizeof(int32_t));
    uint32_t a = FS * 8u / 100u, len = FS / 10u;
    double *zr = malloc(len * sizeof(double)), *zi2 = malloc(len * sizeof(double));
    for (md = PM_PIANO; md <= PM_SAX; md++) {
        const syn_voice_t *V = PX_ADD_VOICES[md - PM_PIANO];
        int16_t e[8];
        uint32_t i;
        for (i = 0; i < 8u; i++)
            e[i] = ENG_PHYS.presets[preset_of(md)].e[i];
        e[1] = 0;                                       /* NOIS */
        e[5] = 0;                                       /* ACC (velocity brightness, not the table) */
        for (zi = 0; zi < V->nzone; zi++) {
            const syn_zone_t *Z = &V->zone[zi];
            uint32_t note = Z->root, k, fr, p, r, np = Z->npart < 4u ? Z->npart : 4u;
            double target = 440.0 * pow(2.0, ((double)note - 69.0) / 12.0);
            double meas[4], ref[4];
            add_render(md, note, e, 100, frames, buf);
            px_add_at(V, 130u << 16, &k, &fr);
            for (p = 0; p < np; p++) {
                double wsum;
                int32_t lv = Z->lvl[p * V->nknot + k];   /* 130 ms is a knot (fr 0) */
                double hz = target * (double)Z->hz_q8[p] / (double)Z->f0_q8;
                demod(buf, len, V, Z, p, 1.0, a, zr, zi2, &wsum);
                meas[p] = zmag(zr, zi2, len, hz, wsum);
                ref[p] = lv;                             /* level code; the ratio follows below */
            }
            /* relative to the loudest of these partials: a quiet one (piano root 36's first, 45 dB under
             * its second) reads its neighbours' leakage */
            for (r = 0, p = 1; p < np; p++)
                if (ref[p] > ref[r])
                    r = p;
            for (p = 0; p < np && ref[r] > 0; p++) {
                double rel, exp_db;
                if (p == r || ref[p] <= 0 || ref[p] - ref[r] < -64)
                    continue;                            /* inaudible / silent: nothing to measure */
                rel = 20.0 * log10((meas[p] + 1e-9) / (meas[r] + 1e-9));
                exp_db = (ref[p] - ref[r]) * (20.0 * log10(2.0) / 16.0);
                cases++;
                if (fabs(rel - exp_db) > 1.5) {
                    bad++;
                    printf("phys_test: TABLE FAIL %s root %u partial %u: %.2f dB vs %.2f dB\n", MN[md], note,
                           p + 1u, rel, exp_db);
                }
            }
        }
    }
    printf("phys_test: table (first 4 partials at each zone root, 80..180 ms): %s\n", bad ? "FAIL" : "ok");
    fails += bad != 0;
    free(buf);
    free(zr);
    free(zi2);
}

/* TYPE changes while the same low note stays in zone zero of all three tables. */
static void guitar_test(void)
{
    static const uint8_t TYPES[] = {0, 42, 43, 85, 86, 127, 0};
    static const syn_voice_t *const EXPECT[] = {
        &SYN_GUITAR, &SYN_GUITAR, &SYN_STRAT, &SYN_STRAT, &SYN_BASS, &SYN_BASS, &SYN_GUITAR
    };
    px_add_t A;
    uint32_t i, bad = 0;
    int16_t e[8] = {PM_GUITAR, 64, 64, 64, 0, 0, 0, 0};
    int32_t audio[3][64 * CTL];
    for (i = 0; i < 3; i++) {
        const preset_t *preset = &ENG_PHYS.presets[i ? 15 + i : 12];
        e[6] = i == 0 ? 0 : i == 1 ? 64 : 127;
        bad += preset->e[0] != PM_GUITAR || preset->e[6] != e[6];
        add_render(PM_GUITAR, 52, e, 100, NELEM(audio[i]), audio[i]);
    }
    for (i = 0; i < 3; i++)
        bad += !memcmp(audio[i], audio[(i + 1) % 3], sizeof audio[i]);
    px_add_init(&A, 123u);
    for (i = 0; i < NELEM(TYPES); i++) {
        px_add_blk_t B;
        px_add_block(&B, &A, PM_GUITAR - PM_PIANO, 28, pitch_inc(28 * 16), 64, 64, 64, 0, 0, TYPES[i], 0, 0, 100, CTL);
        bad += PX_ADD_VOICES[A.voice] != EXPECT[i] || A.zone != 0;
    }
    {
        uint32_t pi = preset_by_name("DRY STING"), k;
        static const int8_t DE[8] = {PM_GUITAR, 56, 92, 118, 0, 0, 64, 0};
        static const uint8_t DENV[4] = {0, 100, 127, 26};
        const preset_t *p = &ENG_PHYS.presets[pi];
        track_t *t = &trk[0];
        int okd = pi == PHYS_P_DRY && p->fenv == 0 && p->mono == 0;
        for (k = 0; k < 8u; k++)
            okd &= p->e[k] == DE[k];
        for (k = 0; k < 4u; k++)
            okd &= p->env[k] == DENV[k];
        host_tracks_init();
        host_preset(t, ENGI_PHYS, pi);
        okd &= t->p[P_ED_FX] == 36 && t->p[P_DIST] == 114 && t->p[P_IDMODE] == IDM_SOFT &&
               t->p[P_IDMIX] == 127 && t->p[P_IFCUT] == 98 && t->p[P_IFRES] == 82 &&
               t->p[P_IFMIX] == 127 && t->p[P_CHOR] == 20 && t->p[P_DLY] == 0 && t->p[P_REV] == 0;
        bad += !okd;
    }
    printf("phys_test: GUITAR type changes under a held note: %s\n", bad ? "FAIL" : "ok");
    fails += bad != 0;
}

/* VIOLA plays docs/viola-solo's phrase (E4, then F4 legato at 3.12 s) and is held to two numbers of solo.wav,
 * mid channel RMS: the bow speaks on a slow swell (0.10-0.14 s against 0.9-1.1 s: solo.wav -9 dB, VIOLA before
 * its bow lift -33) and the legato change catches (3.12-3.17 s against 2.95-3.10 s: solo.wav -5 dB) */
static double viola_rms(const double *x, double t0, double t1)
{
    uint32_t i, a = (uint32_t)(t0 * FS), b = (uint32_t)(t1 * FS);
    double s = 0;
    for (i = a; i < b; i++)
        s += x[i] * x[i];
    return sqrt(s / (b - a));
}
static void viola_test(void)
{
    static double mid[FS * 13u / 4u];                /* 3.25 s */
    uint32_t f, k;
    double onset, change;
    host_tracks_init();
    host_preset(&trk[0], ENGI_PHYS, preset_by_name("VIOLA"));
    for (f = 0; f + CTL <= NELEM(mid); f += CTL) {
        int32_t o[2 * CTL];
        if (f == 0)
            trk_note_on(&trk[0], 64, 100);
        if (f == (uint32_t)(3.12 * FS) / CTL * CTL)
            trk_note_on(&trk[0], 65, 100);
        if (f == (uint32_t)(3.14 * FS) / CTL * CTL)
            trk_note_off(&trk[0], 64);
        mix_block(o, CTL);
        for (k = 0; k < CTL; k++)
            mid[f + k] = (o[2 * k] + o[2 * k + 1]) * 0.5;
    }
    onset = 20 * log10(viola_rms(mid, 0.10, 0.14) / viola_rms(mid, 0.9, 1.1));
    change = 20 * log10(viola_rms(mid, 3.12, 3.17) / viola_rms(mid, 2.95, 3.10));
    printf("phys_test: VIOLA bow speaks at 0.12 s %.1f dB of 1 s (>= -18), legato change %.1f dB (<= -4): %s\n",
           onset, change, onset >= -18 && change <= -4 ? "ok" : "FAIL");
    fails += !(onset >= -18 && change <= -4);
}

/* the whole engine (phys_note_on / phys_render through voice.c): every parameter and the pitch swept, a new
 * note every 0.1 s, the model switching under the notes, 8 notes asked */
static void torture(void)
{
    uint32_t md, f, bad = 0;
    int32_t peak_all = 0;
    for (md = 0; md < PM_COUNT; md++) {
        uint32_t frames = FS * 6u, nk = 0;
        int32_t peak = 0;
        host_tracks_init();
        host_preset(&trk[0], 9, preset_of(md));
        trk[0].p[P_SUS] = 127;
        for (f = 0; f < frames; f += CTL) {
            int32_t o[2 * CTL];
            uint32_t k, ph = f * 7u / FS;
            if (f % (FS / 10u) < CTL) {                     /* a new note every 0.1 s, the oldest off */
                uint32_t note = (f / (FS / 10u)) * 37u % 128u;
                if (nk >= 8u)
                    trk_note_off(&trk[0], (((f / (FS / 10u)) - 8u) * 37u) % 128u);
                trk_note_on(&trk[0], note, 1u + (note * 5u) % 127u);
                nk++;
            }
            for (k = 1; k < 8u; k++)                        /* STRUC .. EXC: triangles of different rates */
                trk[0].p[P_E0 + k] = (int16_t)(((f * (k + 2u) / 2048u) % 254u) < 127u ? (f * (k + 2u) / 2048u) % 254u
                                                                                  : 253u - (f * (k + 2u) / 2048u) % 254u);
            trk[0].p[P_E0] = (int16_t)((md + (ph > 5u)) % PM_COUNT);   /* the model switches after 5 / 7 */
            trk[0].p[P_ED_PIT] = (int16_t)(((f / 64u) % 128u) - 64);  /* pitch swept by the envelope */
            trk[0].p[P_ED_FLT] = 63;
            mix_block(o, CTL);
            for (k = 0; k < 2u * CTL; k++)
                if (abs(o[k]) > peak)
                    peak = abs(o[k]);
        }
        if (peak > peak_all)
            peak_all = peak;
        if (peak > 32767 || !peak) {
            printf("phys_test: torture %s: output peak %d\n", MN[md], peak);
            bad++;
        }
    }
    printf("phys_test: torture (all parameters and the pitch swept, retriggers, model switches, %u x 6 s): "
           "output peak %d %s\n", (uint32_t)PM_COUNT, peak_all, bad ? "FAIL" : "ok");
    fails += bad != 0;
    for (f = 0; f < NVOICE; f++)                        /* its last eight notes still hold: the demos start silent */
        trk[0].v[f].env = trk[0].v[f].stage = trk[0].v[f].active = 0;
}

/* ----------------------------------------------------------------- cost --- */
static uint64_t instr_now(void)
{
#ifdef __APPLE__
    struct rusage_info_v4 ri;
    if (!proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&ri))
        return ri.ri_instructions;
#endif
    return 0;
}

static const uint8_t CHORD8[8] = {48, 52, 55, 59, 60, 64, 67, 71};

/* instructions per sample of the mix with part 1 playing engine e (preset pi, the E values from pe if not 0),
 * 8 notes held (as regress.c job_cpu), 0 notes = idle */
static double cpu(uint32_t e, uint32_t pi, const int16_t *pe, uint32_t notes)
{
    uint32_t k, nb = FS / CTL, i;
    uint64_t i0 = 0;
    int32_t o[2 * CTL];
    pid_t pid;
    int fd[2];
    double r = 0;
    if (pipe(fd))
        return 0;
    pid = fork();                                       /* a fresh process: the state as at boot */
    if (!pid) {
        host_tracks_init();
        host_preset(&trk[0], e, pi);
        if (pe)
            for (i = 0; i < 8u; i++)
                trk[0].p[P_E0 + i] = pe[i];
        trk[0].p[P_VOICE] = V_POLY;
        trk[0].p[P_SUS] = 127;
        trk[0].p[P_AMODE] = 0;
        for (i = 0; i < notes; i++)
            trk_note_on(&trk[0], CHORD8[i], 100);
        for (k = 0; k < nb / 2u + nb; k++) {
            if (k == nb / 2u)
                i0 = instr_now();
            mix_block(o, CTL);
        }
        r = i0 ? (double)(instr_now() - i0) / (nb * CTL) : 0;
        if (write(fd[1], &r, sizeof r) != sizeof r)
            _exit(1);
        _exit(0);
    }
    close(fd[1]);
    if (read(fd[0], &r, sizeof r) != sizeof r)
        r = 0;
    close(fd[0]);
    waitpid(pid, 0, 0);
    return r;
}

static void cost(void)
{
    static const struct { const char *name; uint8_t md; int16_t e[8]; } W[] = {
        /* MODEL STRUC TONE RING POS ACC BOW EXC */
        {"MODAL struck, 12 modes", PM_MODAL, {PM_MODAL, 40, 127, 127, 64, 127, 0, 127}},
        {"MODAL bowed, 12 modes ringing", PM_MODAL, {PM_MODAL, 40, 127, 127, 64, 127, 127, 127}},
        {"STRING bowed, dispersion", PM_STRING, {PM_STRING, 127, 127, 127, 64, 127, 127, 127}},
        {"STRING plucked, curved bridge", PM_STRING, {PM_STRING, 0, 127, 127, 64, 127, 0, 127}},
        {"MEMB struck, 10 modes, bend", PM_MEMB, {PM_MEMB, 64, 127, 127, 64, 127, 127, 127}},
        {"SYMP, 3 sympathetic strings", PM_SYMP, {PM_SYMP, 64, 127, 127, 127, 127, 0, 127}},
        {"SYMP, curved bridge", PM_SYMP, {PM_SYMP, 127, 127, 127, 127, 127, 127, 127}},
        {"BOWED, body, rosin", PM_BOW, {PM_BOW, 127, 127, 127, 127, 127, 127, 127}},
        /* PIANO / FLUTE / SAX: NOIS 127, 8 notes asked -> the lowest zones, the most partials */
        {"PIANO, 21 partials, noise", PM_PIANO, {PM_PIANO, 127, 64, 64, 0, 0, 0, 0}},
        {"FLUTE, 12 partials, noise", PM_FLUTE, {PM_FLUTE, 127, 64, 64, 0, 0, 0, 0}},
        {"SAX, 32 partials, noise", PM_SAX, {PM_SAX, 127, 64, 64, 0, 0, 0, 0}},
        {"GUITAR, 19 partials, noise", PM_GUITAR, {PM_GUITAR, 127, 64, 64, 0, 0, 0, 0}},
    };
    uint32_t i, ok = 1;
    double idle = cpu(0, 0, 0, 0), wire = cpu(2, 5, 0, 8) - idle, worst = 0, modal = 0;
    if (idle <= 0) {
        printf("phys_test: cost: no instruction counter on this host (proc_pid_rusage); not checked\n");
        return;
    }
    printf("phys_test: cost, instructions per sample over the idle mix (%.0f), 8 notes asked (PHYS plays 3):\n", idle);
    printf("phys_test:   %-34s %6.0f  (the limit)\n", "PHASE WIRE (heaviest preset)", wire);
    for (i = 0; i < sizeof W / sizeof W[0]; i++) {
        double c = cpu(9, 0, W[i].e, 8) - idle, lim = wire;
        if (!i)
            modal = c;
        if (W[i].md >= PM_MEMB && W[i].md < PM_PIANO)   /* the new models: at most MODAL struck */
            lim = modal;                                /* (PIANO..GUITAR keep PHASE WIRE: see the header) */
        if (c > worst)
            worst = c;
        printf("phys_test:   %-34s %6.0f  %4.0f %% of MODAL struck  %s\n", W[i].name, c, modal > 0 ? 100 * c / modal : 0,
               c <= lim * 1.02 ? "ok" : "OVER");
        ok &= c <= lim * 1.02;                           /* (the count varies ~1 % run to run) */
    }
    printf("phys_test: cost: worst PHYS %.0f vs PHASE WIRE %.0f; MEMB, SYMP, BOWED <= MODAL struck: %s\n", worst,
           wire, ok ? "ok" : "FAIL");
    fails += !ok;
}

/* ---------------------------------------------------------------- demos --- */
static void demo_write(const char *dir, const char *name, uint32_t secs, void (*play)(uint32_t f, uint32_t arg),
                       uint32_t arg)
{
    char path[512];
    FILE *w;
    uint32_t f, frames = FS * secs;
    snprintf(path, sizeof path, "%s/%s.wav", dir, name);
    w = fopen(path, "wb");
    if (!w)
        return;
    wav_hdr(w, frames);
    for (f = 0; f < frames; f += CTL) {
        int32_t o[2 * CTL];
        uint32_t k;
        play(f, arg);
        mix_block(o, CTL);
        for (k = 0; k < CTL; k++)
            wav_put(w, o[2 * k], o[2 * k + 1]);
    }
    fclose(w);
}

/* a phrase per preset: (time in 1/8 s, note, length in 1/8 s, velocity); chords share a time.
 * PHRASE_DIV 2 means the row is on a 1/16 s grid (the additive phrases, so 0.4375 s is 7 steps). */
#define NPHRASE 20
static const uint8_t PHRASE[NPHRASE][24][4] = {
    {{0, 84, 6, 110}, {6, 91, 6, 80}, {12, 96, 6, 100}, {20, 88, 8, 70}, {28, 79, 10, 110}, {29, 86, 10, 90},
     {30, 91, 10, 90}, {44, 84, 12, 120}},                                                  /* BELL TREE */
    {{0, 60, 2, 110}, {2, 64, 2, 90}, {4, 67, 2, 90}, {6, 72, 2, 110}, {8, 71, 2, 90}, {10, 67, 2, 80},
     {12, 64, 2, 100}, {14, 55, 4, 110}, {18, 48, 4, 120}, {18, 60, 4, 90}, {24, 76, 2, 90}, {26, 79, 2, 90},
     {28, 84, 8, 120}},                                                                     /* MARIMBA */
    {{0, 48, 2, 110}, {2, 55, 2, 90}, {4, 60, 2, 100}, {6, 64, 2, 90}, {8, 67, 4, 110}, {12, 64, 2, 80},
     {14, 60, 2, 90}, {16, 36, 6, 120}, {16, 43, 6, 100}, {24, 72, 2, 110}, {26, 76, 2, 90}, {28, 79, 8, 110}},   /* PLUCK */
    {{0, 48, 20, 90}, {0, 55, 20, 90}, {4, 64, 16, 80}, {8, 71, 12, 70}, {24, 50, 18, 100}, {24, 57, 18, 90},
     {28, 65, 14, 80}},                                                                     /* BOWED METAL */
    {{0, 72, 2, 110}, {2, 76, 2, 90}, {4, 79, 2, 100}, {6, 84, 4, 110}, {10, 79, 2, 80}, {12, 76, 2, 90},
     {14, 74, 4, 100}, {20, 67, 2, 110}, {22, 72, 2, 90}, {24, 76, 6, 120}},                 /* KALIMBA */
    {{0, 62, 1, 120}, {2, 62, 1, 80}, {3, 69, 1, 100}, {4, 50, 2, 120}, {6, 62, 1, 90}, {7, 69, 1, 100},
     {8, 62, 1, 120}, {10, 50, 1, 100}, {11, 62, 1, 80}, {12, 69, 2, 110}, {14, 50, 2, 120}, {16, 62, 1, 120},
     {18, 62, 1, 80}, {19, 69, 1, 100}, {20, 50, 2, 120}, {22, 74, 1, 90}, {23, 69, 1, 100}},   /* HAND DRUM */
    {{0, 50, 2, 120}, {2, 48, 2, 110}, {4, 45, 2, 110}, {6, 43, 2, 120}, {8, 40, 4, 120}, {16, 52, 1, 100},
     {17, 50, 1, 100}, {18, 48, 1, 110}, {19, 45, 1, 110}, {20, 43, 2, 120}, {22, 40, 6, 127}},   /* TOMS */
    {{0, 60, 8, 110}, {8, 62, 4, 90}, {12, 63, 4, 100}, {16, 67, 8, 110}, {24, 65, 4, 90}, {28, 63, 4, 100},
     {32, 62, 4, 90}, {36, 60, 12, 120}},                                                   /* DRONE STRING */
    {{0, 48, 6, 100}, {1, 55, 6, 90}, {2, 60, 6, 90}, {3, 64, 6, 100}, {4, 67, 6, 90}, {5, 72, 6, 100},
     {12, 53, 6, 100}, {13, 57, 6, 90}, {14, 60, 6, 90}, {15, 65, 6, 100}, {16, 69, 6, 90}, {17, 72, 8, 110},
     {24, 76, 8, 110}},                                                                     /* HARP */
    {{0, 60, 12, 90}, {0, 67, 12, 80}, {0, 72, 12, 70}, {12, 63, 12, 90}, {12, 70, 12, 80}, {12, 75, 12, 70},
     {24, 65, 12, 90}, {24, 72, 12, 80}, {24, 77, 12, 70}},                                 /* GLASS BOW */
    {{0, 62, 10, 90}, {10, 65, 3, 80}, {13, 64, 3, 80}, {16, 62, 6, 90}, {22, 57, 12, 100}, {34, 58, 4, 80},
     {38, 57, 4, 80}, {42, 50, 14, 110}},                                                   /* VIOLA */
    {{0, 40, 1, 110}, {0, 47, 1, 110}, {0, 52, 1, 110}, {2, 40, 1, 110}, {2, 47, 1, 110}, {2, 52, 1, 110},
     {4, 40, 8, 115}, {4, 47, 8, 115}, {4, 52, 8, 115}, {16, 43, 1, 110}, {16, 50, 1, 110}, {16, 55, 1, 110},
     {18, 43, 8, 115}, {18, 50, 8, 115}, {18, 55, 8, 115}, {32, 45, 1, 110}, {32, 52, 1, 110}, {32, 57, 1, 110},
     {34, 45, 1, 110}, {34, 52, 1, 110}, {34, 57, 1, 110}, {36, 40, 12, 118}, {36, 47, 12, 118}, {36, 52, 12, 118}},
                                                                                            /* CRUNCH GTR */
    {{0, 43, 5, 112}, {0, 59, 5, 106}, {0, 67, 5, 100}, {8, 48, 5, 112}, {8, 60, 5, 106}, {8, 64, 5, 100},
     {16, 50, 5, 112}, {16, 62, 5, 106}, {16, 66, 5, 100}, {24, 43, 5, 116}, {24, 55, 5, 110}, {24, 67, 5, 104},
     {32, 48, 2, 102}, {34, 55, 2, 92}, {36, 60, 2, 102}, {38, 64, 2, 92}, {40, 67, 4, 112}},
                                                                                            /* ACOUSTIC GTR */
    /* 1/16 s grid: keys.py / tenor.py, one note every 0.5 s from 0.125 s, held 0.4375 s (the last 1 s) */
    {{2, 48, 7, 100}, {10, 55, 7, 80}, {18, 60, 7, 95}, {26, 64, 7, 87}, {34, 67, 7, 108}, {42, 60, 16, 95}},
                                                                                            /* PIANO */
    {{2, 72, 7, 100}, {10, 76, 7, 80}, {18, 79, 7, 95}, {26, 77, 7, 87}, {34, 74, 7, 108}, {42, 72, 16, 95}},
                                                                                            /* FLUTE */
    {{2, 53, 7, 100}, {10, 57, 7, 80}, {18, 60, 7, 95}, {26, 63, 7, 87}, {34, 60, 7, 108}, {42, 53, 16, 95}},
                                                                                            /* SAX */
    {{0, 40, 5, 112}, {0, 52, 5, 100}, {0, 59, 5, 96}, {8, 43, 5, 112}, {8, 55, 5, 100}, {8, 62, 5, 96},
     {16, 45, 5, 112}, {16, 57, 5, 100}, {16, 64, 5, 96}, {24, 40, 8, 116}, {24, 52, 8, 108}, {24, 59, 8, 104}},
                                                                                            /* SINGLE COIL */
    {{0, 28, 3, 116}, {3, 28, 3, 84}, {6, 31, 3, 110}, {9, 33, 3, 108}, {12, 28, 6, 118}, {20, 26, 3, 116},
     {23, 26, 3, 84}, {26, 28, 3, 110}, {29, 31, 3, 108}, {32, 26, 8, 120}},
                                                                                            /* ELEC BASS */
    {{0, 52, 6, 110}, {7, 54, 6, 100}, {14, 50, 6, 100}, {21, 52, 8, 120}}, /* ICY GUITAR */
    {{0, 38, 1, 116}, {0, 45, 1, 108}, {0, 50, 1, 104}, {1, 38, 1, 92}, {1, 45, 1, 88}, {1, 50, 1, 84},
     {2, 38, 2, 112}, {2, 45, 2, 104}, {2, 50, 2, 100}, {4, 41, 1, 116}, {4, 48, 1, 108}, {4, 53, 1, 104},
     {5, 41, 1, 92}, {5, 48, 1, 88}, {5, 53, 1, 84}, {6, 41, 2, 112}, {6, 48, 2, 104}, {6, 53, 2, 100},
     {8, 43, 2, 114}, {8, 50, 2, 106}, {8, 55, 2, 102}, {10, 48, 2, 120}, {10, 55, 2, 112}, {10, 60, 2, 108}},
                                                                                            /* DRY STING */
};
static const uint8_t PHRASE_DIV[NPHRASE] = {[13] = 2, [14] = 2, [15] = 2, [19] = 2};
static void play_preset(uint32_t f, uint32_t pi)
{
    uint32_t k, step = FS / (8u * (PHRASE_DIV[pi] ? PHRASE_DIV[pi] : 1u));
    if (!f) {
        host_tracks_init();
        host_preset(&trk[0], 9, pi);
    }
    if (f % step >= CTL)
        return;
    for (k = 0; k < 24u && PHRASE[pi][k][3]; k++) {
        uint32_t t = PHRASE[pi][k][0] * step;
        if (f / step == PHRASE[pi][k][0] && f >= t)
            trk_note_on(&trk[0], PHRASE[pi][k][1], PHRASE[pi][k][3]);
        if (f / step == (uint32_t)PHRASE[pi][k][0] + PHRASE[pi][k][2])
            trk_note_off(&trk[0], PHRASE[pi][k][1]);
    }
}

/* tenor.py's solo event list: (start ms, length ms, note, velocity), played legato on the SAX preset */
static const struct { uint16_t ms, len; uint8_t note, vel; } SAX_SOLO[] = {
    {100, 420, 53, 79}, {495, 210, 56, 86}, {690, 815, 58, 98}, {1610, 280, 60, 74},
    {1870, 195, 61, 83}, {2050, 230, 60, 87}, {2265, 915, 58, 100}, {3490, 145, 53, 78},
    {3650, 185, 56, 88}, {3850, 250, 58, 105}, {4075, 330, 61, 109}, {4390, 830, 65, 112},
    {5330, 410, 63, 83}, {5710, 200, 61, 90}, {5900, 205, 60, 88}, {6080, 1450, 58, 95},
};
static void play_sax_solo(uint32_t f, uint32_t arg)
{
    uint32_t i, n = NELEM(SAX_SOLO), ms = FS / 1000u;
    (void)arg;
    if (!f) {
        host_tracks_init();
        host_preset(&trk[0], 9, preset_by_name("SAX"));
        trk[0].p[P_SUS] = 127;
    }
    for (i = 0; i < n; i++) {                           /* the next note first: legato keeps the old one */
        uint32_t s = SAX_SOLO[i].ms * ms;
        if (f <= s && s < f + CTL)
            trk_note_on(&trk[0], SAX_SOLO[i].note, SAX_SOLO[i].vel);
    }
    for (i = 0; i < n; i++) {
        uint32_t e = (SAX_SOLO[i].ms + SAX_SOLO[i].len) * ms;
        uint32_t nx = (i + 1u < n ? SAX_SOLO[i + 1u].ms : 8000u) * ms;
        if (e > nx)
            e = nx;                                     /* a joined note lasts until the next one */
        if (f <= e && e < f + CTL)
            trk_note_off(&trk[0], SAX_SOLO[i].note);
    }
}
/* a model's defaults (edit[] def) over C1 .. C7: a note every 0.6 s, one octave apart */
static void play_model(uint32_t f, uint32_t md)
{
    uint32_t i, step = FS * 6u / 10u, n = f / step, cnt = 7u, base = 24u, iv = 12u;
    if (!f) {
        host_tracks_init();
        host_preset(&trk[0], 9, 0);
        trk[0].p[P_E0] = (int16_t)md;
        for (i = 1; i < 8u; i++)                        /* (the model's own defaults where it has them) */
            trk[0].p[P_E0 + i] = phys_desc(&trk[0], i) ? phys_desc(&trk[0], i)->def : ENG_PHYS.edit[i].def;
        trk[0].p[P_REL] = 70;
    }
    if (f % step < CTL && n < cnt)
        trk_note_on(&trk[0], base + iv * n, 110);
    if (f % step < CTL && n >= 1u && n <= cnt)
        trk_note_off(&trk[0], base + iv * (n - 1u));
}

static void demos(const char *dir)
{
    static const char *const MD[PM_COUNT] = {"model_modal", "model_string", "model_memb", "model_symp", "model_bowed",
                                             "model_piano", "model_flute", "model_sax", "model_guitar"};
    uint32_t i;
    char name[64];
    for (i = 0; i < ENG_PHYS.npresets && i < NPHRASE; i++) {
        uint32_t k, j = 0;
        for (k = 0; ENG_PHYS.presets[i].name[k] && j + 1u < sizeof name; k++)
            name[j++] = ENG_PHYS.presets[i].name[k] == ' ' ? '_' : (char)(ENG_PHYS.presets[i].name[k] | 0x20);
        name[j] = 0;
        demo_write(dir, name, 8, play_preset, i);
    }
    for (i = 0; i < PM_COUNT; i++)
        demo_write(dir, MD[i], 5, play_model, i);
    demo_write(dir, "sax_solo", 8, play_sax_solo, 0);
    printf("phys_test: demos in %s: %u presets, %u models\n", dir, ENG_PHYS.npresets, (uint32_t)PM_COUNT);
}

/* the accepted Trem5b ICY GUITAR preset (PHYS_P_ICE) and its ICE_MODS after a preset load */
static void icy_guitar_test(void)
{
    static const int16_t E[8] = {PM_STRING, 32, 69, 113, 32, 100, 0, 0};
    static const uint8_t ENV[4] = {42, 60, 127, 84};
    static const struct { const char *name; uint32_t id; int32_t want; } P[] = {
        {"P_VOICE", P_VOICE, V_MONO}, {"P_GLIDE", P_GLIDE, 36}, {"P_SPRD", P_SPRD, 0},
        {"P_REV", P_REV, 96}, {"P_ED_FX", P_ED_FX, -23}, {"P_DIST", P_DIST, 76},
        {"P_IDMODE", P_IDMODE, IDM_HARD}, {"P_IDMIX", P_IDMIX, 78},
        {"P_IFTYPE", P_IFTYPE, IFT_BP}, {"P_IFCUT", P_IFCUT, 59}, {"P_IFRES", P_IFRES, 24},
        {"P_IFMIX", P_IFMIX, 14}, {"P_IORD", P_IORD, IORD_DEF}, {"P_CHOR", P_CHOR, FX_POS_DEF},
        {"P_DLY", P_DLY, 0},
    };
    const preset_t *p = &ENG_PHYS.presets[PHYS_P_ICE];
    track_t *t = &trk[0];
    uint32_t i, bad = 0;
    host_tracks_init();
    host_preset(t, ENGI_PHYS, PHYS_P_ICE);
    if (strcmp(p->name, "ICY GUITAR")) {
        printf("phys_test: ICY GUITAR FAIL name %s (want ICY GUITAR)\n", p->name);
        bad++;
    }
    if (t->preset != PHYS_P_ICE) {
        printf("phys_test: ICY GUITAR FAIL preset %u (want %u)\n", t->preset, PHYS_P_ICE);
        bad++;
    }
    for (i = 0; i < 8u; i++)
        if (t->p[P_E0 + i] != E[i]) {
            printf("phys_test: ICY GUITAR FAIL E%u %d (want %d)\n", i, t->p[P_E0 + i], E[i]);
            bad++;
        }
    for (i = 0; i < 4u; i++)
        if (t->p[P_ATK + i] != ENV[i]) {
            printf("phys_test: ICY GUITAR FAIL ENV %u %d (want %d)\n", i, t->p[P_ATK + i], ENV[i]);
            bad++;
        }
    for (i = 0; i < NELEM(P); i++)
        if (t->p[P[i].id] != P[i].want) {
            printf("phys_test: ICY GUITAR FAIL %s %d (want %d)\n", P[i].name, t->p[P[i].id], P[i].want);
            bad++;
        }
    printf("phys_test: ICY GUITAR preset and ICE_MODS: %s\n", bad ? "FAIL" : "ok");
    fails += bad != 0;
}

int main(int argc, char **argv)
{
    if (ENG_PHYS.npresets > NPHRASE) {
        printf("phys_test: %u factory presets, %u demo phrases: add one\n", ENG_PHYS.npresets, NPHRASE);
        fails++;
    }
    if (!getenv("NOCOST"))
        cost();                                         /* first: its children start from a clean state */
    stability();
    pitch_test();
    harmonic_test();
    table_test();
    guitar_test();
    icy_guitar_test();
    viola_test();
    torture();
    if (argc > 1)
        demos(argv[1]);
    printf("phys_test: %s\n", fails ? "FAILED" : "all checks ok");
    return fails != 0;
}
