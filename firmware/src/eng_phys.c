/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* PHYS: physical models. The DSP is ported to fixed point from DaisySP (Electrosmith, Emilie Gillet;
 * MIT: phys_dsp.c) and Rings' sympathetic strings (Emilie Gillet; MIT: phys_symp.c); this file is the
 * Felucca engine around them.
 *
 * MODEL picks one of nine (the values are stored: new ones are appended):
 *   BELL    a bank of 12 band-pass modes (bells, bars, plates): STRUC stretches the partials
 *           (below 0.25 compressed, 0.25..0.3 harmonic, above more and more inharmonic), TONE
 *           keeps the high modes ringing and opens the strike, RING the decay (127 rings on),
 *           POS the strike position (the mode amplitudes follow cos(2 pi pos i), 0..1/4).
 *           Struck by an impulse into a low-pass; with BOW > 0 sustained by random hits (bowed /
 *           blown) at that level instead
 *   PLUCK   an extended Karplus-Strong string, plucked by a noise burst one period long: STRUC
 *           below ~0.25 a curved bridge (buzzy, sitar-like), above it dispersion (stiff, piano-
 *           like), TONE the burst's tone and the loop filter, RING the decay, POS the pluck
 *           position (a comb on the burst, 0 = none); BOW > 0 again sustains it by random hits
 *   MEMB    a struck drum head: the modal bank with the modes of a circular membrane. HARM blends an
 *           ideal head (inharmonic: toms, timpani) into a loaded one (harmonic overtones: a tabla-like
 *           hand drum), POS goes from the centre (round, only the circular modes) to the rim, BEND
 *           drops the pitch after the strike (up to 12 semitones); TONE, RING as BELL
 *   RESO    the plucked string with three sympathetic strings that ring along (a sitar's, a
 *           harp's): CHRD tunes them (OCT 5TH 4TH MAJ MIN SUS 7TH above the note, ROOT: the track's
 *           scale root, its fifth and octave around C3), HALO how much they take from the string, BUZZ
 *           the curved bridge; TONE, RING as PLUCK
 *   BOWED   a bowed string (phys_bow.c: stick-slip friction between two waveguides) in a viola's body:
 *           PRES the bow's pressure (low: the string breaks into its harmonics, scratches), POS the bow
 *           nearer the bridge (brighter; needs more PRES), BODY the body's resonances in the mix, EXC
 *           the rosin's noise; the bow's speed follows the track's ENV (ACC: at full velocity); TONE,
 *           RING the string's losses. A retrigger keeps bowing the sounding string
 *   PIANO, FLUTE, SAX   the fitted additive models of tools/synth/keys.py and tenor.py (phys_add.c: the
 *           partial envelopes, phase offsets and noise bands of build/gen/felucca_synth.h): NOIS the
 *           noise / breath level, TONE the spectral tilt, RING the table's decay rate, VIB the delayed
 *           5.07 Hz vibrato, ACC the velocity brightness, SCOOP the onset pitch scoop (legato glides from
 *           the previous note), EXC the attack burst. PIANO and FLUTE are polyphonic; SAX is a legato solo
 *   GUITAR  the fitted acoustic, single-coil and electric bass models of tools/synth/guitar.json, on the same
 *           state and render path: the same controls, but TYPE (E6) picks ACOUS / SINGLE / BASS where the
 *           additive models have SCOOP (no scoop here)
 * ACC is the accent at full velocity (brighter, longer, louder strike; velocity scales it), EXC
 * mixes the exciter itself into the output (the mallet / pick). The track's ENV / LFO -> FLT move TONE.
 *
 * MODEL 4 was DRUM before 1.0: the kit is its own engine now (eng_drum.c); projects and user presets
 * that saved it then load as that engine (core.h drum_from_phys; project.c by PROJ_PHYS, upreset.c by
 * record version). After 4.9 MODEL 4 is BOWED.
 *
 * DUST (resonant particles, value 2 before 1.0) was dropped: MODEL 2 is MEMB now. Projects and
 * user presets saved before say so (project.c, upreset.c) and load DUST as MODAL bowed, its nearest
 * kin (random hits into resonators): phys_legacy.
 *
 * Polyphony 3 per part (engine_t.poly): each part's voices 0..2 own a state slot in the part's engine
 * memory (engines.c eng_mem; phys_slot_of: SYMP's, the largest: the string's 512 + 128 sample lines, Q20, and three
 * 256-sample sympathetic lines, 16-bit), 12 slots in all. Voice amplitude: the track's ADSR as for every
 * engine; the presets hold SUS at 127 so the model's own decay is heard and REL damps it after the key.
 * Cost (host, 8 notes asked = 3 voices): see the README and cpu_baseline.txt. */
#include "phys_dsp.c"
#include "phys_symp.c"
#include "phys_bow.c"
#include "phys_add.c"

enum { PM_MODAL, PM_STRING, PM_MEMB, PM_SYMP, PM_BOW, PM_PIANO, PM_FLUTE, PM_SAX, PM_GUITAR, PM_COUNT };
#define PHYS_POLY 3
/* output: model 1.0 -> this (VOICE_FS scale), then a soft knee; per model (a strike of all the modes in
 * phase peaks high but is short). C4 at velocity 100 through the track, peak / rms over 0.1..0.9 s: VIOLA
 * 10381 / 2689, PIANO 17046 / 1886, FLUTE 16214 / 3519, SAX 16315 / 4848 (FLUTE / SAX scaled from the
 * measured 22912 / 4972 and 23032 / 6844 of their earlier gains) */
static const int32_t PHYS_GAIN[PM_COUNT] = {28000, 12000, 90000, 12000, 28000, 12000, 13800, 8500, 12000};

typedef struct {
    uint8_t model;               /* PM_* the state belongs to */
    union {
        px_modal_t m;            /* MODAL, MEMB */
        px_string_t s;
        px_symp_t y;
        px_bow_t b;
        px_add_t a;              /* PIANO, FLUTE, SAX, GUITAR */
    } u;
} phys_slot_t;

_Static_assert(sizeof(px_bow_t) <= sizeof(px_symp_t), "BOWED takes no more than SYMP's slot");
_Static_assert(sizeof(px_add_t) <= sizeof(px_symp_t), "PIANO / FLUTE / SAX / GUITAR take no more than SYMP's slot");
ENG_MEM_FITS("PHYS", sizeof(phys_slot_t) * PHYS_POLY);   /* (it sets ENG_MEM_PART) */

static const char *const N_PHYS_MODEL[] = {"BELL", "PLUCK", "MEMB", "RESO", "BOWED", "PIANO", "FLUTE", "SAX", "GUITAR"};
static const char *const N_PHYS_CHORD[] = {"OCT", "5TH", "4TH", "MAJ", "MIN", "SUS", "7TH", "ROOT", 0};
static const char *const N_PHYS_TYPE[] = {"ACOUS", "SINGLE", "BASS", 0};
/* per model: STRUC .. EXC under their own names (phys_desc; range and default as edit[], 0 = edit[]) */
static const param_desc_t PHYS_D_HARM = {"HARM", F_PCT, 0, 127, 64, 0, 0};
static const param_desc_t PHYS_D_BEND = {"BEND", F_PCT, 0, 127, 0, 0, 0};
static const param_desc_t PHYS_D_CHRD = {"CHRD", F_INT, 0, 127, 64, N_PHYS_CHORD, 0};
static const param_desc_t PHYS_D_HALO = {"HALO", F_PCT, 0, 127, 20, 0, 0};
static const param_desc_t PHYS_D_BUZZ = {"BUZZ", F_PCT, 0, 127, 0, 0, 0};
static const param_desc_t PHYS_D_PRES = {"PRES", F_PCT, 0, 127, 96, 0, 0};
static const param_desc_t PHYS_D_BPOS = {"POS", F_PCT, 0, 127, 56, 0, 0};   /* (nearer the bridge needs more PRES) */
static const param_desc_t PHYS_D_BODY = {"BODY", F_PCT, 0, 127, 96, 0, 0};
/* PIANO / FLUTE / SAX / GUITAR: NOIS TONE RING VIB ACC SCOOP / TYPE EXC */
static const param_desc_t PHYS_D_NOIS = {"NOIS", F_PCT, 0, 127, 64, 0, 0};
static const param_desc_t PHYS_D_TONE = {"TONE", F_PCT, 0, 127, 64, 0, 0};
static const param_desc_t PHYS_D_RING = {"RING", F_PCT, 0, 127, 64, 0, 0};
static const param_desc_t PHYS_D_VIB = {"VIB", F_PCT, 0, 127, 0, 0, 0};
static const param_desc_t PHYS_D_ACC = {"ACC", F_PCT, 0, 127, 0, 0, 0};
static const param_desc_t PHYS_D_SCOOP = {"SCOOP", F_PCT, 0, 127, 0, 0, 0};
static const param_desc_t PHYS_D_TYPE = {"TYPE", F_INT, 0, 127, 0, N_PHYS_TYPE, 0};
static const param_desc_t PHYS_D_EXC = {"EXC", F_PCT, 0, 127, 0, 0, 0};
static const param_desc_t *const PHYS_DESC[PM_COUNT][8] = {
    [PM_MEMB] = {0, &PHYS_D_HARM, 0, 0, 0, 0, &PHYS_D_BEND, 0},
    [PM_SYMP] = {0, &PHYS_D_CHRD, 0, 0, &PHYS_D_HALO, 0, &PHYS_D_BUZZ, 0},
    [PM_BOW] = {0, &PHYS_D_PRES, 0, 0, &PHYS_D_BPOS, 0, &PHYS_D_BODY, 0},
    [PM_PIANO] = {0, &PHYS_D_NOIS, &PHYS_D_TONE, &PHYS_D_RING, &PHYS_D_VIB, &PHYS_D_ACC, &PHYS_D_SCOOP,
                  &PHYS_D_EXC},
    [PM_FLUTE] = {0, &PHYS_D_NOIS, &PHYS_D_TONE, &PHYS_D_RING, &PHYS_D_VIB, &PHYS_D_ACC, &PHYS_D_SCOOP,
                  &PHYS_D_EXC},
    [PM_SAX] = {0, &PHYS_D_NOIS, &PHYS_D_TONE, &PHYS_D_RING, &PHYS_D_VIB, &PHYS_D_ACC, &PHYS_D_SCOOP,
                &PHYS_D_EXC},
    [PM_GUITAR] = {0, &PHYS_D_NOIS, &PHYS_D_TONE, &PHYS_D_RING, &PHYS_D_VIB, &PHYS_D_ACC, &PHYS_D_TYPE,
                   &PHYS_D_EXC},
};

static const param_desc_t *phys_desc(const track_t *t, uint32_t k)
{
    return k < 8u ? PHYS_DESC[(uint32_t)t->p[P_E0] % PM_COUNT][k] : 0;
}

/* SYMP: the sympathetic strings above the note, cents (CHRD's names) */
static const int16_t PHYS_CHORDS[7][PX_NSYMP] = {
    {-1200, 1200, 2400}, {700, 1200, 1900}, {500, 1200, 1700}, {400, 700, 1200},
    {300, 700, 1200}, {200, 700, 1400}, {400, 700, 1000},
};
static const int8_t PHYS_DETUNE[PX_NSYMP] = {1, -1, 0};   /* 1/16 semitone (6 cents): the strings beat a little */

/* a project or user preset saved before 1.0 (MODEL 2 was DUST): its E values as today's */
static void phys_legacy(int16_t *e)
{
    if (e[0] == 2) {                                     /* DUST -> MODAL bowed (random hits into resonators) */
        e[0] = PM_MODAL;
        e[6] = 64;
    }
}

static phys_slot_t *phys_slot_of(track_t *t, voice_t *v)
{
    uint32_t i;
    if (t < &trk[0] || t >= &trk[NPART])
        return 0;
    i = (uint32_t)(v - t->v);
    return i < PHYS_POLY ? (phys_slot_t *)ENG_MEM(t - trk) + i : 0;
}

/* a clean state for model md */
static void phys_reset(phys_slot_t *S, uint32_t md, uint32_t seed)
{
    uint32_t i, *w = (uint32_t *)&S->u;
    for (i = 0; i < sizeof S->u / 4u; i++)
        w[i] = 0;
    S->model = (uint8_t)md;
    seed |= 1u;
    switch (md) {
    case PM_STRING:
    case PM_SYMP:                                        /* (the main string is the union's px_string_t) */
        S->u.s.rng = seed;
        S->u.s.src = 1u << 30;
        break;
    case PM_BOW:
        px_bow_init(&S->u.b, seed);
        break;
    case PM_PIANO:
    case PM_FLUTE:
    case PM_SAX:
    case PM_GUITAR:
        px_add_init(&S->u.a, seed);
        break;
    default:
        S->u.m.rng = seed;
        break;
    }
}

/* the model-change reset's seed: its own xorshift per part (the note-on's stays rng(), pre-split; this one runs
 * inside the render where the parts render at once: Felucca 1.6.1's choice) */
static uint32_t phys_nz[NTRK];
static uint32_t phys_seed(track_t *t)
{
    uint32_t *z = &phys_nz[C1_PI(t)];
    if (!*z)
        *z = 0x2545F491u;                              /* (never 0: the xorshift would stick) */
    *z ^= *z << 13;
    *z ^= *z >> 17;
    *z ^= *z << 5;
    return *z;
}

static void phys_note_on(track_t *t, voice_t *v)
{
    phys_slot_t *S = phys_slot_of(t, v);
    uint32_t md = (uint32_t)t->p[P_E0] % PM_COUNT;
    int fresh;
    if (!S)
        return;
    fresh = (!v->env && !v->env_out) || S->model != md;  /* a fresh voice (not a retrigger): from rest */
    if (fresh)
        phys_reset(S, md, rng());
    switch (md) {
    case PM_MODAL:
    case PM_MEMB:
        S->u.m.trig = 1;                                 /* a retrigger strikes the ringing body again */
        break;
    case PM_BOW:                                         /* the bow keeps on the sounding string */
        break;
    case PM_PIANO:
    case PM_FLUTE:
    case PM_SAX:
    case PM_GUITAR:
        if (!fresh)
            S->u.a.trig = 1;                             /* a retrigger restarts the onset curves */
        break;
    default:                                             /* STRNG, SYMP */
        S->u.s.trig = 1;
        break;
    }
}

/* SYMP: the sympathetic strings' pitches (cycles Q32) by CHRD: a chord above the note, or ROOT */
static __attribute__((noinline)) void phys_symp_pitches(const track_t *t, const vmod_t *m, uint32_t *f)
{
    uint32_t c = (uint32_t)t->p[P_E1] >> 4, k;          /* 0..7 */
    for (k = 0; k < PX_NSYMP; k++) {
        int32_t p16 = PHYS_DETUNE[k];
        p16 += c < 7u ? m->pitch16 + ((PHYS_CHORDS[c][k] * 41) >> 8)   /* cents -> 1/16 semitones (0.16) */
                      : (48 + t->p[P_ROOT] + (k == 1u ? 7 : k == 2u ? 12 : 0)) * 16;
        f[k] = pitch_inc(clamp(p16, 0, 2047));
    }
}

static void phys_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const int16_t *p = t->p;
    phys_slot_t *S = phys_slot_of(t, v);
    uint32_t md = (uint32_t)p[P_E0] % PM_COUNT, i, f0 = m->inc;
    int32_t y[CTL], ax[CTL];
    int32_t strc = p[P_E1] * 516, brit = clamp(p[P_E2] * 516 + m->cutoff * 2, 0, 65536);   /* Q16 0..1 */
    int32_t damp = p[P_E3] * 516, pos = p[P_E4], exc = p[P_E7] * 258;   /* exc Q15 */
    int32_t bow = p[P_E6] * 206;                         /* BOW: Dust at up to 0.4 (DaisySP's sustain: 1) */
    int32_t acc = clamp(p[P_E5] * v->vel * 4, 0, 65536);   /* ACC at full velocity, Q16 */
    int32_t g = PHYS_GAIN[md];
    if (!S)
        return;
    if (n > CTL)
        n = CTL;
    if (S->model != md)                                 /* MODEL changed under a sounding note */
        phys_reset(S, md, phys_seed(t));
    switch (md) {
    case PM_MODAL: {
        px_modal_blk_t B;
        px_modal_block(&B, &S->u.m, f0, strc, brit, damp, acc, pos * 129, bow);   /* pos 0..1/4 */
        AUDIO_FAR(px_modal_run)(&B, &S->u.m, y, ax, n);
        break;
    }
    case PM_MEMB: {
        px_modal_blk_t B;
        px_memb_block(&B, &S->u.m, f0, strc, brit, damp, acc, pos * 516, p[P_E6] * 6192);   /* BEND 0..12 st */
        AUDIO_FAR(px_modal_run)(&B, &S->u.m, y, ax, n);
        break;
    }
    case PM_STRING: {
        px_string_blk_t B;
        px_string_block(&B, &S->u.s, f0, strc, brit, damp, acc, bow, pos * 516);   /* 0..1/2 period */
        px_string_excite(&B, &S->u.s, ax, n);
        px_string_run(&B, &S->u.s, ax, y, n);
        break;
    }
    case PM_BOW: {
        px_bow_blk_t B;
        px_bow_block(&B, f0, strc, brit, damp, pos * 516, acc, p[P_E6] * 516, p[P_E7] * 516, m->envq15);
        px_bow_run(&B, &S->u.b, y, ax, n);
        /* Lift the quiet part of a bow stroke before the knee. At full pressure the gain is unchanged. */
        g += (32768 - m->envq15) * 4096 / (m->envq15 + 512);
        break;
    }
    case PM_PIANO:
    case PM_FLUTE:
    case PM_SAX:
    case PM_GUITAR: {
        px_add_blk_t B;
        /* the fits' ACC is their velocity brightness; the shared accent would add to it (tenor.py has none) */
        px_add_block(&B, &S->u.a, md - PM_PIANO, (uint32_t)v->note, f0, p[P_E1], p[P_E2], p[P_E3],
                     p[P_E4], p[P_E5], p[P_E6], p[P_E7], m->cutoff - m->accent, (uint32_t)v->vel, n);
        px_add_run(&B, &S->u.a, y, ax, n);
        break;
    }
    default: {                                           /* SYMP */
        px_string_blk_t B;
        uint32_t f[PX_NSYMP];
        phys_symp_pitches(t, m, f);
        px_string_block(&B, &S->u.y.s, f0, 16384 - p[P_E6] * 129, brit, damp, acc, 0, 0);   /* BUZZ: STRUC 0.25 .. 0 */
        px_string_excite(&B, &S->u.y.s, ax, n);
        px_string_run(&B, &S->u.y.s, ax, y, n);
        AUDIO_FAR(px_symp_block)(&S->u.y, f, brit, damp, pos * 516);
        AUDIO_FAR(px_symp_run)(&S->u.y, y, y, n);
        break;
    }
    }
    for (i = 0; i < n; i++) {
        int32_t s = px_m(y[i] + px_m(ax[i], exc, 15), g, 20), a = s < 0 ? -s : s;
        if (a > 24000) {                                 /* soft knee: only peaks saturate */
            a = 24000 + (softclip(clamp(a - 24000, 0, 1 << 20) * 2) >> 1);
            s = s < 0 ? -a : a;
        }
        out[i] += voice_amp(s, m, i) * 2;
    }
}

/* MODAL partials by STRUC: 34 harmonic, 70 1 : 2.83 : 5.48 : 8.90 (a free bar, a chime: 1 : 2.76 : 5.40 : 8.93),
 * 98 1 : 3.57 : 7.65, 116 1 : 4.0 : 9.0 (a tuned bar: 1 : 4 : 10) */
static const preset_t PHYS_PRESETS[] = {
    /* name, {MODEL, STRUC, TONE, RING, POS, ACC, BOW, EXC}, {A D S R}, fenv, mono */
    {"BELL TREE", {PM_MODAL, 70, 100, 106, 12, 100, 0, 6}, {0, 100, 127, 96}, 0, 0, FX(0, 20, 30, 60)},
    {"MARIMBA", {PM_MODAL, 116, 38, 40, 24, 90, 0, 30}, {0, 90, 127, 52}, 0, 0, FX(0, 0, 15, 30)},
    {"PLUCK", {PM_STRING, 56, 72, 84, 40, 96, 0, 0}, {0, 100, 127, 58}, 0, 0, FX(0, 10, 30, 30)},
    {"BOWED METAL", {PM_MODAL, 98, 70, 112, 10, 80, 90, 0}, {60, 90, 127, 90}, 0, 0, FX(0, 40, 20, 70)},
    {"KALIMBA", {PM_MODAL, 34, 16, 56, 100, 90, 0, 48}, {0, 100, 127, 60}, 0, 0, FX(0, 10, 20, 40)},
    /* MEMB: {MODEL, HARM, TONE, RING, POS, ACC, BEND, EXC} */
    {"HAND DRUM", {PM_MEMB, 112, 76, 56, 44, 100, 14, 24}, {0, 100, 127, 64}, 0, 0, FX(0, 0, 10, 30)},
    {"TOMS", {PM_MEMB, 0, 52, 40, 30, 100, 40, 30}, {0, 100, 127, 70}, 0, 0, FX(0, 0, 0, 40)},
    /* RESO: {MODEL, CHRD, TONE, RING, HALO, ACC, BUZZ, EXC} */
    {"DRONE STRING", {PM_SYMP, 127, 80, 88, 64, 100, 92, 0}, {0, 100, 127, 90}, 0, 0, FX(0, 10, 20, 50)},
    {"HARP", {PM_SYMP, 8, 62, 74, 60, 90, 0, 0}, {0, 100, 127, 80}, 0, 0, FX(0, 20, 20, 60)},
    {"GLASS BOW", {PM_MODAL, 40, 70, 100, 20, 30, 110, 10}, {20, 80, 110, 95}, 0, 0, FX(0, 35, 25, 75)},
    /* BOWED: {MODEL, PRES, TONE, RING, POS, ACC, BODY, EXC}; a solo viola, rosin in the tone, slow in, long room */
    {"VIOLA", {PM_BOW, 100, 110, 110, 81, 60, 85, 6}, {110, 112, 2, 84}, 0, 1, FX(0, 10, 10, 80)},
    /* PLUCK into the track's DISTORT SOFT and a low-pass FILTER (a speaker cabinet): eng_drum.c CRUNCH_MODS */
    {"CRUNCH GTR", {PM_STRING, 40, 85, 80, 25, 100, 0, 0}, {0, 100, 127, 58}, 0, 0, FX(0, 10, 0, 0)},
    /* GUITAR: {MODEL, NOIS, TONE, RING, VIB, ACC, TYPE, EXC}; ACOUS, SINGLE and BASS on one model */
    {"ACOUSTIC GTR", {PM_GUITAR, 70, 64, 64, 0, 0, 0, 0}, {0, 100, 127, 69}, 0, 0, FX(0, 20, 0, 13)},
    /* PIANO / FLUTE / SAX: {MODEL, NOIS, TONE, RING, VIB, ACC, SCOOP, EXC}; S=127, R the reference release.
     * voice.c's ENV_EXP: ms(v) = 10000^(v/127), tau = ms(v) / 4.6. R 70 = 160 ms = 34.8 ms tau (piano),
     * R 60 = 77.6 ms = 16.9 ms (flute; the sax's ~17 ms is the same). core.h: retired SAMPLE / GRAIN sounds
     * take these and their indices (PHYS_P_*). */
    [PHYS_P_PIANO] = {"PIANO", PHYS_E_PIANO, {0, 100, 127, 70}, 0, 0, FX(0, 20, 30, 60)},
    [PHYS_P_FLUTE] = {"FLUTE", PHYS_E_FLUTE, {0, 100, 127, 60}, 0, 0, FX(0, 20, 30, 60)},
    /* tenor.py solo: 15 cent delayed vibrato, pressure brightness, onset scoop, breath burst; legato mono,
     * dry: the reference has no chorus, delay or reverb */
    [PHYS_P_SAX] = {"SAX", PHYS_E_SAX, {0, 100, 127, 60}, 0, 1, FX(0, 0, 0, 0)},
    {"SINGLE COIL", {PM_GUITAR, 50, 64, 64, 0, 0, 64, 0}, {0, 100, 127, 69}, 0, 0, FX(0, 20, 0, 13)},
    {"ELEC BASS", {PM_GUITAR, 14, 68, 64, 0, 0, 127, 0}, {0, 100, 127, 63}, 0, 0, FX(0, 20, 0, 0)},
    {"ICY GUITAR", {PM_STRING, 32, 69, 113, 32, 100, 0, 0}, {42, 60, 127, 84}, 0, 1, FX(0, 0, 0, 0)},
    {"DRY STING", {PM_GUITAR, 56, 92, 118, 0, 0, 64, 0}, {0, 100, 127, 26}, 0, 0, FX(0, 20, 0, 0)},
};
_Static_assert(NELEM(PHYS_PRESETS) == PHYS_P_DRY + 1u && PHYS_P_DRY > PHYS_P_ICE,
               "core.h PHYS_P_*: 13..15 are fixed, ICY GUITAR and DRY STING are appended");

static const engine_t ENG_PHYS = {
    .name = "PHYS",
    .page_title = {"BODY", "EXCT"},
    .edit = {
        {"MODEL", F_ENUM, 0, PM_COUNT - 1, 0, N_PHYS_MODEL, 0},
        {"STRUC", F_PCT, 0, 127, 64, 0, 0},
        {"TONE", F_PCT, 0, 127, 80, 0, 0},
        {"RING", F_PCT, 0, 127, 80, 0, 0},
        {"POS", F_PCT, 0, 127, 20, 0, 0},
        {"ACC", F_PCT, 0, 127, 90, 0, 0},
        {"BOW", F_PCT, 0, 127, 0, 0, 0},
        {"EXC", F_PCT, 0, 127, 0, 0, 0},
    },
    .presets = PHYS_PRESETS,
    .npresets = NELEM(PHYS_PRESETS),
    .note_on = phys_note_on,
    .render = phys_render,
    .knob = {P_E1, P_E2, P_E3, P_E4},
    .poly = PHYS_POLY,
    .desc = phys_desc,
    .mem = sizeof(phys_slot_t) * PHYS_POLY,
};
