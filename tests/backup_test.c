/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* The editor's full backup (editor_backup.c: LIST / GET / PUT) against simulated NOR flash:
 * CRC before any write, stale runtime copies, USB resets and timeouts, malformed objects, older
 * project formats, settings values and user preset banks kept byte for byte. */
#define main hostsim_main
#include "hostsim.c"
#undef main

static int32_t fm1_enc_take(uint32_t e) { (void)e; return 0; }
static void fm1_irq_off(void) {}
static void fm1_irq_on(void) {}
static void lcd_sync(void) {}
static void lcd_power(uint32_t s) { (void)s; }   /* (MENU > SCREEN OFF: lcd.c) */
static void lcd_wake_now(void) {}
static void lcd_blit(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint16_t *p)
{ (void)x; (void)y; (void)w; (void)h; (void)p; }
#define FELUCCA_FLASH 1
#include "../firmware/src/gfx.c"
#include "../firmware/src/panel.c"
#include "../firmware/src/ui.c"
static void panel_setup(void) {}

static uint8_t nor[0x100000], flash_ok = 1;
static int erase_error;
static uint32_t erases;
static int st_read(uint32_t off, void *dst, uint32_t n) { memcpy(dst, nor + off, n); return 0; }
static int st_erase(uint32_t off) { if (erase_error) return -8; memset(nor + off, 0xFF, 4096); erases++; return 0; }
static int st_prog(uint32_t off, const void *src, uint32_t n) { memcpy(nor + off, src, n); return 0; }
static uint32_t irq_save(void) { return 0; }
static void irq_restore(uint32_t f) { (void)f; }
static uint32_t fl_jedec_ram(void) { return 0; }
static void fl_plain_window_init(void) {}
#define FL_FAR(fn) (fn)
#include "../firmware/src/storage.c"
#include "../firmware/src/upreset.c"
#include "../firmware/src/project.c"
#include "../firmware/src/patbank_store.c"     /* project.c's bank hooks */
#include "old_pack.h"

enum { ED_BACKUP_LIST = 65, ED_BACKUP_GET, ED_BACKUP_PUT };
static uint8_t rep[4096];
static uint32_t rep_n;
static void ed_b(uint32_t v) { if (rep_n < sizeof rep) rep[rep_n++] = (uint8_t)(v & 127u); }
static uint32_t ed_unpack7(const uint8_t *a, uint32_t na, uint8_t *out, uint32_t max)
{
    uint32_t n = 0;
    while (na && n < max) {
        uint32_t m = *a++, j;
        na--;
        uint32_t k = na > 7u ? 7u : na;
        if (!k || n + k > max || (m >> k))
            return 0;
        for (j = 0; j < k; j++, na--)
            out[n++] = (uint8_t)(*a++ | ((m >> j) & 1u) << 7);
    }
    return na ? 0u : n;
}
static uint8_t ed_bk_buf[512] __attribute__((aligned(4)));
static void fm1_wdt_feed(void) {}
static int ed_flash_stop(void) { return transport_busy(); }
#include "../firmware/src/editor_backup.c"

static int check(const char *what, int ok)
{
    printf("backup: %-72s %s\n", what, ok ? "ok" : "FAIL");
    return !ok;
}

static void reset(void)
{
    memset(nor, 0xFF, sizeof nor);
    memset(&song, 0, sizeof song);
    memset(trk, 0, sizeof trk);
    proj_slot_used = 0;
    memset(proj_slot_sum, 0, sizeof proj_slot_sum);
    memset(up_bank, 0, sizeof up_bank);
    memset(&persist_saved, 0, sizeof persist_saved);
    memset(&settings, 0, sizeof settings);
    memset(&ui, 0, sizeof ui);
    panel = PANEL_DEFAULT;
    settings_init();
    host_tracks_init();
    fm1_ms = 0;
    transport_req = 0;
    usb.resets = 0;
    erase_error = 0;
    erases = 0;
    ed_bk_valid = ed_bk_put = 0;
}

static uint32_t call(uint32_t cmd, const uint8_t *a, uint32_t n)
{
    rep_n = 0;
    ed_backup_handle(cmd, a, n);
    return rep_n;
}
static void put32(uint8_t *a, uint32_t v) { for (uint32_t i = 0; i < 5u; i++) a[i] = (uint8_t)((v >> (7u * i)) & 127u); }

/* PUT begin: rc */
static uint32_t put_begin(uint32_t id, uint32_t len, uint32_t crc)
{
    uint8_t a[12] = {0, (uint8_t)id};
    put32(a + 2, len);
    put32(a + 7, crc);
    call(ED_BACKUP_PUT, a, sizeof a);
    return rep[2];
}
/* PUT one chunk of data at off: rc */
static uint32_t put_chunk(uint32_t id, uint32_t off, const uint8_t *p, uint32_t n)
{
    uint8_t a[16 + 300];
    uint32_t k = 7;
    a[0] = 1;
    a[1] = (uint8_t)id;
    put32(a + 2, off);
    while (n) {
        uint32_t g = n > 7u ? 7u : n, m = 0, i;
        for (i = 0; i < g; i++) m |= (uint32_t)(p[i] >> 7) << i;
        a[k++] = (uint8_t)m;
        for (i = 0; i < g; i++) a[k++] = p[i] & 127u;
        p += g;
        n -= g;
    }
    call(ED_BACKUP_PUT, a, k);
    return rep[2];
}
static uint32_t put_end(uint32_t id, uint32_t op)   /* op 2 commit, 3 abort */
{
    uint8_t a[2] = {(uint8_t)op, (uint8_t)id};
    call(ED_BACKUP_PUT, a, 2);
    return rep[2];
}
/* a whole object: begin, 256-byte chunks, commit; the first failing rc or the commit's */
static uint32_t put_all(uint32_t id, const void *v, uint32_t len, uint32_t crc)
{
    const uint8_t *p = v;
    uint32_t off, rc = put_begin(id, len, crc);
    for (off = 0; !rc && off < len; off += 256u)
        rc = put_chunk(id, off, p + off, len - off > 256u ? 256u : len - off);
    return rc ? rc : put_end(id, 2);
}
/* LIST: rc; the length and CRC of object id */
static uint32_t list(uint32_t id, uint32_t *len, uint32_t *crc)
{
    uint32_t i;
    call(ED_BACKUP_LIST, 0, 0);
    if (rep[1])
        return rep[1];
    for (i = 0; i < rep[2]; i++) {
        const uint8_t *o = rep + 3 + i * 11u;
        if (o[0] == id) {
            *len = ed_bk_r32(o + 1);
            *crc = ed_bk_r32(o + 6);
        }
    }
    return 0;
}
static uint32_t get(uint32_t id, uint32_t off, uint32_t count)
{
    uint8_t a[8] = {(uint8_t)id};
    put32(a + 1, off);
    a[6] = (uint8_t)(count & 127u);
    a[7] = (uint8_t)(count >> 7);
    call(ED_BACKUP_GET, a, sizeof a);
    return rep[1];
}
/* the whole of a listed object into dst: its length / CRC from LIST; GET's rc */
static uint32_t fetch(uint32_t id, uint8_t *dst, uint32_t *len, uint32_t *crc)
{
    uint32_t off, n, rc;
    if (list(id, len, crc)) return 1;
    for (off = 0; off < *len; off += 256u) {
        n = *len - off > 256u ? 256u : *len - off;
        if ((rc = get(id, off, n))) return rc;
        if (ed_unpack7(rep + 9, rep_n - 9u, dst + off, n) != n) return 1;
    }
    return 0;
}
/* the RAM lost, the flash kept: the autosave and the live bank back, as patbank_test's power_cycle */
static void power_cycle(void)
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

int main(void)
{
    int bad = 0;
    uint32_t len = 0, crc = 0, before;
    static project_store_t st, keep;
    persist_t ps;

    reset();
    trk[0].step[0] = (step_t){{60}, 1, ST_NOTE, 0, 96, 0, 0};
    bad += check("LIST captures the runtime: 44 objects (id 8 empty, 9 FM6 patches, 10..13 banks 2..5, 40..64 sequence banks, 65..69 songs), 4864 B",
                 list(0, &len, &crc) == 0 && rep[2] == 44u && len == sizeof(project_store_t) && len == 4864u &&
                 crc == st_crc32(ED_BK_RAW, len));
    bad += check("an empty project slot lists as length 0", list(2, &len, &crc) == 0 && len == 0);
    {   /* a slot of earlier firmware holds a shorter record (a FUN20, a 3840 B field image): it lists at its own
         * length, the one its magic goes with (the web checks the pair) */
        int ok;
        project_capture(&proj_scratch);
        ok = proj_pack_st(&st, &proj_scratch, PROJ_STORE_OLD) && !st_save(OBJ_PROJECT0, &st, PROJ_STORE_OLD) &&
             proj_fetch(0);
        bad += check("a slot holding a 3840 B record lists as 3840 B with that record's CRC",
                     ok && list(2, &len, &crc) == 0 && len == PROJ_STORE_OLD && crc == st_crc32(&st, PROJ_STORE_OLD));
        proj_slot_used = 0;
    }
    bad += check("GET of the runtime copy", get(0, 0, 64) == 0);
    project_save(0);
    bad += check("a project save after LIST reused the staging RAM: GET of the runtime is stale (5)",
                 get(0, 0, 64) == 5u);
    bad += check("a new LIST makes it readable again", list(0, &len, &crc) == 0 && get(0, 0, 64) == 0);
    usb.resets++;
    bad += check("a USB reset after LIST: GET is stale (5)", get(2, 0, 16) == 5u);

    {   /* LIST of filled project slots / FM6 patches must not clobber the runtime snapshot (id 0): listed CRC
         * and a full GET must still match the music captured at LIST, or the browser reports a CRC mismatch */
        static uint8_t got[sizeof(project_store_t)];
        uint32_t list_crc, off, ok, n;
        reset();
        trk[2].step[1] = (step_t){{67}, 1, ST_NOTE, 0, 96, 0, 0};
        project_save(0);                                             /* slot 0: different music from the runtime below */
        memset(&trk[2].step[1], 0, sizeof trk[2].step[1]);
        trk[0].step[0] = (step_t){{60}, 1, ST_NOTE, 0, 96, 0, 0};
        trk[1].step[2] = (step_t){{64}, 1, ST_NOTE, 0, 96, 0, 0};
        project_capture(&proj_scratch);
        proj_pack(&keep, &proj_scratch);
        upf_empty();
        upf_set(0, FM6_FACTORY[0]);                                  /* id 9 also packs into the staging RAM */
        list_crc = len = 0;
        ok = list(0, &len, &list_crc) == 0 && len == sizeof(project_store_t) &&
             list_crc == st_crc32(&keep, sizeof keep);
        for (off = 0; ok && off < sizeof keep; off += 256u) {
            n = sizeof keep - off > 256u ? 256u : (uint32_t)(sizeof keep - off);
            ok &= get(0, off, n) == 0 && ed_unpack7(rep + 9, rep_n - 9u, got + off, n) == n;
        }
        ok = ok && list_crc == st_crc32(got, sizeof keep) && !memcmp(got, &keep, sizeof keep);
        bad += check("LIST leaves the runtime snapshot intact across project / FM6 listing", ok);
    }

    /* settings */
    reset();
    memset(&ps, 0, sizeof ps);
    settings_export(&ps);
    ps.lowcut = 2;                                       /* SPEAKER BASS+ */
    ps.palette = palette_to_stored(6);
    bad += check("settings with SPEAKER BASS+ restore", put_all(1, &ps, sizeof ps, st_crc32(&ps, sizeof ps)) == 0 &&
                 settings.lowcut == 2u && fx_lowcut == 2u && settings.palette == 6u);
    ps.palette = 13;                                     /* an older backup: its PAPER (old id 13) */
    bad += check("settings of an older backup restore with the palette migrated",
                 put_all(1, &ps, sizeof ps, st_crc32(&ps, sizeof ps)) == 0 && settings.palette == 6u);
    ps.palette = palette_to_stored(6);
    before = erases;
    ps.lowcut = 3;
    bad += check("settings with an unknown SPEAKER value are refused, nothing written",
                 put_all(1, &ps, sizeof ps, st_crc32(&ps, sizeof ps)) == 2u && erases == before && settings.lowcut == 2u);
    ps.lowcut = 0;
    ps.bold = hold_to_stored(0, 3);                      /* HOLD 0.6 s */
    bad += check("settings with HOLD 0.6 s restore",
                 put_all(1, &ps, sizeof ps, st_crc32(&ps, sizeof ps)) == 0 && HOLD_MS[settings_hold] == 600u);
    ps.bold = 1;                                         /* an older backup (its font weight): HOLD 0.4 s */
    bad += check("settings of an older backup restore with HOLD 0.4 s",
                 put_all(1, &ps, sizeof ps, st_crc32(&ps, sizeof ps)) == 0 && HOLD_MS[settings_hold] == 400u);
    before = erases;
    ps.bold = HOLD_TAG + 7u;
    bad += check("settings with an unknown HOLD value are refused, nothing written",
                 put_all(1, &ps, sizeof ps, st_crc32(&ps, sizeof ps)) == 2u && erases == before);
    ps.bold = 0;
    ps.zoom = LEDS_TAG | LEDS_INV;                       /* LEDS INV */
    bad += check("settings with LEDS INV restore",
                 put_all(1, &ps, sizeof ps, st_crc32(&ps, sizeof ps)) == 0 && settings_leds == LEDS_INV);
    ps.zoom = 1;                                         /* an older backup (its large readout): LEDS DIM */
    bad += check("settings of an older backup restore with LEDS DIM",
                 put_all(1, &ps, sizeof ps, st_crc32(&ps, sizeof ps)) == 0 && settings_leds == LEDS_DIM);
    before = erases;
    ps.zoom = LEDS_TAG | LEDS_DIM_LO;                    /* LEDS DIM LO, OFF (appended) */
    bad += check("settings with LEDS DIM LO restore",
                 put_all(1, &ps, sizeof ps, st_crc32(&ps, sizeof ps)) == 0 && settings_leds == LEDS_DIM_LO);
    ps.zoom = LEDS_TAG | LEDS_OFF;
    bad += check("settings with LEDS OFF restore",
                 put_all(1, &ps, sizeof ps, st_crc32(&ps, sizeof ps)) == 0 && settings_leds == LEDS_OFF);
    before = erases;
    ps.zoom = LEDS_TAG + 4u;
    bad += check("settings with an unknown LEDS value are refused, nothing written",
                 put_all(1, &ps, sizeof ps, st_crc32(&ps, sizeof ps)) == 2u && erases == before);
    ps.zoom = 0;
    bad += check("a wrong CRC is refused before any write",
                 put_all(1, &ps, sizeof ps, st_crc32(&ps, sizeof ps) ^ 1u) == 2u && erases == before);

    /* malformed requests */
    bad += check("an unknown object id is refused", put_begin(8, sizeof ps, 0) == 1u);
    bad += check("a project of the wrong length is refused", put_begin(2, sizeof(project_store_t) - 4u, 0) == 1u);
    bad += check("settings of the wrong length are refused", put_begin(1, sizeof ps + 4u, 0) == 1u);
    bad += check("a chunk without a begin is refused (5)", (ed_bk_put = 0, put_chunk(1, 0, (const uint8_t *)&ps, 16)) == 5u);
    put_begin(1, sizeof ps, st_crc32(&ps, sizeof ps));
    bad += check("a chunk at the wrong offset is refused", put_chunk(1, 16, (const uint8_t *)&ps, 16) == 1u);
    bad += check("a chunk for another object is refused (5)", put_chunk(2, 0, (const uint8_t *)&ps, 16) == 5u);
    {
        uint32_t off = 0, step = sizeof ps - 8u;
        put_begin(1, sizeof ps, st_crc32(&ps, sizeof ps));
        for (; off + 256u <= step; off += 256u)
            put_chunk(1, off, (const uint8_t *)&ps + off, 256);
        if (off < step) put_chunk(1, off, (const uint8_t *)&ps + off, step - off);
        bad += check("a chunk past the length is refused", put_chunk(1, step, (const uint8_t *)&ps, 16) == 1u);
    }
    bad += check("commit before all bytes arrived is refused", put_end(1, 2) == 2u && erases == before);
    put_begin(1, sizeof ps, st_crc32(&ps, sizeof ps));
    put_chunk(1, 0, (const uint8_t *)&ps, 64);
    usb.resets++;
    bad += check("a USB reset during PUT ends it (5)", put_chunk(1, 64, (const uint8_t *)&ps + 64, 64) == 5u);
    put_begin(1, sizeof ps, st_crc32(&ps, sizeof ps));
    fm1_ms += 16000u;
    bad += check("16 s without a chunk ends the PUT (5)", put_chunk(1, 0, (const uint8_t *)&ps, 64) == 5u);
    put_begin(2, sizeof st, 0);
    put_chunk(2, 0, (const uint8_t *)&ps, 64);
    project_save(1);
    bad += check("a project save during PUT (the staging RAM) ends it (5)",
                 put_chunk(2, 64, (const uint8_t *)&ps, 64) == 5u);
    transport_req = 1;
    bad += check("PUT while starting PLAY is refused (3)", put_begin(1, sizeof ps, 0) == 3u);
    transport_req = 0;

    /* projects */
    reset();
    trk[1].step[3] = (step_t){{64}, 1, ST_NOTE, 0, 96, 0, 0};
    project_capture(&proj_scratch);
    proj_pack(&st, &proj_scratch);
    bad += check("a FUN10 project restores into slot 3 (flash)",
                 put_all(4, &st, sizeof st, st_crc32(&st, sizeof st)) == 0 && project_used(2) &&
                 st_load(OBJ_PROJECT0 + 2, &proj_wire, sizeof proj_wire) == (int)sizeof st &&
                 !memcmp(&proj_wire, &st, sizeof st));
    {   /* FUN8 of 1.0.x (3584 bytes, 91 parameters) and FUN9 of 1.1 (3648, 99): restore as FUN10, E0 at P_E0, lanes
         * 100 %, the four 1.2 parameters at their defaults; a FUN9 with 64 motion records keeps them all */
        static uint8_t v8[3584], v9[3648];
        uint32_t k, ok;
        trk[2].p[P_E0] = 2;
        trk[2].p[P_LN3] = 90;
        project_capture(&proj_scratch);
        proj_scratch.t[2].p[P_LN3] = 127;              /* (FUN8 had no lane levels) */
        bad += check("a FUN8 project (1.0.x) restores as FUN10 into slot 2, E0 at P_E0, lane levels 100 %",
                     old_pack(v8, &proj_scratch, OLD_FUN8, 91u) == sizeof v8 &&
                     put_all(3, v8, sizeof v8, st_crc32(v8, sizeof v8)) == 0 && project_used(1) &&
                     proj_fetch(1) && proj_scratch.t[2].p[P_E0] == 2 &&
                     proj_scratch.t[2].p[P_LN3] == 127 && step_note(&proj_scratch.t[1].step[3], 0) == 64u);
        project_capture(&proj_scratch);
        for (k = 0; k < 64u; k++)
            proj_scratch.motion.event[k] = (motion_event_t){(uint8_t)(1u << 6 | k), P_REV, (int8_t)k};
        proj_scratch.motion.count = 64;
        proj_scratch.motion.on = 2;
        ok = old_pack(v9, &proj_scratch, OLD_FUN9, 99u) == sizeof v9 &&
             put_all(4, v9, sizeof v9, st_crc32(v9, sizeof v9)) == 0 && project_used(2) &&
             proj_fetch(2) && proj_scratch.t[2].p[P_E0] == 2 &&
             proj_scratch.t[2].p[P_LN3] == 90 && proj_scratch.motion.count == 64u && proj_scratch.motion.event[63].value == 63 &&
             proj_scratch.t[0].p[P_LSYNC] == 0 && proj_scratch.t[0].p[P_LTRIG] == 0 && proj_scratch.t[0].p[P_LPOL] == 0 &&
             proj_scratch.t[0].p[P_SQNT] == 1;
        bad += check("a FUN9 project (1.1) restores as FUN10 into slot 3: its 64 records, the lanes, LFO 2 / QUANTIZE defaults", ok);
    }
    {   /* a restored project slot drops the bank store of its previous occupant: the music plays as sequence 1 */
        uint32_t ok;
        reset();
        pb_ready = 0; pb_dirty = 0; pb_gen = 0; pb_clear_all();
        trk[0].step[0] = (step_t){{40}, 1, ST_NOTE, 0, 100, 0, 0};
        (void)pb_select(0, 2);                          /* sequence 2 of track 1: a note, not playing */
        trk[0].step[1] = (step_t){{42}, 1, ST_NOTE, 0, 100, 0, 0};
        ok = project_save(2) == 0;                      /* project slot 2 and its bank store */
        trk[0].step[0] = (step_t){{50}, 1, ST_NOTE, 0, 100, 0, 0};
        project_capture(&proj_scratch);
        proj_pack(&st, &proj_scratch);
        ok &= put_all(4, &st, sizeof st, st_crc32(&st, sizeof st)) == 0;   /* a FUN10 into project slot 2 */
        project_load(2);
        ok &= pb_cur[0] == 0 && step_note(&trk[0].step[0], 0) == 50 &&
              !pb_filled(0, 1) && !pb_filled(0, 2);     /* (its old bank's sequences are gone) */
        bad += check("a restored project slot drops its old bank: the music plays as sequence 1, the rest empty", ok);
    }
    {   /* 1.0.3: the FM6 patch bank (id 8) is retired; an older archive's bank moves into its user presets (ids 6, 7
         * restored first), the user presets' patches are id 9 */
        static up_bank_t ub;
        static fm6_bank_t bk;
        static uint8_t packed[ST_PAYLOAD_SECTOR], got[ST_PAYLOAD_SECTOR];
        uint8_t pk[FM6_PACKED];
        uint32_t pn;
        static const int16_t SL[5] = {8 + 2, 1, 8 + 4, 8 + 2, 8 + 2};
        memset(&ub, 0, sizeof ub);
        ub.magic = UP_BANK_MAGIC; ub.rsize = sizeof(up_rec_t); ub.nslot = UP_PER_BANK;
        for (uint32_t k = 0; k < 5u; k++) {             /* slots 1..5: B3, F2, B5 (empty), B3 on DRUM, B3 */
            up_rec_t *r = &ub.r[k];
            uint32_t e = k == 3u ? ENGI_DRUM : ENGI_FM6;
            r->used = UP_USED; r->ver = UP_VER; r->engine = (uint8_t)e; r->np = P_COUNT;
            r->name[0] = (char)('A' + k);
            for (uint32_t i = 0; i < P_COUNT; i++) up_set_value(r, i, param_desc_of(e, i)->def);
            up_set_value(r, P_E7, SL[k]);                 /* (the raw stored value: B slots as 1.0.2 wrote them) */
        }
        ub.r[4].name[1] = 'X';
        up_set_value(&ub.r[4], P_E0, 3);                 /* (another sound than slot 1's) */
        memset(&bk, 0, sizeof bk);
        bk.magic = FM6_BANK_MAGIC; bk.ver = 1; bk.nslot = FM6_BANK_N; bk.used = 1u << 2;
        memcpy(bk.v[2], FM6_FACTORY[5], FM6_PACKED);
        memcpy(bk.v[2] + 118, "BANK B3   ", 10);
        upf_empty();
        bad += check("the user presets of an old archive (id 6) restore", put_all(6, &ub, sizeof ub, st_crc32(&ub, sizeof ub)) == 0);
        bad += check("an old archive's FM6 bank (id 8) is taken (0)", put_all(8, &bk, sizeof bk, st_crc32(&bk, sizeof bk)) == 0);
        bad += check("  .. its B3 patch is now the B3 presets' own (slots 1 and 5)",
                     !upf_get(0, pk) && !memcmp(pk + 118, "BANK B3   ", 10) && !upf_get(4, pk) && !memcmp(pk + 118, "BANK B3", 7));
        bad += check("  .. an F slot, an empty B slot and a DRUM sound get none (factory / init / no patch, as before)",
                     upf_get(1, pk) && upf_get(2, pk) && upf_get(3, pk));
        pn = upf_pack(packed, sizeof packed);
        bad += check("  .. written to flash (the user presets' FM6 patches, packed)",
                     pn && st_load(OBJ_UPFM6, got, sizeof got) == (int)pn && !memcmp(got, packed, pn));
        up_load(0);
        bad += check("  .. and the B3 preset loads it, SLOT OWN", TSEL->eng_req == ENGI_FM6 &&
                     !memcmp(fm6_patch[song.sel] + FP_NAME, "BANK B3", 7) && TSEL->p[P_E7] == FM6_OWN);
        up_load(1);
        bad += check("  .. the F2 preset loads the factory patch, SLOT F2", TSEL->p[P_E7] == 1 &&
                     !memcmp(fm6_patch[song.sel] + FP_NAME, FM6_FACTORY[1] + 118, 10));
        bad += check("a restore of id 8 twice moves nothing more (idempotent)",
                     put_all(8, &bk, sizeof bk, st_crc32(&bk, sizeof bk)) == 0 &&
                     (pn = upf_pack(packed, sizeof packed)) && st_load(OBJ_UPFM6, got, sizeof got) == (int)pn &&
                     !memcmp(got, packed, pn));
        bad += check("an empty id 8 (a 1.0.3 archive) is taken and ignored", put_all(8, 0, 0, st_crc32(0, 0)) == 0 &&
                     st_load(OBJ_UPFM6, got, sizeof got) == (int)pn && !memcmp(got, packed, pn));
        bk.v[3][0] = 200;
        bad += check("an FM6 bank with a byte above 127 is refused (2)", put_all(8, &bk, sizeof bk, st_crc32(&bk, sizeof bk)) == 2u);
        pn = upf_pack(packed, sizeof packed);
        bad += check("id 8 lists empty, id 9 with the packed patches' length", list(8, &len, &crc) == 0 && len == 0 &&
                     list(9, &len, &crc) == 0 && len == pn && crc == st_crc32(packed, pn));
        upf_empty();
        bad += check("id 9 restores the user presets' FM6 patches (flash and RAM)",
                     put_all(9, packed, pn, st_crc32(packed, pn)) == 0 &&
                     !upf_get(0, pk) && !memcmp(pk + 118, "BANK B3", 7));
        packed[0] ^= 1;
        bad += check("an id 9 of another layout is refused (2), the patches kept",
                     put_all(9, packed, pn, st_crc32(packed, pn)) == 2u && !upf_get(0, pk));
        packed[0] ^= 1;
        bad += check("an id 9 of the wrong size is refused at commit (2)",
                     put_begin(9, pn - 4u, st_crc32(packed, pn - 4u)) == 0u &&
                         put_chunk(9, 0, packed, pn - 4u) == 0u && put_end(9, 2) == 2u);
        bad += check("id 10 (bank 2) accepts an empty object",
                     put_begin(10, 0, 0) == 0u && put_end(10, 2) == 0u);
        bad += check("id 10 lists empty until written", list(10, &len, &crc) == 0 && len == 0);
        bad += check("id 10 restores preset bank 2",
                     put_all(10, &ub, sizeof ub, st_crc32(&ub, sizeof ub)) == 0 && up_bank[2].magic == UP_BANK_MAGIC &&
                     up_used(32));
        bad += check("id 13 restores preset bank 5",
                     put_all(13, &ub, sizeof ub, st_crc32(&ub, sizeof ub)) == 0 && up_bank[5].magic == UP_BANK_MAGIC &&
                     up_used(80));
        bad += check("an id 14 is refused (1)", put_begin(14, 0, 0) == 1u);
    }
    bad += check("live slot 3 image loads for the flash-error check",
                 st_load(OBJ_PROJECT0 + 2, &st, sizeof st) == (int)sizeof st);
    erase_error = 1;
    memcpy(&keep, &st, sizeof keep);
    bad += check("a flash error on commit (4) keeps the previous flash image",
                 put_all(4, &st, sizeof st, st_crc32(&st, sizeof st)) == 4u &&
                 st_load(OBJ_PROJECT0 + 2, &proj_wire, sizeof proj_wire) == (int)sizeof keep &&
                 !memcmp(&proj_wire, &keep, sizeof keep) && project_used(2));
    erase_error = 0;
    bad += check("an empty project object clears the slot", put_all(4, 0, 0, st_crc32(0, 0)) == 0 && !project_used(2));
    st.raw[200] ^= 1;                                    /* hash no longer matches */
    bad += check("a project whose own hash fails is refused", put_all(4, &st, sizeof st, st_crc32(&st, sizeof st)) == 2u);

    /* the runtime */
    reset();
    trk[2].step[5] = (step_t){{67}, 1, ST_NOTE, 0, 96, 0, 0};
    trk[2].p[P_LEVEL] = 77;
    project_capture(&proj_scratch);
    proj_pack(&st, &proj_scratch);
    host_tracks_init();
    bad += check("the runtime object restores the tracks",
                 put_all(0, &st, sizeof st, st_crc32(&st, sizeof st)) == 0 && step_note(&trk[2].step[5], 0) == 67u &&
                 trk[2].p[P_LEVEL] == 77);

    /* user preset banks: unknown record versions are kept as bytes */
    reset();
    {
        static up_bank_t b;
        memset(&b, 0, sizeof b);
        b.magic = UP_BANK_MAGIC;
        b.rsize = sizeof(up_rec_t);
        b.nslot = UP_PER_BANK;
        b.r[4].used = UP_USED;
        b.r[4].ver = 99;                                 /* a future record */
        memcpy(b.r[4].name, "Future", 7);
        b.r[4].p[0] = 55;
        bad += check("a bank with a future record version restores byte for byte",
                     put_all(6, &b, sizeof b, st_crc32(&b, sizeof b)) == 0 &&
                     st_load(OBJ_UPRESET0, &proj_wire, sizeof proj_wire) == (int)sizeof b &&
                     !memcmp(&proj_wire, &b, sizeof b));
        b.nslot = 3;
        bad += check("a bank with the wrong slot count is refused", put_all(7, &b, sizeof b, st_crc32(&b, sizeof b)) == 2u);
    }

    /* the sequence banks (ids 40..64) */
    {
        static uint8_t arc[ED_BK_N][PROJ_STORE_SIZE];
        static uint32_t alen[ED_BK_N], acrc[ED_BK_N];
        uint32_t k, id, ok = 1, rc;
        reset();
        pb_ready = 0; pb_dirty = 0; pb_gen = 0; pb_clear_all();
        /* the live music: track 0 played sequence 1 (LEN 12) then switched to sequence 4; track 2 a note */
        trk[0].step[0] = (step_t){{40}, 1, ST_NOTE, 0, 100, 0, 0};
        trk[0].p[P_SLEN] = 12;
        ok &= pb_select(0, 3) == 0;                  /* (sequence 1 -> the arena, sequence 4 plays) */
        trk[0].step[1] = (step_t){{52}, 1, ST_NOTE, 0, 100, 0, 0};
        trk[0].p[P_SLEN] = 20;
        trk[2].step[4] = (step_t){{67}, 1, ST_NOTE, 0, 100, 0, 0};
        pb_mo[0].count = 2; pb_mo[0].on = 1;         /* sequence 1's automation, not playing */
        pb_mo[0].ev[0] = (pb_ev_t){2, P_ATK, 10};
        pb_mo[0].ev[1] = (pb_ev_t){5, P_REV, 20};
        ok &= project_save(0) == 0;                  /* slot A and the live store */
        /* the live music again, another track's sequence: slot C */
        trk[1].step[0] = (step_t){{30}, 1, ST_NOTE, 0, 100, 0, 0};
        trk[1].p[P_SLEN] = 7;
        ok &= pb_select(1, 1) == 0;
        trk[1].step[2] = (step_t){{33}, 1, ST_NOTE, 0, 100, 0, 0};
        trk[1].p[P_SLEN] = 9;
        pb_mo[8].count = 1; pb_mo[8].on = 1;
        pb_mo[8].ev[0] = (pb_ev_t){4, P_REV, -7};
        ok &= project_save(2) == 0;
        /* a switch since the last save, not yet in the live store: the capture has it */
        ok &= pb_select(2, 5) == 0;
        trk[2].step[6] = (step_t){{69}, 1, ST_NOTE, 0, 100, 0, 0};
        for (k = 0; k < ED_BK_N; k++)
            ok &= fetch(ED_BK_IDS[k], arc[k], &alen[k], &acrc[k]) == 0;
        bad += check("the full archive lists and GETs every id (44, the sequence banks and songs too)", ok);
        /* the flash lost, the archive kept */
        memset(nor, 0xFF, sizeof nor);
        erases = 0;
        pb_ready = 0; pb_dirty = 0; pb_gen = 0; pb_clear_all();
        ok = 1;
        for (k = 0; k < ED_BK_N; k++) {
            id = ED_BK_IDS[k];
            rc = put_all(id, alen[k] ? arc[k] : 0, alen[k], alen[k] ? acrc[k] : st_crc32(0, 0));
            ok &= rc == 0;
        }
        /* id 64 (the live meta) reloads the live bank after id 0 restored the live record */
        ok &= pb_cur[0] == 3 && pb_cur[1] == 1 &&
              step_note(&trk[0].step[1], 0) == 52u && step_note(&trk[1].step[2], 0) == 33u &&
              pb_cur[2] == 5 && step_note(&trk[2].step[6], 0) == 69u && pb_filled(2, 0) && trk[0].p[P_SLEN] == 20 &&
              pb_filled(0, 0) && pb_filled(0, 3) && pb_mo[0].count == 2 && pb_mo[0].ev[1].step == 5 &&
              pb_len[0] == 12;
        bad += check("a full archive restores: the live music's sequences 2..8 after the bank meta commits", ok);
        /* power cycle: the live record and its bank from flash, the project slots from theirs */
        autosave_force();
        power_cycle();
        ok = pb_cur[0] == 3 && pb_cur[1] == 1 && step_note(&trk[0].step[1], 0) == 52u &&
             step_note(&trk[1].step[2], 0) == 33u && pb_mo[0].count == 2 && pb_mo[8].count == 1 &&
             pb_len[0] == 12 && pb_len[8] == 7 && pb_filled(0, 0) && pb_filled(0, 3) &&
             pb_filled(1, 0) && pb_filled(1, 1);
        project_load(0);
        ok &= pb_cur[0] == 3 && pb_cur[1] == 0 && step_note(&trk[0].step[1], 0) == 52u &&
              step_note(&trk[2].step[4], 0) == 67u && pb_mo[0].count == 2 && pb_len[0] == 12 &&
              pb_filled(0, 0) && pb_filled(0, 3) && !pb_filled(1, 0) && !pb_filled(0, 1);
        project_load(2);
        ok &= pb_cur[1] == 1 && step_note(&trk[1].step[2], 0) == 33u && pb_mo[8].count == 1 &&
              pb_mo[8].ev[0].value == -7 && pb_filled(1, 0) && trk[1].p[P_SLEN] == 9;
        bad += check("a power cycle: the restored live and project-slot sequences 2..8 are back", ok);
        /* a corrupt bank object is refused at commit, nothing written */
        before = erases;
        {
            static uint8_t badb[PROJ_STORE_SIZE];
            memcpy(badb, arc[14], alen[14]);         /* id 40, slot A's track 1 */
            badb[0] = 'X';
            ok = put_all(40, badb, alen[14], st_crc32(badb, alen[14])) == 2u && erases == before;
            memcpy(badb, arc[14], alen[14]);
            ok &= put_all(40, badb, alen[14] - 1u, st_crc32(badb, alen[14] - 1u)) == 2u && erases == before;
            memcpy(badb, arc[18], alen[18]);         /* id 44, slot A's meta */
            ok &= put_all(44, badb, PB_META_FIX - 1u, st_crc32(badb, PB_META_FIX - 1u)) == 2u && erases == before;
        }
        bad += check("a corrupt bank object (bad header, truncated list or meta) is refused, nothing written", ok);
        /* an archive without bank ids: the slot's record drops the bank it replaced */
        ok = put_all(2, arc[2], alen[2], acrc[2]) == 0;
        project_load(0);
        ok &= pb_cur[0] == 0 && pb_filled(0, 0) && !pb_filled(0, 1) && !pb_filled(0, 3) && pb_mo[0].count == 0;
        bad += check("a restore without bank ids drops the slot's bank: sequences 2..8 are empty", ok);
        /* the dropped bank lists empty, and an archive of it restores */
        ok = fetch(44, arc[18], &alen[18], &acrc[18]) == 0 && alen[18] == 0 && put_all(44, 0, 0, st_crc32(0, 0)) == 0;
        bad += check("a dropped bank's meta lists 0 B, and restoring that is taken", ok);
    }
    /* the songs (ids 65..69: 65 + s): the archive carries each store's, an older archive (no songs) leaves the default */
    {
        static uint8_t arc[ED_BK_N][PROJ_STORE_SIZE];
        static uint32_t alen[ED_BK_N], acrc[ED_BK_N];
        uint32_t k, ok = 1;
        reset();
        pb_ready = 0; pb_dirty = 0; pb_gen = 0; pb_clear_all();
        arr.nsec = 2; arr.sec[1][0].n = 1; arr.sec[1][0].e[0] = 0x09;         /* slot B: two sections, a pause of 2 */
        ok &= project_save(1) == 0;
        arr.nsec = 3; arr.sec[2][3].n = 2; arr.sec[2][3].e[0] = 0x45;         /* the live music: three sections */
        pb_dirty = PB_ALLOBJ;                                                  /* (the live store whole, as new music) */
        for (k = 0; k < ED_BK_N; k++)
            ok &= fetch(ED_BK_IDS[k], arc[k], &alen[k], &acrc[k]) == 0;
        ok &= ED_BK_IDS[ED_BK_N - 1u] == 69u && alen[ED_BK_N - 1u] == 4u + 3u * NTRK * 9u &&     /* (the live song) */
              alen[ED_BK_N - 4u] == 4u + 2u * NTRK * 9u;                                       /* (slot B's) */
        memset(nor, 0xFF, sizeof nor);
        pb_ready = 0; pb_dirty = 0; pb_gen = 0; pb_clear_all();
        for (k = 0; k < ED_BK_N; k++)
            ok &= put_all(ED_BK_IDS[k], alen[k] ? arc[k] : 0, alen[k], alen[k] ? acrc[k] : st_crc32(0, 0)) == 0;
        ok &= arr.nsec == 3 && arr.sec[2][3].n == 2 && arr.sec[2][3].e[0] == 0x45;           /* (id 69 into RAM) */
        project_load(1);
        ok &= arr.nsec == 2 && arr.sec[1][0].e[0] == 0x09;
        bad += check("songs: the archive carries each store's song (ids 65..69), the live one back in RAM", ok);
        ok = 1;
        for (k = 0; k < ED_BK_N && ED_BK_IDS[k] < 65u; k++)                                    /* an archive older than the songs */
            ok &= put_all(ED_BK_IDS[k], alen[k] ? arc[k] : 0, alen[k], alen[k] ? acrc[k] : st_crc32(0, 0)) == 0;
        ok &= arr.nsec == 1 && arr.sec[0][0].n == 1 && arr.sec[1][0].n == 0;
        project_load(1);
        ok &= arr.nsec == 1 && arr.sec[1][0].n == 0;
        bad += check("songs: an archive without them restores the default song, live and in the slots", ok);
        memcpy(arc[0], arc[ED_BK_N - 1u], alen[ED_BK_N - 1u]);
        arc[0][3] = 4;                                                                         /* (four sections, the bytes of three) */
        before = erases;
        ok = put_all(69, arc[0], alen[ED_BK_N - 1u], st_crc32(arc[0], alen[ED_BK_N - 1u])) == 2u && erases == before;
        bad += check("songs: a damaged song is refused, nothing written", ok);
    }

    printf("backup test %s\n", bad ? "FAILED" : "passed");
    return bad != 0;
}
