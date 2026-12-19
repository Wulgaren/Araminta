/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* Eight sequences per track (patbank.c, patbank_store.c): the packed steps are a project's, a switch keeps each sequence's
 * steps, LEN and automation (56 records), the project slots and the live music keep them through flash, and a damaged or
 * missing store leaves the loaded music alone. */
#define main hostsim_main
#include "hostsim.c"
#undef main

static int32_t fm1_enc_take(uint32_t e) { (void)e; return 0; }
static void fm1_irq_off(void) {}
static void fm1_irq_on(void) {}
static void lcd_sync(void) {}
static void lcd_power(uint32_t s) { (void)s; }
static void lcd_wake_now(void) {}
static void lcd_blit(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint16_t *p)
{ (void)x; (void)y; (void)w; (void)h; (void)p; }
#define FELUCCA_FLASH 1
#include "../firmware/src/gfx.c"
#include "../firmware/src/panel.c"
#include "../firmware/src/ui.c"
#include "../firmware/src/menu_items.c"
static void panel_setup(void) {}

static uint8_t nor[0x100000], flash_ok = 1;
static int erase_error, fail_after = -1;
static uint32_t erase_err_at = ~0u;               /* one sector's erase fails (a save that fails after the bank) */
static uint32_t erases, as_erases;               /* (as_erases: the autosave's two sectors, 0xE5000 / 0x93000) */
static int st_read(uint32_t off, void *dst, uint32_t n) { memcpy(dst, nor + off, n); return 0; }
static int st_erase(uint32_t off)
{
    erases++;
    as_erases += off == 0xE5000u || off == 0x93000u;
    if (erase_error || off == erase_err_at) return -8;
    memset(nor + off, 0xFF, 4096);
    return 0;
}
static int st_prog(uint32_t off, const void *src, uint32_t n)
{
    const uint8_t *s = src;
    uint32_t i;
    if (fail_after == 0) return -9;
    if (fail_after > 0) fail_after--;
    for (i = 0; i < n; i++) nor[off + i] &= s[i];
    return 0;
}
static uint32_t irq_save(void) { return 0; }
static void irq_restore(uint32_t f) { (void)f; }
static uint32_t fl_jedec_ram(void) { return 0; }
static void fl_plain_window_init(void) {}
#define FL_FAR(fn) (fn)
#include "../firmware/src/storage.c"
#include "../firmware/src/upreset.c"
#include "../firmware/src/project.c"
#include "../firmware/src/patbank_store.c"

/* the bank is lists in an arena (patbank.c), the playing sequence the track's: this test keeps the dense view it
 * always had (pb_pat) and moves it in (mir_store) before a save and out (mir_load) after a load */
static uint8_t pb_pat[PB_NSEQ][PB_PAT_B];
static void mir_store(void)
{
    uint32_t q;
    for (q = 0; q < PB_NSEQ; q++) {
        uint32_t i, any = 0;                                     /* (a row never filled is all zero: left as it is: empty) */
        for (i = 0; i < PB_PAT_B; i++)
            any |= pb_pat[q][i];
        if (q % PB_N == pb_cur[q / PB_N]) {
            if (any)
                (void)pb_unpack_pat(trk[q / PB_N].step, pb_pat[q]);
        } else if (any)
            (void)pb_mput(q, pb_pat[q]);
        else
            pb_mempty(q);
    }
}
static void mir_load(void)
{
    uint32_t q;
    for (q = 0; q < PB_NSEQ; q++) {
        if (q % PB_N == pb_cur[q / PB_N])
            pb_pack_pat(pb_pat[q], trk[q / PB_N].step);
        else
            pb_mget(q, pb_pat[q]);
    }
}
static int t_save(uint32_t s, uint32_t o, uint32_t gen) { mir_store(); return pb_store_save(s, o, gen); }
static int t_load(uint32_t s, uint32_t gen) { int r = pb_store_load(s, gen); mir_load(); return r; }
#define pb_store_save t_save
#define pb_store_load t_load

/* a stored object's payload (the test's view: storage.c keeps no view of its own) */
static uint8_t view_buf[ST_PAYLOAD_SECTOR];
static const uint8_t *view(uint32_t obj, uint32_t *len)
{
    int n = st_load(obj, view_buf, sizeof view_buf);
    if (n < 0)
        return 0;
    *len = (uint32_t)n;
    return view_buf;
}

#define PB_BASE_END (OBJ_PB_BASE + OBJ_PB_N * 2u * ST_SECTOR)
_Static_assert(PB_BASE_END <= 0xDC000u, "the sequence banks overrun the user preset banks");
_Static_assert(PB_NOBJ * PB_NSTORE == OBJ_PB_N, "objects");
_Static_assert(PB_META_FIX + 3u * 800u <= ST_PAYLOAD_SECTOR, "fewer than 800 automation records fit the last object");

static int check(const char *what, int ok)
{
    printf("patbank: %-73s %s\n", what, ok ? "ok" : "FAIL");
    return ok ? 0 : 1;
}
static void reset(void)
{
    memset(nor, 0xFF, sizeof nor);
    memset(&song, 0, sizeof song);
    memset(trk, 0, sizeof trk);
    memset(&motion, 0, sizeof motion);
    memset(motion_active, 0, sizeof motion_active);
    memset(&as, 0, sizeof as);
    memset(&ui, 0, sizeof ui);
    memset(&favorites, 0, sizeof favorites);
    host_tracks_init();
    fm1_ms = 0;
    transport_req = 0;
    flash_ok = 1;
    erase_error = 0;
    fail_after = -1;
    erase_err_at = ~0u;
    ui_prefs = 0;
    ui_prefs2 = 0;
    proj_slot_used = 0;
    memset(proj_slot_sum, 0, sizeof proj_slot_sum);
    proj_name[0] = 0;
    pb_ready = 0;
    pb_dirty = 0;
    pb_gen = 0;
    pb_clear_all();
}
static void note(uint32_t t, uint32_t i, uint32_t n)       /* step i of track t: note n */
{
    step_t *s = &trk[t].step[i];
    s->time = ST_NOTE; s->n = 1; step_set_note(s, 0, n); s->vel = 100;
}
static int has(uint32_t t, uint32_t i, uint32_t n) { return trk[t].step[i].n == 1 && step_note(&trk[t].step[i], 0) == n; }
static int note_sounded(uint32_t t, uint32_t n)      /* a voice of track t holds note n */
{
    uint32_t i;
    for (i = 0; i < NVOICE; i++)
        if (trk[t].v[i].active && trk[t].v[i].note == n)
            return 1;
    return 0;
}

/* the song player (arrange.c): sequence s of track t made len steps long, a note on each step */
static void mkseq(uint32_t t, uint32_t s, uint32_t len)
{
    uint32_t i;
    (void)pb_select(t, s);
    trk[t].p[P_SLEN] = (int16_t)len;
    for (i = 0; i < len; i++)
        note(t, i, 60u + s);
}
/* track t's list in section sec: '1'..'8' sequences, 'a'..'h' pauses of 1 2 3 4 5 8 16 32 steps */
static void song_list(uint32_t sec, uint32_t t, const char *l)
{
    arr_list_t *L = &arr.sec[sec][t];
    uint32_t i, e;
    memset(L, 0, sizeof *L);
    for (i = 0; l[i]; i++) {
        e = l[i] >= 'a' ? 8u + (uint32_t)(l[i] - 'a') : (uint32_t)(l[i] - '1');
        L->e[i / 2u] |= (uint8_t)(e << (i & 1u) * 4u);
    }
    L->n = (uint8_t)i;
    if (arr.nsec < sec + 1u)
        arr.nsec = (uint8_t)(sec + 1u);
}
/* PLAY (from section sec) for `steps` steps of track 1, the main loop after every block. Per track, each step that
 * starts: "<sequence><step> " or "-<step> " in a pause ("!" after it: a pause sounded), and the block it started in */
static char trace[NTRK][1024];
static uint32_t at_blk[NTRK][64];
static void song_run(uint32_t sec, uint32_t steps)
{
    int32_t o[2 * CTL];
    uint32_t t, blk, n[NTRK] = {0};
    uint8_t seen[NTRK];
    for (t = 0; t < NTRK; t++) {
        trace[t][0] = 0;
        seen[t] = seq_nstart[t];
    }
    arr_cue(sec);
    transport_req = 1;
    for (blk = 0; n[0] < steps && blk < 1000000u; blk++) {
        mix_block(o, CTL);
        for (t = 0; t < NTRK; t++) {
            if (seen[t] == seq_nstart[t])
                continue;
            seen[t] = seq_nstart[t];
            at_blk[t][n[t] < 63u ? n[t] : 63u] = blk;
            n[t]++;
            sprintf(trace[t] + strlen(trace[t]), "%c%u%s ", seq_pause[t] ? '-' : (char)('1' + pb_cur[t]),
                    trk[t].seq_idx, seq_pause[t] && trk[t].seq_n ? "!" : "");
        }
        arr_poll();
    }
    transport_req = 2;
    mix_block(o, CTL);
    arr_poll();
}
/* as song_run, but once track 1 has started its `at`-th step the main loop applies edit() between blocks */
static void song_run_edit(uint32_t sec, uint32_t steps, uint32_t at, void (*edit)(void))
{
    int32_t o[2 * CTL];
    uint32_t t, blk, n[NTRK] = {0};
    uint8_t seen[NTRK];
    for (t = 0; t < NTRK; t++) {
        trace[t][0] = 0;
        seen[t] = seq_nstart[t];
    }
    arr_cue(sec);
    transport_req = 1;
    for (blk = 0; n[0] < steps && blk < 1000000u; blk++) {
        mix_block(o, CTL);
        for (t = 0; t < NTRK; t++) {
            if (seen[t] == seq_nstart[t])
                continue;
            seen[t] = seq_nstart[t];
            at_blk[t][n[t] < 63u ? n[t] : 63u] = blk;
            n[t]++;
            sprintf(trace[t] + strlen(trace[t]), "%c%u%s ", seq_pause[t] ? '-' : (char)('1' + pb_cur[t]),
                    trk[t].seq_idx, seq_pause[t] && trk[t].seq_n ? "!" : "");
        }
        arr_poll();
        if (edit && n[0] == at) {
            edit();
            edit = 0;
        }
    }
    transport_req = 2;
    mix_block(o, CTL);
    arr_poll();
}
/* the player edits: an entry of the pre-readied section, a section appended then edited, a section deleted */
static void song_edit_ent(void) { arr_ent_set(1, 0, 0, 1); }
static void song_edit_play(void) { arr_ent_set(0, 0, 1, 2); }   /* the playing section's entry 2 of track 1: seq 3 */
static void song_edit_loop(void) { arr_ent_set(0, 0, 0, 1); }   /* one section: track 1's only entry becomes seq 2 */
static void song_edit_add(void) { arr_sec_add(0); arr_ent_set(1, 0, 0, 1); }
static int song_del_ok;
static void song_edit_del(void)
{
    arr_sec_del(0);
    song_del_ok = arr_run.sec < arr.nsec && arr_run.nsec < arr.nsec;
}
static void song_edit_del_next(void) { arr_sec_del(1); }
static int same_blocks(uint32_t t, uint32_t k, uint32_t t0, uint32_t k0) { return at_blk[t][k] == at_blk[t0][k0]; }
static void as_run(uint32_t ms)
{
    uint32_t end = fm1_ms + ms;
    while ((int32_t)(end - fm1_ms) > 0) {
        fm1_ms += 50u;
        autosave_poll();
    }
}
static void power_cycle(void)                              /* the RAM lost, the flash kept, the autosave restored */
{
    uint32_t k;
    memset(trk, 0, sizeof trk);
    memset(&motion, 0, sizeof motion);
    memset(motion_active, 0, sizeof motion_active);
    memset(&as, 0, sizeof as);
    memset(&ui, 0, sizeof ui);
    proj_name[0] = 0;
    song.playing = 0;
    host_tracks_init();
    for (k = 0; k < NTRK; k++)
        trk[k].eng_req = trk[k].engine = (uint8_t)TRK_DEF[k][0];
    pb_ready = 0;
    pb_dirty = 0;
    pb_clear_all();
    (void)autosave_boot(1);
}

/* a music in the mirror: notes, hits and a few chords spread over the 32 sequences, every one of them different */
static void fill_mirror(uint32_t seed, uint32_t per)
{
    uint32_t q, i;
    step_t st[NSTEP];
    pb_need();
    for (q = 0; q < PB_NSEQ; q++) {
        for (i = 0; i < NSTEP; i++)
            step_clear(&st[i]);
        for (i = 0; i < per; i++) {
            step_t *x = &st[(i * 7u + q + seed) % NSTEP];
            x->time = ST_NOTE; x->n = (uint8_t)(1u + (i + q) % 3u);
            step_set_note(x, 0, 30u + (i * 3u + q + seed) % 90u); step_set_note(x, 1, 40u + q); step_set_note(x, 2, 50u + i);
            x->vel = (uint8_t)(60u + (i * 5u) % 60u);
            if (i % 4u == 0u) x->hit = (uint8_t)(1u << (i % 8u));
        }
        pb_pack_pat(pb_pat[q], st);
    }
    for (q = 0; q < PB_NSEQ; q++)
        pb_len[q] = (uint8_t)(8u + (q * 5u + seed) % 57u);
}
/* the mirror's sequences as they are kept: the note bytes of a step without notes are not (pb_canon) */
static uint8_t eq_cur[NTRK];                              /* the playing sequences: pats_equal leaves them out (their steps are the track's) */
static int pats_equal(const uint8_t a[PB_NSEQ][PB_PAT_B], const uint8_t b[PB_NSEQ][PB_PAT_B])
{
    uint32_t q, i;
    uint8_t x[PB_STEP_B], y[PB_STEP_B];
    for (q = 0; q < PB_NSEQ; q++)
        for (i = 0; i < NSTEP && q % PB_N != eq_cur[q / PB_N]; i++) {
            pb_canon(x, a[q] + i * PB_STEP_B);
            pb_canon(y, b[q] + i * PB_STEP_B);
            if (memcmp(x, y, PB_STEP_B)) return 0;
        }
    return 1;
}
static int has_bytes(const uint8_t *h, uint32_t hn, const uint8_t *n, uint32_t nn)
{
    uint32_t i;
    for (i = 0; i + nn <= hn; i++)
        if (!memcmp(h + i, n, nn)) return 1;
    return 0;
}

int main(void)
{
    int bad = 0, ok;
    uint32_t i, t, q;

    {   /* the bytes of a step are a project's: a pattern's 576 bytes are found in the packed project */
        static project_store_t out;
        uint8_t b[PB_PAT_B];
        step_t back[NSTEP];
        reset();
        ok = 1;
        for (i = 0; i < NSTEP; i++) {
            step_t *s = &trk[1].step[i];
            s->n = (uint8_t)(i % 5u); s->time = (uint8_t)(i % 3u); s->flags = (uint8_t)(i & 3u); s->vel = (uint8_t)(i * 2u & 127u);
            step_set_note(s, 0, (i + 30u) & 127u); step_set_note(s, 1, (i + 31u) & 127u); step_set_note(s, 2, (i + 32u) & 127u); step_set_note(s, 3, (i + 33u) & 127u);
            s->hit = (uint8_t)(i * 7u); s->acc = (uint8_t)(s->hit & (i * 3u)); s->probability = (uint8_t)(i % 102u);
        }
        project_capture(&proj_scratch);
        ok &= proj_pack(&out, &proj_scratch);
        pb_pack_pat(b, trk[1].step);
        ok &= has_bytes(out.raw, sizeof out.raw, b, PB_PAT_B);
        ok &= pb_unpack_pat(back, b);                       /* (a nudge of 0 packs as -8: compare the wire, not the bits) */
        {   uint8_t b2[PB_PAT_B];
            pb_pack_pat(b2, back);
            ok &= !memcmp(b, b2, PB_PAT_B);
        }
        bad += check("a sequence's packed bytes are the project's own, and unpack gives the steps back", ok);
        memset(trk[1].step, 0, sizeof trk[1].step);
        for (i = 0; i < NSTEP; i++) step_clear(&trk[1].step[i]);
    }

    {   /* a switch keeps each sequence: steps, LEN, automation */
        reset();
        note(0, 0, 40); trk[0].p[P_SLEN] = 12; (void)motion_set_event(&trk[0], 3, P_ATK, 10);
        ok = pb_select(0, 3) == 0 && pb_cur[0] == 3 && !has(0, 0, 40) && trk[0].p[P_SLEN] == TP[P_SLEN].def &&
             motion_count(&trk[0]) == 0;
        note(0, 5, 50); trk[0].p[P_SLEN] = 32; (void)motion_set_event(&trk[0], 9, P_ATK, 20);
        (void)motion_set_event(&trk[0], 10, P_ATK, 21);
        note(1, 0, 61);                                     /* another track: untouched by track 1's switches */
        ok &= pb_select(0, 0) == 0 && has(0, 0, 40) && !has(0, 5, 50) && trk[0].p[P_SLEN] == 12 && motion_count(&trk[0]) == 1 &&
              has(1, 0, 61) && pb_cur[1] == 0;
        ok &= pb_select(0, 3) == 0 && has(0, 5, 50) && trk[0].p[P_SLEN] == 32 && motion_count(&trk[0]) == 2;
        ok &= pb_filled(0, 0) && pb_filled(0, 3) && !pb_filled(0, 1) && pb_select(0, 8) == 1 && pb_select(4, 0) == 1;
        bad += check("a switch keeps each sequence's steps, LEN and automation; the other tracks stay", ok);
    }

    {   /* UNDO after a switch: the copy is the old sequence's, so the switch drops it */
        reset();
        note(0, 0, 40);
        step_undo_take(&trk[0], 0);                         /* (an edit of sequence 1: UNDO has its copy) */
        note(0, 1, 41);
        ok = undo.trk == 1u && pb_select(0, 2) == 0;
        note(0, 4, 70);
        undo_swap();
        ok &= !undo.trk && has(0, 4, 70) && !has(0, 0, 40) && !strcmp(ui.msg, "NOTHING TO UNDO");
        ok &= pb_select(0, 0) == 0 && has(0, 0, 40) && has(0, 1, 41);
        bad += check("a switch drops the track's UNDO copy: SAVE held changes no sequence", ok);
    }

    {   /* PB_MO_MAX (56) automation records of a sequence that is not playing */
        reset();
        for (i = 0; i < PB_MO_MAX; i++) (void)motion_set_event(&trk[2], i, P_ATK, 5);
        ok = motion_count(&trk[2]) == PB_MO_MAX && pb_select(2, 1) == 0 && pb_select(2, 0) == 0 && motion_count(&trk[2]) == PB_MO_MAX;
        reset();
        for (i = 0; i < PB_MO_MAX; i++) (void)motion_set_event(&trk[2], i, P_ATK, 5);
        for (i = 0; i < 20u; i++) (void)motion_set_event(&trk[2], i, P_DEC, 5);   /* 76 records: more than it can keep */
        ok &= motion_count(&trk[2]) == PB_MO_MAX + 20u && pb_select(2, 1) == 2 && pb_cur[2] == 0 && motion_count(&trk[2]) == PB_MO_MAX + 20u;
        bad += check("56 automation records are kept; more refuses the switch and changes nothing", ok);
    }

    {   /* a project slot keeps its sequences; another slot has its own */
        reset();
        note(0, 0, 40); note(1, 2, 41);
        (void)pb_select(0, 2); note(0, 1, 42); trk[0].p[P_SLEN] = 8; (void)motion_set_event(&trk[0], 4, P_ATK, 9);
        (void)pb_select(0, 7); note(0, 7, 47);
        (void)pb_select(1, 5); note(1, 3, 51);
        ok = project_save_as(0, "BANKS") == 0;
        memset(trk, 0, sizeof trk); memset(&motion, 0, sizeof motion); memset(motion_active, 0, sizeof motion_active);
        host_tracks_init(); pb_ready = 0; pb_clear_all();       /* (the RAM only: the flash keeps project A) */
        note(0, 0, 99);
        ok &= project_save_as(1, "OTHER") == 0;
        for (t = 0; t < NTRK; t++) { memset(trk[t].step, 0, sizeof trk[t].step); for (i = 0; i < NSTEP; i++) step_clear(&trk[t].step[i]); }
        project_load(0);
        ok &= pb_cur[0] == 7 && pb_cur[1] == 5 && has(0, 7, 47) && has(1, 3, 51) && !has(0, 0, 99);
        ok &= pb_select(0, 0) == 0 && has(0, 0, 40) && pb_select(0, 2) == 0 && has(0, 1, 42) && trk[0].p[P_SLEN] == 8 &&
              motion_count(&trk[0]) == 1 && pb_select(1, 0) == 0 && has(1, 2, 41);
        project_load(1);
        ok &= pb_cur[0] == 0 && has(0, 0, 99) && pb_select(0, 2) == 0 && !has(0, 1, 42);
        bad += check("project SAVE and LOAD keep each track's sequences, the one that plays, LEN, automation; slots apart", ok);
    }

    {   /* automation values past a byte (TIME 1200, TSPEED 400): a switch and a store keep them exact */
        int32_t at;
        reset();
        note(0, 0, 40);
        ok = motion_set_event(&trk[0], 3, MFX_TIME, 1200) == 0 &&
             motion_set_event(&trk[0], 4, MFX_TSPEED, 400) == 0 && motion_count(&trk[0]) == 2;
        ok &= pb_select(0, 1) == 0 && pb_select(0, 0) == 0;          /* away and back: the bank's RAM mirror */
        at = motion_find(&trk[0], 3, MFX_TIME);
        ok &= at >= 0 && motion.event[at].value == 1200;
        at = motion_find(&trk[0], 4, MFX_TSPEED);
        ok &= at >= 0 && motion.event[at].value == 400;
        ok &= pb_select(0, 1) == 0;                                  /* into a stored sequence (not playing) */
        ok &= project_save_as(0, "WIDE") == 0;
        memset(trk, 0, sizeof trk); memset(&motion, 0, sizeof motion); memset(motion_active, 0, sizeof motion_active);
        host_tracks_init(); pb_ready = 0; pb_clear_all();
        project_load(0);
        ok &= pb_select(0, 0) == 0;                                  /* the store's record */
        at = motion_find(&trk[0], 3, MFX_TIME);
        ok &= at >= 0 && motion.event[at].value == 1200;
        at = motion_find(&trk[0], 4, MFX_TSPEED);
        ok &= at >= 0 && motion.event[at].value == 400;
        bad += check("TIME 1200 and TSPEED 400 survive a switch and a project SAVE / LOAD exactly", ok);
    }

    {   /* the live music: the autosave brings the sequences back after a power cycle */
        reset();
        note(0, 0, 40); (void)pb_select(0, 4); note(0, 2, 44); (void)motion_set_event(&trk[0], 6, P_ATK, 12);
        trk[0].p[P_SLEN] = 24;
        (void)pb_select(3, 1); note(3, 1, 71);
        as_run(120000u);
        ok = as.writes >= 1u;
        power_cycle();
        ok &= pb_cur[0] == 4 && pb_cur[3] == 1 && has(0, 2, 44) && has(3, 1, 71) && trk[0].p[P_SLEN] == 24 && motion_count(&trk[0]) == 1;
        ok &= pb_select(0, 0) == 0 && has(0, 0, 40) && pb_select(3, 0) == 0;
        bad += check("the autosave restores each track's sequences after a power cycle (the live store)", ok);
        /* a change of only a sequence that is not playing is written too */
        note(0, 9, 90); (void)pb_select(0, 6); note(0, 11, 92);
        as_run(120000u);
        power_cycle();
        ok = pb_cur[0] == 6 && has(0, 11, 92) && pb_select(0, 0) == 0 && has(0, 9, 90);
        bad += check("a sequence edited then left (not playing now) is in the live store too", ok);
    }

    {   /* a power cut between the live bank and the autosave record (the bank is written first): the record is the
         * sequence that played before the switch, the bank's own copy of each sequence wins */
        reset();
        note(0, 0, 40); (void)motion_set_event(&trk[0], 3, P_ATK, 11);
        ok = pb_select(0, 1) == 0;
        note(0, 0, 50); (void)motion_set_event(&trk[0], 5, P_REV, 22);
        ok &= autosave_force() == 0;                          /* saved: sequence 2 plays, sequence 1 in the bank */
        ok &= pb_select(0, 0) == 0 && pb_flush_live() == 0;   /* the switch's bank written, then the power cut */
        power_cycle();
        ok &= pb_cur[0] == 0 && has(0, 0, 40) && motion_count(&trk[0]) == 1 && (motion.event[0].place & 63u) == 3u;
        ok &= pb_select(0, 1) == 0 && has(0, 0, 50) && motion_count(&trk[0]) == 1 && (motion.event[0].place & 63u) == 5u;
        bad += check("a power cut after the bank, before the record: each sequence keeps its own steps and automation", ok);
    }

    {   /* a project SAVE flushes the live store too, with no autosave_poll in between: a power cycle has the switch */
        reset();
        note(0, 0, 40);
        ok = project_save_as(0, "BASE") == 0;
        ok &= pb_select(0, 3) == 0; note(0, 2, 43);
        ok &= project_save_as(0, "SWITCHED") == 0;          /* (the only write before the power cycle) */
        power_cycle();                                        /* autosave_boot: OBJ_AUTOSAVE + the live bank */
        ok &= pb_cur[0] == 3 && has(0, 2, 43);
        ok &= pb_select(0, 0) == 0 && has(0, 0, 40);           /* the sequence it switched away from is in the store */
        bad += check("a project SAVE also flushes the live bank (the autosave restores the switch)", ok);
    }

    {   /* a damaged or missing store: the loaded music stays, every other sequence empty */
        reset();
        note(0, 0, 40); (void)pb_select(0, 2); note(0, 1, 42);
        ok = project_save_as(0, "X") == 0;
        for (q = 0; q < 2u; q++) {                            /* both copies of the meta object lost */
            uint32_t base = OBJ_PB_BASE + PB_META_O * 2u * ST_SECTOR + q * ST_SECTOR;
            memset(nor + base, 0, ST_SECTOR);
        }
        project_load(0);
        ok &= has(0, 1, 42) && pb_cur[0] == 0 && !pb_filled(0, 2) && !pb_filled(0, 5) && pb_select(0, 1) == 0 && !has(0, 1, 42);
        bad += check("a lost store: the loaded music plays as sequence 1, the others empty", ok);
    }

    {   /* too much automation across the sequences: SAVE refused, flash as it was */
        reset();
        note(0, 0, 40);
        for (t = 0; t < NTRK; t++)
            for (q = 1; q < PB_N; q++) {
                pb_mo[t * PB_N + q].count = PB_MO_MAX;
                pb_mo[t * PB_N + q].on = 1;
                for (i = 0; i < PB_MO_MAX; i++) { pb_mo[t * PB_N + q].ev[i].step = (uint8_t)i; pb_mo[t * PB_N + q].ev[i].param = P_ATK; }
            }
        ok = !pb_meta_ok() && project_save_as(0, "FULL") != 0 && !strcmp(ui.msg, "AUTOMATION FULL") && !project_used(0);
        bad += check("more automation than the store holds: SAVE says AUTOMATION FULL and writes nothing", ok);
    }

    {   /* a failing flash: SAVE ERROR, the old slot kept */
        reset();
        note(0, 0, 40);
        ok = project_save_as(0, "OLD") == 0;
        note(0, 1, 41);
        fail_after = 1;
        ok &= project_save_as(0, "NEW") != 0 && !strcmp(ui.msg, "SAVE ERROR");
        fail_after = -1;
        project_load(0);
        ok &= has(0, 0, 40) && !has(0, 1, 41);
        bad += check("a flash failing in the middle of SAVE: SAVE ERROR, the project as it was", ok);
    }

    {   /* the bank is written before the record: a failure on the record must not mix the two generations */
        reset();
        note(0, 0, 40);
        trk[0].p[P_ATK] = 10;
        ok = project_save_as(0, "OLD") == 0;
        note(0, 0, 41);
        trk[0].p[P_ATK] = 20;
        erase_err_at = 0x97000u;                        /* (the record's first sector: every bank object is in) */
        ok &= project_save_as(0, "NEW") != 0 && !strcmp(ui.msg, "SAVE ERROR");
        erase_err_at = ~0u;
        project_load(0);
        ok &= has(0, 0, 40) && !has(0, 0, 41) && trk[0].p[P_ATK] == 10;
        bad += check("a record write failing after the bank committed: the old project loads, not a mix", ok);
    }

    {   /* a second failed save must reuse its own uncommitted copies, not the committed generation's */
        reset();
        note(0, 0, 40);
        ok = project_save_as(0, "OLD") == 0;
        note(0, 0, 41);
        erase_err_at = 0x97000u;
        ok &= project_save_as(0, "NEW") != 0 && project_save_as(0, "NEW") != 0;
        erase_err_at = ~0u;
        project_load(0);
        ok &= has(0, 0, 40) && !has(0, 0, 41);
        bad += check("a save failing twice: the committed bank still loads whole", ok);
    }

    {   /* the sparse format: sizes */
        const uint8_t *v;
        uint32_t len, t2, i2;
        reset();
        for (t2 = 0; t2 < NTRK; t2++)                                                    /* (the playing sequences are the tracks' steps: empty ones) */
            for (i2 = 0; i2 < NSTEP; i2++)
                step_clear(&trk[t2].step[i2]);
        ok = pb_store_save(0, PB_ALLOBJ, ST_GEN_NONE) == 0;
        for (t2 = 0; t2 < NTRK; t2++) {
            v = view(OBJ_PB0 + t2, &len);
            ok &= v && len == PB_HDR + PB_N * (1u + PB_BM) && v[0] == 'P' && v[1] == 'B' && v[2] == PB_FMT && v[3] == t2;
        }
        v = view(OBJ_PB0 + PB_META_O, &len);
        ok &= v && len < 700u && v[3] == PB_META_O && !view(OBJ_PB0 + 5u, &len);
        fill_mirror(1, 12);                                                              /* 12 steps in every sequence */
        ok &= pb_store_save(1, PB_ALLOBJ, ST_GEN_NONE) == 0;
        v = view(OBJ_PB0 + PB_NOBJ + 2u, &len);
        ok &= v && len > 8u * 40u && len < 8u * (1u + PB_BM + 12u * 7u) + 8u;   /* (12 steps of up to 7 bytes) */
        bad += check("sparse sequence banks: an empty store is 80 bytes a track, 12 steps a sequence about 0.6 KB", ok);
    }
    {   /* round trip: a store's sequences, LENs and automation; a step that was emptied is as empty as a new one */
        static uint8_t keep[PB_NSEQ][PB_PAT_B];
        uint32_t q2;
        reset();
        fill_mirror(3, 20);
        pb_cur[1] = 3; pb_cur[2] = 6;
        eq_cur[0] = 0; eq_cur[1] = 3; eq_cur[2] = 6; eq_cur[3] = 0;
        pb_mo[10].count = 2; pb_mo[10].on = 1; pb_mo[10].ev[0].step = 3; pb_mo[10].ev[1].step = 9;
        pb_pat[5][0] = 77; pb_pat[5][4] = 0;                          /* (a step of no notes with a stale note byte) */
        memcpy(keep, pb_pat, sizeof keep);
        ok = pb_store_save(2, PB_ALLOBJ, ST_GEN_NONE) == 0;
        memset(pb_pat, 0, sizeof pb_pat);
        pb_clear_all();
        ok &= pb_store_load(2, ST_GEN_NONE) == 1 && pats_equal((const uint8_t (*)[PB_PAT_B])pb_pat, (const uint8_t (*)[PB_PAT_B])keep);
        ok &= pb_cur[1] == 3 && pb_cur[2] == 6 && pb_mo[10].count == 2 && pb_mo[10].ev[1].step == 9;
        for (q2 = 0; q2 < PB_NSEQ; q2++)
            ok &= q2 % PB_N == eq_cur[q2 / PB_N] || pb_len[q2] == (uint8_t)(8u + (q2 * 5u + 3u) % 57u);
        bad += check("sparse sequence banks: the sequences, LENs and automation come back", ok);
    }
    {   /* more than a track's object holds: refused (4), nothing of the track written */
        uint32_t q2, i2, rc;
        reset();
        fill_mirror(2, 10);
        for (q2 = 0; q2 < PB_N; q2++)
            for (i2 = 0; i2 < NSTEP; i2++) {
                uint8_t *b = pb_pat[q2] + i2 * PB_STEP_B;
                memset(b, 0x55, PB_STEP_B); b[4] = 4;                  /* (every byte of every step set: 10 bytes a step) */
            }
        rc = (uint32_t)pb_store_save(0, PB_ALLOBJ, ST_GEN_NONE);
        ok = rc == 4u && !view(OBJ_PB0, &q2);
        fill_mirror(2, 10);
        ok &= pb_store_save(0, PB_ALLOBJ, ST_GEN_NONE) == 0;
        bad += check("sparse sequence banks: a track whose lists do not fit its object is refused, nothing written", ok);
    }

    {   /* the song: its own object per store, at 0xD2000 + 8 KB a store; sections, lists and pauses come back */
        static const uint8_t two[4] = {0x92, 0x0F, 0, 0};                  /* sequence 3, a pause of 2, a pause of 32 */
        uint32_t s2, len;
        const uint8_t *v;
        reset();
        ok = 1;
        for (s2 = 0; s2 < PB_NSTORE; s2++)
            ok &= st_sector(OBJ_SONG0 + s2, 0) == 0xD2000u + s2 * 0x2000u && st_sector(OBJ_SONG0 + s2, 1) == 0xD3000u + s2 * 0x2000u;
        pb_need();
        memset(&arr, 0, sizeof arr);
        arr.nsec = 3;
        arr.sec[0][0].n = 3; memcpy(arr.sec[0][0].e, two, 4);
        arr.sec[2][3].n = 16; memset(arr.sec[2][3].e, 0x77, 8);              /* (16 times sequence 8) */
        ok &= pb_store_save(2, PB_ALLOBJ, ST_GEN_NONE) == 0;
        v = view(OBJ_SONG0 + 2u, &len);
        ok &= v && len == 4u + 3u * NTRK * 9u && v[0] == 'S' && v[1] == 'G' && v[2] == 1u && v[3] == 3u;
        memset(&arr, 0, sizeof arr);
        ok &= pb_store_load(2, ST_GEN_NONE) == 1 && arr.nsec == 3 && arr.sec[0][0].n == 3 && !memcmp(arr.sec[0][0].e, two, 4) &&
              arr.sec[2][3].n == 16 && arr.sec[2][3].e[7] == 0x77 && arr.sec[1][0].n == 0 && arr.sec[3][0].n == 0;
        bad += check("song: a store's sections, lists and pauses come back from 0xD2000 + 8 KB a store", ok);
    }
    {   /* no song object (a store of an older build) or a damaged one: the default song, each track its sequence */
        static const struct { uint32_t at; uint8_t v; } dmg[] = {
            {0, 'X'}, {2, 2}, {3, 0}, {3, 17}, {3, 2}, {4 + 9, 17}, {4 + 9 + 2, 0x10}};   /* magic, version, 0 / 17 / a wrong count of sections, a list of 17, a nibble past the list */
        uint32_t i2, t2, len;
        uint8_t w[4 + NTRK * 9];
        ok = 1;
        for (i2 = 0; i2 <= sizeof dmg / sizeof dmg[0]; i2++) {
            reset();
            pb_need();
            pb_cur[1] = 3; pb_cur[2] = 6;
            arr.nsec = 1;
            arr.sec[0][1].n = 1; arr.sec[0][1].e[0] = 0x0A;
            ok &= pb_store_save(1, PB_ALLOBJ, ST_GEN_NONE) == 0;
            if (i2 == sizeof dmg / sizeof dmg[0])
                ok &= st_save(OBJ_SONG0 + 1u, w, 0) == 0;                     /* (an older store: none) */
            else {
                ok &= view(OBJ_SONG0 + 1u, &len) && len == sizeof w;
                memcpy(w, view_buf, sizeof w);
                w[dmg[i2].at] = dmg[i2].v;
                ok &= st_save(OBJ_SONG0 + 1u, w, sizeof w) == 0;
            }
            memset(&arr, 0x5A, sizeof arr);
            ok &= pb_store_load(1, ST_GEN_NONE) == 1 && arr.nsec == 1;
            for (t2 = 0; t2 < NTRK; t2++)
                ok &= arr.sec[0][t2].n == 1 && arr.sec[0][t2].e[0] == (t2 == 1 ? 3u : t2 == 2 ? 6u : 0u) && arr.sec[1][t2].n == 0;
        }
        reset();
        pb_reset_to_live();
        ok &= arr.nsec == 1 && arr.sec[0][3].n == 1 && arr.sec[0][3].e[0] == 0 && (pb_dirty >> PB_SONG_O & 1u);
        bad += check("song: none or damaged in a store, and new music: one section, each track its sequence", ok);
    }

    {   /* one section: each track plays its list left to right and loops it on its own, never restarted */
        reset();
        mkseq(0, 0, 2); mkseq(0, 1, 3);
        mkseq(1, 0, 4);
        song_list(0, 0, "12");
        song_list(0, 1, "1");
        song_run(0, 12);
        ok = !strcmp(trace[0], "10 11 20 21 22 10 11 20 21 22 10 11 ") &&
             !strcmp(trace[1], "10 11 12 13 10 11 12 13 10 11 12 13 ");
        if (!ok) printf("  T1 %s\n  T2 %s\n", trace[0], trace[1]);
        bad += check("song, one section: a list plays its sequences in turn and loops, the tracks apart", ok);
    }
    {   /* a pause: that many silent steps, then the list goes on */
        reset();
        mkseq(0, 0, 2);
        song_list(0, 0, "1c");
        song_run(0, 8);
        ok = !strcmp(trace[0], "10 11 -0 -1 -2 10 11 -0 ");
        if (!ok) printf("  T1 %s\n", trace[0]);
        bad += check("song: a pause plays its steps silent, then the list goes on", ok);
    }
    {   /* sections: the longest list is the section; the others loop and are cut; all start the next one on step 1 */
        uint32_t k;
        reset();
        mkseq(0, 1, 3); mkseq(0, 0, 4);
        mkseq(1, 1, 3); mkseq(1, 2, 2); mkseq(1, 0, 2);
        mkseq(3, 0, 8);
        song_list(0, 0, "1"); song_list(0, 1, "23"); song_list(0, 2, ""); song_list(0, 3, "b");
        song_list(1, 0, "2"); song_list(1, 1, "1"); song_list(1, 2, ""); song_list(1, 3, "1");
        song_run(0, 18);
        ok = !strcmp(trace[0], "10 11 12 13 10 20 21 22 20 21 22 20 21 10 11 12 13 10 ") &&
             !strcmp(trace[1], "20 21 22 30 31 10 11 10 11 10 11 10 11 20 21 22 30 31 ") &&
             !strcmp(trace[2], "-0 -1 -2 -3 -4 -0 -1 -2 -3 -4 -5 -6 -7 -0 -1 -2 -3 -4 ") &&
             !strcmp(trace[3], "-0 -1 -0 -1 -0 10 11 12 13 14 15 16 17 -0 -1 -0 -1 -0 ");
        for (k = 0; k < 18u; k++)
            ok &= same_blocks(1, k, 0, k) && same_blocks(2, k, 0, k) && same_blocks(3, k, 0, k);
        if (!ok) printf("  T1 %s\n  T2 %s\n  T3 %s\n  T4 %s\n", trace[0], trace[1], trace[2], trace[3]);
        bad += check("song, sections: the longest list sets the length, the others loop and are cut, all restart", ok);
        song_run(1, 8);
        ok = !strcmp(trace[0], "20 21 22 20 21 22 20 21 ") && !strcmp(trace[3], "10 11 12 13 14 15 16 17 ");
        if (!ok) printf("  T1 %s\n  T4 %s\n", trace[0], trace[3]);
        bad += check("song: PLAY from section 2 starts there", ok);
    }
    {   /* a longer DIV is cut in the middle of its step; every list empty: 16 silent steps */
        reset();
        mkseq(0, 0, 8);
        mkseq(1, 0, 3);
        trk[1].p[P_SDIV] = 1;                                                   /* 1/8 */
        song_list(0, 0, "1"); song_list(0, 1, "1"); song_list(0, 2, ""); song_list(0, 3, "");
        song_list(1, 0, ""); song_list(1, 1, ""); song_list(1, 2, ""); song_list(1, 3, "");
        song_run(0, 32);
        ok = !strcmp(trace[0], "10 11 12 13 14 15 16 17 -0 -1 -2 -3 -4 -5 -6 -7 -8 -9 -10 -11 -12 -13 -14 -15 "
                               "10 11 12 13 14 15 16 17 ") &&
             !strcmp(trace[1], "10 11 12 10 -0 -1 -2 -3 -4 -5 -6 -7 10 11 12 10 ") &&
             same_blocks(1, 3, 0, 6) && same_blocks(1, 4, 0, 8) && same_blocks(1, 12, 0, 24);
        if (!ok) printf("  T1 %s\n  T2 %s\n", trace[0], trace[1]);
        bad += check("song: a 1/8 track cut in its step starts the next section on time; all empty: 16 steps", ok);
    }

    {   /* an edit of the next section while it is already readied: the section plays the edited sequence */
        reset();
        mkseq(0, 1, 4); mkseq(0, 0, 4);                 /* sequence 2 (index 1) then sequence 1 (index 0) selected last */
        song_list(0, 0, "1"); song_list(0, 1, ""); song_list(0, 2, ""); song_list(0, 3, "");
        song_list(1, 0, "1"); song_list(1, 1, ""); song_list(1, 2, ""); song_list(1, 3, "");
        song_run_edit(0, 12, 2, song_edit_ent);         /* (after 2 steps: section 1 already readied) */
        ok = !strcmp(trace[0], "10 11 12 13 20 21 22 23 10 11 12 13 ");
        if (!ok) printf("  T1 %s\n", trace[0]);
        bad += check("song, edit: an edit of the pre-readied section lands when it plays", ok);
    }
    {   /* an edit of the section that plays: it keeps its course to its loop, the next pass plays the edit */
        reset();
        mkseq(0, 0, 2); mkseq(0, 1, 3); mkseq(0, 2, 1);  /* seq 1: 2 steps, seq 2: 3 steps, seq 3: 1 step */
        song_list(0, 0, "12"); song_list(0, 1, ""); song_list(0, 2, ""); song_list(0, 3, "");
        song_list(1, 0, "1"); song_list(1, 1, ""); song_list(1, 2, ""); song_list(1, 3, "");
        song_run_edit(0, 12, 1, song_edit_play);        /* (during seq 1 of section 1: entry 2 becomes seq 3) */
        ok = !strcmp(trace[0], "10 11 20 21 22 10 11 10 11 30 10 11 ");
        if (!ok) printf("  T1 %s\n", trace[0]);
        bad += check("song, edit: an edit of the playing section lands at its next loop, not mid-section", ok);
    }
    {   /* a one-section song never flips: its edits still land at each loop of the track's list */
        reset();
        mkseq(0, 0, 2); mkseq(0, 1, 3);                 /* seq 1: 2 steps, seq 2: 3 steps */
        song_list(0, 0, "1"); song_list(0, 1, ""); song_list(0, 2, ""); song_list(0, 3, "");
        song_run_edit(0, 12, 1, song_edit_loop);        /* (after track 1's first step: its one entry becomes seq 2) */
        ok = !strcmp(trace[0], "10 11 20 21 22 20 21 22 20 21 22 20 ");
        if (!ok) printf("  T1 %s\n", trace[0]);
        bad += check("song, one section: an edit lands at the track's next loop", ok);
    }
    {   /* SAVE > CLEAR > ALL PATS: every stored sequence of every track empties; the one playing stays with its track */
        reset();
        mkseq(0, 0, 2); mkseq(0, 1, 3);                 /* track 1 plays seq 2; seq 1 stored */
        mkseq(1, 4, 2); mkseq(1, 5, 1);                 /* seq 5 plays, seq 5 of track 2 stored below */
        mkseq(2, 7, 1); mkseq(2, 0, 1);                 /* seq 1 plays, seq 8 stored */
        pb_clear_stored_seq(1);                         /* a track's ALL: only that track's stored sequences */
        ok = has(0, 0, 61) && pb_filled(0, 0) && !pb_filled(1, 4) && pb_filled(2, 7);
        bad += check("clear one track: its stored sequences empty, the other tracks keep theirs", ok);
        {
            uint32_t t;
            for (t = 0; t < NTRK; t++)                  /* ALL PATS / ALL TRACKS: every track */
                pb_clear_stored_seq(t);
        }
        ok = has(0, 0, 61) && !pb_filled(0, 0) && !pb_filled(1, 4) && !pb_filled(2, 7);
        bad += check("clear all: every stored sequence of every track empties, the playing one stays", ok);
    }
    {   /* a section appended mid-run joins at the natural end of the pass, not the add */
        reset();
        mkseq(0, 1, 2); mkseq(0, 0, 4);                 /* the 2-step sequence 2 then the 4-step sequence 1 selected last */
        song_list(0, 0, "1"); song_list(0, 1, ""); song_list(0, 2, ""); song_list(0, 3, "");
        song_run_edit(0, 10, 1, song_edit_add);         /* (one section, 4 steps; after 1 step) */
        ok = !strcmp(trace[0], "10 11 12 13 20 21 10 11 12 13 ");
        if (!ok) printf("  T1 %s\n", trace[0]);
        bad += check("song, edit: a section appended mid-run joins at the pass's natural end", ok);
    }
    {   /* deleting an earlier section shifts the player: the running one keeps its own content to its end */
        reset();
        mkseq(0, 2, 2); mkseq(0, 1, 3); mkseq(0, 0, 2); /* 2, 3, 2 steps: the 2-step sequence 1 selected last */
        song_list(0, 0, "1"); song_list(0, 1, ""); song_list(0, 2, ""); song_list(0, 3, "");
        song_list(1, 0, "2"); song_list(2, 0, "3");     /* (PLAY from section 2 = index 1) */
        song_del_ok = 0;
        song_run_edit(1, 10, 2, song_edit_del);         /* (after 2 steps: delete section 1) */
        ok = song_del_ok && !strcmp(trace[0], "20 21 22 30 31 20 21 22 30 31 ");
        if (!ok) printf("  T1 %s\n", trace[0]);
        bad += check("song, edit: deleting an earlier section keeps the running one on its own end", ok);
    }
    {   /* the wrapped next section: deleting an earlier one while the last plays keeps both indices in range */
        reset();
        mkseq(0, 2, 2); mkseq(0, 1, 3); mkseq(0, 0, 2);
        song_list(0, 0, "1"); song_list(0, 1, ""); song_list(0, 2, ""); song_list(0, 3, "");
        song_list(1, 0, "2"); song_list(2, 0, "3");
        song_del_ok = 0;
        song_run_edit(2, 9, 1, song_edit_del);          /* (the last section plays; delete section 1 after 1 step) */
        ok = song_del_ok && !strcmp(trace[0], "30 31 20 21 22 30 31 20 21 ");
        if (!ok) printf("  T1 %s\n", trace[0]);
        bad += check("song, edit: deleting before the last (playing) section wraps the next one in range", ok);
    }
    {   /* an edit on the priming step: the next section, already entered, plays the edited entry */
        reset();
        mkseq(0, 1, 4); mkseq(0, 0, 4);
        song_list(0, 0, "1"); song_list(0, 1, ""); song_list(0, 2, ""); song_list(0, 3, "");
        song_list(1, 0, "1"); song_list(1, 1, ""); song_list(1, 2, ""); song_list(1, 3, "");
        song_run_edit(0, 8, 4, song_edit_ent);          /* (after the final step's arr_poll primed section 2) */
        ok = !strcmp(trace[0], "10 11 12 13 20 21 22 23 ");
        if (!ok) printf("  T1 %s\n", trace[0]);
        bad += check("song, edit: an edit on the priming step lands in the next section", ok);
    }
    {   /* deleting the next section on the current one's last step: one section left, its list from the top */
        reset();
        mkseq(0, 1, 1); mkseq(0, 0, 1);
        song_list(0, 0, "12"); song_list(0, 1, ""); song_list(0, 2, ""); song_list(0, 3, "");
        song_list(1, 0, "1");
        song_run_edit(0, 8, 2, song_edit_del_next);     /* (the playing section is 2 steps; edit on its last) */
        ok = !strcmp(trace[0], "10 20 10 20 10 20 10 20 ");
        if (!ok) printf("  T1 %s\n", trace[0]);
        bad += check("song, edit: deleting the next section on the last step keeps the remaining one playing", ok);
    }
    {   /* appending on the clock's final step: the pass ends there, the appended section starts at step 5 */
        reset();
        mkseq(0, 1, 4); mkseq(0, 0, 4);
        song_list(0, 0, "1"); song_list(0, 1, ""); song_list(0, 2, ""); song_list(0, 3, "");
        song_run_edit(0, 8, 4, song_edit_add);          /* (one section latched: the append lands on its final step) */
        ok = !strcmp(trace[0], "10 11 12 13 20 21 22 23 ");
        if (!ok) printf("  T1 %s\n", trace[0]);
        bad += check("song, edit: appending on the clock's final step starts it without an extra pass", ok);
    }

    {   /* the SONG page API (arrange.c): a default song, an edit, the cursor inside the song */
        reset();
        ok = arr_default_p();
        arr_ent_set(0, 0, 0, 5);
        ok &= !arr_default_p();
        bad += check("song page: a fresh song is the default one, an edit makes it not", ok);
    }
    {   /* append at i == n marks the song, keeps the wire valid */
        uint8_t w[ARR_WIRE_MAX];
        uint32_t len, g;
        reset();
        g = pb_gen;
        arr_ent_set(0, 1, 1, 3);
        len = arr_put(w);
        ok = arr_list_n(0, 1) == 2u && arr_entry(&arr.sec[0][1], 1) == 3u &&
             (pb_dirty >> PB_SONG_O & 1u) && pb_gen > g && arr_wire_ok(w, len);
        bad += check("song page: append at i == n adds the entry, marks the song, the wire stays valid", ok);
    }
    {   /* replace at i < n sets the entry, n stays */
        reset();
        arr_ent_set(0, 0, 0, 5);
        ok = arr_list_n(0, 0) == 1u && arr_entry(&arr.sec[0][0], 0) == 5u;
        bad += check("song page: replace at i < n sets the entry, n stays", ok);
    }
    {   /* a list fills to ARR_ENT; one more append is refused */
        uint8_t w[ARR_WIRE_MAX];
        reset();
        for (i = 1; i < ARR_ENT; i++)
            arr_ent_set(0, 0, i, 3);
        arr_ent_set(0, 0, ARR_ENT, 3);
        ok = arr_list_n(0, 0) == ARR_ENT && arr_wire_ok(w, arr_put(w));
        bad += check("song page: appending stops at ARR_ENT entries, the wire stays valid", ok);
    }
    {   /* delete shifts the entries down, the nibbles past n clear */
        uint8_t w[ARR_WIRE_MAX];
        uint32_t k2;
        reset();
        arr_ent_set(0, 0, 1, 1);
        arr_ent_set(0, 0, 2, 2);
        arr_ent_set(0, 0, 3, 3);
        arr_ent_del(0, 0, 1);
        ok = arr_list_n(0, 0) == 3u && arr_entry(&arr.sec[0][0], 0) == 0u &&
             arr_entry(&arr.sec[0][0], 1) == 2u && arr_entry(&arr.sec[0][0], 2) == 3u;
        for (k2 = 3; k2 < ARR_ENT; k2++)
            ok &= arr_entry(&arr.sec[0][0], k2) == 0u;
        ok &= arr_wire_ok(w, arr_put(w));
        bad += check("song page: delete removes and shifts down, the nibbles past n are 0", ok);
    }
    {   /* a pause entry lasts its steps */
        reset();
        song_list(0, 0, "abcdefgh");                    /* entry 8..15: 1 2 3 4 5 8 16 32 steps */
        ok = arr_ent_len(0, 0, 0) == 1u && arr_ent_len(0, 0, 7) == 32u && arr_ent_len(0, 0, 8) == 0u;
        bad += check("song page: a pause entry lasts its steps (entry 8: 1, entry 15: 32)", ok);
    }
    {   /* the section's clock is its longest list in time (steps x DIV), ARR_SILENT when every list is empty */
        reset();
        song_list(0, 0, "23");
        song_list(0, 1, "23");
        song_list(0, 2, "");
        song_list(0, 3, "");
        pb_len[1] = 20; pb_len[2] = 20;                 /* (track 0: 40 steps) */
        pb_len[PB_N + 1] = 33; pb_len[PB_N + 2] = 33;   /* (track 1: 66 steps) */
        ok = arr_sec_steps(0) == 66u;                   /* (same DIV: the longest list) */
        trk[0].p[P_SDIV] = 2; trk[1].p[P_SDIV] = 6;     /* (track 1's DIV slower: its list takes longer) */
        ok &= arr_sec_steps(0) == 66u;
        pb_len[PB_N + 1] = 5; pb_len[PB_N + 2] = 5;     /* (track 1: 10 steps, still the clock in time) */
        ok &= arr_sec_steps(0) == 10u && arr_sec_time(0) == (uint64_t)10u * div_samples(6);
        song_list(0, 0, ""); song_list(0, 1, "");
        ok &= arr_sec_steps(0) == ARR_SILENT && arr_sec_time(0) == 0u;
        bad += check("song page: the section's clock is its longest list in time (steps x DIV), ARR_SILENT when empty", ok);
    }
    {   /* add copies lists, del removes them; both stop at the ends */
        reset();
        arr_ent_set(0, 0, 1, 7);
        arr_sec_add(0);
        ok = arr.nsec == 2u && arr_list_n(1, 0) == 2u && arr_entry(&arr.sec[1][0], 1) == 7u;
        while (arr.nsec < ARR_SEC)
            arr_sec_add(0);
        arr_sec_add(0);
        ok &= arr.nsec == ARR_SEC;
        arr_sec_del(0);
        ok &= arr.nsec == ARR_SEC - 1u && arr_list_n(0, 0) == 2u && arr_entry(&arr.sec[0][0], 1) == 7u;
        while (arr.nsec > 1u)
            arr_sec_del(0);
        arr_sec_del(0);
        ok &= arr.nsec == 1u;
        bad += check("song page: add copies a section (up to 16), del removes one (down to 1)", ok);
    }
    {   /* the cursor stays inside the song and the selected list */
        reset();
        arr_ent_set(0, 1, 1, 6);
        arr_ent_set(0, 1, 2, 6);                        /* (track 2: three entries) */
        arr_ui_sec = 9; arr_ui_trk = 5; arr_ui_ent = 9;
        arr_cur_clamp();
        ok = arr_ui_sec == 0u && arr_ui_trk == 1u && arr_ui_ent == 3u;
        bad += check("song page: the cursor is clamped inside the song and its list", ok);
    }

    {   /* NUDGE: the entry must not switch under its own delayed note */
        int32_t mix[CTL];
        uint32_t blk, heard48 = 0, heard60 = 0, heard72 = 0;
        reset();
        mkseq(0, 1, 2);
        note(0, 0, 72); note(0, 1, 72);                 /* sequence 2 */
        pb_select(0, 0);
        trk[0].p[P_SLEN] = 2;
        note(0, 0, 48); note(0, 1, 60);                 /* sequence 1: the last step plays late */
        trk[0].p[P_SQNT] = 0;
        step_set_nudge(&trk[0].step[1], 4);
        pb_select(0, 1); pb_select(0, 0);               /* (through the mirror, as an entry does) */
        song_list(0, 0, "12");
        arr_cue(0);
        transport_req = 1;
        for (blk = 0; blk < 200000u && !(heard60 && heard72); blk++) {
            mix_block(mix, CTL);
            heard48 |= note_sounded(0, 48);
            heard60 |= note_sounded(0, 60);
            heard72 |= note_sounded(0, 72);
            arr_poll();
        }
        transport_req = 2;
        mix_block(mix, CTL);
        arr_poll();
        ok = heard48 && heard60 && heard72;
        bad += check("song: the outgoing sequence's delayed note sounds before the entry switches", ok);
    }

    {   /* a switch the song cannot make: report and stop, do not play another sequence */
        int32_t mix[CTL];
        uint32_t blk, nblk;
        reset();
        mkseq(0, 0, 1);
        mkseq(0, 1, 1);
        pb_select(0, 0);
        motion.count = (uint8_t)(PB_MO_MAX + 1u);       /* 57: the playing sequence cannot be kept */
        motion.on = 1;
        for (i = 0; i < motion.count; i++) {
            motion.event[i].place = (uint8_t)i;
            motion.event[i].param = P_ATK;
            motion.event[i].value = (int16_t)i;
        }
        song_list(0, 0, "12");
        arr_cue(0);
        transport_req = 1;
        nblk = 2u * div_samples((uint32_t)trk[0].p[P_SDIV]) / CTL + 64u;
        for (blk = 0; blk < nblk && !ui.msg[0]; blk++) {
            mix_block(mix, CTL);
            arr_poll();
        }
        ok = !song.playing && !strcmp(ui.msg, "AUTOMATION FULL") && pb_cur[0] == 0;
        transport_req = 2;
        mix_block(mix, CTL);
        arr_poll();
        bad += check("song: a sequence switch that fails stops the song and says why", ok);
    }

    {   /* DIST MODE is SQUASH first since 6.1: a meta object without byte 4 bit 0 holds SOFT .. SQUASH at 0..5 */
        static uint8_t w[ST_PAYLOAD_SECTOR];
        uint32_t len = 0;
        int32_t at;
        reset();
        note(0, 0, 40);
        ok = motion_set_event(&trk[0], 3, P_IDMODE, IDM_FUZZ) == 0;
        ok &= pb_store_save(1, PB_ALLOBJ, ST_GEN_NONE) == 0 && pb_store_load(1, ST_GEN_NONE) == 1;
        at = motion_find(&trk[0], 3, P_IDMODE);
        ok &= at >= 0 && motion.event[at].value == IDM_FUZZ;
        ok &= view(OBJ_PB0 + PB_NOBJ + PB_META_O, &len) && (view_buf[4] & 1u);
        memcpy(w, view_buf, len);
        w[4] = 0;                                                    /* what firmware before 6.1 wrote */
        ok &= st_save(OBJ_PB0 + PB_NOBJ + PB_META_O, w, len) == 0 && pb_store_load(1, ST_GEN_NONE) == 1;
        at = motion_find(&trk[0], 3, P_IDMODE);
        ok &= at >= 0 && motion.event[at].value == IDM_OTT;          /* FUZZ's 4 of before */
        bad += check("sequence bank: DIST MODE automation of before maps to SQUASH first", ok);
    }

    printf(bad ? "patbank test FAILED\n" : "patbank test passed\n");
    return bad != 0;
}
