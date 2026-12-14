/* SPDX-License-Identifier: GPL-3.0-only */
/* PHYS ADDITIVE: the fitted PIANO, FLUTE and TENOR SAX models of tools/synth/keys.py and tenor.py (and the
 * GUITAR's acoustic / single coil / bass of tools/synth/guitar.json), from the tables tools/gen_synth.py writes
 * (build/gen/felucca_synth.h). eng_phys.c includes it after
 * phys_dsp.c; the PHYS models PM_PIANO, PM_FLUTE, PM_SAX and PM_GUITAR share the state of one voice.
 *
 *   per block   px_add_block: the zone (nearest root: piano / flute / guitar; the sax's fixed thresholds), the
 *               playback ratio (the reference's floor(256 ratio) / 256 for piano, flute and guitar), the table
 *               age and its wraparound, each partial's amplitude (the log level through px_exp2), phase
 *               offset and phase increment, and the noise bands' SVF coefficients and levels
 *   per sample  px_add_run: one table sine per partial (SINE, Q15: a moment of the accumulator's index,
 *               a quarter turn on: the reference oscillators are cosines) and one band-passed white
 *               noise sample per band. The sax's noise takes a two-pole low-pass first (tenor.py's
 *               colour is zero above 14.5 kHz), so every band's skirt stops above it. Bands below
 *               9 kHz at the playback ratio run their SVF every other sample (coefficients for
 *               FS / 2), the odd sample linearly interpolated, as the reference drums do; higher
 *               bands stay full rate.
 *
 * The tables are the specification. Levels decode as amp = full_scale * 2^((v - 255) / 16); the renderer
 * drops full_scale and keeps 1.0 = full scale, so a partial's Q20 amplitude is 2^((v - 255) / 16) * 2^20
 * (a level code 0 is silence, not 2^-16). hz_q8 is divided by the zone's fundamental f0_q8 (gen_synth.py:
 * the first partial on the root's harmonic series, over its harmonic number), so the played note is
 * equal-tempered. (The fitted root frequencies themselves sit up to 17 cents flat; keys.py plays them as
 * fitted, the pitch requirement here is 3 cents.)
 * Ages: no loop holds at the last knot (piano), else an age at loop_b wraps to loop_a and the flute adds
 * the table's phase change (ph(loop_b) - ph(loop_a)) to the phase accumulator on every wrap (keys.py's
 * per-wrap phase continuation). The sax does not continue phase (tenor.py resets only the offset curve).
 *
 * Dials (PHYS_DESC): NOIS scales the bands (0 none, 64 fitted, 127 ~+12 dB), TONE tilts the partials
 * (2^(- log2(ratio)) at 0 .. 2^(0.5 log2(ratio)) at 127; the vmod cutoff moves it as brightness does in
 * phys_render), RING speeds the age (2^((64 - RING) / 32): 4x to 0.26x), VIB is tenor.py's delayed
 * 5.07 Hz vibrato (up to 30 cents, +-15 at 64) and its 1.25 Hz pressure sway, ACC the solo pressure
 * brightness, SCOOP the onset pitch scoop (and the legato start pitch / 250 ms age), EXC the attack burst.
 * The guitar has no SCOOP: its E6 is TYPE (ACOUS 0..42, SINGLE 43..85, BASS 86..127), picking one of the
 * three fitted voices (3..5 internally, so a change recaches the zone like a new voice).
 *
 * Number formats: signal Q20 (1.0 = 2^20) through to eng_phys.c; amplitude Q20, the bands' level Q16;
 * phase a turn in Q32 (offsets from the table's Q12 are shifted up 1 << 20); age Q16 ms; cents Q16.
 * Phase increments come from the voice's m->inc (pitch, bend, glide, tune) times hz/hz[0]. */

#include "felucca_synth.h"

#define PX_ADD_MAXP 32                                   /* sax zone 0: 32 partials */
#define PX_ADD_MAXB 5                                    /* piano / flute: five bands */

typedef struct {
    uint32_t ph[PX_ADD_MAXP];                            /* partial phase, turn Q32 */
    uint32_t wph[PX_ADD_MAXP];                           /* flute loop phase continuation, Q32 */
    int32_t amp_prev[PX_ADD_MAXP];                       /* last block's amplitude, Q12 (1.0 = 4096) */
    int32_t hzratio[PX_ADD_MAXP];                        /* hz / hz[0], Q16 */
    int32_t tone_log2[PX_ADD_MAXP];                      /* log2(hz / hz[0]), Q16 */
    int32_t base0[PX_ADD_MAXP], base1[PX_ADD_MAXP];      /* the knot pair's amplitudes, Q20 (level only) */
    int32_t nbase0[PX_ADD_MAXB], nbase1[PX_ADD_MAXB];    /* the bands' level, Q16 (level only) */
    uint32_t dph[PX_ADD_MAXP];                           /* flute: one wrap's phase step, Q32 */
    int32_t svf[PX_ADD_MAXB][2];                         /* the bands' SVF states, Q20 */
    px_svf_t bc[PX_ADD_MAXB];                            /* their coefficients */
    uint8_t bhalf[PX_ADD_MAXB];                          /* band runs its SVF at FS / 2 */
    int32_t nlp[2];                                      /* the noise's two low-pass states */
    uint32_t age;                                        /* table age, Q16 ms */
    uint32_t ntime;                                      /* time since the note-on, Q16 ms (capped at 2 s) */
    uint32_t vph, wph2, sph;                             /* vibrato / wobble / sway phase, Q32 */
    uint32_t rng;
    int32_t legato0;                                     /* legato start pitch, Q16 cents */
    uint32_t band_ratio;                                 /* the ratio bc was built for */
    uint32_t klast;                                      /* the knot pair base0/base1 hold */
    uint8_t voice, zone;                                 /* 0 piano, 1 flute, 2 sax, 3..5 the guitar's TYPE */
    uint8_t started, trig, legato, zone_ok, bvalid, kvalid;
    uint8_t note;                                        /* the note of the last block */
} px_add_t;

typedef struct {                                         /* per block, compact (only live partials) */
    uint32_t npart, nband;
    uint8_t idx[PX_ADD_MAXP];                            /* partial index into the zone's tables */
    int32_t inc[PX_ADD_MAXP];                            /* phase step, Q32 */
    uint32_t poff[PX_ADD_MAXP];                          /* phase offset + loop continuation, Q32 */
    int32_t amp0[PX_ADD_MAXP], ramp[PX_ADD_MAXP];        /* Q12 at sample 0, then per sample */
    int32_t ngain[PX_ADD_MAXB];                          /* noise gain, Q16 (band gain * level) */
    uint32_t lp_k;                                       /* the noise's low-pass, Q16, 0 = off */
    uint8_t half[PX_ADD_MAXB];                           /* band's SVF runs at FS / 2 */
    int32_t exc;                                         /* attack burst, Q20 (eng_phys.c adds it) */
} px_add_blk_t;

static void px_add_init(px_add_t *A, uint32_t seed)
{
    uint32_t i;
    for (i = 0; i < PX_ADD_MAXP; i++) {
        A->ph[i] = 0;
        A->wph[i] = 0;
        A->amp_prev[i] = 0;
        A->hzratio[i] = 0;
        A->tone_log2[i] = 0;
        A->base0[i] = A->base1[i] = 0;
        A->dph[i] = 0;
    }
    for (i = 0; i < PX_ADD_MAXB; i++) {
        A->svf[i][0] = A->svf[i][1] = 0;
        A->nbase0[i] = A->nbase1[i] = 0;
        A->bhalf[i] = 0;
        A->nlp[0] = A->nlp[1] = 0;
    }
    A->age = A->ntime = 0;
    A->vph = A->wph2 = A->sph = 0;
    A->rng = seed | 1u;
    A->legato0 = 0;
    A->band_ratio = 0;
    A->klast = 0;
    A->voice = A->zone = 0;
    A->started = A->trig = A->legato = A->zone_ok = A->bvalid = A->kvalid = 0;
    A->note = 0;
}

/* the fitted voices: 0 piano, 1 flute, 2 sax, 3..5 the guitar's TYPE (ACOUS, SINGLE, BASS) */
static const syn_voice_t *const PX_ADD_VOICES[6] = {
    &SYN_PIANO, &SYN_FLUTE, &SYN_SAX, &SYN_GUITAR, &SYN_STRAT, &SYN_BASS,
};

/* the zone of a note: nearest root (piano, flute, guitar), the sax's fixed split (roots 46 58 70, so 52 and 64) */
static uint32_t px_add_zone(uint32_t voice, uint32_t note)
{
    const syn_voice_t *V = PX_ADD_VOICES[voice];
    uint32_t i, best = 0, bestd = 0xFFFFu;
    if (voice == 2)
        return note <= 52u ? 0u : note <= 64u ? 1u : 2u;
    for (i = 0; i < V->nzone; i++) {
        int32_t d = (int32_t)note - (int32_t)V->zone[i].root;
        uint32_t ad = (uint32_t)(d < 0 ? -d : d);
        if (ad < bestd) {
            bestd = ad;
            best = i;
        }
    }
    return best;
}

/* log2(x / 65536), x > 0, Q16; atanh series on the mantissa (z <= 1/3, error ~1e-4) */
static int32_t px_log2(uint32_t x)
{
    int32_t i = 0, z, z2, z3, z5, z7, s;
    while (x >= (1u << 17)) {
        x >>= 1;
        i++;
    }
    while (x < 65536u) {
        x <<= 1;
        i--;
    }
    z = (int32_t)(((int64_t)(x - 65536u) << 16) / (int64_t)(x + 65536u));
    z2 = px_m(z, z, 16);
    z3 = px_m(z2, z, 16);
    z5 = px_m(z3, z2, 16);
    z7 = px_m(z5, z2, 16);
    s = z + z3 / 3 + z5 / 5 + z7 / 7;
    return i * 65536 + px_m(s, 189103, 16);               /* 2 / ln 2, Q16 */
}

/* the knot below age (Q16 ms) and the fraction to the next, both Q16 */
static void px_add_at(const syn_voice_t *V, uint32_t age, uint32_t *k, uint32_t *fr)
{
    uint32_t i = 0;
    while (i + 1u < V->nknot && ((uint32_t)V->knot_ms[i + 1u] << 16) <= age)
        i++;
    *k = i;
    if (i + 1u < V->nknot) {
        uint32_t a0 = (uint32_t)V->knot_ms[i] << 16;
        uint32_t a1 = (uint32_t)V->knot_ms[i + 1u] << 16;
        *fr = a1 > a0 ? (uint32_t)(((uint64_t)(age - a0) << 16) / (uint64_t)(a1 - a0)) : 0u;
    } else {
        *fr = 0u;
    }
}

static int32_t px_add_lerp16(const int16_t *t, uint32_t nk, uint32_t p, uint32_t k, uint32_t fr)
{
    int32_t a = t[p * nk + k], b = k + 1u < nk ? t[p * nk + k + 1u] : a;
    return a + (int32_t)(((int64_t)(b - a) * (int32_t)fr) >> 16);
}

/* log2(h): ACC's brightness exponent, Q16 (h = partial number, 1 .. 32) */
static const int32_t PX_ADD_LOG2H[33] = {
    0, 0, 65536, 103872, 131072, 152170, 169408, 183983, 196608, 207744, 217706, 226717,
    234944, 242512, 249519, 256042, 262144, 267876, 273280, 278392, 283242, 287855, 292253,
    296456, 300480, 304340, 308048, 311616, 315055, 318373, 321578, 324678, 327680,
};

/* one block. voice: 0 piano, 1 flute, 2 sax, 3 guitar (its TYPE picks the acoustic / single coil / bass voice);
 * note: the key (the zone and the reference ratio); inc: the voice's phase increment Q32; nois..exc: the dials
 * 0..127 (on the guitar scoop is TYPE); cutoff: vmod cutoff (0..127 << 8) */
static void px_add_block(px_add_blk_t *B, px_add_t *A, uint32_t voice, uint32_t note, uint32_t inc,
                         int32_t nois, int32_t tone, int32_t ring, int32_t vib, int32_t acc,
                         int32_t scoop, int32_t exc, int32_t cutoff, uint32_t vel, uint32_t n)
{
    const syn_voice_t *V;
    const syn_zone_t *Z;
    uint32_t zone;
    uint32_t nk, k, fr, p, b, active = 0;
    int32_t ratio_q16, age_step, ring_q16, pmul, sway = 65536, tone_eff, tilt, log2base = 0, acc_k = 0;
    int32_t nois_scale;

    if (voice == 3u) {                                   /* the guitar's E6 is TYPE, not SCOOP */
        voice += (uint32_t)(clamp(scoop, 0, 127) * 3) >> 7;
        scoop = 0;
    }
    V = PX_ADD_VOICES[voice];
    zone = px_add_zone(voice, note);
    Z = &V->zone[zone];
    nk = V->nknot;

    if (!A->started) {                                   /* first block of a note */
        A->started = 1;
        A->note = (uint8_t)note;
        A->age = A->ntime = 0;
        A->vph = A->wph2 = A->sph = 0;
        A->legato0 = 0;
        A->legato = 0;
    } else if (A->trig) {                                /* a retrigger or a steal (note_on ran): a fresh onset */
        A->note = (uint8_t)note;
        A->age = A->ntime = 0;
        A->vph = A->wph2 = A->sph = 0;
        A->legato0 = 0;
        A->legato = 0;
    } else if (note != A->note) {                        /* a new pitch under a held voice: legato */
        int32_t prev = A->note;
        A->note = (uint8_t)note;
        A->ntime = 0;
        A->vph = A->wph2 = A->sph = 0;
        A->legato = 1;                                   /* tenor.py joined: the slower pressure attack */
        if (scoop > 0) {                                 /* tenor.py start_pitch: glide from the last note */
            int32_t lg = (prev - (int32_t)note) * 100 * 65536;   /* Q16 cents */
            A->legato0 = px_m(lg, scoop * 65536 / 127, 16);
            A->age = 250u << 16;
        }
    }
    A->trig = 0;

    if (!A->zone_ok || A->voice != (uint8_t)voice || A->zone != (uint8_t)zone) {
        uint32_t hz0 = Z->f0_q8;
        A->voice = (uint8_t)voice;
        A->zone = (uint8_t)zone;
        A->zone_ok = 1;
        A->bvalid = 0;
        A->kvalid = 0;
        for (p = 0; p < Z->npart; p++) {
            A->hzratio[p] = (int32_t)(((uint64_t)Z->hz_q8[p] << 16) / hz0);
            A->tone_log2[p] = px_log2((uint32_t)A->hzratio[p]);
            A->ph[p] = 0;
            A->wph[p] = 0;
            A->amp_prev[p] = 0;
            A->dph[p] = 0;
        }
        if (voice == 1) {                                /* flute loops: one wrap's phase continuation */
            uint32_t ka, kb, fa, fb;
            px_add_at(V, (uint32_t)V->loop_a_ms << 16, &ka, &fa);
            px_add_at(V, (uint32_t)V->loop_b_ms << 16, &kb, &fb);
            for (p = 0; p < Z->npart; p++) {
                int32_t pa = px_add_lerp16(Z->ph, nk, p, ka, fa);
                int32_t pb = px_add_lerp16(Z->ph, nk, p, kb, fb);
                A->dph[p] = (uint32_t)(pb - pa) << 20;   /* Q12 turns -> Q32 (wraps) */
            }
        }
    }

    /* the reference's playback ratio: 2^((note - root) / 12), floored to 1/256 on piano, flute and guitar */
    ratio_q16 = (int32_t)px_exp2(((int32_t)note - (int32_t)Z->root) * 65536 / 12);
    if (voice != 2)
        ratio_q16 = ((ratio_q16 >> 8) << 8);
    if (ratio_q16 < 1)
        ratio_q16 = 1;
    ring_q16 = (int32_t)px_exp2((64 - ring) * 2048);     /* 2^((64 - RING) / 32) */
    age_step = px_m(px_m(ratio_q16, 1486, 16), ring_q16, 16);   /* Q16 ms per sample */

    /* the dials that build the amplitudes */
    nois_scale = nois > 0 ? (int32_t)px_exp2((nois - 64) * 2048) : 0;
    tone_eff = tone + (cutoff >> 8);
    tone_eff = tone_eff < 0 ? 0 : tone_eff > 127 ? 127 : tone_eff;
    tilt = tone_eff <= 64 ? (tone_eff - 64) * 1024 : (tone_eff - 64) * 520;
    if (acc > 0) {
        int32_t velq = (int32_t)((uint32_t)vel * 65536u / 100u);
        int32_t pres = (int32_t)(A->ntime / (A->legato ? 14u : 4u));   /* tenor.py: joined .014, else .004 */
        int32_t base;
        if (velq > 83230)
            velq = 83230;                                /* 1.27 */
        if (pres > 65536)
            pres = 65536;
        base = px_m(velq, pres, 16);
        base = base < 3277 ? 3277 : base > 85197 ? 85197 : base;
        log2base = px_log2((uint32_t)base);
        acc_k = px_m(acc * 65536 / 127, 42598, 16);      /* k * 0.65, Q16 */
    }

    /* pitch: tenor.py's cents curve, then the solo dials; one 2^(cents / 1200) for the block */
    {
        int32_t cents = 0;
        px_add_at(V, A->age, &k, &fr);
        if (Z->cents) {
            int32_t cv = px_add_lerp16(Z->cents, nk, 0, k, fr);
            cents += cv * 4096;                          /* Q4 cents -> Q16 */
        }
        if (scoop > 0 && !A->legato) {
            int32_t depth = (int32_t)(((int64_t)(2600 + 16 * (int32_t)vel) * 65536) / 100);
            int32_t ex = (int32_t)px_exp2(-(int32_t)(A->ntime / 26u));
            int32_t sc = px_m(depth, ex, 16);
            sc = px_m(sc, scoop * 65536 / 127, 16);
            cents -= sc;
        }
        if (A->legato0)
            cents += px_m(A->legato0, (int32_t)px_exp2(-(int32_t)(A->ntime / 6u)), 16);
        if (vib > 0) {
            int32_t fade = 0, vq, sw;
            A->vph += (uint32_t)px_m((int32_t)(n * 1486u), 332, 0);
            A->wph2 += (uint32_t)px_m((int32_t)(n * 1486u), 63, 0);
            A->sph += (uint32_t)px_m((int32_t)(n * 1486u), 82, 0);
            if (A->ntime > 180u * 65536u) {
                fade = (int32_t)((A->ntime - 180u * 65536u) / 420u);
                if (fade > 65536)
                    fade = 65536;
            }
            {
                int32_t wob = px_sin(A->wph2);
                uint32_t vp = A->vph + (uint32_t)(int32_t)(((int64_t)wob * 236223252) >> 30);   /* (phase: wraps) */
                vq = px_sin(vp) >> 15;
            }
            cents += px_m(px_m(vib * 15360, fade, 16), vq, 15);
            sw = px_m(2294, vq, 15) + px_m(2949, px_sin(A->sph) >> 15, 15);
            sway = 65536 + px_m(sw, vib * 1024, 16);
        }
        pmul = (int32_t)px_exp2(cents / 1200);
    }

    /* the two knots' amplitudes are decoded once per knot, not once per block: the age moves over a knot
     * pair for hundreds of blocks (10..100 ms), and px_exp2 is the expensive part of the setup */
    if (!A->kvalid || A->klast != k) {
        for (p = 0; p < Z->npart; p++) {
            int32_t l0 = Z->lvl[p * nk + k];
            int32_t l1 = k + 1u < nk ? Z->lvl[p * nk + k + 1u] : l0;
            A->base0[p] = l0 > 0 ? (int32_t)px_exp2((l0 - 255) * 4096) << 4 : 0;   /* Q20 */
            A->base1[p] = l1 > 0 ? (int32_t)px_exp2((l1 - 255) * 4096) << 4 : 0;
        }
        for (b = 0; b < V->nband; b++) {
            int32_t l0 = Z->noise[b * nk + k];
            int32_t l1 = k + 1u < nk ? Z->noise[b * nk + k + 1u] : l0;
            A->nbase0[b] = l0 > 0 ? (int32_t)px_exp2((l0 - 255) * 4096) : 0;      /* Q16 */
            A->nbase1[b] = l1 > 0 ? (int32_t)px_exp2((l1 - 255) * 4096) : 0;
        }
        A->klast = k;
        A->kvalid = 1;
    }

    /* amplitudes and phase offsets at the block's age */
    B->npart = 0;
    for (p = 0; p < Z->npart; p++) {
        int32_t fhz = (int32_t)(((int64_t)(Z->hz_q8[p] >> 8) * (uint32_t)ratio_q16) >> 16);
        int32_t amp = 0, phv;
        if (voice == 2 ? fhz >= 15000 : fhz >= 18500)
            continue;                                    /* the references drop these */
        phv = px_add_lerp16(Z->ph, nk, p, k, fr);
        amp = A->base0[p] + (int32_t)(((int64_t)(A->base1[p] - A->base0[p]) * (int32_t)fr) >> 16);
        if (tilt || acc) {
            int32_t ex = 0;
            if (tilt)
                ex += px_m(tilt, A->tone_log2[p], 16);
            if (acc)
                ex += px_m(px_m(acc_k, PX_ADD_LOG2H[p + 1u], 16), log2base, 16);
            if (ex > 8 * 65536)
                ex = 8 * 65536;
            if (ex)
                amp = px_m(amp, (int32_t)px_exp2(ex), 16);
        }
        if (amp > 8 << 20)
            amp = 8 << 20;
        amp = px_m(amp, sway, 16);
        amp = (amp + 128) >> 8;                          /* Q20 -> Q12: a 32-bit product in px_add_run */
        if (amp > 8 << 12)
            amp = 8 << 12;
        {
            int32_t m = (int32_t)(((int64_t)A->hzratio[p] * pmul) >> 16);
            int32_t incp = (int32_t)(((int64_t)(uint64_t)inc * m) >> 16);
            if (amp < 16) {                               /* below -48 dB of full scale: in the fit's noise */
                A->ph[p] += (uint32_t)incp * n;           /* floor; tenor.py sums every partial: keep the phase */
                A->amp_prev[p] = 0;
                continue;
            }
            active = (uint32_t)B->npart++;
            B->idx[active] = (uint8_t)p;
            /* the reference oscillators are cosines (keys.py, tenor.py): sine a quarter turn on */
            B->poff[active] = ((uint32_t)phv << 20) + A->wph[p] + 0x40000000u;
            B->inc[active] = incp;
            {
                int32_t prev = A->amp_prev[p], diff = amp - prev;
                if (diff <= amp / 16 && diff >= -(amp / 16)) {   /* < 0.5 dB a block: no per-sample ramp */
                    B->amp0[active] = amp;
                    B->ramp[active] = 0;
                } else {                                        /* attack / a fast envelope: ramp */
                    B->amp0[active] = prev;
                    B->ramp[active] = diff / (int32_t)n;
                }
                A->amp_prev[p] = amp;
            }
        }
    }

    /* the noise bands: SVF coefficients at the playback ratio, level from the table */
    B->nband = nois > 0 ? V->nband : 0;
    B->lp_k = V->lp_k;
    if (!A->bvalid || A->voice != (uint8_t)voice || A->zone != (uint8_t)zone ||
        A->band_ratio != (uint32_t)ratio_q16) {
        for (b = 0; b < V->nband; b++) {
            uint64_t fq = (uint64_t)V->band[b].hz * (uint64_t)(uint32_t)ratio_q16 * 65536u / FS;
            if (fq < 2100000000u) {
                uint32_t bh = (uint32_t)(((uint64_t)V->band[b].hz * (uint32_t)ratio_q16) >> 16);
                A->bhalf[b] = bh <= 9000u;               /* below FS / 4 and clear of the top octave */
                px_svf_coef(&A->bc[b], A->bhalf[b] ? (uint32_t)(fq << 1) : (uint32_t)fq,
                            V->band[b].q8);
            }
        }
        A->band_ratio = (uint32_t)ratio_q16;
        A->bvalid = 1;
    }
    for (b = 0; b < B->nband; b++) {
        int32_t na = 0, ng = 0;
        uint64_t fq = (uint64_t)V->band[b].hz * (uint64_t)(uint32_t)ratio_q16 * 65536u / FS;
        B->half[b] = 0;
        if (fq < 2100000000u) {
            B->half[b] = A->bhalf[b];
            na = A->nbase0[b] + (int32_t)(((int64_t)(A->nbase1[b] - A->nbase0[b]) * (int32_t)fr) >> 16);
            na = px_m(na, nois_scale, 16);
            na = px_m(na, 113510, 16);                       /* uniform white -> unit std (sqrt 3) */
            ng = (int32_t)(((int64_t)V->band[b].gain_q12 * na) >> 12);   /* Q16: one product per sample */
        }
        B->ngain[b] = ng;
    }

    /* the attack burst (tenor.py's .016 exp(-t / 43 ms), relative to the voice's full scale) */
    B->exc = 0;
    if (exc > 0) {
        /* .016 * 2^20 * 2^16 / full_scale = floor(2^40 / 1000) / full_scale, exactly: JieLi links no 64-bit divide */
        int32_t sc = (int32_t)(1099511627u / V->full_scale_q16);
        B->exc = px_m(sc, (int32_t)px_exp2(-(int32_t)(A->ntime / 30u)), 16);
    }

    /* next block's age, the loop wrap (flute: phase continuation) and the note-on clock */
    {
        uint32_t adv = (uint32_t)age_step * n;
        uint32_t age2 = A->age + adv;
        if (V->loop_b_ms) {
            uint32_t lb = (uint32_t)V->loop_b_ms << 16;
            uint32_t per = (uint32_t)(V->loop_b_ms - V->loop_a_ms) << 16;
            while (age2 >= lb) {
                age2 -= per;
                if (voice == 1)
                    for (p = 0; p < Z->npart; p++)
                        A->wph[p] += A->dph[p];
            }
        } else {
            uint32_t last = (uint32_t)V->knot_ms[nk - 1u] << 16;
            if (age2 > last)
                age2 = last;
        }
        A->age = age2;
    }
    A->ntime += n * 1486u;
    if (A->ntime > 2000u * 65536u)
        A->ntime = 2000u * 65536u;
}

/* n (<= CTL) samples: out Q20; ax = the attack burst alone (eng_phys.c mixes it in by EXC) */
static void px_add_run(const px_add_blk_t *B, px_add_t *A, int32_t *y, int32_t *ax, uint32_t n)
{
    uint32_t i, a, b;
    int32_t x[CTL];
    for (i = 0; i < n; i++)
        y[i] = 0;
    if (B->nband || B->exc) {                            /* white samples, shared by the bands */
        uint32_t step = 1u;                              /* every other one when all bands are half rate */
        if (!B->exc) {
            step = 2u;
            for (b = 0; b < B->nband; b++)
                if (!B->half[b]) {
                    step = 1u;
                    break;
                }
        }
        if (B->lp_k)
            step = 1u;                                   /* the filter runs on every sample */
        for (i = 0; i < n; i += step)
            x[i] = (int32_t)(px_rand(&A->rng) >> 11) - (1 << 20);   /* Q20, +-1 */
    }
    if (B->nband && B->lp_k) {                           /* each band's skirt reaches Nyquist */
        int32_t a0 = A->nlp[0], a1 = A->nlp[1];
        uint32_t k = B->lp_k;
        for (i = 0; i < n; i++) {
            a0 += (int32_t)px_m(k, x[i] - a0, 16);
            a1 += (int32_t)px_m(k, a0 - a1, 16);
            x[i] = a1;
        }
        A->nlp[0] = a0;
        A->nlp[1] = a1;
    }
    if (B->exc)                                          /* the onsets' white, coloured like the breath */
        for (i = 0; i < n; i++)
            ax[i] = (int32_t)(((int64_t)x[i] * B->exc) >> 20);
    else
        for (i = 0; i < n; i++)
            ax[i] = 0;
    for (a = 0; a < B->npart; a++) {
        uint32_t p = B->idx[a], po = B->poff[a], ph = A->ph[p] + po, inc = (uint32_t)B->inc[a];
        int32_t amp = B->amp0[a], st = B->ramp[a];
        if (!st) {                                       /* the block's amplitude holds (a slow envelope) */
            for (i = 0; i < n; i++) {
                int32_t s = SINE[ph >> 22];              /* Q15, 1024 points */
                y[i] += (s * amp) >> 7;                  /* Q15 * Q12 -> Q20 (a 32-bit product) */
                ph += inc;
            }
        } else {
            for (i = 0; i < n; i++) {
                int32_t s = SINE[ph >> 22];
                y[i] += (s * amp) >> 7;
                ph += inc;
                amp += st;
            }
        }
        A->ph[p] = ph - po;
    }
    for (b = 0; b < B->nband; b++) {
        px_svf_t c = A->bc[b];
        int32_t s1 = A->svf[b][0], s2 = A->svf[b][1], ng = B->ngain[b];
        if (!ng)
            continue;
        if (B->half[b]) {                                /* one SVF update per two samples */
            int32_t gp = 0;                              /* the previous even sample, already scaled */
            for (i = 0; i < n; i += 2) {
                int32_t t = px_m(c.gh, x[i] - px_m(c.rpg, s1, 28) - s2, 30), v = s1 + t, g;
                s1 = v + t;
                t = px_m(c.g, v, 28);
                s2 += t + t;
                g = px_m(v, ng, 16);
                y[i] += g;
                if (i)
                    y[i - 1u] += (gp + g) >> 1;
                gp = g;
            }
            if (!(n & 1u))                               /* the last odd sample holds */
                y[n - 1u] += gp;
        } else {
            for (i = 0; i < n; i++) {
                int32_t t = px_m(c.gh, x[i] - px_m(c.rpg, s1, 28) - s2, 30), v = s1 + t;
                s1 = v + t;
                t = px_m(c.g, v, 28);
                s2 += t + t;
                y[i] += px_m(v, ng, 16);
            }
        }
        A->svf[b][0] = s1;
        A->svf[b][1] = s2;
    }
}
