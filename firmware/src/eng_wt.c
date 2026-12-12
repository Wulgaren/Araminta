/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* WAVETABLE: two wavetable oscillators, A and B, each reading a frame-major table with a mip chain.
 *
 * The tables (build/gen/felucca_wt.h, tools/gen_wavetables.py) hold WT_FRAMES frames; each frame is the
 * fundamental followed by its mip levels (512, 256, ... 8 samples). A frame is one cycle of the wave, so
 * A-POS / B-POS morph through the frames of the table. The mip level is chosen once a block and voice
 * (wt_mip_level): the highest harmonic under Nyquist, so a high note reads a short, band-limited level.
 * Factory tables live in XIP, stored compactly (reused mip levels, half / quarter cycles for symmetric
 * waves) and decoded per read; a user slot is read in place.
 *
 * EDIT: OSC A = A-WAV (table), A-POS (frame), FDBK (phase feedback, up to 0.60 cycle), B>A (B phase-
 * modulates A, up to one cycle); OSC B = WAVE, POS, LEVEL (0 = B only modulates A, never heard),
 * RATIO (B's frequency against A's). FLT moves A-POS, SHP moves B>A. There is no engine filter.
 *
 * USR1..USR3 are user slots in flash (FWT1): 16 frames of 1024 samples (+ mips) by default; an empty slot,
 * or one holding anything but a valid table, plays the sine fallback. */

#include "../hal/fm1_xip.h"      /* relative: hostsim includes this file too */
#include "felucca_wt.h"          /* tools/gen_wavetables.py: WT_NFACTORY, WT_TABLES[] (core.h: ENGI_WT) */

/* ---- user slots (flash 0xA0000.., see web/EDITOR_PROTOCOL.md): 3 x 80 KiB, read through the plain XIP
 * window. A slot holds a wavetable: a 32-byte FWT1 header and int16 PCM frames at +512, frame-major, each
 * frame the base (2^base_log2 samples) then its mip levels down to 2^mip_last_log2. The sizes and validity
 * come from the header, so the editor and the engine share them. */
#define SMP_USER_SLOTS 3
#define SMP_USER_BASE 0xA0000u
#define SMP_USER_SIZE 0x14000u
#define SMP_USER_DATA 512u
#define SMP_WT_MAGIC 0x31545746u                    /* "FWT1" */
#define SMP_WT_VERSION 1u
#define SMP_WT_FRAMES 16u                           /* the uploaders' default; the format takes any that fit */
#define SMP_WT_BASE_LOG2 10u                        /* 1024 samples a frame */
#define SMP_WT_MIP_LAST_LOG2 3u                     /* down to 8 samples */
#define SMP_USR_WT 0x20u                            /* SMP_INFO's zone byte bit 5: a wavetable, not a sample */
typedef struct {
    uint32_t magic;
    uint16_t version, frames;
    uint8_t base_log2, mip_last_log2, rsv[2];
    char name[8];
    uint32_t data_len, crc, rsv2;
} smp_wt_hdr_t;                                     /* 32 B, data at +512 */
_Static_assert(sizeof(smp_wt_hdr_t) == 32u, "user wavetable header layout");
static uint32_t smp_wt_stride(const smp_wt_hdr_t *h)
{
    return (1u << (h->base_log2 + 1u)) - (1u << h->mip_last_log2);
}
static int smp_wt_ok(const smp_wt_hdr_t *h)
{
    uint32_t stride;
    if (h->magic != SMP_WT_MAGIC || h->version != SMP_WT_VERSION || !h->frames || h->frames > 64u ||
        h->base_log2 < 4u || h->base_log2 > 12u || h->mip_last_log2 >= h->base_log2)
        return 0;
    stride = smp_wt_stride(h);
    return h->data_len == (uint32_t)h->frames * stride * 2u &&
           h->data_len <= SMP_USER_SIZE - SMP_USER_DATA;
}
#ifndef SMP_USER_XIP                                /* host tests: a RAM image of the slots */
#define SMP_USER_XIP(k) fm1_xip_ptr(SMP_USER_BASE + (k) * SMP_USER_SIZE)
#endif
static const uint8_t *smp_user_xip(uint32_t k) { return SMP_USER_XIP(k); }
/* a slot the editor must BEGIN before writing: a published wavetable (its header/data are live) */
static int smp_slot_used(uint32_t k)
{
    return smp_wt_ok((const smp_wt_hdr_t *)smp_user_xip(k));
}

typedef struct {
    const int16_t *data;         /* 0: nothing to read (a user slot without a table): sine fallback */
    const wt_level_t *level;     /* factory: frames x WT_LEVELS packed entries; 0: a user slot, read in place */
    uint16_t frames;
    uint8_t base_log2, mip_last_log2;
} wt_view_t;

/* one cycle at one mip level: 2^sl2 samples, packed[start + (k << shift)] folded to half / quarter */
typedef struct {
    const int16_t *d;
    uint32_t sl2, shift, mask, half, quarter;   /* half / quarter at mask: no fold (mode 0) */
} wt_cycle_t;

static const char *const N_WT_WAV[] = {WT_NAMES_INIT, "USR1", "USR2", "USR3", 0};
static const char *const N_WT_RATIO[] = {"0.25", "0.5", "0.75", "1", "1.5", "2", "2.5", "3", "4", "5", "6", "8",
                                         "12", "16", 0};
#define WT_RATIO_N 14u
static const uint32_t WT_RATIO_Q16[WT_RATIO_N] = {
    16384, 32768, 49152, 65536, 98304, 131072, 163840, 196608, 262144, 327680, 393216, 524288, 786432, 1048576
};
#define WT_DC_K 23u                  /* 5 Hz one-pole DC blocker on A (Q15: 1 - exp(-2*pi*5/44100)) */
#define WT_PREVIEW_N 160u            /* EDIT graph: two cycles of A across this many points */

/* one table per part and oscillator, resolved once a block (engines.c eng_mem is not used: the tables are
 * XIP and the view is a few bytes) */
static wt_view_t wt_view[NPART][2];

/* the mip level for an increment: size halves while half of it still holds a harmonic above Nyquist */
static uint32_t wt_mip_level(uint32_t base_log2, uint32_t mip_last_log2, uint32_t inc)
{
    uint32_t size = 1u << base_log2, l = 0, maxl = base_log2 > mip_last_log2 ? base_log2 - mip_last_log2 : 0;
    uint32_t hmax;
    if (!inc) return 0;
    hmax = 0x80000000u / inc;                  /* highest harmonic under Nyquist */
    while (l < maxl && (size >> 1) > hmax) { size >>= 1; l++; }
    return l;
}

/* a user slot: the FWT1 header and its PCM frames in the 80 KiB slot. A slot with no valid table resolves to
 * no data: the oscillator plays the sine fallback. */
static int wt_slot_view(uint32_t k, wt_view_t *v)
{
    const smp_wt_hdr_t *h;
    if (k >= SMP_USER_SLOTS)
        return 0;
    h = (const smp_wt_hdr_t *)smp_user_xip(k);
    if (!smp_wt_ok(h))
        return 0;
    v->data = (const int16_t *)((const uint8_t *)h + SMP_USER_DATA);
    v->level = 0;
    v->frames = h->frames;
    v->base_log2 = h->base_log2;
    v->mip_last_log2 = h->mip_last_log2;
    return 1;
}

/* a stored WAV index -> its view: a factory table, else a user slot (null in pass 1) */
static void wt_resolve(int32_t idx, wt_view_t *v)
{
    idx = clamp(idx, 0, 127);
    v->data = 0;
    v->level = 0;
    v->frames = 0;
    v->base_log2 = 0;
    v->mip_last_log2 = 0;
    if ((uint32_t)idx < WT_NFACTORY) {
        const wt_table_t *tb = &WT_TABLES[(uint32_t)idx];
        v->data = tb->pack;
        v->level = tb->level;
        v->frames = tb->frames;
        v->base_log2 = tb->base_log2;
        v->mip_last_log2 = tb->mip_last_log2;
    } else {
        (void)wt_slot_view((uint32_t)idx - WT_NFACTORY, v);
    }
}

static void wt_block(track_t *t)
{
    uint32_t p = (uint32_t)(t - trk);
    if (p >= NPART)
        return;
    wt_resolve(t->p[P_E0], &wt_view[p][0]);
    wt_resolve(t->p[P_E4], &wt_view[p][1]);
}

/* the frames a position morphs between: frame_fp = pos * (frames-1) / 127, fr15 the fraction between them */
static void wt_frames(const wt_view_t *v, int32_t pos, uint32_t *f0, uint32_t *f1, int32_t *fr15)
{
    uint32_t fp;
    if (!v->data || v->frames < 2u) {
        *f0 = *f1 = 0;
        *fr15 = 0;
        return;
    }
    fp = (uint32_t)pos * (((uint32_t)v->frames - 1u) << 16) / 127u;
    *f0 = fp >> 16;
    *f1 = *f0 + 1u < v->frames ? *f0 + 1u : v->frames - 1u;
    *fr15 = (int32_t)((fp & 0xFFFFu) >> 1);
}

/* where frame f's level l starts: a factory packed cycle, or a user slot's level in place (stride, off) */
static void wt_cycle(const wt_view_t *v, uint32_t f, uint32_t l, wt_cycle_t *c)
{
    c->sl2 = (uint32_t)v->base_log2 - l;
    c->mask = (1u << c->sl2) - 1u;
    if (v->level) {
        const wt_level_t *e = &v->level[f * WT_LEVELS + l];
        uint32_t half = 1u << (c->sl2 - 1u);
        c->d = v->data + e->start;
        c->shift = e->shift;
        c->half = e->fold ? half : c->mask;              /* mode 0: the folds below never fire */
        c->quarter = e->fold == 2u ? half >> 1 : c->mask;
    } else {
        uint32_t base = 1u << v->base_log2;
        uint32_t stride = (base << 1) - (1u << v->mip_last_log2);
        uint32_t off = l ? (base << 1) - (base >> (l - 1u)) : 0u;
        c->d = v->data + f * stride + off;
        c->shift = 0;
        c->half = c->quarter = c->mask;
    }
}

/* sample k of a cycle: fold an odd / half-wave symmetric pack, then the stored spacing shift */
static inline int32_t wt_at(const wt_cycle_t *c, uint32_t k)
{
    int32_t sign = 1;
    k &= c->mask;
    if (k > c->half) {
        k = c->mask + 1u - k;
        sign = -1;
    }
    if (k > c->quarter)
        k = c->half - k;
    return sign * (int32_t)c->d[k << c->shift];
}

/* one cycle at phase ph, linearly interpolated, crossfaded from frame f0 (c0) to f1 (c1) by fr15 (Q15); Q15 out */
static int32_t wt_read(const wt_cycle_t *c0, const wt_cycle_t *c1, uint32_t ph, int32_t fr15)
{
    uint32_t sl2 = c0->sl2;
    uint32_t i0 = ph >> (32u - sl2);
    uint32_t frac = (ph >> (32u - sl2 - 16u)) & 0xFFFFu;
    int32_t a0 = wt_at(c0, i0), b0 = wt_at(c0, i0 + 1u);
    int32_t a1 = wt_at(c1, i0), b1 = wt_at(c1, i0 + 1u);
    int32_t s0 = a0 + (int32_t)(((int64_t)(b0 - a0) * (int32_t)frac) >> 16);
    int32_t s1 = a1 + (int32_t)(((int64_t)(b1 - a1) * (int32_t)frac) >> 16);
    return s0 + (((s1 - s0) * fr15) >> 15);
}

static void wt_note_on(track_t *t, voice_t *v)
{
    (void)t;
    v->ph[0] = v->ph[1] = 0;     /* A and B phase */
    v->s[0] = v->s[1] = v->s[2] = 0;   /* feedback lowpass, previous A sample, A's DC estimate */
}

static void wt_render(track_t *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    const int16_t *p = t->p;
    uint32_t pi = (uint32_t)(t - trk), i;
    const wt_view_t *va, *vb;
    wt_cycle_t ca0, ca1, cb0, cb1;
    uint32_t inc = m->inc, incb, r, la, lb;
    uint32_t a0, a1, b0, b1, phA, phB, fboff;
    int32_t afr, bfr, fbq, fmq, lvl, fm, prev, lp, dc;
    if (pi >= NPART)
        return;
    if (n > CTL)
        n = CTL;
    va = &wt_view[pi][0];
    vb = &wt_view[pi][1];
    r = (uint32_t)clamp(p[P_E7], 0, (int32_t)WT_RATIO_N - 1);
    incb = (uint32_t)(((uint64_t)inc * WT_RATIO_Q16[r]) >> 16);
    if (incb > 0x80000000u)
        incb = 0x80000000u;
    la = va->data ? wt_mip_level(va->base_log2, va->mip_last_log2, inc) : 0;
    lb = vb->data ? wt_mip_level(vb->base_log2, vb->mip_last_log2, incb) : 0;
    wt_frames(va, clamp(p[P_E1] + (m->cutoff >> 8), 0, 127), &a0, &a1, &afr);
    wt_frames(vb, clamp(p[P_E5], 0, 127), &b0, &b1, &bfr);
    if (va->data) {
        wt_cycle(va, a0, la, &ca0);
        wt_cycle(va, a1, la, &ca1);
    }
    if (vb->data) {
        wt_cycle(vb, b0, lb, &cb0);
        wt_cycle(vb, b1, lb, &cb1);
    }
    fbq = clamp(p[P_E2], 0, 127) * 310;                /* phase feedback: up to 0.60 cycle (Q16) */
    fm = clamp(p[P_E3] + ((m->shape - (64 << 8)) >> 8), 0, 127);
    fmq = fm * 516;                                    /* B>A: up to one cycle (Q16) */
    lvl = clamp(p[P_E6], 0, 127) * 258;                /* B's level in the mix: 0 = modulator only */
    phA = v->ph[0];
    phB = v->ph[1];
    lp = v->s[0];
    prev = v->s[1];
    dc = v->s[2];
    fboff = ((uint32_t)prev * (uint32_t)fbq) << 1;
    for (i = 0; i < n; i++) {
        int32_t b = vb->data ? wt_read(&cb0, &cb1, phB, bfr) : osc_sine(phB);
        uint32_t off = ((uint32_t)clamp(b, -32767, 32767) * (uint32_t)fmq) << 1;
        uint32_t rd = phA + off + fboff;
        int32_t a = va->data ? wt_read(&ca0, &ca1, rd, afr) : osc_sine(rd);
        int32_t y;
        dc += ((a - dc) * (int32_t)WT_DC_K) >> 15;     /* A's DC, also taken off the feedback path */
        a -= dc;
        lp += ((a - lp) * 24884) >> 15;                /* one-pole lowpass on the feedback */
        prev = clamp(lp, -32767, 32767);
        fboff = ((uint32_t)prev * (uint32_t)fbq) << 1;
        y = a + ((b * lvl) >> 15);
        y = soft_knee(y, 24000);
        out[i] += voice_amp(y, m, i);
        phA += inc;
        phB += incb;
    }
    v->ph[0] = phA;
    v->ph[1] = phB;
    v->s[0] = lp;
    v->s[1] = prev;
    v->s[2] = dc;
}

/* EDIT's graph, UI only: A's output (FM, feedback, ratio) and B's raw wave at a fixed two-cycle display
 * pitch. Reads p[] and the XIP tables, touches no voice or wt_view state. */
static void wt_preview(const track_t *t, int32_t *a, int32_t *b, uint32_t n)
{
    wt_view_t va, vb;
    wt_cycle_t ca0, ca1, cb0, cb1;
    uint32_t inc, incb, r, la, lb, a0, a1, b0, b1, phA = 0, phB = 0, i;
    int32_t afr, bfr, fbq, fmq, fm, prev = 0, lp = 0, dc = 0;
    if (!n)
        return;
    wt_resolve(t->p[P_E0], &va);
    wt_resolve(t->p[P_E4], &vb);
    r = (uint32_t)clamp(t->p[P_E7], 0, (int32_t)WT_RATIO_N - 1);
    inc = (uint32_t)(((uint64_t)2u << 32) / n);        /* two cycles across the graph */
    incb = (uint32_t)(((uint64_t)inc * WT_RATIO_Q16[r]) >> 16);
    if (incb > 0x80000000u)
        incb = 0x80000000u;
    la = va.data ? wt_mip_level(va.base_log2, va.mip_last_log2, inc) : 0;
    lb = vb.data ? wt_mip_level(vb.base_log2, vb.mip_last_log2, incb) : 0;
    wt_frames(&va, clamp(t->p[P_E1], 0, 127), &a0, &a1, &afr);
    wt_frames(&vb, clamp(t->p[P_E5], 0, 127), &b0, &b1, &bfr);
    if (va.data) {
        wt_cycle(&va, a0, la, &ca0);
        wt_cycle(&va, a1, la, &ca1);
    }
    if (vb.data) {
        wt_cycle(&vb, b0, lb, &cb0);
        wt_cycle(&vb, b1, lb, &cb1);
    }
    fbq = clamp(t->p[P_E2], 0, 127) * 310;
    fm = clamp(t->p[P_E3], 0, 127);
    fmq = fm * 516;
    for (i = 0; i < n; i++) {
        int32_t bs = vb.data ? wt_read(&cb0, &cb1, phB, bfr) : osc_sine(phB);
        uint32_t off = ((uint32_t)clamp(bs, -32767, 32767) * (uint32_t)fmq) << 1;
        uint32_t fboff = ((uint32_t)prev * (uint32_t)fbq) << 1;
        int32_t as = va.data ? wt_read(&ca0, &ca1, phA + off + fboff, afr) : osc_sine(phA + off + fboff);
        dc += ((as - dc) * (int32_t)WT_DC_K) >> 15;
        as -= dc;
        lp += ((as - lp) * 24884) >> 15;
        prev = clamp(lp, -32767, 32767);
        a[i] = as;
        b[i] = bs;
        phA += inc;
        phB += incb;
    }
}

/* name, {WAVE, POS, FDBK, B>A, WAVE, POS, LEVEL, RATIO}, {A D S R}, fenv, mono
 * (the cards say WAVE / POS; the MOD and AUTOMATION lists add the oscillator: params.c param_list_name) */
static const preset_t WT_PRESETS[] = {
    {"WT BASS",  {0, 24, 28, 18, 0,  0, 45, 1}, {0, 60, 70, 25},   25, 1, FX(0, 0, 10, 10)},
    {"FM LEAD",  {0, 48,  8, 62, 0,  0,  0, 3}, {2, 70, 95, 35},   15, 1, FX(0, 0, 35, 20)},
    {"GLASS FM", {1, 30,  0, 55, 1, 90,  0, 7}, {0, 95,  0, 90},   30, 0, FX(0, 20, 35, 55)},
    {"WT PAD",   {1, 52, 10, 14, 1, 78, 50, 4}, {75, 90, 110, 95}, 18, 0, FX(0, 45, 20, 65)},
    {"GROWL",    {0, 32, 55, 34, 0,  0, 25, 3}, {0, 55, 60, 30},   35, 1, FX(20, 0, 10, 10)},
    {"DIGITAL",  {1, 18, 50, 40, 1, 64, 20, 9}, {0, 65, 70, 40},   20, 0, FX(10, 0, 30, 20)},
    {"PLUCK",    {1, 62,  0,  0, 1, 62,  0, 3}, {0, 88,  0, 65},   48, 0, FX(0, 0, 30, 25)},
    {"SWEEP",    {1, 40, 18, 22, 1, 40, 30, 5}, {40, 80, 90, 80},  40, 0, FX(0, 60, 40, 50)},
    {"WT FDBK",  {0, 80, 110, 95, 1, 40, 60, 4}, {2, 70, 95, 35},   25, 1, FX(0, 10, 40, 25)},
    {"HOLLOW",   {1, 20,  0, 28, 1, 100, 70, 7}, {50, 85, 110, 90}, 25, 0, FX(0, 40, 20, 70)},
};

static const engine_t ENG_WT = {
    .name = "WAVETABLE",
    .page_title = {"OSC A", "OSC B"},
    .edit = {
        {"WAVE", F_ENUM, 0, 4, 0, N_WT_WAV, 0},
        {"POS", F_PCT, 0, 127, 0, 0, 0},
        {"FDBK", F_PCT, 0, 127, 0, 0, 0},
        {"B>A", F_PCT, 0, 127, 0, 0, 0},
        {"WAVE", F_ENUM, 0, 4, 0, N_WT_WAV, 0},
        {"POS", F_PCT, 0, 127, 0, 0, 0},
        {"LEVEL", F_PCT, 0, 127, 0, 0, 0},
        {"RATIO", F_ENUM, 0, (int16_t)(WT_RATIO_N - 1u), 3, N_WT_RATIO, 0},
    },
    .presets = WT_PRESETS,
    .npresets = NELEM(WT_PRESETS),
    .knob = {P_E1, P_E2, P_E3, P_E6},
    .note_on = wt_note_on,
    .render = wt_render,
    .block = wt_block,
};
