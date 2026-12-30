/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* Felucca UI: the panel (Y_GRAPH .. Y_GRAPH + H_GRAPH) between the cards and the footer: a SURF area
 * (rounded, on BG) holding the page graphs (ADSR, LFO, steps, piano roll, drum grid, scale, FX, SLICER,
 * MOD, lists: presets, user presets, project slots, song), the HOME oscilloscope, the
 * instrument diagrams; the MIXER page draws four SURF columns instead. Each graph is redrawn only when
 * graph_signature() changes. The look:
 * curves THEME (2 px), guides and empty marks RAISE, captions MID / DIM, the active thing ACCENT,
 * bars rounded; a list's selected row is a THEME bar with INK text. */
#define PANEL_X0 10                                  /* the graphs' inner area: x 10..230 */
#define PANEL_W 220
#define GOY 11                                       /* graphs drawn on a 100 px scale sit at y 11..111 */
/* the height ADSR and LFO are drawn on: 100 px, or (MENU > LARGE's strip: draw_graph) the strip's ~ 56 */
static int32_t graph_ht = 100;
#include "ui_fm6op.c"                                /* EDIT > OPERATOR, OP ENV: FM6's operators (their charts below) */
/* FX technical graphs (DIST DLY REVERB CHOR MASTER + insert stages): after JIANT FM, flat tokens */
#include "ui_tech.c"

/* Matches voice.c: attack is linear, decay and release are exponential
 * (env += (target - env) * k each tick, ~99 % after the set time). Time
 * axis is the parameter value (the times themselves are exponential). */
static void graph_adsr(const track_t *t, uint16_t c)
{
    const page_t *pg = cur_page();
    int32_t a = 4 + t->p[pg->id[0]] * 50 / 127, d = 6 + t->p[pg->id[1]] * 50 / 127, r = 6 + t->p[pg->id[3]] * 60 / 127;
    int32_t top = 6 * graph_ht / 100, bot = 88 * graph_ht / 100, sus = t->p[pg->id[2]] * 1000 / 127;   /* 0..1000 */
    int32_t x0 = 12, x1 = x0 + a, x3 = 226 - r, i, px, py;
    int32_t e = 32768;                                                  /* exp(-4.6 u), Q15 */
#define EGY(lvl) (bot - (lvl) * (bot - top) / 1000)
    cv_rect(PANEL_X0, bot + 2, PANEL_W, 1, T_RAISE);
    cv_line_t(x0, bot, x1, top, c, 2);                                  /* attack: linear */
    px = x1;
    py = top;
    for (i = 1; i <= d; i++) {                                          /* decay: exponential to SUS */
        int32_t lvl;
        e = (e * (32768 - 150733 / d)) >> 15;           /* k^d = exp(-4.6) */
        lvl = sus + ((1000 - sus) * e >> 15);
        cv_line_t(px, py, x1 + i, EGY(lvl), c, 2);
        px = x1 + i;
        py = EGY(lvl);
    }
    cv_line_t(px, py, x3, EGY(sus), c, 2);                               /* sustain */
    px = x3;
    py = EGY(sus);
    e = 32768;
    for (i = 1; i <= r; i++) {                                          /* release: exponential to 0 */
        e = (e * (32768 - 150733 / r)) >> 15;
        cv_line_t(px, py, x3 + i, EGY(sus * e >> 15), c, 2);
        px = x3 + i;
        py = EGY(sus * e >> 15);
    }
#undef EGY
}

/* S&H on the page: a step that glides to its value over the first SMTH/127 of the cycle (a smoothstep, so the turn
 * is rounded), then holds; va the step before, vb this one, t the phase in the cycle, f SMTH's share of it */
static int32_t lfo_sh_shape(int32_t va, int32_t vb, uint32_t t, uint32_t f)
{
    uint32_t u, s;
    if (!f || t >= f)
        return vb;
    u = (uint32_t)(((uint64_t)t << 15) / f);         /* t / f, Q15 */
    s = (u * u >> 15) * (3u * 32768u - 2u * u) >> 15; /* 3t^2 - 2t^3, Q15 */
    return va + (int32_t)(((int64_t)(vb - va) * (int32_t)s) >> 15);
}
/* S&H's step values on the graph: its own, one per cycle number (what the LFO plays is random). FREE counts the
 * cycles at the wraps it draws, so a step keeps its value while it scrolls */
static int32_t lfo_sh_val(uint32_t n) { return (int32_t)(int16_t)((n * 2654435761u) >> 16); }
static uint32_t lfo_cyc, lfo_last, lfo_trk, lfo_frame;   /* FREE's cycle count: the wraps seen on the last frame's track */
#define LFO_BAR_BEATS 4u                             /* the graph's bar: four beats */
#define LFO_AMP_PCT 38                               /* the wave's height, of the graph's */
/* LFO: a phrase as it would start now, over one bar of the tempo, so RATE shows as the cycles in it (SYNC 1/4: four).
 * TRIG NOTE starts it at PHS and the graph stands still; FREE at the live phase (voice.c keeps the LFO running) and
 * it scrolls with it. FADE ramps it in from the left edge (linear, as voice.c track_lfo_end); POL BI draws -1..+1
 * about the middle, UNI 0..+1 over the bottom line; S&H's steps glide over SMTH. */
static void graph_lfo(const track_t *t, uint16_t c)
{
    int32_t x, cy = graph_ht / 2, a = LFO_AMP_PCT * graph_ht / 100, py = cy, uni = t->p[P_LPOL] != 0;
    int32_t z = uni ? cy + a : cy;                   /* the zero line: POL UNI draws 0..+1 over it */
    int note = !t->p[P_LTRIG], sh = t->p[P_LWAVE] == LW_SH;
    uint32_t bar = LFO_BAR_BEATS * beat_samples(), ph = note ? (uint32_t)t->p[P_LPHASE] << 25 : t->lfo_ph, n0, fade = 0;
    uint32_t f = (uint32_t)t->p[P_LSMOOTH] * (0xFFFFFFFFu / 127u);
    uint64_t d;                                      /* the phase a pixel */
    bar = bar ? bar : 1u;
    d = (uint64_t)lfo_inc(t) * bar / ((uint64_t)CTL * PANEL_W);
    if (t->p[P_LFADE]) {                             /* voice.c: lfo_fade climbs `step` a block to 32767 */
        uint32_t step = ENV_LIN[t->p[P_LFADE] & 127] >> 9;
        step = step ? step : 1u;
        fade = (uint32_t)((uint64_t)((32767u + step - 1u) / step) * CTL * PANEL_W / bar);
    }
    if (lfo_trk != (uint32_t)(t - trk) || ui.frame != lfo_frame + 1u)   /* another track, or a gap: count afresh */
        lfo_last = ph;
    lfo_trk = (uint32_t)(t - trk);
    lfo_frame = ui.frame;
    if (!note && ph < lfo_last)
        lfo_cyc++;
    lfo_last = note ? 0u : ph;
    n0 = note ? 0u : lfo_cyc;
    cv_rect(PANEL_X0, z, PANEL_W, 1, T_RAISE);
    for (x = 0; x < PANEL_W; x++) {
        uint64_t p = ph + (uint64_t)x * d;
        uint32_t k = n0 + (uint32_t)(p >> 32), ts = (uint32_t)p;
        int32_t w = sh ? lfo_sh_shape(lfo_sh_val(k), lfo_sh_val(k + 1u), ts, f) : lfo_wave((track_t *)t, ts), y;
        int32_t v = uni ? (w + 32768) / 2 : w;       /* (voice.c: UNI is (w + 1) / 2) */
        if ((uint32_t)x < fade)
            v = v * x / (int32_t)fade;
        y = z - v * (uni + 1) * a / 32768;
        if (x)
            cv_line_t(PANEL_X0 + x - 1, py, PANEL_X0 + x, y, c, 2);
        py = y;
    }
}

/* TAPE page, after the OP-1's tape transport: two large reels, a ribbon and its guides. The reels turn at
 * the SPEED rate (slowly while stopped, faster on playback); WOW rocks them and the ribbon, DROPOUT sags
 * the ribbon. Theme tokens only: the line art T_TEXT / T_MID, the moving parts THEME / ACCENT. */
static void tape_ring(int32_t cx, int32_t cy, int32_t r, uint16_t c)
{
    int32_t x = r, y = 0, err = 1 - r;
    while (x >= y) {                                  /* midpoint circle: no gaps at a large radius */
        cv_rect(cx + x, cy + y, 1, 1, c);
        cv_rect(cx + y, cy + x, 1, 1, c);
        cv_rect(cx - y, cy + x, 1, 1, c);
        cv_rect(cx - x, cy + y, 1, 1, c);
        cv_rect(cx - x, cy - y, 1, 1, c);
        cv_rect(cx - y, cy - x, 1, 1, c);
        cv_rect(cx + y, cy - x, 1, 1, c);
        cv_rect(cx + x, cy - y, 1, 1, c);
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x) + 1;
        }
    }
}
static void tape_reel(int32_t cx, int32_t cy, int32_t r, uint32_t ang, int compact)
{
    int32_t k, hub = r * 22 / 100, r0 = hub + 2, r1 = r * 84 / 100;
    uint32_t turn = ang << 16;                       /* ang is a 16-bit turn, sine_i a 32-bit phase */
    tape_ring(cx, cy, r, T_TEXT);
    if (!compact)
        tape_ring(cx, cy, r - 1, T_TEXT);
    tape_ring(cx, cy, r * 44 / 100, T_MID);          /* the spool's inner ring */
    for (k = 0; k < 3; k++) {                        /* three spokes: the turn reads at a glance */
        uint32_t a = turn + (uint32_t)k * 0x55555555u;
        int32_t sa = sine_i(a), ca = sine_i(a + 0x40000000u);
        cv_line(cx + ((ca * r0) >> 15), cy - ((sa * r0) >> 15),
                cx + ((ca * r1) >> 15), cy - ((sa * r1) >> 15), T_TEXT);
    }
    if (compact) {
        cv_rect(cx - 2, cy - 2, 5, 5, T_TEXT);
        cv_rect(cx - 1, cy - 1, 3, 3, T_SURF);
        cv_rect(cx, cy, 1, 1, T_THEME);
    } else {
        tape_ring(cx, cy, hub, T_TEXT);
        cv_rect(cx - 1, cy - 1, 2, 2, T_THEME);
    }
}
static void tape_guide(int32_t x, int32_t y, int32_t r)
{
    tape_ring(x, y, r, T_MID);
    cv_rect(x - 1, y - 1, 2, 2, T_TEXT);
}
static void graph_tape(void)
{
    static uint32_t ph, wob, fr = 0xFFFFFFFFu;
    int compact = cv_h != H_GRAPH;
    int32_t r = compact ? 18 : 36, oy = compact ? 2 : -6;
    int32_t cy = (compact ? 24 : 50) + oy;
    int32_t lcx = compact ? 82 : 68, rcx = compact ? 158 : 172;
    int32_t base = (compact ? 48 : 98) + oy, gx0 = compact ? 104 : 96, gx1 = compact ? 136 : 144;
    int32_t speed = clamp(song.g[G_TSPEED], 25, 400), wow = clamp(song.g[G_TWOW], 0, 127);
    int32_t drop = song.g[G_TDROP] ? 80 : 0, amp = (wow * 3 + 63) / 127;
    int32_t x, bend = -1, ang;
    if (fr != ui.frame) {                             /* once a UI frame */
        fr = ui.frame;
        ph += (uint32_t)((song.playing ? 2184 : 700) * speed / 100);   /* idle: a slow turn */
        wob += song.playing ? 2600u : 900u;
    }
    ang = (int32_t)ph;
    if (wow)                                          /* WOW rocks the reel angle too */
        ang += (sine_i(wob << 16) * wow / 127) * 4000 / 32768;
    if (drop) {                                       /* DROPOUT: a short sag in the ribbon, now and then */
        uint32_t rnd = ((ui.frame / 10u) * 2654435761u) >> 16;
        if ((rnd & 255u) < (uint32_t)drop)
            bend = gx0 + 12 + (int32_t)((rnd >> 8) % (uint32_t)(gx1 - gx0 - 24));
    }
    tape_reel(lcx, cy, r, (uint32_t)ang, compact);
    tape_reel(rcx, cy, r, (uint32_t)ang, compact);
    cv_line_t(lcx, cy + r, gx0, base, T_MID, 2);      /* reel to the left guide */
    cv_line_t(gx1, base, rcx, cy + r, T_MID, 2);      /* right guide to the reel */
    for (x = gx0; x <= gx1; x++) {                    /* the ribbon: WOW waves it, DROPOUT sags it */
        int32_t y = base;
        if (amp)
            y += (sine_i((uint32_t)x * 0x04400000u + ((wob * 3u) << 16)) * amp) >> 15;
        if (bend >= 0) {
            int32_t d = x - bend;
            if (d < 0)
                d = -d;
            if (d < 16)
                y += (16 - d) * (compact ? 3 : 5) / 16;
        }
        cv_rect(x, y, 1, 2, T_MID);
    }
    tape_guide(gx0, base, compact ? 3 : 4);
    tape_guide(gx1, base, compact ? 3 : 4);
}

/* step bar x of step i of a 16-step row: 4 groups, as the footer (9 px bars, 13 px apart, 4 px between groups),
 * the row centred: x 12 .. 228 */
static int32_t bar_x(uint32_t i) { return 12 + (int32_t)(i % 16u) * 13 + (int32_t)(i % 16u / 4u) * 4; }

/* STEP page (a melodic track): a piano roll of the cursor's 16-step page. PR_ROWS semitone rows of PR_RH px,
 * the highest on top; on the left the C rows named (S, DIM) and a keyboard strip (light keys, the black ones dark and
 * shorter, on every palette; a key held on the track: its row ACCENT). Rows in the track's scale (SCL ROOT / SCALE)
 * are tinted LANE, a C row closes with a RAISE line; step lines GRID, every 4th DIM. A note is a 9 px bar in
 * its column (an accent: TEXT, the row's full height; the cursor step's notes: ACCENT), chords stacked, lane hits as
 * their notes (a RATCH step's bars in its 2..4 parts, 1 px apart); a TIE carries the bars of the note before through
 * its column; a REST is empty; a slide is a TEXT diagonal from the end of its bar into the next note (not from a
 * RATCH step: it never slides out). Notes outside
 * the view: a 1 px mark on the edge. The cursor: a TEXT column frame; the playhead (only when it is not the cursor
 * step): a 1 px ACCENT line. The view (proll.lo, the bottom row; proll.rh) fits the notes of the whole pattern, never
 * the cursor's, so it stands still while the pattern plays: the rows are 5 px, lower when the notes lie further apart.
 * graph_signature() holds it, so a page that does not change is not drawn again. */
#define PR_H 105                                    /* px, all rows */
#define PR_RH ((int32_t)proll.rh)                   /* px per row: 5 .. 1 */
#define PR_ROWS (PR_H / PR_RH)                      /* semitones shown: 21 (1.75 octaves) .. 105 */
#define PR_Y0 9                                     /* the top row (canvas y) */
#define PR_X0 35                                    /* the first step column */
#define PR_CW 12                                    /* px per step */
#define PR_KX 24                                    /* the keyboard strip, 9 px */
static struct {
    uint8_t lo, rh, trk, init, moving;                /* lo: the note of the bottom row; moving: on its way */
    uint32_t frame;
} proll;
static const uint8_t KEY_BLACK[12] = {0, 1, 0, 1, 0, 0, 1, 0, 1, 0, 1, 0};

static int32_t pr_note(const step_t *st, uint32_t j)   /* the step's note j (0..3), then its lane hits (-1: none) */
{
    if (j < 4u)
        return j < st->n ? step_note(st, j) : -1;
    return (st->hit >> (j - 4u)) & 1u ? DRUM_LANE_NOTE[j - 4u] : -1;
}
static uint32_t pr_src(const track_t *t, uint32_t si, uint32_t len)   /* the step whose notes sound at si (NSTEP: none) */
{
    uint32_t k;
    for (k = 0; k < len && seq_steps(t)[si].time == ST_TIE; k++)
        si = (si + len - 1u) % len;
    return step_on(&seq_steps(t)[si]) ? si : NSTEP;
}
/* the notes of the keys held on the selected track, a bit each */
static void pr_held(uint32_t m[4])
{
    uint32_t k, i;
    memset(m, 0, 4u * sizeof m[0]);
    for (k = 0; k < 27u; k++)
        if (kb_chn[k] && kb_trk[k] == song.sel)
            for (i = 0; i < kb_chn[k]; i++)
                m[(kb_chord[k][i] >> 5) & 3u] |= 1u << (kb_chord[k][i] & 31u);
}
/* once a frame: the view on the pattern's notes (centred; once there it stays while they fit); centred again on a
 * redraw forced, a gap in the frames, another track or row height */
static void pr_follow(const track_t *t)
{
    uint32_t i, j, len = (uint32_t)t->p[P_SLEN];
    int32_t lo = 127, hi = -1, tgt, d, rh = 5, cur = proll.lo;
    int fresh = ui.force || !proll.init || proll.trk != song.sel || ui.frame != proll.frame + 1u, snap;
    if (proll.init && proll.frame == ui.frame)
        return;
    for (i = 0; i < len; i++) {
        const step_t *st = &seq_steps(t)[i];
        for (j = 0; step_on(st) && j < 4u + NLANE; j++) {
            int32_t n = pr_note(st, j);
            if (n < 0)
                continue;
            lo = n < lo ? n : lo;
            hi = n > hi ? n : hi;
        }
    }
    if (hi < 0)
        lo = hi = last_note;
    while (rh > 1 && hi - lo >= PR_H / rh)
        rh--;
    fresh |= rh != proll.rh;
    snap = fresh || (ui_prefs & PREF_ANIM_OFF);
    proll.rh = (uint8_t)rh;
    tgt = !fresh && !proll.moving && lo >= cur && hi < cur + PR_ROWS ? cur : (lo + hi + 1) / 2 - PR_ROWS / 2;
    tgt = clamp(tgt, 0, 128 - PR_ROWS);
    d = tgt - cur;
    proll.lo = (uint8_t)(snap ? tgt : cur + (d / 3 ? d / 3 : d > 0 ? 1 : d < 0 ? -1 : 0));
    proll.moving = proll.lo != tgt;
    proll.trk = (uint8_t)song.sel;
    proll.frame = ui.frame;
    proll.init = 1;
}
static int32_t pr_row_y(int32_t n) { return PR_Y0 + ((int32_t)proll.lo + PR_ROWS - 1 - n) * PR_RH; }
/* a bar w px wide in `hits` equal parts, 1 px apart (a RATCH step; 1: the bar) */
static void pr_split(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t c, uint32_t hits)
{
    int32_t k, pw = (w - (int32_t)hits + 1) / (int32_t)hits;
    if (hits < 2u) {
        cv_rect(x, y, w, h, c);
        return;
    }
    for (k = 0; k < (int32_t)hits; k++)
        cv_rect(x + k * (pw + 1), y, pw, h, c);
}
/* the bars of step s in column x (in its RATCH parts, hits; a TIE's carried bars: 1): a 1 px edge mark for a note
 * out of view; first: row y of the step's first note */
static void pr_bars(const step_t *st, int32_t x, int32_t w, uint16_t c, int acc_all, int32_t *first, uint32_t hits)
{
    uint32_t j;
    int32_t ybot = PR_Y0 + PR_ROWS * PR_RH;
    for (j = 0; j < 4u + NLANE; j++) {
        int32_t n = pr_note(st, j), y;
        int acc;
        if (n < 0)
            continue;
        acc = acc_all || (j >= 4u && ((st->acc >> (j - 4u)) & 1u));
        y = pr_row_y(n);
        if (*first < -1000)
            *first = y;
        if (y < PR_Y0)
            pr_split(x, PR_Y0, w, 1, c, hits);
        else if (y >= ybot)
            pr_split(x, ybot - 1, w, 1, c, hits);
        else if (acc)
            pr_split(x, y, w, PR_RH > 2 ? PR_RH : 2, c == T_ACCENT ? c : T_TEXT, hits);
        else if (PR_RH == 5)
            pr_split(x, y + 1, w, 3, c, hits);
        else                                          /* low rows: 1 px between neighbours, 2 px at least */
            pr_split(x, y, w, PR_RH > 3 ? 3 : 2, c, hits);
    }
}
static void graph_roll(const track_t *t, uint16_t c)
{
    uint32_t i, len = (uint32_t)t->p[P_SLEN], base = ui.bank * 16u, ncol, mask = scale_mask(t), held[4];
    uint16_t white = ux.light ? T_RAISE : T_MID, black = ux.light ? T_MID : T_RAISE;
    uint64_t locks = motion_lock_steps(trk_index(t));
    int32_t r, ybot = PR_Y0 + PR_ROWS * PR_RH, gw;
    char nb[8];
    pr_held(held);
    ncol = base < len ? (len - base < 16u ? len - base : 16u) : 0u;
    gw = (int32_t)ncol * PR_CW + 1;
    for (r = 0; r < PR_ROWS; r++) {                 /* rows: the lane, the key, the C names */
        int32_t n = (int32_t)proll.lo + PR_ROWS - 1 - r, y = PR_Y0 + r * PR_RH;
        uint32_t pc = (uint32_t)n % 12u;
        int in = mask == 0xFFFu ? !KEY_BLACK[pc] : (int)((mask >> ((uint32_t)(n - t->p[P_ROOT] + 120) % 12u)) & 1u);
        if (in)
            cv_rect(PR_X0, y, gw, PR_RH, T_LANE);
        if ((held[n >> 5] >> (n & 31)) & 1u)
            cv_rect(PR_KX, y, 9, PR_RH, T_ACCENT);
        else {
            cv_rect(PR_KX, y, 9, PR_RH, white);
            if (KEY_BLACK[pc])
                cv_rect(PR_KX, y, 6, PR_RH, black);
            else if (PR_RH > 2 && (pc == 0u || pc == 5u))   /* C on B, F on E: two white keys meet */
                cv_rect(PR_KX, y + PR_RH - 1, 9, 1, black);
        }
        if (pc == 0u) {
            cv_rect(PR_X0, y + PR_RH - 1, gw, 1, T_RAISE);
            note_name(nb, (uint32_t)n);
            GFX_HOOK_ALIGN(0, y, 23, y + PR_RH, AL_V, "piano roll C label on its row");
            {   /* Terminus "C-1" is wider than the 23 px column: left-align in the panel (x >= 3) */
                int32_t b[4], lx;
                text_ink(&AF_S, nb, b);
                lx = 23 - b[2];
                if (lx < 3) lx = 3;
                if (lx + b[2] <= 23)
                    GFX_HOOK_ALIGN(0, y, 23, y + PR_RH, AL_R | AL_PASS, "piano roll C labels' right edge");
                cv_text_on(lx, y + CAP_IN(S, PR_RH), &AF_S, nb, T_DIM, T_SURF);
            }
        }
    }
    for (i = 0; i <= ncol; i++)                       /* step lines, the beats brighter */
        cv_rect(PR_X0 + (int32_t)i * PR_CW, PR_Y0, 1, ybot - PR_Y0, i % 4u ? T_GRID : T_DIM);
    for (i = 0; i < ncol; i++) {
        uint32_t si = base + i;
        int32_t x = PR_X0 + (int32_t)i * PR_CW;
        if (si == ui.cursor)
            cv_frame(x, PR_Y0 - 2, PR_CW + 1, ybot - PR_Y0 + 4, T_TEXT);
        else if (song.playing && si == t->seq_idx)   /* playhead only when follow is paused (cursor elsewhere) */
            cv_rect(x + 6, PR_Y0, 1, ybot - PR_Y0, T_ACCENT);
        if ((locks >> si) & 1u)                       /* a parameter lock: a mark under the step */
            cv_rect(x + 3, ybot + 3, 7, 2, T_ACCENT);
        if (step_detailed(&seq_steps(t)[si]))         /* 1.5.1: CHANCE / RATCH / NUDGE set: a mark over it (DETAIL) */
            cv_rect(x + 4, 2, 5, 3, c);
    }
    for (i = 0; i < ncol; i++) {                      /* the notes */
        uint32_t si = base + i, s = pr_src(t, si, len), nx = (si + 1u) % len;
        const step_t *st, *ns = &seq_steps(t)[nx];
        int32_t x = PR_X0 + (int32_t)i * PR_CW, y = -10000;
        uint16_t col;
        if (s == NSTEP)
            continue;                                 /* a REST, empty, or a TIE after one */
        st = &seq_steps(t)[s];
        col = s == ui.cursor || si == ui.cursor ? T_ACCENT : c;
        if (s == si)
            pr_bars(st, x + 2, 9, col, (step_fl(st) & SF_ACCENT) != 0u, &y, step_ratchet(st));
        else                                          /* a TIE: the bars on through the gap before */
            pr_bars(st, x - 1, 12, col, (step_fl(st) & SF_ACCENT) != 0u, &y, 1u);
        if ((step_fl(st) & SF_SLIDE) && step_ratchet(st) == 1u &&   /* (a ratcheted step never slides out) */
            ns->time == ST_NOTE && ns->n && y >= PR_Y0 && y < ybot) {
            int32_t ny = clamp(pr_row_y(step_note(ns, 0)), PR_Y0, ybot - PR_RH);
            cv_line(x + 10, y + PR_RH / 2, x + 14, ny + PR_RH / 2, T_TEXT);   /* the slide into the next note */
        }
    }
}
/* SEQ > STEP on a DRUM track: the grid, 8 lanes x the 16 steps of the page shown. Lanes by their two-letter
 * names (BD SD CP CH OH TM RS CB; CG CL CY on the other kits). A hit is a rounded square (accented: the
 * accent; a RATCH step's: its 2..4 parts as bars), an empty step a dot (bigger on the beats, brighter there and on the selected lane); the selected lane is
 * underlaid RAISE, the cursor framed in TEXT; a TEXT bar over the step playing when it is not the cursor. 1.4.1: a
 * muted lane (the EDIT layer's black keys, eng_drum.c drum_mute): its name DIM, the MUTE icon after it, its hits DIM */
static void graph_grid(const track_t *t, uint16_t c)
{
    uint32_t l, i, len = (uint32_t)t->p[P_SLEN], base = ui.bank * 16u, mute = drum_mute[trk_index(t) % NPART];
    uint64_t locks = motion_lock_steps(trk_index(t));
    int32_t y0 = 6;
    for (i = 0; i < 16u && base + i < len; i++) {   /* a parameter lock: a mark over the step; CHANCE / RATCH / */
        if ((locks >> (base + i)) & 1u)               /* NUDGE set (1.5.1, DETAIL): a dot under it */
            cv_rect(41 + (int32_t)i * 12, 1, 8, 2, T_ACCENT);
        if (step_detailed(&seq_steps(t)[base + i]))
            cv_rect(43 + (int32_t)i * 12, 3, 4, 2, c);
    }
    for (l = 0; l < NLANE; l++) {
        int32_t y = y0 + 4 + (int32_t)l * 14;
        int sel = l == ui.lane, mu = (mute >> l) & 1u;
        uint16_t row = sel ? T_RAISE : T_SURF, hc = mu ? T_DIM : c, ac = mu ? T_DIM : T_ACCENT;
        if (sel) {
            GFX_HOOK_ALIGN(0, 0, 240, 0, AL_H | AL_CELLS, "drum lane fill centred");
            cv_rrect(6, y, 228, 14, 3, T_RAISE, T_SURF);   /* (6 .. 234, as a list row; the hits 40 .. 230) */
        }
        GFX_HOOK_ALIGN(0, y + 2, 0, y + 12, AL_V, "drum lane label on its hits' line");
        cv_text_on(10, y + 2 + CAP_IN(S, 10), &AF_S, drum_lane_abbr(t, l), mu ? T_DIM : sel ? T_ACCENT : T_MID, row);
        if (mu) {                                    /* (27 .. 39: between the name and the first hit) */
            GFX_HOOK_ALIGN(0, y, 0, y + 14, AL_V, "drum lane mute icon centred up/down");
            cv_icon_in(27, y, 0, 14, 12, ICON_MUTE, T_DIM, row);
        }
        for (i = 0; i < 16u && base + i < len; i++) {
            const step_t *st = &seq_steps(t)[base + i];
            uint32_t b = 1u << l;
            int32_t x = 40 + (int32_t)i * 12;
            if ((step_lanes(st) & b) && step_ratchet(st) > 1u)
                pr_split(x, y + 2, 10, 10, (step_accents(st) & b) ? ac : hc, step_ratchet(st));
            else if (step_lanes(st) & b)
                cv_rrect(x, y + 2, 10, 10, 2, (step_accents(st) & b) ? ac : hc, row);
            else if (i % 4u == 0u)
                cv_rect(x + 3, y + 5, 4, 4, T_MID);
            else
                cv_rect(x + 4, y + 6, 2, 2, sel ? T_MID : T_DIM);
            if (sel && base + i == ui.cursor)          /* the cursor: a 1 px frame */
                cv_frame(x - 1, y + 1, 12, 12, T_TEXT);
        }
    }
    if (song.playing && t->seq_idx < len && t->seq_idx / 16u == ui.bank && t->seq_idx != ui.cursor)
        cv_rect(40 + (int32_t)(t->seq_idx % 16u) * 12, y0 - 1, 10, 3, T_TEXT);
}
/* SEQ > DETAIL (1.5.1, Discussion #199): the cursor's 16 steps as four lanes, the knobs' order top to bottom, each
 * named on the left (the lane of the knob just turned in the accent): CHANCE a bar as high as the chance, RATCH the
 * step's bar in its 2..4 parts (as the roll draws a ratchet), NUDGE a tick left / right of the step's middle, VEL a bar
 * as high as the velocity (an ACC step's full, TEXT). Off its default a value is bright (THEME, the cursor's ACCENT),
 * at it faint (RAISE: 100 %, x1, 0, a VEL never set); DIM where it does not play (a NUDGE with QUANTIZE ON or on a
 * ratchet, a VEL under ACC). A step that plays nothing: a dot (a value left on it DIM); past LEN nothing. The cursor
 * framed through the lanes; the step playing a line only when it is not the cursor */
#define SD_X0 36                                    /* the first step column (12 px each) */
static void graph_detail(const track_t *t, uint16_t c)
{
    static const char *const NAME[4] = {"CHN", "RAT", "NDG", "VEL"};
    static const uint8_t LY[4] = {4, 38, 62, 86}, LH[4] = {28, 18, 18, 28};
    uint32_t i, l, len = (uint32_t)t->p[P_SLEN], base = ui.bank * 16u, ncol;
    ncol = base < len ? (len - base < 16u ? len - base : 16u) : 0u;
    for (l = 0; l < 4u; l++) {
        int32_t yb = LY[l] + LH[l];
        cv_rect(SD_X0, yb, (int32_t)ncol * 12 + 1, 1, T_GRID);   /* the lane's floor */
        cv_text_on(8, LY[l] + LH[l] / 2 - 8, &AF_S, NAME[l], ui.hot_t && ui.hot_col == l ? T_ACCENT : T_MID, T_SURF);
    }
    for (i = 0; i < ncol; i++) {
        uint32_t si = base + i;
        const step_t *st = &seq_steps(t)[si];
        int32_t x = SD_X0 + (int32_t)i * 12;
        uint16_t hi = si == ui.cursor ? T_ACCENT : c;
        if (si == ui.cursor)
            cv_frame(x, 1, 13, 116, T_TEXT);
        else if (song.playing && si == t->seq_idx)
            cv_rect(x + 6, 2, 1, 114, T_ACCENT);
        for (l = 0; l < 4u; l++) {
            uint32_t k = SD_KIND[l];
            int32_t v = ev_sval(st, k), y = LY[l], h = LH[l], set = v != ev_sdefv(k), bh;
            uint16_t col;
            if (!sd_takes(st, k) && !set) {           /* nothing plays there */
                cv_rect(x + 5, y + h - 3, 2, 2, T_DIM);
                continue;
            }
            col = !sd_takes(st, k) ? T_DIM : set ? hi : T_RAISE;
            if (k == EVK_CHANCE) {
                bh = v * h / 100;
                cv_rect(x + 2, y + h - (bh < 2 ? 2 : bh), 9, bh < 2 ? 2 : bh, col);
            } else if (k == EVK_RATCH) {
                pr_split(x + 2, y + 5, 9, 8, col, (uint32_t)v);
            } else if (k == EVK_NUDGE) {
                if (set && (t->p[P_SQNT] || !ev_nudge_plays(t, st)))
                    col = T_DIM;
                cv_rect(x + 6, y + 2, 1, h - 4, T_GRID);
                if (!set)
                    cv_rect(x + 5, y + h / 2 - 1, 3, 3, col);
                else
                    cv_rect(x + 5 + v * 5 / 8, y + 3, 3, h - 6, col);
            } else if (step_fl(st) & SF_ACCENT) {     /* VEL: an ACC step plays 127 */
                cv_rect(x + 2, y, 9, h, sd_takes(st, k) ? T_TEXT : T_DIM);
            } else {
                bh = v * h / 127;
                cv_rect(x + 2, y + h - (bh < 2 ? 2 : bh), 9, bh < 2 ? 2 : bh, col);
            }
        }
    }
}
/* SCL: the 12 keys as rounded bars (black keys high, white keys low): in the scale THEME, the root the
 * accent, out of the scale RAISE */
static void graph_scale(const track_t *t, uint16_t c)
{
    static const uint8_t BLACK[12] = {0, 1, 0, 1, 0, 0, 1, 0, 1, 0, 1, 0};
    uint32_t i, mask = scale_mask(t);
    for (i = 0; i < 12u; i++) {
        uint32_t deg = (i + 12u - (uint32_t)t->p[P_ROOT]) % 12u;
        int32_t x = 13 + (int32_t)i * 18;
        uint16_t col = (mask >> deg) & 1u ? (deg == 0u ? T_ACCENT : c) : T_RAISE;
        cv_rrect(x + 3, BLACK[i] ? 6 : 38, 10, 52, 3, col, T_SURF);
    }
}
/* CHORD (SCL 2): the chord's name ("Cm7": the last one the track played; before any, the one on its ROOT from
 * C4) over the keys from the C below its lowest note (two octaves, three for a wide one): its notes THEME, its
 * root's ACCENT, the others RAISE. OFF or a kit: what to do instead */
static void panel_note(const char *a, const char *b, const char *c);
static void panel_alert(uint32_t id, const char *a);
/* the CHORD page's caption: MELODY only in POLY, where every note sounds; MONO / LEGATO / UNISON play the root
 * only, whatever CHRD asks for. last: the chord shown is chord_last's, not one built on ROOT */
static const char *chord_cap(const track_t *t, int last)
{
    if (trk_vmode(t) != V_POLY)
        return "ROOT ONLY";
    if (t->p[P_CHRD] == CH_MELODY)
        return "MELODY";
    return last ? "LAST" : "ON ROOT";
}
static void graph_chord(const track_t *t, uint16_t c)
{
    static const uint8_t BLACK[12] = {0, 1, 0, 1, 0, 0, 1, 0, 1, 0, 1, 0};
    uint8_t nn[CHORD_MAX];
    uint32_t n, i, j, k = trk_index(t), lo, cnt, w;
    int32_t r;
    uint16_t mask;
    char b[12];
    const char *cap;
    if (!t->p[P_CHRD]) {
        panel_note("CHORD KEYS OFF", "[K1] DIA3: IN-KEY CHORDS", 0);   /* (the title says what they are) */
        return;
    }
    if (chord_kit(t)) {
        panel_note("NO CHORDS ON KITS", 0, 0);
        return;
    }
    if (chord_last[k].n) {
        r = chord_last[k].root;
        mask = chord_last[k].mask;
        n = chord_last[k].n;
        for (i = 0; i < n; i++)
            nn[i] = chord_last[k].note[i];
    } else {
        n = chord_make(t, (uint32_t)(60 + t->p[P_ROOT]), nn, &r, &mask);
    }
    cap = chord_cap(t, chord_last[k].n != 0);
    if (t->p[P_CHRD] == CH_MELODY) {
        chord_melody_name(b, (uint32_t)r, mask);
    } else if (t->p[P_CHRD] == CH_AUTO)
        chord_auto_name(b, (uint32_t)r, mask);
    else
        chord_name(b, (uint32_t)r, mask);
    cv_text_on(14, 8, &AF_M, b, T_TEXT, T_SURF);
    GFX_HOOK_ALIGN(0, 0, 0, 8 + AF_M.asc, AL_B, "chord caption on the name's baseline");
    cv_text_r(226, 8 + AF_M.asc - AF_S.asc, &AF_S, cap, T_MID, T_SURF);   /* on the name's baseline */
    lo = nn[0] - nn[0] % 12u;
    cnt = nn[n - 1u] - lo < 24u ? 24u : 36u;
    w = 216u / cnt;
    GFX_HOOK_ALIGN(0, 0, 240, 0, AL_H | AL_CELLS | AL_N(cnt), "chord keys centred");
    for (i = 0; i < cnt; i++) {
        uint32_t note = lo + i, on = 0;
        int32_t x = 13 + (int32_t)(i * w);              /* (216 px of keys and their gaps: x 13 .. 227) */
        for (j = 0; j < n; j++)
            on |= nn[j] == note;
        cv_rrect(x, BLACK[note % 12u] ? 36 : 62, (int32_t)w - 2, 48, w > 6u ? 3 : 2,
                 !on ? T_RAISE : (t->p[P_CHRD] == CH_MELODY ? note == nn[n - 1u] : note % 12u == (uint32_t)r % 12u) ? T_ACCENT : c, T_SURF);
    }
}
/* insert stage page: dry/wet mix as a blend line (MIX 0 = dry diagonal). The mix knob lives on EFFECTS;
 * the stage page still draws that stage's mix */
static void graph_insert(const track_t *t, uint16_t c)
{
    const char *n = cur_page()->title;
    uint32_t id = str_eq(n, "DISTORT") ? P_IDMIX : str_eq(n, "FILTER") ? P_IFMIX : str_eq(n, "CRUSH") ? P_ICMIX :
                  str_eq(n, "PHASER") ? P_IPMIX : str_eq(n, "FLANGER") ? P_ILMIX : str_eq(n, "CHORUS") ? P_IHMIX : 0xFFu;
    int32_t x, cy = graph_ht / 2, a = 38 * graph_ht / 100, py = cy, m = id == 0xFFu ? 0 : ins_mixq(t->p[id]);
    cv_rect(PANEL_X0, cy, PANEL_W, 1, T_RAISE);
    cv_line(PANEL_X0 + PANEL_W / 6, cy + a, PANEL_X0 + PANEL_W * 5 / 6, cy - a, m ? T_RAISE : T_DIM);
    if (!m)
        return;
    for (x = 0; x < PANEL_W; x++) {
        int32_t v = (x - PANEL_W / 2) * a / (PANEL_W / 2);
        int32_t y = cy - (v + ((m * v) >> 15));
        if (x)
            cv_line_t(PANEL_X0 + x - 1, py, PANEL_X0 + x, y, c, 2);
        py = y;
    }
}
/* EFFECTS: name | gray mix fader | SEND / CHAIN / MASTER / USED. Ten rows (6 inserts + DLY + REV + SLCR + TAPE).
 * Fader spans the row between the name column and the mode label (full width of that gap).
 * Name column sized to the longest N_ISTAGE label (FLANGER); shorter names left-align. */
static void ior_row(int32_t y, const char *name, const char *mode, int32_t amt, uint16_t col)
{
    int32_t nx = PANEL_X0 + 4, gap = 4, mw = text_w(&AF_S, "MASTER");
    int32_t bx = nx + text_w(&AF_S, "FLANGER") + gap;
    int32_t bw = (PANEL_X0 + PANEL_W - 4 - mw - gap) - bx;
    int32_t fw;
    if (bw < 8)
        bw = 8;
    fw = amt > 0 ? 2 + clamp(amt, 0, 127) * (bw - 2) / 127 : 0;
    if (fw > bw)
        fw = bw;
    cv_text(nx, y + 1, &AF_S, name, col);
    cv_rrect(bx, y + 3, bw, 7, 2, T_RAISE, T_SURF);           /* empty track */
    if (fw > 0)
        cv_rrect(bx, y + 3, fw, 7, 2, col, T_SURF);
    cv_text(PANEL_X0 + PANEL_W - 4 - text_w(&AF_S, mode), y + 1, &AF_S, mode, col);
}
static void graph_iord(const track_t *t, uint16_t c)
{
    uint8_t ord[FX_LIST_N];
    uint32_t i;
    fx_list_get(t, ord);
    for (i = 0; i < FX_LIST_N; i++) {
        uint32_t st = ord[i];
        const char *mode = fx_list_mode(t, st);
        uint16_t col = i == ui.ior_sel ? c : mode[0] == 'U' ? T_DIM : T_MID;
        int32_t amt = ins_mix_of(t, st);
        ior_row(2 + (int32_t)i * 10, N_ISTAGE[st], mode, amt, col);
    }
}
/* the SLICER clock a track's page shows: the MASTER one on its owner, else sl_state (0 while USED) */
static const sl_t *sl_shown(const track_t *t)
{
    return fx_master_owned(INS_SLCR, (uint32_t)(t - trk)) ? &sl_m[0] : sl_state(t);
}
/* SLICER page: the pattern's 16 steps, a 'x' step a full bar; a '.' step: GATE a bar as high as it stays
 * open (MIX), STUT hatched (it repeats the last 'x'); the step playing underlined. Grey when OFF.
 * SEND: MODE/PAT from the shared bus (fx_bus_trk); playhead from sl_bus via sl_shown. MIX stays per-track. */
static void graph_slicer(const track_t *t, uint16_t c)
{
    const track_t *pt = sl_trk_send(t) ? (const track_t *)&fx_bus_trk : t;
    uint32_t i, pat = sl_pattern(pt), mode = (uint32_t)pt->p[P_SLCR], cur;
    const sl_t *ss = sl_shown(t);
    int32_t open = 70 - t->p[P_SLDEPTH] * 70 / 127;      /* px a closed GATE step keeps */
    uint16_t col = mode == SL_OFF ? T_DIM : c;
    cur = ss ? ss->idx : 0;
    for (i = 0; i < 16u; i++) {
        int32_t x = bar_x(i), y;
        if ((pat >> i) & 1u) {
            cv_rrect(x, 8, 9, 72, 2, mode == SL_OFF ? T_RAISE : col, T_SURF);
        } else if (mode == SL_STUT) {
            for (y = 8; y < 80; y += 4)
                cv_rect(x, y, 9, 1, col);
        } else {
            cv_rrect(x, 77, 9, 3, 1, T_RAISE, T_SURF);
            if (open > 3)
                cv_rrect(x, 80 - open, 9, open, 2, T_RAISE, T_SURF);
        }
        if (mode != SL_OFF && i == cur)
            cv_rect(x, 84, 9, 2, T_ACCENT);
    }
}
/* MOD page: four slots as rows "1 LFO > CUT +50%" (M, a list's rows: the source to x 78, the arrow 84..98, the
 * destination of up to 5 characters 106..160, the amount from 172), the one KNOB 2..4 edit selected, slots that do
 * nothing (SRC, DST or AMT at 0) dim. The four shown are 1..4 or 5..8, whichever holds the selected one */
static void graph_mod(const track_t *t, uint16_t c)
{
    uint32_t k, k0 = mod_ui_slot / 4u * 4u;
    for (k = k0; k < k0 + 4u; k++) {
        const int16_t *p = MOD_ROW(t, k);
        int32_t y = 14 + (int32_t)(k - k0) * 24, on = p[0] && p[1] && p[2], sel = k == mod_ui_slot, x;
        uint16_t bg = sel ? T_THEME : T_SURF, col = sel ? T_INK : on ? c : T_DIM;
        char b[8];
        const char *unit;
        if (sel)
            cv_rrect(6, y, 228, 17, 4, T_THEME, T_SURF);
        b[0] = (char)('1' + k);
        b[1] = 0;
        GFX_HOOK_ALIGN(0, y, 0, y + 17, AL_V, "mod row text centred up/down");
        cv_text_on(14, y + CAP_IN(M, 17), &AF_M, b, sel ? T_INK : T_MID, bg);
        GFX_HOOK_ALIGN(0, y, 0, y + 17, AL_V, "mod row text centred up/down");
        cv_text_on(30, y + CAP_IN(M, 17), &AF_M, N_MSRC[clamp(p[0], 0, MS_N - 1)], col, bg);
        cv_line(84, y + 8, 98, y + 8, col);              /* an arrow */
        cv_line(94, y + 4, 98, y + 8, col);
        cv_line(94, y + 12, 98, y + 8, col);
        cv_text_on(106, y + CAP_IN(M, 17), &AF_M, mod_dst_name(t, p[1]), col, bg);
        param_format(&TP[P_M1AMT], p[2], b, &unit);
        GFX_HOOK_ALIGN(0, y, 0, y + 17, AL_V, "mod row text centred up/down");
        x = cv_text_on(172, y + CAP_IN(M, 17), &AF_M, b, col, bg) + 2;
        GFX_HOOK_ALIGN(0, 0, 0, y + CAP_IN(M, 17) + AF_M.asc, AL_B, "mod row unit on its amount's baseline");
        cv_text_on(x, y + CAP_IN(M, 17) + AF_M.asc - AF_S.asc, &AF_S, unit, sel ? T_INK : T_DIM, bg);   /* (a unit: S) */
    }
}

static uint32_t steps_hash(const track_t *t)
{
    uint32_t h = 2166136261u, i;
    for (i = 0; i < NSTEP; i++) {
        const step_t *st = &seq_steps(t)[i];
        h = (h ^ (step_note(st, 0) + st->n * 128u + st->time * 1024u + step_fl(st) * 4096u + step_note(st, 1) * 65536u)) *
            16777619u;
        h = (h ^ (st->hit | (uint32_t)st->acc << 8 | step_note(st, 2) << 16 | step_note(st, 3) << 24)) * 16777619u;
        h = (h ^ (st->vel | (uint32_t)st->probability << 8 | step_ratchet(st) << 16 |
                 (uint32_t)(step_nudge(st) + 8) << 20)) * 16777619u;   /* (1.5.1: DETAIL, the marks) */
    }
    return h;
}

static uint32_t str_hash(uint32_t h, const char *s)
{
    while (*s)
        h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

/* WHEEL: the nine drawbars as rounded bars over RAISE slots (the bars of the knob just turned: the accent),
 * their footages under them */
static void graph_wheel(const track_t *t, uint16_t c)
{
    uint32_t k;
    static const char *const names[9] = {"16", "5.3", "8", "4", "2.7", "2", "1.6", "1.3", "1"};
    for (k = 0; k < 9u; k++) {
        int32_t x = 11 + (int32_t)k * 25, level = drw_level(t->p, k);
        if (t->p[P_E4] && k == 8u) level = 0; /* DSP's percussion cancels the 1-foot bar. */
        int hot = ui.hot_t && cur_page()->id[0] == P_E0 &&
                  (ui.hot_col == 0u || ui.hot_col == (k < 2u ? 1u : k < 4u ? 2u : 3u));
        cv_rrect(x + 7, 2, 4, 73, 2, T_RAISE, T_SURF);
        if (level) cv_rrect(x + 3, 75 - level * 8, 12, level * 8, 3, hot ? T_ACCENT : c, T_SURF);
        else cv_rrect(x + 3, 73, 12, 2, 1, hot ? T_ACCENT : T_DIM, T_SURF);
        GFX_HOOK_ALIGN(x + 7, 0, x + 11, 0, AL_H, "wheel footage under its drawbar");
        cv_text_in(x + 3, 82, 12, &AF_S, names[k], T_MID, T_SURF);   /* under the bar, by its ink */
    }
}
/* The FM charts' parts: an operator box 21 x 17 (rows 23 px apart, columns 24), junction dots, Manhattan routes */
#define FM_BH 17
static void fm_dot(int32_t x, int32_t y, uint16_t c) { cv_rect(x - 1, y - 1, 3, 3, c); }
/* a Manhattan route, 1 px: down from (x0, y0) to the jog row jy, across to x1, down to y1 */
static void fm_route(int32_t x0, int32_t y0, int32_t x1, int32_t jy, int32_t y1, uint16_t c)
{
    cv_rect(x0, y0, 1, jy - y0, c);
    cv_rect(x0 < x1 ? x0 : x1, jy, (x0 < x1 ? x1 - x0 : x0 - x1) + 1, 1, c);
    cv_rect(x1, jy, 1, y1 - jy, c);
}
/* a feedback loop on the operator box at (x, y): out of its right side, up, back in on top with an arrow */
static void fm_loop(int32_t x, int32_t y, uint16_t c)
{
    cv_rect(x + 11, y + 5, 5, 1, c);
    cv_rect(x + 15, y - 4, 1, 9, c);
    cv_rect(x, y - 4, 15, 1, c);
    cv_rect(x, y - 4, 1, 4, c);
    cv_line(x - 2, y - 3, x - 1, y - 2, c); cv_line(x + 2, y - 3, x + 1, y - 2, c);
}
/* the output bus under the carriers (the leftmost at cl, the rightmost at cr) at y bus, an arrow out on the right */
static void fm_bus(int32_t cl, int32_t cr, int32_t bus)
{
    cv_rect(cl, bus, cr + 24 - cl, 1, T_MID);
    cv_line(cr + 20, bus - 3, cr + 23, bus, T_MID); cv_line(cr + 20, bus + 3, cr + 23, bus, T_MID);
}

#ifndef FM6_CHART_HOOK
#define FM6_CHART_HOOK(kind, a, b) ((void)0)   /* ui_render.c (host tests): the chart's parts one by one (its lint) */
#endif
enum { FMH_BOX, FMH_ROUTE, FMH_CAR, FMH_BUS, FMH_FB, FMH_LABEL, FMH_END };
/* FM6's 32 algorithms as charts. FM6_CELL: per operator 1..6 its cell, the column in 24 px steps (bits 0..2) and
 * the row above the output bus (bits 4..5; row 0 = the carriers). The routes, the carriers and the feedback
 * operator are fm6_core.c's FM6_ALG itself (fm6_routes, fm6_car_ops, fm6_fb_op). ui_test.c checks the cells
 * against them (a modulator one row above what it modulates, the carriers on the bottom row and only they, one
 * operator per cell) and the routes against the 32 algorithms written out; ui_render.c lints every chart as drawn
 * (no route through a box or touching another route, no two boxes overlapping, all inside the panel). The cells:
 * a search for the fewest and shortest bends, the operators numbered left to right. */
static const uint8_t FM6_CELL[32][6] = {
    {0x00, 0x10, 0x01, 0x11, 0x21, 0x31}, {0x00, 0x10, 0x02, 0x12, 0x22, 0x32}, {0x00, 0x10, 0x20, 0x01, 0x11, 0x21},
    {0x00, 0x10, 0x20, 0x01, 0x11, 0x21}, {0x00, 0x10, 0x01, 0x11, 0x02, 0x12}, {0x00, 0x10, 0x01, 0x11, 0x02, 0x12},
    {0x00, 0x10, 0x01, 0x11, 0x12, 0x22}, {0x00, 0x10, 0x01, 0x12, 0x11, 0x21}, {0x00, 0x10, 0x02, 0x12, 0x13, 0x23},
    {0x00, 0x10, 0x20, 0x01, 0x11, 0x12}, {0x00, 0x10, 0x20, 0x01, 0x11, 0x12}, {0x00, 0x10, 0x03, 0x12, 0x13, 0x14},
    {0x00, 0x10, 0x02, 0x11, 0x12, 0x13}, {0x00, 0x10, 0x01, 0x11, 0x20, 0x21}, {0x00, 0x10, 0x02, 0x12, 0x21, 0x22},
    {0x01, 0x10, 0x11, 0x21, 0x12, 0x22}, {0x01, 0x12, 0x10, 0x20, 0x11, 0x21}, {0x01, 0x10, 0x12, 0x11, 0x21, 0x31},
    {0x00, 0x10, 0x20, 0x01, 0x02, 0x11}, {0x00, 0x01, 0x10, 0x02, 0x12, 0x13}, {0x00, 0x01, 0x10, 0x02, 0x03, 0x12},
    {0x00, 0x10, 0x01, 0x02, 0x03, 0x12}, {0x00, 0x01, 0x11, 0x02, 0x03, 0x12}, {0x00, 0x01, 0x02, 0x03, 0x04, 0x13},
    {0x00, 0x01, 0x02, 0x03, 0x04, 0x13}, {0x00, 0x01, 0x11, 0x02, 0x12, 0x13}, {0x00, 0x01, 0x11, 0x03, 0x13, 0x14},
    {0x00, 0x10, 0x01, 0x11, 0x21, 0x02}, {0x00, 0x01, 0x02, 0x12, 0x03, 0x13}, {0x00, 0x01, 0x02, 0x12, 0x22, 0x03},
    {0x00, 0x01, 0x02, 0x03, 0x04, 0x14}, {0x00, 0x01, 0x02, 0x03, 0x04, 0x05}};
/* algorithm a's routes: m[i] bit j: operator j + 1 modulates operator i + 1. FM6_ALG runs the operators sixth
 * first, each reading a bus (or none) and writing one (or adding to it): who wrote a bus modulates its reader */
static void fm6_routes(uint32_t a, uint8_t *m)
{
    const uint8_t *f = FM6_ALG[a & 31u];
    uint8_t bus[4] = {0, 0, 0, 0};
    uint32_t k;
    for (k = 0; k < 6u; k++) {
        uint32_t op = 5u - k, in = (f[k] >> 4) & 3u, o = f[k] & 3u;
        m[op] = in ? bus[in] : 0u;
        bus[o] = (uint8_t)(((f[k] & FM6_OADD) ? bus[o] : 0u) | 1u << op);
    }
}
/* the operator with feedback in algorithm a (0..5: operator 1..6) */
static uint32_t fm6_fb_op(uint32_t a)
{
    uint32_t k;
    for (k = 0; k < 5u && (FM6_ALG[a & 31u][5u - k] & 0xC0u) != 0xC0u; k++)
        ;
    return k;
}
/* the carriers of algorithm a: bit k operator k + 1 (fm6_carriers counts the sixth first) */
static uint32_t fm6_car_ops(uint32_t a)
{
    uint32_t c = fm6_carriers(a), r = 0, k;
    for (k = 0; k < 6u; k++)
        r |= (c >> (5u - k) & 1u) << k;
    return r;
}
/* the algorithm FM6 plays on track t (0..31): ALG, or the patch's at PAT */
static uint32_t fm6_alg_of(const track_t *t)
{
    return t->p[P_E0] >= 1 && t->p[P_E0] <= 32 ? (uint32_t)t->p[P_E0] - 1u : fm6_patch[(t - trk) % NTRK][FP_ALG] & 31u;
}
/* FM6's EDIT pages: the algorithm, drawn as graph_fm draws DIGITAL's, "ALG 05" top left; SLOT on a bank voice (B1..B32,
 * 1.4.1): its name top right. Carriers THEME with INK
 * numerals, modulators RAISE with THEME ones; an operator at output level 0: a DIM numeral (a carrier on RAISE).
 * Routes THEME, the feedback loop MID (DIM at feedback 0), the output bus MID. The knob just turned in ACCENT:
 * ALG and PTCH the label, FB the loop, MLVL the routes, MRAT MEG VIB the modulators, DTUN the carriers.
 * sel < 6 (the OPERATOR pages, ui_fm6op.c): that operator's box ACCENT with an INK numeral, its frequency top right */
static void graph_fm6(const track_t *t, uint16_t c, uint32_t sel)
{
    uint32_t alg = fm6_alg_of(t), k, j, car = fm6_car_ops(alg), top = 0, hi = 0, fbop = fm6_fb_op(alg), hotset = 0;
    uint32_t hot = ui.hot_t ? (uint32_t)cur_page()->id[ui.hot_col & 3u] : 0u;
    const uint8_t *pt = fm6_patch[(t - trk) % NTRK];
    int32_t x[6], y[6], bus, cl = 240, cr = 0, fb = clamp(pt[FP_FB] + t->p[P_E1], 0, 7);
    uint8_t m[6], fan[6] = {0, 0, 0, 0, 0, 0};
    uint16_t rc = hot == P_E2 ? T_ACCENT : c;
    char b[7] = {'A', 'L', 'G', ' ', (char)('0' + (alg + 1u) / 10u), (char)('0' + (alg + 1u) % 10u), 0};
    if (hot == P_E3 || hot == P_E4 || hot == P_E5)
        hotset = 63u & ~car;
    else if (hot == P_E6)
        hotset = car;
    fm6_routes(alg, m);
    for (k = 0; k < 6u; k++) {
        uint32_t col = FM6_CELL[alg][k] & 7u, row = FM6_CELL[alg][k] >> 4;
        hi = col > hi ? col : hi;
        top = row > top ? row : top;
        for (j = 0; j < 6u; j++)
            fan[j] += (uint8_t)(m[k] >> j & 1u);
    }
    bus = 50 + (27 + 23 * (int32_t)top) / 2;         /* the chart centred on the 100 px scale */
    for (k = 0; k < 6u; k++) {
        x[k] = 120 + (int32_t)(FM6_CELL[alg][k] & 7u) * 24 - (int32_t)hi * 12;
        y[k] = bus - 6 - FM_BH - 23 * (int32_t)(FM6_CELL[alg][k] >> 4);
        if (car >> k & 1u) { cl = x[k] < cl ? x[k] : cl; cr = x[k] > cr ? x[k] : cr; }
    }
    for (k = 0; k < 6u; k++) {                       /* into k: its sources down to its jog row, across, down */
        for (j = 0; j < 6u; j++)
            if (m[k] >> j & 1u) {
                FM6_CHART_HOOK(FMH_ROUTE, j, k);
                fm_route(x[j], y[j] + FM_BH, x[k], y[k] - 3, y[k], rc);
                if (fan[j] > 1u) fm_dot(x[j], y[k] - 3, rc);          /* one operator modulating several */
                if (m[k] & (m[k] - 1u)) fm_dot(x[k], y[k] - 3, rc);   /* several modulating one */
            }
        if (car >> k & 1u) {
            FM6_CHART_HOOK(FMH_CAR, k, 0);
            cv_rect(x[k], y[k] + FM_BH, 1, bus - y[k] - FM_BH, T_MID);
            if (x[k] != cl) fm_dot(x[k], bus, T_MID);
        }
    }
    FM6_CHART_HOOK(FMH_BUS, 0, 0);
    fm_bus(cl, cr, bus);
    FM6_CHART_HOOK(FMH_FB, fbop, 0);
    fm_loop(x[fbop], y[fbop], hot == P_E1 ? T_ACCENT : fb ? T_MID : T_DIM);
    for (k = 0; k < 6u; k++) {
        uint32_t on = pt[(5u - k) * FP_OP + FP_OL] != 0, fill_c = (car >> k & 1u) && on;
        uint16_t f = hotset >> k & 1u ? T_ACCENT : c, fill = k == sel ? T_ACCENT : fill_c ? f : T_RAISE;
        char n[2] = {(char)('1' + k), 0};
        FM6_CHART_HOOK(FMH_BOX, k, 0);
        cv_rrect(x[k] - 10, y[k], 21, FM_BH, 3, fill, T_SURF);
        GFX_HOOK_ALIGN(x[k] - 10, y[k], x[k] + 11, y[k] + FM_BH, AL_HV, "FM6 operator number in its box");
        cv_text_in(x[k] - 10, y[k] + CAP_IN(S, FM_BH), 21, &AF_S, n, fill_c || k == sel ? T_INK : on ? f : T_DIM, fill);
    }
    FM6_CHART_HOOK(FMH_LABEL, 0, 0);
    cv_text(10, 4 - GOY, &AF_S, b, hot == P_E0 || hot == P_E7 ? T_ACCENT : T_MID);
    if (sel < 6u) {                                  /* the operator picked: "OP3 x1.50" (freq only if wider) */
        char fq[16] = {'O', 'P', (char)('1' + sel), ' ', 0};
        const char *s = fq;
        fop_freq(pt + (5u - sel) * FP_OP, fq + 4);
        /* Terminus: "OP1 9.77 KHZ" is 96 px and meets ALG 1's feedback loop (~x 147); keep clear of x 152 */
        if (228 - text_w(&AF_S, fq) < 152) s = fq + 4;
        cv_text_r(228, 4 - GOY, &AF_S, s, T_TEXT, T_SURF);
    } else if (fm6_bank_slot(fm6_slot[(t - trk) % NTRK]) >= 0) {   /* SLOT B1..B32: the bank voice's name */
        char nm[11];
        for (k = 0; k < 10u; k++)
            nm[k] = (char)pt[FP_NAME + k];
        for (nm[10] = 0; k && nm[k - 1] == ' '; k--)
            nm[k - 1] = 0;
        cv_text_r(228, 4 - GOY, &AF_S, nm, T_TEXT, T_SURF);
    }
    FM6_CHART_HOOK(FMH_END, alg, 0);
}

/* OP ENV (ui_fm6op.c): the picked operator's envelope as the patch has it: from L4 to L1 at R1, L2 at R2, L3 at R3, held
 * there while the key is down (a RAISE mark where it is let go), back to L4 at R4. A stage's width grows as its rate
 * falls (4..48 px: 99 is a step, 0 the longest), the levels 0..99 linearly (dB). The curve THEME, the stage KNOB 3 / 4
 * edit (STAGE) ACCENT with a dot at its target; "OP3" top left, the stage's rate and level top right */
static void graph_fm6env(const track_t *t, uint16_t c)
{
    static const char *const STG[4] = {"ATK", "DEC", "SUS", "REL"};
    const uint8_t *op = fop_bytes((uint32_t)(t - trk));
    int32_t top = 24, bot = 88, x[6], y[6], k;
    uint32_t sg = fop_stg & 3u;
    char b[24] = {'O', 'P', (char)('1' + fop_op % 6u), 0};
#define FEGY(l) (bot - (int32_t)(l) * (bot - top) / 99)
#define FEGW(r) (4 + (99 - (int32_t)(r)) * (99 - (int32_t)(r)) * 44 / 9801)
    x[0] = 12;
    y[0] = FEGY(op[FP_L1 + 3]);
    for (k = 0; k < 3; k++) {
        x[k + 1] = x[k] + FEGW(op[FP_R1 + k]);
        y[k + 1] = FEGY(op[FP_L1 + k]);
    }
    x[5] = 228;
    x[4] = x[5] - FEGW(op[FP_R1 + 3]);
    y[4] = y[3];
    y[5] = y[0];
    cv_rect(PANEL_X0, bot + 2, PANEL_W, 1, T_RAISE);
    cv_rect(x[4], top, 1, bot - top + 1, T_RAISE);   /* the key let go */
    for (k = 0; k < 5; k++)                          /* (3: the hold, no stage of its own) */
        cv_line_t(x[k], y[k], x[k + 1], y[k + 1], k != 3 && (uint32_t)(k < 3 ? k : 3) == sg ? T_ACCENT : c, 2);
    k = sg < 3u ? (int32_t)sg + 1 : 5;
    fm_dot(x[k], y[k], T_ACCENT);
#undef FEGY
#undef FEGW
    cv_text(10, 4 - GOY, &AF_S, b, T_MID);
    str_cpy(b, STG[sg], sizeof b);
    str_cpy(b + str_len(b), "  R ", 5);
    fmt_int(b + str_len(b), op[FP_R1 + sg]);
    str_cpy(b + str_len(b), "  L ", 5);
    fmt_int(b + str_len(b), op[FP_L1 + sg]);
    cv_text_r(228, 4 - GOY, &AF_S, b, T_TEXT, T_SURF);
}

/* Save-bank validity is expensive (CRC/import). Refresh it once per redraw or
 * twice per second, rather than parsing four projects on every UI frame. */
static char graph_pname[4][13];                       /* .. and the slots' names ("" none) */
static uint32_t graph_pname_sig;
static int graph_project_used(uint32_t slot)
{
    static uint32_t ms, frame;
    static uint8_t mask, ready;
    if (!ready || fm1_ms - ms >= 500u || (ui.force && frame != ui.frame)) {
        uint32_t i; mask = 0;
        for (i = 0; i < 4u; i++)
            mask |= (uint8_t)((project_name(i, graph_pname[i]) != 0) << i);
        graph_pname_sig = fnv(2166136261u, graph_pname, sizeof graph_pname);
        ready = 1; ms = fm1_ms; frame = ui.frame;
    }
    return (mask >> (slot & 3u)) & 1u;
}
static const char *graph_project_name(uint32_t slot)  /* (after graph_project_used) */
{
    return graph_pname[slot & 3u];
}

/* MENU > LARGE's strip under the tall cards (ui.c LK_TALL): HOME's scope, ENV's ADSR, LFO's wave,
 * MIXER's tracks drawn small; on the other pages the page's title and number (their charts need the whole panel) */
enum { SK_NONE, SK_SCOPE, SK_ADSR, SK_LFO, SK_TRK, SK_TAPE, SK_TITLE };
static uint32_t strip_kind(void)
{
    uint32_t g;
    if (large_kind() != LK_TALL)
        return SK_NONE;
    if (ui.home)
        return SK_SCOPE;
    if (cur_page()->scope == SC_GLOBAL && cur_page()->id[0] == G_TSPEED)
        return SK_TAPE;
    g = cur_page()->graph;
    return g == GR_ADSR ? SK_ADSR : g == GR_LFO ? SK_LFO : g == GR_TRK ? SK_TRK : SK_TITLE;
}
/* the page's title and its number in its family ("ENV DEST 2/2", EDIT: the engine's "OSC 1/2"); the piano roll: its
 * scale plus sibling index ("C MIN 2/3"); ti holds 20 (the footer, the strip) */
static void page_title(char *ti)
{
    const page_t *pg = cur_page();
    const track_t *t = TSEL;
    const engine_t *e = ENGINES[t->eng_req % NENGINES];
    uint32_t i, n = 0, k = 0, idx[NPAGES];
    const char *pt = pg->scope == SC_ENGINE ? e->page_title[pg->id[0] != P_E0] : 0;   /* EDIT: the engine's */
    n = sec_page_list(pg->fam, pg->sec, idx);
    for (i = 0; i < n; i++)
        if (idx[i] == ui.page)
            k = i + 1u;
    if (pg->graph == GR_ROLL && !drum_track(t) && !detail_on()) {   /* piano roll: tinted rows' scale */
        str_cpy(ti, N_NOTE[(uint32_t)t->p[P_ROOT] % 12u], 4);
        str_cpy(ti + str_len(ti), " ", 4);
        str_cpy(ti + str_len(ti), N_SCALE[clamp(t->p[P_SCALE], 0, (int32_t)(sizeof N_SCALE / sizeof N_SCALE[0]) - 1)], 8);
    } else {
        /* the second GENERATION page reads "GENERATION 3/3", LFO 2 reads "LFO 2/3": the count separates them */
        const char *ti_page = str_eq(pg->title, "GENERATION 2") ? "GENERATION"
                              : str_eq(pg->title, "LFO 2")      ? "LFO"
                              : str_eq(pg->title, "SCL")        ? "SCALE"
                                                                : pg->title;
        str_cpy(ti, pt ? pt : grid_on() && !detail_on() ? "GRID" : ti_page, 12);
    }
    if (n > 1) {
        str_cpy(ti + str_len(ti), " ", 4);
        fmt_int(ti + str_len(ti), (int32_t)k);
        str_cpy(ti + str_len(ti), "/", 4);
        fmt_int(ti + str_len(ti), (int32_t)n);
    }
}
/* the strip's title: L centred (M when L lacks a glyph or is too wide) */
static void graph_title(void)
{
    char ti[20];
    const aafont_t *f = &AF_L;
    int32_t y;
    page_title(ti);
    if (!large_face_has(ti) || text_w(f, ti) > 220)
        f = &AF_M;
    y = f == &AF_L ? CAP_IN(L, LG_H_GRAPH) : CAP_IN(M, LG_H_GRAPH);
    GFX_HOOK_ALIGN(0, 0, 240, LG_H_GRAPH, AL_HV, "large strip title centred");
    cv_text_in(0, y, 240, f, ti, T_THEME, T_SURF);
}

/* MIXER's lane pages (graph_lanes): the bar each lane drew last, px (it falls 1 px a frame) */
static uint8_t lane_bar[NLANE] __attribute__((section(".pool")));
/* graph_signature: a lane page moves while a bar is still falling or the audio left a level since the last draw */
static int lanes_moving(uint32_t k)
{
    uint32_t l;
    for (l = 0; l < NLANE; l++)
        if (lane_bar[l] || drum_lane_meter[k][l])
            return 1;
    return 0;
}

static uint32_t graph_signature(void)
{
    const page_t *pg = cur_page();
    const track_t *t = TSEL;
    uint32_t h = 2166136261u, i;
    if (ui.home)
        return h ^ ui.frame;                         /* scope: every UI frame */
    h ^= (uint32_t)pg->graph * 131u + TSEL->eng_req + song.sel * 7777u + ui.page * 1291u;
    if (strip_kind() == SK_TAPE)                     /* MENU > LARGE: the tape transport strip */
        return h ^ ((uint32_t)song.g[G_TSPEED] * 7919u + (uint32_t)song.g[G_TWOW] * 104729u +
                    (uint32_t)song.g[G_TDROP] * 1299709u + (uint32_t)song.g[G_TAPEMODE] * 40503u + ui.frame);
    if (strip_kind() == SK_TITLE)                    /* MENU > LARGE: the page's title (its engine, its number) */
        return h ^ 0x5A17u;
    if (pg->graph == GR_LFO)                         /* its bar is the tempo's */
        h ^= beat_samples() * 2654435761u;
    if ((pg->graph == GR_LFO && t->p[P_LTRIG]) ||    /* TRIG FREE: the wave scrolls with the part's live phase */
        (pg->graph == GR_NONE && !(pg->scope == SC_ENGINE && ENGINES[t->eng_req % NENGINES] == &ENG_WT)) ||
        pg->graph == GR_ARP || pg->graph == GR_STEPS || pg->graph == GR_INS)
        h ^= ui.frame;                               /* live: the LFO's phase, the scope's trace, FX tech */
    for (i = 0; i < P_COUNT; i++)
        h = (h ^ (uint32_t)t->p[i]) * 16777619u;
    h ^= (uint32_t)TSEL->preset * 7u + (uint32_t)song.g[G_SLOT] * 13u + TSEL->user * 257u + up_gen * 7919u + ui.uslot * 104729u;
    if (pg->graph == GR_CHORD) {                     /* the last chord played */
        h = (h ^ (chord_last[song.sel].root + 131u * chord_last[song.sel].mask)) * 16777619u;
        for (i = 0; i < CHORD_MAX; i++)
            h = (h ^ chord_last[song.sel].note[i]) * 16777619u;
        h ^= (uint32_t)t->engine * 389u;             /* (MONO and kits follow the sounding engine) */
    }
    if (pg->graph == GR_MOD)                         /* the slot shown, slots 5..8 (outside p[]) */
        h = fnv(h ^ (mod_ui_slot + 1u) * 40503u, t->mx, sizeof t->mx);
    if (ui.pick)
        h ^= pk_sig();
    if (pg->graph == GR_SLCR) {                       /* step playing: SEND uses sl_bus + bus MODE */
        const track_t *pt = sl_trk_send(t) ? (const track_t *)&fx_bus_trk : t;
        const sl_t *ss = sl_shown(t);
        if (pt->p[P_SLCR] && ss)
            h ^= (ss->idx + 1u) * 2654435761u;
    }
    if (pg->graph == GR_IORD) {                      /* EFFECTS: slot, order, mixes, the TAPE route */
        uint32_t k;
        h ^= (ui.ior_sel + 1u) * 40503u + ((uint32_t)iord_bits(t) + 1u) * 7919u +
             ((uint32_t)t->p[P_CHOR] + 1u) * 2246822519u +
             ((uint32_t)t->p[P_DLY] + (uint32_t)t->p[P_REV] * 131u + 1u) * 16777619u +
             ((uint32_t)song.g[G_TAPEMODE] + 1u) * 2654435761u +
             ((uint32_t)t->p[P_TAPEMIX] + (uint32_t)song.g[G_TMIX] * 131u + 1u) * 374761393u;
        for (k = 0; k < FX_LIST_N; k++)
            h = h * 33u + fx_order_tbl[t - trk][k];
    }
    if (pg->graph == GR_SLOTS) {                     /* (a checksum over each slot) */
        for (i = 0; i < 4u; i++)
            h ^= (uint32_t)graph_project_used(i) << (20u + i);
        h += graph_pname_sig;
    }
    if (pg->graph == GR_DXSND)                       /* DRUM-X SOUND / TONE / MOVEMENT cards */
        h ^= dx_sig();
    if (pg->graph == GR_LANES)                       /* MIXER's lane meters while they move; mutes, the hot knob */
        h ^= (lanes_moving(trk_index(t)) ? ui.frame : 0u) + (ui.hot_t ? ui.hot_col + 1u : 0u) * 65537u +
             (uint32_t)dx_mute * 1299709u + (uint32_t)drum_mute[trk_index(t) % NPART] * 40503u;
    if (pg->graph == GR_EVENTS)                      /* AUTOMATION: the rows, the one selected, + ADD's place, PLAY,
                                                      * QUANTIZE */
        h = (h ^ ev_sig()) * 16777619u;
    if (pg->scope == SC_ENGINE && (ENGINES[t->eng_req % NENGINES] == &ENG_WHEEL || t->eng_req % NENGINES == ENGI_FM6 ||
                                   ENGINES[t->eng_req % NENGINES] == &ENG_WT))
        h ^= (ui.hot_t ? ui.hot_col + 1u : 0u) * 65537u;
    if ((pg->scope == SC_ENGINE || fop_page(pg->graph)) && t->eng_req % NENGINES == ENGI_FM6)   /* the patch (PAT's algorithm,
                                                     * levels, FB; the operator pages: the operator, the stage) */
        h ^= (fm6_pgen[(t - trk) % NTRK] + 1u) * 2246822519u + (fop_op + 1u) * 40503u + (fop_stg + 1u) * 7919u;
    if (pg->graph == GR_GENERATION)
        h = fnv(h, &t->generation, sizeof t->generation);
    if (pg->graph == GR_ROLL || pg->graph == GR_GENERATION) {
        uint32_t ph = song.playing ? t->seq_idx : 0xFFFFu;
        if (ph / 16u != ui.bank)
            ph = 0xFFFFu;                            /* the roll shows the cursor's bank only */
        h ^= steps_hash(t) + ph * 31u + ui.cursor * 7919u + ui.lane * 104723u + ui.bank * 613u +
             drum_mute[trk_index(t) % NPART] * 2654435761u;
        {                                            /* the parameter locks' marks (the roll, the grid) */
            uint64_t lk = motion_lock_steps(trk_index(t));
            h = (h ^ (uint32_t)lk ^ (uint32_t)(lk >> 32) * 2654435761u) * 16777619u;
        }
        if (detail_on())                             /* DETAIL: QUANTIZE (NUDGE's DIM), the lane named in the accent */
            h = (h ^ (0xD1u + (uint32_t)t->p[P_SQNT] * 31u + (ui.hot_t ? ui.hot_col + 1u : 0u) * 977u)) * 2654435761u;
        else if (pg->graph == GR_ROLL && !drum_track(t)) {   /* the roll: its view and the keys held */
            uint32_t held[4];
            pr_follow(t);
            pr_held(held);
            h = (h ^ (proll.lo + 1u + proll.rh * 256u)) * 16777619u;
            h = fnv(h, held, sizeof held);
        }
    }
    if (pg->graph == GR_SONG) {                      /* the song, its cursors, and the playing section's lock */
        h = fnv(h, &arr, sizeof arr);
        h = fnv(h, &arr_ui_sec, 1);
        h = fnv(h, &arr_ui_trk, 1);
        h = fnv(h, &arr_ui_ent, 1);
    }
    return h;
}
/* 4-letter engine tags of the preset list */
static const char *eng_abbr(const char *name)
{
    static const char *const A[][2] = {{"ANALOG", "ANLG"},
                                       {"PHASE", "PHAS"}, {"LOFI", "LOFI"},
                                       {"VOICE", "VOCL"}, {"TRIO", "TRIO"}, {"WHEEL", "WHEL"},
                                       {"PHYS", "PHYS"}, {"DRUM-X", "DRMX"},
                                       {"NOISE", "NOIS"}, {"FM6", "FM6"}, {"SLICE", "SLCE"},
                                       {"WAVETABLE", "WTBL"}};
    uint32_t i;
    for (i = 0; i < sizeof A / sizeof A[0]; i++)
        if (str_eq(name, A[i][0]))
            return A[i][1];
    return name;
}

/* a list row (17 px), in M as every list's (PRESETS, USER, PROJECT, AUTOMATION, MOD, the MENU): the selected
 * one a THEME bar with INK text; tag at x 14 (a preset tag, DRUM, ends near x 57), the name from x nx */
#define LIST_Y(k) (3 + 17 * (int32_t)(k))
#define LIST_TY CAP_IN(M, 16)                           /* a row's text: its capitals rows 2 .. 12 of the row */
#define LIST_NX 64
#define PK_NX 88                                        /* pick tags (INSERT, SLICER) run past a preset tag */
static void list_row(int32_t y, int sel, const char *tag, uint16_t tc, const char *name, uint16_t nc, int32_t x1,
                     int32_t nx)
{
    uint16_t bg = sel ? T_THEME : T_SURF;
    if (sel)
        cv_rrect(6, y, 228, 16, 4, T_THEME, T_SURF);
    GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
    cv_text_on(14, y + LIST_TY, &AF_M, tag, sel ? T_INK : tc, bg);
    if (name[0])
        GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
    cv_free_text(nx, y + LIST_TY, &AF_M, name, sel ? T_INK : nc, bg, x1 - nx);
}
/* an empty list: a title and a hint, centred */
static void note_line(int32_t y, const char *s, uint16_t fg)   /* centred S; "[K2] ADD PATTERN": a key hint */
{
    uint32_t n;
    int32_t id = kc_tag(s, &n);
    if (id < 0) {
        GFX_HOOK_ALIGN(0, 0, 240, 0, AL_H, "panel note centred");
        cv_text_in(0, y, 240, &AF_S, s, fg, T_SURF);
        return;
    }
    s += n;
    while (*s == ' ')
        s++;
    GFX_HOOK_ALIGN(0, 0, 240, 0, AL_H | AL_N(2), "panel note hint centred");
    cv_text_on(cv_keycap(HALF_UP(240 - kh_ink((uint32_t)id, s)), y - CAP_IN(S, KC_H), (uint32_t)id, T_KEY, T_INK, T_SURF)
                   + KH_GAP,
               y, &AF_S, s, fg, T_SURF);
}
static void panel_note(const char *a, const char *b, const char *c)
{
    GFX_HOOK_ALIGN(0, 0, 240, 0, AL_H, "panel note centred");
    cv_text_in(0, 30, 240, &AF_M, a, T_TEXT, T_SURF);
    if (b) note_line(60, b, T_MID);
    if (c) note_line(82, c, T_DIM);
}
/* the same title led by an icon (16 px, the accent's: the header message's, ui_draw.c draw_head) in the middle of
 * the panel: the title's capitals centred up and down in it, the icon's ink on them; across, the pair centred by
 * its ink */
#define PA_GAP 6                                        /* icon ink -> title ink (setup_title's) */
static void panel_alert(uint32_t id, const char *a)
{
    int32_t bi[4], bt[4], x, y = CAP_IN(M, (int32_t)graph_h());
    icon_ink(16, id, bi);
    text_ink(&AF_M, a, bt);
    x = HALF_UP(240 - (bi[2] - bi[0] + PA_GAP + bt[2] - bt[0])) - bi[0];
    GFX_HOOK_ALIGN(0, 0, 240, 0, AL_H | AL_N(2), "panel alert centred");
    GFX_HOOK_ALIGN(0, y + AF_M_CAP_Y, 0, y + AF_M_CAP_Y + AF_M_CAP_H, AL_V | AL_PASS, "panel alert icon on its title's line");
    cv_icon_in(x, y + AF_M_CAP_Y, 0, AF_M_CAP_H, 16, id, T_ACCENT, T_SURF);
    GFX_HOOK_ALIGN(0, 0, 0, (int32_t)graph_h(), AL_V | AL_PASS, "panel alert title in the panel's middle");
    cv_text_on(x + bi[2] + PA_GAP - bt[0], y, &AF_M, a, T_TEXT, T_SURF);
}

/* preset browser: the global list (every engine), the current one selected; tag DIM, name TEXT,
 * favourites starred (the accent), the selected row's suggested pattern at its right */
static void graph_browse(void)
{
    uint32_t total, cur = preset_pos(&total), e, k;
    int32_t row;
    if (!total) {
        char b[24];
        if (list_mode() == 1u) {
            panel_note("NO FAVORITES", "LIST ALL TO ADD SOUNDS", 0);
            return;
        }
        str_cpy(b, "NO ", sizeof b);                    /* a category with no sound (OTHER: tag your own) */
        str_cpy(b + 3, list_name(list_mode()), sizeof b - 3);
        str_cpy(b + str_len(b), " SOUNDS", sizeof b - str_len(b));
        panel_note(b, "[K4] ANOTHER LIST", "TAG YOURS WHEN SAVING");
        return;
    }
    for (row = -3; row <= 3; row++) {
        int32_t y = LIST_Y(row + 3);
        char tag[6], nm[13];
        uint32_t index = preset_visible(cur, total, (uint32_t)(row + 3));
        int sel = index == cur;
        if (index >= total) continue;
        e = preset_at(index, &k);
        if (e == NENGINES) {                             /* user preset: "U07" and its name */
            up_slot_label(tag, k);
            up_name(k, nm);
        } else {
            str_cpy(tag, eng_abbr(ENGINES[e]->name), sizeof tag);
            str_cpy(nm, ENGINES[e]->presets[k].name, sizeof nm);
        }
        list_row(y, sel, tag, T_DIM, nm, T_TEXT, 212, LIST_NX);
        if (favorite_has(e, k)) {
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row star centred up/down");
            cv_icon_in(214, y, 0, 16, 12, ICON_X_STAR, sel ? T_INK : T_ACCENT, sel ? T_THEME : T_SURF);
        }
    }
}
/* the EDIT layer (ui_layer.c): the sound loaded, as the browser's selected row: "03" (its place in KNOB 2's list,
 * the engine's sounds) or "U07", the name, the star of a favourite */
static void engine_sound_row(int32_t y)
{
    const engine_t *e = ENGINES[TSEL->eng_req % NENGINES];
    uint32_t total, cur = eng_list_pos(&total), u = user_of(TSEL);
    char tag[6], nm[13];
    int fav = preset_favorite();
    if (u < UP_SLOTS) {
        up_slot_label(tag, u);
        up_name(u, nm);
    } else {
        tag[0] = (char)('0' + (cur + 1u) / 10u % 10u);
        tag[1] = (char)('0' + (cur + 1u) % 10u);
        tag[2] = 0;
        str_cpy(nm, e->npresets ? e->presets[TSEL->preset % e->npresets].name : "", sizeof nm);
    }
    list_row(y, 1, tag, T_DIM, nm, T_TEXT, fav ? 212 : 232, LIST_NX);
    if (fav) {
        GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row star centred up/down");
        cv_icon_in(214, y, 0, 16, 12, ICON_X_STAR, T_INK, T_THEME);
    }
    (void)total;
}
/* user preset slots around the selected one: "U07  NAME" / EMPTY */
static void graph_user(void)
{
    int32_t row, first = clamp((int32_t)ui.uslot - 3, 0, UP_SLOTS - 7);
    for (row = 0; row < 7; row++) {
        uint32_t k = (uint32_t)(first + row);
        char tag[4], nm[13];
        int used = up_used(k);
        up_slot_label(tag, k);
        if (used)
            up_name(k, nm);
        else
            str_cpy(nm, "--", sizeof nm);
        list_row(LIST_Y(row), k == ui.uslot, tag, T_MID, nm, used ? T_TEXT : T_DIM, 232, LIST_NX);
    }
}
/* the AUTOMATION rows' columns (M): the kind at 14 (LOCK AUTO STEP ENABLED), the step / ENABLED's ON at EV_SX, the
 * name / QUANTIZE's ON at EV_NX (QUANTIZE ends at x 86), the value right at 226 */
#define EV_SX 74
#define EV_NX 96
/* a row's value (M) and its unit (S, on the value's baseline, as a card's) ending at x 226; the value's left x */
static int32_t ev_value(int32_t y, const char *v, const char *unit, uint16_t fg, uint16_t bg)
{
    int32_t x = 226;
    GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
    if (unit && unit[0]) {
        GFX_HOOK_ALIGN(0, 0, 0, y + LIST_TY + AF_M.asc, AL_B, "list row unit on its value's baseline");
        x = cv_text_r(x, y + LIST_TY + AF_M.asc - AF_S.asc, &AF_S, unit, fg, bg) - 2;
    }
    return cv_text_r(x, y + LIST_TY, &AF_M, v, fg, bg);
}
/* #223: flat full-screen pick list (AUTOMATION PARAM, MOD DST) */
static void graph_pick(void)
{
    int32_t row, first = clamp((int32_t)pk_cur - 3, 0, (int32_t)pk_n > 7 ? (int32_t)pk_n - 7 : 0);
    for (row = 0; row < 7 && (uint32_t)(first + row) < pk_n; row++) {
        uint32_t k = (uint32_t)(first + row);
        const pk_row_t *r = &pk_rows[k];
        list_row(LIST_Y(row), k == pk_cur, pk_tag(r), T_MID, pk_label(r), T_TEXT, 232, PK_NX);
    }
}

/* PUNCH LANE (ui_events.c lane_list): the runs around the one selected, "05-08" and the effect; an empty lane
 * NO PUNCH-INS */
static void graph_lane(void)
{
    uint32_t n = ev_list(ev_rw), cur = ev_row(n), k, c, s;
    int32_t row, first = clamp((int32_t)cur - 3, 0, (int32_t)n > 7 ? (int32_t)n - 7 : 0);
    for (row = 0; row < 7 && (uint32_t)(first + row) < n; row++) {
        int32_t y = LIST_Y(row);
        char b[8];
        uint16_t bg;
        k = (uint32_t)(first + row);
        c = ev_rw[k];
        bg = k == cur ? T_THEME : T_SURF;
        if (k == cur)
            cv_rrect(6, y, 228, 16, 4, T_THEME, T_SURF);
        GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
        if (c >> 8 < EVK_RUN) {
            cv_text_on(14, y + LIST_TY, &AF_M, "NO PUNCH-INS", T_DIM, bg);
            break;
        }
        s = (c & 63u) + 1u;
        b[0] = (char)('0' + s / 10u);
        b[1] = (char)('0' + s % 10u);
        b[2] = '-';
        s = lane_end(c) + 1u;
        b[3] = (char)('0' + s / 10u);
        b[4] = (char)('0' + s % 10u);
        b[5] = 0;
        cv_text_on(14, y + LIST_TY, &AF_M, b, k == cur ? T_INK : T_MID, bg);
        GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
        cv_text_on(EV_NX, y + LIST_TY, &AF_M, PF_CELL[(c >> 8) - EVK_RUN], k == cur ? T_INK : T_TEXT, bg);
    }
}

/* SEQ > AUTOMATION (ui_events.c): the track's rows around the one selected: QUANTIZE first (ON / OFF and the steps
 * nudged), ENABLED (ON / OFF and the counts), a divider under the two, then a row each: the kind (LOCK in the accent,
 * AUTO; STEP: a step's CHANCE, RATCH, NUDGE or VEL, a NUDGE or VEL that does not play DIM), the step, the name, the
 * value at the right; the last row + ADD (LOCK, CHANCE, RATCH, NUDGE or VEL: what OCT+ adds). No rows between the
 * settings and + ADD: a DIM NO AUTOMATION there, + ADD one row lower */
static void graph_events(void)
{
    const track_t *t = TSEL;
    uint32_t n = ev_list(ev_rw), cur = ev_row(n), k;
    int32_t row, first = clamp((int32_t)cur - 3, 0, (int32_t)n > 7 ? (int32_t)n - 7 : 0);
    int empty = n == 3u;                             /* (then first is 0: + ADD is row 2) */
    for (row = 0; row < 7 && (uint32_t)(first + row) < n; row++) {
        int32_t y = LIST_Y(row + (empty && row == 2));
        int sel;
        uint16_t bg, c;
        k = (uint32_t)(first + row);
        c = ev_rw[k];
        sel = k == cur;
        bg = sel ? T_THEME : T_SURF;
        if (sel)
            cv_rrect(6, y, 228, 16, 4, T_THEME, T_SURF);
        if (k == 1u)                                 /* under the settings, scrolling with them */
            cv_rule(6, y + 16, 228, 1);
        if (c >> 8 == EVK_ADD) {
            if (empty) {
                GFX_HOOK_ALIGN(0, LIST_Y(2), 0, LIST_Y(2) + 16, AL_V, "list row text centred up/down");
                cv_text_on(14, LIST_Y(2) + LIST_TY, &AF_M, "NO AUTOMATION", T_DIM, T_SURF);
            }
            ev_fix();
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
            cv_text_on(14, y + LIST_TY, &AF_M, ui.ev_id == EV_CHANCE ? "+ ADD CHANCE" : ui.ev_id == EV_RATCH ?
                       "+ ADD RATCH" : ui.ev_id == EV_NUDGE ? "+ ADD NUDGE" : ui.ev_id == EV_VEL ?
                       (ui.ev_vel ? "+ HIDE VEL" : "+ SHOW VEL") : "+ ADD LOCK", sel ? T_INK : T_DIM, bg);
            break;
        }
        if (c >> 8 == EVK_TOP) {                     /* ENABLED ON / OFF, the counts: "EVENT 3  LOCK 2" (S when M
                                                      * would reach the ON / OFF) */
            char b[24];
            int32_t x;
            str_cpy(b, "EVENT ", sizeof b);
            fmt_int(b + str_len(b), (int32_t)(motion_count(t) - motion_lock_count(t)));
            str_cpy(b + str_len(b), "  LOCK ", sizeof b - str_len(b));
            fmt_int(b + str_len(b), (int32_t)motion_lock_count(t));
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
            cv_text_on(14, y + LIST_TY, &AF_M, "ENABLED", sel ? T_INK : T_MID, bg);
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
            x = cv_text_on(EV_SX, y + LIST_TY, &AF_M, motion_enabled(t) ? "ON" : "OFF",
                           sel ? T_INK : motion_enabled(t) ? T_TEXT : T_DIM, bg);
            if (226 - text_w(&AF_M, b) < x + 8) {
                GFX_HOOK_ALIGN(0, 0, 0, y + LIST_TY + AF_M.asc, AL_B, "list row counts on the row's baseline");
                cv_text_r(226, y + LIST_TY + AF_M.asc - AF_S.asc, &AF_S, b, sel ? T_INK : T_MID, bg);
            } else {
                GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
                cv_text_r(226, y + LIST_TY, &AF_M, b, sel ? T_INK : T_MID, bg);
            }
            continue;
        }
        if (c >> 8 == EVK_QNT) {                     /* QUANTIZE ON / OFF (1.2), the steps nudged: "NUDGED 3" */
            char b[16];
            str_cpy(b, "NUDGED ", sizeof b);
            fmt_int(b + str_len(b), (int32_t)ev_nudged(t));
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
            cv_text_on(14, y + LIST_TY, &AF_M, "QUANTIZE", sel ? T_INK : T_MID, bg);
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
            cv_text_on(EV_NX, y + LIST_TY, &AF_M, t->p[P_SQNT] ? "ON" : "OFF", sel ? T_INK : T_TEXT, bg);
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
            cv_text_r(226, y + LIST_TY, &AF_M, b, sel ? T_INK : T_MID, bg);
            continue;
        }
        if (c >> 8 != EVK_REC) {                     /* a step's CHANCE / RATCH / NUDGE: "STEP 05 CHANCE  50%" */
            uint32_t s = c & 0xFFu, kd = c >> 8;
            int32_t v = ev_sval(&t->step[s], kd);
            uint16_t vc = (kd == EVK_NUDGE && !ev_nudge_plays(t, &t->step[s])) ||   /* (QUANTIZE ON ..) */
                          (kd == EVK_VEL && !ev_vel_plays(&t->step[s])) ? T_DIM : T_TEXT;
            char b[8];
            b[0] = (char)('0' + (s + 1u) / 10u);
            b[1] = (char)('0' + (s + 1u) % 10u);
            b[2] = 0;
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
            cv_text_on(14, y + LIST_TY, &AF_M, "STEP", sel ? T_INK : T_MID, bg);
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
            cv_text_on(EV_SX, y + LIST_TY, &AF_M, b, sel ? T_INK : T_MID, bg);
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
            cv_text_on(EV_NX, y + LIST_TY, &AF_M, kd == EVK_CHANCE ? "CHANCE" : kd == EVK_RATCH ? "RATCH" :
                       kd == EVK_VEL ? "VEL" : "NUDGE", sel ? T_INK : vc, bg);
            if (kd == EVK_CHANCE || kd == EVK_VEL) {
                fmt_int(b, v);
            } else if (kd == EVK_RATCH) {
                b[0] = 'x';
                b[1] = (char)('0' + v);
                b[2] = 0;
            } else {                                 /* "+3" "/16" */
                ev_nudge_fmt(b, v);
            }
            ev_value(y, b, kd == EVK_CHANCE ? "%" : kd == EVK_NUDGE ? "/16" : "", sel ? T_INK : vc, bg);
            continue;
        }
        {
            const motion_event_t *e = &motion.event[c & 0xFFu];
            uint32_t id = MOTION_ID(e), lock = (e->param & MOTION_LOCK) != 0u;
            char b[16], nm[12];
            const char *unit;
            const param_desc_t *d = track_desc(t, id);
            int32_t x;
            b[0] = (char)('0' + ((e->place & 63u) + 1u) / 10u);
            b[1] = (char)('0' + ((e->place & 63u) + 1u) % 10u);
            b[2] = 0;
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
            cv_text_on(14, y + LIST_TY, &AF_M, lock ? "LOCK" : "AUTO", sel ? T_INK : lock ? T_ACCENT : T_MID, bg);
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
            cv_text_on(EV_SX, y + LIST_TY, &AF_M, b, sel ? T_INK : T_MID, bg);
            if (id == MFX_BEND) {                   /* 1/16 semitones -> cents, rounded; not ATK's F_TIME */
                fmt_int(b, (e->value * 25 + (e->value >= 0 ? 2 : -2)) / 4);
                unit = "c";
            } else {
                param_format(d, e->value, b, &unit);
            }
            ev_name(t, id, nm);
            x = ev_value(y, b, unit, sel ? T_INK : T_TEXT, bg);
            GFX_HOOK_ALIGN(0, y, 0, y + 16, AL_V, "list row text centred up/down");
            cv_free_text(EV_NX, y + LIST_TY, &AF_M, nm, sel ? T_INK : T_TEXT, bg, x - 8 - EV_NX);
        }
    }
}
/* a small infinity mark: two diamonds sharing a vertex, SONG_INF_W px wide, centred on cy at x */
#define SONG_INF_W 8
static void song_inf(int32_t x, int32_t cy, uint16_t c)
{
    cv_line(x, cy, x + 1, cy - 2, c); cv_line(x + 1, cy - 2, x + 3, cy, c);
    cv_line(x + 3, cy, x + 1, cy + 2, c); cv_line(x + 1, cy + 2, x, cy, c);
    cv_line(x + 4, cy, x + 5, cy - 2, c); cv_line(x + 5, cy - 2, x + 7, cy, c);
    cv_line(x + 7, cy, x + 5, cy + 2, c); cv_line(x + 5, cy + 2, x + 4, cy, c);
}
/* diagonal 1 px lines 4 px apart inside the box (x, y, w, h), clear of its 1 px border */
static void song_hatch(int32_t x, int32_t y, int32_t w, int32_t h, uint16_t c)
{
    int32_t x0 = x + 1, x1 = x + w - 1, y0 = y + 1, y1 = y + h - 2, k;
    if (x1 <= x0 || y1 <= y0)
        return;
    for (k = x0 + y0 + 1; k < x1 + y1; k += 4) {
        int32_t ax = k - y1 > x0 ? k - y1 : x0, ay = k - ax;
        int32_t bx = x1 < k - y0 ? x1 : k - y0, by = k - bx;
        cv_line(ax, ay, bx, by, c);
    }
}
/* graph_song's widths: et's share of span pixels of total (et <= total, total > 0). JieLi's toolchain links no 64-bit
 * divide (__udivdi3), so both drop to 24 bits first. */
static int32_t song_px(uint64_t et, uint64_t total, int32_t span)
{
    while (total >> 24) {
        total >>= 1;
        et >>= 1;
    }
    return (int32_t)((uint32_t)et * (uint32_t)span / (uint32_t)total);
}
/* SONG (GLO 2/2): the selected section as a proportional timeline. A header ("N STEPS" right), then a lane per track: its
 * name, and its list as blocks as wide as each entry lasts (a sequence RAISE with its number, a pause SURF outlined MID and named "-n"),
 * the cursor entry THEME outlined ACCENT; the empty track keeps a RAISE guide, the append point (cursor at ADD) a
 * 1 px ACCENT tick. A list shorter than the section loops on its own: its repeats draw DIM and hatched, the
 * numbers kept, every repeat on its infinity mark, so the space after the list's own entries reads as a loop, not
 * silence. */
static void graph_song(void)
{
    int32_t gh = (int32_t)graph_h(), x0 = 32, x1 = 228, lane_h = (gh - 17 - 3 - 3 * 3) / 4, t, i;
    uint32_t sec = arr_ui_sec, curtrk = arr_ui_trk, total = arr_sec_steps(sec);
    uint64_t total_time = arr_sec_time(sec);
    char b[16];
    fmt_int(b, (int32_t)total);
    str_cpy(b + str_len(b), " STEPS", sizeof b - str_len(b));
    cv_text_r(228, 3, &AF_S, b, T_DIM, T_SURF);
    for (t = 0; t < (int32_t)NTRK; t++) {
        int32_t ly = 17 + t * (lane_h + 3), x = x0, ax, n = (int32_t)arr_list_n(sec, (uint32_t)t);
        int32_t cur = (uint32_t)t == curtrk ? (int32_t)arr_ui_ent : -1;   /* (the cursor draws on its track only) */
        uint64_t unit = (uint64_t)div_samples((uint32_t)trk[(uint32_t)t].p[P_SDIV]), cyc;
        b[0] = 'T';
        b[1] = (char)('1' + t);
        b[2] = 0;
        GFX_HOOK_ALIGN(0, ly, 0, ly + lane_h, AL_V, "song track label centred up/down");
        cv_text_on(10, ly + CAP_IN(S, lane_h), &AF_S, b, (uint32_t)t == curtrk ? T_ACCENT : T_DIM, T_SURF);
        cv_rect(x0, ly + lane_h, x1 - x0, 1, T_RAISE);
        if (!n) {
            if (lane_h >= AF_S.asc) {
                GFX_HOOK_ALIGN(0, ly, 0, ly + lane_h, AL_V, "song silent label centred up/down");
                cv_text_on(x0 + 2, ly + CAP_IN(S, lane_h), &AF_S, "SILENT", T_DIM, T_SURF);
            }
            if (cur == n)                              /* the empty list's append point */
                cv_rect(x0, ly, 1, lane_h, T_ACCENT);
            continue;
        }
        for (i = 0; i < n; i++) {
            uint32_t e = arr_entry(&arr.sec[sec][(uint32_t)t], (uint32_t)i);
            uint64_t et = (uint64_t)arr_ent_len(sec, (uint32_t)t, (uint32_t)i) * unit;
            int32_t w = song_px(et, total_time, x1 - x0), bw, tw;
            uint16_t fill = i == cur ? T_THEME : e >= PB_N ? T_SURF : T_RAISE;
            uint16_t lc = i == cur ? T_INK : e >= PB_N ? T_DIM : T_TEXT;
            if (w < 1)
                w = 1;
            if (x + w > x1)
                w = x1 - x;
            bw = w > 1 ? w - 1 : 1;
            cv_rect(x, ly, bw, lane_h, fill);
            if (i == cur)
                cv_frame(x, ly, bw, lane_h, T_ACCENT);
            else if (e >= PB_N)
                cv_frame(x, ly, bw, lane_h, T_MID);
            if (e < PB_N) {
                b[0] = (char)('1' + e);
                b[1] = 0;
            } else {
                b[0] = '-';
                fmt_int(b + 1, (int32_t)ARR_PAUSE[e - PB_N]);
            }
            tw = text_w(&AF_S, b);
            if (w >= tw + 6) {
                GFX_HOOK_ALIGN(0, ly, 0, ly + lane_h, AL_V, "song entry label centred up/down");
                cv_text_on(x + (w - tw) / 2, ly + CAP_IN(S, lane_h), &AF_S, b, lc, fill);
            }
            x += w;
        }
        ax = x;                                    /* the append point (cursor at ADD) */
        for (i = 0, cyc = 0; i < n; i++)
            cyc += (uint64_t)arr_ent_len(sec, (uint32_t)t, (uint32_t)i) * unit;
        for (i = 0; cyc < total_time && x < x1; i = (i + 1) % n) {   /* the list repeats on its own (arrange.c) */
            uint32_t e = arr_entry(&arr.sec[sec][(uint32_t)t], (uint32_t)i);
            uint64_t et = (uint64_t)arr_ent_len(sec, (uint32_t)t, (uint32_t)i) * unit;
            int32_t w = song_px(et, total_time, x1 - x0), bw, tw, gx;
            if (w < 1)
                w = 1;
            if (x + w > x1)
                w = x1 - x;
            bw = w > 1 ? w - 1 : 1;
            cv_frame(x, ly, bw, lane_h, T_RAISE);
            song_hatch(x, ly, bw, lane_h, T_RAISE);
            if (e < PB_N) {
                b[0] = (char)('1' + e);
                b[1] = 0;
            } else {
                b[0] = '-';
                fmt_int(b + 1, (int32_t)ARR_PAUSE[e - PB_N]);
            }
            tw = text_w(&AF_S, b);
            gx = SONG_INF_W + 2;                   /* every repeat carries the infinity mark */
            if (w >= tw + gx + 6) {
                int32_t tx = x + (w - tw - gx) / 2;
                song_inf(tx, ly + CAP_IN(S, lane_h) + AF_S_CAP_Y + AF_S_CAP_H / 2, T_DIM);
                cv_text_on(tx + gx, ly + CAP_IN(S, lane_h), &AF_S, b, T_DIM, T_SURF);
            }
            x += w;
        }
        if (cur == n && n < (int32_t)ARR_ENT)      /* the append point: over the repeats, so it stays seen */
            cv_rect(ax, ly, 1, lane_h, T_ACCENT);
    }
}
/* project slots: the name (none: USED) / EMPTY, the selected one filled */
static void graph_slots(void)
{
    uint32_t i;
    for (i = 0; i < 4u; i++) {
        int32_t y = 12 + (int32_t)i * 26;
        char b[4];
        int sel = (int32_t)i + 1 == song.g[G_SLOT], used = graph_project_used(i);
        const char *n = graph_project_name(i);
        b[0] = (char)('A' + i);
        b[1] = 0;
        list_row(y, sel, b, T_MID, !used ? "--" : n[0] ? n : "USED", used ? T_TEXT : T_DIM, 232, LIST_NX);
    }
}
/* MIXER page: four SURF columns, one under each card: three 12 px status squares (track #, REC circle, MUTE icon
 * or S when SOLO — PLAY, KNOB 4), the sound's short name, the LEVEL knob (dB inside) with the output meter beside
 * it, then the PAN and REV knobs (P / R inside, values under). Knobs: a 270 degree ring, the track RAISE, the value
 * arc THEME (the knob just turned: ACCENT; muted: DIM); PAN from 12 o'clock. Each column is its own canvas with its
 * own signature:
 * while the transport runs only the meters move. */
#define TS_MY 44                                     /* meter slot: beside LEVEL */
#define TS_MH 32
#define KB_X 4                                       /* LEVEL knob: box 4..37 x 42..75, centre (21, 59) */
#define KB_Y 42                                      /* a little lower: closer to PAN / REV */
#define KS_Y 80                                      /* PAN / REV: pulled up toward LEVEL */
#define MB_S 12                                      /* status squares: track #, REC, MUTE / SOLO */
#define MB_G 3
/* REC mark in the square at (x, y): filled while recording, ring when armed (no mark when off) */
static void mixer_rec_mark(int32_t x, int32_t y, uint32_t st)
{
    int32_t cx = x + MB_S / 2, cy = y + MB_S / 2, r = 3, dx, dy;
    GFX_HOOK_ALIGN(x, y, x + MB_S, y + MB_S, AL_HV, "mixer REC in its square");
    for (dy = -r; dy <= r; dy++)
        for (dx = -r; dx <= r; dx++) {
            int32_t d2 = dx * dx + dy * dy;
            if (st == 1u ? d2 <= r * r : (d2 >= (r - 1) * (r - 1) && d2 <= r * r))
                cv_rect(cx + dx, cy + dy, 1, 1, T_REC);
        }
    GFX_HOOK_ITEM(cx - r, cy - r, cx + r + 1, cy + r + 1);
}
/* track cushion always; REC / MUTE / SOLO squares only when active (no empty backgrounds). st: 1 REC, 2 ARM,
 * 3 PLAY OFF (mute icon), 4 SOLO ("S"); mute is only dimming of the column (trk_heard) */
static void mixer_status(uint32_t c, uint32_t sel, uint32_t st, uint32_t mute, uint32_t hot, int32_t y)
{
    int32_t x = 4;
    uint16_t fill;
    (void)mute;
    GFX_HOOK_ALIGN(x, y, x + MB_S, y + MB_S, AL_HV, "mixer track number in its square");
    cv_icon_on(x, y, MB_S, trk_icon(c, 1), sel ? T_ACCENT : T_MID, T_SURF);
    x += MB_S + MB_G;
    if (st == 1u || st == 2u) {
        cv_rrect(x, y, MB_S, MB_S, 2, T_RAISE, T_SURF);
        mixer_rec_mark(x, y, st);
    }
    x += MB_S + MB_G;
    if (st == 3u || st == 4u) {                       /* PLAY OFF: mute icon; SOLO: S (KNOB 4) */
        fill = hot == 4u ? T_ACCENT : T_KEY;
        cv_rrect(x, y, MB_S, MB_S, 2, fill, T_SURF);
        if (st == 4u) {
            GFX_HOOK_ALIGN(x, y, x + MB_S, y + MB_S, AL_HV, "mixer SOLO S in its square");
            cv_text_in(x, y + CAP_IN(S, MB_S), MB_S, &AF_S, "S", T_INK, fill);
        } else {
            GFX_HOOK_ALIGN(x, y, x + MB_S, y + MB_S, AL_HV, "mixer MUTE in its square");
            cv_icon_in(x, y, MB_S, MB_S, 12, ICON_MUTE, T_INK, fill);
        }
    }
}
static struct {
    uint32_t col[NTRK];
    uint8_t meter[NTRK];
} ts __attribute__((section(".pool")));                /* main loop only: off the audio .bss budget */

static int32_t meter_px_w(int32_t a, int32_t span)   /* |sample| (Q15) -> px: 60 dB over span */
{
    int32_t lg = 0, v;
    if (a < 64)
        return 0;
    while ((a >> lg) > 1)
        lg++;
    v = lg * 8 + (((a << 3) >> lg) & 7);             /* 8 log2(a): 48 (-54 dB) .. 128 (+6 dB) */
    return clamp((v - 48) * span / 80, 0, span);
}
static int32_t meter_px(int32_t a) { return meter_px_w(a, TS_MH - 2); }

/* a knob's ring: 270 degrees (7:30 .. 4:30 o'clock), 2 px, anti-aliased, from the quadrant mask of its size
 * (tools/gen_aa_keycaps.py: coverage and angle; the other three quadrants mirror it, no trigonometry here).
 * Box top-left (x, y), outer radius r. Angles: 1/1024 turn from 12 o'clock, clockwise, -384 .. 384; the value
 * arc is lo .. hi (in vc), the rest of the ring the track (tr); bg lies under the ring */
#define KA_END 384
static void knob_arc(int32_t x, int32_t y, int32_t r, const uint8_t *cov, const uint8_t *ang, int32_t lo, int32_t hi,
                     uint16_t tr, uint16_t vc, uint16_t bg)
{
    const uint8_t *rt = ramp(tr, bg), *rv = ramp(vc, bg);
    int32_t i, j, m;
    for (j = 0; j < r; j++)
        for (i = 0; i < r; i++) {
            uint32_t k = (uint32_t)(j * r + i), a = (cov[k >> 1] >> ((k & 1u) ? 0 : 4)) & 15u;
            int32_t q = ang[k];
            if (!a)
                continue;
            for (m = 0; m < 4; m++) {                /* top right, bottom right, bottom left, top left */
                int32_t s = m == 0 ? q : m == 1 ? 512 - q : m == 2 ? q - 512 : -q;
                int32_t px = m < 2 ? x + r + i : x + r - 1 - i, py = (m == 0 || m == 3 ? y + r - 1 - j : y + r + j) + cv_oy;
                if (s < -KA_END || s > KA_END || (uint32_t)px >= cv_w || (uint32_t)py >= cv_h)
                    continue;
                cv_nput((uint32_t)py * cv_w + (uint32_t)px, (s >= lo && s <= hi ? rv : rt)[a]);
            }
        }
}
/* value v of lo..hi as an arc: from the start, or (bipolar, lo < 0) from 12 o'clock with a 1 px nub at 0 */
static void knob(int32_t x, int32_t y, int32_t r, const uint8_t *cov, const uint8_t *ang, int32_t v, int32_t lo,
                 int32_t hi, uint16_t vc)
{
    int32_t a0, a1;
    if (lo < 0) {
        int32_t s = v * KA_END / (v < 0 ? -lo : hi);
        a0 = (s < 0 ? s : 0) - 8;
        a1 = (s > 0 ? s : 0) + 8;
    } else {
        a0 = -KA_END;
        a1 = v > lo ? -KA_END + (v - lo) * 2 * KA_END / (hi - lo) : -KA_END - 1;
    }
    knob_arc(x, y, r, cov, ang, a0, a1, T_RAISE, vc, T_SURF);
}

static uint32_t trk_level(uint32_t c) { return (uint32_t)trk[c].p[P_LEVEL] & 127u; }   /* LEVEL 0..127 */

static void trk_short_name(uint32_t c, char *b)      /* the track's sound, b holds 13 */
{
    const track_t *t = &trk[c];
    const engine_t *e = ENGINES[t->eng_req % NENGINES];
    if (user_of(t) < UP_SLOTS)
        up_name(user_of(t), b);
    else if (e->npresets)
        str_cpy(b, e->presets[t->preset % e->npresets].name, 13);
    else
        str_cpy(b, e->name, 13);
}

/* MENU > LARGE: the four tracks in the strip under the tall cards (57 x LG_H_GRAPH each): status squares as on the
 * full mixer, the sound's name, LEVEL as a gauge (THEME: the cards'), the output meter under it (MID); muted: DIM */
#define TSS_GY 40                                    /* the LEVEL gauge, 3 px */
#define TSS_MY 48                                    /* the meter, 3 px */
static void track_strip(uint32_t c, uint32_t sel, uint32_t st, uint32_t mute, uint32_t arm, uint32_t hot, uint32_t lvl,
                        const char *b)
{
    int32_t gw = CARD_W - 10, m = ts.meter[c] * gw / (TS_MH - 2), fx = (int32_t)lvl * gw / 127;
    uint16_t vc = mute ? T_DIM : T_THEME;
    (void)arm;
    cv_begin(CARD_W, LG_H_GRAPH, T_BG);
    cv_rrect(0, 0, CARD_W, LG_H_GRAPH, 5, T_SURF, T_BG);
    mixer_status(c, sel, st, mute, hot, 4);
    cv_free_text(5, 20, &AF_S, b, mute ? T_DIM : sel ? T_TEXT : T_MID, T_SURF, CARD_W - 10);
    {
        int32_t w = fx < 3 ? 3 : fx;
        uint16_t gc = hot == 1u ? T_ACCENT : vc;
        cv_rrect(5, TSS_GY, gw, 3, 1, ux.style ? T_LINE : T_BG, T_SURF);
        cv_rrect(5, TSS_GY, w, 3, 1, gc, T_BG);
        cv_rect(5 + w, TSS_GY - 1, 1, 5, gc);            /* 0.9: 1 px end line at the fill's tip */
    }
    cv_rrect(5, TSS_MY, gw, 3, 1, T_RAISE, T_SURF);
    if (m)
        cv_rrect(5, TSS_MY, m < 3 ? 3 : m, 3, 1, T_MID, T_RAISE);
    cv_blit((uint32_t)CARD_X(c), LG_Y_GRAPH);
}
static void draw_tracks(void)
{
    uint32_t c, sk = strip_kind() == SK_TRK;
    if (ui.force) {                                  /* the BG beside the columns only, they cover the rest (#181: */
        draw_gaps(graph_y(), graph_h());             /* the whole panel cleared first flashed on every sound load and
                                                      * track change); LINE: divided as the cards above */
        for (c = 0; c < NTRK; c++)
            ts.meter[c] = 0;
    }
    for (c = 0; c < NTRK; c++) {
        track_t *t = &trk[c];
        uint32_t sel = c == song.sel, lvl = trk_level(c);
        uint32_t mode = t->p[P_MUTE] == PLAY_SOLO ? (uint32_t)PLAY_SOLO : t->p[P_MUTE] == PLAY_OFF ? (uint32_t)PLAY_OFF : 0u;
        uint32_t mute = !trk_heard(c);               /* dim: PLAY OFF, or left out by a solo */
        uint32_t arm = (song.rec >> c) & 1u, st = arm ? (song.playing ? 1u : 2u) : mode == PLAY_OFF ? 3u : mode == PLAY_SOLO ? 4u : 0u, sig;
        uint32_t hot = sel && ui.hot_t ? ui.hot_col + 1u : 0u;   /* the knob just turned (hot_col + 1): 1 LEVEL, 2 PAN,
                                                                * 3 REV, 4 PLAY (its badge) */
        int32_t pk = t->peak, m, pan = clamp(t->p[P_PAN], -64, 63), rv = clamp(t->p[P_REV], 0, 127);
        uint16_t vc = mute ? T_DIM : T_THEME;
        char b[16];
        t->peak = 0;
        trk_short_name(c, b);
        m = mute ? 0 : meter_px(pk);
        if (m < ts.meter[c] - 1)
            m = ts.meter[c] - 1;                     /* falls ~2 dB a frame */
        ts.meter[c] = (uint8_t)(m < 0 ? 0 : m);
        sig = str_hash(1u + sel + st * 2u + (st == 3u && arm) * 16u + hot * 32u, b) + lvl * 7919u +
              ts.meter[c] * 131u + (uint32_t)(pan + 128) * 104729u + (uint32_t)rv * 1299709u + mute * 3u +
              solo_mask() * 17u + sk * 0x9E37u;
        if (!ui.force && sig == ts.col[c])
            continue;
        ts.col[c] = sig;
        if (sk) {
            track_strip(c, sel, st, mute, arm, hot, lvl, b);
            continue;
        }
        cv_begin(CARD_W, H_GRAPH, T_BG);
        cv_rrect(0, 0, CARD_W, H_GRAPH, 5, T_SURF, T_BG);
        mixer_status(c, sel, st, mute, hot, 5);
        cv_free_text(5, 21, &AF_S, b, mute ? T_DIM : sel ? T_TEXT : T_MID, T_SURF, CARD_W - 10);
        {   /* LEVEL: the knob, its dB inside (OFF at 0), and the meter of the output */
            char v[8];
            knob(KB_X, KB_Y, KNOB_BIG_R, KNOB_BIG_COV, KNOB_BIG_ANG, (int32_t)lvl, 0, 127, hot == 1u ? T_ACCENT : vc);
            if (lvl) {
                int32_t d = LEVEL_DB_X10[lvl];
                fmt_int(v, (d + (d < 0 ? -5 : 5)) / 10);
                GFX_HOOK_ALIGN(KB_X, 0, KB_X + 2 * KNOB_BIG_R, 0, AL_H, "mixer level text centred across");
                cv_text_in(KB_X, KB_Y + KNOB_BIG_R + 5, 2 * KNOB_BIG_R, &AF_S, "dB", T_DIM, T_SURF);
            } else {
                str_cpy(v, "OFF", sizeof v);
            }
            GFX_HOOK_ALIGN(KB_X, KB_Y, KB_X + 2 * KNOB_BIG_R, KB_Y + 2 * KNOB_BIG_R, AL_HV, "mixer level value in its knob");
            cv_text_in(KB_X, KB_Y + CAP_IN(S, 2 * KNOB_BIG_R), 2 * KNOB_BIG_R, &AF_S, v, hot == 1u ? T_ACCENT : lvl ? vc : T_DIM, T_SURF);
            cv_rrect(45, TS_MY, 4, TS_MH, 2, T_RAISE, T_SURF);
            if (ts.meter[c])
                cv_rrect(45, TS_MY + TS_MH - 1 - ts.meter[c], 4, ts.meter[c] + 1, ts.meter[c] >= 4 ? 2 : 0, T_MID, T_RAISE);
        }
        {   /* PAN (from the centre) and the REV send: P / R inside the knobs, values under */
            char v[8];
            uint16_t pc = hot == 2u ? T_ACCENT : vc, rc = hot == 3u ? T_ACCENT : vc;
            int32_t px = 15 - KNOB_SMALL_R, rx = 42 - KNOB_SMALL_R, ly = KS_Y + CAP_IN(S, 2 * KNOB_SMALL_R);
            knob(px, KS_Y, KNOB_SMALL_R, KNOB_SMALL_COV, KNOB_SMALL_ANG, pan, -64, 63, pc);
            knob(rx, KS_Y, KNOB_SMALL_R, KNOB_SMALL_COV, KNOB_SMALL_ANG, rv, 0, 127, rc);
            GFX_HOOK_ALIGN(px, KS_Y, px + 2 * KNOB_SMALL_R, KS_Y + 2 * KNOB_SMALL_R, AL_HV, "mixer letter in its knob");
            cv_text_in(px, ly, 2 * KNOB_SMALL_R, &AF_S, "P", pc, T_SURF);
            GFX_HOOK_ALIGN(rx, KS_Y, rx + 2 * KNOB_SMALL_R, KS_Y + 2 * KNOB_SMALL_R, AL_HV, "mixer letter in its knob");
            cv_text_in(rx, ly, 2 * KNOB_SMALL_R, &AF_S, "R", rc, T_SURF);
            v[0] = '+';                              /* the cards' numbers, without the % */
            fmt_int(pan > 0 ? v + 1 : v, pan * 100 / 64);
            GFX_HOOK_ALIGN(px, 0, px + 2 * KNOB_SMALL_R, 0, AL_H, "mixer value under its knob");
            cv_text_in(px, KS_Y + 17, 2 * KNOB_SMALL_R, &AF_S, v, pc, T_SURF);
            fmt_int(v, (rv * 100 + 63) / 127);
            GFX_HOOK_ALIGN(rx, 0, rx + 2 * KNOB_SMALL_R, 0, AL_H, "mixer value under its knob");
            cv_text_in(rx, KS_Y + 17, 2 * KNOB_SMALL_R, &AF_S, v, rc, T_SURF);
        }
        cv_blit((uint32_t)CARD_X(c), Y_GRAPH);
    }
}
/* HOME > TRACKS (1.3, Discussions #112 / #134: MENU > DISPLAY > HOME TRACKS): the four tracks as rows in the panel, one
 * under the other (29 px, 2 apart), in place of the scope; the cards above stay HOME's four (the selected track's). A row:
 * the track's cushion at the left; on its first line the engine's icon and the sound's name (MENU > LARGE: the name in M,
 * no icon), a MUTE badge at its right when muted; under it the 16 steps of the page of the track's pattern that plays
 * (stopped: the selected track's cursor page, the others' first): a note a bar (accented: taller, the accent), a TIE after
 * a note the bar carried on from the one before, DRUM hits a pad (two hits or more: two pads), an empty step or a REST a
 * stub (a TIE with nothing to carry: brighter); the step playing on a raised cell. LEN > 16: a pip per page right of the
 * steps (the page shown THEME). At the right the track's output meter. The selected track's row is the selection (THEME,
 * its ink INK, as a list's selected row); a muted track's steps DIM. Each row is its own canvas with its own signature
 * (ts.col, the MIXER's: the two never show together); a meter that moved alone redraws its slot only. LINE: the rows on
 * BG, 1 px rules between them */
#define TR_H 29                                      /* a row; rows TR_PITCH apart from Y_GRAPH, 3 .. 237 across */
#define TR_PITCH 31
#define TR_W 234
#define TR_NY(lg) ((lg) ? 2 : 4)                     /* the name line's capitals from row 4 (LARGE, M: 2) */
#define TR_SB 26                                     /* the steps: bars standing on row 25 */
#define TR_BW 9                                      /* a step's bar, 11 px apart, 4 more between groups of 4 */
#define TR_PX 216                                    /* the page pips */
#define TR_MX 226                                    /* the meter: 4 x 22 from row 4 */
#define TR_MY 4
#define TR_MH 22
static int32_t tr_bx(uint32_t i) { return 24 + (int32_t)i * 11 + (int32_t)(i / 4u) * 4; }
static void tr_meter(int32_t x, int32_t y, uint32_t c, uint16_t slot, uint16_t fill, uint16_t under)
{
    int32_t m = ts.meter[c] * TR_MH / (TS_MH - 2);
    cv_rrect(x, y, 4, TR_MH, 2, slot, under);
    if (m)
        cv_rrect(x, y + TR_MH - m, 4, m, m >= 4 ? 2 : 0, fill, slot);
}
static void home_track_row(uint32_t c)
{
    track_t *t = &trk[c];
    const step_t *s = seq_steps(t);
    uint32_t sel = c == song.sel, large = (ui_prefs & PREF_LARGE) != 0u;
    uint32_t mode = t->p[P_MUTE] == PLAY_SOLO ? (uint32_t)PLAY_SOLO : t->p[P_MUTE] == PLAY_OFF ? (uint32_t)PLAY_OFF : 0u;
    uint32_t mute = !trk_heard(c);                   /* dim: PLAY OFF, or left out by a solo */
    uint32_t len = (uint32_t)clamp(t->p[P_SLEN], 1, NSTEP), np = (len + 15u) / 16u, pg, p0, ph, i, sig, carry = 0;
    int32_t y = Y_GRAPH + (int32_t)c * TR_PITCH, m, x, xr = 222, ch = large ? AF_M_CAP_H : AF_S_CAP_H;
    uint16_t bg = sel ? T_THEME : T_SURF, half = ux_mix(T_THEME, T_INK, 35);
    uint16_t cn = sel ? (mute ? ux_mix(T_THEME, T_INK, 55) : T_INK) : mute ? T_DIM : T_THEME;   /* a note */
    uint16_t ca = sel || mute ? cn : T_ACCENT, cs = sel ? half : T_RAISE;   /* accented; a stub */
    uint16_t cp = sel ? ux_mix(T_THEME, T_INK, 20) : T_RAISE, cpl = sel ? T_INK : mute ? T_MID : T_TEXT;   /* playing */
    char b[16];
    pg = song.playing ? t->seq_idx / 16u : sel ? ui.cursor / 16u : 0u;
    if (pg >= np)
        pg = np - 1u;
    p0 = pg * 16u;
    ph = song.playing && t->seq_idx / 16u == pg ? t->seq_idx % 16u : 0xFFu;
    trk_short_name(c, b);
    m = mute ? 0 : meter_px(t->peak);
    t->peak = 0;
    if (m < ts.meter[c] - 1)
        m = ts.meter[c] - 1;                         /* (falls as the MIXER's) */
    sig = str_hash(1u + sel + mute * 2u + large * 4u + t->eng_req * 8u + mode * 32u, b) + steps_hash(t) * 31u +
          pg * 7919u + ph * 104729u + len * 1299709u + solo_mask() * 17u;
    if (!ui.force && sig == ts.col[c]) {
        if (m != ts.meter[c]) {                      /* the meter alone: its slot */
            ts.meter[c] = (uint8_t)m;
            cv_begin(4, TR_MH, bg);
            tr_meter(0, 0, c, cs, sel ? T_INK : T_MID, bg);
            cv_blit(3 + TR_MX, (uint32_t)(y + TR_MY));
        }
        return;
    }
    ts.col[c] = sig;
    ts.meter[c] = (uint8_t)m;
    cv_begin(TR_W, TR_H, T_BG);
    cv_rrect(0, 0, TR_W, TR_H, 5, bg, T_BG);
    cv_icon_mid(4, TR_H / 2, 16, trk_icon(c, 1), sel ? T_INK : mute ? T_DIM : T_MID, bg);
    if (mode == PLAY_OFF || mode == PLAY_SOLO) {     /* OFF or SOLO: its badge at the name line's end */
        uint32_t cap = mode == PLAY_SOLO ? KC_SOLO : KC_MUTE;
        xr -= kc_w(cap);
        GFX_HOOK_ALIGN(0, TR_NY(large), 0, TR_NY(large) + ch, AL_V, "tracks row badge on the name's line");
        cv_keycap(xr, TR_NY(large) + (ch - KC_H) / 2, cap, sel ? T_INK : T_KEY, sel ? T_THEME : T_INK, bg);
        xr -= 6;
    }
    x = 24;
    if (FELUCCA_ICONS && !large) {                   /* the engine's icon on the name's capitals */
        uint32_t ei = engine_icon(ENGINES[t->eng_req % NENGINES]->name);
        if (ei != ICON_NONE)
            GFX_HOOK_ALIGN(0, TR_NY(large), 0, TR_NY(large) + ch, AL_V, "tracks row icon on the name's line");
        x += cv_icon_in(x, TR_NY(large), 0, ch, 12, ei, sel ? T_INK : T_MID, bg) + 5;
    }
    cv_free_text(x, TR_NY(large) - (large ? AF_M_CAP_Y : AF_S_CAP_Y), large ? &AF_M : &AF_S, b, sel ? T_INK : mute ? T_DIM : T_TEXT,
                 bg, xr - x);
    for (i = p0; i-- > 0u;)                          /* a TIE at the page's start: carried from a note before it? */
        if (s[i].time != ST_TIE) {
            carry = s[i].time == ST_NOTE && s[i].n;
            break;
        }
    for (i = 0; i < 16u && p0 + i < len; i++) {
        const step_t *st = &s[p0 + i];
        int32_t bx = tr_bx(i);
        uint16_t under = i == ph ? cp : bg;
        if (i == ph)                                 /* the step playing: a raised cell */
            cv_rrect(bx - 1, 15, TR_BW + 2, 13, 2, cp, bg);
        if (st->time == ST_TIE && carry) {           /* carried on: joined to the bar before */
            int32_t x0 = i ? tr_bx(i - 1u) + TR_BW : bx - 2;
            cv_rect(x0, TR_SB - 7, bx + 2 - x0, 7, i == ph ? cpl : cn);
            cv_rrect(bx, TR_SB - 7, TR_BW, 7, 2, i == ph ? cpl : cn, under);
        } else if (st->time == ST_NOTE && st->n) {   /* notes: a bar, accented taller */
            int acc = (step_fl(st) & SF_ACCENT) != 0u;
            cv_rrect(bx, TR_SB - (acc ? 10 : 7), TR_BW, acc ? 10 : 7, 2, i == ph ? cpl : acc ? ca : cn, under);
            carry = 1;
            continue;
        } else if (st->time == ST_NOTE && st->hit) { /* DRUM hits: a pad, two for two hits or more */
            uint16_t pc = i == ph ? cpl : (st->acc & st->hit) ? ca : cn;
            cv_rrect(bx, TR_SB - 4, TR_BW, 4, 1, pc, under);
            if (st->hit & (st->hit - 1u))
                cv_rrect(bx, TR_SB - 9, TR_BW, 4, 1, pc, under);
        } else {                                     /* empty, a REST, a TIE carrying nothing */
            cv_rect(bx, TR_SB - 2, TR_BW, 2, i == ph ? (sel ? T_INK : T_MID) : st->time == ST_TIE ? (sel ? T_INK : T_MID) : cs);
        }
        carry = st->time == ST_TIE && carry;
    }
    if (np > 1u)                                     /* LEN > 16: the pages, top to bottom */
        for (i = 0; i < np; i++)
            cv_rect(TR_PX, TR_SB - 3 * (int32_t)(np - i) + 1, 3, 2, i == pg ? (sel ? T_INK : T_THEME) : cs);
    tr_meter(TR_MX, TR_MY, c, cs, sel ? T_INK : T_MID, bg);
    cv_blit(3, (uint32_t)y);
}
static void draw_home_tracks(void)
{
    uint32_t c;
    if (ui.force) {                                  /* the BG round the rows only, they cover the rest (#181) */
        lcd_fill(0, Y_GRAPH, 3, H_GRAPH, T_BG);
        lcd_fill(3 + TR_W, Y_GRAPH, 240 - 3 - TR_W, H_GRAPH, T_BG);
        for (c = 0; c < NTRK; c++)
            ts.meter[c] = 0;
        for (c = 1; c < NTRK; c++) {                 /* the 2 rows between two rows; LINE: a rule on the first */
            uint32_t y = (uint32_t)(Y_GRAPH + (int32_t)c * TR_PITCH - 2);
            if (ux.style) {
                lcd_fill(3, y, TR_W, 1, T_RULE);
                GFX_HOOK_RULE(3, y, TR_W, 1);
            }
            lcd_fill(3, ux.style ? y + 1u : y, TR_W, ux.style ? 1u : 2u, T_BG);
        }
    }
    for (c = 0; c < NTRK; c++)
        home_track_row(c);
}
/* oscilloscope of the output, triggered on a rising zero crossing: a RAISE centre line, the trace 2 px (in silence
 * a flat line on it; MENU > SCREEN OFF keeps it from staying on the panel for hours). From ~60 % audio load the
 * trace is 1 px: half the Bresenhams while the main loop is starved. */
#define SCOPE_THIN_Q8 ((60u * 256u) / 100u)
static void graph_scope(uint16_t c)
{
    static int16_t snap[SCOPE_N] __attribute__((section(".pool")));
    uint32_t w = scope_w, i, trig = 0;
    int32_t cy = (int32_t)cv_h / 2, py = cy, x, peak = 1500, a = cv_h == H_GRAPH ? 46 : cy - 6;   /* (LARGE: the strip) */
    int32_t thick = song.cpu_q8 >= SCOPE_THIN_Q8 ? 1 : 2;
    for (i = 0; i < SCOPE_N; i++) {
        snap[i] = scope_buf[(w + i) & (SCOPE_N - 1u)];
        if (snap[i] > peak)
            peak = snap[i];
        else if (-snap[i] > peak)
            peak = -snap[i];
    }
    for (i = 1; i < SCOPE_N - 240u; i++)
        if (snap[i - 1] < 0 && snap[i] >= 0) {
            trig = i;
            break;
        }
    cv_rect(PANEL_X0, cy, PANEL_W, 1, T_RAISE);
    for (x = 0; x < PANEL_W; x++) {
        int32_t y = cy - snap[trig + (uint32_t)x] * a / peak;    /* auto-scaled */
        if (x)
            cv_line_t(PANEL_X0 - 1 + x, py, PANEL_X0 + x, y, c, thick);
        py = y;
    }
}

/* DRUM-X: two rows of four lane cells; MORPH bar A..B */
static void graph_colony(const track_t *t, int32_t sel)
{
    /* the bar is what the edited sound plays: the editor's audition (ui_dx.c) while its page is open, else MRPH */
    int32_t morph = clamp(kit_audition != KIT_AUD_KIT ? (kit_aud_side(kit_audition) ? 127 : 0) : t->p[P_E0], 0, 127),
            mx = 30 + morph * 180 / 127;
    uint32_t l;
    cv_rect(30, 12, 180, 1, T_LINE);
    cv_rect(30, 11, mx - 30, 3, ACC);
    cv_text(12, 8, &AF_S, "A", morph < 64 ? T_THEME : T_DIM);
    cv_text_r(226, 8, &AF_S, "B", morph >= 64 ? T_THEME : T_DIM, T_SURF);
    for (l = 0; l < 8u; l++) {
        int32_t x = 33 + (int32_t)(l % 4u) * 58, y = 38 + (int32_t)(l / 4u) * 46;
        int muted = dx_lane_muted(t, l);
        uint16_t fill = muted ? T_DIM : (sel == (int32_t)l ? T_THEME : T_RAISE);
        cv_rrect(x - 14, y - 10, 28, 22, 3, fill, T_SURF);
        cv_text_in(x - 14, y - 2, 28, &AF_S, drum_lane_abbr(t, l), sel == (int32_t)l ? T_INK : muted ? T_SURF : T_MID, fill);
    }
}

/* MIXER's two lane pages (a DRUM-X track, ui.c page_visible): eight bars, one per sound of the kit, the live
 * level (drum_lane_meter, eng_drum.c: its envelope, read and cleared here) drawn from 0 up to the LEVEL
 * setting's tick, which stays with its percent when the lane is silent. The page's four lanes THEME, the knob just
 * turned ACCENT, the other page's MID, a muted lane DIM. A bar drops 1 px a frame, as the mixer's meters. */
#define LN_X0 34                                     /* the bars: 34 .. 194 (160 px) */
#define LN_W 160
static void graph_lanes(const track_t *t)
{
    const page_t *pg = cur_page();
    uint32_t k = trk_index(t), l, first = 0;
    if (pg->id[0] >= P_LN0 && pg->id[0] <= P_LN7)
        first = (uint32_t)(pg->id[0] - P_LN0);
    if (ui.force) {                                  /* (entered, a track change: no stale hit) */
        memset(lane_bar, 0, sizeof lane_bar);
        memset(drum_lane_meter[k], 0, sizeof drum_lane_meter[k]);
    }
    for (l = 0; l < NLANE; l++) {
        int32_t y = 6 + (int32_t)l * 11, lvl = clamp(t->p[P_LN0 + l], 0, 127);
        int on = l >= first && l < first + 4u;
        int hot = on && ui.hot_t && (uint32_t)ui.hot_col == l - first;
        int muted = dx_lane_muted(t, l);
        int32_t tick = lvl * (LN_W - 2) / 127;
        int32_t m = muted ? 0 : meter_px_w(drum_lane_meter[k][l], tick);
        uint16_t fill = muted ? T_DIM : hot ? ACC : on ? T_THEME : T_MID;
        char b[8];
        drum_lane_meter[k][l] = 0;                      /* read: the next block starts its own level */
        if (m < (int32_t)lane_bar[l] - 1)
            m = (int32_t)lane_bar[l] - 1;            /* drops 1 px a frame */
        if (m > tick)
            m = tick;                                /* (LEVEL just turned down: never past its tick) */
        lane_bar[l] = (uint8_t)(m < 0 ? 0 : m);
        cv_text_in(8, y - 1, 22, &AF_S, drum_lane_abbr(t, l), muted ? T_DIM : on ? T_TEXT : T_MID, T_SURF);
        cv_rrect(LN_X0, y, LN_W, 8, 3, T_RAISE, T_SURF);
        if (m)
            cv_rrect(LN_X0, y, m < 3 ? 3 : m, 8, 3, fill, T_RAISE);
        cv_rect(LN_X0 + tick, y, 2, 8, on ? T_TEXT : T_MID);   /* the LEVEL set */
        fmt_int(b, (lvl * 100 + 63) / 127);
        str_cpy(b + str_len(b), "%", 4);
        cv_text_r(232, y, &AF_S, b, muted ? T_DIM : on ? T_TEXT : T_MID, T_SURF);
    }
}

/* The live map replaces the entire screen during a map-knob gesture. */
static void draw_generation_map(void)
{
    const generation_t *g = &TSEL->generation;
    uint32_t k, map = generation_map_index(g->x, g->y);
    int32_t x = 32 + g->x * 176 / 255, y = 40 + g->y * 176 / 255;
    char title[24], value[12];
    uint32_t active = ui.hot_col & 3u;
    str_cpy(title, GENERATION_MAP_LABELS[active], sizeof title);
    str_cpy(title + str_len(title), " ", 2);
    if (active == 0 && !map) str_cpy(value, "CUSTOM", sizeof value);
    else fmt_int(value, (int32_t)(active == 0 ? map : active == 1 ? g->x : active == 2 ? g->y : g->chaos));
    str_cpy(title + str_len(title), value, sizeof title - str_len(title));
    if (active == 3) str_cpy(title + str_len(title), "%", 2);
    /* Two strips fit the existing canvas without allocating another frame buffer. */
    for (int32_t top = 0; top < 240; top += 120) {
        cv_begin(240, 120, T_BG);
        cv_oy = -top;
        if (!top) cv_text_on((240 - text_w(&AF_M, title)) / 2, 6, &AF_M, title, T_THEME, T_BG);
        for (k = 0; k < 5u; k++) {
            cv_line(32 + (int32_t)k * 44, 40, 32 + (int32_t)k * 44, 216, T_LINE);
            cv_line(32, 40 + (int32_t)k * 44, 208, 40 + (int32_t)k * 44, T_LINE);
        }
        for (k = 1; k <= 25u; k++) {
            int32_t nx = 32 + (int32_t)((k - 1u) % 5u) * 44;
            int32_t ny = 40 + (int32_t)((k - 1u) / 5u) * 44;
            if (ny < top || ny >= top + 120) continue;
            fmt_int(value, (int32_t)k);
            cv_rect(nx - 11, ny - 8, 22, 16, k == map ? T_THEME : T_SURF);
            cv_text_on(nx - text_w(&AF_S, value) / 2, ny - 6, &AF_S, value,
                       k == map ? T_INK : T_MID, k == map ? T_THEME : T_SURF);
        }
        cv_rect(x - 4, y - 4, 9, 9, T_THEME);
        cv_rect(x - 2, y - 2, 5, 5, T_INK);
        cv_oy = 0;
        cv_blit(0, (uint32_t)top);
    }
}

/* WAVETABLE's EDIT panel: the oscillator's wave, two cycles. OSC A draws A after FM, feedback and the
 * B>A/RATIO path; OSC B draws B's own wave (its shape is B-WAV / B-POS; LEVEL is the mix amount, shown on
 * the card). RATIO on the OSC B page is the exception: it changes A's FM, not B's wave, so while it is the
 * hot knob the page shows A. */
static void graph_wt(const track_t *t, uint32_t osc)
{
    static int32_t a[WT_PREVIEW_N], b[WT_PREVIEW_N] __attribute__((section(".pool")));
    int32_t h = (int32_t)cv_h, mid = h / 2, amp = h / 2 - (h >= 90 ? 6 : 3), i;
    int32_t px = 0, py = 0;
    uint32_t hot = ui.hot_t ? cur_page()->id[ui.hot_col & 3u] : 0u;
    int show_a = osc == 0u || (osc == 1u && hot == P_E7);
    wt_preview(t, a, b, WT_PREVIEW_N);
    cv_rect(PANEL_X0, mid, PANEL_W, 1, T_RAISE);
    for (i = 0; i < (int32_t)WT_PREVIEW_N; i++) {
        int32_t x = PANEL_X0 + i * (PANEL_W - 1) / ((int32_t)WT_PREVIEW_N - 1);
        int32_t v = show_a ? a[i] : b[i];
        int32_t y = mid - soft_knee(clamp(v, -32768, 32767), 24000) * amp / 32768;
        if (i)
            cv_line_t(px, py, x, y, T_ACCENT, 2);
        px = x;
        py = y;
    }
    if (osc == 1u && show_a) {                        /* RATIO swapped the page's trace to A */
        cv_rect(PANEL_X0 - 2, 1, 44, 14, T_SURF);
        cv_text_on(PANEL_X0, 2, &AF_S, "OSC A", T_MID, T_SURF);
    }
}

static void draw_graph(void)
{
    const page_t *pg = cur_page();
    const track_t *t = TSEL;
    uint16_t c = ACC;
    uint32_t sig;
    if (!ui.home && pg->graph == GR_TRK) {
        draw_tracks();
        return;
    }
    if (ui.home && home_tracks()) {                  /* MENU > HOME TRACKS (1.3) */
        draw_home_tracks();
        return;
    }
    sig = graph_signature();
    if (!ui.force && sig == ui.graph_sig)
        return;
    ui.graph_sig = sig;
    cv_begin(240, graph_h(), T_BG);
    cv_rrect(3, 0, 234, graph_h(), 5, T_SURF, T_BG);   /* the panel (MENU > LARGE: the strip) */
    cv_bg = T_SURF;                                  /* (text drawn with cv_text lands on it) */
    cv_oy = GOY;                                     /* graphs on a 100 px scale */
    if (strip_kind() != SK_NONE) {                   /* MENU > LARGE: the strip */
        uint32_t k = strip_kind();
        cv_oy = k == SK_ADSR || k == SK_LFO ? 3 : 0;
        graph_ht = LG_H_GRAPH - 6;
        if (k == SK_SCOPE) graph_scope(c);
        else if (k == SK_TAPE) graph_tape();
        else if (k == SK_ADSR) graph_adsr(t, c);
        else if (k == SK_LFO) graph_lfo(t, c);
        else graph_title();
        graph_ht = 100;
    } else if (ui.home) {
        cv_oy = 0;
        graph_scope(c);
    } else {
        switch (pg->graph) {
        case GR_GENERATION:
            cv_oy = 0;
            graph_grid(t, c);
            break;
        case GR_ADSR:
            graph_adsr(t, c);
            break;
        case GR_LFO:
            graph_lfo(t, c);
            break;
        case GR_ROLL:
            cv_oy = 0;
            if (detail_on())                          /* 1.5.1 (#199) */
                graph_detail(t, c);
            else if (drum_track(t))
                graph_grid(t, c);
            else
                graph_roll(t, c);
            break;
        case GR_SCALE:
            graph_scale(t, c);
            break;
        case GR_CHORD:
            cv_oy = 0;
            graph_chord(t, c);
            break;
        case GR_SLCR:
            graph_slicer(t, c);
            break;
        case GR_IORD:
            cv_oy = 0;                               /* the list uses the whole panel, not the 100 px inset */
            graph_iord(t, c);
            break;
        case GR_INS:
            cv_oy = 0;
            if (!graph_tech(t, pg))
                graph_insert(t, c);
            break;
        case GR_MOD:
            cv_oy = 0;
            if (ui.pick == PK_MDST)
                graph_pick();
            else
                graph_mod(t, c);
            break;
        case GR_BROWSE:
            cv_oy = 0;
            graph_browse();
            break;
        case GR_SLOTS:
            cv_oy = 0;
            graph_slots();
            break;
        case GR_USER:
            cv_oy = 0;
            graph_user();
            break;
        case GR_SONG:
            cv_oy = 0;
            graph_song();
            break;
        case GR_EVENTS:
            cv_oy = 0;
            if (ui.pick == PK_AUTO)
                graph_pick();
            else if (ev_lane())
                graph_lane();
            else
                graph_events();
            break;
        case GR_CLEAR:
            cv_oy = 0;
            break;                                      /* sticky CLEAR map (ui_layer.c) draws over this */
        case GR_DXSND:
            cv_oy = 0;
            graph_colony(t, (int32_t)(dx_ui_lane & 7u));
            break;
        case GR_LANES:
            cv_oy = 0;
            graph_lanes(t);
            break;
        case GR_FMOP:
            if (fop_ok()) graph_fm6(t, c, fop_op % 6u);   /* the chart, the operator picked */
            break;
        case GR_FMENV:
            if (fop_ok()) graph_fm6env(t, c);
            break;
        default:
            if (pg->scope == SC_ENGINE && ENGINES[t->eng_req % NENGINES] == &ENG_WT) {
                cv_oy = 0;
                graph_wt(t, pg->id[0] == P_E4 ? 1u : 0u);
            }
            else if (pg->scope == SC_ENGINE && ENGINES[t->eng_req % NENGINES] == &ENG_WHEEL) graph_wheel(t, c);
            else if (pg->scope == SC_ENGINE && t->eng_req % NENGINES == ENGI_FM6) graph_fm6(t, c, 6u);   /* EDIT 1 and 2 */
            else if (pg->scope == SC_ENGINE && t->eng_req % NENGINES == ENGI_DRUM) {
                cv_oy = 0;
                graph_colony(t, -1);
            }
            else if (pg->scope == SC_GLOBAL && pg->id[0] == G_TSPEED)
                graph_tape();                            /* the transport (cv_oy stays 11) */
            else {
                cv_oy = 0;
                if (!graph_tech(t, pg))
                    graph_scope(c);
            }
            break;
        }
    }
    cv_oy = 0;
    cv_blit(0, graph_y());
}
