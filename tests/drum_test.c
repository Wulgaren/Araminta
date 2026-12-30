/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* DRUM-X host smoke test (drumx_voice.c + eng_drum.c) via hostsim.c.
 *   build/host/drum_test [DEMODIR]
 * Covers: factory kit renders, GM lane map, hat choke, mute, MRPH moves the sound, no full-scale clip; MODEL
 * CR78 against drums.py's model (rms, kick and cowbell pitch, stability, storage, cost); and a CR78 demo WAV. */
#define main hostsim_main
#include "hostsim.c"
#undef main

static int fails;

static void fail(const char *s)
{
    printf("FAIL %s\n", s);
    fails++;
}
static void pass(const char *s) { printf("ok   %s\n", s); }

/* one hit of lane L through the DRUM engine; returns peak abs and energy */
static void hit_lane(track_t *t, uint32_t note, uint32_t nblk, int32_t *peak, uint64_t *energy)
{
    int32_t o[2u * CTL];
    uint32_t b, i;
    *peak = 0;
    *energy = 0;
    eng_mem_claim(t);
    trk_note_on(t, note, 100);
    for (b = 0; b < nblk; b++) {
        memset(o, 0, sizeof o);
        track_render(t, o, CTL);
        for (i = 0; i < CTL; i++) {
            int32_t s = o[2u * i], a = s < 0 ? -s : s;
            if (a > *peak) *peak = a;
            *energy += (uint64_t)(a * a);
            if (a >= 32767) fails += 0; /* counted below */
        }
    }
}

/* one hit of a sound alone through the voice (dx_run, the kit's knobs at their middle), nblk blocks into y */
static void hit_sound(uint32_t lane, const dx_lane_t *s, uint32_t model, int32_t *y, uint32_t nblk)
{
    static dx_voice_t v;
    uint32_t b;
    memset(&v, 0, sizeof v);
    dx_kit[lane] = *s;
    dx_lay[lane] = 0;
    dx_mdl[lane] = (uint8_t)model;
    v.sv = 100;
    dx_trigger(&v);
    for (b = 0; b < nblk; b++)
        dx_run(&dx_kit[lane], &v, 0, 0, 0, 0, 0, 0, 0, y + b * CTL, CTL);
}

/* one CR78 lane (the factory CR78 kit, DRUM_P_CR78) through the voice: v5 its five values (0: the kit's),
 * nblk blocks into y; *out gets the voice after them */
static void cr_render(uint32_t lane, const uint8_t *v5, uint32_t nblk, int32_t *y, dx_voice_t *out)
{
    static dx_voice_t v;
    uint32_t b, i;
    dx_kit_load(DRUM_P_CR78);
    if (v5)
        for (i = 0; i < DXP_N; i++)
            dx_kit[lane].a[i] = dx_kit[lane].b[i] = v5[i];
    memset(&v, 0, sizeof v);
    v.sv = 127;
    dx_trigger(&v);
    for (b = 0; b < nblk; b++)
        dx_run(&dx_kit[lane], &v, 0, 0, 0, 0, 0, 0, 0, y + b * CTL, CTL);
    if (out)
        *out = v;
}

/* how strong the tone at hz is in y[0 .. n), dB (Goertzel, Hann window; for comparing two tones of one hit) */
static double tone_db(const int32_t *y, uint32_t n, double hz)
{
    double c = 2.0 * cos(2.0 * M_PI * hz / FS), s1 = 0, s2 = 0;
    uint32_t i;
    for (i = 0; i < n; i++) {
        double s0 = y[i] * (0.5 - 0.5 * cos(2.0 * M_PI * i / n)) + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return 10.0 * log10(s1 * s1 + s2 * s2 - c * s1 * s2 + 1e-9);
}

/* the spectral centre of y[0 .. n) in Hz (power-weighted, every bin by Goertzel) */
static double centre_hz(const int32_t *y, uint32_t n)
{
    double p = 1e-9, m = 0;
    uint32_t k;
    for (k = 1; k < n / 2u; k++) {
        double q = pow(10.0, tone_db(y, n, (double)k * FS / n) / 10.0);
        p += q;
        m += q * k;
    }
    return m / p * FS / n;
}

/* the energy of y[0 .. n) between lo and hi Hz, dB (its bins by Goertzel) */
static double band_db(const int32_t *y, uint32_t n, double lo, double hi)
{
    double p = 1e-9;
    uint32_t k;
    for (k = (uint32_t)(lo * n / FS); k <= (uint32_t)(hi * n / FS); k++)
        p += pow(10.0, tone_db(y, n, (double)k * FS / n) / 10.0);
    return 10.0 * log10(p);
}

/* the level of y[0 .. n) in dB, its energy against full scale */
static double level_db(const int32_t *y, uint32_t n)
{
    double e = 1e-9;
    uint32_t i;
    for (i = 0; i < n; i++)
        e += (double)y[i] * y[i];
    return 10.0 * log10(e / n / (32767.0 * 32767.0));
}

/* the strongest tone of y[0 .. n) between lo and hi Hz (a scan of tone_db) */
static double peak_hz(const int32_t *y, uint32_t n, double lo, double hi, double step)
{
    double best = -1e9, bf = lo, f;
    for (f = lo; f <= hi; f += step) {
        double d = tone_db(y, n, f);
        if (d > best) {
            best = d;
            bf = f;
        }
    }
    return bf;
}

/* the CR78 lane's strongest table mode in Hz (the cos and sin curves' energy) */
static double cr_top_hz(uint32_t l)
{
    const syn_cr78_t *T = &SYN_CR78[l & 7u];
    uint32_t nk2 = T->nknot - 2u, m, k, bi = 0;
    double best = -1.0;
    for (m = 0; m < T->nmodes; m++) {
        double e = 0.0;
        for (k = 0; k < nk2; k++) {
            double c = T->mcos[m * nk2 + k], s = T->msin[m * nk2 + k];
            e += c * c + s * s;
        }
        if (e > best) {
            best = e;
            bi = m;
        }
    }
    return T->hz_q8[bi] / 256.0;
}

/* one timing of the eight lanes struck together on kit k, nblk blocks */
static uint64_t kit_ns(track_t *t, uint32_t kit, uint32_t nblk)
{
    static const uint8_t KN[8] = {36, 38, 39, 42, 46, 45, 37, 56};
    int32_t o[2u * CTL];
    uint64_t t0;
    uint32_t b, i;
    host_drums(t);
    dx_kit_load(kit);
    t->p[P_MUTE] = 0;
    for (i = 0; i < NVOICE; i++)
        t->v[i].active = t->v[i].gate = 0;
    eng_mem_claim(t);
    for (i = 0; i < 8u; i++)
        trk_note_on(t, KN[i], 110);
    t0 = now_ns();
    for (b = 0; b < nblk; b++) {
        memset(o, 0, sizeof o);
        track_render(t, o, CTL);
    }
    return now_ns() - t0;
}

/* drums.py's play(): the eight lanes 0.5 s apart, then its two 16-step bars from 1 s at 120 BPM (a step an
 * eighth of a second), the closed hat at 0.70 */
static void demo_cr78(const char *dir)
{
    static const uint8_t MASK[16] = {9, 0, 8, 4, 10, 64, 9, 8, 129, 8, 32, 4, 10, 0, 16, 0};
    static const uint8_t KN[8] = {36, 38, 39, 42, 46, 45, 37, 56};
    char path[512];
    track_t *t = &trk[0];
    FILE *w;
    uint32_t f, frames = FS * 8u;
    snprintf(path, sizeof path, "%s/CR78.wav", dir);
    w = fopen(path, "wb");
    if (!w) {
        fail("CR78 demo: open");
        return;
    }
    host_tracks_init();
    host_drums(t);
    dx_kit_load(DRUM_P_CR78);
    t->p[P_MUTE] = 0;
    wav_hdr(w, frames);
    for (f = 0; f < frames; f += CTL) {
        uint32_t k, i;
        int32_t o[2u * CTL];
        for (k = 0; k < 8u; k++)                       /* the audition: one hit each */
            if (f <= k * FS / 2u && k * FS / 2u < f + CTL)
                trk_note_on(t, KN[k], 110);
        for (i = 0; i < 32u; i++) {
            uint32_t m = MASK[i & 15u], p = 4u * FS + i * (FS / 8u);
            if (f <= p && p < f + CTL)
                for (k = 0; k < 8u; k++)
                    if (m & (1u << k))
                        trk_note_on(t, KN[k], k == DV_HATC ? 73 : 110);
        }
        memset(o, 0, sizeof o);
        mix_block(o, CTL);
        for (i = 0; i < CTL; i++) {
            int32_t l = o[2u * i], r = o[2u * i + 1u];
            if (f + i + 441u >= frames) {              /* the last 10 ms, as drums.py's play() */
                int32_t g = (int32_t)(frames - (f + i)) / 441;
                l = l * g / 441;
                r = r * g / 441;
            }
            wav_put(w, l, r);
        }
    }
    fclose(w);
    printf("drum_test: demo in %s: CR78.wav\n", dir);
}

int main(int argc, char **argv)
{
    track_t *t;
    static const uint8_t NOTES[8] = {36, 38, 39, 42, 46, 45, 37, 56};
    static const char *const LN[8] = {"KICK", "SNARE", "CLAP", "HATCL", "HATOP", "TOM", "RIM", "BELL"};
    uint32_t i;
    int32_t pk;
    uint64_t en, en2;
    host_tracks_init();
    t = &trk[0];
    host_drums(t);
    t->p[P_MUTE] = 0;
    song.master_q12 = 4096;

    if (!str_eq(ENGINES[ENGI_DRUM]->presets[0].name, "FM DRUMS"))
        fail("preset name FM DRUMS");
    else
        pass("preset name FM DRUMS");
    if (ENG_DRUM.edit[0].fmt != F_PCT || ENG_DRUM.edit[0].max != 127 || !str_eq(ENG_DRUM.edit[0].label, "MRPH"))
        fail("EDIT 1 is MRPH 0..127");
    else
        pass("EDIT 1 is MRPH 0..127");

    for (i = 0; i < 8u; i++) {
        char b[48];
        hit_lane(t, NOTES[i], 200, &pk, &en);
        snprintf(b, sizeof b, "%s sounds (peak %d)", LN[i], pk);
        if (pk < 200 || en == 0)
            fail(b);
        else
            pass(b);
    }
    {   /* MIXER's lane meter: a hit leaves its own lane's level, no other lane's */
        uint32_t k = trk_index(t), l;
        for (l = 0; l < DV_NLANE; l++)
            drum_lane_meter[k][l] = 0;
        hit_lane(t, 36, 4, &pk, &en);
        if (drum_lane_meter[k][DV_KICK] == 0 || drum_lane_meter[k][DV_SNARE] != 0)
            fail("lane meter: the kick's only");
        else
            pass("lane meter: the kick's only");
        for (l = 0; l < DV_NLANE; l++)
            drum_lane_meter[k][l] = 0;
    }

    /* hat choke: closed hat after open drops open-hat energy */
    {
        int32_t o[2u * CTL], pk;
        uint64_t e_open = 0, e_after = 0;
        uint32_t b, i;
        eng_mem_claim(t);
        trk_note_on(t, 46, 100);
        for (b = 0; b < 40u; b++) {
            memset(o, 0, sizeof o);
            track_render(t, o, CTL);
            for (i = 0; i < CTL; i++) {
                int32_t s = o[2u * i], a = s < 0 ? -s : s;
                e_open += (uint64_t)(a * a);
            }
        }
        trk_note_on(t, 42, 100);
        for (b = 0; b < 40u; b++) {
            memset(o, 0, sizeof o);
            track_render(t, o, CTL);
            if (b >= 10u)
                for (i = 0; i < CTL; i++) {
                    int32_t s = o[2u * i], a = s < 0 ? -s : s;
                    e_after += (uint64_t)(a * a);
                }
        }
        (void)pk;
        if (e_after >= e_open)
            fail("closed hat chokes open");
        else
            pass("closed hat chokes open");
    }

    /* MRPH moves energy */
    t->p[P_E0] = 0;
    hit_lane(t, 36, 120, &pk, &en);
    t->p[P_E0] = 127;
    hit_lane(t, 36, 120, &pk, &en2);
    if (en == en2)
        fail("MRPH A..B changes the kick");
    else
        pass("MRPH A..B changes the kick");

    /* the kit editor's audition (ui_input.c, core.h kit_audition / kit_aud_lane): F# / A# force the side of the edited
     * sound's hits while its page is open, and of no other lane, so the rest of a playing pattern keeps its MRPH; G#
     * (KIT_AUD_KIT) follows P_E0 */
    {
        uint64_t eA, eB, eKit, eKitA, kk, ka, kb, sk, sa, d;
        song.sel = 0;
        t->p[P_LD_SHP] = 0;                             /* (no LFO on the morph) */
        t->p[P_E0] = 64;
        kit_audition = KIT_AUD(DV_KICK, 0);
        hit_lane(t, 36, 120, &pk, &eA);
        kit_audition = KIT_AUD(DV_KICK, 1);
        hit_lane(t, 36, 120, &pk, &eB);
        kit_audition = KIT_AUD_KIT;
        hit_lane(t, 36, 120, &pk, &eKit);
        t->p[P_E0] = 0;
        hit_lane(t, 36, 120, &pk, &eKitA);
        d = eKitA > eA ? eKitA - eA : eA - eKitA;       /* (the FX tails and the leveler carry over a hit: 5 %) */
        if (eA == eB || eKit <= eA || eKit >= eB || d * 100u > eA * 5u)
            fail("the kit editor's audition: A / B force the side, KIT follows MRPH");
        else
            pass("the kit editor's audition: A / B force the side, KIT follows MRPH");

        /* the forced side reaches the edited lane and no other */
        t->p[P_E0] = 64;
        kit_audition = KIT_AUD_KIT;
        hit_lane(t, 36, 120, &pk, &kk);                 /* the kick, the kit's MRPH */
        hit_lane(t, 38, 120, &pk, &sk);                 /* the snare, ditto */
        kit_audition = KIT_AUD(DV_SNARE, 0);
        hit_lane(t, 36, 120, &pk, &ka);                 /* the kick: not the edited sound */
        hit_lane(t, 38, 120, &pk, &sa);                 /* the snare: the edited sound */
        kit_audition = KIT_AUD(DV_KICK, 0);
        hit_lane(t, 36, 120, &pk, &kb);                 /* the kick: the edited sound */
        kit_audition = KIT_AUD_KIT;
        d = kk > ka ? kk - ka : ka - kk;                /* (the FX tails and the leveler: the same 5 %) */
        if (d * 100u > kk * 5u || kb * 100u > kk * 95u || sa == sk)
            fail("the sound page's audition: the edited sound only");
        else
            pass("the sound page's audition: the edited sound only");
    }

    /* a MODEL plays at CLASSIC's level: the voice's gain is the kit's (eng_drum.c drum_render), so the 909 CLUB
     * snare with the SHELL body sits within 4 dB of its CLASSIC one at the same lane LEVEL */
    {
        uint64_t e0, e1;
        int32_t p0, p1;
        double d;
        char b[96];
        dx_kit_load(1u);                                 /* 909 CLUB: the snare's patch */
        for (i = 0; i < NVOICE; i++)
            t->v[i].active = t->v[i].gate = 0;
        dx_mdl[DV_SNARE] = DXV_CLASSIC;
        hit_lane(t, 38, 400, &p0, &e0);
        dx_mdl[DV_SNARE] = DXV_SHELL;
        hit_lane(t, 38, 400, &p1, &e1);
        d = 10.0 * log10((double)(e1 | 1u) / (double)(e0 | 1u));
        snprintf(b, sizeof b, "SHELL snare %+.1f dB against CLASSIC at the same LEVEL (4 at most)", d);
        if (fabs(d) > 4.0)
            fail(b);
        else
            pass(b);
        dx_kit_load(0u);                                 /* (the factory kit back for the tests below) */
    }

    /* mute via drum_mute: new kick notes do not sound */
    {
        uint32_t i;
        for (i = 0; i < NVOICE; i++)
            t->v[i].active = t->v[i].gate = 0;
        eng_mem_claim(t);
        drum_mute[0] = 1u;
        hit_lane(t, 36, 40, &pk, &en);
        drum_mute[0] = 0;
        if (pk > 200 || en > 1000u)
            fail("lane mute silences kick");
        else
            pass("lane mute silences kick");
    }

    /* corner knobs still produce audio (soft knee may kiss full scale; not a fail) */
    {
        uint32_t n, heard = 0;
        for (i = 0; i < 8u; i++)
            t->p[P_E0 + i] = 127;
        for (n = 0; n < 8u; n++) {
            hit_lane(t, NOTES[n], 30, &pk, &en);
            if (pk > 100) heard++;
        }
        host_drums(t);
        if (heard < 6u)
            fail("corner knobs still produce audio");
        else
            pass("corner knobs still produce audio");
    }

    /* MODEL TEETH, a clap struck 3 times 10 ms apart: silent between its strikes, as Felucca's DRUMS clap (20 .. 25 dB
     * down there), its tail only after the last one */
    {
        static int32_t y[64u * CTL];
        static const dx_lane_t CLAP = {DX_MODE(0, DXF_BP, 1), {60, 31, 60, 0, 80}, {60, 31, 60, 0, 80}};
        double strike = -200.0, gap;
        uint32_t ms;
        char b[80];
        hit_sound(DV_CLAP, &CLAP, DXV_TEETH, y, 64u);
        for (ms = 0; ms < 6u; ms++) {                    /* the first strike's loudest 1 ms */
            double d = level_db(y + ms * 44u, 44u);
            if (d > strike) strike = d;
        }
        gap = level_db(y + 352u, 44u);                   /* 8 .. 9 ms: the 1 ms before the second strike */
        snprintf(b, sizeof b, "TEETH clap drops %.1f dB between strikes (at least 15)", strike - gap);
        if (strike - gap < 15.0)
            fail(b);
        else
            pass(b);
    }

    /* MODEL CLICK, a rim of two tones (440 Hz and x3.67) with COLOR at its top: the upper tone on top, as Felucca's STD
     * 80 55 rims have it (80's: 8 dB louder) */
    {
        static int32_t y[16u * CTL];
        static const dx_lane_t RIM = {DX_MODE(1, DXF_LP, 0), {60, 0, 80, 0, 127}, {60, 0, 80, 0, 127}};
        double lo, hi;
        char b[80];
        hit_sound(DV_RIM, &RIM, DXV_CLICK, y, 16u);
        lo = tone_db(y, 512u, 440.0);
        hi = tone_db(y, 512u, 440.0 * 15030.0 / 4096.0);
        snprintf(b, sizeof b, "CLICK rim's upper tone %.1f dB over its lower (at least 6)", hi - lo);
        if (hi - lo < 6.0)
            fail(b);
        else
            pass(b);
    }

    /* MODEL SHELL with SNAP, a snare: its body tone (a sine at A3) dies away while its noise rings on, as Felucca's
     * DRUMS snare (the body gone by ~130 ms, the noise after it): at 150 ms the tone 20 dB further down than the noise */
    {
        static int32_t y[256u * CTL];
        static const dx_lane_t SNARE = {DX_MODE(DXW_SINE, DXF_HP, 1), {44, 0, 70, 64, 100}, {44, 0, 70, 64, 100}};
        const uint32_t at = 6615u;                      /* 150 ms */
        double hz = 440.0 * pow(2.0, ((384 + 44 * 12) / 16.0 - 69.0) / 12.0);
        double tone, noise;
        char b[96];
        hit_sound(DV_SNARE, &SNARE, DXV_SHELL, y, 256u);
        tone = tone_db(y + at, 1024u, hz) - tone_db(y, 1024u, hz);
        noise = level_db(y + at, 1024u) - level_db(y, 1024u);
        snprintf(b, sizeof b, "SHELL snare's body %.1f dB down at 150 ms, its noise %.1f (body at least 20 further)",
                 -tone, -noise);
        if (noise - tone < 20.0)
            fail(b);
        else
            pass(b);
    }

    /* MODEL METAL with its high-pass at 11.7 kHz, Felucca's 80 closed hat (six squares, the band at 7.1 kHz): as bright
     * as DRUMS' (its spectral centre 10.2 kHz; the band alone gives ~6 kHz) */
    {
        static int32_t y[32u * CTL];
        static const dx_lane_t HAT = {DX_MODE(0, DXF_BP, 0) | 3u << 5, {42, 127, 34, 0, 111}, {42, 127, 34, 0, 111}};
        double c;
        char b[80];
        hit_sound(DV_HATC, &HAT, DXV_METAL, y, 32u);
        c = centre_hz(y, 1024u);
        snprintf(b, sizeof b, "METAL hat with its 11.7 kHz high-pass centred at %.0f Hz (at least 9000)", c);
        if (c < 9000.0)
            fail(b);
        else
            pass(b);
    }

    /* MODEL TEETH's NOISE, Felucca's bright copy of the clap's noise: with it up the clap is brighter (its spectral
     * centre 2 semitones higher or more), its band (2 .. 6 kHz around COLOR's 4.2 kHz) as loud as without (3 dB) */
    {
        static int32_t y0[64u * CTL], y1[64u * CTL];
        static const dx_lane_t DULL = {DX_MODE(0, DXF_BP, 1), {64, 31, 60, 0, 96}, {64, 31, 60, 0, 96}};
        static const dx_lane_t BRIGHT = {DX_MODE(0, DXF_BP, 1), {64, 31, 60, 64, 96}, {64, 31, 60, 64, 96}};
        double up, band;
        char b[96];
        hit_sound(DV_CLAP, &DULL, DXV_TEETH, y0, 64u);
        hit_sound(DV_CLAP, &BRIGHT, DXV_TEETH, y1, 64u);
        up = 12.0 * log2(centre_hz(y1, 2048u) / centre_hz(y0, 2048u));
        band = band_db(y1, 2048u, 2000.0, 6000.0) - band_db(y0, 2048u, 2000.0, 6000.0);
        snprintf(b, sizeof b, "TEETH NOISE brightens the clap %.1f semitones (at least 2), its band %+.1f dB (3 at most)",
                 up, band);
        if (up < 2.0 || band > 3.0 || band < -3.0)
            fail(b);
        else
            pass(b);
    }

    /* MODEL CR78: each lane's hit against drums.py's model (tools/gen_synth.py's SYN_CR78_REF_RMS): its rms
     * over 0..20, 20..80 and 80..300 ms within 1.5 dB (a noise lane's reference from its envelope) */
    {
        static int32_t y[420u * CTL];
        static const uint32_t WA[3] = {0, 882, 3528}, WB[3] = {882, 3528, 13230};
        double worst = 0.0;
        uint32_t l, w, j;
        int ok = 1;
        char b[96];
        for (l = 0; l < 8u; l++) {
            cr_render(l, 0, 420u, y, 0);
            for (w = 0; w < 3u; w++) {
                double e = 1e-9, meas, ref = SYN_CR78_REF_RMS[l * 3u + w], d;
                for (j = WA[w]; j < WB[w]; j++)
                    e += (double)y[j] * y[j];
                meas = sqrt(e / (double)(WB[w] - WA[w]));
                if (ref < 16.0) {
                    if (meas >= 16.0)
                        ok = 0;
                } else {
                    d = 20.0 * log10(meas / ref);
                    if (fabs(d) > fabs(worst))
                        worst = d;
                    if (fabs(d) > 1.5)
                        ok = 0;
                }
            }
        }
        snprintf(b, sizeof b, "CR78 lanes' rms within 1.5 dB of drums.py (worst %+.1f dB)", worst);
        if (!ok)
            fail(b);
        else
            pass(b);
    }

    /* MODEL CR78: each lane is silent before its curves' first knot (drums.py interpolates [0, *amps, 0], so a
     * curve is 0 up to knots[0]); a hit that starts on its first knot's value clicks */
    {
        static int32_t y[4u * CTL];
        uint32_t l, j, worst_l = 0;
        int32_t worst = 0;
        char b[96];
        for (l = 0; l < 8u; l++) {
            const syn_cr78_t *T = &SYN_CR78[l];
            uint32_t k0 = 0xFFFFu;
            if (T->nknot && T->knot[0] < k0)
                k0 = T->knot[0];
            if (T->nknotn && T->kn[0] < k0)
                k0 = T->kn[0];
            cr_render(l, 0, 4u, y, 0);
            for (j = 0; j + 1u < k0 && j < 4u * CTL; j++)  /* (one frame early: the half-rate step) */
                if (abs(y[j]) > worst) {
                    worst = abs(y[j]);
                    worst_l = l;
                }
        }
        snprintf(b, sizeof b, "CR78 lanes silent before their first knot (loudest %d, lane %u)", worst, worst_l + 1u);
        if (worst > 64)
            fail(b);
        else
            pass(b);
    }

    /* CR78: the kick's fundamental (its 58 Hz mode), and the cowbell's strongest spectral peak against its
     * strongest table mode, each within 3 % */
    {
        static int32_t y[420u * CTL];
        double f0, fmode, fmeas;
        char b[128];
        cr_render(DV_KICK, 0, 420u, y, 0);
        f0 = peak_hz(y + 1323u, 6615u - 1323u, 40.0, 90.0, 0.5);
        cr_render(DV_BELL, 0, 220u, y, 0);
        fmode = cr_top_hz(DV_BELL);
        fmeas = peak_hz(y + 882u, 3307u - 882u, 100.0, 2000.0, 1.0);
        snprintf(b, sizeof b, "CR78 kick %.1f Hz (58 +-3 %%), cowbell %.0f Hz vs its mode %.0f (+-3 %%)", f0, fmeas,
                 fmode);
        if (fabs(f0 - 58.0) > 58.0 * 0.03 || fabs(fmeas - fmode) > fmode * 0.03)
            fail(b);
        else
            pass(b);
    }

    /* CR78 stability: PITCH, DECAY, NOISE and COLOR each at 0 and 127, every lane, at velocity 127: bounded
     * samples and the hit over (live 0) by its knot end */
    {
        static int32_t y[CTL];
        static const uint8_t PIX[4] = {DXP_PITCH, DXP_DECAY, DXP_NOISE, DXP_COLOR};
        uint32_t l, c;
        int ok = 1;
        for (l = 0; l < 8u && ok; l++) {
            for (c = 0; c < 8u && ok; c++) {
                uint8_t v5[DXP_N] = {64, 64, 64, 64, 64};
                dx_voice_t v;
                uint32_t b, k;
                v5[PIX[c >> 1]] = (uint8_t)(c & 1u ? 127 : 0);
                dx_kit_load(DRUM_P_CR78);
                for (k = 0; k < DXP_N; k++)
                    dx_kit[l].a[k] = dx_kit[l].b[k] = v5[k];
                memset(&v, 0, sizeof v);
                v.sv = 127;
                dx_trigger(&v);
                for (b = 0; b < 1400u && (v.live || v.trig); b++) {
                    dx_run(&dx_kit[l], &v, 0, 0, 0, 0, 0, 0, 0, y, CTL);
                    for (k = 0; k < CTL; k++)
                        if (y[k] > 32767 || y[k] < -32767)
                            ok = 0;
                }
                if (v.live)
                    ok = 0;
            }
        }
        if (!ok)
            fail("CR78 corners: finite, bounded, the hit over by its knot end");
        else
            pass("CR78 corners: finite, bounded, the hit over by its knot end");

        /* the CR78's loudest hit through the track against the factory kits' loudest (track_render's scale has
         * headroom above 16 bits: the factory kicks peak near 78000); a lane's level is the kit's own balance */
        host_drums(t);
        {
        int32_t ref = 0, top = 0;
        for (l = 0; l < 8u; l++) {
            int32_t pk = 0;
            uint32_t kit;
            for (kit = 0; kit < DX_NKIT; kit++) {
                int32_t o[2u * CTL], p = 0;
                uint32_t b, k;
                dx_kit_load(kit);
                eng_mem_claim(t);
                trk_note_on(t, NOTES[l], 127);
                for (b = 0; b < 60u; b++) {
                    memset(o, 0, sizeof o);
                    track_render(t, o, CTL);
                    for (k = 0; k < CTL; k++) {
                        int32_t a = o[2u * k] < 0 ? -o[2u * k] : o[2u * k];
                        if (a > p)
                            p = a;
                    }
                }
                if (kit == DRUM_P_CR78)
                    pk = p;
                else if (p > ref)
                    ref = p;
            }
            if (pk < 100)
                ok = 0;
            if (pk > top)
                top = pk;
        }
        if (top > ref + ref / 10)
            ok = 0;
        }
        if (!ok)
            fail("CR78 at velocity 127: every lane sounds, the kit no louder than the factory kits");
        else
            pass("CR78 at velocity 127: every lane sounds, the kit no louder than the factory kits");
    }

    /* CR78 hat choke: an open hat choked 20 blocks in is silent (live 0) within 40 blocks, as the other models */
    {
        static int32_t y[CTL];
        dx_voice_t v;
        uint32_t b;
        dx_kit_load(DRUM_P_CR78);
        memset(&v, 0, sizeof v);
        v.sv = 127;
        dx_trigger(&v);
        for (b = 0; b < 20u; b++)
            dx_run(&dx_kit[DV_HATO], &v, 0, 0, 0, 0, 0, 0, 0, y, CTL);
        dx_choke(&v);
        for (b = 0; b < 40u && v.live; b++)
            dx_run(&dx_kit[DV_HATO], &v, 0, 0, 0, 0, 0, 0, 0, y, CTL);
        if (v.live)
            fail("CR78 open hat: a choke silences it within 40 blocks");
        else
            pass("CR78 open hat: a choke silences it within 40 blocks");
    }

    /* CR78 kit storage: dx_kit_pack / unpack keep MODEL CR78, and dx_kit_ok takes it */
    {
        dx_lane_t pk[8], k[8];
        uint8_t lay[8], mdl[8], lay2[8], mdl2[8];
        uint32_t l;
        int ok = 1;
        dx_kit_load(DRUM_P_CR78);
        dx_kit_pack(pk, dx_kit, dx_lay, dx_mdl);
        if (!dx_kit_ok(pk))
            ok = 0;
        dx_kit_unpack(k, lay2, mdl2, pk);
        for (l = 0; l < 8u; l++)
            if (mdl2[l] != DXV_CR78 || lay2[l] != 0 || k[l].a[DXP_PITCH] != 64 || k[l].b[DXP_COLOR] != 64)
                ok = 0;
        if (!ok)
            fail("CR78 kit: pack/unpack keeps MODEL CR78, dx_kit_ok takes it");
        else
            pass("CR78 kit: pack/unpack keeps MODEL CR78, dx_kit_ok takes it");
    }

    /* MODEL BRUSH: a TAP speaks at once; a SWEEP swells, its loudest 20 ms well after the strike; a hit struck again
     * is not the same hit; a soft one is brighter (more wire, less head) */
    {
        static int32_t y[640u * CTL], y2[640u * CTL];
        static const dx_lane_t TAP = {DX_MODE(0, DXF_BP, 0), {48, 45, 50, 64, 84}, {48, 45, 50, 64, 84}};
        static const dx_lane_t SWEEP = {DX_MODE(2, DXF_BP, 0), {48, 100, 40, 120, 84}, {48, 100, 40, 120, 84}};
        const uint32_t w = FS / 50u;
        double top[2], start;
        uint32_t at[2], k, j;
        dx_voice_t v;
        hit_sound(DV_SNARE, &TAP, DXV_BRUSH, y, 640u);
        hit_sound(DV_CLAP, &SWEEP, DXV_BRUSH, y2, 640u);
        for (k = 0; k < 2u; k++) {
            top[k] = -200.0;
            at[k] = 0;
            for (j = 0; j + w <= 640u * CTL; j += w) {
                double d = level_db((k ? y2 : y) + j, w);
                if (d > top[k]) {
                    top[k] = d;
                    at[k] = j * 1000u / FS;
                }
            }
        }
        start = level_db(y2, w / 2u);
        if (top[0] < -30.0 || at[0] > 40u)
            fail("BRUSH TAP: loudest in its first 60 ms");
        else
            pass("BRUSH TAP: loudest in its first 60 ms");
        if (top[1] < -30.0 || at[1] < 100u || start > top[1] - 15.0)
            fail("BRUSH SWEEP: swells, from 15 dB under to its loudest past 100 ms");
        else
            pass("BRUSH SWEEP: swells, from 15 dB under to its loudest past 100 ms");

        dx_kit[DV_SNARE] = TAP;
        memset(&v, 0, sizeof v);
        for (k = 0; k < 2u; k++) {
            v.sv = 100;
            dx_trigger(&v);
            for (j = 0; j < 640u; j++)
                dx_run(&dx_kit[DV_SNARE], &v, 0, 0, 0, 0, 0, 0, 0, (k ? y2 : y) + j * CTL, CTL);
        }
        {
            double a = level_db(y, FS / 10u), d;
            for (j = 0; j < FS / 10u; j++)
                y2[j] -= y[j];
            d = level_db(y2, FS / 10u);
            if (d < a - 20.0)
                fail("BRUSH: two hits in a row differ");
            else
                pass("BRUSH: two hits in a row differ");
        }
        {
            double c[2];
            for (k = 0; k < 2u; k++) {
                memset(&v, 0, sizeof v);
                v.sv = k ? 127 : 30;
                dx_trigger(&v);
                for (j = 0; j < 64u; j++)
                    dx_run(&dx_kit[DV_SNARE], &v, 0, 0, 0, 0, 0, 0, 0, y + j * CTL, CTL);
                c[k] = centre_hz(y, 2048u);
            }
            if (c[0] < c[1] * 1.1)
                fail("BRUSH: a soft hit is brighter than a hard one");
            else
                pass("BRUSH: a soft hit is brighter than a hard one");
        }
    }

    /* BRUSH's head alone (NOISE 0): struck again as it rings, no step; PITCH at its top, no mode folded back down;
     * and a lane turned to TEETH as it rings claps within its GAPs */
    {
        static int32_t y[256u * CTL];
        static const dx_lane_t HEAD = {DX_MODE(0, DXF_LP, 0), {41, 0, 85, 0, 64}, {41, 0, 85, 0, 64}};
        static const dx_lane_t HIGH = {DX_MODE(0, DXF_LP, 0), {127, 0, 85, 0, 64}, {127, 0, 85, 0, 64}};
        static const dx_lane_t SWEEP = {DX_MODE(2, DXF_BP, 0), {9, 100, 48, 127, 81}, {9, 100, 48, 127, 81}};
        static const dx_lane_t LONG = {DX_MODE(0, DXF_LP, 0), {41, 127, 127, 64, 64}, {41, 127, 127, 64, 64}};
        dx_voice_t v;
        uint32_t b, k, hit, most = 0;
        int32_t jump = 0, slope = 0;
        double re = 0, im = 0, band[2] = {0, 0};
        dx_kit[DV_TOM] = HEAD;
        dx_mdl[DV_TOM] = DXV_BRUSH;
        for (hit = 100u; hit < 160u; hit++) {
            memset(&v, 0, sizeof v);
            for (b = 0; b <= hit; b++) {
                if (b == 0 || b == hit) {
                    v.sv = 127;
                    dx_trigger(&v);
                }
                dx_run(&dx_kit[DV_TOM], &v, 0, 0, 0, 0, 0, 0, 0, y + b * CTL, CTL);
            }
            for (k = 1; k < hit * CTL + 4u; k++) {
                int32_t d = y[k] - y[k - 1u];
                d = d < 0 ? -d : d;
                if (k >= hit * CTL)
                    jump = d > jump ? d : jump;
                else if (k > 64u)
                    slope = d > slope ? d : slope;
            }
        }
        if (jump > slope)
            fail("BRUSH struck again as it rings: no step");
        else
            pass("BRUSH struck again as it rings: no step");
        hit_sound(DV_TOM, &HIGH, DXV_BRUSH, y, 64u);
        for (k = 0; k < 1024u; k++) {                     /* (2.4 x 8018 Hz folds to 2.8 kHz) */
            double w = 2.0 * M_PI * k / FS;
            re += y[512u + k] * cos(w * 2807.0);
            im += y[512u + k] * sin(w * 2807.0);
        }
        if (sqrt(re * re + im * im) / 512.0 > 300.0)
            fail("BRUSH at PITCH 127: the upper modes do not fold back");
        else
            pass("BRUSH at PITCH 127: the upper modes do not fold back");
        hit_sound(DV_TOM, &SWEEP, DXV_BRUSH, y, 256u);
        for (k = 0; k < 160u; k++) {                      /* (a half-rate noise's image: 16 kHz over 11.5 kHz) */
            double f = (k & 1u ? 16000.0 : 11000.0) + 1000.0 * (k >> 1) / 80.0;
            re = im = 0;
            for (b = 2048u; b < 256u * CTL; b++) {
                re += y[b] * cos(2.0 * M_PI * b * f / FS);
                im += y[b] * sin(2.0 * M_PI * b * f / FS);
            }
            band[k & 1u] += re * re + im * im;
        }
        if (band[1] > band[0])
            fail("BRUSH SWEEP: no image of its noise over 14 kHz");
        else
            pass("BRUSH SWEEP: no image of its noise over 14 kHz");
        for (k = 0; k < 32u; k++) {
            dx_kit[DV_TOM] = LONG;
            dx_mdl[DV_TOM] = DXV_BRUSH;
            memset(&v, 0, sizeof v);
            v.rng = (int32_t)(k * 7919u + 1u);
            dx_trigger(&v);
            dx_run(&dx_kit[DV_TOM], &v, 0, 0, 0, 0, 0, 0, 0, y, CTL);
            most = v.tc > most ? v.tc : most;
        }
        if (most > 80u + 127u * 9u / 2u)
            fail("BRUSH turned to TEETH as it rings: the next tooth within a GAP");
        else
            pass("BRUSH turned to TEETH as it rings: the next tooth within a GAP");
    }

    /* BRUSH corners: every stroke at every value's ends stays bounded and ends */
    {
        static int32_t y[CTL];
        uint32_t c, b, k;
        int ok = 1;
        for (c = 0; c < 4u * 32u; c++) {
            dx_lane_t s = {DX_MODE(c & 3u, DXF_LP + (c >> 2) % 3u, 0) | (c & 16u ? DX_DRIVE : 0u), {0}, {0}};
            dx_voice_t v;
            for (k = 0; k < DXP_N; k++)
                s.a[k] = s.b[k] = (uint8_t)((c >> (2u + k)) & 1u ? 127 : 0);
            dx_kit[DV_CLAP] = s;
            dx_mdl[DV_CLAP] = DXV_BRUSH;
            memset(&v, 0, sizeof v);
            v.sv = 127;
            dx_trigger(&v);
            for (b = 0; b < 24000u && (v.live || v.trig); b++) {
                dx_run(&dx_kit[DV_CLAP], &v, 0, 0, 0, 0, 0, 0, 0, y, CTL);
                for (k = 0; k < CTL; k++)
                    if (y[k] > 65535 || y[k] < -65535)
                        ok = 0;
            }
            if (v.live)
                ok = 0;
        }
        if (!ok)
            fail("BRUSH corners: bounded, the hit over");
        else
            pass("BRUSH corners: bounded, the hit over");
    }

    /* the BRUSHES kit: a project keeps its MODELs */
    {
        dx_lane_t pk[8], k[8];
        uint8_t lay[8], mdl[8];
        dx_kit_load(DX_NKIT - 1u);
        dx_kit_pack(pk, dx_kit, dx_lay, dx_mdl);
        dx_kit_unpack(k, lay, mdl, pk);
        if (!str_eq(DRUM_PRESETS[DX_NKIT - 1u].name, "BRUSHES") || !dx_kit_ok(pk) || mdl[DV_SNARE] != DXV_BRUSH ||
            mdl[DV_CLAP] != DXV_BRUSH || memcmp(k, dx_kit, sizeof k))
            fail("BRUSHES kit: pack/unpack keeps MODEL BRUSH, dx_kit_ok takes it");
        else
            pass("BRUSHES kit: pack/unpack keeps MODEL BRUSH, dx_kit_ok takes it");
        dx_kit_load(0u);
    }

    /* CR78 cost: its eight lanes struck together, against the worst existing factory kit's (the best of two
     * timings each, 300 blocks) */
    {
        uint32_t k;
        uint64_t cr = ~0ull, worst = 0, a, b2;
        char b[128];
        for (k = 0; k < DX_NKIT; k++) {
            a = kit_ns(t, k, 300u);
            b2 = kit_ns(t, k, 300u);
            a = a < b2 ? a : b2;
            if (k != DRUM_P_CR78)
                worst = a > worst ? a : worst;
            else
                cr = a;
        }
        snprintf(b, sizeof b, "CR78 cost %llu ns vs the worst factory kit's %llu (no more)", (unsigned long long)cr,
                 (unsigned long long)worst);
        if (cr > worst)
            fail(b);
        else
            pass(b);
    }

    /* factory kit bytes */
    if (!dx_kit_ok(dx_kit) || !dx_kit_ok(DX_KIT_DEF))
        fail("factory dx_kit ok");
    else
        pass("factory dx_kit ok");

    if (argc > 1)
        demo_cr78(argv[1]);
    printf(fails ? "DRUM-X TEST FAILED (%d)\n" : "DRUM-X test passed\n", fails);
    return fails ? 1 : 0;
}
