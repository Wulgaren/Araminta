/* SPDX-License-Identifier: GPL-3.0-only */
/* PHYS BOWED: a bowed string after STK's Bowed (Perry Cook, Gary Scavone; the Smith / McIntyre-Woodhouse
 * waveguide), in fixed point, with a viola-like body. eng_phys.c includes it after phys_dsp.c.
 *
 * Two delay lines meet at the bow: the neck side (bow to nut) and the bridge side (bow to bridge). Each
 * sample the bow sees the string's velocity there (the two reflections), and the friction table decides
 * how much of the difference to the bow's own velocity it passes on: below the table's knee the hair
 * sticks (the string moves with the bow), above it the string slips. That stick-slip is the bowed
 * sawtooth (Helmholtz motion); low pressure or a slow bow lets it break up (the scratch, the whistle).
 *
 *   per block   px_bow_block: the line lengths from the pitch (less the bridge filter's delay; an
 *               octave up while a line would overflow), the bridge filter, the friction slope, the body mix
 *   per sample  px_bow_run: string, then the body (three band-passes: the air and the wood resonance of
 *               a viola, ~270 and ~450 Hz, and the bridge hill ~2.2 kHz, mixed onto the direct string)
 *
 * Signals Q20 as phys_dsp.c; the lines are clamped at +-4.0 so nothing can run away. */

#define PX_BNECK 832                                     /* bow -> nut line (the longer side) */
#define PX_BBRDG 216                                     /* bow -> bridge line (POS up to a quarter); the two
                                                          * fill SYMP's slot: down to ~50 Hz before the fold */
#define PX_BLIM ((4 << 20) + 1)                          /* +1: -4.0 is 0xFFC00000, which build.py's check
                                                          * reads as a chip ROM address once JieLi loads it */

typedef struct {
    int32_t neck[PX_BNECK], brdg[PX_BBRDG];              /* Q20 */
    uint32_t wn, wb;                                     /* next write (0 .. the line's length - 1) */
    int32_t lp;                                          /* bridge reflection filter */
    int32_t body[3][2];                                  /* the body's SVF states */
    px_svf_t bc[3];                                      /* their coefficients (fixed: px_bow_init) */
    int32_t dc_x, dc_y;                                  /* DC block on the output */
    uint32_t rng;
} px_bow_t;

typedef struct {                                         /* per block */
    uint32_t dn, db;                                     /* line delays, samples Q16 (>= 1) */
    int32_t pole, loss;                                  /* bridge filter: y = (1 - pole) x + pole y; gain; Q16 */
    int32_t slope;                                       /* friction: 5 - 4 pressure, Q16 */
    int32_t bv;                                          /* bow velocity, Q20 */
    int32_t hair;                                        /* rosin noise into the bow, Q16 */
    int32_t direct, wb[3];                               /* body mix: the direct string, each resonance; Q16 */
} px_bow_blk_t;

/* STK's BowTable: min(1, (|x| + 0.75)^-4) for |x| = 0, 1/16 .. 4, Q15 */
static const int16_t PX_BOW_TAB[65] = {
    32767, 32767, 32767, 32767, 32767, 25711, 20456, 16478, 13421, 11042, 9167, 7674, 6472, 5497, 4699, 4041,
    3494, 3036, 2651, 2325, 2048, 1811, 1607, 1431, 1279, 1146, 1030, 928, 839, 760, 690, 628,
    573, 524, 480, 440, 405, 373, 344, 317, 294, 272, 253, 235, 218, 203, 190, 177,
    166, 155, 145, 136, 128, 120, 113, 107, 100, 95, 89, 85, 80, 76, 72, 68, 64,
};

#define PX_HZ(h) ((uint32_t)(((uint64_t)(h) << 32) / FS))

/* a string at rest, its body tuned */
static void px_bow_init(px_bow_t *b, uint32_t seed)
{
    b->rng = seed | 1u;
    px_svf_coef(&b->bc[0], PX_HZ(270), 768u);            /* air, q 3 */
    px_svf_coef(&b->bc[1], PX_HZ(450), 768u);            /* wood, q 3 */
    px_svf_coef(&b->bc[2], PX_HZ(2200), 307u);           /* bridge hill, q 1.2 */
}

/* f0 cycles Q32; Q16 0..1: pres(sure), brit, damp, pos (bow to bridge, 0.03 .. 0.25 of the string), acc
 * (bow speed at full velocity), body (mix), hair (rosin noise); env Q15 (the voice's envelope: the bow) */
static void px_bow_block(px_bow_blk_t *B, uint32_t f0, int32_t pres, int32_t brit, int32_t damp, int32_t pos,
                         int32_t acc, int32_t body, int32_t hair, int32_t env)
{
    uint32_t beta = 1966u + (uint32_t)px_m(pos, 14418, 16);   /* 0.03 + 0.22 pos, Q16 */
    int32_t pole = 55706 - px_m(brit, 32768, 16);         /* 0.85 .. 0.35 (STK: 0.65) */
    uint64_t fd = ((uint64_t)pole << 16) / (uint32_t)(65536 - pole);   /* its delay, p / (1 - p), Q16 */
    uint64_t d = f0 ? ((uint64_t)1 << 48) / f0 : (uint64_t)1 << 40;   /* period, samples Q16 */
    d = d > fd + (2u << 16) ? d - fd : 2u << 16;
    while ((d * (65536u - beta) >> 16) > (PX_BNECK - 2u) << 16 || (d * beta >> 16) > (PX_BBRDG - 2u) << 16)
        d >>= 1;                                         /* below the lines: an octave up */
    B->dn = (uint32_t)(d * (65536u - beta) >> 16);
    B->db = (uint32_t)(d * beta >> 16);
    if (B->db < 65536u)
        B->db = 65536u;
    if (B->dn < 65536u)
        B->dn = 65536u;
    B->pole = pole;
    B->loss = 57672 + px_m(damp, 7536, 16);               /* 0.88 .. 0.995 (STK: 0.95) */
    B->slope = 327680 - px_m(pres, 262144, 16);           /* 5 .. 1 */
    B->bv = px_m(31457 + px_m(acc, 209715, 16), env, 15); /* STK: 0.03 + 0.2 amplitude */
    B->hair = hair;
    B->direct = 65536 - (body >> 1);
    B->wb[0] = px_m(body, 43691, 16);                     /* 2 / q */
    B->wb[1] = px_m(body, 43691, 16);
    B->wb[2] = px_m(px_m(body, brit, 16), 81920, 16);     /* 1.5 / q, by TONE */
}

/* linear-interpolated read d (Q16, 1 .. len - 2) samples back from the next write w of a line len long */
static inline int32_t px_bow_tap(const int32_t *l, int32_t len, uint32_t w, uint32_t d)
{
    int32_t i = (int32_t)w - (int32_t)(d >> 16), j;
    if (i < 0)
        i += len;
    j = i ? i - 1 : len - 1;
    return l[i] + px_m(l[j] - l[i], (int32_t)(d & 0xFFFFu), 16);
}

/* write v at w, advance w */
static inline void px_bow_put(int32_t *l, uint32_t len, uint32_t *w, int32_t v)
{
    l[*w] = px_clamp(v, -PX_BLIM, PX_BLIM);
    if (++*w == len)
        *w = 0;
}

/* n samples into y; ax: the rosin noise alone (eng_phys.c mixes it in by EXC) */
static void px_bow_run(const px_bow_blk_t *B, px_bow_t *b, int32_t *y, int32_t *ax, uint32_t n)
{
    uint32_t i, k;
    for (i = 0; i < n; i++) {
        int32_t nut = -px_bow_tap(b->neck, PX_BNECK, b->wn, B->dn);
        int32_t br = px_bow_tap(b->brdg, PX_BBRDG, b->wb, B->db);
        int32_t bref, dv, u, f, nv, o, nz;
        b->lp = br + px_m(b->lp - br, B->pole, 16);
        bref = -px_m(b->lp, B->loss, 16);
        nz = px_m((int32_t)px_rand(&b->rng) >> 11, B->bv, 20);   /* +-bv */
        dv = B->bv - (bref + nut) + px_m(nz, B->hair, 16);
        u = px_m(dv < 0 ? -dv : dv, B->slope, 16);            /* Q20; the table steps 1/16 = 2^16 */
        if (u >= 64 << 16) {
            f = PX_BOW_TAB[64];
        } else {
            int32_t j = u >> 16;
            f = PX_BOW_TAB[j] + px_m(PX_BOW_TAB[j + 1] - PX_BOW_TAB[j], u & 0xFFFF, 16);
        }
        nv = px_m(dv, f, 15);
        px_bow_put(b->neck, PX_BNECK, &b->wn, bref + nv);
        px_bow_put(b->brdg, PX_BBRDG, &b->wb, nut + nv);
        o = px_m(br, B->direct, 16);
        for (k = 0; k < 3u; k++) {                       /* body: band-pass SVFs (phys_dsp.c's mode) */
            const px_svf_t *c = &b->bc[k];
            int32_t *s = b->body[k], t = px_m(c->gh, br - px_m(c->rpg, s[0], 28) - s[1], 30), v = s[0] + t;
            s[0] = v + t;
            t = px_m(c->g, v, 28);
            s[1] += t + t;
            o += px_m(v, B->wb[k], 16);
        }
        b->dc_y = o - b->dc_x + px_m(b->dc_y, 65208, 16);     /* DC block, ~30 Hz */
        b->dc_x = o;
        y[i] = b->dc_y;
        ax[i] = nz;
    }
}
