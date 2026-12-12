/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* Felucca SEQ > AUTOMATION (1.1.5 AUTO LIST; 1.2, Discussion #153: the AUTOMATION page, CHANCE and RATCH merged into it;
 * 1.2, #162: NUDGE and QUANTIZE too; 1.5, #173: VEL; included by ui.c): the selected track's automation as a list.
 * The rows:
 *   QUANTIZE the first: the track's QUANTIZE (P_SQNT) ON / OFF (KNOB 4) and how many steps have a NUDGE. ON (the
 *            default) plays every step on its start; OFF plays the nudges (seq.c seq_tick)
 *   ENABLED  the second: the track's automation ON / OFF (KNOB 4; OFF keeps it) and its counts; OCT+ CLEAR asks
 *            "CLEAR Tn AUTOMATION?" (the locks and events go, the steps' CHANCE, RATCH, NUDGE, VEL stay)
 *   LOCK / AUTO  a record (motion.c): its step, its parameter, its value
 *   STEP     a step's CHANCE (not 100 %), RATCH (not x1) or NUDGE (not 0): the step's own fields (step_chance,
 *            step_ratchet, step_nudge), shown where they are not at their default, inside LEN; a row being edited
 *            stays while it is at its default. A NUDGE is dimmed where it does not play (QUANTIZE ON, a ratchet, no note)
 *   VEL      (1.5, #173) a step's velocity (step_t.vel), the level its notes and its hits play at (seq.c seq_step; a
 *            step that never had one, 0, plays 96; live recording stores the played one: the panel's keys 100). Not
 *            listed until + ADD VEL's OCT+ (SHOW) lists every note step inside LEN, until HIDE or the page is left (a
 *            recorded pattern would fill the list otherwise). An ACC step plays 127 whatever its VEL (DIM), a DRUM
 *            step's accented hits too; the others one value for all of the step's hits (no velocity per lane)
 *   + ADD    the last
 * in the order of the steps (a step's CHANCE, its RATCH, its NUDGE, its VEL, then its records by parameter).
 *   KNOB 1 (or the PRESETS knob) the row
 *   KNOB 2 the step: a record moves to the next step where its parameter has no record (1 .. LEN), a CHANCE / RATCH /
 *          NUDGE to the next step inside LEN where it is at its default (the step it leaves goes back to it); VEL none
 *   KNOB 3 a record's parameter: any one motion can record (motion.c motion_param) that the track's sound has, by name;
 *          it takes the next one with no record on that step, its value the sound's own (a lock that changes nothing
 *          yet); on + ADD, CHANCE, RATCH and NUDGE come first
 *   KNOB 4 the value (QUANTIZE, ENABLED: ON / OFF; NUDGE -8..+7 sixteenths of the step, "QUANTIZE IS ON" while it is;
 *          VEL 1..127)
 *   OCT+   on + ADD: a lock on the step and parameter KNOB 2 / 3 set there (the SEQ cursor's step and the first
 *          parameter of the sound page shown last, to begin with), at the sound's own value; CHANCE 50 %, RATCH x2 or
 *          NUDGE +4/16 on that step, VEL: SHOW / HIDE the VEL rows; on a record: its kind LOCK <-> AUTO (an automation
 *          event holds its value until the next one, a lock sounds on its step only); on ENABLED: CLEAR (the dialog)
 *   EDIT   opens the EDIT page (nothing is deleted)
 *   OCT-   deletes the row's record, a CHANCE / RATCH / NUDGE / VEL back to 100 % / x1 / 0 / 96 (the row below
 *          moves up; SAVE held undoes it); on QUANTIZE, ENABLED and + ADD nothing (NOTHING TO DEL). On the other action
 *          pages OCT- drops the picked action or goes HOME
 * Every edit is one undo (SAVE held: ui.c motion_undo_take, step_undo_take; a knob turned on is one; QUANTIZE and ENABLED
 * are settings, as on their pages before). Not while a song plays (STOP TO EDIT). The 128 records are shared by the four
 * tracks: AUTOMATION FULL when they are used */
static int32_t accel(uint32_t role, int32_t s, int32_t range);
static void confirm_open(uint32_t kind, uint32_t trk);

#define EV_VEL 0xFBu                                    /* + ADD's four before the parameters (ui.ev_id): a VEL, */
#define EV_NUDGE 0xFCu                                  /* a NUDGE, */
#define EV_CHANCE 0xFDu                                 /* a CHANCE, */
#define EV_RATCH 0xFEu                                  /* a RATCH (0xFF: none) */
enum { EVK_TOP, EVK_REC, EVK_CHANCE, EVK_RATCH, EVK_ADD, EVK_NUDGE, EVK_QNT, EVK_VEL,   /* (NUDGE, QUANTIZE: 1.2,
                                                                                         * #162; VEL: 1.5, #173) */
       EVK_LNONE, EVK_RUN };                            /* PUNCH LANE's: an empty lane; a run (+ its effect) */
#define EVC(k, a) ((uint16_t)((uint32_t)(k) << 8 | (a)))   /* a row: its kind, its record (EVK_REC) or its step */
#define EV_ROWS (3u + MOTION_MAX + 4u * NSTEP)
/* One shared row list for the whole AUTOMATION page, in place of the 387-entry / 774 B buffer a
 * dozen callers used to put on their stacks. Safe to share: the main loop is single-threaded and
 * every consumer takes the scalars it needs (ev_cur's returned code, the count) or else walks the
 * list itself without calling another ev_* in between, so two are never live at once (ev_list /
 * ev_cur / ev_follow never nest; the draw paths call them one at a time). In .pool (main loop
 * only), off the audio ISR's .bss. */
static uint16_t ev_rw[EV_ROWS] __attribute__((section(".pool")));
static int ev_sid(uint32_t id) { return id >= EV_VEL && id <= EV_RATCH; }   /* a step's own field */

/* PUNCH LANE (PUNCH-IN 3/3: the FX family's GR_EVENTS page) lists the punch-in lane (pfx.c) on this page's knobs
 * and buttons. A row is one effect over a run of steps, EVC(EVK_RUN + the effect, its first step), in step order; an
 * empty lane one EVK_LNONE row. KNOB 1 the row, KNOB 2 moves the run, KNOB 3 its length, KNOB 4 its effect, OCT-
 * deletes it, OCT+ CLEAR PUNCH LANE?; each edit one undo (SAVE held: ui.c lane_undo_take) */
static int ev_lane(void) { return cur_page()->fam == FAM_FX; }
/* the effects' names (the FX layer's cells, PUNCH LANE's rows) */
static const char *const PF_CELL[PF_NFX] = {"1/8", "1/16", "1/32", "REV", "LPF", "HPF", "STOP", "FRZ", "PITCH+", "PITCH-",
    "FLNG", "PHSR", "VERB", "ECHO", "OCT-", "OCT+", "/2", "DEC-", "DEC+", "ST8", "ST16", "ATK+", "ARP", "RND", "*2", "GLITCH",
    "1/12"};
/* run c's last step */
static uint32_t lane_end(uint32_t c)
{
    uint32_t b = PF_BIT((c >> 8) - EVK_RUN), s = c & 63u;
    while (s < 63u && (pfx_lane[s + 1u] & b))
        s++;
    return s;
}
/* run c's effect off its steps (OCT- deletes the run, KNOB 2 moves it) */
static void lane_cut(uint32_t c)
{
    uint32_t z = lane_end(c), i;
    for (i = c & 63u; i <= z; i++)
        pfx_lane[i] &= ~PF_BIT((c >> 8) - EVK_RUN);
}
static uint32_t lane_list(uint16_t *rw)
{
    uint32_t n = 0, s, e;
    for (s = 0; s < 64u; s++)
        for (e = 0; e < PF_NFX; e++)
            if (((pfx_lane[s] >> e) & 1u) && !(s && ((pfx_lane[s - 1u] >> e) & 1u)) && n < EV_ROWS)
                rw[n++] = EVC(EVK_RUN + e, s);
    if (!n)
        rw[n++] = EVC(EVK_LNONE, 0);
    return n;
}
static int ev_skd(uint32_t k) { return k == EVK_CHANCE || k == EVK_RATCH || k == EVK_NUDGE || k == EVK_VEL; }

/* id has a row's name on track t: motion records it, and the track's sound has it (DRUM's lane levels on a DRUM
 * track, the engine's own E1..E8 that it labels; not DIGITAL's operators, retired); CHANCE, RATCH, NUDGE, VEL always */
static int ev_id_ok(const track_t *t, uint32_t id)
{
    const param_desc_t *d;
    if (ev_sid(id))
        return 1;
    if (id == MFX_BEND)
        return !drum_track(t);                       /* automation only, on a synth track */
    if (!param_id_known(id) || !motion_param(id) || (id >= P_FM1_ATK && id <= P_FM4_LEVEL))
        return 0;
    if (id >= P_LN0 && id <= P_LN7)
        return drum_track(t);
    d = motion_target_desc(t, id);
    return param_live(d);
}
/* its name in the list and on the card (b holds 12): the page's word before the card's label where the label alone
 * would say two things (ENV ATK, ENV FLT: ENV DEST's, LFO FLT: LFO DEST's; SLICER RATE / PAT / MIX: #222) */
static void ev_name(const track_t *t, uint32_t id, char *b)
{
    if (id == MSEQ_PITCH) {
        str_cpy(b, "PITCH", 12);
        return;
    }
    if (id == MFX_BEND) {
        str_cpy(b, "BEND", 12);
        return;
    }
    if (MFX_PARAM(id)) {
        static const char *const NAME[] = {"DLY TIME", "DLY FDBK", "DLY COLOR", "REV SIZE", "REV DAMP"};
        str_cpy(b, NAME[id - MFX_TIME], 12);
        return;
    }
    if (id >= P_E0 && id <= P_E7) {                  /* the engine's own labels; WAVETABLE names its oscillator */
        str_cpy(b, param_list_name(t, id, 1), 12);
        return;
    }
    const char *pre = id == P_ED_FX ? "DIST " : id >= P_ATK && id <= P_ED_SHP ? "ENV " :
                      id >= P_LRATE && id <= P_LD_AMP ? "LFO " : id >= P_SLPAT && id <= P_SLDEPTH ? "SL " : "";
    if (ev_sid(id)) {
        str_cpy(b, id == EV_CHANCE ? "CHANCE" : id == EV_RATCH ? "RATCH" : id == EV_VEL ? "VEL" : "NUDGE", 12);
        return;
    }
    str_cpy(b, pre, 12);
    str_cpy(b + str_len(b), id == P_LEVEL ? "LEVEL" : id == P_GLIDE ? "GLIDE" : track_desc(t, id)->label, 12 - str_len(b));
}

/* a step's CHANCE (kind EVK_CHANCE), RATCH (EVK_RATCH), NUDGE (EVK_NUDGE) or VEL (EVK_VEL): its value, its default
 * (100 %, x1, 0, 96), at it, set (VEL 96 is stored as 0, as a step that never had one) */
static int32_t ev_sval(const step_t *s, uint32_t k)
{
    return k == EVK_CHANCE ? (int32_t)step_chance(s) : k == EVK_RATCH ? (int32_t)step_ratchet(s) :
           k == EVK_VEL ? (s->vel ? s->vel : 96) : step_nudge(s);
}
static int32_t ev_sdefv(uint32_t k) { return k == EVK_CHANCE ? 100 : k == EVK_RATCH ? 1 : k == EVK_VEL ? 96 : 0; }
static int ev_sdef(const step_t *s, uint32_t k) { return ev_sval(s, k) == ev_sdefv(k); }
static void ev_sput(step_t *s, uint32_t k, int32_t v)
{
    if (k == EVK_CHANCE)
        step_set_chance(s, (uint32_t)v);
    else if (k == EVK_RATCH)
        step_set_ratchet(s, (uint32_t)v);
    else if (k == EVK_VEL)
        step_set_vel(s, v == 96 ? 0u : (uint32_t)v);
    else
        step_set_nudge(s, v);
}
static uint32_t ev_skind(uint32_t id)
{
    return id == EV_CHANCE ? EVK_CHANCE : id == EV_RATCH ? EVK_RATCH : id == EV_VEL ? EVK_VEL : EVK_NUDGE;
}
/* + ADD's value: CHANCE 50 %, RATCH x2, NUDGE +4/16 (a quarter of the step late) */
static int32_t ev_sadd(uint32_t k) { return k == EVK_CHANCE ? 50 : k == EVK_RATCH ? 2 : 4; }
/* a VEL row (shown): a note step; it plays: notes, or a hit not accented, and not an ACC step (127) */
static int ev_vel_row(const step_t *s) { return s->time == ST_NOTE && (s->n || s->hit); }
static int ev_vel_plays(const step_t *s)
{
    return ev_vel_row(s) && (s->n || (s->hit & ~s->acc)) && !(step_fl(s) & SF_ACCENT);
}
/* a NUDGE that plays: the track's QUANTIZE OFF, a note step, not ratcheted (seq.c seq_tick) */
static int ev_nudge_plays(const track_t *t, const step_t *s)
{
    return !t->p[P_SQNT] && s->time == ST_NOTE && (s->n || s->hit) && step_ratchet(s) == 1u;
}
/* "+3" "-8" "0" (b holds 4) */
static void ev_nudge_fmt(char *b, int32_t v)
{
    fmt_int(b + (v > 0), v);
    if (v > 0)
        b[0] = '+';
}
/* the steps inside LEN with a NUDGE */
static uint32_t ev_nudged(const track_t *t)
{
    uint32_t s, n = 0, len = (uint32_t)clamp(t->p[P_SLEN], 1, NSTEP);
    for (s = 0; s < len; s++)
        n += step_nudge(&t->step[s]) != 0;
    return n;
}

/* id free on track t's step (no record of it there; CHANCE / RATCH: at the default); every one past the steps */
static int ev_id_free(const track_t *t, uint32_t step, uint32_t id)
{
    if (step >= NSTEP)
        return 1;
    if (ev_sid(id))
        return ev_sdef(&t->step[step], ev_skind(id));
    return motion_find(t, step, id) < 0;
}
/* + ADD's order: CHANCE, RATCH, NUDGE, VEL, then the parameters by id; (uint32_t)-1 before the first */
static int32_t ev_id_pos(uint32_t id)
{
    return id == EV_CHANCE ? 0 : id == EV_RATCH ? 1 : id == EV_NUDGE ? 2 : id == EV_VEL ? 3
           : param_lock_only(id) ? (int32_t)P_COUNT + 4 : param_real(id) ? (int32_t)id + 4 : -1;
}
static uint32_t ev_id_at(int32_t v)
{
    return v == 0 ? EV_CHANCE : v == 1 ? EV_RATCH : v == 2 ? EV_NUDGE : v == 3 ? EV_VEL
           : v == (int32_t)P_COUNT + 4 ? MSEQ_PITCH : (uint32_t)(v - 4);
}
/* the next one after id in direction dir (+1 / -1) that is free on track t's step; id itself when there is none.
 * The walk is the four step rows, the real ids by id, then PITCH, the one after the last of them. */
static uint32_t ev_id_step(const track_t *t, uint32_t step, uint32_t id, int32_t dir)
{
    int32_t i = ev_id_pos(id);
    for (;;) {
        i += dir;
        if (i < 0 || i > (int32_t)P_COUNT + 4)
            return id;
        if (ev_id_ok(t, ev_id_at(i)) && ev_id_free(t, step, ev_id_at(i)))
            return ev_id_at(i);
    }
}
static uint32_t ev_len(const track_t *t) { return (uint32_t)clamp(t->p[P_SLEN], 1, NSTEP); }

/* the rows of the selected track (rw[EV_ROWS]): their count, QUANTIZE, ENABLED and + ADD included */
static uint32_t ev_list(uint16_t *rw)
{
    const track_t *t = TSEL;
    uint8_t idx[MOTION_MAX];
    uint32_t m = motion_rows(song.sel, idx), len = ev_len(t), n = 0, j = 0, s, k;
    static const uint8_t SK[4] = {EVK_CHANCE, EVK_RATCH, EVK_NUDGE, EVK_VEL};
    if (ev_lane())
        return lane_list(rw);
    rw[n++] = EVC(EVK_QNT, 0);
    rw[n++] = EVC(EVK_TOP, 0);
    for (s = 0; s < NSTEP; s++) {
        for (k = 0; s < len && k < 4u; k++)
            if ((k == 3u ? ui.ev_vel && ev_vel_row(&t->step[s]) : !ev_sdef(&t->step[s], SK[k])) ||
                ui.ev_keep == EVC(SK[k], s))
                rw[n++] = EVC(SK[k], s);
        for (; j < m && (motion.event[idx[j]].place & 63u) == s; j++)
            rw[n++] = EVC(EVK_REC, idx[j]);
    }
    rw[n++] = EVC(EVK_ADD, 0);
    return n;
}
static uint32_t ev_row(uint32_t n) { return ui.ev_row < n ? ui.ev_row : n - 1u; }
/* the row selected: its code (*np: the count) */
static uint32_t ev_cur(uint16_t *rw, uint32_t *np)
{
    uint32_t n = ev_list(rw);
    if (np)
        *np = n;
    return rw[ev_row(n)];
}
/* the step a row is on (+ ADD: where it adds) */
static uint32_t ev_step_of(uint32_t c)
{
    uint32_t k = c >> 8, a = c & 0xFFu;
    return k == EVK_REC ? motion.event[a].place & 63u : k == EVK_ADD ? ui.ev_step : k == EVK_QNT ? 0u : a;
}

/* the page opened, or the track or its sound changed: + ADD's step and parameter inside what the track has */
static void ev_fix(void)
{
    const track_t *t = TSEL;
    if (ui.ev_step >= ev_len(t))
        ui.ev_step = (uint8_t)(ev_len(t) - 1u);
    if (!ev_id_ok(t, ui.ev_id)) {
        uint32_t id = lock_id(0);
        ui.ev_id = (uint8_t)(id != 0xFFu && ev_id_ok(t, id) ? id : ev_id_step(t, NSTEP, (uint32_t)-1, 1));
    }
}
static void ev_enter(void)
{
    ui.ev_step = (uint8_t)ui.cursor;
    ui.ev_id = 0xFFu;
    ui.ev_keep = 0;
    ui.ev_vel = 0;
    ui.pick = 0;
    ev_fix();
}

/* the row showing c (after a move it may sit elsewhere in the order) */
static void ev_follow(uint32_t c)
{
    uint32_t n = ev_list(ev_rw), r;
    for (r = 0; r < n && ev_rw[r] != c; r++)
        ;
    if (r < n)
        ui.ev_row = (uint16_t)r;
}

/* what the list shows (graph_signature): the rows, their values, the one selected, QUANTIZE, ENABLED, + ADD's place */
static uint32_t ev_sig(void)
{
    const track_t *t = TSEL;
    uint16_t *rw = ev_rw;
    uint32_t n = ev_list(rw), h = 2166136261u, i, c;
    for (i = 0; i < n; i++) {
        c = rw[i];
        if (c >> 8 == EVK_REC)
            c ^= (uint32_t)motion.event[c & 0xFFu].place << 24 | (uint32_t)motion.event[c & 0xFFu].param << 16 |
                 (uint32_t)(uint16_t)motion.event[c & 0xFFu].value << 8;
        else if (ev_skd(c >> 8))
            c ^= (uint32_t)ev_sval(&t->step[c & 0xFFu], c >> 8) << 16;
        h = (h ^ c) * 16777619u;
    }
    for (i = 0; ev_lane() && i < 64u; i++)
        h = (h ^ pfx_lane[i]) * 16777619u;
    return (h ^ ev_row(n) * 2654435761u ^ ((uint32_t)ui.ev_step << 8 | ui.ev_id) * 104729u ^
            (uint32_t)motion_enabled(t) * 7919u ^ (uint32_t)t->p[P_SQNT] * 1299709u ^ ui.ev_vel * 15485863u) *
           16777619u;
}

static const char *ev_act_name(void)
{
    uint32_t c = ev_cur(ev_rw, 0), k = c >> 8;
    if (k == EVK_TOP || ev_lane())
        return "CLEAR";
    if (k == EVK_ADD)
        return ui.ev_id != EV_VEL ? "ADD" : ui.ev_vel ? "HIDE" : "SHOW";
    if (k != EVK_REC)
        return "--";
    return (motion.event[c & 0xFFu].param & MOTION_LOCK) ? "AUTO" : "LOCK";   /* what OCT+ turns it into */
}
static int ev_act_ready(void)
{
    uint32_t c = ev_cur(ev_rw, 0), k = c >> 8;
    if (ev_lane())
        return pfx_lane_used();
    if (chain_busy())
        return 0;
    if (k == EVK_TOP)
        return motion_count(TSEL) != 0u;
    if (k == EVK_ADD)
        return ev_sid(ui.ev_id) || (motion.count < MOTION_MAX && ev_id_ok(TSEL, ui.ev_id));
    return k == EVK_REC;
}

static int ev_busy(void)
{
    if (!chain_busy())
        return 0;
    ui_message("STOP TO EDIT");
    return 1;
}

/* a CHANCE / RATCH / NUDGE / VEL row (code c, kind k, step a) turned s on KNOB slot (2 the step, 4 the value) */
static void ev_step_knob(track_t *t, uint32_t slot, int32_t s, uint32_t c)
{
    uint32_t k = c >> 8, a = c & 0xFFu, len = ev_len(t), m = (uint32_t)(s > 0 ? s : -s);
    int32_t to = (int32_t)a, at = (int32_t)a, v = ev_sval(&t->step[a], k);
    if (slot == 1u) {                                   /* the next step inside LEN where it is at its default */
        if (k == EVK_VEL)
            return;                                     /* (VEL: every note step has its row) */
        while (m--) {                                   /* a detent each */
            do
                at += s > 0 ? 1 : -1;
            while (at >= 0 && at < (int32_t)len && !ev_sdef(&t->step[at], k));
            if (at < 0 || at >= (int32_t)len)
                break;
            to = at;
        }
        if (to == (int32_t)a)
            return;
        step_undo_take(t, 0x400u | slot | k << 4);      /* (a knob turned on, this kind of row) */
        ev_sput(&t->step[a], k, ev_sdefv(k));
        ev_sput(&t->step[to], k, v);
        if (ui.ev_keep == c)
            ui.ev_keep = EVC(k, to);
        c = EVC(k, to);
    } else if (slot == 3u) {                            /* the value: CHANCE 0..100 %, RATCH x1..x4, NUDGE -8..+7, */
        v = k == EVK_CHANCE ? clamp(v + accel(EN_K1 + slot, s, 100), 0, 100) : k == EVK_RATCH ? clamp(v + s, 1, 4)
            : k == EVK_VEL ? clamp(v + accel(EN_K1 + slot, s, 126), 1, 127) : clamp(v + s, -8, 7);   /* VEL 1..127 */
        if (k == EVK_NUDGE && t->p[P_SQNT])
            ui_message("QUANTIZE IS ON");              /* (kept: it plays once QUANTIZE is OFF) */
        if (v == ev_sval(&t->step[a], k))
            return;
        step_undo_take(t, 0x400u | slot | k << 4);
        ev_sput(&t->step[a], k, v);
        ui.ev_keep = (uint16_t)c;                      /* (back at its default it stays listed while edited) */
    } else {
        return;
    }
    motion_undo_done(t);
    ev_follow(c);
}

/* #223 pick list (defined below): open / close / step while PARAM is edited */
enum { PK_OFF, PK_AUTO, PK_MDST };
static void pk_open(uint32_t kind);
static void pk_close(void);
static int pk_knob(int32_t s);

/* PUNCH LANE's edits: effect e now on steps a..z (layered on what they hold); the row its run starts (joined to a
 * run of the same effect before it) selected */
static void lane_put(uint32_t e, uint32_t a, uint32_t z)
{
    uint32_t i;
    for (i = a; i <= z; i++)
        pfx_lane[i] |= PF_BIT(e);
    while (a && (pfx_lane[a - 1u] & PF_BIT(e)))
        a--;
    ev_follow(EVC(EVK_RUN + e, a));
}
/* KNOB 2 (slot 1): run c s steps later / earlier, inside the lane's 64; KNOB 3 (2): its length, 1 step at least;
 * KNOB 4 (3): its effect, the next / previous in the keys' order (PUNCH-IN 1/2's F3..F5, then 2/2's F3..D5) */
static void lane_knob(uint32_t slot, uint32_t c, int32_t s)
{
    uint32_t e = (c >> 8) - EVK_RUN, a = c & 63u, z = lane_end(c), i, n = 0;
    uint8_t ord[PF_NFX];
    if (slot == 1u) {
        uint32_t to = (uint32_t)clamp((int32_t)a + s, 0, 63 - (int32_t)(z - a));
        lane_cut(c);
        lane_put(e, to, to + z - a);
    } else if (slot == 2u) {
        lane_cut(c);
        lane_put(e, a, (uint32_t)clamp((int32_t)z + s, (int32_t)a, 63));
    } else {
        for (i = 0; i < 2u * PF_KEYS && n < PF_NFX; i++) {   /* (the two maps hold every effect once) */
            uint32_t m = i < PF_KEYS ? PF_DEF[i] : PF2_DEF[i - PF_KEYS];
            if (m < PF_NFX)
                ord[n++] = (uint8_t)m;
        }
        for (i = 0; i < n && ord[i] != e; i++)
            ;
        lane_cut(c);
        lane_put(ord[clamp((int32_t)i + s, 0, (int32_t)n - 1)], a, z);
    }
}

/* KNOB slot turned s on AUTOMATION */
static void ev_knob(uint32_t slot, int32_t s)
{
    track_t *t = TSEL;
    uint32_t n, c = ev_cur(ev_rw, &n), r = ev_row(n), k = c >> 8, i, step, id;
    const motion_event_t *e;
    const param_desc_t *d;
    if (slot == 0u) {
        uint32_t to = (uint32_t)clamp((int32_t)r + s, 0, (int32_t)n - 1);
        if (to != r) {                                  /* another row: the one edited may leave the list now */
            pk_close();
            ui.ev_keep = 0;
            ui.ev_row = (uint16_t)to;
            ev_follow(ev_rw[to]);
        }
        return;
    }
    if (ev_lane()) {
        if (k >= EVK_RUN) {
            lane_undo_take(0x800u | slot);              /* (a knob turned on: one undo) */
            lane_knob(slot, c, s);
            lane_undo_done();
        }
        return;
    }
    if (ev_busy())
        return;
    if (k == EVK_TOP) {                                 /* ENABLED: KNOB 4 right ON, left OFF */
        if (slot == 3u)
            motion_set_enabled(t, s > 0);
        return;
    }
    if (k == EVK_QNT) {                                 /* QUANTIZE: KNOB 4 right ON, left OFF */
        if (slot == 3u)
            t->p[P_SQNT] = s > 0;
        return;
    }
    if (k == EVK_ADD) {                                 /* + ADD: where it goes */
        ev_fix();
        if (slot == 1u) {
            pk_close();
            ui.ev_step = (uint8_t)clamp((int32_t)ui.ev_step + s, 0, (int32_t)ev_len(t) - 1);
        } else if (slot == 2u) {                        /* #223: flat full-screen PARAM list */
            if (ui.pick != PK_AUTO)
                pk_open(PK_AUTO);
            (void)pk_knob(s);
        } else {
            pk_close();
        }
        return;
    }
    if (k != EVK_REC) {
        if (slot != 2u)
            pk_close();
        ev_step_knob(t, slot, s, c);
        return;
    }
    i = c & 0xFFu;
    e = &motion.event[i];
    step = e->place & 63u;
    id = MOTION_ID(e);
    if (slot == 1u) {                                   /* the next step where its parameter is free */
        pk_close();
        uint32_t top = ev_len(t) > step ? ev_len(t) : step + 1u, m = (uint32_t)(s > 0 ? s : -s);
        int32_t to = (int32_t)step, at = (int32_t)step;
        while (m--) {                                   /* a detent each: the next free step */
            do
                at += s > 0 ? 1 : -1;
            while (at >= 0 && at < (int32_t)top && motion_find(t, (uint32_t)at, id) >= 0);
            if (at < 0 || at >= (int32_t)top)
                break;
            to = at;
        }
        if (to == (int32_t)step)
            return;
        motion_undo_take(t, 0x200u | slot | i << 4);   /* (a knob turned on, this record) */
        (void)motion_move(t, i, (uint32_t)to, id, e->value);
    } else if (slot == 2u) {                            /* #223: flat full-screen PARAM list */
        if (ui.pick != PK_AUTO)
            pk_open(PK_AUTO);
        (void)pk_knob(s);
        return;
    } else {                                            /* the value */
        pk_close();
        d = motion_target_desc(t, id);
        if (!d) {                                      /* a stale record: this engine has no such field */
            ui_message("NO PARAM");
            return;
        }
        s = accel(EN_K1 + slot, s, d->fmt == F_ENUM ? 0 : d->max - d->min);
        motion_undo_take(t, 0x200u | slot | i << 4);   /* (a knob turned on, this record) */
        (void)motion_move(t, i, step, id, (int16_t)param_turn(d, e->value, s));
    }
    motion_undo_done(t);
    ev_follow(c);
}

/* OCT+: on + ADD what KNOB 2 / 3 set; a record's kind LOCK <-> AUTO; on ENABLED, CLEAR (the dialog); QUANTIZE, a
 * step's field: nothing (their value is KNOB 4's) */
static void ev_oct(void)
{
    track_t *t = TSEL;
    uint32_t c = ev_cur(ev_rw, 0), k = c >> 8;
    int32_t at;
    if (ev_lane()) {
        if (!pfx_lane_used())
            ui_message("NOTHING TO CLEAR");
        else
            confirm_open(CF_CLEAR_LANE, 0);
        return;
    }
    if (ev_busy())
        return;
    if (k == EVK_TOP) {
        if (!motion_count(t))
            ui_message("NOTHING TO CLEAR");
        else
            confirm_open(CF_CLEAR_MOTION, song.sel);
        return;
    }
    if (k == EVK_ADD) {
        ev_fix();
        if (!ev_id_ok(t, ui.ev_id))
            return;
        if (ui.ev_id == EV_VEL) {                       /* VEL: its rows shown / hidden (on the step, if a note) */
            ui.ev_vel ^= 1u;
            ui.ev_keep = 0;
            ev_follow(EVC(EVK_VEL, ui.ev_step));
            ui_message(ui.ev_vel ? "VEL SHOWN" : "VEL HIDDEN");
            return;
        }
        if (ev_sid(ui.ev_id)) {                         /* a step's CHANCE 50 % / RATCH x2 / NUDGE +4 */
            uint32_t sk = ev_skind(ui.ev_id);
            if (!ev_sdef(&t->step[ui.ev_step], sk)) {
                ev_follow(EVC(sk, ui.ev_step));
                ui_message("ALREADY LISTED");
                return;
            }
            step_undo_take(t, 0);
            ev_sput(&t->step[ui.ev_step], sk, ev_sadd(sk));
            motion_undo_done(t);
            ev_follow(EVC(sk, ui.ev_step));
            ui_message(sk == EVK_CHANCE ? "CHANCE ADDED" : sk == EVK_RATCH ? "RATCH ADDED" :
                       t->p[P_SQNT] ? "QUANTIZE IS ON" : "NUDGE ADDED");
            return;
        }
        if ((at = motion_find(t, ui.ev_step, ui.ev_id)) >= 0) {   /* one is there already: show it */
            ev_follow(EVC(EVK_REC, at));
            ui_message("ALREADY LISTED");
            return;
        }
        if (motion.count >= MOTION_MAX) {
            ui_message("AUTOMATION FULL");
            return;
        }
        motion_undo_take(t, 0);
        if (ui.ev_id == MFX_BEND)                       /* BEND has no lock kind: an automation event */
            (void)motion_set_event(t, ui.ev_step, MFX_BEND, 0);
        else
            (void)motion_set_lock(t, ui.ev_step, ui.ev_id, motion_target_base_value(t, ui.ev_id));
        motion_undo_done(t);
        if ((at = motion_find(t, ui.ev_step, ui.ev_id)) >= 0)
            ev_follow(EVC(EVK_REC, at));
        ui_message(ui.ev_id == MFX_BEND ? "BEND ADDED" : "LOCK ADDED");
        return;
    }
    if (k == EVK_REC) {
        const motion_event_t e = motion.event[c & 0xFFu];
        uint32_t lock = MOTION_ID(&e) == MSEQ_PITCH || !(e.param & MOTION_LOCK);
        if (MOTION_ID(&e) == MFX_BEND) {                /* BEND is always automation */
            ui_message("ALWAYS AUTO");
            return;
        }
        motion_undo_take(t, 0);
        (void)motion_put(t, e.place & 63u, MOTION_ID(&e), e.value, lock ? MOTION_LOCK : 0u);
        motion_undo_done(t);
        ui_message(lock ? "NOW A LOCK" : "NOW AUTOMATION");
    }
}

/* SEQ > DETAIL (1.5.1, #199; ui_input.c sd_turn, ui_draw.c, ui_graph.c graph_detail): KNOB 1..4 are these fields of
 * the cursor step, the ones the rows above list (one storage). A step takes them where they play: a NOTE step (notes or
 * hits); CHANCE a TIE too (a failed roll cuts the held note). A REST or an empty step none (nothing to hear) */
static const uint8_t SD_KIND[4] = {EVK_CHANCE, EVK_RATCH, EVK_NUDGE, EVK_VEL};
static int sd_takes(const step_t *s, uint32_t k) { return step_on(s) || (k == EVK_CHANCE && s->time == ST_TIE); }

/* AUTOMATION's OCT-: the row's record goes, a CHANCE / RATCH / NUDGE / VEL back to its default (the row below
 * moves up; SAVE held undoes it) */
static void ev_delete(void)
{
    track_t *t = TSEL;
    uint32_t n, c = ev_cur(ev_rw, &n), r = ev_row(n), k = c >> 8;
    const motion_event_t *e;
    if (k == EVK_TOP || k == EVK_QNT || k == EVK_ADD || k == EVK_LNONE) {
        ui_message("NOTHING TO DEL");
        return;
    }
    if (k >= EVK_RUN) {
        lane_undo_take(0);
        lane_cut(c);
        lane_undo_done();
        ui.ev_row = (uint16_t)r;
        ui_message("DELETED");
        return;
    }
    if (ev_busy())
        return;
    if (k == EVK_REC) {
        e = &motion.event[c & 0xFFu];
        motion_undo_take(t, 0);
        motion_delete_event(t, e->place & 63u, MOTION_ID(e));
    } else {
        step_undo_take(t, 0);
        ev_sput(&t->step[c & 0xFFu], k, ev_sdefv(k));
        if (ui.ev_keep == c)
            ui.ev_keep = 0;
    }
    motion_undo_done(t);
    ui.ev_row = (uint16_t)r;                             /* (ev_row clamps it to the new count) */
    ui_message(k == EVK_VEL ? "VEL 96" : "DELETED");
}

/* ------------------------------------------------------------ #223 pick --- */
/* Flat full-screen lists for AUTOMATION's PARAM and MOD's DST.
 * Each row is selectable: tag = family (left), name = short label (right). */
#define PK_ROWS 96u
typedef struct { uint16_t id; } pk_row_t;   /* tag regenerated when drawn (pk_tag / pk_label) */
static pk_row_t pk_rows[PK_ROWS];
static uint8_t pk_n, pk_cur;
static const track_t *pk_trk;                  /* the track the rows were built for */
static uint8_t pk_kind;                        /* PK_AUTO / PK_MDST: which short-name helper they take */

static void pk_add_item(uint32_t id)
{
    if (pk_n >= PK_ROWS)
        return;
    pk_rows[pk_n].id = (uint16_t)id;
    pk_n++;
}
/* short name for an automation / motion param (family is the row tag; b holds 16) */
static void pk_auto_name(const track_t *t, uint32_t id, char *b)
{
    if (id == MSEQ_PITCH) {
        str_cpy(b, "PITCH", 16);
        return;
    }
    if (id == MFX_BEND) {
        str_cpy(b, "BEND", 16);
        return;
    }
    if (ev_sid(id)) {
        str_cpy(b, id == EV_CHANCE ? "CHANCE" : id == EV_RATCH ? "RATCH" : id == EV_VEL ? "VELOCITY" : "NUDGE", 16);
        return;
    }
    if (id >= P_E0 && id <= P_E7) {
        str_cpy(b, param_list_name(t, id, 1), 16);
        return;
    }
    if (id == P_LEVEL)
        str_cpy(b, "LEVEL", 16);
    else if (id == P_GLIDE)
        str_cpy(b, "GLIDE", 16);
    else if (id == P_DETUNE)
        str_cpy(b, "UNI DETUNE", 16);
    else if (id == P_SPRD)
        str_cpy(b, "SPREAD", 16);
    else if (id == P_DIST)
        str_cpy(b, "DISTORT", 16);
    else if (id == P_DLY)
        str_cpy(b, "DELAY", 16);
    else if (id == P_REV)
        str_cpy(b, "REVERB", 16);
    else if (id == P_SLPAT)
        str_cpy(b, "PATTERN", 16);
    else if (id == P_SLRATE)
        str_cpy(b, "RATE", 16);
    else if (id == P_SLDEPTH)
        str_cpy(b, "MIX", 16);
    else if (id == MFX_TSPEED)
        str_cpy(b, "SPEED", 16);
    else if (id == MFX_TWOW)
        str_cpy(b, "FLUTR", 16);
    else if (id == P_CHRD)
        str_cpy(b, "CHORD", 16);
    else if (id == P_VOIC)
        str_cpy(b, "VOICING", 16);
    else
        str_cpy(b, track_desc(t, id)->label, 16);
}
/* Shared FX destination list for AUTOMATION PARAM and MOD DST (EFFECTS order).
 * Chorus MIX last. md 0xFF = automation-only (no matrix destination). */
typedef struct { uint8_t pid, md, st, mix; const char *tag, *name; } fx_dst_t;
static const fx_dst_t FX_DST[] = {
    {P_DIST, MD_DIST, INS_DIST, 0, "DISTORT", "DISTORT"},
    {P_ED_FX, MD_TONE, INS_DIST, 0, "DISTORT", "TONE"},
    {P_IDMODE, 0xFF, INS_DIST, 0, "DISTORT", "MODE"},
    {P_IDMIX, MD_DMIX, INS_DIST, 1, "DISTORT", "MIX"},
    {P_ICBITS, MD_BITS, INS_CRUSH, 0, "CRUSH", "BITS"},
    {P_ICRATE, MD_CRAT, INS_CRUSH, 0, "CRUSH", "RATE"},
    {P_ICLPF, MD_CLPF, INS_CRUSH, 0, "CRUSH", "LPF"},
    {P_ICMIX, MD_CMIX, INS_CRUSH, 1, "CRUSH", "MIX"},
    {P_IFTYPE, 0xFF, INS_FILTER, 0, "FILTER", "TYPE"},
    {P_IFCUT, MD_FCUT, INS_FILTER, 0, "FILTER", "CUTOFF"},
    {P_IFRES, MD_FRES, INS_FILTER, 0, "FILTER", "RESO"},
    {P_IFMIX, MD_FMIX, INS_FILTER, 1, "FILTER", "MIX"},
    {P_IPRATE, MD_PRAT, INS_PHASR, 0, "PHASER", "RATE"},
    {P_IPDEP, MD_PDEP, INS_PHASR, 0, "PHASER", "DEPTH"},
    {P_IPFBK, MD_PFBK, INS_PHASR, 0, "PHASER", "FDBK"},
    {P_IPMIX, MD_PMIX, INS_PHASR, 1, "PHASER", "MIX"},
    {P_ILRATE, MD_FRAT, INS_FLANG, 0, "FLANGER", "RATE"},
    {P_ILDEP, MD_FDEP, INS_FLANG, 0, "FLANGER", "DEPTH"},
    {P_ILMIX, MD_LMIX, INS_FLANG, 1, "FLANGER", "MIX"},
    {P_IHRATE, MD_HRAT, INS_CHOR, 0, "CHORUS", "RATE"},
    {P_IHDEP, MD_HDEP, INS_CHOR, 0, "CHORUS", "DEPTH"},
    {P_IHMIX, MD_CHO, INS_CHOR, 1, "CHORUS", "MIX"},
    {MFX_TIME, MD_DTIME, INS_DLY, 0, "DELAY", "TIME"},
    {MFX_FB, MD_DFB, INS_DLY, 0, "DELAY", "FDBK"},
    {MFX_COLOR, MD_DCOLOR, INS_DLY, 0, "DELAY", "COLOR"},
    {P_DLY, MD_DLY, INS_DLY, 1, "DELAY", "MIX"},
    {MFX_SIZE, MD_RSIZE, INS_REV, 0, "REVERB", "SIZE"},
    {MFX_DAMP, MD_RDAMP, INS_REV, 0, "REVERB", "DAMP"},
    {P_REV, MD_REV, INS_REV, 1, "REVERB", "MIX"},
    {P_SLPAT, MD_SLPAT, INS_SLCR, 0, "SLICER", "PATTERN"},
    {P_SLRATE, MD_SLRATE, INS_SLCR, 0, "SLICER", "RATE"},
    {P_SLDEPTH, MD_SLDEPTH, INS_SLCR, 1, "SLICER", "MIX"},
    {MFX_TSPEED, MD_TSPEED, INS_TAPE, 0, "TAPE", "SPEED"},
    {MFX_TWOW, MD_TWOW, INS_TAPE, 0, "TAPE", "FLUTR"},
};
/* Reverb SEND and CHAIN have separate banks. Delay and legacy SLICER USED tracks stay unavailable. */
static int fx_dst_visible(const track_t *t, uint32_t st, int is_mix)
{
    int32_t tr = (int32_t)(t - trk), own;
    if (st < INS_N || st == INS_REV)
        return 1;
    if (st == INS_TAPE) {                             /* SPEED / WOW: CHAIN owner, MASTER all, SEND first claim */
        int32_t m = song.g[G_TAPEMODE];
        if (m == TAPE_MASTER)
            return 1;
        if (TAPE_OWNER_OF(m) >= 0)
            return TAPE_OWNER_OF(m) == tr;
        return 1;
    }
    if (st == INS_SLCR)
        return !sl_trk_used(t);
    own = bus_own(st == INS_REV ? 1u : 0u);
    if (own >= 0 && own != tr)
        return 0;
    (void)is_mix;
    return 1;
}
static int pk_auto_fx(uint32_t id)
{
    /* Every FX_DST pid falls in these ranges (insert knobs before P_FTYPE; SLICER PAT..MIX). */
    return MFX_ALL(id) || id == P_ED_FX || id == P_DIST || id == P_DLY || id == P_REV ||
           (id >= P_SLPAT && id <= P_SLDEPTH) || (id >= P_IDMODE && id < P_FTYPE);
}
static const char *pk_auto_group(uint32_t id)
{
    uint32_t i;
    if (ev_sid(id))
        return "STEP";
    if (id == MFX_BEND)
        return "VOICE";
    if (id == P_LEVEL || id == P_PAN || id == P_SPRD)
        return "MIX";
    if (id >= P_ATK && id <= P_ED_SHP)
        return "ENV";
    if (id >= P_LRATE && id <= P_LD_AMP)
        return "LFO";
    if (id == P_GLIDE || id == P_DETUNE)
        return "VOICE";
    for (i = 0; i < NELEM(FX_DST); i++)
        if (FX_DST[i].pid == id)
            return FX_DST[i].tag;
    if (id == P_CHRD || id == P_VOIC)
        return "CHORD";
    if (id >= P_LN0 && id <= P_LN7)
        return "DRUM";
    if (id >= P_E0)
        return "EDIT";
    return "OTHER";
}
/* build AUTOMATION's PARAM list (CHANCE.. then motion params by family tag). step == NSTEP: + ADD (every ok id);
 * else a record: only ids free on that step, plus the one already on it. *sel = index of id.
 * FX stages are appended in EFFECTS order so they are not scattered by P_* id. */
static uint32_t pk_build_auto(const track_t *t, uint32_t id, uint32_t step, uint32_t *sel)
{
    static const uint32_t STEP[] = {EV_CHANCE, EV_RATCH, EV_NUDGE, EV_VEL};
    uint32_t i;
    pk_n = 0;
    *sel = 0;
    pk_trk = t;
    pk_kind = PK_AUTO;
    if (step >= NSTEP) {                                /* + ADD: CHANCE / RATCH / NUDGE / VEL first */
        for (i = 0; i < NELEM(STEP); i++) {
            if (STEP[i] == id)
                *sel = pk_n;
            pk_add_item(STEP[i]);
        }
    }
    for (i = 0; i < P_COUNT; i++) {
        if (pk_auto_fx(i) || !ev_id_ok(t, i) || (step < NSTEP && i != id && !ev_id_free(t, step, i)))
            continue;
        if (i == id)
            *sel = pk_n;
        pk_add_item(i);
    }
    if (step >= NSTEP || param_lock_only(id) || ev_id_free(t, step, MSEQ_PITCH)) {
        /* PITCH: lock-only (id 127), not in p[]. Keep it in the K3 list even when another parameter is
         * showing, so a row changed away from PITCH can be changed back. */
        if (id == MSEQ_PITCH)
            *sel = pk_n;
        pk_add_item(MSEQ_PITCH);
    }
    for (i = 0; i < NELEM(FX_DST); i++) {
        uint32_t x = FX_DST[i].pid;
        if (!fx_dst_visible(t, FX_DST[i].st, FX_DST[i].mix) || !fx_target_available(t, x) ||
            !ev_id_ok(t, x) || (step < NSTEP && x != id && !ev_id_free(t, step, x)))
            continue;
        if (x == id)
            *sel = pk_n;
        pk_add_item(x);
    }
    return pk_n;
}
/* short name for a non-FX matrix destination (FX rows use FX_DST[].name) */
static void pk_mdst_name(const track_t *t, uint32_t d, char *b)
{
    static const char *const LONG[] = {
        "OFF", "PITCH", "CUTOFF", "SHAPE", "AMP", "PAN", "DISTORT", "MIX", "DELAY", "REVERB", "RATE",
        "VIBRATO", "E1", "E2", "E3", "E4", "E5", "E6", "E7", "E8", "DEPTH", "PATTERN", "RATE",
        "MIX", "CHORD", "VOICING"};
    d = (uint32_t)clamp((int32_t)d, 0, MD_N - 1);
    if (MD_ENGINE(d)) {
        const char *l = param_list_name(t, P_E0 + d - MD_E1, 1);
        if (l && l[0] && l[0] != '-') {
            str_cpy(b, l, 16);
            return;
        }
    }
    if (d < NELEM(LONG))
        str_cpy(b, LONG[d], 16);
    else
        str_cpy(b, N_MDST[d], 16);
}
static const char *pk_mdst_group(uint32_t d)
{
    uint32_t i;
    if (d == MD_OFF)
        return "OFF";
    if (d <= MD_AMP || d == MD_VEL)
        return "VOICE";
    if (d == MD_PAN)
        return "MIX";
    if (d == MD_RATE || d == MD_VIB || d == MD_DEPTH)
        return "LFO";
    if (MD_CHORD(d))
        return "CHORD";
    if (MD_ENGINE(d))
        return "EDIT";
    for (i = 0; i < NELEM(FX_DST); i++)
        if (FX_DST[i].md == d)
            return FX_DST[i].tag;
    return "OTHER";
}
/* left-column family: same strings pk_add_item used to store */
static const char *pk_tag(const pk_row_t *r)
{
    if (pk_kind == PK_AUTO) {
        if (r->id == MSEQ_PITCH)
            return "SEQ";
        if (ev_sid(r->id))
            return "STEP";
        return pk_auto_group(r->id);
    }
    return pk_mdst_group(r->id);
}
/* DELAY in GRAIN mode: its three shared knobs are the grain's, as the DELAY page names them */
static const char *mdst_grain_name(uint32_t pid)
{
    if (!song.g[G_DGRAIN])
        return 0;
    return pid == MFX_TIME ? "SIZE" : pid == MFX_FB ? "DENS" : pid == MFX_COLOR ? "SPRD" : 0;
}
/* the row's label: FX_DST's name first, then the AUTOMATION / MOD DST short name */
static const char *pk_label(const pk_row_t *r)
{
    static char b[16];
    const char *g;
    uint32_t i;
    if (pk_kind == PK_AUTO) {
        for (i = 0; i < NELEM(FX_DST); i++)
            if (FX_DST[i].pid == r->id) {
                g = mdst_grain_name(FX_DST[i].pid);
                str_cpy(b, g ? g : FX_DST[i].name, sizeof b);
                return b;
            }
        pk_auto_name(pk_trk, r->id, b);
    } else {
        for (i = 0; i < NELEM(FX_DST); i++)
            if (FX_DST[i].md == r->id) {
                g = mdst_grain_name(FX_DST[i].pid);
                str_cpy(b, g ? g : FX_DST[i].name, sizeof b);
                return b;
            }
        pk_mdst_name(pk_trk, r->id, b);
    }
    return b;
}
/* MOD DST: voice/LFO/EDIT/CHORD first, then shared FX_DST (EFFECTS order, Chorus MIX last).
 * MD_* values stay append-only; visibility follows CHAIN/SEND/ownership. */
static uint32_t pk_build_mdst(const track_t *t, uint32_t d, uint32_t *sel)
{
    static const uint8_t HEAD[] = {
        MD_OFF, MD_PITCH, MD_CUT, MD_SHP, MD_AMP, MD_VEL, MD_PAN,
        MD_RATE, MD_VIB, MD_DEPTH,
        MD_E1, MD_E1 + 1, MD_E1 + 2, MD_E1 + 3, MD_E1 + 4, MD_E1 + 5, MD_E1 + 6, MD_E1 + 7,
        MD_CHRD, MD_VOIC};
    uint32_t i;
    pk_n = 0;
    *sel = 0;
    pk_trk = t;
    pk_kind = PK_MDST;
    for (i = 0; i < NELEM(HEAD); i++) {
        uint32_t x = HEAD[i];
        if (MD_ENGINE(x) && !param_live(track_desc(t, P_E0 + x - MD_E1)))
            continue;                                /* (an engine's empty "-" card) */
        if (x == d)
            *sel = pk_n;
        pk_add_item(x);
    }
    for (i = 0; i < NELEM(FX_DST); i++) {
        uint32_t x = FX_DST[i].md;
        if (x == 0xFFu || !fx_dst_visible(t, FX_DST[i].st, FX_DST[i].mix) || !fx_target_available(t, FX_DST[i].pid))
            continue;
        if (x == d)
            *sel = pk_n;
        pk_add_item(x);
    }
    return pk_n;
}
/* step from *cur by dir (+1 / -1); wrap at the ends */
static void pk_step(uint32_t *cur, int32_t dir)
{
    int32_t i;
    if (!pk_n)
        return;
    i = (int32_t)*cur + (dir > 0 ? 1 : -1);
    if (i < 0)
        i = (int32_t)pk_n - 1;
    else if (i >= (int32_t)pk_n)
        i = 0;
    *cur = (uint32_t)i;
}
static void pk_open(uint32_t kind)
{
    uint32_t sel = 0, id, step;
    uint32_t c, k;
    const track_t *t = TSEL;
    ui.pick = (uint8_t)kind;
    if (kind == PK_AUTO) {
        c = ev_cur(ev_rw, 0);
        k = c >> 8;
        if (k == EVK_REC) {
            id = MOTION_ID(&motion.event[c & 0xFFu]);
            step = motion.event[c & 0xFFu].place & 63u;
        } else {
            id = ui.ev_id;
            step = NSTEP;
        }
        pk_build_auto(t, id, step, &sel);
    } else if (kind == PK_MDST) {
        pk_build_mdst(t, (uint32_t)MOD_ROW(t, mod_ui_slot)[MF_DST], &sel);
    }
    pk_cur = (uint8_t)sel;
}
static void pk_close(void) { ui.pick = PK_OFF; }
/* apply the row under pk_cur to AUTOMATION or MOD */
static void pk_apply(void)
{
    track_t *t = TSEL;
    uint32_t id;
    if (!ui.pick || pk_cur >= pk_n)
        return;
    id = pk_rows[pk_cur].id;
    if (ui.pick == PK_AUTO) {
        uint32_t c = ev_cur(ev_rw, 0), k = c >> 8, step, from;
        if (k == EVK_ADD) {
            ui.ev_id = (uint8_t)id;
        } else if (k == EVK_REC && param_id_known(id)) {   /* PITCH is lock-only, not in p[] */
            step = motion.event[c & 0xFFu].place & 63u;
            from = MOTION_ID(&motion.event[c & 0xFFu]);
            if (id != from && ev_id_free(t, step, id)) {
                motion_undo_take(t, 0x200u | 2u | (c & 0xFFu) << 4);
                (void)motion_move(t, c & 0xFFu, step, id, motion_target_base_value(t, id));
                motion_undo_done(t);
                ui.ev_id = (uint8_t)id;
                ev_follow(c);
            }
        }
    } else if (ui.pick == PK_MDST) {
        MOD_ROW(t, mod_ui_slot)[MF_DST] = (int16_t)id;
    }
}
/* KNOB steps while a pick list is open: move the cursor and apply */
static int pk_knob(int32_t s)
{
    uint32_t m, cur;
    if (!ui.pick)
        return 0;
    cur = pk_cur;
    for (m = (uint32_t)(s > 0 ? s : -s); m; m--)
        pk_step(&cur, s > 0 ? 1 : -1);
    if (cur != pk_cur) {
        pk_cur = (uint8_t)cur;
        pk_apply();
    }
    return 1;
}
/* signature bit for the graph cache */
static uint32_t pk_sig(void)
{
    return ui.pick ? (uint32_t)ui.pick * 104729u + (uint32_t)pk_cur * 7919u + (uint32_t)pk_n * 9973u : 0u;
}
