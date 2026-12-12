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
static uint32_t erases, as_erases;               /* (as_erases: the autosave's two sectors, 0xE5000 / 0x93000) */
static int st_read(uint32_t off, void *dst, uint32_t n) { memcpy(dst, nor + off, n); return 0; }
static int st_erase(uint32_t off)
{
    erases++;
    as_erases += off == 0xE5000u || off == 0x93000u;
    if (erase_error) return -8;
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
static int t_save(uint32_t s, uint32_t o) { mir_store(); return pb_store_save(s, o); }
static int t_load(uint32_t s) { int r = pb_store_load(s); mir_load(); return r; }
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
    memset(&chain, 0, sizeof chain);
    chain_defaults(&chain_config);
    memset(&as, 0, sizeof as);
    memset(&ui, 0, sizeof ui);
    memset(&favorites, 0, sizeof favorites);
    host_tracks_init();
    fm1_ms = 0;
    transport_req = 0;
    flash_ok = 1;
    erase_error = 0;
    fail_after = -1;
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
    chain_defaults(&chain_config);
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

    {   /* SEQ SWITCH: NOW at once; END, while playing, at the end of the sequence playing */
        reset();
        song.playing = 1;
        trk[0].p[P_SLEN] = 16; trk[0].seq_idx = 3;
        ok = pb_request(0, 2, 0) == 0 && pb_cur[0] == 2 && !pb_next[0];       /* NOW: at once, playing or not */
        ok &= pb_request(0, 5, 1) == 1;
        for (t = 0; t < NTRK; t++) (void)pb_due(t);
        ok &= pb_cur[0] == 2 && pb_next[0] == 6;                   /* END, playing: waits (step 4 of 16) */
        trk[0].seq_idx = 14; for (t = 0; t < NTRK; t++) (void)pb_due(t);
        ok &= pb_cur[0] == 2;
        trk[0].seq_idx = 15; for (t = 0; t < NTRK; t++) (void)pb_due(t);                           /* the last step: the next one is the new sequence's */
        ok &= pb_cur[0] == 5 && !pb_next[0];
        (void)pb_request(0, 1, 1); (void)pb_request(0, 5, 1);                  /* the one playing chosen again: the waiting one called off */
        ok &= pb_cur[0] == 5 && !pb_next[0];
        (void)pb_request(0, 4, 1);
        trk[0].seq_idx = 9; for (t = 0; t < NTRK; t++) (void)pb_due(t); trk[0].seq_idx = 2; for (t = 0; t < NTRK; t++) (void)pb_due(t);   /* a pass missed the last step: the wrap is seen */
        ok &= pb_cur[0] == 4 && !pb_next[0];
        (void)pb_request(0, 6, 1);
        song.playing = 0; for (t = 0; t < NTRK; t++) (void)pb_due(t);                              /* stopped: at once */
        ok &= pb_cur[0] == 6 && !pb_next[0];
        (void)pb_request(1, 3, 1);                                       /* stopped: no waiting at all */
        ok &= pb_cur[1] == 3 && !pb_next[1];
        song.playing = 1;
        (void)pb_request(2, 1, 1); trk[2].p[P_SLEN] = 16; trk[2].seq_idx = 15;
        pb_reset_to_live();                                       /* (a project load / reset forgets a waiting switch) */
        ok &= !pb_next[2];
        /* the knob steps from the one waiting, so a far sequence can be reached one step at a time */
        reset();
        song.playing = 1; trk[0].p[P_SLEN] = 16; trk[0].seq_idx = 2;
        ok &= pb_target(0) == 0;
        for (i = 0; i < 6u; i++)
            (void)pb_request(0, pb_target(0) + 1u, 1);
        ok &= pb_cur[0] == 0 && pb_next[0] == 7 && pb_target(0) == 6;       /* waiting for the seventh, the first still playing */
        (void)pb_request(0, pb_target(0) - 4u, 1);
        ok &= pb_target(0) == 2 && pb_cur[0] == 0;
        (void)pb_request(0, 0, 1);                                            /* back to the one playing: nothing waits */
        ok &= pb_target(0) == 0 && !pb_next[0];
        bad += check("SEQ SWITCH: NOW at once; END waits for the last step (or a wrap seen), stopped switches at once, same slot cancels", ok);
    }

    {   /* LEN 1: the latch clears at the wrap, so consecutive END switches both happen */
        reset();
        song.playing = 1;
        trk[0].p[P_SLEN] = 1; trk[0].seq_idx = 0;
        pb_len[2] = 1; pb_len[5] = 1;
        ok = pb_request(0, 2, 1) == 1;
        for (t = 0; t < NTRK; t++) (void)pb_due(t);
        ok &= pb_cur[0] == 2 && !pb_next[0];                  /* the last step of a one-step sequence is the wrap */
        ok &= pb_request(0, 5, 1) == 1;
        for (i = 0; i < 2u; i++) { trk[0].seq_idx = 0; for (t = 0; t < NTRK; t++) (void)pb_due(t); }
        ok &= pb_cur[0] == 5 && !pb_next[0];                  /* (the latch did not stick on step 0) */
        bad += check("SEQ SWITCH END on a LEN 1 sequence: two switches one after the other both happen", ok);
    }

    {   /* a song plays its own projects' sequences: a switch waits, and the main loop drops it */
        reset();
        song.playing = 1; trk[0].p[P_SLEN] = 16;
        chain.running = 1;
        ok = pb_request(0, 2, 1) == 1 && pb_next[0] == 3;
        trk[0].seq_idx = 15;
        for (i = 0; i < 3u; i++) pb_poll();
        ok &= pb_cur[0] == 0 && !pb_next[0];                       /* dropped: the song's own sequence still plays */
        chain.running = 0;
        (void)pb_request(0, 2, 1);
        for (i = 0; i < 2u; i++) { trk[0].seq_idx = 15; pb_poll(); }
        ok &= pb_cur[0] == 2 && !pb_next[0];                       /* no song: the switch happens at the last step */
        bad += check("while a song plays a switch is refused and a waiting one dropped; after it, the switch happens", ok);
    }

    {   /* the sparse format: sizes */
        const uint8_t *v;
        uint32_t len, t2, i2;
        reset();
        for (t2 = 0; t2 < NTRK; t2++)                                                    /* (the playing sequences are the tracks' steps: empty ones) */
            for (i2 = 0; i2 < NSTEP; i2++)
                step_clear(&trk[t2].step[i2]);
        ok = pb_store_save(0, PB_ALLOBJ) == 0;
        for (t2 = 0; t2 < NTRK; t2++) {
            v = view(OBJ_PB0 + t2, &len);
            ok &= v && len == PB_HDR + PB_N * (1u + PB_BM) && v[0] == 'P' && v[1] == 'B' && v[2] == PB_FMT && v[3] == t2;
        }
        v = view(OBJ_PB0 + PB_META_O, &len);
        ok &= v && len < 700u && v[3] == PB_META_O && !view(OBJ_PB0 + 5u, &len);     /* (an empty store: 80 bytes a track; five objects only) */
        fill_mirror(1, 12);                                                              /* 12 steps in every sequence */
        ok &= pb_store_save(1, PB_ALLOBJ) == 0;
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
        ok = pb_store_save(2, PB_ALLOBJ) == 0;
        memset(pb_pat, 0, sizeof pb_pat);
        pb_clear_all();
        ok &= pb_store_load(2) == 1 && pats_equal((const uint8_t (*)[PB_PAT_B])pb_pat, (const uint8_t (*)[PB_PAT_B])keep);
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
        rc = (uint32_t)pb_store_save(0, PB_ALLOBJ);
        ok = rc == 4u && !view(OBJ_PB0, &q2);
        fill_mirror(2, 10);
        ok &= pb_store_save(0, PB_ALLOBJ) == 0;
        bad += check("sparse sequence banks: a track whose lists do not fit its object is refused, nothing written", ok);
    }

    {   /* the switch at the end of a pass: the new sequence starts on its step 0 whatever the two LENs */
        reset();
        song.playing = 1;
        trk[0].p[P_SLEN] = 16; pb_len[0 * PB_N + 1] = 4;
        ok = pb_request(0, 1, 1) == 1;
        trk[0].seq_idx = 15; for (t = 0; t < NTRK; t++) (void)pb_due(t);
        ok &= pb_cur[0] == 1 && trk[0].p[P_SLEN] == 4 && trk[0].seq_idx == 3;    /* (the next tick: (3 + 1) % 4, step 0) */
        trk[0].seq_idx = 0; for (t = 0; t < NTRK; t++) (void)pb_due(t);
        ok &= pb_request(0, 0, 1) == 1;
        trk[0].seq_idx = 3; for (t = 0; t < NTRK; t++) (void)pb_due(t);
        ok &= pb_cur[0] == 0 && trk[0].p[P_SLEN] == 16 && trk[0].seq_idx == 15;
        bad += check("SEQ SWITCH END: the new sequence starts on its step 0 at any LEN", ok);
    }

    printf(bad ? "patbank test FAILED\n" : "patbank test passed\n");
    return bad != 0;
}
