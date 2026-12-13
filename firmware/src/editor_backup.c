/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* Complete musical archive: no raw addresses are accepted. Small objects are staged
 * in main-loop RAM and fully validated before the existing A/B commit path writes.
 * Id 8 (the FM6 patch bank of 1.0..1.0.2) is listed empty since 1.0.3; a PUT of it from an older archive moves its
 * patches into the user presets restored before it (ids 6, 7), as the first boot after the update does (up_fm6.c).
 * Id 9 is the user presets' FM6 patches (up_fm6.c), appended in 1.0.3.
 * Ids 10..13 are user-preset banks 2..5 (OBJ_UPRESET2..5).
 * Ids 32..34 held the retired wavetable slots: an older archive's objects are skipped on restore.
 * Ids 40..64 are the sequence banks' objects (40 + s*5 + o = storage.c OBJ_PB0 + s*5 + o): store s (0..3 the project
 * slots A..D, 4 the live music), o 0..3 the eight sequences of track o, 4 the meta object.
 * Ids 65..69 are the stores' songs (65 + s = storage.c OBJ_SONG0 + s, so id 40 + k is OBJ_PB0 + k throughout). A meta
 * object restored drops its store's song: the archive's own follows it (a higher id), an older archive has none.
 */
static const uint8_t ED_BK_IDS[44] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13,
                                      40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54,
                                      55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69};
#define ED_BK_N ((uint32_t)sizeof ED_BK_IDS)
#define ED_BK_MAX ((uint32_t)sizeof proj_wire_u.raw)
#define ED_BK_RAW (proj_wire_u.raw)  /* reuse the existing serialized main-loop scratch */
_Static_assert(sizeof proj_wire_u.raw >= ST_PAYLOAD_SECTOR && sizeof proj_wire_u.raw >= sizeof(fm6_bank_t) &&
               sizeof proj_wire_u.raw >= sizeof(up_bank_t), "backup staging");
static persist_t ed_bk_settings __attribute__((section(".pool")));
static uint8_t ed_bk_valid, ed_bk_put, ed_bk_id, ed_bk_gen;
static uint32_t ed_bk_len, ed_bk_crc, ed_bk_pos, ed_bk_ms, ed_bk_usb;
static void ed_bk_u32(uint32_t n) { for (uint32_t i = 0; i < 5u; i++) ed_b((n >> (i * 7u)) & 127u); }
static uint32_t ed_bk_r32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 7 | (uint32_t)p[2] << 14 | (uint32_t)p[3] << 21 | (uint32_t)p[4] << 28;
}
static void ed_bk_pack(const uint8_t *p, uint32_t n)
{
    while (n) {
        uint32_t k = n > 7u ? 7u : n, mask = 0;
        for (uint32_t i = 0; i < k; i++) mask |= (uint32_t)(p[i] >> 7) << i;
        ed_b(mask);
        for (uint32_t i = 0; i < k; i++) ed_b(p[i]);
        p += k; n -= k;
    }
}
/* backup ids 6,7 = banks 0,1; 10..13 = banks 2..5. Returns 1 and fills *b / *obj. */
static int ed_bk_up(uint32_t id, uint32_t *b, uint32_t *obj)
{
    if (id == 6u || id == 7u) {
        *b = id - 6u;
        *obj = OBJ_UPRESET0 + *b;
        return 1;
    }
    if (id >= 10u && id <= 13u) {
        *b = id - 10u + 2u;
        *obj = OBJ_UPRESET2 + (id - 10u);
        return 1;
    }
    return 0;
}
/* Scratch for listing / GET of objects other than the runtime snapshot. ED_BK_RAW holds id 0 for the whole
 * LIST/GET window; loading saved projects or packing FM6 patches into it used to corrupt the snapshot CRC. */
#define ED_BK_SCRATCH (st_buf)
_Static_assert(ST_PAYLOAD_MAX >= sizeof(project_store_t) && ST_PAYLOAD_MAX >= ST_PAYLOAD_SECTOR, "backup scratch");
static const uint8_t *ed_bk_object(uint32_t id, uint32_t *len)
{
    uint32_t b, obj;
    *len = 0;
    if (id == 0u) { *len = sizeof(project_store_t); return ED_BK_RAW; }
    if (id == 1u) { *len = sizeof ed_bk_settings; return (const uint8_t *)&ed_bk_settings; }
    if (id >= 2u && id <= 5u) {                     /* 3.10: read the slot; there is no RAM wire copy */
        int n = 0;
        if (project_used(id - 2u))
            n = st_load(OBJ_PROJECT0 + id - 2u, ED_BK_SCRATCH, sizeof(project_store_t));
        if (n > 0)
            *len = (uint32_t)n;                     /* (its own length: earlier firmware's records are shorter) */
        return ED_BK_SCRATCH;
    }
    if (ed_bk_up(id, &b, &obj)) {
        (void)obj;
        if (up_bank[b].magic == UP_BANK_MAGIC) *len = sizeof up_bank[0];
        return (const uint8_t *)&up_bank[b];
    }
    if (id == 8u)                                   /* the retired FM6 patch bank: always empty */
        return ED_BK_SCRATCH;
    if (id == 9u) {                                 /* the user presets' FM6 patches (packed, one sector) */
        if (upf_valid(&upf)) {
            *len = upf_pack(ED_BK_SCRATCH, ST_PAYLOAD_SECTOR);
            if (!*len) *len = 0;
        }
        return ED_BK_SCRATCH;
    }
    if (id >= 40u) {                                /* a sequence bank's object or a song (OBJ_PB0 + id - 40) */
        int n = st_load(OBJ_PB0 + id - 40u, ED_BK_SCRATCH, PB_OBJ_MAX);
        if (n > 0) *len = (uint32_t)n;
        return ED_BK_SCRATCH;
    }
    return 0;
}
static uint32_t ed_bk_capture(void)
{
    if (ed_flash_stop()) return 3;
#if FELUCCA_FLASH
    if (pb_flush_live()) return 2;                  /* (ids 60..64, 69 as the music is now; before the pack: they share its RAM) */
#endif
    project_capture(&proj_scratch);
    if (!proj_pack((project_store_t *)ED_BK_RAW, &proj_scratch)) return 2;
    ed_bk_gen = ++proj_wire_gen;
#if FELUCCA_FLASH
    ed_bk_settings = persist_saved;                 /* fields absent from this build survive */
#else
    memset(&ed_bk_settings, 0, sizeof ed_bk_settings);
#endif
    settings_export(&ed_bk_settings);
    ed_bk_put = 0; ed_bk_valid = 1; ed_bk_usb = usb.resets;
    return 0;
}
static int ed_bk_panel_valid(const panel_t *p)
{
    uint32_t b = 0, e = 0;
    if (p->magic != PANEL_MAGIC) return 0;
    for (uint32_t i = 0; i < NB; i++) {
        if (p->btn[i] >= NB || (b & (1u << p->btn[i]))) return 0;
        b |= 1u << p->btn[i];
    }
    for (uint32_t i = 0; i < NE; i++) {
        if (p->enc[i] >= NE || (e & (1u << p->enc[i])) || (p->dir[i] != 1 && p->dir[i] != -1)) return 0;
        e |= 1u << p->enc[i];
    }
    return 1;
}
static uint32_t ed_bk_commit(void)
{
    uint8_t *raw = ED_BK_RAW;
    uint32_t obj, b;
    if (ed_bk_pos != ed_bk_len || st_crc32(raw, ed_bk_len) != ed_bk_crc) return 2;
    if (ed_bk_id == 0u || (ed_bk_id >= 2u && ed_bk_id <= 5u)) {
        if (ed_bk_len && !proj_import(&proj_scratch, raw, (int)ed_bk_len)) return 2;
        if (ed_bk_len) {                            /* an older format becomes FUN10 inside its ranges */
            proj_bound(&proj_scratch);
            if (!proj_pack((project_store_t *)raw, &proj_scratch)) return 2;
            ed_bk_len = sizeof(project_store_t);
        }
        if (ed_bk_id == 0u) {
            if (!ed_bk_len) return 2;
            return project_restore_runtime(&proj_scratch) ? 2u : 0u;
        }
        obj = OBJ_PROJECT0 + ed_bk_id - 2u;
    } else if (ed_bk_id == 1u) {
        const persist_t *p = (const persist_t *)raw;
        if (ed_bk_len != sizeof *p || (p->magic != PERSIST_MAGIC && p->magic != PERSIST_MAGIC_V4) ||
            !palette_stored_ok(p->palette) ||
            p->lowcut > 2u || !leds_stored_ok(p->zoom) || !hold_stored_ok(p->bold) || p->favorites.filter > 1u || !ed_bk_panel_valid(&p->panel)) return 2;
        obj = OBJ_SETTINGS;
    } else if (ed_bk_up(ed_bk_id, &b, &obj)) {
        const up_bank_t *p = (const up_bank_t *)raw;
        if (ed_bk_len && (ed_bk_len != sizeof *p || p->magic != UP_BANK_MAGIC ||
            p->rsize != sizeof(up_rec_t) || p->nslot != UP_PER_BANK)) return 2;
        /* Unknown record versions remain inert bytes, preserving future/older bank data. */
    } else if (ed_bk_id == 8u) {                    /* an older archive's FM6 bank: into the restored user presets */
        if (!ed_bk_len) return 0;
        if (ed_bk_len != sizeof(fm6_bank_t) || !fm6_bank_valid((const fm6_bank_t *)raw)) return 2;
        upf_migrate((const fm6_bank_t *)raw);
        sync_reload = 1; ui.force = 1;
        return upf_save() == 2 ? 4u : 0u;
    } else if (ed_bk_id == 9u) {                    /* the user presets' FM6 patches (0: none; packed or ver-1) */
        if (ed_bk_len && !upf_unpack(raw, ed_bk_len)) return 2;
        if (!ed_bk_len) upf_empty();
        sync_reload = 1; ui.force = 1;
        return upf_save() == 2 ? 4u : 0u;           /* (a failed write keeps the restored RAM copy) */
    } else if (ed_bk_id >= 40u) {                   /* a sequence bank's object (40 + s*5 + o) or a song (65 + s) */
#if FELUCCA_FLASH
        uint32_t k = ed_bk_id - 40u, song = k >= OBJ_PB_N;
        uint32_t s = song ? k - OBJ_PB_N : k / PB_NOBJ, o = song ? PB_SONG_O : k % PB_NOBJ;
        uint32_t gen = s == PB_LIVE ? pb_live_gen() : st_seq(OBJ_PROJECT0 + s);  /* (the store's commit) */
        if (ed_bk_len && !pb_object_ok(o, ed_bk_len)) return 2;
        if (o == PB_META_O && (!flash_ok ||
                               st_save_to(pb_obj(s, PB_SONG_O), raw, 0, pb_write_to(s, PB_SONG_O, gen), gen))) return 4;
        if (!ed_bk_len && o == PB_META_O)
            pb_store_drop(s);                       /* (size 0: no bank, as if never saved) */
        else if (!flash_ok || st_save_to(pb_obj(s, o), raw, ed_bk_len, pb_write_to(s, o, gen), gen)) return 4;
        if ((o == PB_META_O || o == PB_SONG_O) && s == PB_LIVE)
            (void)pb_store_load(PB_LIVE, pb_live_gen());   /* (the live record, id 0, is in RAM already) */
        sync_reload = 1; ui.force = 1;
        return 0;
#else
        return 1;
#endif
    } else return 1;
#if FELUCCA_FLASH
    if (!flash_ok || st_save(obj, raw, ed_bk_len)) return 4;
    if (ed_bk_id >= 2u && ed_bk_id <= 5u)
        pb_store_drop(ed_bk_id - 2u);           /* (the restored record's music: no bank of the slot it replaced) */
#else
    (void)obj;
#endif
    if (ed_bk_id >= 2u && ed_bk_id <= 5u) {
        if (proj_cur == ed_bk_id - 2u)
            proj_cur = PROJ_NO_SLOT;                     /* (another project there now: the music keeps its name) */
        proj_fetch(ed_bk_id - 2u);                       /* the summary from what was just written */
    } else if (ed_bk_id == 1u) {
        memcpy(&ed_bk_settings, raw, sizeof ed_bk_settings);
        settings_import(&ed_bk_settings, sizeof ed_bk_settings);
        panel_init(); settings_init(); palette_set(settings.palette);
#if FELUCCA_FLASH
        persist_saved = ed_bk_settings; persist_pending = 0;
#endif
    } else {
        memset(&up_bank[b], 0, sizeof up_bank[b]);
        if (ed_bk_len) memcpy(&up_bank[b], raw, ed_bk_len);
        up_bank_check(b, (int)ed_bk_len); up_gen++;
    }
    sync_reload = 1; ui.force = 1;
    return 0;
}
/* a project object's length: FUN21 (4864), FUN20 (4096), FUN10..FUN19 (3840), FUN9 (1.1), FUN8 (1.0.x), FUN7 */
static int proj_store_len(uint32_t len)
{
    return len == sizeof(project_store_t) || len == PROJ_STORE_V20 || len == PROJ_STORE_OLD || len == PROJ_STORE_V9 ||
           len == PROJ_STORE_V8 || len == PROJ_STORE_V7;
}
static uint32_t ed_bk_write(const uint8_t *a, uint32_t n)
{
    uint32_t b, obj;
    /* the arguments first: a malformed request never stops the transport */
    if (n < 2u || a[0] > 3u || (a[1] > 13u && (a[1] < 40u || a[1] > 69u))) return 1;
    if (a[0] == 0u) {
        if (n != 12u || a[6] > 15u || a[11] > 15u) return 1;
        uint32_t len = ed_bk_r32(a + 2);
        if (len > ED_BK_MAX || (a[1] == 0u && !proj_store_len(len)) ||
            (a[1] == 1u && len != sizeof(persist_t)) ||
            (a[1] >= 2u && a[1] <= 5u && len && !proj_store_len(len)) ||
            (ed_bk_up(a[1], &b, &obj) && len && len != sizeof(up_bank_t)) ||
            (a[1] == 8u && len && len != sizeof(fm6_bank_t)) ||
            (a[1] == 9u && len && len != UPF_VER1_SIZE && (len < UPF_HDR || len > ST_PAYLOAD_SECTOR)) ||
            (a[1] >= 40u && len > PB_OBJ_MAX)) return 1;
        if (ed_flash_stop()) return 3;
        ed_bk_valid = 0; ed_bk_put = 1; ed_bk_id = a[1]; ed_bk_len = len; ed_bk_gen = ++proj_wire_gen;
        ed_bk_crc = ed_bk_r32(a + 7); ed_bk_pos = 0;
        ed_bk_usb = usb.resets; ed_bk_ms = fm1_ms;
        return 0;
    }
    if (!ed_bk_put || ed_bk_id != a[1] || ed_bk_usb != usb.resets || fm1_ms - ed_bk_ms > 15000u ||
        ed_bk_gen != proj_wire_gen) {                 /* (a project save / load reused the staging RAM) */
        ed_bk_put = 0; return 5;
    }
    ed_bk_ms = fm1_ms;
    if (a[0] == 3u) { ed_bk_put = 0; return n == 2u ? 0u : 1u; }
    if (a[0] == 2u) {
        if (n != 2u) return 1;
        if (ed_flash_stop()) return 3;
        uint32_t rc = ed_bk_commit(); ed_bk_put = 0; return rc;
    }
    if (n < 9u || a[6] > 15u || ed_bk_r32(a + 2) != ed_bk_pos) return 1;
    uint32_t count = ed_unpack7(a + 7, n - 7u, ed_bk_buf, 256u);
    if (!count || count > ed_bk_len - ed_bk_pos) return 1;
    if (ed_flash_stop()) return 3;
    memcpy(ED_BK_RAW + ed_bk_pos, ed_bk_buf, count); ed_bk_pos += count;
    return 0;
}
static int ed_backup_handle(uint32_t cmd, const uint8_t *a, uint32_t n)
{
    if (cmd == ED_BACKUP_LIST) {
        uint32_t rc = n ? 1u : ed_bk_capture();
        ed_b(1); ed_b(rc); ed_b(rc ? 0u : ED_BK_N);
        if (!rc) for (uint32_t i = 0; i < ED_BK_N; i++) {
            uint32_t len;
            const uint8_t *p = ed_bk_object(ED_BK_IDS[i], &len);
            ed_b(ED_BK_IDS[i]); ed_bk_u32(len); ed_bk_u32(st_crc32(p, len));
            fm1_wdt_feed();
        }
        return 1;
    }
    if (cmd == ED_BACKUP_GET) {
        uint32_t len = 0, off = n >= 6u ? ed_bk_r32(a + 1) : 0u;
        uint32_t count = n == 8u ? (uint32_t)a[6] | (uint32_t)a[7] << 7 : 0u;
        const uint8_t *p = n ? ed_bk_object(a[0], &len) : 0;
        uint32_t rc = (!ed_bk_valid || ed_bk_usb != usb.resets || (n && !a[0] && ed_bk_gen != proj_wire_gen)) ? 5u : transport_busy() ? 3u :
            n != 8u || a[5] > 15u || !p || !count || count > 256u || off > len || count > len - off ? 1u : 0u;
        ed_b(n ? a[0] : 127u); ed_b(rc); ed_bk_u32(off); ed_b(rc ? 0u : count & 127u); ed_b(rc ? 0u : count >> 7);
        if (!rc) ed_bk_pack(p + off, count);
        return 1;
    }
    if (cmd == ED_BACKUP_PUT) {
        uint32_t rc = ed_bk_write(a, n);
        ed_b(n ? a[0] : 127u); ed_b(n >= 2u ? a[1] : 127u); ed_b(rc);
        return 1;
    }
    return 0;
}
