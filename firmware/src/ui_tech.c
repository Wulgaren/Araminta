/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments
 * Araminta: technical graphs for FX pages (after JIANT FM's ui_tech.c). Flat theme tokens only
 * (T_THEME / T_MID / T_DIM / T_RAISE / T_TEXT / T_ACCENT) — no thermal heat_col.
 *   DISTORT  transfer curve by TYPE + DRIVE; TONE as a low-pass response
 *   FILTER   frequency response by TYPE / CUT / RES
 *   CRUSH    bit staircase + hold steps; LPF corner
 *   PHASER   the live frequency response: two notches sweeping (RATE / DEPTH / FDBK / MIX)
 *   FLANGER  the live frequency response: the comb opening and closing (RATE / DEPTH / MIX)
 *   CHORUS   three modulated delay taps (JIANT chorus graph; insert RATE / DEPTH)
 *   DELAY    echo impulse train (MIX / FDBK / COLR); playhead while playing
 *   GRAIN    (DELAY) the grains over the last second (SIZE / DENS / SPRD / MIX), moving with sound
 *   REVERB   impulse response by TYPE (ROOM / SPRING / HALL / SHIMR / CLOUD)
 *   MASTER   CLIP curve, PUNCH envelope, DUCK meter */
#define TK_X0 PANEL_X0
#define TK_X1 (PANEL_X0 + PANEL_W)
#define TK_Y0 8
#define TK_Y1 112

static int32_t tk_sin(uint32_t ang) { return sine_i(ang << 16); }   /* Q15; ang = 16-bit turn */

/* scope peak 0..256, slewed (once a frame) */
static int32_t tk_energy(void)
{
    static int32_t e;
    static uint32_t fr = 0xFFFFFFFFu;
    uint32_t w = scope_w, i;
    int32_t pk = 0, v;
    if (fr == ui.frame)
        return e;
    fr = ui.frame;
    for (i = 1; i <= 256u; i += 2u) {
        v = scope_buf[(w - i) & (SCOPE_N - 1u)];
        if (v < 0) v = -v;
        if (v > pk) pk = v;
    }
    v = pk * 256 / 12000;
    if (v > 256) v = 256;
    e += v > e ? (v - e) * 3 / 4 : (v - e - 5) / 6;    /* (rounded down: silence reaches 0) */
    return e;
}

static int32_t tk(uint32_t c)
{
    int16_t *vp;
    const param_desc_t *d = page_desc(cur_page(), c, &vp);
    int32_t r = d && d->label && d->label[0] != '-' ? RATIO(d, enum_rank(d, *vp)) : -1;
    return r < 0 ? 500 : r;
}

static void tk_axes(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    cv_rect(x0, y1, x1 - x0, 1, T_RAISE);
    cv_rect(x0, y0, 1, y1 - y0, T_RAISE);
    cv_rect(x1 - 4, y0, 5, 1, T_RAISE);
    cv_rect(x1, y0, 1, 5, T_RAISE);
}

static void tk_dot(int32_t x, int32_t y) { cv_rrect(x - 3, y - 3, 7, 7, 3, T_TEXT, T_SURF); }

/* DIST: in -> out matching fx.c ins_shape / ins_run_dist gain. The values are the cards' (params.c page_desc):
 * with the stage on SEND they live on the bus (fx.c fx_target_ptr), and MASTER beside it keeps the send bit. */
static int32_t tk_dist_y(uint32_t mode, int32_t x, int32_t g)
{
    int32_t v = ((x >> 3) * g) >> 9;
    return ins_shape(mode, v, 0, (uint32_t)g) * 32767 / 26000;
}

/* the corner curve across the axes: flat up to fc, then a parabola down (DIST's TONE, CRUSH's LPF) */
static void tech_corner(int32_t y0, int32_t s, int32_t fc, int32_t top, int32_t curve)
{
    int32_t fx = 140, fw = 82, f, py;
    tk_axes(fx, y0 + top, fx + fw, y0 + s);
    py = y0 + top + 4;
    for (f = 0; f <= fw; f++) {
        int32_t r = fx + f <= fc ? 0 : (fx + f - fc) * (fx + f - fc) / curve;
        int32_t y = clamp(y0 + top + 4 + r, y0 + top + 4, y0 + s);
        if (f)
            cv_line_t(fx + f - 1, py, fx + f, y, T_MID, 2);
        py = y;
    }
}

static void tech_dist(const track_t *t)
{
    int32_t d = *fx_target_ptr(t, P_DIST), i, py = 0, x0 = 22, y0 = TK_Y0, s = 100, cx = x0 + s / 2;
    int32_t cy = y0 + s / 2, en = tk_energy(), tone = *fx_target_ptr(t, P_ED_FX);
    uint32_t mode = (uint32_t)clamp(*fx_target_ptr(t, P_IDMODE), 0, IDM_N - 1);
    int32_t g = 4096 + ((d * d * 3) >> INS_GSH[mode]);
    tk_axes(x0, y0, x0 + s, y0 + s);
    cv_rect(x0, cy, s, 1, T_LINE);
    cv_rect(cx, y0, 1, s, T_LINE);
    for (i = 0; i <= s; i += 4)
        cv_rect(x0 + i, y0 + s - i, 1, 1, T_DIM);
    for (i = 0; i <= s; i++) {
        int32_t x = (i - s / 2) * 131072 / (s / 2), y = cy - tk_dist_y(mode, x, g) * (s / 2) / 32767;
        y = clamp(y, y0, y0 + s);
        if (i)
            cv_line_t(x0 + i - 1, py, x0 + i, y, T_THEME, 2);
        py = y;
    }
    if (en > 2) {
        int32_t xi = s / 2 + en * (s / 2) / 256;
        tk_dot(x0 + xi, clamp(cy - tk_dist_y(mode, en * 512, g) * (s / 2) / 32767, y0, y0 + s));
    }
    {   /* TONE: low-pass corner from drive-linked cutoff + P_ED_FX (fx.c ins_run_dist) */
        int32_t k = clamp(32000 - (d >> INS_DK[mode]) * 380 + tone * 300, 2500, 32767), fx = 140, fw = 82;
        tech_corner(y0, s, fx + 8 + (k - 2500) * (fw - 34) / 30267, 30, 6);
    }
}

/* OTT (DIST MODE): the mid band's static curve, rising toward its target and limited above it */
static void tech_ott(int32_t d)
{
    int32_t i, py = 0, x0 = 22, y0 = TK_Y0, s = 100;
    tk_axes(x0, y0, x0 + s, y0 + s);
    for (i = 0; i <= s; i++)
        cv_rect(x0 + i, y0 + s - i, 1, 1, T_DIM);          /* 1:1 reference */
    for (i = 0; i <= s; i++) {
        int32_t e = i * 65535 / s, out, y;
        /* the detector's power scale: Q25 of (band sample / 8192)^2 */
        int32_t g = ott_gain(OTT_E_MID_Q8, (int32_t)(((uint32_t)e * (uint32_t)e) >> 1), ott_dq(d));
        out = ott_apply(e, g);
        out = out > 65535 ? 65535 : out;
        y = y0 + s - out * (s - 1) / 65535;
        if (i)
            cv_line_t(x0 + i - 1, py, x0 + i, y, T_THEME, 2);
        py = y;
    }
}

/* SQUASH (DIST MODE): V15 drive, asinh soft clip and final tanh, with the tone shelves' tilt */
static int32_t tk_squash_y(int32_t x, int32_t g, int32_t og)
{
    int32_t u = mulq12(clamp(x, -32767, 32767) >> 1, g), a = u < 0 ? -u : u, off, idx, frac, sh, last, v, q;
    const int16_t *tab;
    if (a > 16 * 65536 - 1) a = 16 * 65536 - 1;
    if (a < 65536) { tab = V15_ASINH0; off = a; sh = 8; last = 256; }
    else if (a < 262144) { tab = V15_ASINH1; off = a - 65536; sh = 12; last = 48; }
    else { tab = V15_ASINH2; off = a - 262144; sh = 14; last = 48; }
    idx = off >> sh;
    frac = off & ((1 << sh) - 1);
    if (idx >= last) v = tab[last];
    else v = tab[idx] + (((tab[idx + 1] - tab[idx]) * frac) >> sh);
    if (u < 0) v = -v;
    a = v < 0 ? -v : v;
    idx = a >> 8;
    frac = a & 255;
    if (idx >= 256) q = V15_TANH[256];
    else q = V15_TANH[idx] + (((V15_TANH[idx + 1] - V15_TANH[idx]) * frac) >> 8);
    if (v < 0) q = -q;
    return mulq12(q, og);
}
static void tech_squash(const track_t *t)
{
    int32_t d = clamp(*fx_target_ptr(t, P_DIST), 0, 127);
    int32_t tone = clamp(*fx_target_ptr(t, P_ED_FX), -64, 63);
    int32_t g = (int32_t)V15_G[d], og = (int32_t)V15_OUT[d];
    int32_t i, py = 0, x0 = 22, y0 = TK_Y0, s = 100, cy = y0 + s / 2, en = tk_energy();
    tk_axes(x0, y0, x0 + s, y0 + s);
    cv_rect(x0, cy, s, 1, T_LINE);
    cv_rect(x0 + s / 2, y0, 1, s, T_LINE);
    for (i = 0; i <= s; i++) {
        int32_t x = (i - s / 2) * 32767 / (s / 2);    /* same quotient; *65534/s makes JieLi load -3276700 = 0xFFCE0064 (build.py ROM check) */
        int32_t y = clamp(cy - clamp(tk_squash_y(x, g, og), -32767, 32767) * (s / 2) / 32767, y0, y0 + s);
        if (i)
            cv_line_t(x0 + i - 1, py, x0 + i, y, T_THEME, 2);
        py = y;
    }
    if (en > 2) {
        int32_t xi = s / 2 + en * (s / 2) / 256;
        tk_dot(x0 + xi, clamp(cy - clamp(tk_squash_y(en * 128, g, og), -32767, 32767) * (s / 2) / 32767,
                              y0, y0 + s));
    }
    {   /* TONE: high shelf +db, low shelf -db */
        int32_t fx = 140, fw = 82, top = y0 + 20, bot = y0 + s, mid = (top + bot) / 2;
        int32_t db = tone * 3 / 16, yl = mid + db * (bot - top) / 24, yr = mid - db * (bot - top) / 24;
        tk_axes(fx, top, fx + fw, bot);
        cv_rect(fx, mid, fw, 1, T_RAISE);
        cv_line_t(fx, clamp(yl, top, bot), fx + fw, clamp(yr, top, bot), T_THEME, 2);
    }
}

/* FILTER insert: TYPE response across the panel, CUT under the peak, RES the Q */
static void tech_filter(const track_t *t)
{
    uint32_t ft = (uint32_t)clamp(*fx_target_ptr(t, P_IFTYPE), 0, IFT_N - 1);
    int32_t cut = *fx_target_ptr(t, P_IFCUT), res = *fx_target_ptr(t, P_IFRES), x0 = TK_X0 + 6, w = PANEL_W - 12, base = TK_Y1 - 4, top = TK_Y0 + 4;
    int32_t cx = x0 + 8 + cut * (w - 16) / 127, i, py = 0, q = 8 + res * 40 / 127;
    tk_axes(x0, top, x0 + w, base);
    cv_rect(cx, top, 1, base - top, T_DIM);
    for (i = 0; i <= w; i++) {
        int32_t x = x0 + i, df = i - (cx - x0), y, mag;
        if (ft == IFT_COMB) {
            int32_t tooth = (df * 8 / (8 + cut / 16)) % 28;
            tooth = tooth < 0 ? -tooth : tooth;
            mag = 900 - tooth * tooth * 2 + res * 2;
        } else if (ft == IFT_LP) {
            mag = df < 0 ? 1000 : 1000 - df * df / (6 + (127 - res) / 4);
        } else if (ft == IFT_HP) {
            mag = df > 0 ? 1000 : 1000 - df * df / (6 + (127 - res) / 4);
        } else {                                        /* BP */
            mag = 1000 - df * df / (2 + q / 4);
        }
        mag = clamp(mag, 0, 1100);
        y = base - mag * (base - top - 4) / 1100;
        if (i)
            cv_line_t(x - 1, py, x, y, T_THEME, 2);
        py = y;
    }
}

/* CRUSH: staircase transfer from BITS; hold marks from RATE; LPF corner */
static void tech_crush(const track_t *t)
{
    uint32_t sh = ins_bits_sh(*fx_target_ptr(t, P_ICBITS)), steps = sh > 14u ? 2u : 1u << (15u - sh);
    int32_t i, py = 0, x0 = 22, y0 = TK_Y0, s = 100, cy = y0 + s / 2,
            hold = 1 + (*fx_target_ptr(t, P_ICRATE) >> 3);
    int32_t lpf = *fx_target_ptr(t, P_ICLPF);
    tk_axes(x0, y0, x0 + s, y0 + s);
    cv_rect(x0, cy, s, 1, T_LINE);
    for (i = 0; i <= s; i++) {
        int32_t x = (i - s / 2) * 32767 / (s / 2), q, y;
        if (steps < 2u) q = x;
        else {
            int32_t cell = 65536 / (int32_t)steps;
            q = (x / cell) * cell;
        }
        y = clamp(cy - q * (s / 2) / 32767, y0, y0 + s);
        if (i)
            cv_line_t(x0 + i - 1, py, x0 + i, y, T_THEME, 2);
        py = y;
    }
    for (i = 0; i < 8; i++) {                          /* hold: sample period as ticks */
        int32_t x = 140 + i * (hold + 2);
        if (x > TK_X1 - 8) break;
        cv_rect(x, y0 + 20, 2, 20 + (i & 1) * 10, i < 4 ? T_THEME : T_MID);
    }
    {   /* LPF corner */
        int32_t fx = 140, fw = 82;
        tech_corner(y0, s, fx + 8 + lpf * (fw - 20) / 127, 50, 8);
    }
}

/* PHASER / FLANGER: the response fx.c ins_run_swept has at this moment of its LFO. Both are
 * (1 - k) + k e / (1 - g f), k = MIX / 2, g the feedback, e a pure phase turn: four all-pass stages round the break
 * (PHASER, 24 px an octave from 37.5 Hz) or the line's delay (FLANGER, linear to FS / 12). f is e again, in
 * PHASER a sample later. */
#define SW_X0 12
#define SW_W 216

/* the sweep's place at LFO phase ph: PHASER the break (0..65535 = 150 Hz * 2^(0..5)), FLANGER the turn per px (Q32) */
static uint32_t swept_place(uint32_t st, int32_t dep, uint32_t ph)
{
    if (st == INS_PHASR)
        return (uint32_t)(32768 + ((int32_t)pf_tri(ph) - 32768) * dep / 127);
    /* Q16 samples * 65536 / (12 * SW_W) */
    return swept_delay(0, ph, 0, (uint32_t)dep * 516u) / 32u * 809u;
}

/* where that place shows: PHASER the break, FLANGER the first notch */
static int32_t swept_px(uint32_t st, uint32_t place)
{
    return SW_X0 + (int32_t)(st == INS_PHASR ? 48u + (place * 15u >> 13) : 0x80000000u / place);
}

/* e's angle at column i (Q32 turns) */
static uint32_t swept_turn(uint32_t st, uint32_t place, int32_t i)
{
    /* 2 atan(2^(n / 2)), Q16 turns: one all-pass stage n half octaves over its break */
    static const uint16_t AP[13] = {16384, 19929, 23096, 25679, 27658, 29118, 30174, 30929, 31466, 31847, 32117, 32308,
                                    32443};
    int32_t o, a, v;
    if (st != INS_PHASR)
        return place * (uint32_t)i;
    o = i * 32 / 3 - 512 - (int32_t)(place * 5u >> 8);          /* octaves from the break, Q8 */
    a = clamp(o < 0 ? -o : o, 0, 1535);
    v = AP[a >> 7] + (((AP[(a >> 7) + 1] - AP[a >> 7]) * (a & 127)) >> 7);
    return (uint32_t)(o < 0 ? 32768 - v : v) << 18;             /* four stages */
}

/* the gain (Q8) where e and f are turned by these angles; k, g Q12 */
static int32_t swept_gain(uint32_t e, uint32_t f, int32_t k, int32_t g)
{
    int32_t fc = g * (sine_i(f + 0x40000000u) >> 3) >> 12, fs = g * (sine_i(f) >> 3) >> 12, dry = 4096 - k;
    int32_t re = dry + ((k * (sine_i(e + 0x40000000u) >> 3) - dry * fc) >> 12);
    int32_t im = (k * (sine_i(e) >> 3) - dry * fs) >> 12, dr = 4096 - fc;
    return (int32_t)isqrt32(((uint32_t)(re * re + im * im) << 6) / ((uint32_t)(dr * dr + fs * fs) >> 10));
}

/* the stage's LFO phase, the audio's own; RATE still shows while the stage rests: it runs on from there */
static uint32_t swept_phase(const track_t *t, uint32_t st, int32_t rate)
{
    static uint32_t ph, seen, ms;
    uint32_t tr = ins_is_send(t, st) ? ins_bus_tr(st) : (uint32_t)(t - trk) % NTRK;
    uint32_t live = fx_master_on(st) ? ins_master_st[0][st].ph : ins_st[tr][st].ph, dt = fm1_ms - ms;
    ms += dt;
    if (live != seen)
        ph = seen = live;
    else
        ph += LFO_INC[clamp(rate, 0, 127)] / 8u * 11u * dt;     /* FS / CTL = 1.378 steps a ms */
    return ph;
}

/* the response as it sweeps, the fully wet one DIM behind it; below, the LFO's range (DEPTH) and its place now */
static void tech_swept(const track_t *t, uint32_t st, int32_t rate, int32_t dep, int32_t g)
{
    int32_t top = TK_Y0, base = TK_Y1 - 14, k = ins_mixq(ins_mix_of(t, st)) >> 4, i, py = 0, pw = 0;
    uint32_t place = swept_place(st, dep, swept_phase(t, st, rate));
    int32_t a = swept_px(st, swept_place(st, dep, 0)), b = swept_px(st, swept_place(st, dep, 0x7FFFFFFFu));
    int32_t lo = a < b ? a : b, hi = a < b ? b : a;
    uint32_t z = st == INS_PHASR ? 3652171u : 0u;               /* a sample's turn at the column: 37.5 Hz / FS .. */
    for (i = 0; i <= SW_W; i++) {
        uint32_t e = swept_turn(st, place, i), f = e + z;
        int32_t x = SW_X0 + i, y = base - swept_gain(e, f, k, g) * (base - top) / 560;
        int32_t w = base - swept_gain(e, f, 2048, g) * (base - top) / 560;
        cv_rect(x, y, 1, base - y, T_RAISE);
        if (i) {
            cv_line(x - 1, pw, x, w, T_DIM);
            cv_line_t(x - 1, py, x, y, T_THEME, 2);
        }
        py = y;
        pw = w;
        z += (uint32_t)(((uint64_t)z * 1920u) >> 16);           /* .. * 2^(1 / 24) a column */
    }
    cv_rect(SW_X0, base, SW_W + 1, 1, T_LINE);
    cv_rect(lo, TK_Y1 - 6, hi - lo + 1, 3, T_MID);
    tk_dot(swept_px(st, place), TK_Y1 - 5);
}

/* CHOR (insert): JIANT chorus — three taps a third apart, travelling with the LFO */
static void tech_chor(const track_t *t)
{
    int32_t rate = tk(0), depth = tk(1), x0 = TK_X0 + 6, w = PANEL_W - 12, mid = (TK_Y0 + TK_Y1) / 2, k, i;
    int32_t spread = 64;                                /* insert has no STER; mono fan as JIANT default */
    uint32_t ph = swept_phase(t, INS_CHOR, *fx_target_ptr(t, P_IHRATE)) >> 16;
    cv_rect(x0, mid, w, 1, T_RAISE);
    for (k = 0; k < 3; k++) {
        int32_t py = mid, off = (k - 1) * spread * 9 / 64;
        for (i = 0; i <= w; i++) {
            int32_t y = mid - off - ((tk_sin((uint32_t)(i * (60 + rate / 4)) + ph + (uint32_t)(k * 21845 * spread / 64)) *
                                      depth / 1000 * 30) >> 15) * (spread + 64) / 128;
            y = clamp(y, TK_Y0, TK_Y1);
            if (i)
                cv_line_t(x0 + i - 1, py, x0 + i, y, k ? T_MID : T_THEME, k ? 1 : 2);
            py = y;
        }
    }
}

/* DELAY in GRAIN mode, by fx.c dly_grain's rates: the last second's grains, now at the right. A grain is as long as SIZE,
 * as thick as MIX and as high as the place it reads (SPRD scatters it round 300 ms back); a tick marks each start
 * (DENS, held to what the pool of DG_NG can play). */
static void tech_grain(void)
{
    static uint32_t pos, ms;                            /* grains started, Q16 */
    int32_t x0 = TK_X0 + 6, x1 = x0 + PANEL_W - 12, base = TK_Y1 - 4, mid = (TK_Y0 + base) / 2 - 3;
    int32_t sprd = clamp(song.g[G_DGSPRD], 0, 127), thick = 1 + clamp(TSEL->p[P_DLY], 0, 127) * 4 / 127;
    uint32_t len = (17290u * exp2_neg((127u - (uint32_t)clamp(song.g[G_DGSIZE], 0, 127)) * 65536u / 24u)) >> 15;
    uint32_t iv = (44100u * exp2_neg((uint32_t)clamp(song.g[G_DGDENS], 0, 127) * 10u * 65536u / 192u)) >> 15;
    uint32_t dt = fm1_ms - ms, k, n, px = (uint32_t)FS / (uint32_t)(x1 - x0);   /* samples a column */
    int32_t w = (int32_t)(len / px) + 2, i;
    ms += dt;
    if (iv < len / DG_NG)
        iv = len / DG_NG;
    if (tk_energy() > 2)
        pos += (dt < 1000u ? dt : 1000u) * 2890137u / iv;       /* 44.1 samples a ms, Q16 */
    tk_axes(x0, TK_Y0, x1, base);
    n = ((uint32_t)FS + len) / iv + 3u;
    for (k = 0; k < n; k++) {
        uint32_t id = (pos >> 16) + 1u - k, h = (id + 1u) * 2654435761u;
        int32_t age = (int32_t)(k << 16) - 65536 + (int32_t)(pos & 0xFFFFu) + ((int32_t)(h >> 16) - 32768) * sprd / 127;
        int32_t x, y;
        uint16_t c;
        h = (h ^ h >> 15) * 2246822519u;
        if (age < 0)
            continue;                                   /* still to start */
        x = x1 - (int32_t)((((uint32_t)age >> 8) * iv >> 8) / px);
        y = mid + ((int32_t)(h >> 16) - 32768) * sprd / 127 * 38 / 32768;
        c = x > x1 - 70 ? T_THEME : x > x1 - 140 ? T_MID : T_DIM;
        for (i = 0; i < w; i++) {                       /* its window, a parabola */
            int32_t e = thick * 4 * i * (w - 1 - i) / ((w - 1) * (w - 1));
            if (x + i > x0 && x + i <= x1)
                cv_rect(x + i, y - e, 1, 2 * e + 1, c);
        }
        if (x > x0)
            cv_rect(x, base - 5, 1, 5, c);
    }
}

/* DLY: echoes as an impulse train */
static void tech_dly(void)
{
    int32_t time = (int32_t)delay_samples(), fbv = song.g[G_DFDBK], amp = TSEL->p[P_DLY] * 1000 / 127, n;
    int32_t fb = fbv >= DFDBK_INF ? 32768 : fbv * 230;
    int32_t x0 = TK_X0 + 6, w = PANEL_W - 12, base = TK_Y1 - 4, h = 88, tone = song.g[G_DCOLOR] - 64;
    tk_axes(x0, TK_Y0, x0 + w, base);
    cv_rect(x0, base - h, 3, h, T_TEXT);
    for (n = 1; n <= 6 && amp > 4; n++) {
        int32_t x = x0 + n * w / 7, bh = amp * h / 1000;
        uint16_t col = tone * n > 40 ? T_THEME : tone * n < -40 ? T_DIM : T_MID;
        cv_rect(x - 2, base - bh, 4, bh, col);
        /* the delay's loop gain: FDBK 0..120 is 0 .. 0.84; INF holds, FBLP is the limited loop (fx.c) */
        amp = amp * fb / 32768;
    }
    if (song.playing && time > 0) {
        uint32_t span = (uint32_t)time * 7u / ((uint32_t)FS / 1000u);
        int32_t x;
        if (!span) span = 1;
        x = x0 + (int32_t)((fm1_ms % span) * (uint32_t)w / span);
        cv_rect(x, TK_Y0, 1, base - TK_Y0, T_ACCENT);
    }
}

/* REVERB: IR by the page's TYPE (SEND or CHAIN via page_desc) */
static void tech_rev(void)
{
    int16_t *vp;
    int32_t ty, size, damp;
    int32_t x0 = TK_X0 + 6, w = PANEL_W - 12, base = TK_Y1 - 4, h = 92, len, i;
    page_desc(cur_page(), 0, &vp); ty = vp ? *vp : song.g[G_RTYPE];
    page_desc(cur_page(), 1, &vp); size = vp ? *vp : song.g[G_RSIZE];
    page_desc(cur_page(), 2, &vp); damp = vp ? *vp : song.g[G_RDAMP];
    ty = (uint32_t)ty <= 4u ? ty : 0;
    len = 40 + size * (w - 50) / 127;
    tk_axes(x0, TK_Y0, x0 + w, base);
    if (ty == 4) {                                      /* CLOUD: grain swarm, drifting with sound; 127 holds it */
        static uint32_t fr;
        int32_t gsize = size >= 127 ? 126 : size;       /* (the last normal SIZE, held) */
        int32_t cy = (TK_Y0 + base) / 2, nd = 24 + gsize / 3;
        int32_t spread = 40 + gsize * (w - 40) / 127;
        fr += size < 127 && tk_energy() > 2;
        for (i = 0; i < nd; i++) {
            uint32_t hsh = (uint32_t)(i + 1) * 2654435761u, sp = 1u + (hsh >> 28);
            int32_t dx = (int32_t)(((hsh >> 8) + (fr * sp >> 3)) % (uint32_t)(spread > 1 ? spread : 1));
            int32_t gx = x0 + w - 6 - dx, wob = (tk_sin((hsh >> 6) + fr * 900u) * 4) >> 15;
            int32_t gy = cy + (int32_t)((hsh >> 4) % 13u) - 6 + wob - damp / 8;
            int32_t fade = spread ? 1000 - dx * 1000 / spread : 1000;
            uint16_t c = fade > 600 ? T_THEME : fade > 250 ? T_MID : T_DIM;
            if (gy > TK_Y0 + 1 && gy < base - 2)
                cv_rect(gx, gy, 2, 2, c);
        }
        if (size >= 127)
            cv_text(x0 + w / 2 - 18, TK_Y0 + 6, &AF_S, "FREEZE", T_ACCENT);
        return;
    }
    cv_rect(x0, base - h, 3, h, T_TEXT);
    for (i = 0; i < len && x0 + 6 + i < x0 + w; i += 2) {
        int32_t env = 1000 - i * 1000 / len, r = (int32_t)(((uint32_t)(i + 7) * 2654435761u) >> 22) % 1000;
        int32_t bh = env * (400 + r * 6 / 10) / 1000 * h / 1000;
        uint16_t c = env > 700 ? T_THEME : env > 350 ? T_MID : T_DIM;
        if (ty == 1)                                    /* SPRING: chirp */
            bh = bh * (600 + (tk_sin((uint32_t)(i * i * 9)) >> 6) * 400 / 512) / 1000;
        if (ty == 2)                                    /* HALL: denser (shorter gaps look fuller) */
            bh = bh * (850 + (r & 150)) / 1000;
        bh = bh - i * damp / (len * 4 + 1);
        if (bh > 0)
            cv_rect(x0 + 6 + i, base - bh, 1, bh, c);
        if (ty == 3 && i % 6 == 0 && bh > 4) {          /* SHIMR: octave sparks over the tail */
            int32_t sy = base - bh - 6 - (i * 7 % 23);
            if (sy > TK_Y0 && sy < base - 2)
                cv_rect(x0 + 6 + i, sy, 2, 2, T_ACCENT);
        }
    }
}

/* MASTER (GLO): CLIP curve, PUNCH shape, DUCK meter */
static void tech_master(void)
{
    int32_t clip = song.g[G_CLIP], g = 1024 + clip * 31, i, py = 0, x0 = 22, y0 = TK_Y0, s = 100, cy = y0 + s / 2;
    int32_t en = tk_energy(), punch = song.g[G_PUNCH], duck = song.g[G_DUCK];
    tk_axes(x0, y0, x0 + s, y0 + s);
    cv_rect(x0, cy, s, 1, T_LINE);
    for (i = 0; i <= s; i++) {
        int32_t x = (i - s / 2) * 32767 / (s / 2), y = cy - softclip(x * g >> 10) * (s / 2) / 32767;
        if (i)
            cv_line_t(x0 + i - 1, py, x0 + i, y, T_THEME, 2);
        py = y;
    }
    if (en > 2)
        tk_dot(x0 + s / 2 + en * (s / 2) / 256, cy - softclip(en * 128 * g >> 10) * (s / 2) / 32767);
    {
        int32_t px0 = 136, pw = 60, b = y0 + s, py2 = b - 45;
        tk_axes(px0, y0 + 20, px0 + pw, b);
        for (i = 0; i <= pw; i++) {
            int32_t e = 45 * (pw - i) / pw, y = b - (e * punch_gain((uint32_t)i * 255u / (uint32_t)pw, punch) >> 15);
            if (i)
                cv_line_t(px0 + i - 1, py2, px0 + i, y, T_THEME, 2);
            py2 = y;
        }
    }
    {
        int32_t mx = 210, mh = s, gh = duck_g1 * mh / 32767;
        cv_rect(mx, y0, 10, mh, T_RAISE);
        cv_rect(mx, y0 + mh - gh, 10, gh, duck ? T_THEME : T_DIM);
    }
}

/* 1 if this page drew its technical graph */
static int graph_tech(const track_t *t, const page_t *pg)
{
    if (pg->fam == FAM_GLO && pg->id[0] == G_CLIP) {
        tech_master();
        return 1;
    }
    if (pg->fam != FAM_FX)
        return 0;
    if (str_eq(pg->title, "DISTORT")) {
        int32_t md = clamp(*fx_target_ptr(t, P_IDMODE), 0, IDM_N - 1);
        if (md == IDM_OTT)
            tech_ott(*fx_target_ptr(t, P_DIST));
        else if (md == IDM_SQUASH)
            tech_squash(t);
        else
            tech_dist(t);
        return 1;
    }
    if (str_eq(pg->title, "FILTER")) { tech_filter(t); return 1; }
    if (str_eq(pg->title, "CRUSH")) { tech_crush(t); return 1; }
    if (str_eq(pg->title, "PHASER")) {
        tech_swept(t, INS_PHASR, *fx_target_ptr(t, P_IPRATE), *fx_target_ptr(t, P_IPDEP),
                   *fx_target_ptr(t, P_IPFBK) * 180 >> 3);
        return 1;
    }
    if (str_eq(pg->title, "FLANGER")) {
        tech_swept(t, INS_FLANG, *fx_target_ptr(t, P_ILRATE), *fx_target_ptr(t, P_ILDEP), 96 * 219 >> 3);
        return 1;
    }
    if (str_eq(pg->title, "CHORUS")) { tech_chor(t); return 1; }
    if (str_eq(pg->title, "DELAY")) {
        if (song.g[G_DGRAIN])
            tech_grain();
        else
            tech_dly();
        return 1;
    }
    if (str_eq(pg->title, "REVERB")) { tech_rev(); return 1; }
    return 0;
}
