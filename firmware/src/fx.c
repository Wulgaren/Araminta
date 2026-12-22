/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* Effects: per-track insert chain (6 reorderable stages) plus the shared DELAY / REVERB / SLICER / TAPE
 * buses (SEND for all, CHAIN on one track; TAPE also MASTER on the whole mix). Mono buses, stereo dry mix.
 * Reverb: two tanks in .pool. CHAIN owner runs tank 0 as an insert; other tracks
 * (and all tracks when no CHAIN) SEND into tank 1 when chained, else tank 0.
 * TYPE/SIZE/DAMP are shared globals; each tank keeps its own running model state. */
#ifndef FX_GATE
#define FX_GATE 1                /* 0: old path (tests/gate_test.c builds both) */
#endif
#define DLY_LEN 65536u           /* 1.49 s: 1/4 fits from 41 BPM, 1/4D from 61, 1/2 from 81 */
static int16_t dly_buf[DLY_LEN] __attribute__((section(".pool")));
static const uint16_t REV_COMB[4] = {1116, 1188, 1277, 1356};
static const uint16_t REV_AP[2] = {556, 441};
/* the send delay's head and low-pass, and the buses' one-block pipeline (bus_take -> bus_run); cleared with the
 * delay (fx_boot, a MASTER DELAY route change) */
static struct {
    uint32_t dly_w;
    int32_t dly_lp, dly_le;          /* the low-pass and its rounding remainder (dly_process_late) */
    int32_t dly_dc_x;                /* FBLP loop: the DC estimate its blocker subtracts */
    int32_t bus_d[CTL], bus_r[CTL];  /* the last block's sends (after perf_pre): this block's bus input (bus_take) */
    int16_t bus_g[5];                /* their DLY / REV settings as the matrix folded them (bus_g_swap) */
    uint8_t bus_g_ok;                /* bus_g holds a block's (0 before the first: the knobs as they are) */
} fx;

/* SPRING (G_RTYPE 1): one spring of a spring tank, mono like the other buses, in the ROOM's own buffers (no
 * RAM of its own): the input and the loop's return -> a low cut (~110 Hz: a spring carries little bass) ->
 * SP_N stretched first-order allpasses, (a + z^-4) / (1 + a z^-4) (after Valimaki, Parker and Abel: below
 * fs / 8 = 5.5 kHz the group delay rises with frequency, the chirp; each pass round the loop adds more of
 * it: the "boing", the drips) -> the loop's delay line (rev_comb, SP_LEN) -> back through a one-pole
 * low-pass (DAMP) and the decay gain (SIZE). The output: the spring's far end, half way along the loop
 * (the first sound 15 .. 30 ms after the send: the tank's own pre-delay; a slow wobble of a sample or two
 * on it), plus a second, quieter pickup at three quarters (a shorter spring beside it: denser). SIZE sets
 * the loop's length (30 .. 60 ms) and its decay; DAMP the loop's low-pass. The allpasses' states: 4
 * samples each (int32), in rev_ap's memory. Changing the model fades the old one's block out and clears both buffers. */
#define SP_LEN 4096u                     /* the loop's line in rev_comb (4937 samples) */
#define SP_MASK (SP_LEN - 1u)
#define SP_N 10u                         /* allpass stages */
#define SP_A 2867                        /* their coefficient, Q12 (0.7: Q12 keeps (x - o) * a in 32 bits up to
                                          * |x - o| < 749000, far past any peak the chain reaches) */

/* HALL (G_RTYPE 2, 1.2): a smooth, dense, stereo reverb, again in ROOM's buffers (its few states and one block
 * of work in the pool, no .bss). ROOM's 4 combs each ring on their own (the metallic tone); here every echo
 * goes round 8 lines that all feed each other, and they run at half the rate (22.05 kHz: the same memory holds
 * twice the time, so twice the resonances, at half the work; the tail stops near 10 kHz, as a hall's air
 * does). The send (every other sample of it, low-passed 1 2 1; ROOM's level) -> a low cut (~110 Hz: no boom
 * in a long tail) -> 2 allpass diffusers (rev_ap: a drum's click smeared into a burst) -> into the 8 lines
 * (rev_comb, mutually prime lengths, 21 .. 34 ms). Lines 1, 2, 4, 7 are read through slow sines (+-HL_MOD
 * samples, between samples; 0.37 or 0.74 Hz, each in its own phase): the resonances drift instead of ringing.
 * Lines 0, 3, 5, 6, read at their ends, go through a one-pole low-pass (DAMP: the mixing takes every echo
 * through them); every
 * line through its gain (from its length: all decay alike; RT60 below the damping 0.5 s at SIZE 0, 4 s at
 * 90, 9 s at 127; ~2.4 s heard at 90 with DAMP 60); then the 8 x 8 mixing: a conference matrix (Paley,
 * order 8: every line feeds the 7 others, +-1 each, none itself: no flutter at a line's own length), with
 * the send added. Stereo: left lines 0 3 4 -7, right 1 2 5 6 (sums spread over the matrix's rows); the wet
 * bus (mono) gets left + right, rev_side left - right, which mix_block adds to the left and takes from the
 * right (rev_side_mix). Back to 44.1 kHz between samples. Rounding: a loud line's gain rounds to the nearest
 * (the tail decays as it should), a quiet one's towards zero (it ends in exact silence: no limit cycle), and
 * the low-passes keep their steps' remainders (no offset). */
#define HL_NL 8u                         /* lines */
#define HL_NAP 2u                        /* diffusers */
#define HL_NC (CTL / 2u)                 /* a block at half the rate */
#define HL_MOD 8                         /* the taps' swing, samples (read 2 .. 18 samples short of the end) */
#define HL_LPM 0x69u                     /* the lines with a low-pass */
#define HL_KD(d) (32767 - (d) * 180)     /* its coefficient (Q15) for DAMP d: none at 0 .. ~1 kHz at 127 */
#define HL_LOUD 32                       /* a line this loud (two samples' sum) rounds its gain to the nearest */
#define HL_OUT 4                         /* the outputs' gain: the level of ROOM's tail */
static const uint16_t HL_LEN[HL_NL] = {467, 509, 547, 593, 631, 673, 709, 743};   /* (+1 each: the mirror) */
static const uint16_t HL_AP[HL_NAP] = {131, 307};
static const int16_t HL_APG[HL_NAP] = {11469, 10240};               /* Q14: 0.7, 0.625 */
_Static_assert(CTL % 2u == 0u && HL_NC + 2u * HL_MOD + 2u < 467u && HL_NC <= 131u, "HALL: one wrap a block at most");

/* SHIMR / CLOUD grain lines (one model at a time per tank: CLOUD is larger). */
#define SH_LEN 2048u
#define SH_AMT 15200                     /* Q15 ~0.46 (JIANT MOD 80) */
#define CL_LEN 8192u                                     /* half rate: ~0.37 s (POOL: was 16384 / ~0.74 s) */
#define CL_N 12u
#define CL_GAP 1000                                      /* samples between grain births */
#define CL_MOD 48                                        /* chance a grain is pitched (JIANT MOD 48) */

/* One reverb engine's buffers + running state. Tank 0 = CHAIN insert (or sole SEND bus);
 * tank 1 = SEND bus while another track owns REV as CHAIN. */
typedef struct {
    int16_t comb[1116 + 1188 + 1277 + 1356];
    union {                          /* ROOM's allpasses; SPRING's allpass chain (int32: no clamps) */
        int16_t ap[556 + 441];
        int32_t sp[(556 + 441) / 2];
    } u;
    struct {                          /* HALL's state */
        uint16_t i[HL_NL], d[HL_NAP];
        int32_t lp[HL_NL], le[HL_NL];
        int32_t x, m, s, hp, he;
        int16_t g[HL_NL], sz;
        uint32_t ph;
        uint8_t side;
        int32_t sd[CTL];
        int32_t bx[HL_NC], l[HL_NC], r[HL_NC];
        int16_t y[HL_NL][HL_NC];
    } hl;
    union {
        int16_t shim[SH_LEN];
        int16_t cloud[CL_LEN];
    } gran;
    int32_t shim_fb[CTL];
    struct { uint32_t pos, inc; uint16_t len, age; int16_t pl, pr; } cl_g[CL_N];
    uint16_t comb_i[4], ap_i[2];
    int32_t comb_lp[4];
    uint8_t rtype;                       /* model running on this tank (tracks G_RTYPE) */
    uint32_t sh_w, sh_ph;                /* SHIMR */
    uint32_t cl_w, cl_rng;               /* CLOUD */
    int32_t cl_next, cl_lp, cl_half;
    uint16_t sp_w;                       /* SPRING */
    int32_t sp_lp, sp_hp, sp_he, sp_size;            /* sp_he is also CLOUD's DC-blocker state */
    uint32_t sp_ph;
} rev_tank_t;
static rev_tank_t rev_tank[2] __attribute__((section(".pool")));
static rev_tank_t *R = &rev_tank[0];
#define rev_comb (R->comb)
#define rev_ap (R->u.ap)
#define rev_side (R->hl.sd)
#define rev_gran (R->gran)
#define shim_buf (R->gran.shim)
#define cloud_buf (R->gran.cloud)
#define shim_fb (R->shim_fb)
#define cl_g (R->cl_g)
_Static_assert(sizeof ((rev_tank_t *)0)->comb / 2u >= SP_LEN &&
               sizeof ((rev_tank_t *)0)->u.sp / 4u >= 4u * (SP_N + 1u), "SPRING in ROOM's buffers");
_Static_assert(467 + 509 + 547 + 593 + 631 + 673 + 709 + 743 + HL_NL <= sizeof ((rev_tank_t *)0)->comb / 2u &&
               131 + 307 <= sizeof ((rev_tank_t *)0)->u.ap / 2u, "HALL in ROOM's buffers");
_Static_assert(CL_LEN >= SH_LEN, "CLOUD line holds SHIMR");

/* TAPE (EFFECTS bus, FUN17): one rotating-head varispeed shared by the three routes. The head reads
 * behind the write head; ph is the head's delay in Q16 samples. Two heads half a window apart crossfade,
 * so a slow or fast head has no jump where it wraps. TP_D is the head's base delay; it rests at
 * TP_COMP = TP_D + TP_W/4, which is also the dry path's compensation. WOW adds a slow and a fast
 * offset to the head (pitch wobble), DROP gates the wet now and then. CHAIN runs it in the owner
 * track's list, SEND on the send bus, MASTER on the whole mix. At SPEED 100 it is a single head at
 * TP_COMP, not a comb. */
#define TP_N 2048u
#define TP_W 1024u
#define TP_D 256u                              /* the head's base delay */
#define TP_COMP (TP_D + TP_W / 4u)             /* 512: its rest, and the dry path's compensation */
#define TP_FADE 128u                           /* head-wrap crossfade, samples (2.9 ms) */
#define TP_MASK (TP_N - 1u)
#define TP_SLEW 512                            /* Q16 speed a block (about 1.4 s for 25..400 %) */
_Static_assert((TP_N & (TP_N - 1u)) == 0u && (TP_W & (TP_W - 1u)) == 0u &&
               (TP_COMP & (TP_COMP - 1u)) == 0u && TP_D + TP_W + TP_D < TP_N, "TAPE lines");
static int16_t tp_buf[2][TP_N] __attribute__((section(".pool")));
static int32_t tp_comp[2][TP_COMP] __attribute__((section(".pool")));
/* SPEED percent 25..400 -> pitch in 1/16 semitones (192 * log2(percent / 100)). */
static const int16_t TAPE_PITCH16[376] = {
    -384, -373, -363, -353, -343, -333, -324, -316, -307, -299, -291, -283, -275, -268, -261, -254,
    -247, -240, -234, -227, -221, -215, -209, -203, -198, -192, -187, -181, -176, -171, -166, -161,
    -156, -151, -146, -141, -137, -132, -128, -124, -119, -115, -111, -107, -103, -99, -95, -91,
    -87, -83, -80, -76, -72, -69, -65, -62, -58, -55, -52, -48, -45, -42, -39, -35,
    -32, -29, -26, -23, -20, -17, -14, -11, -8, -6, -3, 0, 3, 5, 8, 11,
    14, 16, 19, 21, 24, 26, 29, 31, 34, 36, 39, 41, 43, 46, 48, 51,
    53, 55, 57, 60, 62, 64, 66, 68, 71, 73, 75, 77, 79, 81, 83, 85,
    87, 89, 91, 93, 95, 97, 99, 101, 103, 105, 107, 109, 110, 112, 114, 116,
    118, 120, 121, 123, 125, 127, 128, 130, 132, 134, 135, 137, 139, 140, 142, 144,
    145, 147, 149, 150, 152, 153, 155, 157, 158, 160, 161, 163, 164, 166, 167, 169,
    170, 172, 173, 175, 176, 178, 179, 181, 182, 184, 185, 186, 188, 189, 191, 192,
    193, 195, 196, 197, 199, 200, 202, 203, 204, 206, 207, 208, 209, 211, 212, 213,
    215, 216, 217, 218, 220, 221, 222, 223, 225, 226, 227, 228, 230, 231, 232, 233,
    234, 235, 237, 238, 239, 240, 241, 243, 244, 245, 246, 247, 248, 249, 250, 252,
    253, 254, 255, 256, 257, 258, 259, 260, 261, 263, 264, 265, 266, 267, 268, 269,
    270, 271, 272, 273, 274, 275, 276, 277, 278, 279, 280, 281, 282, 283, 284, 285,
    286, 287, 288, 289, 290, 291, 292, 293, 294, 295, 296, 297, 298, 299, 300, 301,
    302, 302, 303, 304, 305, 306, 307, 308, 309, 310, 311, 312, 313, 313, 314, 315,
    316, 317, 318, 319, 320, 320, 321, 322, 323, 324, 325, 326, 326, 327, 328, 329,
    330, 331, 332, 332, 333, 334, 335, 336, 337, 337, 338, 339, 340, 341, 341, 342,
    343, 344, 345, 345, 346, 347, 348, 349, 349, 350, 351, 352, 352, 353, 354, 355,
    356, 356, 357, 358, 359, 359, 360, 361, 362, 362, 363, 364, 365, 365, 366, 367,
    368, 368, 369, 370, 371, 371, 372, 373, 373, 374, 375, 376, 376, 377, 378, 378,
    379, 380, 381, 381, 382, 383, 383, 384,
};
static struct {
    uint32_t w, ph, cw, wow_ph, fl_ph, rng, drop_wait, drop_len, drop_n, drop_step, eff_recip;
    int32_t speed_q16, eff_q16, speed_pitch16, drop_amt;
    uint8_t mode, tempo, head_on;
} tp __attribute__((section(".pool")));
/* Effective SPEED / WOW for the next block: the knob, a step lock or the matrix's folded per-part values
 * (bus_take, mix_block's tail after the parts). A block of latency keeps the global tape out of the parts' race. */
static int16_t tape_speed_eff = 100, tape_wow_eff;
static uint8_t fx_master_gen;                        /* mix_cache invalidation when MASTER routing moves */
/* Route changes and head bypass discard buffered audio without changing source-clock slew. */
static void tape_head_clear(void)
{
    memset(tp_buf, 0, sizeof tp_buf);
    memset(tp_comp, 0, sizeof tp_comp);
    tp.w = tp.cw = 0;
    tp.ph = (TP_W / 4u) << 16;                        /* rest head at TP_COMP */
}
static void tape_clear(void)
{
    memset(&tp, 0, sizeof tp);
    tape_head_clear();
    tp.speed_q16 = tp.eff_q16 = 65536;
    tp.rng = 0x9E3779B9u;
    tp.tempo = (uint8_t)(song.g[G_TTEMPO] != 0);
    tape_speed_eff = song.g[G_TSPEED];
    tape_wow_eff = song.g[G_TWOW];
}
/* TAPE TEMPO ON (the default): the transport and voices keep time, so SPEED is the head's pitch only, as
 * SEND already does. OFF: MASTER / CHAIN move the source clock with SPEED. */
static int tape_keep_time(void)
{
    return song.g[G_TTEMPO] != 0;
}
/* Whether the head has work in its block: WOW / DROPOUT always, and with TEMPO ON its SPEED pitch. While
 * the head slew settles it keeps running, so 100 % lands back on the bit-identical dry path. */
static int tape_head_on(void)
{
    if (!song.g[G_TMIX])
        return 0;
    if (tape_wow_eff || song.g[G_TDROP])
        return 1;
    return tape_keep_time() && tp.speed_q16 != 65536;
}
static void tape_begin(uint32_t mode)
{
    if (tp.mode != (uint8_t)mode) {
        tape_clear();
        tp.mode = (uint8_t)mode;
    }
}
static void tape_pre(void)
{
    int32_t depth = clamp(song.g[G_TMIX], 0, 127);
    int32_t target = clamp(tape_speed_eff, 25, 400);
    int32_t eff_pct = 100 + (target - 100) * depth / 127;
    int32_t eff, pct;
    int keep = tape_keep_time();
    if (tp.tempo != (uint8_t)keep) {                  /* the head restarts at its rest, so only the route
                                                       * that owns the speed moves on the switch */
        tp.tempo = (uint8_t)keep;
        if (song.g[G_TAPEMODE] != TAPE_SEND)
            tp.speed_q16 = 65536;
    }
    eff_pct = clamp(eff_pct, 25, 400);
    eff = eff_pct * 65536 / 100;
    if (!tp.speed_q16)                                /* hosts that never ran fx_boot */
        tp.speed_q16 = tp.eff_q16 = 65536;
    tp.eff_q16 += clamp(eff - tp.eff_q16, -TP_SLEW, TP_SLEW);
    tp.eff_recip = (1u << 31) / (uint32_t)(tp.eff_q16 >> 1);   /* 2^32 / eff, a 32-bit divide */
    /* the head is the send's pitch; with TEMPO ON it is MASTER / CHAIN's pitch too (the dry keeps time) */
    target = song.g[G_TAPEMODE] == TAPE_SEND || keep ? target : 100;
    tp.speed_q16 += clamp(target * 65536 / 100 - tp.speed_q16, -TP_SLEW, TP_SLEW);
    pct = clamp((tp.eff_q16 * 100 + 32768) / 65536, 25, 400);
    tp.speed_pitch16 = TAPE_PITCH16[pct - 25];
    {
        int head = song.g[G_TAPEMODE] == TAPE_SEND || tape_head_on();
        if (tp.head_on && !head)
            tape_head_clear();
        tp.head_on = (uint8_t)head;
    }
}
/* Source-clock varispeed: MASTER (all parts) or the CHAIN owner. SEND leaves the parts alone. */
int32_t tape_pitch16_for(const struct track *t)
{
    int32_t m = song.g[G_TAPEMODE];
    if (!song.g[G_TMIX] || tape_speed_eff == 100 || tape_keep_time())
        return 0;
    if (m == TAPE_MASTER || TAPE_OWNER_OF(m) == (int32_t)(t - trk))
        return tp.speed_pitch16;
    return 0;
}
AUDIO_RAM uint32_t tape_seq_speed_q16(const struct track *t)
{
    int32_t m = song.g[G_TAPEMODE];
    if (song.g[G_TMIX] && !tape_keep_time() && m != TAPE_MASTER && TAPE_OWNER_OF(m) == (int32_t)(t - trk))
        return tp.eff_recip;
    return 65536u;
}
/* the line b read d samples (and fr / 256 more) behind write position w */
static inline int32_t tp_at(const int16_t *b, uint32_t w, int32_t d, uint32_t fr)
{
    int32_t i = ((int32_t)w - d) & (int32_t)TP_MASK;
    int32_t j = (i - 1) & (int32_t)TP_MASK;
    return b[i] + (((b[j] - b[i]) * (int32_t)fr) >> 8);
}
/* The two heads' weights at head position phh (samples). The head that wraps has weight 0 at the wrap;
 * the other holds the sound, then the new one fades in over TP_FADE. A cosine over the whole window would
 * put weight 1 on the wrapping head at ph W/2 and click there (the old moving-tap bug). */
static inline void tp_weights(uint32_t phh, int32_t *wa, int32_t *wb)
{
    if (phh < TP_FADE) {
        *wa = (int32_t)phh;
        *wb = (int32_t)TP_FADE - *wa;
    } else if (phh < TP_W / 2u) {
        *wa = (int32_t)TP_FADE;
        *wb = 0;
    } else if (phh < TP_W / 2u + TP_FADE) {
        *wa = (int32_t)(TP_W / 2u + TP_FADE - phh);
        *wb = (int32_t)TP_FADE - *wa;
    } else {
        *wa = 0;
        *wb = (int32_t)TP_FADE;
    }
}
/* one block of a head that holds still (no WOW, SPEED settled at 100 %, no drop under way or due in the
 * block): the taps and weights are the block's, and the output is what the moving loop would give. */
static inline void tape_run_still(const int32_t *il, const int32_t *ir, int32_t *ol, int32_t *orr, uint32_t n)
{
    uint32_t i, w = tp.w, fr = (tp.ph >> 8) & 255u, phh = tp.ph >> 16;
    int32_t d0 = (int32_t)TP_D + (int32_t)phh, d1 = (int32_t)TP_D + (int32_t)((phh + TP_W / 2u) & (TP_W - 1u));
    int32_t wa, wb;
    tp_weights(phh, &wa, &wb);
    if (!wa || !wb) {                              /* one head holds the sound: (a * TP_FADE) / TP_FADE is a */
        int32_t d = wa ? d0 : d1;
        for (i = 0; i < n; i++) {
            tp_buf[0][w] = (int16_t)clamp(il[i], -32768, 32767);
            tp_buf[1][w] = (int16_t)clamp(ir[i], -32768, 32767);
            ol[i] = tp_at(tp_buf[0], w, d, fr);
            orr[i] = tp_at(tp_buf[1], w, d, fr);
            w = (w + 1u) & TP_MASK;
        }
    } else {
        for (i = 0; i < n; i++) {
            tp_buf[0][w] = (int16_t)clamp(il[i], -32768, 32767);
            tp_buf[1][w] = (int16_t)clamp(ir[i], -32768, 32767);
            ol[i] = (tp_at(tp_buf[0], w, d0, fr) * wa + tp_at(tp_buf[0], w, d1, fr) * wb) / (int32_t)TP_FADE;
            orr[i] = (tp_at(tp_buf[1], w, d0, fr) * wa + tp_at(tp_buf[1], w, d1, fr) * wb) / (int32_t)TP_FADE;
            w = (w + 1u) & TP_MASK;
        }
    }
    tp.w = w;
    if (song.g[G_TDROP])
        tp.drop_wait -= n;
    else
        tp.drop_n = tp.drop_wait = 0;
}
/* one block of the head. in and out may be the same array (the CHAIN stage). With DROP on, MASTER runs it
 * on a whole mix at 100 % SPEED, on top of a render already near the block's budget: a still head takes
 * tape_run_still. */
static __attribute__((noinline)) void tape_run(const int32_t *il, const int32_t *ir, int32_t *ol, int32_t *orr, uint32_t n)
{
    uint32_t i, winc = LFO_INC[44] / CTL, finc = LFO_INC[91] / CTL;   /* 0.5 Hz wow, 6 Hz flutter */
    int32_t wowd = (int32_t)tape_wow_eff * (int32_t)TP_D / 127;
    if (!wowd && tp.speed_q16 == 65536 && (!song.g[G_TDROP] || (!tp.drop_n && tp.drop_wait >= n))) {
        tape_run_still(il, ir, ol, orr, n);
        return;
    }
    for (i = 0; i < n; i++) {
        int32_t l = il[i], r = ir[i], bend = 0, wa, wb, d0, d1, a, b, yl, yr;
        uint32_t fr = (tp.ph >> 8) & 255u, phh = tp.ph >> 16;
        int32_t wow = 0;
        tp_buf[0][tp.w] = (int16_t)clamp(l, -32768, 32767);
        tp_buf[1][tp.w] = (int16_t)clamp(r, -32768, 32767);
        if (wowd) {
            wow = ((osc_sine(tp.wow_ph) + (osc_sine(tp.fl_ph) >> 2)) * wowd) >> 15;
            tp.wow_ph += winc;
            tp.fl_ph += finc;
        }
        d0 = (int32_t)TP_D + (int32_t)phh + wow;
        d1 = (int32_t)TP_D + (int32_t)((phh + TP_W / 2u) & (TP_W - 1u)) + wow;
        tp_weights(phh, &wa, &wb);
        a = tp_at(tp_buf[0], tp.w, d0, fr);
        b = tp_at(tp_buf[0], tp.w, d1, fr);
        yl = (a * wa + b * wb) / (int32_t)TP_FADE;
        a = tp_at(tp_buf[1], tp.w, d0, fr);
        b = tp_at(tp_buf[1], tp.w, d1, fr);
        yr = (a * wa + b * wb) / (int32_t)TP_FADE;
        if (song.g[G_TDROP]) {
            if (tp.drop_n) {                               /* short pitch fluctuation, not a level dip */
                uint32_t age = tp.drop_len - tp.drop_n;
                uint32_t ph = age * tp.drop_step;
                bend = (tp.drop_amt * osc_sine(ph)) >> 15;
                tp.drop_n--;
            } else if (tp.drop_wait) {
                tp.drop_wait--;
            } else {
                tp.rng = tp.rng * 1664525u + 1013904223u;
                tp.drop_wait = 22050u + (tp.rng % 44100u);     /* 0.5 .. 1.5 s */
                if ((tp.rng & 3u) != 0u) {                     /* 3 in 4 waits */
                    tp.rng = tp.rng * 1664525u + 1013904223u;
                    tp.drop_len = 1323u + (tp.rng % 2205u);    /* 30 .. 80 ms */
                    tp.drop_step = 0x80000000u / tp.drop_len;
                    tp.rng = tp.rng * 1664525u + 1013904223u;
                    tp.drop_amt = 4096 + (int32_t)(tp.rng % 8193u);   /* 1/16 .. 3/16 x speed */
                    if (tp.rng & 1u)
                        tp.drop_amt = -tp.drop_amt;
                    tp.drop_n = tp.drop_len;
                }
            }
        } else {
            tp.drop_n = tp.drop_wait = 0;
        }
        ol[i] = yl;
        orr[i] = yr;
        tp.w = (tp.w + 1u) & TP_MASK;
        tp.ph = (tp.ph + (65536u - (uint32_t)tp.speed_q16) + (uint32_t)bend) & ((TP_W << 16) - 1u);
    }
}
/* the dry path's fixed delay, so SEND/MASTER line up with the head's rest delay */
static void tape_comp_delay(int32_t *l, int32_t *r, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        int32_t dl = tp_comp[0][tp.cw], dr = tp_comp[1][tp.cw];
        tp_comp[0][tp.cw] = l[i];
        tp_comp[1][tp.cw] = r[i];
        l[i] = dl;
        r[i] = dr;
        tp.cw = (tp.cw + 1u) & (TP_COMP - 1u);
    }
}

/* P_IORD: low 10 bits are the chain order (factorial 0..719). Bits 10..15 are one flag per
 * stage (INS_DIST .. INS_CHOR): 0 the stage is in the chain, 1 it is a parallel send.
 * Flags 0 is every older project. A project with a flag set does not load on firmware that
 * still rejects any P_IORD above 719. */
#define IORD_PERM 1023u
#define IORD_SEND 0xFC00u
static uint16_t iord_bits(const track_t *t)
{
    return (uint16_t)t->p[P_IORD];
}
static uint32_t iord_perm_of(uint16_t raw)
{
    uint32_t n = raw & IORD_PERM;
    return n > 719u ? 0u : n;
}
static int ins_is_send(const track_t *t, uint32_t st)
{
    return st < INS_N && (iord_bits(t) & (uint16_t)(1u << (10u + st))) != 0;
}
static void ins_send_set(track_t *t, uint32_t st, int on)
{
    uint16_t raw, bit;
    if (st >= INS_N)
        return;
    raw = iord_bits(t);
    bit = (uint16_t)(1u << (10u + st));
    raw = on ? (uint16_t)(raw | bit) : (uint16_t)(raw & (uint16_t)~bit);
    if (raw == iord_bits(t)) return;
    motion_fx_route(t, st, 0);
    t->p[P_IORD] = (int16_t)raw;
    motion_fx_route(t, st, 1);
}
static void iord_set_perm(track_t *t, uint32_t n)
{
    uint16_t raw = iord_bits(t);
    if (n > 719u)
        n = 719u;
    t->p[P_IORD] = (int16_t)(uint16_t)((raw & (uint16_t)~IORD_PERM) | (uint16_t)n);
}
/* insert chain order: the low 10 bits of P_IORD, a factorial (Lehmer) number 0..719.
 * ins_fact(k) is k!; callers use ins_fact(INS_N-1-i) so the first slot is weighted by 5!. */
static uint32_t ins_fact(uint32_t n)
{
    static const uint16_t F[6] = {1, 1, 2, 6, 24, 120};   /* 0! .. 5! */
    return n < 6u ? F[n] : 1u;
}
static void ins_order_get(const track_t *t, uint8_t ord[INS_N])
{
    uint32_t n = iord_perm_of(iord_bits(t)), i, j;
    uint8_t av[INS_N] = {0, 1, 2, 3, 4, 5};
    for (i = 0; i < INS_N; i++) {
        uint32_t f = ins_fact(INS_N - 1u - i), idx = n / f;
        n %= f;
        if (idx >= INS_N - i)
            idx = INS_N - 1u - i;
        ord[i] = av[idx];
        for (j = idx; j + 1u < INS_N - i; j++)
            av[j] = av[j + 1u];
    }
}
static void ins_order_set(track_t *t, const uint8_t ord[INS_N])
{
    uint32_t n = 0, i, j;
    uint8_t av[INS_N] = {0, 1, 2, 3, 4, 5};
    for (i = 0; i < INS_N; i++) {
        uint32_t f = ins_fact(INS_N - 1u - i), idx = 0;
        for (j = 0; j < INS_N - i; j++)
            if (av[j] == ord[i]) { idx = j; break; }
        n += idx * f;
        for (j = idx; j + 1u < INS_N - i; j++)
            av[j] = av[j + 1u];
    }
    iord_set_perm(t, n);
}
/* swap chain slots at highlight h with h+dir (dir ±1); REORDER KNOB 2 */
static void ins_order_move(track_t *t, uint32_t h, int32_t dir)
{
    uint8_t ord[INS_N];
    uint32_t n = h + (uint32_t)dir;
    if (h >= INS_N || n >= INS_N)
        return;
    ins_order_get(t, ord);
    { uint8_t tmp = ord[h]; ord[h] = ord[n]; ord[n] = tmp; }
    ins_order_set(t, ord);
}
/* G_DLYOWN: 0 = SEND for every track; 1..4 = that track has CHAIN (others USED).
 * G_REVOWN: 0 = SEND for every track; 1..4 = that track has CHAIN (others still SEND into tank 1).
 * G_SLOWN:  per-track SEND/CHAIN mask (core.h sl_trk_*); bus_own(2) is legacy-only. */
static int fx_master_on(uint32_t st);
static void ins_master_reset(uint32_t st);
static void fx_master_reset_stage(uint32_t st);
static int32_t bus_own(uint32_t which)   /* 0 delay, 1 reverb, 2 slicer(legacy); -1 SEND, else track index */
{
    if (fx_master_on(which == 0u ? INS_DLY : which == 1u ? INS_REV : INS_SLCR))
        return -1;
    int32_t v = song.g[which == 2u ? G_SLOWN : which ? G_REVOWN : G_DLYOWN];
    if (which == 2u) {                               /* after sanitize: mask, not an owner index */
        if (v >= 1 && v <= (int32_t)NTRK)
            return v - 1;
        return -1;
    }
    return v >= 1 && v <= (int32_t)NTRK ? v - 1 : -1;
}
static void bus_own_set(uint32_t which, int32_t tr)   /* tr -1 = SEND; else claim for track tr */
{
    uint32_t k, st = which == 2u ? INS_SLCR : INS_REV;
    if (which)
        for (k = 0; k < NTRK; k++) motion_fx_route(&trk[k], st, 0);
    if (which == 2u) {                               /* SLICER: per-track toggle lives in ui_input */
        if (tr < 0)
            song.g[G_SLOWN] = (int16_t)((1u << NTRK) - 1u);
        else if (tr < (int32_t)NTRK)
            song.g[G_SLOWN] = (int16_t)(((1u << NTRK) - 1u) ^ (1u << (uint32_t)tr));
        for (k = 0; k < NTRK; k++) motion_fx_route(&trk[k], st, 1);
        return;
    }
    song.g[which ? G_REVOWN : G_DLYOWN] =
        tr < 0 || tr >= (int32_t)NTRK ? 0 : (int16_t)(tr + 1);
    if (which)
        for (k = 0; k < NTRK; k++) motion_fx_route(&trk[k], st, 1);
}
static void bus_own_sanitize(void)
{
    if (song.g[G_DLYOWN] < 0 || song.g[G_DLYOWN] > (int16_t)NTRK)
        song.g[G_DLYOWN] = 0;
    if (song.g[G_REVOWN] < 0 || song.g[G_REVOWN] > (int16_t)NTRK)
        song.g[G_REVOWN] = 0;
    sl_own_sanitize();
}
/* P_CHOR packs EFFECTS DLY/REV among the 8 non-SLCR slots (bit6 marks the layout; low 3 = DLY,
 * next 3 = REV). SLCR's absolute slot is track.fx_sl_pos (0..8; default 8; FUN14 project wire).
 * Older CHO send values (0..63) load as DLY at 6, REV at 7, SLCR at 8. */
#define FX_POS_MARK 64
static void fx_pos_set(track_t *t, uint32_t dp, uint32_t rp, uint32_t sp)
{
    uint32_t d8, r8;
    if (sp >= FX_LIST_N)
        sp = 8u;
    if (dp >= FX_LIST_N)
        dp = 6u;
    if (rp >= FX_LIST_N)
        rp = 7u;
    if (dp == sp)
        dp = sp > 0u ? sp - 1u : sp + 1u;
    if (rp == sp || rp == dp)
        rp = (sp + 1u) % FX_LIST_N == dp ? (sp + 2u) % FX_LIST_N : (sp + 1u) % FX_LIST_N;
    d8 = dp < sp ? dp : dp - 1u;
    r8 = rp < sp ? rp : rp - 1u;
    if (d8 > 7u)
        d8 = 7u;
    if (r8 > 7u)
        r8 = 7u;
    if (r8 == d8)
        r8 = d8 + 1u < 8u ? d8 + 1u : 0u;
    t->p[P_CHOR] = (int16_t)(FX_POS_MARK + (int32_t)d8 + (int32_t)(r8 << 3));
    t->fx_sl_pos = (uint8_t)sp;
}
/* EFFECTS list: one per-track order of the ten stages (six inserts + DLY REV SLCR TAPE). FUN17 saves
 * it; older projects rebuild it from P_IORD / P_CHOR / fx_sl_pos (fx_order_default). */
static int fx_order_ok(const uint8_t ord[FX_LIST_N])
{
    uint32_t i, seen = 0;
    for (i = 0; i < FX_LIST_N; i++) {
        if (ord[i] >= FX_LIST_N || (seen & (1u << ord[i])))
            return 0;
        seen |= 1u << ord[i];
    }
    return 1;
}
void fx_order_default(uint16_t iord, int16_t fchor, uint8_t slpos, uint8_t ord[FX_LIST_N])
{
    uint8_t ins[INS_N], used[FX_LIST_N], av[INS_N] = {0, 1, 2, 3, 4, 5};
    uint32_t i, j, n = iord & 1023u, d8, r8, sp, dp, rp;
    if (n > 719u)
        n = 0;
    for (i = 0; i < INS_N; i++) {                      /* P_IORD: the six-insert Lehmer order */
        uint32_t f = ins_fact(INS_N - 1u - i), idx = n / f;
        n %= f;
        if (idx >= INS_N - i)
            idx = INS_N - 1u - i;
        ins[i] = av[idx];
        for (j = idx; j + 1u < INS_N - i; j++)
            av[j] = av[j + 1u];
    }
    sp = slpos < FX_LIST_N - 1u ? slpos : 8u;
    if (fchor < FX_POS_MARK) {
        d8 = 6; r8 = 7; sp = 8;
    } else {
        int32_t v = fchor - FX_POS_MARK;
        d8 = (uint32_t)v & 7u;
        r8 = ((uint32_t)v >> 3) & 7u;
        if (r8 == d8)
            r8 = d8 + 1u < 8u ? d8 + 1u : 0u;
    }
    dp = d8 < sp ? d8 : d8 + 1u;
    rp = r8 < sp ? r8 : r8 + 1u;
    for (i = 0; i < FX_LIST_N; i++)
        used[i] = 0;
    ord[dp] = INS_DLY; used[dp] = 1;
    ord[rp] = INS_REV; used[rp] = 1;
    ord[sp] = INS_SLCR; used[sp] = 1;
    ord[FX_LIST_N - 1u] = INS_TAPE; used[FX_LIST_N - 1u] = 1;
    j = 0;
    for (i = 0; i < FX_LIST_N; i++) {
        if (used[i])
            continue;
        ord[i] = ins[j++];
    }
}
static struct { uint16_t iord; int16_t chor; uint8_t slpos; } fx_order_legacy[NTRK]
    __attribute__((section(".pool")));
/* Accept a restored ten-stage order without rewriting its saved legacy parameters. */
static void fx_order_accept(const track_t *t)
{
    uint32_t tr = (uint32_t)(t - trk);
    fx_order_legacy[tr].iord = (uint16_t)iord_perm_of(iord_bits(t));
    fx_order_legacy[tr].chor = t->p[P_CHOR];
    fx_order_legacy[tr].slpos = t->fx_sl_pos;
}
/* Reconcile legacy parameter edits while keeping TAPE at its ten-stage list position. */
static void fx_list_get(const track_t *t, uint8_t ord[FX_LIST_N])
{
    uint32_t tr = (uint32_t)(t - trk), i, tp = FX_LIST_N - 1u;
    uint16_t iord = (uint16_t)iord_perm_of(iord_bits(t));
    uint8_t *o = fx_order_tbl[tr];
    int valid = fx_order_ok(o);
    if (!valid || fx_order_legacy[tr].iord != iord || fx_order_legacy[tr].chor != t->p[P_CHOR] ||
        fx_order_legacy[tr].slpos != t->fx_sl_pos) {
        if (valid)
            for (i = 0; i < FX_LIST_N; i++)
                if (o[i] == INS_TAPE) tp = i;
        fx_order_default(iord, t->p[P_CHOR], t->fx_sl_pos, o);
        for (i = FX_LIST_N - 1u; i > tp; i--)
            o[i] = o[i - 1u];
        o[tp] = INS_TAPE;
        fx_order_accept(t);
    }
    for (i = 0; i < FX_LIST_N; i++)
        ord[i] = o[i];
}
static void fx_list_set(track_t *t, const uint8_t ord[FX_LIST_N])
{
    uint8_t ins[INS_N], *o = fx_order_tbl[t - trk];
    uint32_t i, j = 0, pos = 0, dp = 6, rp = 7, sp = 8;
    if (!fx_order_ok(ord)) {
        fx_order_default((uint16_t)t->p[P_IORD], t->p[P_CHOR], t->fx_sl_pos, o);
        return;
    }
    for (i = 0; i < FX_LIST_N; i++) {
        uint8_t st = ord[i];
        o[i] = st;
        if (st == INS_TAPE)
            continue;
        if (st == INS_DLY)
            dp = pos;
        else if (st == INS_REV)
            rp = pos;
        else if (st == INS_SLCR)
            sp = pos;
        else
            ins[j++] = st;
        pos++;
    }
    fx_pos_set(t, dp, rp, sp);                    /* nine-stage legacy projection excludes TAPE */
    ins_order_set(t, ins);
}
/* swap list slots h and h+dir; 1 if swapped, 0 if out of range (ORDER keeps the highlight) */
static int fx_list_move(track_t *t, uint32_t h, int32_t dir)
{
    uint8_t ord[FX_LIST_N];
    uint32_t n = h + (uint32_t)dir;
    if (h >= FX_LIST_N || n >= FX_LIST_N)
        return 0;
    fx_list_get(t, ord);
    { uint8_t tmp = ord[h]; ord[h] = ord[n]; ord[n] = tmp; }
    fx_list_set(t, ord);
    return 1;
}
/* MASTER ownership (core.h fx_master_tr): one track per stage; that track's order runs the master chain. */
static int fx_master_on(uint32_t st) { return st < FX_LIST_N && fx_master_tr[st] != 0u; }
/* Around a MASTER change (capture 0 before, 1 after): SLICER's PAT / RATE move between the shared bus and every
 * track's own knobs, so the locks holding them let go first, as in bus_own_set. No other stage's knobs move. */
static void fx_master_route(uint32_t st, int capture)
{
    uint32_t k;
    if (st == INS_SLCR)
        for (k = 0; k < NTRK; k++) motion_fx_route(&trk[k], st, capture);
}
static void fx_master_set(uint32_t st, uint32_t tr)
{
    if (st >= FX_LIST_N || tr >= NTRK)
        return;
    fx_master_route(st, 0);
    fx_master_tr[st] = (uint8_t)(tr + 1u);
    fx_master_route(st, 1);
    fx_master_order_tr = (uint8_t)tr;
    fx_master_gen++;
    fx_master_reset_stage(st);
}
static void fx_master_clear(uint32_t st)
{
    if (st >= FX_LIST_N)
        return;
    fx_master_route(st, 0);
    fx_master_tr[st] = 0;
    fx_master_route(st, 1);
    fx_master_gen++;
    fx_master_reset_stage(st);
}
static void fx_master_sanitize(void)
{
    uint32_t st, tr;
    for (st = 0; st < FX_LIST_N; st++)
        if (fx_master_tr[st] > NTRK)
            fx_master_tr[st] = 0;
    if (fx_master_tr[INS_TAPE] && song.g[G_TAPEMODE] != TAPE_MASTER)
        fx_master_tr[INS_TAPE] = 0;
    if (song.g[G_TAPEMODE] == TAPE_MASTER && !fx_master_tr[INS_TAPE])
        fx_master_tr[INS_TAPE] = (uint8_t)((song.sel < NTRK ? song.sel : 0u) + 1u);
    fx_master_order_tr = 0;
    for (tr = 0; tr < NTRK; tr++)
        for (st = 0; st < FX_LIST_N; st++)
            if (fx_master_tr[st] == tr + 1u) {
                fx_master_order_tr = (uint8_t)tr;
                fx_master_gen++;
                return;
            }
    fx_master_gen++;
}
static int32_t ins_mix_of(const track_t *t, uint32_t st)
{
    static const uint8_t MIX[INS_N] = {P_IDMIX, P_IFMIX, P_ICMIX, P_IPMIX, P_ILMIX, P_IHMIX};
    if (st == INS_DLY)
        return t->p[P_DLY];
    if (st == INS_REV)
        return t->p[P_REV];
    if (st == INS_SLCR)
        return t->p[P_SLDEPTH];
    if (st == INS_TAPE)
        return song.g[G_TMIX];                        /* one global amount, all routes and tracks */
    return st < INS_N ? t->p[MIX[st]] : 0;
}
/* mode string for EFFECTS: SEND, CHAIN, or USED (delay owned elsewhere; slicer never USED after sanitize).
 * REV non-owners stay SEND (second tank) while another track has CHAIN. */
static const char *fx_list_mode(const track_t *t, uint32_t st)
{
    int32_t own, tr = (int32_t)(t - trk);
    if (fx_master_on(st)) {
        int owner = fx_master_owned(st, (uint32_t)tr);
        if (st >= INS_N)
            return owner ? "MASTER" : "USED";       /* shared buses are exclusive while MASTER is on */
        if (owner)
            return "MASTER";                        /* inserts also keep their per-track route */
    }
    if (st < INS_N)
        return ins_is_send(t, st) ? "SEND" : "CHAIN";
    if (st == INS_TAPE) {
        int32_t m = song.g[G_TAPEMODE];
        if (m == TAPE_SEND)
            return "SEND";
        if (m == TAPE_MASTER)
            return !fx_master_on(INS_TAPE) || fx_master_owned(INS_TAPE, (uint32_t)tr) ? "MASTER" : "USED";
        return TAPE_OWNER_OF(m) == (int32_t)(t - trk) ? "CHAIN" : "USED";
    }
    if (st == INS_SLCR) {
        if (sl_trk_used(t))
            return "USED";
        return sl_trk_send(t) ? "SEND" : "CHAIN";
    }
    own = bus_own(st == INS_REV ? 1u : 0u);
    if (own < 0)
        return "SEND";
    if (own == tr)
        return "CHAIN";
    return st == INS_REV ? "SEND" : "USED";
}
/* out of line (one flash copy): mix_part calls it several times a block, and a copy inlined into each call sat in
 * .hot_text */
static __attribute__((noinline)) int ins_any(const track_t *t)
{
    uint32_t s;
    for (s = 0; s < INS_N; s++)
        if (ins_mix_of(t, s))
            return 1;
    /* TAPE in CHAIN: with TEMPO OFF its SPEED is source-clock, so this list stage is only the WOW/DROP
     * head; with TEMPO ON it is the pitch head too (the dry keeps time). */
    if (song.g[G_TAPEMODE] == TAPE_CH1 + (int16_t)(t - trk) && tape_head_on())
        return 1;
    return 0;
}

/* master: peak limiter in front of the soft clipper. Fast attack (~0.1 ms),
 * ~150 ms release, threshold where tanh is still nearly linear, so chords
 * get quieter instead of crushed. */
#define LIM_T 18000
static int32_t lim_env = LIM_T;
/* (JIANT) CLIP drive coeffs (clip_block after mix buffers); DUCK state (duck_block) */
static int32_t clip_g, clip_mk;
static int32_t duck_env, duck_g0 = 32767, duck_g1 = 32767;
static uint8_t duck_att, duck_hold;
/* MENU > USB LEVEL FIXED (for #42: record over USB with the speaker turned down): the mix goes to master_out at the
 * full MASTER level, USB audio takes that (audio.c uac_tap), and only then does MASTER scale what the DAC gets
 * (usb_fixed_dac). MASTER (0, the default): MASTER before master_out, as always (USB follows the knob) */
static volatile uint8_t fx_usb_fixed;
#define MASTER_FULL 4096                /* main.c: the MASTER knob's top, Q12 */
/* the MASTER pot (ADC 0..1023, smoothed in main.c) to its level, square law: 0 .. 4088 (Q12) */
static inline uint32_t master_of_pot(uint32_t k10) { return (k10 * k10) >> 8; }
static __attribute__((noinline)) void usb_fixed_dac(int32_t *out, uint32_t n)   /* audio ISR, after uac_tap */
{
    uint32_t i;
    int32_t m = (int32_t)song.master_q12;
    for (i = 0; i < 2u * n; i++)
        out[i] = (out[i] * m) >> 12;                /* (|out| <= 32767 after the soft clip: fits) */
}
static volatile uint8_t fx_lowcut;     /* settings: 1 LOWCUT 12 dB/oct ~110 Hz, 2 BASS+ (the small speaker):
                                        * 12 dB/oct ~220 Hz plus the harmonics of the bass (spk_bass) */
static int32_t lc_l1, lc_l2, lc_r1, lc_r2, dc_l, dc_r, dce_l, dce_r;

/* DC blocker (~2 Hz), always on: a leaky integrator of the input (Q6 state) subtracted from it.
 * The >> 12 step keeps its remainder (error feedback, 0..4095) and adds it to the next one, so no
 * part of the step is lost: the state follows the input exactly, down to 0 after the sound stops.
 * (A rounded step of (x - dc) / 4096 would stop moving at |x - dc| < 2048 and leave an offset of up
 * to +-31 at the output after silence.) */
static inline int32_t dc_block(int32_t x, int32_t *dc, int32_t *err)
{
    int32_t e = x * 64 - *dc + *err, d = e >> 12;
    *err = e - d * 4096;
    *dc += d;
    return x - ((*dc + 32) >> 6);
}

static int32_t lce[4];
static inline int32_t lowcut1(int32_t x, int32_t *lc, int32_t *err, uint32_t sh)   /* x minus its one-pole low-pass */
{
    int32_t e = x - *lc + *err, d = e >> sh;
    *err = e - d * (int32_t)(1u << sh);
    *lc += d;
    return x - *lc;
}

/* BASS+: what the speaker cannot play, heard through its harmonics. The bass below ~150 Hz is clipped at its
 * own envelope (a level-following trapezoid: odd harmonics), then band-passed ~220 Hz..1 kHz and added.
 * The low-pass has 4 poles (#42: with 2, the trapezoid rebuilt the 300 .. 600 Hz of the mix itself, late,
 * and cancelled up to 6 dB of it; now under 0.5 dB) */
static int32_t sb_lp1, sb_lp2, sb_lp3, sb_lp4, sb_env, sb_h1, sb_h2, sb_hl;
static inline int32_t spk_bass(int32_t m)
{
    int32_t a, t, u;
    sb_lp1 += ((m - sb_lp1) * 692) >> 15;
    sb_lp2 += ((sb_lp1 - sb_lp2) * 692) >> 15;
    sb_lp3 += ((sb_lp2 - sb_lp3) * 692) >> 15;
    sb_lp4 += ((sb_lp3 - sb_lp4) * 692) >> 15;
    a = sb_lp4 < 0 ? -sb_lp4 : sb_lp4;
    if (a > sb_env)
        sb_env += (a - sb_env) >> 2;
    else if (sb_env > 0)
        sb_env -= (sb_env >> 11) + 1;
    t = clamp(sb_lp4 * 8, -sb_env, sb_env);
    sb_h1 += (t - sb_h1) >> 5;
    u = t - sb_h1;
    sb_h2 += (u - sb_h2) >> 5;
    u -= sb_h2;
    sb_hl += (u - sb_hl) >> 3;
    return sb_hl + (sb_hl >> 1);      /* x1.5 (#180: x3 peaked at 1.5 .. 3.5 x a full-scale kick, the limiter */
}                                     /* pulled the mix down up to 16 dB on each hit and the buzz took over) */

static inline void master_out(int32_t *l, int32_t *r)
{
    int32_t al, ar, a;
    *l = dc_block(*l, &dc_l, &dce_l);
    *r = dc_block(*r, &dc_r, &dce_r);
    if (fx_lowcut) {                  /* two one-pole high-passes, error feedback as dc_block (the */
        uint32_t sh = fx_lowcut == 2u ? 5u : 6u;    /* rounded step stopped at |x - lc| < 32: an offset) */
        int32_t b = fx_lowcut == 2u ? spk_bass((*l + *r) >> 1) : 0;
        *l = lowcut1(*l, &lc_l1, &lce[0], sh);
        *l = lowcut1(*l, &lc_l2, &lce[1], sh) + b;
        *r = lowcut1(*r, &lc_r1, &lce[2], sh);
        *r = lowcut1(*r, &lc_r2, &lce[3], sh) + b;
    }
    al = *l < 0 ? -*l : *l;
    ar = *r < 0 ? -*r : *r;
    a = al > ar ? al : ar;
    if (a > lim_env)
        lim_env += (a - lim_env) >> 2;
    else if (lim_env > LIM_T)
        lim_env -= ((lim_env - LIM_T) >> 12) + 1;
    if (lim_env > LIM_T) {
        int32_t g = (int32_t)(((uint32_t)LIM_T << 15) / (uint32_t)lim_env);   /* < 32768 */
        *l = ((*l >> 4) * g) >> 11;                      /* >> 4 first: |l| may be far above Q15 */
        *r = ((*r >> 4) * g) >> 11;
    }
    *l = softclip(*l);
    *r = softclip(*r);
}

/* length of one division (N_DIV order) in samples at the song tempo */
static const uint8_t DIV_DEN[6] = {1, 2, 4, 8, 3, 6};    /* original IDs stay fixed; slow rates append */
static uint32_t midi_beat_samples;                    /* zero until an external clock has a measured tempo */
static uint32_t beat_samples(void)
{
    uint32_t bpm = song.g[G_BPM] >= 40 ? (uint32_t)song.g[G_BPM] : 120u;   /* (BPM 0 for a moment, #282: no divide by 0) */
    uint32_t b = song.g[G_CLOCK] && midi_beat_samples ? midi_beat_samples : (uint32_t)FS * 60u / bpm;
    if (song.g[G_TAPEMODE] == TAPE_MASTER && song.g[G_TMIX] && !tape_keep_time() && tp.eff_recip)
        b = (uint32_t)(((uint64_t)b * tp.eff_recip) >> 16);
    return b;
}
static uint32_t div_samples(uint32_t div)
{
    uint32_t quarter = beat_samples();
    return div < 6u ? quarter / DIV_DEN[div] : div < 10u ? quarter << (div - 5u) : quarter / DIV_DEN[div % 6u];
}

#include "perform.c"                                 /* the FX hold layer's effects (the master) */
#include "pfx.c"                                     /* .. its punch-in MIDI effects (on the notes) */
#include "click.c"                                   /* the metronome's click (after the master: audio.c) */

/* the delay's TIME (params.c N_DTIME): N_DIV's ten (div_samples), then 1.5.1's dotted 1/8D 1/16D 1/4D (10, 11, 12: 3/4,
 * 3/8, 3/2 of a quarter); at most DLY_LEN - 1 samples (1.486 s): 1/4D clamps at 60 BPM and below (1/2 below 81).
 * G_DTIME stays that enum (0..12, the descriptor) in RATE mode. TIME mode stores a free millisecond at
 * DTIME_FREE + ms (1 .. DTIME_MS_MAX), in the same global: 13..63 stay free so another division can still be
 * appended. A project load keeps a free-ms value (dtime_load); the descriptor's max stays 12. */
#define DTIME_FREE 64
#define DTIME_MS_MAX ((DLY_LEN - 1u) * 1000u / (uint32_t)FS)   /* 1486 ms: the line, one millisecond at a time */
static const uint8_t DIV_DOT[3] = {2, 3, 1};           /* 3 quarters >> this */
static int dtime_free(void) { return song.g[G_DTIME] >= DTIME_FREE; }
static uint32_t dtime_ms(void)
{
    int32_t m = (int32_t)song.g[G_DTIME] - DTIME_FREE;
    if (m < 1)
        m = 1;
    if (m > (int32_t)DTIME_MS_MAX)
        m = (int32_t)DTIME_MS_MAX;
    return (uint32_t)m;
}
static void dtime_set_ms(uint32_t ms)
{
    if (ms < 1u)
        ms = 1u;
    if (ms > DTIME_MS_MAX)
        ms = DTIME_MS_MAX;
    song.g[G_DTIME] = (int16_t)(DTIME_FREE + (int32_t)ms);
}
/* free milliseconds as a fractional delay (Q8 samples). One millisecond is 44.1 samples: the fraction is the
 * time, not a rounded step. noinline: dly_process_late is AUDIO_RAM and reaches it via AUDIO_FAR (divides stay
 * out of its flatten) */
static __attribute__((noinline)) uint32_t dtime_q8(void)
{
    uint32_t num = dtime_ms() * (uint32_t)FS;
    uint32_t q = (num / 1000u << 8) + (num % 1000u) * 256u / 1000u;
    if (q < 16u << 8)
        q = 16u << 8;
    if (q > (DLY_LEN - 1u) << 8)
        q = (DLY_LEN - 1u) << 8;
    return q;
}
static int16_t dtime_load(int32_t v)               /* a saved free-ms time survives the descriptor's 0..12 */
{
    if (v >= DTIME_FREE && v <= DTIME_FREE + (int32_t)DTIME_MS_MAX)
        return (int16_t)v;
    return (int16_t)clamp(v, GP[G_DTIME].min, GP[G_DTIME].max);
}
/* noinline: stays in flash; dly_process_late (AUDIO_RAM) calls it via AUDIO_FAR (beat_samples / div_samples) */
static __attribute__((noinline)) uint32_t delay_samples(void)
{
    uint32_t d, s;
    if (dtime_free())
        return (dtime_q8() + 128u) >> 8;
    d = (uint32_t)song.g[G_DTIME];
    s = d - 10u < 3u ? (beat_samples() * 3u) >> DIV_DOT[d - 10u] : div_samples(d);
    return s < 16u ? 16u : s >= DLY_LEN ? DLY_LEN - 1u : s;
}

/* The stage owning a shared SEND setting; MIX always stays on its track. */
static uint32_t fx_target_stage(uint32_t id)
{
    if (id == MFX_TSPEED || id == MFX_TWOW) return INS_TAPE;
    if (id == P_DIST || id == P_ED_FX || id == P_IDMODE) return INS_DIST;
    if (id >= P_IFTYPE && id <= P_IFRES) return INS_FILTER;
    if (id >= P_ICBITS && id <= P_ICLPF) return INS_CRUSH;
    if (id >= P_IPRATE && id <= P_IPFBK) return INS_PHASR;
    if (id >= P_ILRATE && id <= P_ILDEP) return INS_FLANG;
    if (id >= P_IHRATE && id <= P_IHDEP) return INS_CHOR;
    if (id == P_SLPAT || id == P_SLRATE) return INS_SLCR;
    return FX_LIST_N;
}
/* Motion ids identify settings without adding track parameters to the frozen project layout. */
static int16_t *fx_target_ptr(const track_t *t, uint32_t id)
{
    uint32_t st;
    if (id == MFX_TSPEED)
        return &song.g[G_TSPEED];
    if (id == MFX_TWOW)
        return &song.g[G_TWOW];
    if (MFX_PARAM(id)) {
        static const uint8_t G[] = {G_DTIME, G_DFDBK, G_DCOLOR, G_RSIZE, G_RDAMP};
        static const uint8_t GD[] = {G_DGSIZE, G_DGDENS, G_DGSPRD};
        uint32_t g = G[id - MFX_TIME];
        if (id < MFX_SIZE && song.g[G_DGRAIN])
            g = GD[id - MFX_TIME];                  /* GRAIN: TIME / FDBK / COLOR are SIZE / DENS / SPRD */
        else if (id >= MFX_SIZE && bus_own(1) == (int32_t)(t - trk))
            g = id == MFX_SIZE ? G_CRSIZE : G_CRDAMP;
        return &song.g[g];
    }
    if ((id == P_SLPAT || id == P_SLRATE) && sl_trk_send(t))
        return &fx_bus_trk.p[id];
    st = fx_target_stage(id);
    if (st < INS_N && ins_is_send(t, st))
        return &fx_bus_trk.p[id];
    return (int16_t *)&t->p[id];
}
/* the knob the matrix writes while a part renders: its copy of the shared ones (core.h bus_knobs), its own
 * p[] otherwise. The real shared knobs stay the UI's, motion's and the bus DSP's. */
static int16_t *mod_target_ptr(const track_t *t, uint32_t id)
{
    uint32_t st;
    if (id == MFX_TSPEED)
        return &bus_knobs[C1_PI(t)].g[5];
    if (id == MFX_TWOW)
        return &bus_knobs[C1_PI(t)].g[6];
    if (MFX_PARAM(id))
        return &bus_knobs[C1_PI(t)].g[id - MFX_TIME];
    if ((id == P_SLPAT || id == P_SLRATE) && sl_trk_send(t))
        return &bus_knobs[C1_PI(t)].p[id];
    st = fx_target_stage(id);
    if (st < INS_N && ins_is_send(t, st))
        return &bus_knobs[C1_PI(t)].p[id];
    return (int16_t *)&t->p[id];
}
/* mod_begin: the SEND insert / slicer knobs of a part's copy, as they are before its modulation (fx_bus_trk.p
 * is never written while the parts render: the matrix moves the copies) */
static void bus_knobs_fill(const track_t *t)
{
    memcpy(bus_knobs[C1_PI(t)].p, fx_bus_trk.p, sizeof bus_knobs[0].p);
}
/* The DLY / REV bus settings of a part's copy (core.h bus_knobs). Every part's, at the block's start before the
 * split (fx.c mix_block, after events_block: motion's values are in): the CHAIN owners put their copies into song.g
 * while they render (fx_bus_stage), so nothing else may read the real ones then. */
static void bus_knobs_g(const track_t *t)
{
    bus_knobs_t *b = &bus_knobs[C1_PI(t)];
    uint32_t i;
    for (i = 0; i < 5u; i++)
        b->g[i] = *fx_target_ptr(t, MFX_TIME + i);
    b->g[5] = *fx_target_ptr(t, MFX_TSPEED);
    b->g[6] = *fx_target_ptr(t, MFX_TWOW);
}
/* RATE's selected division is the starting point for continuous TIME modulation and locks. */
static int16_t fx_time_value(int16_t raw)
{
    uint32_t d = (uint32_t)raw, s;
    if (raw >= DTIME_FREE) return raw;
    s = d - 10u < 3u ? (beat_samples() * 3u) >> DIV_DOT[d - 10u] : div_samples(d);
    s = s < 16u ? 16u : s >= DLY_LEN ? DLY_LEN - 1u : s;
    return (int16_t)(DTIME_FREE + clamp((int32_t)((s * 1000u + FS / 2u) / FS),
                                      1, (int32_t)DTIME_MS_MAX));
}
static const param_desc_t *fx_target_desc(const track_t *t, uint32_t id)
{
    static const param_desc_t TIME = {"TIME", F_INT, DTIME_FREE + 1, DTIME_FREE + DTIME_MS_MAX,
                                    DTIME_FREE + 250, 0, "ms"};
    if (id == MFX_TIME)
        return song.g[G_DGRAIN] ? &GP[G_DGSIZE] : &TIME;   /* (GRAIN: SIZE, a percent) */
    if (id == MFX_TSPEED)
        return &GP[G_TSPEED];
    if (id == MFX_TWOW)
        return &GP[G_TWOW];
    if (MFX_PARAM(id)) {
        static const uint8_t G[] = {G_DTIME, G_DFDBK, G_DCOLOR, G_RSIZE, G_RDAMP};
        static const uint8_t GD[] = {G_DGSIZE, G_DGDENS, G_DGSPRD};
        return &GP[id < MFX_SIZE && song.g[G_DGRAIN] ? GD[id - MFX_TIME] : G[id - MFX_TIME]];
    }
    return id >= P_E0 ? &ENGINES[t->engine]->edit[id - P_E0] : &TP[id];
}
/* These settings are consumed by the SEND DSP after all track renders. */
static int fx_target_send(const track_t *t, uint32_t id)
{
    if (id == MFX_TSPEED || id == MFX_TWOW)
        return 0;
    if (id >= MFX_TIME && id <= MFX_COLOR)
        return bus_own(0) < 0;
    if (id == MFX_SIZE || id == MFX_DAMP)
        return bus_own(1) != (int32_t)(t - trk);
    return (id == P_SLPAT || id == P_SLRATE) && sl_trk_send(t);
}
/* Free-ms read position (Q8 samples): the FM-1-style tape roll — the read position walks toward the target
 * with one pole per sample,
 *
 *     pos += (target - pos) * 1.4391e-4       (tau 6949 samples, 157 ms at 44.1k)
 *
 * and nothing else: no cap on the step, no direction, no jump detection. The bend is therefore how fast the
 * knob turns, not how far it moves: a sustained turn rides at the turn's own sample speed (455 -> 25 ms in
 * half a second moves the target 0.86 samples a sample and the read settles at 0.82, about +11 semitones),
 * an instant jump sweeps through its own chirp and lands, and a poke barely bends. The FM-1's tail is an
 * asymptotic float; in Q8 the pole stalls 27 samples short of the target and from there a Q8 a sample creeps
 * the rest in (0.15 s: the same few cents that tail spends there). The first block after leaving RATE snaps
 * onto the loaded time. */
#define DLY_K_NUM 151u                                 /* the pole per sample: 151 / 2^20 = 1.4400e-4 */
/* FDBK FBLP: a loop a hair above unity, so it sings instead of freezing. A one-pole DC estimate removes
 * the offset the low-pass alone would hold; the clamp at DLY_LIM_CEIL is the limiter. INF above it is
 * the plain unity hold. */
#define DLY_LIM_CEIL 26000                             /* the limiter's ceiling, Q15 peak (~ -2 dBFS) */
static uint32_t dly_q8;
static uint8_t dly_free;                               /* the tap has snapped (first block / mode / division) */
static uint8_t dly_rate;                               /* the read tap's mode: 0 the division, 1 free ms */
static int16_t dly_rate_div;                           /* the G_DTIME the RATE tap last snapped to */
/* A tempo / tape speed change must not bend the echo's feedback: hold the RATE tap until the target
 * settles, then fade out, move it and fade back in. A splice on the block edge was the crackle; a
 * pitch-bent tap in the loop was the phasy grain. */
#define DLY_SETTLE 4u                                  /* blocks the target must hold (about 3 ms) */
#define DLY_FADE 256u                                  /* the fade out and in, samples (5.8 ms each) */
#define DLY_GAIN_STEP (32768 / (int32_t)DLY_FADE)
static int32_t dly_gain = 32768;                       /* Q15, the fade's gain */
static uint8_t dly_fade_dir;                           /* 0 idle, 1 out to the snap, 2 back in */
static uint32_t dly_snap_tgt;                          /* the target the fade-out lands on */
static uint32_t dly_tgt_last;                          /* the last RATE target, for the settle count */
static uint8_t dly_hold;                               /* blocks the RATE target has held */
static uint32_t dly_gate_blocks;                       /* delay blocks skipped (tests/gate_test.c) */
#if FX_GATE
/* samples in a row with zero input and a zero head write; at DLY_LEN every slot of the line is zero */
static uint32_t dly_zrun;
#endif

/* Active tank's globals: tank 0 uses CHAIN params while someone owns CHAIN; else SEND. Tank 1 is always SEND.
 * rev_pg_*: noinline in flash; rev_hall (AUDIO_RAM) reaches them via AUDIO_FAR (bus_own stays out of its flatten) */
static int rev_use_chain_g(void) { return R == &rev_tank[0] && bus_own(1) >= 0; }
static __attribute__((noinline)) int32_t rev_pg_size(void) { return song.g[rev_use_chain_g() ? G_CRSIZE : G_RSIZE]; }
static __attribute__((noinline)) int32_t rev_pg_damp(void) { return song.g[rev_use_chain_g() ? G_CRDAMP : G_RDAMP]; }
/* clamp TYPE to a known model (out of range -> ROOM) */
static int32_t rev_rtype(void)
{
    int32_t rt = song.g[rev_use_chain_g() ? G_CRTYPE : G_RTYPE];
    return (uint32_t)rt <= 4u ? rt : 0;
}

/* ROOM (G_RTYPE 0): 4 damped combs + 2 allpasses (Freeverb-like, mono), added to out */
static AUDIO_RAM __attribute__((noinline)) void rev_room(const int32_t *rev_in, int32_t *out, uint32_t n)
{
    uint32_t i, k;
    int32_t size = 25000 + AUDIO_FAR(rev_pg_size)() * 50, damp = 32767 - AUDIO_FAR(rev_pg_damp)() * 200;
    for (i = 0; i < n; i++) {
        int32_t a = 0;
        int16_t *c = rev_comb;
        int32_t in = mulq15(rev_in[i], 2580);           /* 1/8 at -4 dB: level as before the allpass fix */
        for (k = 0; k < 4u; k++) {
            int32_t o = c[R->comb_i[k]];
            R->comb_lp[k] = o + mulq15(R->comb_lp[k] - o, 32767 - damp);
            c[R->comb_i[k]] = (int16_t)clamp(in + mulq15(R->comb_lp[k], size), -32768, 32767);
            if (++R->comb_i[k] >= REV_COMB[k])
                R->comb_i[k] = 0;
            a += o;
            c += REV_COMB[k];
        }
        c = rev_ap;
        for (k = 0; k < 2u; k++) {
            int32_t o = c[R->ap_i[k]];
            int32_t v = a + (o >> 1);
            c[R->ap_i[k]] = (int16_t)clamp(v, -32768, 32767);
            a = o - a;                                  /* Freeverb: out = buf - in (o - v is a notch comb) */
            if (++R->ap_i[k] >= REV_AP[k])
                R->ap_i[k] = 0;
            c += REV_AP[k];
        }
        out[i] += a;
    }
}

/* SPRING (see the top), added to out */
static __attribute__((noinline)) void rev_spring(const int32_t *rev_in, int32_t *out, uint32_t n)
{
    uint32_t i, k, s = (uint32_t)rev_pg_size();
    int32_t g = 19661 + (int32_t)s * 85;                /* the loop's gain: 0.6 .. 0.93 */
    int32_t kl = 26000 - AUDIO_FAR(rev_pg_damp)() * 160;           /* its low-pass: ~9 kHz .. ~1.3 kHz */
    int32_t len = (int32_t)(1323u + ((s * 1323u) >> 7)) << 8, L, L2, L3, f, w;
    int16_t *ln = rev_comb;
    int32_t *ap = R->u.sp;
    if (!R->sp_size)
        R->sp_size = len;
    R->sp_size += clamp(len - R->sp_size, -256, 256);   /* SIZE glides (a sample a block at most) */
    L = R->sp_size >> 8;
    R->sp_ph += 2u * LFO_INC[24];                       /* the wobble: a slow sine, 1.5 samples deep */
    w = (R->sp_size >> 1) + ((osc_sine(R->sp_ph) * 3) >> 8);   /* the far end, Q8 */
    L2 = w >> 8;
    f = w & 255;
    L3 = (L * 3) >> 2;
    for (i = 0; i < n; i++) {
        uint32_t wp = R->sp_w, j = (wp & 3u) * (SP_N + 1u);
        int32_t x = mulq15(rev_in[i], 2580), r = ln[(wp - (uint32_t)L) & SP_MASK], p, o;
        int32_t t0 = ln[(wp - (uint32_t)L2) & SP_MASK], t1 = ln[(wp - (uint32_t)L2 - 1u) & SP_MASK];
        R->sp_lp += mulq15(r - R->sp_lp, kl);
        o = R->sp_lp * g;
        x += (o + ((o >> 31) & 32767)) >> 15;           /* towards 0: a loop of floors would hold an offset */
        o = x - R->sp_hp + R->sp_he;                    /* the low cut, its step's remainder kept (as */
        R->sp_he = o & 63;                              /* dc_block): no dead band to hold an offset in the loop */
        R->sp_hp += o >> 6;
        x -= R->sp_hp;
        p = ap[j];                                      /* the chain: ap[j + k], stage k's output 4 samples ago */
        ap[j] = x;
        for (k = 1; k <= SP_N; k++) {                   /* (lossless: bounded by the loop's input, no clamp) */
            int32_t v = (x - ap[j + k]) * SP_A;         /* towards 0, as the loop's gain: floors would feed */
            o = ap[j + k];                              /* the loop a little offset and noise for ever */
            x = ((v + ((v >> 31) & 4095)) >> 12) + p;
            p = o;
            ap[j + k] = x;
        }
        ln[wp & SP_MASK] = (int16_t)clamp(x, -32768, 32767);
        R->sp_w = (uint16_t)(wp + 1u);
        out[i] += (t0 + (((t1 - t0) * f) >> 8)) * 4 + ln[(wp - (uint32_t)L3) & SP_MASK] * 2;
    }
}

/* HALL's helpers: m / 2^sh rounded towards zero (a product that feeds back must not floor: a loop of floors
 * holds an offset and a little noise for ever) */
static inline int32_t sh_tz(int32_t m, uint32_t sh) { return (m + ((m >> 31) & ((1 << sh) - 1))) >> sh; }
/* 2^-x, x Q16 (0 .. 16): Q15 (32768 at x = 0). 2^-x = 2^u / 2^(i + 1), u = 1 - frac(x); 2^u by a cubic (1e-4) */
static uint32_t exp2_neg(uint32_t x)
{
    uint32_t i = x >> 16, u = 32768u - ((x & 0xFFFFu) >> 1), p = 2579u;
    p = ((p * u) >> 15) + 7409u;
    p = ((p * u) >> 15) + 22780u;
    p = ((p * u) >> 15) + 32768u;
    return i < 15u ? p >> (i + 1u) : 0u;
}
/* the lines' gains for SIZE s: RT60 = 0.5 s * 2^(s / 30); a line of D samples (22.05 kHz) loses 60 dB in
 * RT60 * 22050 / D passes: g = 2^(-D * 3 log2(10) / (22050 * RT60)) = 2^(-D * 59.2 / 65536 * 2^(-s / 30)),
 * at most 0.99, over sqrt(7) (the matrix's rows have 7 entries of +-1: / sqrt(7) makes it orthogonal) */
static __attribute__((noinline)) void hall_gains(int32_t s)
{
    uint32_t q = exp2_neg((uint32_t)s * 65536u / 30u), k, g;
    for (k = 0; k < HL_NL; k++) {
        g = exp2_neg((HL_LEN[k] * 59u * q) >> 15);
        R->hl.g[k] = (int16_t)(((g > 32440u ? 32440u : g) * 6193u) >> 15);
    }
    R->hl.sz = (int16_t)(s + 1);
}

/* an allpass diffuser over x[0 .. n) from q (its next samples, no wrap): its state rounded towards zero */
static inline void hall_ap(int16_t *q, int32_t g, int32_t *x, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        int32_t y = q[i], v = x[i] + sh_tz(y * g, 14);
        q[i] = (int16_t)clamp(v, -32768, 32767);
        x[i] = y - ((v * g + 8192) >> 14);
    }
}
/* a line's end over y[0 .. n) from b (no wrap; b[n] is still the line's: its mirror at the end): between b[i]
 * and b[i + 1], f / 256 of the way (rounded to the nearest: it stays between the two), times its gain g (Q14).
 * The gain's product: rounded to the nearest while the line is loud (lo 0: the tail decays as it should; a
 * truncation would make it die early, the sooner the quieter), towards zero once it is quiet (lo 1: the last
 * steps of the tail, which then ends in exact silence) */
static inline void hall_end(const int16_t *b, int32_t f, int16_t *y, uint32_t n, int32_t g, int lo)
{
    uint32_t i;
    if (lo)
        for (i = 0; i < n; i++)
            y[i] = (int16_t)sh_tz((b[i] + (((b[i + 1u] - b[i]) * f + 128) >> 8)) * g, 14);
    else
        for (i = 0; i < n; i++)
            y[i] = (int16_t)(((b[i] + (((b[i + 1u] - b[i]) * f + 128) >> 8)) * g + 8192) >> 14);
}
/* a line's end over y[0 .. n) from b (no wrap), through the low-pass (kd, Q15; the state *lp and its step's
 * remainder *le), times its gain g (rounded as hall_end's) */
static inline void hall_end_lp(const int16_t *b, int16_t *y, uint32_t n, int32_t g, int lo, int32_t *lp, int32_t *le,
                               int32_t kd)
{
    uint32_t i;
    int32_t l = *lp, r = *le, e;
    if (lo)
        for (i = 0; i < n; i++) {
            e = (b[i] - l) * kd + r, r = e & 32767, l += e >> 15;
            y[i] = (int16_t)sh_tz(l * g, 14);
        }
    else
        for (i = 0; i < n; i++) {
            e = (b[i] - l) * kd + r, r = e & 32767, l += e >> 15;
            y[i] = (int16_t)((l * g + 8192) >> 14);
        }
    *lp = l;
    *le = r;
}
/* the block's HL_NC samples of a circular buffer of len from index d in at most two runs, no wrap inside them:
 * body with s (the run's start in the block) and k (its length); d moves on */
#define HL_RUNS(d, len, k, s, body)                                                         \
    for (s = 0; s < HL_NC; s += k) {                                                        \
        k = (len) - (d) < HL_NC - s ? (len) - (d) : HL_NC - s;                              \
        body;                                                                               \
        d = (d) + k >= (len) ? 0u : (d) + k;                                                \
    }

/* HALL (see the top): a block of the send (n = CTL samples: audio.c) -> the mid added to out, the side into
 * rev_side. At half the rate (HL_NC samples) in passes over the block, each with few states (every line is
 * longer than a block: what the lines give in this block was written before it): the send, every other
 * sample, low cut, diffusers (R->hl.bx); the lines' ends at their drifting taps, low-passed, scaled (R->hl.y); the
 * outputs and the matrix; back into the lines; the outputs back to 44.1 kHz. */
#define HL_LFO ((uint32_t)(0.37 * CTL / FS * 4294967296.0))   /* the drift: 0.37 Hz (even lines), 0.74 Hz (odd) */
static uint32_t hall_gate_blocks;       /* HALL blocks skipped (tests/gate_test.c) */
#if FX_GATE
#define HL_QRUN_TH 128u          /* blocks of zero input before a full state scan (longest line 743 + APs) */
/* per tank, in .bss (not .pool: 148 B headroom). quiet only after a scan finds all-zero sound state */
static struct { uint8_t quiet, qrun; } hall_gate[2];
/* input / state scans stay out of rev_hall so its target_budget instruction count is unchanged */
static AUDIO_RAM __attribute__((noinline)) int bus_in_all_zero(const int32_t *in, uint32_t n)
{
    uint32_t i;
    int32_t nz = 0;
    for (i = 0; i < n; i++)
        nz |= in[i];
    return nz == 0;
}
static AUDIO_RAM __attribute__((noinline)) int hall_state_all_zero(void)
{
    uint32_t i;
    for (i = 0; i < sizeof R->comb / sizeof R->comb[0]; i++)
        if (R->comb[i])
            return 0;
    for (i = 0; i < sizeof R->u.ap / sizeof R->u.ap[0]; i++)
        if (R->u.ap[i])
            return 0;
    for (i = 0; i < HL_NL; i++)
        if (R->hl.lp[i])
            return 0;
    /* le[] and he are the low-pass and low cut's rounding remainders: with their state and the lines zero a step
     * keeps them as is, so they may stay nonzero. Keeping them (not clearing them) makes a resume bit-identical.
     * y/bx/l/r/sd are per-block scratch (written before read every block); g/sz/ph/i/d are coeffs / cursors */
    return !(R->hl.x | R->hl.m | R->hl.s | R->hl.hp);
}
/* 1: this block is skipped. Quiet once a scan after HL_QRUN_TH blocks of zero input finds the state zero; while
 * quiet and the input is zero, only what a run would move and that matters later moves: the taps' drift (ph) and
 * the gains on a SIZE change. i[] / d[] stay: every read is relative to its line's index and every line is zero.
 * Out of line, so rev_hall's loops (target_budget) are as before */
static AUDIO_RAM __attribute__((noinline)) int hall_gate_skip(const int32_t *rev_in, uint32_t n)
{
    uint32_t ti = (uint32_t)(R - rev_tank);
    if (!bus_in_all_zero(rev_in, n)) {
        hall_gate[ti].quiet = 0;
        hall_gate[ti].qrun = 0;
        return 0;
    }
    if (!hall_gate[ti].quiet && ++hall_gate[ti].qrun >= HL_QRUN_TH) {
        if (hall_state_all_zero())
            hall_gate[ti].quiet = 1;
        else
            hall_gate[ti].qrun = 0;
    }
    if (!hall_gate[ti].quiet)
        return 0;
    if (R->hl.sz != AUDIO_FAR(rev_pg_size)() + 1)
        AUDIO_FAR(hall_gains)(AUDIO_FAR(rev_pg_size)());
    R->hl.ph += HL_LFO;
    R->hl.side = 0;
    hall_gate_blocks++;
    return 1;
}
static void hall_gate_reset(rev_tank_t *t)
{
    uint32_t i = (uint32_t)(t - rev_tank);
    hall_gate[i].quiet = 0;
    hall_gate[i].qrun = 0;
}
#endif
/* runs from RAM (.hot_text): every block on core 1, and from the flash its passes over the block miss the 32 KB
 * XIP cache; hall_gains stays in the flash (noinline, only when the size changes) */
static AUDIO_RAM __attribute__((noinline)) void rev_hall(const int32_t *rev_in, int32_t *out, uint32_t n)
{
    int16_t *b = rev_comb, *a = rev_ap;
    uint32_t i, k, s, m, d;
    int32_t kd = HL_KD(AUDIO_FAR(rev_pg_damp)());
    int32_t xp = R->hl.x, hp = R->hl.hp, he = R->hl.he, mp = R->hl.m, sp = R->hl.s;
    (void)n;
#if FX_GATE
    if (hall_gate_skip(rev_in, n))                   /* (the decision out of line: target_budget) */
        return;
#endif
    if (R->hl.sz != AUDIO_FAR(rev_pg_size)() + 1)
        AUDIO_FAR(hall_gains)(AUDIO_FAR(rev_pg_size)());
    for (i = 0; i < HL_NC; i++) {
        int32_t x = (xp + 2 * rev_in[2u * i] + rev_in[2u * i + 1u]) >> 2, v;   /* every other sample, 1 2 1 */
        xp = rev_in[2u * i + 1u];
        x = mulq15(clamp(x, -262143, 262143), 2580);    /* (ROOM's level) */
        v = x - hp + he;                                /* the low cut, its step's remainder kept */
        he = v & 31;
        hp += v >> 5;
        R->hl.bx[i] = x - hp;
    }
    R->hl.x = xp, R->hl.hp = hp, R->hl.he = he;
    for (k = 0; k < HL_NAP; k++) {                      /* the diffusers */
        d = R->hl.d[k];
        HL_RUNS(d, HL_AP[k], m, s, hall_ap(a + d, HL_APG[k], R->hl.bx + s, m));
        R->hl.d[k] = (uint16_t)d;
        a += HL_AP[k];
    }
    R->hl.ph += HL_LFO;
    for (k = 0; k < HL_NL; k++) {                       /* the lines' ends */
        int32_t g = R->hl.g[k], f = 0, lo;
        if ((HL_LPM >> k) & 1u)
            d = R->hl.i[k];                                /* (low-passed: the line's end) */
        else {                                          /* (drifting: HL_MOD + 2 +- HL_MOD samples short of it) */
            uint32_t r = (uint32_t)(((HL_MOD + 2) << 8) +
                                    ((osc_sine(R->hl.ph * (1u + (k & 1u)) + k * 0x2C000000u) * HL_MOD) >> 7));
            f = (int32_t)(r & 255u);
            d = R->hl.i[k] + (r >> 8);
            d = d >= HL_LEN[k] ? d - HL_LEN[k] : d;
        }
        s = d + HL_LEN[k] / 2u;                         /* quiet? (two samples half a line apart) */
        s = s >= HL_LEN[k] ? s - HL_LEN[k] : s;
        lo = (b[d] < 0 ? -b[d] : b[d]) + (b[s] < 0 ? -b[s] : b[s]) < HL_LOUD;
        if ((HL_LPM >> k) & 1u) {
            HL_RUNS(d, HL_LEN[k], m, s, hall_end_lp(b + d, R->hl.y[k] + s, m, g, lo, &R->hl.lp[k], &R->hl.le[k], kd));
        } else {
            HL_RUNS(d, HL_LEN[k], m, s, hall_end(b + d, f, R->hl.y[k] + s, m, g, lo));
        }
        b += HL_LEN[k] + 1u;
    }
    for (i = 0; i < HL_NC; i++) {
        int32_t y0 = R->hl.y[0][i], y1 = R->hl.y[1][i], y2 = R->hl.y[2][i], y3 = R->hl.y[3][i];
        int32_t y4 = R->hl.y[4][i], y5 = R->hl.y[5][i], y6 = R->hl.y[6][i], y7 = R->hl.y[7][i], x = R->hl.bx[i];
        int32_t t, p0, p1, p2, p3, p4, p5, p6;
        R->hl.l[i] = y0 + y3 + y4 - y7;                    /* the outputs */
        R->hl.r[i] = y1 + y2 + y5 + y6;
        /* the matrix: C = [0 1; -1 Q], Q (7 x 7) = chi(j - i), the quadratic character mod 7 (+1 at distances
         * 1 2 4, -1 at 3 5 6): row 1 + i of Q y = 2 (the three at +1) - (the sum of the 7) + y_1+i */
        t = y1 + y2 + y3 + y4 + y5 + y6 + y7;
        p0 = y2 + y3 + y5, p1 = y3 + y4 + y6, p2 = y4 + y5 + y7, p3 = y5 + y6 + y1;
        p4 = y6 + y7 + y2, p5 = y7 + y1 + y3, p6 = y1 + y2 + y4;
        y0 += t;
        R->hl.y[0][i] = (int16_t)clamp(t + x, -32768, 32767);   /* (+ the send: signs spread over the rows) */
        R->hl.y[1][i] = (int16_t)clamp(2 * p0 + y1 - y0 + x, -32768, 32767);
        R->hl.y[2][i] = (int16_t)clamp(2 * p1 + y2 - y0 + x, -32768, 32767);
        R->hl.y[3][i] = (int16_t)clamp(2 * p2 + y3 - y0 + x, -32768, 32767);
        R->hl.y[4][i] = (int16_t)clamp(2 * p3 + y4 - y0 + x, -32768, 32767);
        R->hl.y[5][i] = (int16_t)clamp(2 * p4 + y5 - y0 + x, -32768, 32767);
        R->hl.y[6][i] = (int16_t)clamp(2 * p5 + y6 - y0 + x, -32768, 32767);
        R->hl.y[7][i] = (int16_t)clamp(2 * p6 + y7 - y0 - x, -32768, 32767);
    }
    b = rev_comb;
    for (k = 0; k < HL_NL; k++) {                       /* back into the lines (and the mirror after a wrap) */
        d = R->hl.i[k];
        HL_RUNS(d, HL_LEN[k], m, s, for (i = 0; i < m; i++) b[d + i] = R->hl.y[k][s + i]; if (!d) b[HL_LEN[k]] = b[0]);
        R->hl.i[k] = (uint16_t)d;
        b += HL_LEN[k] + 1u;
    }
    for (i = 0; i < HL_NC; i++) {                       /* back to 44.1 kHz, between samples */
        int32_t mm = (R->hl.l[i] + R->hl.r[i]) * HL_OUT, ss = (R->hl.l[i] - R->hl.r[i]) * HL_OUT;
        out[2u * i] += (mp + mm) >> 1;
        out[2u * i + 1u] += mm;
        rev_side[2u * i] = (sp + ss) >> 1;
        rev_side[2u * i + 1u] = ss;
        mp = mm;
        sp = ss;
    }
    R->hl.m = mp, R->hl.s = sp;
    R->hl.side = 1;
}

/* SHIMR (G_RTYPE 3, JIANT): ROOM with its output an octave up fed back into it (two crossfaded grains reading
 * its own line twice as fast). SIZE / DAMP as ROOM; shimmer amount is fixed (no MOD global here). */
/* CLOUD (G_RTYPE 4, JIANT): granular wash into ROOM. SIZE decay; 127 is FREEZE (the line stops taking input and
 * its buffer is held; the last swarm keeps reading it with its windows fixed, so no new grains and no drone: a
 * frozen read position would hold one sample, i.e. DC, so the read keeps moving through the held line).
 * DAMP darkens. Grain density / pitch chance / width are fixed (no RATE / MOD / WIDE globals here). */
static __attribute__((noinline)) void rev_shimmer(const int32_t *rev_in, int32_t *out, uint32_t n)
{
    int32_t in[CTL], t[CTL];
    uint32_t i, j;
    for (i = 0; i < n; i++) {
        in[i] = rev_in[i] + mulq15(shim_fb[i], SH_AMT);
        t[i] = 0;
    }
    AUDIO_FAR(rev_room)(in, t, n);
    for (i = 0; i < n; i++) {
        int32_t x = 0;
        out[i] += t[i];
        shim_buf[R->sh_w & (SH_LEN - 1u)] = (int16_t)clamp(t[i] >> 1, -32768, 32767);
        for (j = 0; j < 2u; j++) {                      /* the delay falls a sample a sample: read at twice the speed */
            uint32_t ph = (R->sh_ph + j * (SH_LEN / 2u)) & (SH_LEN - 1u), d = SH_LEN - 1u - ph;
            int32_t w = (int32_t)(ph < SH_LEN / 2u ? ph : SH_LEN - 1u - ph);   /* the triangles: their sum flat */
            x += (shim_buf[(R->sh_w - d) & (SH_LEN - 1u)] * w) >> 9;
        }
        R->sh_ph++;
        R->sh_w++;
        shim_fb[i] = x;                                 /* (into the next block's input) */
    }
}

static uint32_t cl_rand(void) { R->cl_rng = R->cl_rng * 1664525u + 1013904223u; return R->cl_rng >> 8; }
/* CLOUD's line feedback and low-pass products pass int32's range: scale by 2^15 in 64 bits, towards zero. */
static inline int32_t mulq15_wide(int32_t a, int32_t b)
{
    int64_t p = (int64_t)a * b;
    return (int32_t)((p + ((p >> 63) & 32767)) >> 15);
}
static __attribute__((noinline)) void rev_cloud(const int32_t *rev_in, int32_t *out, uint32_t n)
{
    static const uint32_t PITCH[4] = {65536u, 131072u, 32768u, 98184u};   /* x1, octave up, down, fifth up (Q16) */
    uint32_t i, k, freeze = rev_pg_size() >= 127;
    int32_t dk = 32767 - AUDIO_FAR(rev_pg_damp)() * 220;
    int32_t sz = rev_pg_size(), fb = sz * 24, fg = sz * 110, g[CTL], t[CTL];
    for (i = 0; i < n; i++) {
        int32_t l = 0, r = 0, m;
        if (!freeze) {                    /* the line: the input and the tail, two samples into one */
            int32_t x = (rev_in[i] >> 1) + sh_tz(shim_fb[i] * fb, 15) + mulq15_wide(R->cl_lp, fg);
            if (x > -64 && x < 64)
                x = 0;                    /* flush the line's last few LSB: exact silence */
            if (R->cl_w & 1u)
                cloud_buf[(R->cl_w >> 1) & (CL_LEN - 1u)] = (int16_t)clamp((R->cl_half + x) >> 1, -32768, 32767);
            else
                R->cl_half = x;
            R->cl_w++;
            if (--R->cl_next <= 0) {     /* a grain is born, in the first one free */
                R->cl_next = CL_GAP / 2 + (int32_t)(cl_rand() % (uint32_t)CL_GAP);
                for (k = 0; k < CL_N && cl_g[k].len; k++) {}
                if (k < CL_N) {
                    uint32_t pk = cl_rand() % 100u < (uint32_t)CL_MOD * 3u / 4u ? 1u + cl_rand() % 3u : 0u;
                    cl_g[k].len = (uint16_t)(2000u + cl_rand() % 4200u);
                    cl_g[k].pos = ((R->cl_w >> 1) - 200u - cl_rand() % (CL_LEN - 6000u)) << 16;
                    cl_g[k].inc = (PITCH[pk] >> 1) + (cl_rand() % 129u) - 64u;
                    cl_g[k].age = 0;
                    cl_g[k].pl = 128;    /* centre (no WIDE) */
                    cl_g[k].pr = 128;
                }
            }
        }
        for (k = 0; k < CL_N; k++) {
            if (!cl_g[k].len) continue;
            {
                uint32_t p = cl_g[k].pos >> 16, f = (cl_g[k].pos >> 8) & 255u, a = cl_g[k].age, L = cl_g[k].len;
                int32_t x0 = cloud_buf[p & (CL_LEN - 1u)], x1 = cloud_buf[(p + 1u) & (CL_LEN - 1u)];
                int32_t x = x0 + (((x1 - x0) * (int32_t)f) >> 8), w = (int32_t)((a < L - a ? a : L - a) * 2u * 256u / L);
                x = (x * w) >> 8;
                l += (x * cl_g[k].pl) >> 7;
                r += (x * cl_g[k].pr) >> 7;
                cl_g[k].pos += cl_g[k].inc;      /* (FREEZE: the read keeps looping through the held line) */
                if (!freeze && ++cl_g[k].age >= cl_g[k].len)
                    cl_g[k].len = 0;
            }
        }
        m = (l + r) >> 1;
        R->cl_lp = m + mulq15_wide(R->cl_lp - m, 32767 - dk);
        g[i] = R->cl_lp * 2;
        t[i] = 0;
    }
    AUDIO_FAR(rev_room)(g, t, n);
    for (i = 0; i < n; i++) {
        int32_t de = t[i] - R->sp_he, ds = sh_tz(de, 10);
        R->sp_he += ds ? ds : (de > 0) - (de < 0);       /* (a dead band would hold a tiny offset) */
        int32_t th = t[i] - R->sp_he;                    /* the room return, high-passed: no DC in the loop */
        out[i] += th + (th >> 1) + (g[i] >> 2);
        shim_fb[i] = th;                                 /* the line's tail, DC-blocked (FREEZE too) */
    }
}

/* the model ty's block into out */
static void rev_run(uint32_t ty, const int32_t *rev_in, int32_t *out, uint32_t n)
{
    switch (ty) {
    case 1: rev_spring(rev_in, out, n); break;
    case 2: AUDIO_FAR(rev_hall)(rev_in, out, n); break;
    case 3: rev_shimmer(rev_in, out, n); break;
    case 4: rev_cloud(rev_in, out, n); break;
    default: AUDIO_FAR(rev_room)(rev_in, out, n); break;
    }
}

/* the active tank's buffers and states to silence (the model changed). Indices and
 * SPRING's glide (sp_w / sp_size / sp_ph) stay: ROOM <-> SPRING stays bit-identical. */
static void rev_clear(void)
{
    uint32_t i;
#if FX_GATE
    hall_gate_reset(R);                              /* never claim quiet for state this clear did not scan */
#endif
    for (i = 0; i < sizeof R->comb / 2u; i++)
        R->comb[i] = 0;
    for (i = 0; i < sizeof R->u.ap / 2u; i++)          /* (int16: 997 of them, an odd count the int32 view misses one of) */
        R->u.ap[i] = 0;
    for (i = 0; i < 4u; i++)
        R->comb_lp[i] = 0;
    for (i = 0; i < HL_NL; i++)
        R->hl.lp[i] = R->hl.le[i] = 0;
    R->sp_lp = R->sp_hp = R->sp_he = 0;
    R->hl.x = R->hl.m = R->hl.s = R->hl.hp = R->hl.he = 0;
    memset(&R->gran, 0, sizeof R->gran);
    for (i = 0; i < CTL; i++)
        shim_fb[i] = 0;
    for (i = 0; i < CL_N; i++)
        cl_g[i].len = 0;
    R->sh_w = R->sh_ph = 0;
    R->cl_w = R->cl_rng = 0;
    R->cl_next = R->cl_lp = R->cl_half = 0;
}
/* both tanks silent; R left on tank 0 */
static void rev_clear_all(void)
{
    rev_tank_t *save = R;
    R = &rev_tank[0];
    rev_clear();
    memset(&R->hl, 0, sizeof R->hl);
    R->comb_i[0] = R->comb_i[1] = R->comb_i[2] = R->comb_i[3] = 0;
    R->ap_i[0] = R->ap_i[1] = 0;
    R->sp_w = 0;
    R->sp_size = R->sp_ph = 0;
    R = &rev_tank[1];
    rev_clear();
    memset(&R->hl, 0, sizeof R->hl);
    R->comb_i[0] = R->comb_i[1] = R->comb_i[2] = R->comb_i[3] = 0;
    R->ap_i[0] = R->ap_i[1] = 0;
    R->sp_w = 0;
    R->sp_size = R->sp_ph = 0;
    R = save ? save : &rev_tank[0];
}

/* the dry mix and the sends, as each core adds its parts into them (mx[1] is the second core's; mix_block merges
 * the two: the sums are integers, so the order they add up in changes nothing: the output is bit for bit one
 * core's) and a part's own block (b) */
typedef struct { int32_t l[CTL], r[CTL], d[CTL], rv[CTL], b[CTL]; } mixsum_t;
static mixsum_t mx[2];
static uint16_t part_cost[NTRK];                       /* a part's render, measured: 24 MHz ticks on the target
                                                         * (mix_block times the parts once c1_t4_ok); 0 until then */
static uint16_t part_peak[NTRK];                       /* a part's dearest block lately (ticks, part_ticks; a 1/4096
                                                         * decay a block: ~3 s): what its notes cost as they start */
static uint16_t part_est[NTRK];                        /* the estimate formula (mix_part): the host's, and the target's
                                                         * fallback while core 1 cannot read TIMER4 */
static uint32_t c1_t4_ok;                              /* core 1's TIMER4 reads proved good (c1_probe_t4, main.c) */
static uint16_t part_w(uint32_t i) { return c1_t4_ok ? part_cost[i] : part_est[i]; }   /* mix_split's weights */
#define mix_l (mx[0].l)
#define mix_r (mx[0].r)
#define send_d (mx[0].d)
#define send_r (mx[0].rv)
#define part_buf (mx[0].b)
#define SM_DECL , mixsum_t *sm                          /* mix_part / mix_spread: the sums its parts add into */
#define SM_ARG(x) , (x)
#define SM(f) (sm->f)

/* The FX layer's one-block pipeline (perform.c perf_block): the master level and a control snapshot of each block.
 * perf_take stages this block in one slot, the layer runs on the other slot's block (core 1's job beside this core's
 * tail, else here), and perf_out runs master_out on that result: the whole output is a constant block late. Two slots,
 * so a take never overwrites what the job reads (.bss: 596 B; the pool keeps its 8 KiB of headroom). */
#define PIPE_N 2u
static struct {
    int32_t l[PIPE_N][CTL], r[PIPE_N][CTL];   /* after MASTER's level and CLIP: what the layer processes */
    perf_blk_t ctl[PIPE_N];                   /* perf_begin's controls of that block */
    uint8_t run[PIPE_N];                      /* 1: the layer has work there */
} perf_pipe;
static uint32_t perf_pipe_w;                  /* the slot the next take writes: the job's is the other one */
static void perf_pipe_clear(void)
{
    memset(&perf_pipe, 0, sizeof perf_pipe);
    perf_pipe_w = 0;
}

/* the model changed (to rt): the old one's block fades out (HALL's stereo difference with it), its buffers are
 * cleared, the new one starts from silence. Its own scratch: the mixer's per-part buffer (part_buf) may be
 * the caller's mix (track_insert) */
static __attribute__((noinline)) void rev_switch(const int32_t *rev_in, int32_t *wet, uint32_t n, int32_t rt)
{
    static int32_t rev_fade[CTL];
    int32_t *t = rev_fade, g = 65536, d = 65536 / (int32_t)n;
    uint32_t i;
    for (i = 0; i < n; i++)
        t[i] = 0;
    rev_run(R->rtype, rev_in, t, n);
    for (i = 0; i < n; i++, g -= d) {
        wet[i] += mulq16(t[i], (uint32_t)g);
        rev_side[i] = mulq16(rev_side[i], (uint32_t)g);   /* (HALL only: R->hl.side set) */
    }
    rev_clear();
    R->rtype = (uint8_t)rt;
}

/* The delay's GRAIN mode (song.g[G_DGRAIN], dly_process_late's top): the line is written as the echo path writes it,
 * without feedback, and a pool of grains plays back what it holds. SIZE is the grain's length (10 .. 392 ms), DENS how
 * often one starts (1 .. 98 /s), SPRD the spread of the read point around 300 ms behind the head; the tone is fixed
 * (COLR 50 %), there is no TIME and no feedback, so the line only ever holds the last 1.49 s of input. A grain reads
 * at a fixed integer distance for its whole life, at rate 1, through a parabola window, scaled by 1 / sqrt(overlap).
 * The FX_GATE zero run drops silent blocks (only the head moves). Leaving the mode leaves dly_free 0, so the echo
 * path snaps its tap on the first block back. Nothing here comes from the GRAIN engine (eng_grain.c). */
#define DG_NG 12                                /* grains in the pool */
#define DG_CENTRE 13230                         /* the read distance's centre, samples (300 ms) */
static const uint16_t DG_NORM[13] = {32767, 32767, 23170, 18918, 16384, 14654, 13377,
                                     12385, 11585, 10922, 10362, 9880, 9459};   /* 1 / sqrt(overlap), Q15 */
typedef struct {
    uint16_t d;                                 /* the read distance behind the head, samples */
    int16_t gain;                               /* Q15, 1 / sqrt(overlap) */
    uint32_t wsc;                               /* the window's scale, 32768 * 256 / len */
    uint32_t age, len;                          /* samples played, its length (0: free) */
} dg_grain_t;
static dg_grain_t dg_g[DG_NG];
static int32_t dg_next;                         /* samples until the next grain starts */
static uint32_t dg_rng;                         /* its own LCG (1664525, 1013904223) */
static uint8_t dg_on;                           /* 1: the last block ran GRAIN (else the pool starts empty) */
static inline uint32_t dg_rnd(void)
{
    dg_rng = dg_rng * 1664525u + 1013904223u;
    return dg_rng;
}
/* no grains, the next one on the next block: a GRAIN block after dg_on 0 (fx_boot, a delay clear, an echo block)
 * and the zero-run gate */
static AUDIO_RAM void dly_grain_clear(void)
{
    uint32_t k;
    for (k = 0; k < DG_NG; k++)
        dg_g[k].len = 0;
    dg_next = 0;
}
static AUDIO_RAM __attribute__((noinline)) void dly_grain(const int32_t *in, int32_t *out, uint32_t n,
                                                          int32_t wet_q15, uint32_t late)
{
    int32_t col = 2000 + 64 * 240;                  /* COLR 50 %: GRAIN's tone is fixed */
    uint32_t i, k;
#if FX_GATE
    int32_t wz = 0;                                 /* OR of this block's input and head writes */
#endif
    dly_free = 0;                                   /* the echo path snaps its tap when it takes over */
    if (!dg_on)
        dly_grain_clear();
    dg_on = 1;
#if FX_GATE
    if (dly_zrun >= DLY_LEN && bus_in_all_zero(in, n)) {
        for (i = 0; i < n; i++)
            out[i] = 0;
        fx.dly_w += n;
        dly_grain_clear();
        dly_gate_blocks++;
        return;
    }
#endif
    /* one grain at most, at the block's start */
    dg_next -= (int32_t)n;
    if (dg_next <= 0) {
        uint32_t s = (uint32_t)clamp(song.g[G_DGSIZE], 0, 127);
        uint32_t dens = (uint32_t)clamp(song.g[G_DGDENS], 0, 127);
        int32_t sprd = clamp(song.g[G_DGSPRD], 0, 127);
        int32_t j = (((int32_t)(dg_rnd() & 0xFFFFu) - 32768) * sprd) / 254;   /* +-SPRD / 2, Q15 */
        uint32_t iv = (44100u * AUDIO_FAR(exp2_neg)(dens * 10u * 65536u / 192u)) >> 15;    /* 1 .. 98 /s */
        uint32_t len = (17290u * AUDIO_FAR(exp2_neg)((127u - s) * 65536u / 24u)) >> 15;    /* 441 * 2^(s / 24) */
        dg_next += (int32_t)iv + mulq15((int32_t)iv, j);
        if (dg_next < 0)
            dg_next = 0;
        if (iv < 1u)
            iv = 1u;
        if (len < 64u)
            len = 64u;
        for (k = 0; k < DG_NG && dg_g[k].len; k++) {}
        if (k < DG_NG) {
            uint32_t r2 = dg_rnd(), ov = len / iv;
            uint32_t sp = (uint32_t)sprd * 2u * DG_CENTRE / 127u;
            int32_t d = DG_CENTRE + (int32_t)(r2 % (sp + 1u)) - (int32_t)(sp / 2u);
            ov = ov < 1u ? 1u : ov > DG_NG ? DG_NG : ov;
            dg_g[k].d = (uint16_t)clamp(d, (int32_t)late + 2, (int32_t)DLY_LEN - 1u);
            dg_g[k].wsc = 32768u * 256u / len;
            dg_g[k].gain = (int16_t)DG_NORM[ov];
            dg_g[k].age = 0;
            dg_g[k].len = len;
        }
    }
    for (i = 0; i < n; i++) {
        int32_t x = 0, e;
        for (k = 0; k < DG_NG; k++) {
            dg_grain_t *g = &dg_g[k];
            uint32_t a;
            int32_t q, w, s;
            if (!g->len)
                continue;
            a = g->age;
            q = (int32_t)((a * g->wsc) >> 8);               /* a / len, Q15 */
            w = (4 * q * (32768 - q)) >> 15;                /* 4a(L-a)/L^2, Q15: zero at both ends */
            s = dly_buf[(fx.dly_w - g->d) & (DLY_LEN - 1u)];
            x += (s * ((w * g->gain) >> 15)) >> 15;
            if (++g->age >= g->len)
                g->len = 0;
        }
        x = clamp(x, -32767, 32767);                        /* the line's range: the overlaps may pass it */
        e = (x - fx.dly_lp) * col + fx.dly_le;
        fx.dly_le = e & 32767;
        fx.dly_lp += e >> 15;
        if (!late) {
            int16_t v = (int16_t)clamp(in[i] >> 1, -32768, 32767);
            dly_buf[fx.dly_w & (DLY_LEN - 1u)] = v;
#if FX_GATE
            wz |= v | in[i];
#endif
        } else {
            int16_t *p = &dly_buf[(fx.dly_w - late) & (DLY_LEN - 1u)];
            dly_buf[fx.dly_w & (DLY_LEN - 1u)] = 0;
#if FX_GATE
            wz |= in[i];
#endif
            *p = (int16_t)clamp(*p + (in[i] >> 1), -32768, 32767);
        }
        fx.dly_w++;
        out[i] = mulq15(fx.dly_lp * 2, wet_q15);
    }
#if FX_GATE
    dly_zrun = !wz ? (dly_zrun < DLY_LEN ? dly_zrun + n : DLY_LEN) : 0;
#endif
}
/* Shared delay line: write `in`, read into `out` (may alias). Used as SEND bus or insert CHAIN.
 * `late`: the samples its output reaches the mix late (the SEND bus: one block, n; CHAIN and MASTER: 0).
 * The input goes into the line `late` samples behind the write head, so the first echo and every repeat
 * (the feedback stays at the head) land where they would with no latency. */
/* runs from RAM (.hot_text): every block on core 1, and from the flash its per-sample loop misses the 32 KB XIP
 * cache */
static AUDIO_RAM __attribute__((noinline)) void dly_process_late(const int32_t *in, int32_t *out, uint32_t n,
                                                                int32_t wet_q15, uint32_t late)
{
    if (song.g[G_DGRAIN]) {
        AUDIO_FAR(dly_grain)(in, out, n, wet_q15, late);
        return;
    }
    uint32_t i, dl = AUDIO_FAR(delay_samples)();
    int32_t fbv = song.g[G_DFDBK];
    int fblp = fbv >= DFDBK_FBLP;
    int32_t fb = fbv >= DFDBK_INF ? 32768 + ((fbv - DFDBK_INF) << 12) : fbv * 230;   /* FBLP 1.125 */
    int32_t col = 2000 + song.g[G_DCOLOR] * 240;
    int free_ms = dtime_free(), mode = free_ms ? 1 : 0;
#if FX_GATE
    int32_t wz = 0;                                     /* OR of this block's input and head writes */
#endif
    uint32_t tgt = free_ms ? AUDIO_FAR(dtime_q8)() : (dl << 8);
    int snap = !dly_free || mode != dly_rate || (!free_ms && song.g[G_DTIME] != dly_rate_div);
    dg_on = 0;                                      /* an echo block: the next GRAIN starts with no grains */
    /* Snap on the first block, a mode change or a division change. A tempo / tape speed change holds the
     * tap until the target settles, then fades out, moves and fades back in: the echo keeps its pitch,
     * so the feedback loop does not turn into a cluster of detuned copies. */
    if (snap) {
        dly_q8 = tgt;
        dly_free = 1;
        dly_gain = 32768;
        dly_fade_dir = 0;
        dly_hold = 0;
        dly_tgt_last = tgt;
    } else if (!free_ms) {
        if (tgt != dly_tgt_last) {
            dly_tgt_last = tgt;
            dly_hold = 0;
            if (dly_fade_dir == 1)
                dly_snap_tgt = tgt;                     /* fade out onto the latest target */
        } else if (dly_hold < DLY_SETTLE) {
            dly_hold++;
        }
        if (!dly_fade_dir && dly_hold >= DLY_SETTLE && dly_q8 != tgt) {
            dly_snap_tgt = tgt;
            dly_fade_dir = 1;
        }
    } else {
        dly_gain = 32768;                               /* free-ms: the one-pole glide, no fade */
        dly_fade_dir = 0;
    }
    dly_rate = (uint8_t)mode;
    dly_rate_div = song.g[G_DTIME];
    if (pf.ew1 && fb < THR_FB)
        fb += mulq16(THR_FB - fb, (uint32_t)pf.ew1 << 1);
    if (late && dly_q8 >> 8 <= late)
        late = 0;      /* a tap shorter than the latency (the RATE floor): the input at the head, as before */
#if FX_GATE
    /* Zero input, a still tap, no fade, lp 0 and a run of DLY_LEN samples whose head writes were zero: every slot of
     * the line was written zero, so a run would write zeros, output zeros and keep fx.dly_le as it is. Keep the
     * head moving, drop the rest. The input scan runs last: while the delay plays, dly_zrun is 0 and it never runs. */
    if (dly_zrun >= DLY_LEN && fx.dly_lp == 0 && !dly_fade_dir && dly_q8 == tgt && bus_in_all_zero(in, n)) {
        for (i = 0; i < n; i++)
            out[i] = 0;
        fx.dly_w += n;
        dly_gate_blocks++;
        return;
    }
#endif
    for (i = 0; i < n; i++) {
        int32_t x;
        if (free_ms) {
            int32_t err = (int32_t)tgt - (int32_t)dly_q8;
            int32_t st = (((err < 0 ? -err : err) >> 4) * (int32_t)DLY_K_NUM) >> 16;   /* the pole: * 1.44e-4 */
            uint32_t ri;
            int32_t fr, c0, c1;
            if (err < 0)
                st = -st;
            if (!st && err)
                st = err > 0 ? 1 : -1;                 /* the last 27 samples creep: an exact landing */
            dly_q8 = (uint32_t)((int32_t)dly_q8 + st);
            ri = dly_q8 >> 8;
            fr = (int32_t)(dly_q8 & 255u);
            c0 = dly_buf[(fx.dly_w - ri) & (DLY_LEN - 1u)];
            c1 = dly_buf[(fx.dly_w - ri - 1u) & (DLY_LEN - 1u)];
            x = c0 + (((c1 - c0) * fr) >> 8);
        } else {
            uint32_t ri;
            int32_t fr, c0, c1;
            if (dly_fade_dir == 1u) {
                dly_gain -= DLY_GAIN_STEP;
                if (dly_gain <= 0) {
                    dly_gain = 0;
                    dly_q8 = dly_snap_tgt;
                    dly_fade_dir = 2;
                }
            } else if (dly_fade_dir == 2u) {
                dly_gain += DLY_GAIN_STEP;
                if (dly_gain >= 32768) {
                    dly_gain = 32768;
                    dly_fade_dir = 0;
                }
            }
            ri = dly_q8 >> 8;
            fr = (int32_t)(dly_q8 & 255u);
            c0 = dly_buf[(fx.dly_w - ri) & (DLY_LEN - 1u)];
            c1 = dly_buf[(fx.dly_w - ri - 1u) & (DLY_LEN - 1u)];
            x = c0 + (((c1 - c0) * fr) >> 8);
            x = (x * dly_gain) >> 15;
        }
        {   /* the low-pass keeps its rounding remainder and the feedback rounds towards zero: with either one
             * flooring, the loop holds a small offset for ever and the tail never falls silent */
            int32_t e = (x - fx.dly_lp) * col + fx.dly_le;
            fx.dly_le = e & 32767;
            fx.dly_lp += e >> 15;
        }
        {   /* the feedback: at FBLP a DC blocker, then a hard limiter, before it goes back into the line */
            int32_t y = sh_tz(fx.dly_lp * fb, 15);
            if (fblp) {
                int32_t dc = fx.dly_dc_x + ((y - fx.dly_dc_x) >> 8);   /* ~27 Hz */
                fx.dly_dc_x = dc;
                y = clamp(y - dc, -(int32_t)DLY_LIM_CEIL, (int32_t)DLY_LIM_CEIL);
            }
            if (!late) {
                int16_t v = (int16_t)clamp((in[i] >> 1) + y, -32768, 32767);
                dly_buf[fx.dly_w & (DLY_LEN - 1u)] = v;
#if FX_GATE
                wz |= v | in[i];
#endif
            } else {
                int16_t *p = &dly_buf[(fx.dly_w - late) & (DLY_LEN - 1u)];
                int16_t v = (int16_t)clamp(y, -32768, 32767);
                dly_buf[fx.dly_w & (DLY_LEN - 1u)] = v;
#if FX_GATE
                wz |= v | in[i];
#endif
                *p = (int16_t)clamp(*p + (in[i] >> 1), -32768, 32767);
            }
        }
        fx.dly_w++;
        out[i] = mulq15(x * 2, wet_q15);
    }
#if FX_GATE
    dly_zrun = !wz ? (dly_zrun < DLY_LEN ? dly_zrun + n : DLY_LEN) : 0;
#endif
}
/* no latency: CHAIN, MASTER and the host tests */
static void dly_process(const int32_t *in, int32_t *out, uint32_t n, int32_t wet_q15)
{
    AUDIO_FAR(dly_process_late)(in, out, n, wet_q15, 0);
}
static const uint8_t BUS_G[5] = {G_DTIME, G_DFDBK, G_DCOLOR, G_RSIZE, G_RDAMP};

/* process delay + reverb buses; sends in, wet stereo-equal out. It runs one block late (bus_run): dly_in / rev_in
 * are the previous block's sends, wet goes into this block's mix.
 * Delay CHAIN: send path silent (owner advances the line in track_insert).
 * Reverb: always runs the SEND tank (tank 1 while CHAIN is owned, else tank 0). */
static void fx_buses_late(const int32_t *dly_in, const int32_t *rev_in, int32_t *wet, uint32_t n, uint32_t late)
{
    uint32_t i;
    int32_t rt;
    int dly_master = fx_master_on(INS_DLY), rev_master = fx_master_on(INS_REV);
    int dly_send = !dly_master && bus_own(0) < 0, rev_chain = !rev_master && bus_own(1) >= 0;
    if (dly_master) {
        for (i = 0; i < n; i++)
            wet[i] = 0;
    } else if (dly_send)
        AUDIO_FAR(dly_process_late)(dly_in, wet, n, 32768, late);
    else
        for (i = 0; i < n; i++)
            wet[i] = 0;                           /* CHAIN: owner advances the line in track_insert */
    if (!rev_master) {
        R = rev_chain ? &rev_tank[1] : &rev_tank[0];
        rt = rev_rtype();
        R->hl.side = 0;                           /* (both tanks cleared at mix_block's start) */
        if (rt != R->rtype)
            rev_switch(rev_in, wet, n, rt);
        else
            rev_run((uint32_t)rt, rev_in, wet, n);
    }
}
/* no latency (the host tests): this block's sends into this block's wet */
static void fx_buses(const int32_t *dly_in, const int32_t *rev_in, int32_t *wet, uint32_t n)
{
    fx_buses_late(dly_in, rev_in, wet, n, 0);
}

/* after the buses: HALL stereo difference from either tank (CHAIN insert and/or SEND) */
static __attribute__((noinline)) void rev_side_mix(int32_t *l, int32_t *r, uint32_t n)
{
    uint32_t t, i;
    for (t = 0; t < 2u; t++) {
        if (!rev_tank[t].hl.side)
            continue;
        for (i = 0; i < n; i++) {
            l[i] += rev_tank[t].hl.sd[i];
            r[i] -= rev_tank[t].hl.sd[i];
        }
        rev_tank[t].hl.side = 0;                         /* added once */
    }
}

/* Insert chain: six stages per track (DIST, FILTER, CRUSH, PHASR, FLANG, CHOR), order from P_IORD
 * (factory IORD_DEF: DIST, CRUSH, FILTER, …). MIX 0 skips the stage (no DSP). Shared delay-line
 * pool (2 lines/track for FLANG+CHOR). State per stage in the pool; SLICER stays after the chain. */
#define IL_LEN 256u
#define IC_LEN 128u                     /* FILTER COMB delay (~2.9 ms: teeth down to ~345 Hz) */
_Static_assert((IC_LEN & (IC_LEN - 1u)) == 0u, "insert FILTER COMB line is a power of two (dsp.c comb_process)");
static const uint8_t INS_HOLD[16] = {64, 48, 40, 32, 24, 20, 16, 12, 10, 8, 6, 5, 4, 3, 2, 1};
typedef struct {
    int32_t w;                          /* wet share Q15 */
    uint8_t cnt, line_i;                /* CRUSH hold count; which shared line (0/1) */
    uint16_t wp;
    uint32_t ph;
    int32_t hp, lp1, lp2, dc, hold, fb, ic1, ic2;
} ins_st_t;
/* DIST MODE OTT beside the insert slots (not in every stage): track DIST, SEND snapshot, MASTER mono.
 * Three shared coefs (88 Hz, 88 Hz@FS/4, 2.5 kHz) + six integrator pairs; bands as env/g[3]. */
typedef struct {
    int32_t st[4][4];                   /* 4 biquads Direct Form I: x1,x2,y1,y2 */
    int32_t lp[2][2];                   /* 2 one-poles: x1,y1 */
} sq_st_t;
typedef struct {
    union {
        struct {
            ott_coef_t c88, c88_4, c25;                       /* xa/xc, xb, ya/yb/yc */
            ott_i_t xa, xb, xc, ya, yb, yc;
            int32_t env[3], g[3], dc, lo_hold;                /* env Q25 of v^2, g Q16; lo_hold: xb's last FS/4 output */
            uint16_t ef[3];                                   /* env's Q16 fraction: see ott_env_step */
            uint8_t lo_ph, on;                                /* lo_ph 0..3: xb runs at 0 */
        };
        sq_st_t sq;                                           /* DIST MODE SQUASH: OTT is idle then */
    };
    uint8_t owner;                                            /* 0 none, 1 OTT, 2 SQUASH */
} ott_st_t;
/* FILTER's COMB line and PHASR's all-pass pair: one stage runs each, so one copy per render context
 * (a track, or a MASTER channel) instead of in every stage slot. */
typedef struct {
    int16_t comb[IC_LEN];
    int32_t px[PH_ST], py[PH_ST];
} ins_ctx_t;
static ins_st_t ins_st[NTRK][INS_N] __attribute__((section(".pool")));
static ins_ctx_t ins_ctx[NTRK + 2] __attribute__((section(".pool")));   /* NTRK + the two MASTER channels */
/* OTT state is small enough for .bss now (shared coefs + packed bands); keeping it out of .pool
 * leaves the flash-bank reclaim work its 8 KiB spare. */
static ott_st_t ott_trk[NTRK];                                       /* per-track DIST OTT (CHAIN or SEND owner) */
static ott_st_t ott_master;                                          /* MASTER OTT: one mono sum, not per channel */
static ott_st_t ott_part_tmp[C1_NP];                                 /* non-driver SEND OTT copy (one per part core) */
/* SEND DSP reuses ins_st[bus_tr][st] / ins_lines[bus_tr] (first SEND track for that stage).
 * Max 4 instances/stage: CHAIN private + SEND shared coexist, never 4+1. Parts render at once on the two
 * cores (mix_block): the shared state runs its one block in the lowest SEND consumer's part (ins_bus_block
 * picks it; its own knobs and input, as the parts rendered one after another), every other consumer runs the
 * copy of the block's start here. ins_bus_join puts the run in place after the join. */
static ins_st_t ins_bus_blk[INS_N];                                  /* SEND state at mix-block start */
static ott_st_t ott_bus_blk;                                         /* .. DIST OTT snapshot at block start */
static ins_ctx_t ins_bus_ctx;                                        /* .. its FILTER / PHASR state */
static uint8_t ins_bus_driver[INS_N];                                /* the part that runs it (0xFF: no consumer) */
static uint8_t ins_bus_parallel;                                    /* SEND line windows commit after the join only on two cores */
static uint8_t ins_bus_ran[C1_NP];                                   /* bit per stage: this part ran the SEND DSP */
static int32_t ins_send_in[C1_NP][CTL];                              /* .. its input, when the shared run is redone */
static int16_t ins_win[C1_NP][2][CTL];                               /* each part's window of the line it writes */
static int32_t ins_rb[CTL];                                          /* ins_bus_join's run (its output stands) */
static int16_t ins_lines[NTRK][2][IL_LEN] __attribute__((section(".pool")));
/* MASTER inserts: the whole stereo mix, one private state and line pair per channel. The owner track's
 * parameters set the sound. Kept in the pool, like the per-track states. */
static ins_st_t ins_master_st[2][INS_N] __attribute__((section(".pool")));
static int16_t ins_master_lines[2][2][IL_LEN] __attribute__((section(".pool")));
/* copy the context state the stage st runs (FILTER's COMB, PHASR's pair; the rest has none) */
static void ins_ctx_stage(ins_ctx_t *d, const ins_ctx_t *src, uint32_t st)
{
    if (st == INS_FILTER)
        memcpy(d->comb, src->comb, sizeof d->comb);
    else if (st == INS_PHASR) {
        memcpy(d->px, src->px, sizeof d->px);
        memcpy(d->py, src->py, sizeof d->py);
    }
}
static void ins_master_reset(uint32_t st)
{
    if (st >= INS_N)
        return;
    memset(&ins_master_st[0][st], 0, sizeof ins_master_st[0][st]);
    memset(&ins_master_st[1][st], 0, sizeof ins_master_st[1][st]);
    memset(ins_master_lines[0], 0, sizeof ins_master_lines[0]);
    memset(ins_master_lines[1], 0, sizeof ins_master_lines[1]);
    if (st == INS_DIST)
        memset(&ott_master, 0, sizeof ott_master);
    if (st == INS_FILTER) {
        memset(ins_ctx[NTRK].comb, 0, sizeof ins_ctx[0].comb);
        memset(ins_ctx[NTRK + 1].comb, 0, sizeof ins_ctx[0].comb);
    } else if (st == INS_PHASR) {
        memset(ins_ctx[NTRK].px, 0, sizeof ins_ctx[0].px);
        memset(ins_ctx[NTRK].py, 0, sizeof ins_ctx[0].py);
        memset(ins_ctx[NTRK + 1].px, 0, sizeof ins_ctx[0].px);
        memset(ins_ctx[NTRK + 1].py, 0, sizeof ins_ctx[0].py);
    }
}
/* route in or out of MASTER: its private state starts from silence (the shared buses' state is exclusive) */
static void fx_master_reset_stage(uint32_t st)
{
    if (st < INS_N) {
        ins_master_reset(st);
    } else if (st == INS_DLY) {
        memset(dly_buf, 0, sizeof dly_buf);
        memset(&fx, 0, sizeof fx);
        dly_q8 = 0;
        dly_free = 0;
        dg_on = 0;                                  /* the next GRAIN block starts with no grains */
    } else if (st == INS_REV) {
        R = &rev_tank[0];
        rev_clear();
        R->rtype = (uint8_t)rev_rtype();
        R->hl.side = 0;
    } else if (st == INS_SLCR) {
        slicer_master_reset();
    }
}
/* SEND bus knobs live in fx_bus_trk.p (core.h); packed into reclaimed project bytes. MIX stays per-track. */
static uint32_t ins_bus_tr(uint32_t st)
{
    uint32_t k;
    for (k = 0; k < NTRK; k++)
        if (ins_is_send(&trk[k], st))
            return k;
    return 0;
}
static void fx_bus_init(void)
{
    uint32_t i;
    for (i = 0; i < P_COUNT; i++)
        fx_bus_trk.p[i] = TP[i].def;
}
static void fx_bus_from_wire(const uint8_t w[FX_BUS_N])
{
    uint32_t i;
    fx_bus_init();
    for (i = 0; i < FX_BUS_N; i++)
        fx_bus_trk.p[FX_BUS_PID[i]] = (int16_t)w[i];
}
static void fx_bus_to_wire(uint8_t w[FX_BUS_N])
{
    uint32_t i;
    for (i = 0; i < FX_BUS_N; i++) {
        int32_t v = fx_bus_trk.p[FX_BUS_PID[i]];
        w[i] = (uint8_t)(v < 0 ? 0 : v > 127 ? 127 : v);
    }
}
static void fx_bus_wire_def(uint8_t w[FX_BUS_N])
{
    fx_bus_init();
    fx_bus_to_wire(w);
}
static const track_t *ins_param_src(const track_t *t, uint32_t st)
{
    return st < INS_N && ins_is_send(t, st) ? bus_knobs_track(t) : t;
}

/* Power-on (audio.c audio_init): clear delay/reverb lines so the first blocks are silent. The pool is
 * zeroed in fm1_cstart; clear again here and match R->rtype to G_RTYPE. boot_fade stays at 0 until
 * audio_amp_on (main.c) starts a ~20 ms ramp (audio.c audio_block). */
static uint16_t boot_fade = 32768;           /* Q15 out gain; 32768 = full (host tests that skip audio_init) */
static uint8_t boot_fade_run;                /* 1: ramp boot_fade up (after the amp is on) */
#define BOOT_FADE_STEP 37                    /* ~20 ms: 32768 / (0.02 * FS) */
static void fx_boot(void)
{
    uint32_t i;
    memset(dly_buf, 0, sizeof dly_buf);
    rev_clear_all();
    bus_own_sanitize();
    memset(&fx, 0, sizeof fx);
    dly_q8 = 0;
    dly_free = 0;
    dg_on = 0;
    memset(ins_st, 0, sizeof ins_st);
    memset(ins_ctx, 0, sizeof ins_ctx);
    memset(ins_lines, 0, sizeof ins_lines);
    memset(ins_master_st, 0, sizeof ins_master_st);
    memset(ins_master_lines, 0, sizeof ins_master_lines);
    memset(ott_trk, 0, sizeof ott_trk);
    memset(&ott_master, 0, sizeof ott_master);
    memset(&ott_bus_blk, 0, sizeof ott_bus_blk);
    slicer_master_reset();
    memset(ins_bus_ran, 0, sizeof ins_bus_ran);
    memset(fx_order_tbl, 0, sizeof fx_order_tbl);
    fx_master_sanitize();
    tape_clear();
    fx_bus_init();
    perf_pipe_clear();                          /* the FX layer's pipeline: an empty first block, so no old mix out */
    for (i = 0; i < NTRK; i++)
        trk[i].ins_run = 0;
    dc_l = dc_r = dce_l = dce_r = 0;            /* master_out: a prior spike must not settle audibly at unmute */
    lc_l1 = lc_l2 = lc_r1 = lc_r2 = 0;
    memset(lce, 0, sizeof lce);
    lim_env = LIM_T;
    sb_lp1 = sb_lp2 = sb_lp3 = sb_lp4 = sb_env = sb_h1 = sb_h2 = sb_hl = 0;
    R = &rev_tank[1];
    rev_tank[1].rtype = (uint8_t)rev_rtype();           /* SEND tank */
    R = &rev_tank[0];
    rev_tank[0].rtype = (uint8_t)rev_rtype();           /* CHAIN if owned, else SEND */
    boot_fade = 0;
    boot_fade_run = 0;
}

static inline int32_t ins_mixq(int32_t m) { return m >= 127 ? 32768 : m <= 0 ? 0 : m * 258; }   /* MIX -> Q15 */
/* the one-pole low-pass (topology-preserving) coefficient of cutoff index c, Q16: G = g / (1 + g), g = tan(pi fc / FS) */
static int32_t ins_lpk(int32_t c)
{
    uint32_t g = SVF_G[clamp(c, 0, 127)];
    return (int32_t)((g << 16) / (4096u + g));
}
/* tanh(x / 24000) * 24000 through the shared table: a soft plateau at the level HARD clips at, and
 * unity slope at zero (89478 Q16 = 32768 / 24000, taking x to the table's own units and back) */
static inline __attribute__((always_inline)) int32_t ins_sat(int32_t x)
{
    return (softclip(mulq16(x, 89478u)) * 24000) >> 15;
}
/* The shapers, one curve per MODE (SOFT .. FUZZ; the default is CRUSH's quantizer). The drive gain
 * (ins_run_dist, per mode) keeps each in its own regime at DRIVE 127: they used to all square off
 * and be indistinguishable maxed out. SOFT a rounded curve that never flat-tops, HARD a hard edge at
 * 24000, FOLD a wavefolder that folds further in as it is driven, FUZZ a gated octave wave (it
 * repeats twice a period, so unlike any square or fold whatever the drive). g is the mode's drive
 * gain (Q12): FUZZ gates against the level it is driven to. All peak near 24000 so a MODE switch
 * stays even. */
static inline __attribute__((always_inline)) int32_t ins_shape(uint32_t mode, int32_t v, uint32_t sh, uint32_t g)
{
    switch (mode) {
    case IDM_SOFT: return ins_sat(v);
    case IDM_HARD: return clamp(v, -24000, 24000);
    case IDM_FOLD: {
        int32_t p = (int32_t)((uint32_t)(v + 65536) & 0x1FFFFu) - 65536;
        int32_t u = p < -32768 ? -65536 - p : p < 32768 ? p : 65536 - p;
        return (u * 3) >> 2;
    }
    case IDM_FUZZ: {
        int32_t m = v < 0 ? -v : v;
        return ins_sat((m - (int32_t)(4096u + (g << 1))) * 4);
    }
    default: return sh ? shl((v + (1 << (sh - 1u))) >> sh, sh) : v;
    }
}
static inline uint32_t ins_bits_sh(int32_t a) { return 15u - (uint32_t)(clamp(a, 0, 127) >> 3); }

/* per MODE: the drive gain (Q12, 4096 = 1x) and how far the drive-linked cutoff drops (a >> DK of
 * the drive). Each MODE keeps its own regime at DRIVE 127 instead of all squaring off together. */
static const uint8_t INS_GSH[IDM_N] = {[IDM_SOFT] = 4, [IDM_HARD] = 0, [IDM_FOLD] = 1, [IDM_FUZZ] = 3};   /* g = 4096 +
                                                          * (a * a * 3) >> GSH: 1.7 .. 12.8 x */
static const uint8_t INS_DK[IDM_N] = {[IDM_SOFT] = 2, [IDM_HARD] = 4, [IDM_FOLD] = 5, [IDM_FUZZ] = 4};   /* cutoff index
                                                          * 96 - (a >> DK) + TONE: SOFT darkest */

/* OTT (DIST MODE 4): three bands, each driven toward its own target level and capped at 80 / 180 / 251 x
 * (+38 / +45 / +48 dB). Below the target the upward ratio is 1:1, so a band normalizes (quiet detail,
 * noise and tails come out at the target); above it 0.985, a limiter. DEPTH (DRIVE) fades every band's
 * lift toward unity, so 127 is the edge; TONE = TIME scales attack (1 ms at centre) and release (22 / 11 /
 * 8 ms per band at centre). LR4 at 88.3 Hz and 2.5 kHz (allpass halves → DEPTH 0 is transparent); xb (88 Hz
 * second LP) runs at FS/4. Per-sample RMS (2.9 ms) → OTT_E_*_Q8 and OTT_ATK_K / OTT_REL_K (gen_tables.py). */
#define OTT_G88 26                                  /* tan(pi * 88.3 / FS), Q12 */
#define OTT_G88_R4 103                              /* tan(pi * 88.3 / (FS/4)), Q12 */
#define OTT_DEC 4                                   /* xb runs at FS/4 */
#define OTT_G25 737                                 /* tan(pi * 2500 / FS), Q12 */
#define OTT_BINS 496                                /* 1/16-octave bins of power, p = 0 .. 2^31 */
static const uint8_t OTT_LOG2[64] = {                  /* 16 * log2(1 + k / 64) */
    0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5,
    5, 5, 6, 6, 6, 7, 7, 7, 7, 8, 8, 8, 8, 9, 9, 9,
    9, 10, 10, 10, 10, 11, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13,
    13, 13, 13, 14, 14, 14, 14, 14, 15, 15, 15, 15, 15, 15, 16, 16
};
/* floor(log2 p)*16 + mantissa 1/16-octave; clz; p up to 2^31 */
static inline int32_t ott_pow_ix(int32_t p)
{
    uint32_t u = (uint32_t)p, m;
    int32_t e, k;
    if (!u)
        return 0;
    e = 31 - __builtin_clz(u);
    m = u << (31 - e);
    k = OTT_LOG2[(m >> 25) & 63];
    return e * 16 + (k < 15 ? k : 15);
}
/* DEPTH 0..127 as the Q15 mix ott_gain takes: one divide per block, none per sample */
static inline int32_t ott_dq(int32_t depth) { return (clamp(depth, 0, 127) * 32768 + 63) / 127; }
/* the edge gain, Q16, at power p (Q25 of v^2); dq (ott_dq) mixes it toward unity. The product stays
 * under 2^31: (65535 - 256) * 32768 < 2.14e9. */
static inline int32_t ott_gain(const uint16_t *tab, int32_t p, int32_t dq)
{
    int32_t k = (int32_t)tab[clamp(ott_pow_ix(p), 0, OTT_BINS - 1)] - 256;
    return 65536 + ((k * dq) >> 7);
}
/* one-pole power toward p, keeping a Q16 fraction: mulq16 alone truncates the step to zero once the
 * difference drops under an LSB, which at the edge's -60 dBFS level left the env at zero and the gain at
 * its cap (180) where the reference law reads 130. */
static inline void ott_env_step(int32_t *env, uint16_t *fr, int32_t p, uint32_t c)
{
    int32_t d = p - *env;
    uint32_t u = (uint32_t)*fr + (((uint32_t)(d & 0xFFFF) * c) & 0xFFFF);
    *env += mulq16(d, c) + (int32_t)(u >> 16);
    *fr = (uint16_t)u;
}
/* one-pole gain toward k (attack when falling), per sample */
static inline int32_t ott_smooth(int32_t *g, int32_t k, int32_t atk, int32_t rel)
{
    *g += mulq16(k - *g, (uint32_t)(k < *g ? atk : rel));
    return *g;
}
/* gain limited to 1.25x the instantaneous target: a transient cannot overshoot the release */
static inline int32_t ott_guard(int32_t g, int32_t k)
{
    int32_t c = k + (k >> 2);
    return g < c ? g : c;
}
/* x * g / 65536 (|x|<=65535, g Q16 up to 255x): split g so no product overflows */
static inline int32_t ott_apply(int32_t x, int32_t g)
{
    return x * (g >> 16) + mulq16(x, (uint32_t)(g & 0xFFFF));
}
/* release per band: OTT_REL_K's 50 ms centre scaled to the edge's 22 / 11 / 8 ms (Q8) */
static const uint16_t OTT_RMUL[3] = {563, 1132, 1685};
/* power (Q25 of v^2) smoothing per sample: 0.005 low, 0.012 mid and high */
#define OTT_POW_LO 328u
#define OTT_POW_MID 786u
static AUDIO_RAM __attribute__((noinline)) void ins_run_ott(ott_st_t *o, ins_st_t *s, const track_t *t, int32_t *b,
                                                    uint32_t n, int32_t tw)
{
    uint32_t i, tv = (uint32_t)(clamp(t->p[P_ED_FX], -64, 63) + 64);
    int32_t dq = ott_dq(t->p[P_DIST]);
    int32_t atk = OTT_ATK_K[tv], rel[3];
    rel[0] = clamp((int32_t)(OTT_REL_K[tv] * OTT_RMUL[0]) >> 8, 1, 65535);
    rel[1] = clamp((int32_t)(OTT_REL_K[tv] * OTT_RMUL[1]) >> 8, 1, 65535);
    rel[2] = clamp((int32_t)(OTT_REL_K[tv] * OTT_RMUL[2]) >> 8, 1, 65535);
    for (i = 0; i < n; i++) {
        int32_t x = b[i], xs, lo, h88, mid, hi, y, x1, x2, y1, y2, k[3];
        s->w += clamp(tw - s->w, -SL_SLOPE, SL_SLOPE);
        if (!s->w && !tw) { b[i] = x; continue; }
        xs = clamp(x, -262143, 262143) >> 2;
        ott_svf_run(&o->c88, &o->xa, xs, &x1, &x2);
        if (!o->lo_ph)
            o->lo_hold = ott_svf_lp(&o->c88_4, &o->xb, x1);
        lo = o->lo_hold;
        o->lo_ph = (uint8_t)((o->lo_ph + 1u) & (OTT_DEC - 1u));
        h88 = ott_svf_hp(&o->c88, &o->xc, clamp(x2, -65535, 65535));
        ott_svf_run(&o->c25, &o->ya, h88, &y1, &y2);
        mid = ott_svf_lp(&o->c25, &o->yb, y1);
        hi = ott_svf_hp(&o->c25, &o->yc, clamp(y2, -65535, 65535));
        {   /* every sample: sampling one in four made the level depend on the input's phase */
            int32_t pl = (int32_t)(((uint32_t)lo * (uint32_t)lo) >> 1);
            int32_t pm = (int32_t)(((uint32_t)mid * (uint32_t)mid) >> 1);
            int32_t ph = (int32_t)(((uint32_t)hi * (uint32_t)hi) >> 1);
            ott_env_step(&o->env[0], &o->ef[0], pl, OTT_POW_LO);
            ott_env_step(&o->env[1], &o->ef[1], pm, OTT_POW_MID);
            ott_env_step(&o->env[2], &o->ef[2], ph, OTT_POW_MID);
        }
        k[0] = ott_gain(OTT_E_LO_Q8, o->env[0], dq);
        k[1] = ott_gain(OTT_E_MID_Q8, o->env[1], dq);
        k[2] = ott_gain(OTT_E_HI_Q8, o->env[2], dq);
        y = ott_apply(lo, ott_guard(ott_smooth(&o->g[0], k[0], atk, rel[0]), k[0]))
          + ott_apply(mid, ott_guard(ott_smooth(&o->g[1], k[1], atk, rel[1]), k[1]))
          + ott_apply(hi, ott_guard(ott_smooth(&o->g[2], k[2], atk, rel[2]), k[2]));
        y = clamp(y, -65535, 65535);
        y = clamp(shl(y, 2), -262143, 262143);
        o->dc += (shl(y, 8) - o->dc) >> 9;
        y -= o->dc >> 8;
        b[i] = pf_mix(x, y, s->w);
    }
}

static inline int32_t mulq12(int32_t a, int32_t k) { return (a >> 12) * k + (((a & 0xFFF) * k) >> 12); }

/* SQUASH (DIST MODE 5): the stock FM-1 V15 distortion, fixed point. Drive -> log-domain shaper (V15_E) ->
 * BQ1 -> low shelf 1920 Hz (-18 dB) -> LP 6000 -> asinh soft clip -> tone shelves 1 kHz / 100 Hz ->
 * LP 12000 -> tanh -> output trim. Tone (P_ED_FX) tilts +db high / -db low. */
static const int32_t BQ1[5] = {65919, -129184, 63294, -129184, 63678};
static const int32_t LS1920[5] = {53313, -94343, 42305, -89914, 34512};
static const int32_t LP6000[3] = {20503, 20503, -24529};
static const int32_t LP12000[3] = {35036, 35036, 4536};
static inline int32_t v15_biq(const int32_t *c, int32_t *st, int32_t x)
{
    int64_t sum = (int64_t)x * c[0] + (int64_t)st[0] * c[1] + (int64_t)st[1] * c[2]
                - (int64_t)st[2] * c[3] - (int64_t)st[3] * c[4];
    int32_t y = (int32_t)((sum + 32768) >> 16);
    st[1] = st[0]; st[0] = x; st[3] = st[2]; st[2] = y;
    return y;
}
static inline int32_t v15_onep(const int32_t *c, int32_t *st, int32_t x)
{
    int64_t sum = (int64_t)x * c[0] + (int64_t)st[0] * c[1] - (int64_t)st[1] * c[2];
    int32_t y = (int32_t)((sum + 32768) >> 16);
    st[0] = x; st[1] = y;
    return y;
}
static AUDIO_RAM __attribute__((noinline)) void ins_run_squash(ott_st_t *o, ins_st_t *s, const track_t *t, int32_t *b,
                                                       uint32_t n, int32_t tw)
{
    uint32_t i, j;
    int32_t drive = clamp(t->p[P_DIST], 0, 127);
    int32_t tv = clamp(t->p[P_ED_FX], -64, 63) + 64;
    int32_t G = (int32_t)V15_G[drive], outg = (int32_t)V15_OUT[drive];
    int32_t hi[5], lo[5];
    for (j = 0; j < 5u; j++) {
        hi[j] = V15_TONE_HI[tv * 5 + (int32_t)j];
        lo[j] = V15_TONE_LO[tv * 5 + (int32_t)j];
    }
    for (i = 0; i < n; i++) {
        int32_t x = b[i], v, U, y, q, a, idx, frac, val;
        const int16_t *tab;
        int32_t sh, last, off;
        s->w += clamp(tw - s->w, -SL_SLOPE, SL_SLOPE);
        if (!s->w && !tw) { b[i] = x; continue; }
        v = clamp(x, -230000, 230000);
        U = v >> 1;
        y = mulq12(U, G);
        if (y == 0)
            q = 0;
        else {
            uint32_t m, mi, mf;
            int32_t e, lm, tq, u, ti, tf, E;
            a = y < 0 ? -y : y;
            e = 31 - __builtin_clz((uint32_t)a);
            m = (uint32_t)a << (31 - e);
            mi = (m >> 25) & 63u;
            mf = (m >> 8) & 0x1FFFFu;
            lm = V15_LOG2_M[mi] + (int32_t)((((int32_t)V15_LOG2_M[mi + 1u] - V15_LOG2_M[mi]) * (int32_t)mf) >> 17);
            tq = (e - 16) * 4096 + lm;
            u = tq + 16 * 4096;
            if (u < 0) { ti = 0; tf = 0; }
            else { ti = u >> 10; tf = u & 1023; }
            if (ti >= 96) { ti = 96; tf = 0; }
            E = V15_E[ti];
            if (ti < 96) E += (int32_t)((((int32_t)V15_E[ti + 1] - E) * tf) >> 10);
            q = y < 0 ? -mulq12(a, E) : mulq12(a, E);
        }
        q = v15_biq(BQ1, o->sq.st[0], q);
        q = v15_biq(LS1920, o->sq.st[1], q);
        q = v15_onep(LP6000, o->sq.lp[0], q);
        a = q < 0 ? -q : q;
        if (a > 16 * 65536 - 1) a = 16 * 65536 - 1;
        if (a < 65536) { tab = V15_ASINH0; off = a; sh = 8; last = 256; }
        else if (a < 262144) { tab = V15_ASINH1; off = a - 65536; sh = 12; last = 48; }
        else { tab = V15_ASINH2; off = a - 262144; sh = 14; last = 48; }
        idx = off >> sh;
        frac = off & ((1 << sh) - 1);
        if (idx >= last) val = tab[last];
        else val = tab[idx] + (((tab[idx + 1] - tab[idx]) * frac) >> sh);
        q = q < 0 ? -val : val;
        q = v15_biq(hi, o->sq.st[2], q);
        q = v15_biq(lo, o->sq.st[3], q);
        q = v15_onep(LP12000, o->sq.lp[1], q);
        a = q < 0 ? -q : q;
        idx = a >> 8;
        frac = a & 255;
        if (idx >= 256) v = V15_TANH[256];
        else v = V15_TANH[idx] + (((V15_TANH[idx + 1] - V15_TANH[idx]) * frac) >> 8);
        if (q < 0) v = -v;
        y = mulq12(v, outg);
        y = clamp(y, -32767, 32767);
        b[i] = pf_mix(x, y, s->w);
    }
}

static AUDIO_RAM __attribute__((noinline)) void ins_run_dist(ins_st_t *s, ott_st_t *o, const track_t *t, int32_t *b,
                                                     uint32_t n, int32_t tw)
{
    uint32_t i, mode = (uint32_t)clamp(t->p[P_IDMODE], 0, IDM_N - 1);
    int32_t a = t->p[P_DIST], g;
    if (mode == IDM_OTT) {
        if (o->owner != 1u) {
            o->owner = 1u;
            o->on = 0;
        }
        /* DEPTH 0 (DRIVE) is the insert off: no dynamics, no filter work. It used to run the LR4 crossover for
         * its allpass sum, which cost about 80 % of the insert for a phase shift. o->on = 0 re-arms the
         * coefficients and the zeroed state when DEPTH is raised again. */
        if (clamp(a, 0, 127) == 0) {
            o->on = 0;
            return;
        }
        if (!o->on) {
            ott_svf_coef(&o->c88, OTT_G88, 5793);
            ott_svf_coef(&o->c88_4, OTT_G88_R4, 5793);
            ott_svf_coef(&o->c25, OTT_G25, 5793);
            memset(&o->xa, 0, 6u * sizeof(ott_i_t));    /* xa..yc */
            o->env[0] = o->env[1] = o->env[2] = o->dc = o->lo_hold = 0;
            o->ef[0] = o->ef[1] = o->ef[2] = 0;
            o->g[0] = o->g[1] = o->g[2] = 65536;        /* Q16: unity */
            o->lo_ph = 0;
            o->on = 1;
        }
        ins_run_ott(o, s, t, b, n, tw);
        return;
    }
    if (mode == IDM_SQUASH) {
        if (o->owner != 2u) {
            memset(&o->sq, 0, sizeof o->sq);
            o->owner = 2u;
        }
        ins_run_squash(o, s, t, b, n, tw);
        return;
    }
    o->owner = 0;
    g = 4096 + ((a * a * 3) >> INS_GSH[mode]);
    /* cutoff follows drive (96 at 0, darker as drive rises); P_ED_FX (TONE) offsets it, 0 = as before */
    int32_t k = ins_lpk(clamp((96 - (a >> INS_DK[mode])) + t->p[P_ED_FX], 0, 127));
    for (i = 0; i < n; i++) {
        int32_t x = b[i], y, v;
        s->w += clamp(tw - s->w, -SL_SLOPE, SL_SLOPE);
        if (!s->w && !tw) { b[i] = x; continue; }
        s->hp += (shl(x, 8) - s->hp) >> 8;
        v = clamp(x - (s->hp >> 8), -230000, 230000);
        y = ins_shape(mode, ((v >> 3) * g) >> 9, 0, (uint32_t)g);
        y = shl(y, 4);
        v = mulq16(y - s->lp1, (uint32_t)k);
        y = v + s->lp1; s->lp1 = y + v;
        v = mulq16(y - s->lp2, (uint32_t)k);
        y = v + s->lp2; s->lp2 = y + v;
        y = (y + 8) >> 4;
        s->dc += (shl(y, 8) - s->dc) >> 9;
        y -= s->dc >> 8;
        b[i] = pf_mix(x, y, s->w);
    }
}

static AUDIO_RAM __attribute__((noinline)) void ins_run_filter(ins_st_t *s, int16_t *comb, const track_t *t, int32_t *b,
                                                    uint32_t n, int32_t tw)
{
    uint32_t i, ft = (uint32_t)clamp(t->p[P_IFTYPE], 0, IFT_N - 1);
    int32_t cut = t->p[P_IFCUT], res = t->p[P_IFRES], k = 8192 - res * 7600 / 127;
    tsvf_t flt;
    int32_t clen = ft == IFT_COMB ? (int32_t)comb_delay_len(cut, IC_LEN) : 0;   /* block-constant */
    /* tsvf_coef takes cutoff in Q8 (0..127 << 8), as ANALOG / TRIO / NOISE do */
    tsvf_coef(&flt, cut << 8, res);
    for (i = 0; i < n; i++) {
        int32_t x = b[i], y;
        s->w += clamp(tw - s->w, -SL_SLOPE, SL_SLOPE);
        if (!s->w && !tw) { b[i] = x; continue; }
        if (ft == IFT_COMB) {
            /* CUT = delay across the line (0 longest); RES = feedback; out = x + g * delayed.
             * The analog COMB's soft knee (half scale), but 32000 not 16000: this runs after the
             * voices are summed, so 16000 would compress a chord hard instead of just its peaks. */
            y = comb_process(comb, IC_LEN, &s->wp, x, clen, res);
            y = soft_knee(y >> 1, 32000) << 1;
        } else {
            int32_t v3 = (x >> 1) - s->ic2;
            int32_t v1 = (flt.a1 * s->ic1 + flt.a2 * v3) >> 13;
            int32_t v2 = s->ic2 + ((flt.a2 * s->ic1 + flt.a3 * v3) >> 13);
            s->ic1 = clamp(2 * v1 - s->ic1, -150000, 150000);
            s->ic2 = clamp(2 * v2 - s->ic2, -150000, 150000);
            y = !ft ? v2 : ft == IFT_BP ? v1 : (x >> 1) - ((k * v1) >> 12) - v2;
            y = shl(y, 1);
        }
        b[i] = pf_mix(x, y, s->w);
    }
}

static AUDIO_RAM __attribute__((noinline)) void ins_run_crush(ins_st_t *s, const track_t *t, int32_t *b, uint32_t n, int32_t tw)
{
    uint32_t i, sh = ins_bits_sh(t->p[P_ICBITS]), hold = INS_HOLD[clamp(t->p[P_ICRATE], 0, 127) >> 3];
    int32_t k = ins_lpk(t->p[P_ICLPF]);
    for (i = 0; i < n; i++) {
        int32_t x = b[i], y, v;
        s->w += clamp(tw - s->w, -SL_SLOPE, SL_SLOPE);
        if (!s->w && !tw) { b[i] = x; continue; }
        if (!s->cnt) {
            s->hold = ins_shape(IDM_N, clamp(x, -262144, 262143), sh, 4096u); /* crush quantize */
            s->cnt = (uint8_t)hold;
        }
        s->cnt--;
        y = shl(s->hold, 4);
        v = mulq16(y - s->lp1, (uint32_t)k);
        y = v + s->lp1; s->lp1 = y + v;
        v = mulq16(y - s->lp2, (uint32_t)k);
        y = v + s->lp2; s->lp2 = y + v;
        b[i] = pf_mix(x, (y + 8) >> 4, s->w);
    }
}

/* FLANG / CHOR delay in Q16 samples at LFO phase ph. */
static inline uint32_t swept_delay(int32_t chorus, uint32_t ph, uint32_t depu, uint32_t dq)
{
    if (chorus)
        return (uint32_t)((140 << 16) + ((osc_sine(ph) * (int32_t)depu * 50) >> 5));
    else {
        uint32_t tri = pf_tri(ph), sw = (tri * tri) >> 16;
        return (11u << 16) + 209u * (((sw >> 1) * dq) >> 15);
    }
}

/* One run of a FLANG / CHOR line (ins_run_swept). chorus is a literal at both call sites, so each gets
 * its own loop without a per-sample test. The delay is taken at the block's two ends and walked across
 * it: the LFO moves too slowly to bend within a block (null test against per sample: -62 dB RMS). The
 * state is copied from s into locals and back after the loop, so the stores to b and win cannot force
 * it out of registers. */
static inline __attribute__((always_inline)) void ins_swept_line(ins_st_t *s, int32_t *b, uint32_t n, int32_t tw,
                                                                int32_t chorus, uint32_t inc, uint32_t depu,
                                                                uint32_t dq, int32_t fbk, int16_t *line,
                                                                int16_t *win)
{
    uint32_t i;
    int32_t wl = s->w, dcl = s->dc;
    uint16_t wpl = s->wp;
    uint32_t wbase = s->wp, ph0 = s->ph;   /* win[i] is this run's write at wbase + i */
    uint32_t d0 = swept_delay(chorus, ph0, depu, dq), d1 = swept_delay(chorus, ph0 + n * inc, depu, dq);
    int32_t dd = ((int32_t)d1 - (int32_t)d0) / (int32_t)n;
    for (i = 0; i < n; i++) {
        int32_t x = b[i], r0, r1, v, fr;
        uint32_t d = (uint32_t)((int32_t)d0 + dd * (int32_t)i);
        wl += clamp(tw - wl, -SL_SLOPE, SL_SLOPE);
        r0 = (int32_t)(wpl - (d >> 16)) & (int32_t)(IL_LEN - 1u);
        r1 = (r0 - 1) & (int32_t)(IL_LEN - 1u);
        fr = (int32_t)((d >> 1) & 0x7FFFu);
        /* the window holds this run's writes (the runs of two parts never share one: fx.c
         * ins_stage); a read back into it takes its own write, behind it the shared line. One
         * CHOR depth past 107 wraps its delay into the window's tail early in a block, where
         * one-after-another renders left the part before's writes: those samples of the later
         * parts need the preceding consumer's writes, so deep shared CHORUS stays on one core
         * and commits each window before the next consumer (FLANG never wraps there) */
        {
            int32_t o0 = (r0 - (int32_t)wbase) & (int32_t)(IL_LEN - 1u);
            int32_t o1 = (r1 - (int32_t)wbase) & (int32_t)(IL_LEN - 1u);
            int32_t a0 = o0 < (int32_t)i ? win[o0] : line[r0];
            int32_t a1 = o1 < (int32_t)i ? win[o1] : line[r1];
            v = a0 + (((a1 - a0) * fr) >> 15);
        }
        win[i] = (int16_t)clamp((x >> 2) + softclip(mulq15(v, fbk)), -32767, 32767);
        wpl = (uint16_t)((wpl + 1u) & (IL_LEN - 1u));
        v *= 2;
        dcl += ((v * 256) - dcl) >> 9;
        b[i] = pf_mix(x, (x >> 1) + v - (dcl >> 8), wl);
    }
    s->w = wl; s->dc = dcl; s->ph = ph0 + n * inc; s->wp = wpl;
}

static AUDIO_RAM __attribute__((noinline)) void ins_run_swept(ins_st_t *s, int32_t *px, int32_t *py, const track_t *t,
                                                    int32_t *b, uint32_t n, int32_t tw, uint32_t kind,
                                                    int16_t *line, int16_t *win)
{
    uint32_t i;
    int32_t rate, dep, fbk_p;
    _Static_assert(PH_ST == 4u, "PHASR's all-pass pair is unrolled: four stages per side (ins_ctx px/py)");
    if (kind == INS_PHASR) {
        rate = t->p[P_IPRATE]; dep = t->p[P_IPDEP]; fbk_p = t->p[P_IPFBK];
    } else if (kind == INS_FLANG) {
        rate = t->p[P_ILRATE]; dep = t->p[P_ILDEP]; fbk_p = 96;
    } else {
        rate = t->p[P_IHRATE]; dep = t->p[P_IHDEP]; fbk_p = 64;
    }
    {
        uint32_t inc = LFO_INC[clamp(rate, 0, 127)] / CTL, depu = (uint32_t)clamp(dep, 0, 127);
        if (kind == INS_PHASR) {
            uint32_t tr = pf_tri(s->ph + (n >> 1) * inc), q = 32768u + (uint32_t)(((int32_t)tr - 32768) * (int32_t)depu / 127);
            int32_t a = PH_A[q >> 11] + (((PH_A[(q >> 11) + 1u] - PH_A[q >> 11]) * (int32_t)(q & 2047u)) >> 11);
            int32_t fbk = clamp(fbk_p, 0, 127) * 180;
            int32_t w = s->w, fb = s->fb, dc = s->dc;
            int32_t x0 = px[0], x1 = px[1], x2 = px[2], x3 = px[3];
            int32_t y0 = py[0], y1 = py[1], y2 = py[2], y3 = py[3];
            for (i = 0; i < n; i++) {
                int32_t x = b[i], xs = clamp((x + 4) >> 3, -16383, 16383), u = xs + ((fb * fbk + 16384) >> 15), y = u;
                w += clamp(tw - w, -SL_SLOPE, SL_SLOPE);
                y = clamp(x0 + ((a * (u - y0) + 8192) >> 14), -65535, 65535);
                x0 = u; y0 = y; u = y;
                y = clamp(x1 + ((a * (u - y1) + 8192) >> 14), -65535, 65535);
                x1 = u; y1 = y; u = y;
                y = clamp(x2 + ((a * (u - y2) + 8192) >> 14), -65535, 65535);
                x2 = u; y2 = y; u = y;
                y = clamp(x3 + ((a * (u - y3) + 8192) >> 14), -65535, 65535);
                x3 = u; y3 = y;
                fb = clamp(y, -32767, 32767);
                y = shl(y, 2);
                dc += (shl(y, 8) - dc) >> 9;
                b[i] = pf_mix(x, (x >> 1) + y - (dc >> 8), w);
            }
            s->w = w; s->fb = fb; s->dc = dc;
            px[0] = x0; px[1] = x1; px[2] = x2; px[3] = x3;
            py[0] = y0; py[1] = y1; py[2] = y2; py[3] = y3;
            s->ph += n * inc;
            return;
        }
        {
            int32_t chorus = kind == INS_CHOR, fbk = clamp(fbk_p, 0, 127) * (chorus ? 103 : 219);
            uint32_t dq = depu * 516u;
            if (chorus)
                ins_swept_line(s, b, n, tw, 1, inc, depu, dq, fbk, line, win);
            else
                ins_swept_line(s, b, n, tw, 0, inc, depu, dq, fbk, line, win);
        }
    }
}

static __attribute__((noinline)) void ins_rest(track_t *t)
{
    uint32_t k = (uint32_t)(t - trk) % NTRK, s, clear_lines = 1;
    for (s = 0; s < INS_N; s++) {
        /* Shared SEND state lives in the first SEND track's slot; keep it while
         * another SEND track still has MIX > 0 on this stage. */
        if (ins_is_send(t, s) && ins_bus_tr(s) == k) {
            uint32_t j, keep = 0;
            for (j = 0; j < NTRK; j++)
                if (j != k && ins_is_send(&trk[j], s) && ins_mix_of(&trk[j], s) > 0)
                    keep = 1;
            if (keep) {
                clear_lines = 0;                     /* FLANG/CHOR lines may be shared too */
                continue;
            }
        }
        memset(&ins_st[k][s], 0, sizeof(ins_st_t));
        if (s == INS_DIST)
            memset(&ott_trk[k], 0, sizeof ott_trk[k]);
        if (s == INS_FILTER)
            memset(ins_ctx[k].comb, 0, sizeof ins_ctx[k].comb);
        else if (s == INS_PHASR) {
            memset(ins_ctx[k].px, 0, sizeof ins_ctx[k].px);
            memset(ins_ctx[k].py, 0, sizeof ins_ctx[k].py);
        }
    }
    if (clear_lines)
        memset(ins_lines[k], 0, sizeof ins_lines[k]);
    t->ins_run = 0;
}

static void ins_bus_block(void)                      /* mix_block: new block for shared SEND DSP */
{
    uint32_t k, st;
    for (k = 0; k < C1_NP; k++)
        ins_bus_ran[k] = 0;
    for (st = 0; st < INS_N; st++) {
        uint32_t tr = ins_bus_tr(st);
        uint8_t driver = 0xFF, any = 0;
        for (k = 0; k < NTRK; k++)                     /* the lowest SEND consumer runs the shared state */
            if (ins_is_send(&trk[k], st)) {
                any = 1;
                if (driver == 0xFF && ins_mix_of(&trk[k], st) != 0)
                    driver = (uint8_t)k;
            }
        ins_bus_driver[st] = driver;
        if (!any)                                      /* (no SEND user: the start's copy has no reader; a
                                                        * first MIX-0 consumer takes its own where it enters) */
            continue;
        ins_bus_blk[st] = ins_st[tr][st];              /* before any consumer: the copies' start */
        if (st == INS_DIST)
            ott_bus_blk = ott_trk[tr];
        ins_ctx_stage(&ins_bus_ctx, &ins_ctx[tr], st);
    }
}

/* the window of a swept run into its line at wbase..wbase + n: what the run left there */
static __attribute__((noinline)) void ins_win_put(int16_t *line, const int16_t *win, uint32_t wbase, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        line[(wbase + i) & (IL_LEN - 1u)] = win[i];
}

/* one stage's DSP on run, cold-started from silence when it faded out completely. Returns where the swept
 * stages wrote their window (run->wp at the run's start). ott is the DIST OTT state (NULL for other stages). */
static uint32_t ins_run_st(ins_st_t *run, ott_st_t *ott, ins_ctx_t *ctx, const track_t *src, int32_t *b,
                           uint32_t n, int32_t tw, uint32_t st, int16_t (*lines)[IL_LEN], uint32_t pi)
{
    uint32_t wbase;
    if (!run->w && tw) {
        memset(run, 0, sizeof *run);
        if (st == INS_DIST && ott)
            memset(ott, 0, sizeof *ott);
        if (st == INS_FILTER)
            memset(ctx->comb, 0, sizeof ctx->comb);
        else if (st == INS_PHASR) {
            memset(ctx->px, 0, sizeof ctx->px);
            memset(ctx->py, 0, sizeof ctx->py);
        }
        if (st == INS_FLANG) run->line_i = 0;
        if (st == INS_CHOR) run->line_i = 1;
    }
    wbase = run->wp;
    if (st == INS_DIST) AUDIO_FAR(ins_run_dist)(run, ott, src, b, n, tw);
    else if (st == INS_FILTER) AUDIO_FAR(ins_run_filter)(run, ctx->comb, src, b, n, tw);
    else if (st == INS_CRUSH) AUDIO_FAR(ins_run_crush)(run, src, b, n, tw);
    else AUDIO_FAR(ins_run_swept)(run, ctx->px, ctx->py, src, b, n, tw, st, lines[run->line_i & 1u],
                       ins_win[pi][run->line_i & 1u]);
    return wbase;
}

/* tw_force < 0: the stage's own mix. Else that Q15 wet (a send runs fully wet; the amount
 * scales the add in track_insert). SEND: shared DSP in first SEND track's slot + fx_bus knobs;
 * CHAIN: private ins_st[tr][st]. */
static __attribute__((noinline)) void ins_stage(track_t *t, uint32_t st, int32_t *b, uint32_t n, int32_t tw_force)
{
    uint32_t k = (uint32_t)(t - trk) % NTRK, pi = C1_PI(t), wbase, i;
    int send = st < INS_N && ins_is_send(t, st);
    ins_st_t *s, tmp, *run;
    ott_st_t *ott = 0;
    ins_ctx_t *ctx, ctx_tmp;
    const track_t *src = ins_param_src(t, st);
    int32_t tw = tw_force >= 0 ? tw_force : ins_mixq(ins_mix_of(t, st));
    int16_t (*lines)[IL_LEN];
    if (send) {
        uint32_t bus_tr = ins_bus_tr(st);
        s = &ins_st[bus_tr][st];
        ctx = &ins_ctx[bus_tr];
        lines = ins_lines[bus_tr];
        if (st == INS_DIST)
            ott = &ott_trk[bus_tr];
        if (!ins_bus_parallel && ins_bus_driver[st] == 0xFF) {
            ins_bus_blk[st] = *s;
            if (st == INS_DIST)
                ott_bus_blk = *ott;
            ins_ctx_stage(&ins_bus_ctx, ctx, st);
            ins_bus_driver[st] = (uint8_t)k;
        }
        ins_bus_ran[pi] |= (uint8_t)(1u << st);
        if (k == ins_bus_driver[st]) {
            run = s;                                   /* the block's one run of the shared state */
        } else {
            tmp = ins_bus_blk[st];                     /* the block's start: every other part runs its copy */
            if (st == INS_DIST) {
                ott_part_tmp[pi] = ott_bus_blk;        /* not on the stack: every stage called this */
                ott = &ott_part_tmp[pi];
            }
            ins_ctx_stage(&ctx_tmp, &ins_bus_ctx, st);
            ctx = &ctx_tmp;
            run = &tmp;
            for (i = 0; i < n; i++)                    /* ins_bus_join redoes the run from this input */
                ins_send_in[pi][i] = b[i];
        }
    } else {
        s = &ins_st[k][st];
        ctx = &ins_ctx[k];
        run = s;
        lines = ins_lines[k];
        if (st == INS_DIST)
            ott = &ott_trk[k];
    }
    if (!run->w && !tw)
        return;                                         /* MIX 0 and faded: skip DSP */
    wbase = ins_run_st(run, ott, ctx, src, b, n, tw, st, lines, pi);
    if ((!send || !ins_bus_parallel) && (st == INS_FLANG || st == INS_CHOR))
        /* one core commits before the next consumer, including deep shared CHORUS */
        ins_win_put(lines[run->line_i & 1u], ins_win[pi][run->line_i & 1u], wbase, n);
    if (run->w)
        t->ins_run = 1;
}

/* after the parts (mix_block): the shared state's one run of the block, when the picked driver did not make
 * it (that part went silent this block, or the matrix brought a lower one in): the lowest part that ran the
 * stage, its own input and knobs, from the block's start. Then the swept stages' line: the last consumer's
 * writes are what a block of one-after-another renders leaves in the shared line. */
static __attribute__((noinline)) void ins_bus_join(uint32_t n)
{
    uint32_t st, k;
    for (st = 0; st < INS_N; st++) {
        uint32_t lo = NPART, hi = NPART, bus_tr = ins_bus_tr(st);
        ins_st_t tmp;
        for (k = 0; k < NPART; k++)
            if (ins_bus_ran[k] >> st & 1u) {
                if (lo == NPART)
                    lo = k;
                hi = k;
            }
        if (lo == NPART)
            continue;                                    /* no consumer this block: the state stands */
        if ((uint8_t)lo != ins_bus_driver[st]) {
            ott_st_t *ott = 0;
            tmp = ins_bus_blk[st];
            if (st == INS_DIST) {
                ott_part_tmp[lo] = ott_bus_blk;
                ott = &ott_part_tmp[lo];
            }
            ins_ctx_stage(&ins_ctx[bus_tr], &ins_bus_ctx, st);
            for (k = 0; k < n; k++)                    /* the runs are in place: a fresh copy per stage */
                ins_rb[k] = ins_send_in[lo][k];
            (void)ins_run_st(&tmp, ott, &ins_ctx[bus_tr], bus_knobs_track(&trk[lo]), ins_rb, n, 32768, st,
                             ins_lines[bus_tr], lo);
            ins_st[bus_tr][st] = tmp;
            if (st == INS_DIST)
                ott_trk[bus_tr] = *ott;
        }
        if (st == INS_FLANG || st == INS_CHOR) {
            uint32_t wbase = ins_bus_blk[st].w ? ins_bus_blk[st].wp : 0u;
            uint32_t li = ins_bus_blk[st].w ? (ins_bus_blk[st].line_i & 1u) : (st == INS_CHOR);
            ins_win_put(ins_lines[bus_tr][li], ins_win[hi][li], wbase, n);
        }
    }
}

static int32_t ins_dry_buf[C1_NP][CTL], ins_wet_buf[C1_NP][CTL];   /* one part's send scratch (its own core) */
/* The DLY / REV bus settings a part's render may modulate (core.h bus_knobs): its copy goes into song.g for
 * its CHAIN run and comes out after (the DLY and REV owners write disjoint settings, never one slot at once) */
static __attribute__((noinline)) void bus_g_put(const track_t *t, uint32_t first, uint32_t last, int32_t *keep,
                                               int restore)
{
    uint32_t j;
    for (j = first; j < last; j++) {
        int16_t *p = fx_target_ptr(t, MFX_TIME + j);
        if (restore)
            *p = (int16_t)keep[j];
        else {
            keep[j] = *p;
            *p = bus_knobs[C1_PI(t)].g[j];
        }
    }
}
/* Run shared DLY/REV as an insert stage (CHAIN owner only): wet mixed by the track's send amount.
 * noinline: the CHAIN owner's path stays out of track_insert's loop (target_budget). */
static __attribute__((noinline)) void fx_bus_stage(track_t *t, uint32_t st, int32_t *b, uint32_t n)
{
    uint32_t k, pi = C1_PI(t), g0 = st == INS_DLY ? 0u : 3u, g1 = st == INS_DLY ? 3u : 5u;
    int32_t *ins_dry = ins_dry_buf[pi], *ins_wet = ins_wet_buf[pi];
    int32_t amt = ins_mix_of(t, st), g, rt, mfx_keep[5];
    if (bus_knobs_on[pi])
        bus_g_put(t, g0, g1, mfx_keep, 0);
    if (amt <= 0 && st == INS_DLY) {
        dly_process(b, ins_wet, n, 0);           /* advance the line even at mix 0 */
        if (bus_knobs_on[pi])
            bus_g_put(t, g0, g1, mfx_keep, 1);
        return;
    }
    if (amt <= 0) {
        if (bus_knobs_on[pi])
            bus_g_put(t, g0, g1, mfx_keep, 1);
        return;
    }
    g = ins_mixq(amt);
    for (k = 0; k < n; k++)
        ins_dry[k] = b[k];
    if (st == INS_DLY) {
        dly_process(ins_dry, ins_wet, n, 32768);
    } else {
        R = &rev_tank[0];                         /* CHAIN insert always tank 0 */
        rt = rev_rtype();
        R->hl.side = 0;
        for (k = 0; k < n; k++)
            ins_wet[k] = 0;
        if (rt != R->rtype)
            rev_switch(ins_dry, ins_wet, n, rt);
        else
            rev_run((uint32_t)rt, ins_dry, ins_wet, n);
    }
    for (k = 0; k < n; k++) {
        int64_t s = (int64_t)ins_dry[k] + ((((int64_t)ins_wet[k] - ins_dry[k]) * g) >> 15);
        b[k] = s > 2147483647 ? 2147483647 : s < -2147483647 - 1 ? (int32_t)(-2147483647 - 1) : (int32_t)s;
    }
    t->ins_run = 1;
    if (bus_knobs_on[pi])
        bus_g_put(t, g0, g1, mfx_keep, 1);
}
/* TAPE in the owner track's list. TEMPO OFF: SPEED is source-clock (voice + seq) and this head runs at
 * 100 % for WOW / DROP over the already-slowed part. TEMPO ON: the head carries SPEED's pitch while the
 * dry keeps time, so the stage mixes the head in by MIX like SEND does. Kept out of track_insert's loop
 * (target_budget). */
static __attribute__((noinline)) void tape_chain(track_t *t, int32_t *b, uint32_t n,
                                                 int32_t *dry, int32_t *wet)
{
    uint32_t i;
    if (song.g[G_TAPEMODE] != TAPE_CH1 + (int16_t)(t - trk) || !tape_head_on())
        return;
    if (!tape_keep_time()) {
        for (i = 0; i < n; i++)
            dry[i] = b[i];
        tape_run(dry, dry, wet, wet, n);
        for (i = 0; i < n; i++)
            b[i] = wet[i];
    } else {
        int32_t a = clamp(song.g[G_TMIX], 0, 127);
        for (i = 0; i < n; i++) {                     /* the dry path's TP_COMP, mono (tp_comp[1] is unused
                                                       * in this mode; tape_clear resets it on a route change) */
            int32_t d = tp_comp[0][tp.cw];
            tp_comp[0][tp.cw] = b[i];
            dry[i] = d;
            tp.cw = (tp.cw + 1u) & (TP_COMP - 1u);
        }
        tape_run(b, b, wet, wet, n);
        for (i = 0; i < n; i++)
            b[i] = dry[i] + (wet[i] * a) / 127;
    }
    t->ins_run = 1;
}

/* Chain stages run in list order. Insert SEND stages are left out of the series and added after.
 * Shared DLY/REV/SLCR run here only when this track owns them as CHAIN. */
static __attribute__((noinline)) void track_insert(track_t *t, int32_t *b, uint32_t n)
{
    uint8_t ord[FX_LIST_N];
    uint32_t i;
    uint16_t raw;
    int32_t tr = (int32_t)(t - trk);
    int32_t *ins_dry = ins_dry_buf[C1_PI(t)], *ins_wet = ins_wet_buf[C1_PI(t)];   /* this part's scratch */
    t->ins_run = 0;
    fx_list_get(t, ord);
    raw = iord_bits(t);
    for (i = 0; i < FX_LIST_N; i++) {
        uint32_t st = ord[i];
        if (st == INS_DLY || st == INS_REV) {
            if (bus_own(st == INS_REV ? 1u : 0u) == tr)
                fx_bus_stage(t, st, b, n);
            continue;
        }
        if (st == INS_SLCR) {
            if (sl_trk_chain(t)) {
                /* CHAIN at list position: gate mono b; with SPREAD also gate side d
                 * (spread_buf already holds left-right from mix_spread). SEND still
                 * runs after the chain via slicer_track_sd. */
                if (t->spread_on)
                    slicer_track_sd(t, b, spread_buf[C1_PI(t)], n);
                else
                    slicer_track(t, b, n);
            }
            continue;
        }
        if (st == INS_TAPE) {                         /* CHAIN: the owner track's in-line tape */
            tape_chain(t, b, n, ins_dry, ins_wet);
            continue;
        }
        if (!(raw & (uint16_t)(1u << (10u + st))))
            ins_stage(t, st, b, n, -1);
    }
    if (!(raw & IORD_SEND) || !n || n > CTL)
        return;
    for (i = 0; i < n; i++)
        ins_dry[i] = b[i];
    for (i = 0; i < FX_LIST_N; i++) {
        uint32_t st = ord[i], k;
        int32_t amt, g;
        if (st >= INS_N || !(raw & (uint16_t)(1u << (10u + st))))
            continue;
        amt = ins_mix_of(t, st);
        if (amt <= 0)
            continue;
        for (k = 0; k < n; k++)
            ins_wet[k] = ins_dry[k];
        ins_stage(t, st, ins_wet, n, 32768);
        g = ins_mixq(amt);
        for (k = 0; k < n; k++) {
            int64_t s = (int64_t)b[k] + (((int64_t)ins_wet[k] * g) >> 15);
            b[k] = s > 2147483647 ? 2147483647 : s < -2147483647 - 1 ? (int32_t)(-2147483647 - 1) : (int32_t)s;
        }
    }
}

/* one block of the whole mix (shared with hostsim.c): events -> each part (with its modulation matrix)
 * -> dist -> INSERT -> SLICER -> level / pan / sends -> buses -> master; out: stereo Q15 */
static void events_rest(uint32_t n);                     /* seq.c: events_block without the transport prefix */
static void seq_transport(uint32_t n);                   /* seq.c: before pfx_block, a start resets the lane clock */
static int32_t wet[CTL];                                /* (the dry mix and the sends: mx[], above) */

/* (JIANT) CLIP: mix driven into soft clip ahead of the limiter (before MASTER); wet folded in */
static __attribute__((noinline)) void clip_block(uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        mix_l[i] = ((softclip(((mix_l[i] + wet[i]) >> 4) * clip_g >> 10) * clip_mk) >> 15) << 2;
        mix_r[i] = ((softclip(((mix_r[i] + wet[i]) >> 4) * clip_g >> 10) * clip_mk) >> 15) << 2;
        wet[i] = 0;
    }
}
static __attribute__((noinline)) void master_begin(void)
{
    int32_t a = clip_eff;
    clip_g = 0;
    if (a > 0) {                                         /* the knee falls 32000 -> 6000 (mix domain); the
                                                          * drive puts a signal at the knee at 8000 into the tanh,
                                                          * and the makeup restores the knee's level (+1.5 dB) */
        int32_t k = 32000 - a * 26000 / 100, sc = softclip(8000);
        clip_g = 4096 * 32000 / k;
        clip_mk = (k << 15) / (4 * sc);
        clip_mk += clip_mk * a * 19 / 10000;
    }
}
/* DUCK: kick (eng_drum.c duck_hit) ducks non-DRUM parts */
static AUDIO_RAM __attribute__((noinline)) void duck_block(void)
{
    int32_t dep = song.g[G_DUCK] * 31731 / 100, e;
    if (duck_hit) {
        duck_hit = 0;
        duck_att = 1;
        duck_hold = (uint8_t)(1103u / CTL);
    }
    duck_g0 = duck_g1;
    if (duck_att) {
        duck_env += (32767 - duck_env) >> 1;
        if (duck_env > 31000)
            duck_att = 0;
    } else if (duck_hold) {
        duck_hold--;
    } else if (duck_env) {
        duck_env = (int32_t)(((uint32_t)duck_env * AUDIO_FAR(dx_fall)(40000u + (uint32_t)song.g[G_DREL] * 5600u)) >> 16);
    }
    e = (duck_env * (65536 - duck_env)) >> 15;
    duck_g1 = 32767 - mulq15(dep, e > 32767 ? 32767 : e);
}
static __attribute__((noinline)) int32_t duck_ramp(int32_t lvl, int32_t *dl)
{
    int32_t l0 = ((lvl * (duck_g0 >> 3)) >> 12) << 8;
    *dl = ((((lvl * (duck_g1 >> 3)) >> 12) << 8) - l0) >> CTL_LOG2;
    return l0;
}
/* the sidechain ducks the other parts: a kit track (DRUM-X) is never ducked by its own kick */
static int duck_own_kit(const track_t *t)
{
    return ENGINES[t->engine] == &ENG_DRUM;
}

/* SPREAD (#148): a POLY or UNISON part whose SPRD is above 0. Its voices start left and right of PAN in turn (voice.c
 * voice_start; UNISON's detuned voices alternate), at PAN -/+ SPRD / 2 (SPRD 127: hard left and right), with the pan
 * law PAN has (the far side down, the near one as it is). track_render gives every voice (b, as always) and the left
 * ones (spread_buf); here d = left - right, the side signal, so for a pair of pans L = b (gla + glb) / 2 + d (gla - glb)
 * / 2 (R alike): the mono sum is b's, the level of a centre pan less by SPRD / 256 at most. b goes through DIST, the
 * SLICER and the FX layer's mute key as always; d gets the SLICER's gate and the mute's ramp (slicer_track_sd,
 * perf_mute_sd) and passes DIST by (the spread of a distorted chord is its voices' clean difference). The sends
 * take b, mono, as before. SPRD 0, MONO or LEGATO: mix_part's own loop, bit for bit as before. The cost: a block's
 * clear and sum of spread_buf, the side and a wider mix loop, per part; per voice none (it picks its buffer) */
static __attribute__((noinline)) void mix_spread(track_t *t, int32_t *b, uint32_t n SM_DECL)
{
    int32_t *d = spread_buf[C1_PI(t)];
    uint32_t i;
    int32_t lvl = LEVEL_Q12[t->p[P_LEVEL] & 127], pan = t->p[P_PAN], s = (t->p[P_SPRD] + 1) >> 1;
    int32_t pa = clamp(pan - s, -64, 63), pb = clamp(pan + s, -64, 63);
    int32_t gla = 4096 - (pa > 0 ? pa * 64 : 0), gra = 4096 + (pa < 0 ? pa * 64 : 0);
    int32_t glb = 4096 - (pb > 0 ? pb * 64 : 0), grb = 4096 + (pb < 0 ? pb * 64 : 0);
    int32_t glm = (gla + glb) >> 1, grm = (gra + grb) >> 1, gld = (gla - glb) >> 1, grd = (gra - grb) >> 1;
    int32_t dl = !fx_master_on(INS_DLY) && bus_own(0) < 0 ? t->p[P_DLY] * 258 : 0;
    int32_t r = fx_master_on(INS_REV) || bus_own(1) == (int32_t)(t - trk) ? 0 : t->p[P_REV] * 258, pk = t->peak;
    int32_t xmax = 0x7FFFFFFF / ((dl > r ? dl : r) | 1), lq = lvl << 8, dlv = 0;
    if ((duck_g0 < 32767 || duck_g1 < 32767) && !duck_own_kit(t))
        lq = duck_ramp(lvl, &dlv);
    for (i = 0; i < n; i++)
        d[i] = (d[i] << 1) - b[i];                      /* left - right */
    if (ins_any(t) | t->ins_run || bus_own(0) == (int32_t)(t - trk) || bus_own(1) == (int32_t)(t - trk) ||
        sl_trk_chain(t))
        track_insert(t, b, n);
    if (sl_trk_send(t))                                 /* SEND: shared bus after the chain */
        slicer_track_sd(t, b, d, n);
    /* CHAIN: already in track_insert; USED: skip */
    if ((pf.mute >> (t - trk)) & 1u)
        perf_mute_sd((uint32_t)(t - trk), b, d, n);
    for (i = 0; i < n; i++, lq += dlv) {
        int32_t x = ((b[i] >> 2) * (lq >> 8)) >> 10, a = x < 0 ? -x : x, y = ((d[i] >> 2) * (lq >> 8)) >> 10;
        int32_t xs = clamp(x, -xmax, xmax);
        if (a > pk)
            pk = a;
        if (dl)
            SM(d)[i] += mulq15(xs, dl);
        if (r)
            SM(rv)[i] += mulq15(xs, r);
        SM(l)[i] += ((x * glm) >> 12) + ((y * gld) >> 12);
        SM(r)[i] += ((x * grm) >> 12) + ((y * grd) >> 12);
    }
    t->peak = pk;
}

/* Keys are the effective values after mod_begin, so automation and matrix
 * modulation invalidate the same cache as direct edits and preset loads. */
typedef struct {
    int16_t level, pan, dly, rev, dlyown, revown;
    uint8_t valid, gen;
    int32_t lvl, gl, gr, d, r, xmax;
} mix_cache_t;
static mix_cache_t mix_cache[NTRK];
static __attribute__((noinline)) void mix_cache_update(const track_t *t, mix_cache_t *mc)
{
    mc->level = t->p[P_LEVEL];
    mc->pan = t->p[P_PAN];
    mc->dly = t->p[P_DLY];
    mc->rev = t->p[P_REV];
    mc->dlyown = song.g[G_DLYOWN];
    mc->revown = song.g[G_REVOWN];
    mc->valid = 1;
    mc->gen = fx_master_gen;
    mc->lvl = LEVEL_Q12[mc->level & 127];
    mc->gl = 4096 - (mc->pan > 0 ? mc->pan * 64 : 0);
    mc->gr = 4096 + (mc->pan < 0 ? mc->pan * 64 : 0);
    mc->d = (fx_master_on(INS_DLY) || bus_own(0) >= 0) ? 0 : mc->dly * 258;
    /* REV CHAIN owner mixes in insert; everyone else still SENDS (tank 1 when chained). */
    mc->r = (fx_master_on(INS_REV) || bus_own(1) == (int32_t)(t - trk)) ? 0 : mc->rev * 258;
    mc->xmax = 0x7FFFFFFF / ((mc->d > mc->r ? mc->d : mc->r) | 1);
}

/* one synth part into the dry mix and the sends; a part with no voice sounding costs
 * its control clocks only after insert and stutter tails have run out (Melodee).
 * CHAIN delay/reverb: keep feeding zeros so the bus rings after a short note (SEND already does).
 * Runs from RAM (.hot_text), out of line: one copy shared by both cores' callers, each of them in the
 * flash and calling it through AUDIO_FAR (mix_block, c1_parts).
 * need_zeros operand order matters: a different short-circuit order reshapes the CFG
 * into an extra nested loop that blows the target_budget cost. */
static __attribute__((noinline)) AUDIO_RAM void mix_part(track_t *t, uint32_t n SM_DECL)
{
    int32_t *b = SM(b);
    uint32_t i;
    int32_t tr = (int32_t)(t - trk), own0 = AUDIO_FAR(bus_own)(0), own1 = AUDIO_FAR(bus_own)(1);
    int chain = own0 == tr || own1 == tr || AUDIO_FAR(sl_trk_chain)(t);
    int sl_send = AUDIO_FAR(sl_trk_send)(t);
    AUDIO_FAR(mod_begin)(t);                            /* the matrix's per-block values into t->p (mod.c) */
    /* after mod: insert MIX may turn on and still need a cleared part_buf (shared across tracks) */
    int need_zeros = (t->tail && (AUDIO_FAR(ins_any)(t) | t->ins_run)) || slicer_busy(t) || chain;
    uint32_t vm = AUDIO_FAR(trk_vmode)(t);
    t->spread_on = t->p[P_SPRD] > 0 && (vm == V_POLY || vm == V_UNISON) &&   /* (SPREAD, mix_spread; */
                   ENGINES[t->engine] != &ENG_DRUM;     /* not DRUM-X: hidden there, and its bus shapes the sum, eng_drum.c) */
    uint32_t nr = track_render_audio(t, b, n, need_zeros);
    part_est[(uint32_t)tr % NTRK] = (uint16_t)(nr ? 40u * trk_nvoice(t) : 0u) +    /* mix_split's estimate (part_w) */
                                     (uint16_t)((nr || t->tail ? 60u : 0u) + 24u * (AUDIO_FAR(ins_any)(t) != 0));
    if (nr)
        t->tail = AUDIO_FAR(ins_any)(t) ? 64 : 16;      /* blocks of insert state to run out after the last voice */
    else if ((!t->tail || !(AUDIO_FAR(ins_any)(t) | t->ins_run) || !--t->tail) && !slicer_busy(t) && !chain) {
        if (sl_send)
            AUDIO_FAR(slicer_track)(t, 0, n);
        if (t->ins_run && !AUDIO_FAR(ins_any)(t))
            AUDIO_FAR(ins_rest)(t);                     /* all MIX 0 while silent: clear state for the next note */
        if (MOD(t).on)
            AUDIO_FAR(mod_end)(t);
        return;
    }
    if (t->spread_on)
        AUDIO_FAR(mix_spread)(t, b, n SM_ARG(sm));
    else {
        uint32_t ti = (uint32_t)(t - trk);
        mix_cache_t *mc = &mix_cache[ti];
        if (!mc->valid || mc->level != t->p[P_LEVEL] || mc->pan != t->p[P_PAN] ||
            mc->dly != t->p[P_DLY] || mc->rev != t->p[P_REV] ||
            mc->dlyown != song.g[G_DLYOWN] || mc->revown != song.g[G_REVOWN] ||
            mc->gen != fx_master_gen)
            AUDIO_FAR(mix_cache_update)(t, mc);
        int32_t lvl = mc->lvl, gl = mc->gl, gr = mc->gr, d = mc->d, r = mc->r, xmax = mc->xmax, pk = t->peak;
        if (AUDIO_FAR(ins_any)(t) | t->ins_run || chain)
            AUDIO_FAR(track_insert)(t, b, n);
        if (sl_send)
            AUDIO_FAR(slicer_track)(t, b, n);
        if ((pf.mute >> (t - trk)) & 1u)
            AUDIO_FAR(perf_mute)((uint32_t)(t - trk), b, n); /* perform.c: a black key in the FX layer */
        int32_t lq = lvl << 8, dl = 0;
        if ((duck_g0 < 32767 || duck_g1 < 32767) && !duck_own_kit(t))   /* DUCK: the kick's */
            lq = AUDIO_FAR(duck_ramp)(lvl, &dl);
        for (i = 0; i < n; i++, lq += dl) {
            int32_t x = ((b[i] >> 2) * (lq >> 8)) >> 10, a = x < 0 ? -x : x;   /* pre-shift: 8 loud voices */
            int32_t xs = clamp(x, -xmax, xmax);         /* sends: mulq15 would overflow */
            if (a > pk)
                pk = a;
            if (d)
                SM(d)[i] += mulq15(xs, d);
            if (r)
                SM(rv)[i] += mulq15(xs, r);
            SM(l)[i] += (x * gl) >> 12;
            SM(r)[i] += (x * gr) >> 12;
        }
        t->peak = pk;
    }
    if (pf.thr)
        AUDIO_FAR(perf_throw)(t, b, SM(d), SM(rv), n);  /* perform.c: REV / ECHO THROW (1.5.1), the sends towards full */
    if (MOD(t).on)
        AUDIO_FAR(mod_end)(t);                          /* the stored values back */
}

/* the HOME oscilloscope (ui_graph.c graph_scope): every other sample of the left channel. MENU > DISPLAY > SCOPE (1.2,
 * Discussion #165): OUT (0, the default) what goes out, after MASTER (audio.c audio_block, before the click); MIX the
 * mix before MASTER (and before the FX layer, SPEAKER EQ and the limiter), at the level MASTER at its top gives, so its
 * size does not follow the volume. The click is in neither */
#define SCOPE_N 512u
static int16_t scope_buf[SCOPE_N];
static uint32_t scope_w;
static volatile uint8_t scope_mix;
static __attribute__((noinline)) void scope_take_mix(uint32_t n)
{
    uint32_t i;
    for (i = 1; i < n; i += 2u)                         /* (((x >> 2) * MASTER_FULL) >> 10 is x) */
        scope_buf[scope_w++ & (SCOPE_N - 1u)] = (int16_t)clamp(mix_l[i] + wet[i], -32767, 32767);
}

/* the MASTER level this block: MASTER_FULL when USB LEVEL FIXED took it (USB audio took the full
 * level: the DAC gets it after, audio.c usb_fixed_dac), else the knob */
static inline int32_t master_gain(void)
{
    return fx_usb_fixed ? MASTER_FULL : (int32_t)song.master_q12;
}

/* the master level and the FX layer's input: this block's mix (after CLIP) into the next slot, with perf_begin's
 * controls when the layer has work. Always, so the latency is one block whether it runs or not (run 0: the block
 * goes out as it is) */
static __attribute__((noinline)) void perf_take(uint32_t n, int perf)
{
    uint32_t i, s = perf_pipe_w;
    int32_t mg = master_gain();
    for (i = 0; i < n; i++) {
        perf_pipe.l[s][i] = (((mix_l[i] + wet[i]) >> 2) * mg) >> 10;
        perf_pipe.r[s][i] = (((mix_r[i] + wet[i]) >> 2) * mg) >> 10;
    }
    if (perf) {
        perf_pipe.ctl[s] = perf_ctl;       /* perf_begin's (perform.c), taken before core 0 moves on */
        perf_pipe.run[s] = 1;
    } else {
        perf_pipe.run[s] = 0;
    }
}

/* the FX layer on one slot: core 1's own job (c1_layer, beside this core's tail) or, with no second core, here */
static void perf_layer(uint32_t s, uint32_t n)
{
    if (perf_pipe.run[s])
        AUDIO_FAR(perf_block)(perf_pipe.l[s], perf_pipe.r[s], n, &perf_pipe.ctl[s]);
}

/* 1: the job for the block before still has work (perform.c perf_begin keeps the SLICER's buffer until it has run) */
static int perf_pipe_pending(void) { return perf_pipe.run[perf_pipe_w ^ 1u] != 0; }

/* MASTER's out (the limiter, DC) on the previous block's slot: this block's output */
static __attribute__((noinline)) void perf_out(uint32_t n, int32_t *out)
{
    uint32_t i, s = perf_pipe_w ^ 1u;
    for (i = 0; i < n; i++) {
        int32_t l = perf_pipe.l[s][i], r = perf_pipe.r[s][i];
        master_out(&l, &r);
        out[2u * i] = l;
        out[2u * i + 1u] = r;
    }
}

/* ---- the second core (hal/fm1_cpu1.h) renders some of the parts of each block into its own sums (mx[1]) while
 * this core renders the others; then this core adds them in and goes on (the LFOs' blocks, the buses, the master)
 * as with one core. After the parts it takes it runs the send buses on the last block's sends (bus_run: one block
 * late), unless a CHAIN owner shares their state (bus_c1). The FX layer is a second job, handed over after the LFOs
 * and run while this core does the rest of the tail (THROW, the sends, TAPE, the master chain): the whole output is
 * one block late (perf_take / perf_out), and their input is the block before, so the output is the same on either
 * core. The sums are integers, so the order they add up in changes nothing: the output is
 * bit for bit one core's. A part's render touches its own state only (its track_t with its SPREAD, ENV SYNC and LFO
 * phase, its voices, its matrix: mod.c MOD, its SPREAD buffer, its engine's memory) and what nobody writes meanwhile
 * (song, the tables); what parts share is done before the split (events_block: the notes, voice stealing; the FX
 * layer's perf_begin, which also takes the SLICER's buffer) or after it (the LFOs' S&H draw from the shared
 * generator, part by part: voice.c track_lfo_end). tests/dualcore_test.c checks it, under ThreadSanitizer too.
 * Without a second core (the host, the browser) C1_RUN takes nothing and this core renders them all */
#ifndef C1_ON
#define C1_ON() 0                                       /* a second core is answering */
#define C1_RUN(fn, arg) 0                               /* hand it fn(arg): 1 = taken */
#define C1_WAIT() 0                                     /* wait for it: 0 = done */
#endif
#if FM1_CPU1_USED
#define C1_TIMED 1                                      /* the target: TIMER4 (fm1_time.h) times the parts */
#else
#define C1_TIMED 0                                      /* the host: no TIMER4 there; the estimate stands */
#endif
static uint32_t c1_blocks;                              /* blocks the second core took parts of */
static uint32_t c1_hand = 40u;                          /* handing one part over, in part_w's units (mix_split) */
#define C1_JOB_BUS 0x80u                                /* c1_parts' arg: the job runs the send buses (bus_run)
                                                         * after its parts */
#define C1_JOB_PSLOT 0x20u                              /* c1_layer's arg: the pipeline slot (perf_pipe_w's other) */
static volatile uint8_t c1_bus_done;                    /* core 1 ran bus_run this block (c1_parts); else mix_block
                                                         * runs it */
static volatile uint8_t c1_perf_done;                   /* core 1 ran the FX layer this block */
static volatile uint32_t c1_job_ticks;                  /* TIMER4 ticks core 1 spent in its jobs (audio.c: cpu1_q8) */
static uint16_t perf_cost;                              /* the FX layer job's ticks, smoothed (console: c1_layer_us) */
/* the send buses may go to core 1 while core 0 renders parts: no CHAIN owner runs the DLY / REV state in its
 * part or puts its bus settings into song.g (fx_bus_stage) meanwhile */
static AUDIO_RAM int bus_c1(void) { return AUDIO_FAR(bus_own)(0) < 0 && AUDIO_FAR(bus_own)(1) < 0; }

static mixsum_t c1_part;                /* a part's sums while it renders: whole only into the core's sums (a job
                                         * cut mid-part leaves its half here, never in mx[1]) */
volatile uint32_t c1_done;              /* the parts whose sums are whole in mx[1] (mix_block: only these merge) */
#if C1_TIMED
static volatile uint16_t c1_cost[NTRK]; /* a handed part's own render: ticks (c1_parts, fm1_ticks) */
static void part_ticks(uint32_t i, uint32_t d)          /* one part's render this block -> the weights */
{
    if (!c1_t4_ok)
        return;
    if (d > 60000u)
        d = 60000u;
    part_cost[i] = (uint16_t)(part_cost[i] ? (part_cost[i] + d) / 2u : d);
    part_peak[i] = (uint16_t)(d > part_peak[i] ? d : part_peak[i] - (part_peak[i] >> 12));
}
static uint16_t bus_cost;                /* bus_run's ticks, smoothed as part_ticks does (mix_split: core 1's share) */
static volatile uint32_t c1_probe_view;
static void c1_probe(uint32_t arg)                      /* core 1: reads TIMER4 (the weights' clock) */
{
    (void)arg;
    c1_probe_view = fm1_ticks();
}
void c1_probe_t4(void)                                  /* main.c: once at boot, core 1 up, before the audio: the
                                                         * probe job's read must land inside our own window (a core
                                                         * that cannot read TIMER4 fails it and the estimate stands) */
{
    uint32_t a, b, v;
    if (c1_t4_ok)
        return;
    c1_probe_view = 0;
    a = fm1_ticks();
    if (!C1_RUN(c1_probe, 0))
        return;
    if (C1_WAIT() != 0)
        return;
    b = fm1_ticks();
    v = c1_probe_view;
    if ((uint32_t)(b - a) < 24000u * 100u && (uint32_t)(v - a) <= (uint32_t)(b - a)) {
        c1_t4_ok = 1;
        c1_hand = 500u;                                 /* handing one over costs the mailbox and the sums' zero / merge */
        memset(part_cost, 0, sizeof part_cost);         /* the units change: no estimate values in tick slots */
    }
}
#endif

/* mix_block's tail, after perf_pre: keeps this block's sends and the bus settings the matrix folded for them
 * (and the TAPE's SPEED / WOW for the next block) for the next block's bus_run */
static void bus_take(uint32_t n)
{
    uint32_t i;
    mod_bus_begin();
    tape_speed_eff = song.g[G_TSPEED];
    tape_wow_eff = song.g[G_TWOW];
    for (i = 0; i < 5u; i++)
        fx.bus_g[i] = song.g[BUS_G[i]];
    mod_bus_end();
    fx.bus_g_ok = 1;
    for (i = 0; i < n; i++) {
        fx.bus_d[i] = send_d[i];
        fx.bus_r[i] = send_r[i];
    }
}

/* mix_block, before bus_run (before the parts, when core 1 may run it: bus_c1) and again after it: swaps the settings
 * bus_take kept with the knobs in song.g, so the buses read theirs, and the second call puts the knobs back (a job cut
 * on core 1 leaves nothing behind). Meanwhile the parts read their copies (bus_knobs_g) */
static void bus_g_swap(void)
{
    uint32_t i;
    for (i = 0; fx.bus_g_ok && i < 5u; i++) {
        int16_t v = song.g[BUS_G[i]];
        song.g[BUS_G[i]] = fx.bus_g[i];
        fx.bus_g[i] = v;
    }
}

/* the send buses on the last block's sends (bus_take), into wet: this block's returns, one block late. Its input
 * is the last block's, so where in the block it runs changes nothing */
static AUDIO_RAM __attribute__((noinline)) void bus_run(uint32_t n)
{
#if C1_TIMED
    uint32_t ts = fm1_ticks();
#endif
    AUDIO_FAR(fx_buses_late)(fx.bus_d, fx.bus_r, wet, n, n);
#if C1_TIMED
    if (c1_t4_ok) {
        uint32_t d = fm1_ticks() - ts;
        if (d > 60000u)
            d = 60000u;
        bus_cost = (uint16_t)(bus_cost ? (bus_cost + d) / 2u : d);
    }
#endif
}

static AUDIO_RAM __attribute__((noinline)) void c1_parts(uint32_t arg)                      /* arg: the parts (bit k = part k) | C1_JOB_BUS | n << 8 */
{
    uint32_t i, k, n = arg >> 8;
    mixsum_t *sm = &mx[1];
#if C1_TIMED
    uint32_t tj = fm1_ticks();
#endif
    for (k = 0; k < NPART; k++)
        if (arg >> k & 1u) {
            for (i = 0; i < n; i++)
                c1_part.l[i] = c1_part.r[i] = c1_part.d[i] = c1_part.rv[i] = 0;
#if C1_TIMED
            uint32_t ts = fm1_ticks();
#endif
            AUDIO_FAR(mix_part)(&trk[k], n, &c1_part);
#if C1_TIMED
            {
                uint32_t d = fm1_ticks() - ts;
                c1_cost[k] = (uint16_t)(d > 60000u ? 60000u : d);
            }
#endif
            for (i = 0; i < n; i++) {
                sm->l[i] += c1_part.l[i];
                sm->r[i] += c1_part.r[i];
                sm->d[i] += c1_part.d[i];
                sm->rv[i] += c1_part.rv[i];
            }
            c1_done |= 1u << k;                         /* this part's sums are whole in mx[1] */
        }
    if (arg & C1_JOB_BUS) {
        bus_run(n);
        c1_bus_done = 1;
    }
#if C1_TIMED
    if (c1_t4_ok)
        c1_job_ticks += fm1_ticks() - tj;
#endif
}

/* core 1's second job (mix_block hands it over after the parts): the FX layer on the block before, while core 0 runs
 * the rest of the mix (THROW, the sends, TAPE, the master chain) */
static void c1_layer(uint32_t arg)                      /* arg: C1_JOB_PSLOT | n << 8 */
{
    uint32_t n = arg >> 8;
#if C1_TIMED
    uint32_t t0 = fm1_ticks(), ts = t0;
#endif
    perf_layer((arg & C1_JOB_PSLOT) ? 1u : 0u, n);
    c1_perf_done = 1;
#if C1_TIMED
    if (c1_t4_ok) {                                     /* the layer's own time (console: c1_layer_us; it runs beside
                                                         * the tail, not beside the parts) */
        uint32_t d = fm1_ticks() - ts;
        if (d > 60000u)
            d = 60000u;
        perf_cost = (uint16_t)(perf_cost ? (perf_cost + d) / 2u : d);
        c1_job_ticks += fm1_ticks() - t0;
    }
#endif
}

static uint32_t split_vage;                             /* vage at the last split: a voice younger started since */

/* which parts go to the second core: the split of the last block's costs that leaves the busier core the least (the
 * send buses ride with a split when bus_c1: core 1's side carries bus_cost; the FX layer is its own job beside the
 * tail, so it does not weigh here). None when that saves less than handing them over costs (c1_hand: estimates' units,
 * or measured ticks once c1_t4_ok). A measured part whose notes start this block weighs its peak instead: a fresh
 * FM6 note runs all six operators, many times its quiet last block.
 * Keep this per-block scheduler out of the audio interrupt's render loops (target_budget). */
static AUDIO_RAM __attribute__((noinline)) uint32_t mix_split(void)
{
    uint32_t m, i, k, best = 0, all = 0, lo, chor = 0, deep = 0, bw = 0, cost[NPART];
    for (i = 0; i < NTRK; i++)                      /* deep CHORUS as a shared send: its delay (up to 238) wraps into
                                                     * the swept line's window, where this block's reads saw the
                                                     * previous consumer's writes (ins_run_swept): that chain runs in
                                                     * part order, so no split (exact to DEP 107; oracle-tested) */
        if (AUDIO_FAR(ins_is_send)(&trk[i], INS_CHOR) && AUDIO_FAR(ins_mix_of)(&trk[i], INS_CHOR) != 0) {
            chor++;
            deep |= (uint32_t)AUDIO_FAR(ins_param_src)(&trk[i], INS_CHOR)->p[P_IHDEP] >= 108u;
        }
    if (chor >= 2u && deep)
        return 0;
    for (i = 0; i < NPART; i++) {
        cost[i] = AUDIO_FAR(part_w)(i);
        for (k = 0; c1_t4_ok && k < NVOICE; k++)
            if (trk[i].v[k].active && trk[i].v[k].age > split_vage && part_peak[i] > cost[i])
                cost[i] = part_peak[i];
        all += cost[i];
    }
    split_vage = vage;
#if C1_TIMED
    if (AUDIO_FAR(bus_c1)() && c1_t4_ok)
        bw = bus_cost;                                  /* core 1 runs the buses too (mix_block) */
#endif
    lo = all + bw;                                      /* no split: core 0 renders the parts and the buses */
    for (m = 1; m < (1u << NPART) - 1u; m++) {
        uint32_t a = 0, w;
        for (i = 0; i < NPART; i++)
            if (m >> i & 1u)
                a += cost[i];
        w = (a + bw > all - a ? a + bw : all - a) + c1_hand;
        if (w < lo) {
            lo = w;
            best = m;
        }
    }
    return best;
}

/* after the buses: the TAPE's SEND (a whole-mix pitch send) or MASTER's head. TEMPO OFF: MASTER's SPEED
 * is source-clock (voice pitch + beat_samples), so its head runs at 100 % and only colours the already-
 * slowed mix. TEMPO ON: SEND and MASTER both keep the dry at tempo and add the head's pitch by MIX. */
static __attribute__((noinline)) void tape_post(uint32_t n)
{
    uint32_t i;
    int32_t m = song.g[G_TAPEMODE], a = clamp(song.g[G_TMIX], 0, 127);
    if (m == TAPE_SEND) {
        tape_run(mix_l, mix_r, ins_dry_buf[0], ins_wet_buf[0], n);
        for (i = 0; i < n; i++) {
            mix_l[i] += wet[i];
            mix_r[i] += wet[i];
            wet[i] = 0;
        }
        tape_comp_delay(mix_l, mix_r, n);
        for (i = 0; i < n; i++) {
            mix_l[i] += (ins_dry_buf[0][i] * a) / 127;
            mix_r[i] += (ins_wet_buf[0][i] * a) / 127;
        }
    } else if (m == TAPE_MASTER && tape_head_on()) {
        tape_run(mix_l, mix_r, ins_dry_buf[1], ins_wet_buf[1], n);
        if (!tape_keep_time()) {
            for (i = 0; i < n; i++) {
                mix_l[i] = ins_dry_buf[1][i];
                mix_r[i] = ins_wet_buf[1][i];
            }
        } else {
            tape_comp_delay(mix_l, mix_r, n);
            for (i = 0; i < n; i++) {
                mix_l[i] += (ins_dry_buf[1][i] * a) / 127;
                mix_r[i] += (ins_wet_buf[1][i] * a) / 127;
            }
        }
    }
}

/* MASTER stages (EFFECTS USE AS = MASTER) -------------------------------------------------------
 * The owner track's EFFECTS order sets the chain's order. Inserts keep their per-track CHAIN / SEND and
 * add a private stereo instance here; DLY / REV / SLCR / TAPE are exclusive (their one bus state), so the
 * per-track routes are suppressed while they are MASTER. Mono shared buses blend as the mono difference:
 * the dry's stereo image stays, the wet replaces its centre. The two scratch lines are a part's, free once
 * the parts have rendered (TAPE MASTER's head uses the second pair, SEND's the first before this runs). */
#define master_mono (ins_dry_buf[0])
#define master_wet (ins_wet_buf[0])
static int master_any(void)
{
    uint32_t st;
    for (st = 0; st < FX_LIST_N; st++)
        if (fx_master_on(st))
            return 1;
    return 0;
}
static __attribute__((noinline)) void master_insert_run(track_t *owner, uint32_t st, uint32_t n)
{
    uint32_t ch, i;
    const track_t *src = (ins_is_send(owner, st)) ? (const track_t *)&fx_bus_trk : owner;
    int32_t tw = ins_mixq(ins_mix_of(owner, st));
    if (!tw && !ins_master_st[0][st].w && !ins_master_st[1][st].w)
        return;
    if (st == INS_DIST && (src->p[P_IDMODE] == IDM_OTT || src->p[P_IDMODE] == IDM_SQUASH)) {
        /* OTT and SQUASH are non-linear: one detector / shaper for the whole mix, not one per channel.
         * Run it once on the mono sum and add its difference to both, as the DLY / REV buses do, so the
         * dry's stereo image stays and the stage costs one call, not two. */
        for (i = 0; i < n; i++)
            master_mono[i] = (mix_l[i] + mix_r[i]) >> 1;
        ins_run_st(&ins_master_st[0][st], &ott_master, &ins_ctx[NTRK], src, master_mono, n, tw, st,
                   ins_master_lines[0], 0);
        for (i = 0; i < n; i++) {
            int32_t d = master_mono[i] - ((mix_l[i] + mix_r[i]) >> 1);
            mix_l[i] += d;
            mix_r[i] += d;
        }
        /* Mono path only advances the left fade. Keep the right in step so leaving OTT / SQUASH for another
         * DIST mode does not briefly apply a right-only wet transition from a stale .w. */
        ins_master_st[1][st].w = ins_master_st[0][st].w;
        return;
    }
    for (ch = 0; ch < 2u; ch++) {
        ins_st_t *run = &ins_master_st[ch][st];
        uint32_t wbase = ins_run_st(run, st == INS_DIST ? &ott_master : 0, &ins_ctx[NTRK + ch], src,
                                    ch ? mix_r : mix_l, n, tw, st, ins_master_lines[ch], ch);
        if (st == INS_FLANG || st == INS_CHOR)
            ins_win_put(ins_master_lines[ch][run->line_i & 1u], ins_win[ch][run->line_i & 1u], wbase, n);
    }
}
static __attribute__((noinline)) void master_dly_run(track_t *owner, uint32_t n)
{
    uint32_t i;
    int32_t amt = clamp(owner->p[P_DLY], 0, 127), g;
    for (i = 0; i < n; i++)
        master_mono[i] = (mix_l[i] + mix_r[i]) >> 1;
    dly_process(master_mono, master_wet, n, 32768);
    if (!amt)
        return;
    g = ins_mixq(amt);
    for (i = 0; i < n; i++) {
        int32_t d = mulq16(master_wet[i] - master_mono[i], (uint32_t)g << 1);
        mix_l[i] += d;
        mix_r[i] += d;
    }
}
static __attribute__((noinline)) void master_rev_run(track_t *owner, uint32_t n)
{
    uint32_t i;
    int32_t amt = clamp(owner->p[P_REV], 0, 127), g, rt;
    for (i = 0; i < n; i++)
        master_mono[i] = (mix_l[i] + mix_r[i]) >> 1;
    R = &rev_tank[0];
    rt = rev_rtype();
    R->hl.side = 0;
    for (i = 0; i < n; i++)
        master_wet[i] = 0;
    if (rt != R->rtype)
        rev_switch(master_mono, master_wet, n, rt);
    else
        rev_run((uint32_t)rt, master_mono, master_wet, n);
    if (!amt) {
        R->hl.side = 0;
        return;
    }
    g = ins_mixq(amt);
    for (i = 0; i < n; i++) {
        int32_t d = mulq16(master_wet[i] - master_mono[i], (uint32_t)g << 1);
        mix_l[i] += d;
        mix_r[i] += d;
    }
    if (R->hl.side) {                                /* HALL's stereo difference, scaled by REV MIX */
        for (i = 0; i < n; i++) {
            int32_t d = mulq15(R->hl.sd[i], g);
            mix_l[i] += d;
            mix_r[i] -= d;
        }
        R->hl.side = 0;                              /* rev_side_mix must not add it again */
    }
}
static __attribute__((noinline)) void master_slcr_run(track_t *owner, uint32_t n)
{
    slicer_master_run(owner, mix_l, mix_r, n);
}
static __attribute__((noinline)) void fx_master_run(uint32_t n)
{
    uint8_t ord[FX_LIST_N];
    uint32_t i, st;
    track_t *owner;
    int tape_post_now = song.g[G_TAPEMODE] == TAPE_MASTER && !fx_master_on(INS_TAPE);
    if (!master_any() && !tape_post_now)
        return;
    fx_list_get(&trk[fx_master_order_tr < NTRK ? fx_master_order_tr : 0u], ord);
    mod_bus_begin();                                 /* DLY / REV controls the parts' matrix moves */
    for (i = 0; i < FX_LIST_N; i++) {
        st = ord[i];
        if (st == INS_TAPE) {
            if (song.g[G_TAPEMODE] == TAPE_MASTER && tape_head_on())
                tape_post(n);                        /* WOW / DROP (and ON's SPEED pitch) at TAPE's place */
            continue;
        }
        if (!fx_master_on(st))
            continue;
        owner = &trk[fx_master_tr[st] - 1u];
        if (st < INS_N)
            master_insert_run(owner, st, n);
        else if (st == INS_DLY)
            master_dly_run(owner, n);
        else if (st == INS_REV)
            master_rev_run(owner, n);
        else if (st == INS_SLCR)
            master_slcr_run(owner, n);
    }
    mod_bus_end();
}

static void mix_block(int32_t *out, uint32_t n)
{
    uint32_t i;
    int perf, b1, ljob;
    mod_bus_n = 0;
    for (i = 0; i < n; i++)
        send_d[i] = send_r[i] = mix_l[i] = mix_r[i] = 0;
    tape_begin((uint32_t)song.g[G_TAPEMODE]);
    tape_pre();
    slicer_block();                                     /* shared SEND bus: one clock advance this block */
    ins_bus_block();                                    /* shared insert SEND DSP */
    seq_transport(n);                                   /* a start resets the lane clock before its MIDI effects */
    pfx_block(n, (perf_kill ? 0u : (perf_held | perf_latched) & ~PF_MUTE));
    events_rest(n);
    clip_eff = song.g[G_CLIP];                          /* (JIANT) CLIP / PNCH for this block */
    pnch_eff = song.g[G_PUNCH];
    master_begin();
    AUDIO_FAR(duck_block)();
    perf = AUDIO_FAR(perf_begin)(n);                    /* the FX hold layer at work (perform.c) */
    rev_tank[0].hl.side = rev_tank[1].hl.side = 0;      /* HALL sides set this block by insert / send */
    for (i = 0; i < NTRK; i++)                          /* every part's copy of the bus settings (core.h bus_knobs) */
        bus_knobs_g(&trk[i]);
    b1 = AUDIO_FAR(bus_c1)();
    if (b1)
        bus_g_swap();                                   /* the buses' settings in, for either core */
    {   /* the parts: some on the second core, into its own sums (mx[1]), and its send buses after them */
        uint32_t m = C1_ON() ? AUDIO_FAR(mix_split)() : 0u;
#ifdef C1_SPLIT
        if (m)                                         /* host splits cannot bypass the shared-chorus safety gate */
            m = C1_SPLIT() & ((1u << NPART) - 1u);
#endif
        ins_bus_parallel = m != 0;
        c1_bus_done = 0;
        if (m) {
            c1_done = 0;
            for (i = 0; i < n; i++)                    /* rejected jobs never enter c1_parts */
                mx[1].l[i] = mx[1].r[i] = mx[1].d[i] = mx[1].rv[i] = 0;
            if (!C1_RUN(c1_parts, m | (b1 ? C1_JOB_BUS : 0u) | n << 8))   /* the buses ride with a split */
                m = 0;
        }
        if (!m) {
            ins_bus_parallel = 0;
            memset(ins_bus_driver, 0xFF, sizeof ins_bus_driver);
        }
        c1_blocks += m != 0;
        for (i = 0; i < NPART; i++)
            if (!(m >> i & 1u)) {
#if C1_TIMED
                uint32_t ts = fm1_ticks();
#endif
                AUDIO_FAR(mix_part)(&trk[i], n, &mx[0]);
#if C1_TIMED
                part_ticks(i, fm1_ticks() - ts);
#endif
            }
        if (m) {
            const mixsum_t *sm = &mx[1];
            if (C1_WAIT()) {                            /* it stopped answering (held from now on) */
                uint32_t left = m & ~c1_done;           /* the parts whose sums never landed: this core renders them
                                                         * (the one cut mid-part advances its state twice: one block's
                                                         * artifact, not a dropout) */
                for (i = 0; i < NPART; i++)
                    if (left >> i & 1u) {
#if C1_TIMED
                        uint32_t ts = fm1_ticks();
#endif
                        AUDIO_FAR(mix_part)(&trk[i], n, &mx[0]);
#if C1_TIMED
                        part_ticks(i, fm1_ticks() - ts);
#endif
                    }
            }
#if C1_TIMED
            if (c1_t4_ok)                               /* the handed parts: their own render, as core 1 timed it */
                for (i = 0; i < NPART; i++)
                    if ((m >> i & 1u) && (c1_done >> i & 1u))
                        part_ticks(i, c1_cost[i]);
#endif
            for (i = 0; i < n; i++) {
                mix_l[i] += sm->l[i];
                mix_r[i] += sm->r[i];
                send_d[i] += sm->d[i];
                send_r[i] += sm->rv[i];
            }
        }
    }
    if (!b1)
        bus_g_swap();                                   /* (a CHAIN owner's knobs are its own until here) */
    if (!c1_bus_done)                                   /* the last block's sends -> this block's wet, unless core 1
                                                         * ran them: no split, a CHAIN owner, or its job was cut */
        AUDIO_FAR(bus_run)(n);
    bus_g_swap();                                       /* the knobs back */
    if (ins_bus_parallel)
        ins_bus_join(n);                                /* the shared SEND state's run and line windows */
    for (i = 0; i < NPART; i++)                         /* the LFOs' blocks, part by part (voice.c) */
        track_lfo_end(&trk[i]);
    if (pfx_any)
        pfx_end();                                      /* (DEC- / DEC+ / ATK+ params back) */
    /* the FX layer: its own job on core 1, beside this core's rest of the tail (THROW, the sends, TAPE, the master
     * chain); its input is the block before, so it touches nothing here. After the LFOs' S&H (track_lfo_end draws the
     * shared generator) and the keys. Without a second core, or with nothing to do, this core runs it below */
    ljob = 0;
    c1_perf_done = 1;
    if (perf_pipe.run[perf_pipe_w ^ 1u]) {
        c1_perf_done = 0;
        if (C1_ON() && C1_RUN(c1_layer, ((perf_pipe_w ^ 1u) ? C1_JOB_PSLOT : 0u) | n << 8))
            ljob = 1;
    }
    if (perf)
        perf_pre(mix_l, mix_r, send_d, send_r, n);
    bus_take(n);                                        /* this block's sends: the next block's buses */
    for (i = 0; i < n; i++) {                           /* the bus returns join the mix before MASTER */
        mix_l[i] += wet[i];
        mix_r[i] += wet[i];
        wet[i] = 0;
    }
    if (rev_tank[0].hl.side || rev_tank[1].hl.side)
        rev_side_mix(mix_l, mix_r, n);                  /* HALL: stereo (either tank) */
    if (song.g[G_TAPEMODE] == TAPE_SEND && song.g[G_TMIX] > 0)
        tape_post(n);                                  /* SEND at 0: the old dry/wet path, untouched */
    fx_master_run(n);                                  /* MASTER stages, in the owner's EFFECTS order */
    if (rev_tank[0].hl.side || rev_tank[1].hl.side)
        rev_side_mix(mix_l, mix_r, n);                  /* HALL from a MASTER reverb */
    if (clip_g)
        clip_block(n);
    if (scope_mix)
        scope_take_mix(n);
    if (ljob && C1_WAIT())                              /* it stopped answering (held from now on): this core runs the
                                                         * layer itself (one cut mid-layer advances its state twice: one
                                                         * block's artifact, as the buses') */
        c1_perf_done = 0;
    if (!c1_perf_done)
        perf_layer(perf_pipe_w ^ 1u, n);
    perf_take(n, perf);                                 /* this block's mix, after CLIP and MASTER's level: the layer's
                                                         * input, staged for the next block */
    perf_out(n, out);                                   /* the previous block's, through the layer and master_out */
    perf_pipe_w ^= 1u;
}
