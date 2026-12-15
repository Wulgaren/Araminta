/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* The sequence banks in flash (patbank.c): store s (0..3 the projects A..D, PB_LIVE the music as it is now) has room for five
 * objects OBJ_PB0 + 5 s + o, each an A/B pair of storage.c. The sparse format (version 1):
 *   object t < 4   the eight sequences of track t. Payload: the 8-byte header {'P', 'B', 1, t, 4 bytes 0}, then per
 *                  sequence a list: its bitmap size B (8 for 64 steps), the bitmap (bit i of the bytes: step i has
 *                  something in it), then those steps in order, each a mask byte (bit k < 7: byte k of the step's nine
 *                  packed bytes, patbank.c pb_pack_step, differs from the empty step's; bit 7: bytes 7 and 8 do) and the
 *                  bytes that differ. An empty sequence is 9 bytes.
 *   object 4       the meta object: the same 8-byte header (byte 4 bit 0, PB_DSQ: DIST MODE records in today's order,
 *                  SQUASH first, since 6.1; else SOFT .. SQUASH, core.h idm_legacy; the rest written 0 and ignored), the sequence each track plays (4), the 32 LENs, per sequence its automation record
 *                  count and ON (2 bytes), then the records of the sequences with some (3 bytes each, in order; the
 *                  playing sequence's too: at most PB_MO_MAX a sequence not playing, and what fits the object, more is
 *                  refused: pb_meta_ok).
 *   object 5       the song (arrange.c arr_put), at OBJ_SONG0 + s. A store without one (written before the song
 *                  existed) or with a damaged one loads the default song.
 * A store holds each sequence whole, the playing ones too. Its objects are stamped with the generation of the record
 * they belong to (a project slot's storage seq, or the live store's own meta, written last), and a load takes only
 * that generation's copies: a save that fails before its record leaves the previous generation to load, never a mix
 * of the two. The live store's record (the autosave) may be older than its bank: the bank's meta is its commit. */
#if FELUCCA_FLASH
#define PB_META_FIX (PB_HDR + NTRK + PB_NSEQ + 2u * PB_NSEQ)
#define PB_DSQ 0x01u                             /* meta header byte 4: DIST MODE SQUASH first (see the top) */
#define PB_REC_B 3u                              /* an automation record on flash: place (track << 6 | step), id, value (as the project record's) */
/* The object's RAM is the project staging RAM (project.c proj_wire_u): a save, a load and the autosave already take turns with
 * it, and a backup noticing proj_wire_gen knows it was reused. It is not kept a buffer of its own: the pool is full */
#define pb_wire (proj_wire_u.raw)
_Static_assert(sizeof proj_wire_u.raw >= PB_OBJ_MAX, "the sequence bank objects fit the project staging RAM");
_Static_assert(ARR_WIRE_MAX <= PB_OBJ_MAX, "the song fits its object");
_Static_assert(PB_BM <= 16u, "a bitmap is at most 16 bytes");
#define PB_WIRE_USE() (proj_wire_gen++)

/* store s's object o -> its storage.c object */
static uint32_t pb_obj(uint32_t s, uint32_t o) { return o == PB_SONG_O ? OBJ_SONG0 + s : OBJ_PB0 + s * PB_NOBJ + o; }
/* the local music's committed generation: its meta object is written last (pb_store_save), so its newest copy is
 * the last complete flush, whether or not the autosave record after it was written */
static uint32_t pb_live_gen(void) { return st_gen(pb_obj(PB_LIVE, PB_META_O)); }
/* the copy of store s's object o to write: not the one a load of generation keep takes. A retry after a failed
 * save then reuses its own uncommitted copy, and the committed generation's copy survives it. -1: the storage's
 * own choice (no copy of that generation) */
static int pb_write_to(uint32_t s, uint32_t o, uint32_t keep)
{
    st_hdr_t h;
    int held = st_pick(pb_obj(s, o), keep, &h);
    return held < 0 ? -1 : 1 - held;
}

static int pb_playing(uint32_t q) { return q % PB_N == pb_cur[q / PB_N]; }
/* sequence q's automation records: the playing one's are the track's (motion), the others' the mirror's */
static uint32_t pb_mo_n(uint32_t q)
{
    return pb_playing(q) ? motion_count(&trk[q / PB_N]) : pb_mo[q].count;
}
static uint32_t pb_meta_bytes(void)              /* the meta object as pb_build writes it */
{
    uint32_t q, n = 0;
    for (q = 0; q < PB_NSEQ; q++)
        n += pb_mo_n(q);
    return PB_META_FIX + PB_REC_B * n;
}
static int pb_meta_ok(void) { return pb_meta_bytes() <= PB_OBJ_MAX; }

/* ---- objects ---- */
static uint32_t pb_track_size(uint32_t t)
{
    uint32_t k, n = PB_HDR;
    for (k = 0; k < PB_N; k++)
        n += pb_list_size(t, k);
    return n;
}

static void pb_head(uint32_t kind)
{
    memset(pb_wire, 0, PB_HDR);
    pb_wire[0] = 'P'; pb_wire[1] = 'B'; pb_wire[2] = (uint8_t)PB_FMT; pb_wire[3] = (uint8_t)kind;
}
static int pb_hdr_ok(uint32_t kind)         /* pb_wire holds an object of this kind */
{
    return pb_wire[0] == 'P' && pb_wire[1] == 'B' && pb_wire[2] == PB_FMT && pb_wire[3] == kind;
}

/* pb_wire holds a meta object of `n` bytes: its header, the sequence each track plays, the counts and the records
 * fit. pb_new_meta (a load) and the editor backup (a restore) both check it here. */
static int pb_meta_valid(uint32_t n)
{
    uint32_t q, t, tot = 0;
    if (n < PB_META_FIX || !pb_hdr_ok(PB_META_O))
        return 0;
    for (t = 0; t < NTRK; t++)
        if (pb_wire[PB_HDR + t] >= PB_N)
            return 0;
    for (q = 0; q < PB_NSEQ; q++) {
        uint32_t cnt = pb_wire[PB_HDR + NTRK + PB_NSEQ + 2u * q];
        if (q % PB_N != pb_wire[PB_HDR + q / PB_N] && cnt > PB_MO_MAX)   /* (a playing one's: up to MOTION_MAX, a byte) */
            return 0;
        tot += cnt;
    }
    return PB_META_FIX + tot * PB_REC_B <= n;
}

/* object o -> pb_wire (the song: arr_put); its length, 0 when the meta object no longer fits (automation recorded since pb_meta_ok) */
static uint32_t pb_build(uint32_t o)
{
    PB_WIRE_USE();
    uint32_t pos = PB_HDR, q, k, f;
    if (o == PB_SONG_O)
        return arr_put(pb_wire);
    pb_head(o);
    if (o == PB_META_O)
        pb_wire[4] = PB_DSQ;
    if (o < NTRK) {
        for (k = 0; k < PB_N; k++)
            pos += pb_list_put(pb_wire + pos, o, k);
        return pos;
    }
    f = motion_guard();                         /* (the playing sequences' records: counted and written as one) */
    if (pb_meta_bytes() > PB_OBJ_MAX) {
        motion_unguard(f);
        return 0;
    }
    memcpy(pb_wire + pos, pb_cur, NTRK); pos += NTRK;
    memcpy(pb_wire + pos, pb_len, PB_NSEQ); pos += PB_NSEQ;
    for (q = 0; q < PB_NSEQ; q++) {
        pb_wire[pos++] = (uint8_t)pb_mo_n(q);
        pb_wire[pos++] = pb_playing(q) ? (uint8_t)((motion.on >> (q / PB_N)) & 1u) : pb_mo[q].on;
    }
    for (q = 0; q < PB_NSEQ; q++) {
        if (pb_playing(q)) {
            for (k = 0; k < motion.count; k++)
                if ((motion.event[k].place >> 6) == q / PB_N) {
                    proj_mot_put(pb_wire + pos, &motion.event[k]);
                    pos += PB_REC_B;
                }
            continue;
        }
        for (k = 0; k < pb_mo[q].count && k < PB_MO_MAX; k++) {
            motion_event_t ev;
            pb_ev_to(&ev, q / PB_N, &pb_mo[q].ev[k]);
            proj_mot_put(pb_wire + pos, &ev);
            pos += PB_REC_B;
        }
    }
    motion_unguard(f);
    return pos;
}

/* store s's meta object -> pb_wire: its length, or -1 (none, damaged, or of another format). gen: the
 * store's committed generation (the record it belongs to), or ST_GEN_NONE: the newest copy */
static int pb_new_meta(uint32_t s, uint32_t gen)
{
    int n = st_load_gen(pb_obj(s, PB_META_O), pb_wire, sizeof pb_wire, gen);
    if (n < 0 || !pb_meta_valid((uint32_t)n))
        return -1;
    return n;
}

/* the objects of `mask` of store s -> flash, stamped with generation gen; 0 ok, 2 a flash error, 3 too much
 * automation, 4 a track's sequences do not fit its object. Syncs the playing sequences first, and writes nothing
 * of a store that does not fit whole. gen is the seq of the record the store belongs to (a project slot's, or
 * the autosave's): a load takes only the copies stamped with the record it loaded, so a save that fails before
 * its record leaves the previous generation to load, never a mix of the two. */
static int pb_store_save(uint32_t s, uint32_t mask, uint32_t gen)
{
    static const uint8_t order[PB_SONG_O + 1u] = {0, 1, 2, 3, PB_SONG_O, PB_META_O};  /* (the meta commits it) */
    uint32_t i, o, t, keep;
    pb_need();
    pb_sync_all();
    if (!pb_meta_ok())
        return 3;
    for (t = 0; t < NTRK; t++)
        if (((mask >> t) & 1u) && pb_track_size(t) > PB_OBJ_MAX)
            return 4;
    keep = s == PB_LIVE ? pb_live_gen() : st_seq(OBJ_PROJECT0 + s);   /* (the generation the record commits now) */
    for (i = 0; i <= PB_SONG_O; i++) {
        o = order[i];
        if ((mask >> o) & 1u) {
            uint32_t n = pb_build(o);
            if (!n)
                return 3;
            if (st_save_to(pb_obj(s, o), pb_wire, n, pb_write_to(s, o, keep), gen))
                return 2;
        }
    }
    return 0;
}

/* the track object t of store s, in pb_wire, holds eight lists that parse: 1 */
static int pb_track_ok(uint32_t n)
{
    uint32_t k, p = PB_HDR, sz;
    uint8_t sc[PB_PAT_B];
    for (k = 0; k < PB_N; k++) {
        if (p >= n || (sz = pb_seq_get(sc, pb_wire + p, n - p)) == 0u)
            return 0;
        p += sz;
    }
    return 1;
}

/* pb_wire holds object o of `n` bytes and it parses: the header, a track's eight lists, the meta object or the song. A
 * load (pb_store_load) and the editor backup (a restore) both check it here. */
static int pb_object_ok(uint32_t o, uint32_t n)
{
    if (o == PB_SONG_O)
        return arr_wire_ok(pb_wire, n);
    if (n < PB_HDR || !pb_hdr_ok(o))
        return 0;
    if (o < NTRK)
        return pb_track_ok(n);
    return o == PB_META_O && pb_meta_valid(n);
}

/* store s's meta object -> empty (0 bytes, as a store never saved lists in a backup): the slot's bank is gone (a
 * restored project record has no bank of its own). Stamped with the record's generation, so it is the copy a load
 * takes. A later save writes all six objects again */
static void pb_store_drop(uint32_t s)
{
    uint32_t gen = s == PB_LIVE ? pb_live_gen() : st_seq(OBJ_PROJECT0 + s);
    (void)st_save_to(pb_obj(s, PB_META_O), pb_wire, 0, pb_write_to(s, PB_META_O, gen), gen);
}

/* store s -> the mirror, the playing sequences (steps, LEN, automation: the store's win over the loaded music's) and the song, after
 * the music was loaded; 0: no such store (the mirror holds just the loaded music, pb_reset_to_live).
 * gen: the generation the record that was loaded commits (its storage seq), or ST_GEN_NONE for the backup restore */
/* a record of a meta object written before 6.1 (no PB_DSQ): its DIST MODE value in today's order */
static void pb_ev_dmode(motion_event_t *e, uint32_t dsq)
{
    if (!dsq && MOTION_ID(e) == P_IDMODE)
        e->value = idm_legacy(e->value);
}
static int pb_store_load(uint32_t s, uint32_t gen)
{
    PB_WIRE_USE();
    uint32_t q, t, pos, n, k;
    uint8_t cur[NTRK], len[PB_NSEQ], cnt[PB_NSEQ], on[PB_NSEQ];
    motion_store_t in;
    int nn;
    uint32_t dsq;
    pb_reset_to_live();
    nn = pb_new_meta(s, gen);
    if (nn < 0)
        return 0;
    n = (uint32_t)nn;
    dsq = pb_wire[4] & PB_DSQ;
    pos = PB_HDR;
    memcpy(cur, pb_wire + pos, NTRK); pos += NTRK;
    memcpy(len, pb_wire + pos, PB_NSEQ); pos += PB_NSEQ;
    for (q = 0; q < PB_NSEQ; q++) {
        cnt[q] = pb_wire[pos++];
        on[q] = pb_wire[pos++];
    }
    for (t = 0; t < NTRK; t++)                          /* (the loaded music's automation: the store's replaces it) */
        motion_clear(&trk[t]);
    for (q = 0; q < PB_NSEQ; q++) {
        pb_mo[q].count = 0;
        if (q % PB_N == cur[q / PB_N]) {                /* the playing one's: the track's (a damaged list: none) */
            memset(&in, 0, sizeof in);
            in.count = cnt[q];
            in.on = on[q] ? (uint8_t)(1u << (q / PB_N)) : 0u;
            for (k = 0; k < cnt[q]; k++, pos += PB_REC_B) {
                proj_mot_get(&in.event[k], pb_wire + pos);
                pb_ev_dmode(&in.event[k], dsq);
            }
            (void)motion_replace_track(&trk[q / PB_N], &in);
            continue;
        }
        if (!cnt[q])
            continue;
        pb_mo[q].on = on[q] != 0u;
        for (k = 0; k < cnt[q]; k++, pos += PB_REC_B) {
            motion_event_t ev;
            proj_mot_get(&ev, pb_wire + pos);
            pb_ev_dmode(&ev, dsq);
            pb_ev_from(&pb_mo[q].ev[k], &ev);
        }
        pb_mo[q].count = cnt[q];
    }
    for (q = 0; q < PB_NSEQ; q++)
        pb_len[q] = len[q] >= (uint32_t)TP[P_SLEN].min && len[q] <= (uint32_t)TP[P_SLEN].max ? len[q] : (uint8_t)TP[P_SLEN].def;
    memset(pb_asz, 0, sizeof pb_asz);                   /* (the arena: every sequence empty, the objects fill it) */
    for (t = 0; t < NTRK; t++) {                        /* the tracks' sequences; one that does not parse stays empty */
        n = (uint32_t)st_load_gen(pb_obj(s, t), pb_wire, sizeof pb_wire, gen);
        if ((int)n >= (int)PB_HDR && pb_object_ok(t, n)) {
            pos = PB_HDR;
            for (k = 0; k < PB_N; k++) {
                uint8_t pat[PB_PAT_B];
                step_t ns[NSTEP];
                pos += pb_seq_get(pat, pb_wire + pos, n - pos);
                if (k != cur[t])
                    (void)pb_mput(t * PB_N + k, pat);   /* (the arena full: the sequence is not kept) */
                else if (pb_unpack_pat(ns, pat)) {      /* (a step that is no step: the loaded music's steps stay) */
                    uint32_t f = motion_guard();
                    memcpy(trk[t].step, ns, sizeof ns);
                    trk[t].rh_n = trk[t].rskip_n = 0;
                    motion_unguard(f);
                }
            }
        }
    }
    for (t = 0; t < NTRK; t++) {
        pb_cur[t] = cur[t];
        trk[t].p[P_SLEN] = (int16_t)pb_len[t * PB_N + cur[t]];
        pb_rehash(t);
        pb_sync(t);
    }
    nn = st_load_gen(pb_obj(s, PB_SONG_O), pb_wire, sizeof pb_wire, gen);
    if (nn < 0 || !arr_get(pb_wire, (uint32_t)nn))
        arr_default(pb_cur);                            /* (a store older than the song, or a damaged one) */
    pb_dirty = PB_ALLOBJ;
    pb_gen++;
    return 1;
}

/* the autosave's companion (project.c autosave_poll): the live store, all of it when any object changed, stamped
 * with the seq the next OBJ_AUTOSAVE write takes; 0 ok. One generation for the store, so an autosave that fails
 * after it leaves every object's previous copy to load together */
static int pb_flush_live(void)
{
    uint32_t m;
    pb_sync_all();
    m = pb_dirty;
    if (!m)
        return 0;
    if (pb_store_save(PB_LIVE, PB_ALLOBJ, st_next_seq(OBJ_AUTOSAVE)))
        return 1;
    pb_dirty &= (uint8_t)~m;
    return 0;
}
#endif
