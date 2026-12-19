/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* The song (the SONG page): up to ARR_SEC sections, played top to bottom, then from section 1 again. A section holds per
 * track a list of up to ARR_ENT entries, played left to right: entry e < 8 is sequence e + 1 (it plays once, its
 * own steps), entry e >= 8 a pause of 1, 2, 3, 4, 5, 8, 16 or 32 steps. An empty list is a silent track.
 * There is always at least one section: new music has the default song (arr_default), one section where each track
 * plays its sequence. Edits are live, also while the song runs: the player reads the playing section from a snapshot
 * taken at its start (arr_play_lists), so an edit of it lands at its next loop, and an edit of the next section
 * re-readies it from the new data (arr_edit_done). Deleting a section while the song runs or counts in is refused
 * (arr_sec_locked). An edit of a song latched as one section that appends a section makes the playing one end on its
 * clock track.
 * The store of a project or of the live music keeps it as its own object (patbank_store.c PB_SONG_O),
 * the wire written by arr_put and read back by arr_get. Main loop only. */
#define ARR_SEC 16u
#define ARR_ENT 16u
#define ARR_FMT 1u                       /* the wire's version byte */
#define ARR_HDR 4u                       /* the wire: 'S', 'G', ARR_FMT, the count of sections, then the lists */
/* a track's list in a section: n entries, entry i in the nibble (i & 1) of e[i / 2], low first; the nibbles past n are 0 */
typedef struct { uint8_t n, e[ARR_ENT / 2u]; } arr_list_t;
_Static_assert(sizeof(arr_list_t) == 9u, "a list is 9 bytes, on the wire too");
static struct {
    uint8_t nsec;                        /* 1..ARR_SEC (0 only before pb_clear_all) */
    arr_list_t sec[ARR_SEC][NTRK];       /* the sections past nsec are all 0 */
} arr;
#define ARR_WIRE_MAX (ARR_HDR + ARR_SEC * NTRK * sizeof(arr_list_t))

static uint8_t arr_ui_sec, arr_ui_trk, arr_ui_ent;   /* the SONG page cursor: section 0..nsec-1, track 0..NTRK-1, entry 0..n (n = ADD) */

/* the playing section's lists as they were when it started: the player reads these, so an edit of that section lands at
 * its next loop (arr_play_lists). Taken by the main loop at each section start; cleared when the song stops. */
static arr_list_t arr_snap[NTRK];
static uint8_t arr_snap_sec, arr_snap_on;
static void arr_snap_take(uint32_t sec)
{
    memcpy(arr_snap, arr.sec[sec], sizeof arr_snap);
    arr_snap_sec = (uint8_t)sec;
    arr_snap_on = 1;
}
/* the lists of section sec as the player reads them (the snapshot while that section plays) */
/* one section: it never flips, so each track's list is taken again where that list loops (arr_poll) */
static void arr_snap_track(uint32_t t)
{
    arr_snap[t] = arr.sec[arr_run.sec][t];
}
static const arr_list_t *arr_play_lists(uint32_t sec)
{
    return arr_snap_on && sec == arr_snap_sec ? arr_snap : arr.sec[sec];
}

/* one section, track t playing sequence cur[t] */
static void arr_default(const uint8_t *cur)
{
    uint32_t t;
    memset(&arr, 0, sizeof arr);
    arr.nsec = 1;
    arr_ui_sec = arr_ui_trk = arr_ui_ent = 0;
    for (t = 0; t < NTRK; t++) {
        arr.sec[0][t].n = 1;
        arr.sec[0][t].e[0] = cur[t];
    }
}

/* the song -> w (ARR_WIRE_MAX bytes of room); its length */
static uint32_t arr_put(uint8_t *w)
{
    uint32_t n = arr.nsec * NTRK * (uint32_t)sizeof(arr_list_t);
    w[0] = 'S'; w[1] = 'G'; w[2] = (uint8_t)ARR_FMT; w[3] = arr.nsec;
    memcpy(w + ARR_HDR, arr.sec, n);
    return ARR_HDR + n;
}

/* w holds a song of n bytes: its header, a count of sections the length agrees with, lists of at most ARR_ENT entries
 * with nothing past their end. A load (arr_get) and the editor backup (a restore) both check it here. */
static int arr_wire_ok(const uint8_t *w, uint32_t n)
{
    uint32_t k, i;
    if (n < ARR_HDR || w[0] != 'S' || w[1] != 'G' || w[2] != ARR_FMT || w[3] < 1u || w[3] > ARR_SEC ||
        n != ARR_HDR + w[3] * NTRK * sizeof(arr_list_t))
        return 0;
    for (k = 0; k < w[3] * NTRK; k++) {
        const arr_list_t *l = (const arr_list_t *)(w + ARR_HDR) + k;
        if (l->n > ARR_ENT)
            return 0;
        for (i = l->n; i < ARR_ENT; i++)
            if ((l->e[i / 2u] >> (i & 1u) * 4u) & 15u)
                return 0;
    }
    return 1;
}

static void arr_cur_clamp(void);              /* (the page's cursor, below) */

/* w (n bytes) -> the song; 0 when it does not parse (the song is left as it was) */
static int arr_get(const uint8_t *w, uint32_t n)
{
    if (!arr_wire_ok(w, n))
        return 0;
    memset(&arr, 0, sizeof arr);
    arr.nsec = w[3];
    memcpy(arr.sec, w + ARR_HDR, n - ARR_HDR);
    arr_cur_clamp();                          /* a loaded song may have fewer sections */
    return 1;
}

/* ------------------------------------------------------- the SONG page API --- */
/* The SONG page reads and edits the song through these (it draws nothing here): a list's entries and their steps, a
 * section's length, the sections themselves and the page's cursor. Every edit touches PB_SONG_O so the live store
 * writes the song. Main loop only. */
static const uint8_t ARR_PAUSE[8] = {1, 2, 3, 4, 5, 8, 16, 32};   /* the steps of a pause, entry 8..15 */
#define ARR_SILENT 16u                   /* an empty list: a silent track, round 16 steps (every list empty: the section) */
static uint32_t arr_entry(const arr_list_t *l, uint32_t i);   /* (the player: entry i of a list) */
static uint32_t arr_steps_in(const arr_list_t *ls, uint32_t t);   /* (the player: the steps of a list in ls) */

static void arr_edit_done(void);              /* (the player, below: an edit while the song runs) */
static int arr_enter(uint32_t t, uint32_t sec, uint32_t i, uint32_t prime);
/* the song changed: the live store's song object and the autosave's signature */
static void arr_touch(void)
{
    pb_dirty |= (uint8_t)(1u << PB_SONG_O);
    pb_gen++;
    arr_edit_done();
}
/* the song runs and sec is the section it is in (playing, or cued for a count-in): its delete is refused */
static int arr_sec_locked(uint32_t sec)
{
    if (song.playing)
        return sec == arr_run.sec;
    if (seq_counting())
        return sec == arr_run.nsec;
    return 0;
}
/* the entries of track t's list in section sec (0: no such section) */
static uint32_t arr_list_n(uint32_t sec, uint32_t t)
{
    return sec < arr.nsec ? arr.sec[sec][t].n : 0u;
}
/* how many steps entry i of track t's list ls[t] lasts (0: out of range); a 0 LEN is one step */
static uint32_t arr_ent_len_in(const arr_list_t *ls, uint32_t t, uint32_t i)
{
    const arr_list_t *l = ls + t;
    uint32_t e, len;
    if (i >= l->n)
        return 0;
    e = arr_entry(l, i);
    len = e >= PB_N ? ARR_PAUSE[e - PB_N] : e == pb_cur[t] ? (uint32_t)trk[t].p[P_SLEN] : pb_len[t * PB_N + e];
    return len ? len : 1u;
}
/* the section's clock track (the longest list in time, steps x DIV; ties keep the first track) of the lists ls: its
 * track and steps, both 0 when every list is empty; returns its time in samples */
static uint64_t arr_clock_in(const arr_list_t *ls, uint32_t *clk, uint32_t *steps)
{
    uint32_t t, n, c = 0, s = 0;
    uint64_t time, best = 0;
    for (t = 0; t < NTRK; t++) {
        if (!(n = arr_steps_in(ls, t)))
            continue;
        time = (uint64_t)n * div_samples((uint32_t)trk[t].p[P_SDIV]);
        if (time > best) {
            best = time;
            c = t;
            s = n;
        }
    }
    *clk = c;
    *steps = s;
    return best;
}
/* the UI's view of section sec (the live lists); clk and steps 0 when there is no such section */
static uint64_t arr_clock(uint32_t sec, uint32_t *clk, uint32_t *steps)
{
    if (sec >= arr.nsec) {
        *clk = 0;
        *steps = 0;
        return 0;
    }
    return arr_clock_in(arr.sec[sec], clk, steps);
}
/* how many steps entry i of track t's list in section sec lasts (the UI's view; 0 out of range) */
static uint32_t arr_ent_len(uint32_t sec, uint32_t t, uint32_t i)
{
    return sec < arr.nsec ? arr_ent_len_in(arr.sec[sec], t, i) : 0u;
}
/* the section's length: its clock track's steps, or ARR_SILENT when every list is empty */
static uint32_t arr_sec_steps(uint32_t sec)
{
    uint32_t clk, steps;
    return arr_clock(sec, &clk, &steps) ? steps : ARR_SILENT;
}
/* the section's length in samples: its clock track's, 0 when every list is empty */
static uint64_t arr_sec_time(uint32_t sec)
{
    uint32_t clk, steps;
    return arr_clock(sec, &clk, &steps);
}
/* the cursor inside the song: its section, and its track's list */
static void arr_cur_clamp(void)
{
    if (!arr.nsec) {                              /* (before pb_clear_all: no section or entry to point at) */
        arr_ui_sec = arr_ui_ent = 0;
        arr_ui_trk = (uint8_t)(arr_ui_trk % NTRK);
        return;
    }
    if (arr_ui_sec >= arr.nsec)
        arr_ui_sec = (uint8_t)(arr.nsec - 1u);
    arr_ui_trk = (uint8_t)(arr_ui_trk % NTRK);
    if (arr_ui_ent > arr_list_n(arr_ui_sec, arr_ui_trk))
        arr_ui_ent = (uint8_t)arr_list_n(arr_ui_sec, arr_ui_trk);
}
/* entry i of a list in its nibble (i & 1 of e[i / 2], low first), the other nibble kept */
static void arr_nib(arr_list_t *l, uint32_t i, uint32_t e)
{
    uint8_t m = (uint8_t)((i & 1u) ? 0x0Fu : 0xF0u);
    l->e[i / 2u] = (uint8_t)((l->e[i / 2u] & m) | (uint8_t)((e & 15u) << (i & 1u) * 4u));
}
/* entry i of track t's list in section sec set to e: replace i < n, append at i == n, nothing else */
static void arr_ent_set(uint32_t sec, uint32_t t, uint32_t i, uint32_t e)
{
    arr_list_t *l;
    uint8_t v[ARR_ENT];
    uint32_t k, n;
    if (sec >= arr.nsec || t >= NTRK || e > 15u)
        return;
    l = &arr.sec[sec][t];
    n = l->n;
    for (k = 0; k < n; k++)
        v[k] = (uint8_t)arr_entry(l, k);
    if (i < n) {
        if (v[i] == e)
            return;
        v[i] = (uint8_t)e;
    } else if (i == n && n < ARR_ENT)
        v[n++] = (uint8_t)e;
    else
        return;
    memset(l->e, 0, sizeof l->e);
    for (k = 0; k < n; k++)
        arr_nib(l, k, v[k]);
    l->n = (uint8_t)n;
    arr_touch();
}
/* entry i of track t's list in section sec removed, the rest shifted down */
static void arr_ent_del(uint32_t sec, uint32_t t, uint32_t i)
{
    arr_list_t *l;
    uint8_t v[ARR_ENT];
    uint32_t k, n;
    if (sec >= arr.nsec || t >= NTRK)
        return;
    l = &arr.sec[sec][t];
    n = l->n;
    if (i >= n)
        return;
    for (k = 0; k < n; k++)
        v[k] = (uint8_t)arr_entry(l, k);
    for (k = i; k + 1u < n; k++)
        v[k] = v[k + 1u];
    n--;
    memset(l->e, 0, sizeof l->e);
    for (k = 0; k < n; k++)
        arr_nib(l, k, v[k]);
    l->n = (uint8_t)n;
    arr_touch();
}
/* a section copied after the last one (from of the existing ones) */
static void arr_sec_add(uint32_t from)
{
    if (arr.nsec >= ARR_SEC || from >= arr.nsec)
        return;
    memcpy(&arr.sec[arr.nsec], &arr.sec[from], sizeof arr.sec[0]);
    arr.nsec++;
    arr_touch();
}
/* section sec removed, the sections after it down one; the player's indices follow while the song runs */
static void arr_sec_del(uint32_t sec)
{
    uint32_t k, f;
    if (arr.nsec <= 1u || sec >= arr.nsec)
        return;
    for (k = sec; k + 1u < arr.nsec; k++)
        memcpy(&arr.sec[k], &arr.sec[k + 1u], sizeof arr.sec[k]);
    f = motion_guard();
    arr.nsec--;
    memset(&arr.sec[arr.nsec], 0, sizeof arr.sec[0]);
    if (song.playing) {
        if (sec < arr_run.sec)
            arr_run.sec--;
        if (sec < arr_snap_sec)
            arr_snap_sec--;
        arr_run.nsec = (uint8_t)((arr_run.sec + 1u) % arr.nsec);   /* the player always advances in order */
    } else if (seq_counting() && sec < arr_run.nsec)
        arr_run.nsec--;
    motion_unguard(f);
    arr_touch();
}
/* the song is the default one: one section, each track playing its sequence */
static int arr_default_p(void)
{
    uint32_t t;
    if (arr.nsec != 1u)
        return 0;
    for (t = 0; t < NTRK; t++)
        if (arr.sec[0][t].n != 1u || arr_entry(&arr.sec[0][t], 0) != pb_cur[t])
            return 0;
    return 1;
}

/* ------------------------------------------------------------- the player --- */
/* The main loop plays the song (arr_poll, every pass): a track's next entry goes in (pb_select, or a pause: seq.c
 * seq_pause) on its entry's last step, the playhead put on the new one's last step so the next step is its step 1.
 * The section ends when its clock track (the longest list, in steps x DIV) ends its list; the other tracks loop their
 * lists and are cut there: on the clock's final step, a track whose step lasts to the section's end gets the next
 * section's first entry, and the audio ISR (seq.c arr_boundary) starts every track on its step 1. One section: no end,
 * each track loops its list on its own. PLAY: arr_cue readies the section to start from; a start it did not ready
 * (MIDI Start, the free take) starts section 1, each track's first entry put in a pass late. */
static struct {
    uint8_t ent[NTRK];                   /* the entry of its list track t plays */
    uint8_t base[NTRK];                  /* seq_nstart[t] before its step 1: the entry's steps started are seq_nstart - base */
    uint8_t cut[NTRK];                   /* the entry the next section (or the start) begins with is in */
    uint8_t flip, cued;
    uint8_t err;                         /* pb_select's failure code: the song stops, it does not play the wrong sequence */
} arr_play;

/* entry i of a list: 0..7 sequence, 8..15 pause */
static uint32_t arr_entry(const arr_list_t *l, uint32_t i) { return (uint32_t)(l->e[i / 2u] >> (i & 1u) * 4u) & 15u; }
/* the steps of track t's list in ls (0: empty) */
static uint32_t arr_steps_in(const arr_list_t *ls, uint32_t t)
{
    uint32_t i, n = 0;
    for (i = 0; i < (ls + t)->n; i++)
        n += arr_ent_len_in(ls, t, i);
    return n;
}
/* section sec is the one the next start or section end begins: its clock and steps for the ISR (seq.c arr_run) */
static void arr_ready(uint32_t sec)
{
    uint32_t t, k, clk, steps, multi = arr.nsec > 1u, f;
    const arr_list_t *ls = arr_play_lists(sec);
    (void)arr_clock_in(ls, &clk, &steps);
    for (t = 0; t < NTRK; t++) {
        if (!arr_steps_in(ls, t))
            continue;
        for (k = 0; k < arr.nsec && !multi; k++)
            multi = arr_play_lists(k)[t].n != 1u || arr_entry(&arr_play_lists(k)[t], 0) >= PB_N;
    }
    f = motion_guard();
    arr_run.nsec = (uint8_t)sec;
    arr_run.bound = (uint8_t)(arr.nsec > 1u);
    arr_run.nclk = (uint8_t)(arr_run.bound ? clk : 0u);    /* (one section: no clock, the tracks tick in their order) */
    arr_run.nleft = (uint16_t)(arr_run.bound ? (steps ? steps : ARR_SILENT) : 0u);
    arr_run.multi = (uint8_t)multi;
    motion_unguard(f);
}
/* an edit while the song runs: the playing section (or the cued one) keeps its course and the next one is readied from
 * the new data; a section appended to a one-section song makes the playing one end on its clock track */
static void arr_edit_done(void)
{
    uint32_t cur, clk, steps, e, n, i, t, len, started, remaining = 0, f;
    const arr_list_t *pl;
    if (!song.playing && !seq_counting())
        return;
    if (song.playing && !arr_run.bound && arr.nsec > 1u) {
        if (arr_run.nsec == arr_run.sec)                 /* (latched as one section: ready the section appended) */
            arr_run.nsec = (uint8_t)((arr_run.sec + 1u) % arr.nsec);
        cur = arr_run.sec;
        pl = arr_play_lists(cur);
        (void)arr_clock_in(pl, &clk, &steps);
        e = arr_play.ent[clk];
        n = pl[clk].n;
        started = (uint8_t)(seq_nstart[clk] - arr_play.base[clk]);
        if (e == 0u && started == 0u)
            remaining = 0u;                              /* (the clock's final step: the pass just wrapped) */
        else {
            if (e < n) {
                len = arr_ent_len_in(pl, clk, e);
                remaining = len > started ? len - started : 0u;
            }
            for (i = e + 1u; i < n; i++)
                remaining += arr_ent_len_in(pl, clk, i);
        }
        f = motion_guard();
        arr_run.clk = (uint8_t)clk;
        arr_run.left = (uint16_t)remaining;
        motion_unguard(f);
    }
    arr_ready(arr_run.nsec);
    if (song.playing)
        for (t = 0; t < NTRK; t++)
            if (arr_play.cut[t]) {
                if (arr_run.bound) {
                    if ((arr_play.err = (uint8_t)arr_enter(t, arr_run.nsec, 0, 1)))
                        return;                           /* (re-prime a track already entered the next section) */
                } else {                                        /* (one section left: it goes on from its list's top) */
                    if ((arr_play.err = (uint8_t)arr_enter(t, arr_run.sec, 0, 1)))
                        return;
                    arr_play.ent[t] = 0;
                    arr_play.cut[t] = 0;
                }
            }
}
/* entry i of track t's list in section sec goes in. prime: the track's next step is the entry's step 1 (its playhead on
 * the entry's last step); else (late) the entry goes on from the step the track is on. Returns pb_select's failure
 * code (the entry did not go in: the track is left as it was) */
static int arr_enter(uint32_t t, uint32_t sec, uint32_t i, uint32_t prime)
{
    const arr_list_t *l = arr_play_lists(sec) + t;
    track_t *tr = &trk[t];
    uint32_t e = l->n ? arr_entry(l, i) : PB_N, p = !l->n ? ARR_SILENT : e >= PB_N ? ARR_PAUSE[e - PB_N] : 0u, f;
    int rc = 0;
    if (!p && (rc = pb_select(t, e)) != 0)
        return rc;
    f = motion_guard();
    seq_pause[t] = (uint8_t)p;
    if (prime) {
        tr->seq_idx = (uint16_t)(seq_len(tr) - 1u);
        arr_play.base[t] = seq_nstart[t];
    } else
        arr_play.base[t] = (uint8_t)(seq_nstart[t] - (tr->seq_idx % seq_len(tr) + 1u));
    motion_unguard(f);
    return 0;
}
/* PLAY (the UI, before its transport request): the song from section sec, each track's first entry in */
static void arr_cue(uint32_t sec)
{
    uint32_t t;
    pb_need();
    sec = sec < arr.nsec ? sec : 0u;
    arr_ready(sec);
    for (t = 0; t < NTRK; t++) {
        int rc = arr_enter(t, sec, 0, 1);
        if (rc) {
            arr_play.err = (uint8_t)rc;                 /* (the start's arr_poll stops it and says why) */
            return;
        }
        arr_play.cut[t] = 1;
    }
    arr_play.cued = 1;
}
/* main loop, every pass */
static void arr_poll(void)
{
    uint32_t t, clk;
    pb_need();
    if (arr_play.err) {                                       /* a sequence the song needs did not go in: stop */
        uint32_t rc = arr_play.err;
        arr_play.err = 0;
        arr_play.cued = 0;
        ui_message(rc == 4u ? "SEQUENCES FULL" : "AUTOMATION FULL");
        seq_stop();
        transport_req = 0;
        return;
    }
    if (arr_play.flip != arr_run.flip) {                      /* a section (or the song) has started */
        arr_play.flip = arr_run.flip;
        arr_play.cued = 0;
        arr_snap_take(arr_run.sec);                           /* (its edits from here land at its next loop) */
        for (t = 0; t < NTRK; t++) {
            if (!arr_play.cut[t] && (arr_play.err = (uint8_t)arr_enter(t, arr_run.sec, 0, 0)))
                return;                                 /* (late; a failed switch stops the song in the next poll) */
            arr_play.cut[t] = 0;
            arr_play.ent[t] = 0;
        }
        arr_ready((arr_run.sec + 1u) % arr.nsec);
    }
    if (!song.playing) {
        arr_snap_on = 0;
        if (arr_play.cued && !transport_req && !cin_left)
            arr_play.cued = 0;                                /* (a cue nothing started: a count-in let go) */
        if (!arr_play.cued) {                                 /* stopped: the sequences in, a start from section 1 readied */
            memset((void *)seq_pause, 0, sizeof seq_pause);
            memset(arr_play.cut, 0, sizeof arr_play.cut);
            arr_ready(0);
        }
        return;
    }
    clk = arr_run.clk;
    for (t = 0; t < NTRK; t++) {
        const arr_list_t *l = arr_play_lists(arr_run.sec) + t;
        if (arr_play.cut[t])
            continue;
        if (arr_run.bound && !arr_run.left && !trk[t].nd_late &&   /* (a NUDGE latched: the section switch waits) */
            seq_left(&trk[t]) >= seq_left(&trk[clk])) {
            if ((arr_play.err = (uint8_t)arr_enter(t, arr_run.nsec, 0, 1)))   /* the section ends within this step */
                return;
            arr_play.cut[t] = 1;
        } else if (l->n && !trk[t].nd_late &&       /* (a NUDGE latched for this step: the switch waits for it) */
                   (uint8_t)(seq_nstart[t] - arr_play.base[t]) >= seq_len(&trk[t])) {
            if (!arr_run.bound && arr_play.ent[t] + 1u >= l->n)
                arr_snap_track(t);                  /* one section: this list loops here, so its edits land here */
            l = arr_play_lists(arr_run.sec) + t;
            if (!l->n)
                continue;
            arr_play.ent[t] = (uint8_t)((arr_play.ent[t] + 1u) % l->n);   /* on the entry's last step: the next one */
            if ((arr_play.err = (uint8_t)arr_enter(t, arr_run.sec, arr_play.ent[t], 1)))
                return;
        }
    }
}
