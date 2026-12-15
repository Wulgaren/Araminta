/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* Host test of the user preset record (firmware/src/upreset.c, -DUP_HOST part):
 * UP_PUT parsing, a bank round trip through storage.c on a simulated NOR,
 * bank / record version checks, map-by-count, the reserved pattern bytes, PHYS MODEL DRUM records -> the DRUM
 * engine, old version 5 records (UP_PUT's kind 1 and its high bits, a round trip). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define __attribute__(x)
#define UP_HOST 1
#include "../firmware/src/core.h"

static uint8_t nor[0x100000];
static int st_read(uint32_t off, void *dst, uint32_t n) { memcpy(dst, nor + off, n); return 0; }
static int st_erase(uint32_t off) { memset(nor + off, 0xFF, 4096); return 0; }
static int st_prog(uint32_t off, const void *src, uint32_t n)
{
    const uint8_t *s = src;
    uint32_t i;
    for (i = 0; i < n; i++)
        nor[off + i] &= s[i];
    return 0;
}
#include "../firmware/src/storage.c"
#include "../firmware/src/upreset.c"

static int check(const char *what, int ok)
{
    printf("%-46s %s\n", what, ok ? "ok" : "FAIL");
    return ok ? 0 : 1;
}

static uint32_t put_frame(uint8_t *a, uint32_t slot, uint32_t eng, const char *name, int32_t base)
{
    uint32_t n = 0, i;
    a[n++] = (uint8_t)slot;
    a[n++] = (uint8_t)eng;
    for (i = 0; name[i]; i++)
        a[n++] = (uint8_t)name[i];
    a[n++] = 0;
    for (i = 0; i < P_COUNT; i++) {
        uint32_t u = (uint32_t)(base + (int32_t)i + 8192);
        a[n++] = u & 127u;
        a[n++] = (u >> 7) & 127u;
    }
    for (i = 0; i < 16u; i++) {
        a[n++] = (uint8_t)(i % 3u ? 40u + i : 0u);  /* rests on 0, 3, 6 .. */
        a[n++] = (uint8_t)(i == 3u ? 4u : i % 3u ? 1u : 2u);   /* step 3: tie; slide on a rest drops */
    }
    return n;
}

int main(void)
{
    uint8_t a[640];
    up_rec_t r, got;
    uint32_t n, slot = 99, i;
    int bad = 0, len, ok;
    int16_t v[P_COUNT], def[P_COUNT];
    memset(nor, 0xFF, sizeof nor);

    n = put_frame(a, 5, 2, "Bass One", -40);
    bad += check("UP_PUT frame < 640 bytes", 5u + n + 1u < 640u);
    bad += check("UP_PUT parses", up_parse(a, n, &r, &slot) == 0 && slot == 5u && r.engine == 2u &&
                                      up_valid(&r) && !memcmp(r.name, "Bass One", 8) && !r.name[8]);
    ok = 1;
    for (i = 0; i < P_COUNT; i++)
        ok &= up_value(&r, i) == (int16_t)(-40 + (int32_t)i);
    bad += check("UP_PUT values (negative v14 too)", ok);
    bad += check("the 32 pattern bytes are reserved (zero), whatever the frame sends",
                 !r.note[0] && !r.flags[0] && !r.note[1] && !r.flags[1] && !r.note[3] && !r.flags[3]);
    bad += check("UP_PUT short frame -> args", up_parse(a, n - 1u, &r, &slot) == 1);
    {
        up_rec_t keep = r;
        ok = 1;
        for (i = 0; i < n; i++)
            ok &= up_parse(a, i, &r, &slot) == 1 && !memcmp(&r, &keep, sizeof r);
        bad += check("every short prefix rejected without record changes", ok);
        a[n] = 0;
        bad += check("short optional tail rejected", up_parse(a, n + 1u, &r, &slot) == 1 &&
                                                       !memcmp(&r, &keep, sizeof r));
    }
    n = put_frame(a, UP_SLOTS, 0, "X", 0);
    bad += check("UP_PUT slot past the banks -> args", up_parse(a, n, &r, &slot) == 1);
    n = put_frame(a, 32, 0, "BANK3", 0);
    bad += check("UP_PUT slot 32 (bank 2) ok", up_parse(a, n, &r, &slot) == 0 && slot == 32u);
    n = put_frame(a, 80, 0, "BANK6", 0);
    bad += check("UP_PUT slot 80 (bank 5) ok", up_parse(a, n, &r, &slot) == 0 && slot == 80u);
    n = put_frame(a, 0, NENGINES, "X", 0);
    bad += check("UP_PUT bad engine -> args", up_parse(a, n, &r, &slot) == 1);
    n = put_frame(a, 3, ENGI_DIGITAL, "OLD FM", 0);   /* (DIGITAL, retired: a record keeps it, its load is refused) */
    bad += check("UP_PUT engine 1 (DIGITAL): kept as it is", up_parse(a, n, &r, &slot) == 0 && slot == 3u &&
                                                        r.engine == ENGI_DIGITAL && up_valid(&r));
    up_migrate(&r);
    bad += check("  a bank read keeps it engine 1 (its values DIGITAL's)", r.engine == ENGI_DIGITAL && up_value(&r, P_E4) ==
                                                                       (int16_t)P_E4);
    n = put_frame(a, 0, 0, "", 0);
    bad += check("UP_PUT empty name -> args", up_parse(a, n, &r, &slot) == 1);
    n = put_frame(a, 0, 0, "THIRTEEN CHRS", 0);
    bad += check("UP_PUT 13-char name -> args", up_parse(a, n, &r, &slot) == 1);
    n = put_frame(a, 0, 0, "TWELVE CHARS", 0);
    bad += check("UP_PUT 12-char name ok", up_parse(a, n, &r, &slot) == 0 && !memcmp(r.name, "TWELVE CHARS", 12));
    {
        char nm[13];
        *up_rec(31) = r;
        memcpy(up_rec(31)->name, "Low case", 9);
        up_name(31, nm);
        bad += check("name shown upper case", !strcmp(nm, "LOW CASE"));
    }

    /* bank round trip through storage.c */
    n = put_frame(a, 17, 3, "Keys", 7);
    up_parse(a, n, &r, &slot);
    up_bank[1].magic = UP_BANK_MAGIC;
    up_bank[1].rsize = sizeof(up_rec_t);
    up_bank[1].nslot = UP_PER_BANK;
    *up_rec(17) = r;
    bad += check("bank fits one object", sizeof(up_bank_t) <= ST_PAYLOAD_MAX);
    bad += check("bank save", st_save(OBJ_UPRESET0 + 1, &up_bank[1], sizeof up_bank[1]) == 0);
    memset(up_bank, 0, sizeof up_bank);
    len = st_load(OBJ_UPRESET0 + 1, &up_bank[1], sizeof up_bank[1]);
    up_bank_check(1, len);
    got = *up_rec(17);
    bad += check("bank load: the record is back", up_used(17) && !memcmp(&got, &r, sizeof r));
    bad += check("other slots empty", !up_used(16) && !up_used(18) && !up_used(0));
    len = st_load(OBJ_UPRESET0, &up_bank[0], sizeof up_bank[0]);
    up_bank_check(0, len);
    bad += check("bank 0 never written -> empty", len < 0 && !up_used(0) && up_bank[0].magic == 0);
    bad += check("banks in 0xDC000..0xDFFFF", st_sector(OBJ_UPRESET0, 0) == 0xDC000u &&
                                                   st_sector(OBJ_UPRESET0 + 1, 1) == 0xDF000u &&
                                                   st_sector(OBJ_PROJECT0 + 3, 1) + 4096u <= 0xA0000u);
    bad += check("banks 2..4 single-copy at F5000..F7000", st_sector(OBJ_UPRESET2, 0) == 0xF5000u &&
                                                   st_sector(OBJ_UPRESET3, 0) == 0xF6000u &&
                                                   st_sector(OBJ_UPRESET4, 0) == 0xF7000u &&
                                                   st_sector(OBJ_UPRESET2, 1) == 0xF5000u);
    bad += check("bank 5 in the gap 0x95000..0x96FFF", st_sector(OBJ_UPRESET5, 0) == 0x95000u &&
                                                   st_sector(OBJ_UPRESET5, 1) == 0x96000u);
    up_bank[1].rsize = 190;                                 /* another record layout */
    up_bank_check(1, (int)sizeof up_bank[1]);
    bad += check("bank with another record size -> empty", !up_used(17));
    up_bank[1].magic = UP_BANK_MAGIC;
    up_bank[1].rsize = sizeof(up_rec_t);
    up_bank[1].nslot = UP_PER_BANK;
    *up_rec(17) = r;
    up_rec(17)->ver = UP_VER_GRID + 1u;
    bad += check("record with another version -> empty", !up_used(17));
    up_rec(17)->ver = UP_VER_GRID;
    bad += check("a version 3 record (a drum grid) is used", up_used(17));

    /* UP_PUT still takes the 16-step pattern and the kind bytes; the device ignores them (reserved) */
    {
        uint8_t g[640];
        uint32_t k, m = put_frame(g, 9, ENGI_DRUM, "My Beat", 0), at = m - 32u;
        for (k = 0; k < 16u; k++) {
            g[at + 2u * k] = (uint8_t)(k % 4u ? 0x08u : 0x09u);    /* HAT CL, the kick on the beats */
            g[at + 2u * k + 1u] = (uint8_t)(k == 0u ? 0x7Fu : 0u);  /* step 1: every lane's accent (one too many) */
        }
        g[m++] = 1;
        for (k = 0; k < 16u; k++)
            g[m++] = (uint8_t)(k == 2u ? 3u : k == 5u ? 2u : 0u);  /* step 3: BELL hit + accent; 6: an accent alone */
        ok = up_parse(g, m, &got, &slot) == 0 && slot == 9u && got.ver == UP_VER && up_valid(&got) &&
             got.engine == ENGI_DRUM && !got.note[0] && !got.flags[0] && !got.note[2] && !got.flags[2];
        bad += check("UP_PUT kind 1: parsed; the pattern bytes are reserved (zero)", ok);
        g[m - 17u] = 0;                                     /* kind 0: the same, its 32 bytes ignored */
        ok = up_parse(g, m, &got, &slot) == 0 && got.ver == UP_VER && !got.note[2] && !got.flags[0];
        bad += check("UP_PUT kind 0: parsed; the pattern bytes are reserved", ok);
        g[m - 17u] = 1;
        {
            up_rec_t keep = got;
            ok = up_parse(g, m - 1u, &got, &slot) == 1 && !memcmp(&got, &keep, sizeof got);
            bad += check("UP_PUT short grid rejected, record unchanged", ok);
            g[m - 17u] = 2;
            bad += check("UP_PUT unknown kind rejected", up_parse(g, m, &got, &slot) == 1 &&
                                                         !memcmp(&got, &keep, sizeof got));
            g[m - 17u] = 1;
            g[m] = CAT_N;                               /* (1.2: one byte more is the category, 0..CAT_N - 1) */
            g[m + 1u] = 0;
            bad += check("UP_PUT trailing byte rejected (no category; two bytes)", up_parse(g, m + 1u, &got, &slot) == 1 &&
                                                         up_parse(g, m + 2u, &got, &slot) == 1 &&
                                                         !memcmp(&got, &keep, sizeof got));
        }
        up_parse(g, m, &got, &slot);
        *up_rec(20) = got;
        st_save(OBJ_UPRESET0 + 1, &up_bank[1], sizeof up_bank[1]);
        memset(up_bank, 0, sizeof up_bank);
        up_bank_check(1, st_load(OBJ_UPRESET0 + 1, &up_bank[1], sizeof up_bank[1]));
        bad += check("a grid record: bank round trip", up_used(20) && !memcmp(up_rec(20), &got, sizeof got));
    }

    /* PHYS MODEL DRUM (before 1.0: records of versions 1..3) -> the DRUM engine, from flash; MODEL 4 of a version 4
     * record, or of one UP_PUT sends, is today's BOWED and stays */
    {
        static const int16_t OLD[8] = {4, 70, 80, 60, 50, 110, 100, 70}, NEW[8] = {2, 70, 80, 60, 50, 110, 1, 0};
        up_rec_t d = r, m = r, o = r, w = r;
        uint32_t k;
        d.engine = ENGI_PHYS;
        m.engine = ENGI_PHYS;                               /* MEMB: stays PHYS */
        o.engine = ENGI_PHYS;
        w.engine = ENGI_PHYS;                               /* BOWED: stays PHYS */
        d.ver = 2;
        d.np = UP_PMAX;
        o.ver = 3;
        o.np = 53;                                          /* an older layout: E0 at np - 8 */
        memset(d.p, 0, sizeof d.p);
        memset(o.p, 0, sizeof o.p);
        for (k = 0; k < 8u; k++) {
            up_set_value(&d, d.np - 8u + k, OLD[k]);
            up_set_value(&m, P_E0 + k, (int16_t)(k ? 9 : 2));
            up_set_value(&o, o.np - 8u + k, OLD[k]);
            up_set_value(&w, P_E0 + k, OLD[k]);
        }
        *up_rec(16) = d;
        *up_rec(17) = m;
        *up_rec(18) = o;
        *up_rec(22) = w;
        st_save(OBJ_UPRESET0 + 1, &up_bank[1], sizeof up_bank[1]);
        memset(up_bank, 0, sizeof up_bank);
        up_bank_check(1, st_load(OBJ_UPRESET0 + 1, &up_bank[1], sizeof up_bank[1]));
        ok = up_used(16) && up_rec(16)->engine == ENGI_DRUM && up_used(17) && up_rec(17)->engine == ENGI_PHYS &&
             !memcmp(up_rec(17)->p, m.p, sizeof m.p) && up_used(18) && up_rec(18)->engine == ENGI_DRUM;
        for (k = 0; k < 8u; k++)
            ok &= up_value(up_rec(16), d.np - 8u + k) == NEW[k] && up_value(up_rec(18), o.np - 8u + k) == NEW[k];
        bad += check("bank load: PHYS DRUM (versions < 4) -> DRUM engine, MEMB kept", ok);
        bad += check("bank load: a version 4 PHYS MODEL 4 (BOWED) stays PHYS", up_used(22) && !memcmp(up_rec(22), &w, sizeof w));
        n = put_frame(a, 3, ENGI_PHYS, "A bowed", 0);   /* (7 letters: the offsets below) */
        for (k = 0; k < 8u; k++) {                          /* E0..E7 of the frame: OLD */
            uint32_t at = 3u + 7u + 1u + 2u * (P_E0 + k), u = (uint32_t)(OLD[k] + 8192);
            a[at - 1u] = u & 127u;
            a[at] = (u >> 7) & 127u;
        }
        ok = up_parse(a, n, &got, &slot) == 0 && got.engine == ENGI_PHYS;
        for (k = 0; k < 8u; k++)
            ok &= up_value(&got, P_E0 + k) == OLD[k];
        bad += check("UP_PUT of PHYS MODEL 4 (BOWED) stays PHYS", ok);
        memset(up_rec(22), 0, sizeof *up_rec(22));
    }

    /* SAMPLE SET 4 (PERC, the GM kit, retired after 1.0.2) -> the DRUM engine with its default kit: from flash (an
     * older layout too), by UP_PUT; the rest of the sound; another SET (FLUTE) -> the PHYS preset */
    {
        static const int16_t KIT[8] = DRUM_KIT_E, FLUTE[8] = PHYS_E_FLUTE;
        up_rec_t d = r, m = r, o = r, before;
        uint32_t k;
        d.engine = m.engine = o.engine = ENGI_SAMPLE;
        o.np = P_COUNT - 2u;                                /* an older layout: E0 at np - 8 */
        for (k = 0; k < 8u; k++) {
            up_set_value(&d, P_E0 + k, (int16_t)(k ? 30 + k : SMP_SET_PERC));
            up_set_value(&m, P_E0 + k, (int16_t)(k ? 30 + k : 2));   /* FLUTE: the PHYS preset */
            up_set_value(&o, o.np - 8u + k, (int16_t)(k ? 30 + k : SMP_SET_PERC));
        }
        *up_rec(19) = d;
        *up_rec(20) = m;
        *up_rec(21) = o;
        st_save(OBJ_UPRESET0 + 1, &up_bank[1], sizeof up_bank[1]);
        memset(up_bank, 0, sizeof up_bank);
        up_bank_check(1, st_load(OBJ_UPRESET0 + 1, &up_bank[1], sizeof up_bank[1]));
        ok = up_used(19) && up_rec(19)->engine == ENGI_DRUM && up_used(20) && up_rec(20)->engine == ENGI_PHYS &&
             up_used(21) && up_rec(21)->engine == ENGI_DRUM &&
             !memcmp(up_rec(19)->note, d.note, sizeof d.note) && !memcmp(up_rec(19)->flags, d.flags, sizeof d.flags);
        for (k = 0; k < 8u; k++)
            ok &= up_value(up_rec(19), P_E0 + k) == KIT[k] &&
                  up_value(up_rec(20), P_E0 + k) == FLUTE[k] &&
                  up_value(up_rec(21), o.np - 8u + k) == KIT[k];
        for (k = 0; k < P_E0; k++)
            ok &= up_value(up_rec(19), k) == up_value(&d, k) &&
                  up_value(up_rec(20), k) == up_value(&m, k);
        bad += check("bank load: SAMPLE PERC -> DRUM kit, FLUTE -> PHYS", ok);
        before = *up_rec(19);
        up_migrate(up_rec(19));
        bad += check("  migrated again: as it is", !memcmp(up_rec(19), &before, sizeof before));
        n = put_frame(a, 3, ENGI_SAMPLE, "Old perc", 0);
        {
            uint32_t at = 3u + 8u + 1u + 2u * P_E0, u = (uint32_t)(SMP_SET_PERC + 8192);   /* E0 of the frame: SET 4 */
            a[at - 1u] = u & 127u;
            a[at] = (u >> 7) & 127u;
        }
        ok = up_parse(a, n, &got, &slot) == 0 && got.engine == ENGI_DRUM;
        for (k = 0; k < 8u; k++)
            ok &= up_value(&got, P_E0 + k) == KIT[k];
        bad += check("UP_PUT of SAMPLE PERC -> DRUM kit", ok);
    }

    /* map by count: a record from a build with 2 parameters fewer */
    for (i = 0; i < P_COUNT; i++)
        def[i] = (int16_t)(1000 + i);
    r.ver = UP_VER;
    r.np = P_COUNT - 2u;
    for (i = 0; i < r.np; i++)
        up_set_value(&r, i, (int16_t)i);
    up_params(&r, v, def);
    ok = 1;
    for (i = 0; i < P_E0; i++)
        ok &= v[i] == (i < P_E0 - 2u ? (int16_t)i : def[i]);
    for (i = 0; i < 8u; i++)
        ok &= v[P_E0 + i] == (int16_t)(P_E0 - 2u + i);
    bad += check("np < P_COUNT: mapped by count", ok);
    /* a record saved before the SLICER (P_COUNT 53, P_E0 45): the four SLICER parameters (just
     * before P_E0) take their defaults, everything else keeps its id */
    r.ver = 2;
    r.np = 53;
    for (i = 0; i < 53u; i++)
        r.p[i] = (int16_t)(2000 + i);
    up_params(&r, v, def);
    ok = P_SLCR == 45 && P_SLDEPTH + 1 == P_M1SRC && P_M4AMT + 1 == P_FM1_ATK && P_FM4_LEVEL + 1 == P_CHRD &&
         P_VOIC + 1 == P_LN0 && P_LN7 + 1 == P_LSYNC && P_SQNT + 1 == P_SPRD && P_SPRD + 1 == P_IORD &&
         P_IHMIX + 1 == P_FTYPE && P_ESYNC + 1 == P_E0 && P_E0 == 119 && P_COUNT == 127;
    for (i = 0; i < 45u; i++)
        ok &= v[i] == (i == P_CHOR ? (int16_t)(64 + 6 + (7 << 3))
                                    : r.engine == ENGI_ANALOG && (i == P_MORPH || i == P_DRIFT) ? 0   /* 3.5 */
                                    : (int16_t)(2000 + i)); /* CHO send -> FXPOS */
    for (i = P_SLCR; i < P_IORD; i++)
        ok &= v[i] == (r.engine == ENGI_ANALOG && (i == P_MORPH || i == P_DRIFT || i == P_WAVE2) ? 0 : def[i]);
    ok &= v[P_IORD] == (int16_t)IORD_DEF && v[P_IDMODE] == IDM_SOFT && v[P_IFTYPE] == IFT_LP &&
          !v[P_FTYPE] && !v[P_ESYNC];
    for (i = 0; i < 8u; i++)
        ok &= v[P_E0 + i] == (i == 7u && r.engine == ENGI_ANALOG ? 0 : (int16_t)(2000 + 45 + i));
    bad += check("old record (np 53): SLICER and matrix defaults, insert chain migrated, E0..E7 kept", ok);
    /* a record saved before the modulation matrix (P_COUNT 57, P_E0 49): the twelve matrix parameters (just
     * before P_E0) take their defaults (every slot OFF), the SLICER and everything else keep their ids */
    r.np = 57;
    for (i = 0; i < 57u; i++)
        r.p[i] = (int16_t)(3000 + i);
    up_params(&r, v, def);
    ok = 1;
    for (i = 0; i < 49u; i++)
        ok &= v[i] == (i == P_CHOR ? (int16_t)(64 + 6 + (7 << 3))
                                    : r.engine == ENGI_ANALOG && (i == P_MORPH || i == P_DRIFT) ? 0
                                    : (int16_t)(3000 + i));
    for (i = P_M1SRC; i <= P_M4AMT; i++)
        ok &= v[i] == def[i];
    for (i = 0; i < 8u; i++)
        ok &= v[P_E0 + i] == (i == 7u && r.engine == ENGI_ANALOG ? 0 : (int16_t)(3000 + 49 + i));
    bad += check("old record (np 57): SLICER kept, matrix defaults, E0..E7 kept", ok);
    /* records of versions 4 (packed bytes) and 5 (a drum grid) saved before the DRUM lane levels (1.0.x: P_COUNT 91,
     * P_E0 83), before the chord keys (89, P_E0 81) and before the FM operator ENVs (69, P_E0 61): their engine
     * values land on today's E0..E7 (91..98), the lane levels (100 %) and the chord keys their defaults (OFF, CLOSE), the
     * operator parameters too for 69 */
    {
        static const uint8_t VERS[2] = {UP_VER, UP_VER_GRID}, NPS[3] = {91, 89, 69};
        uint32_t a, b;
        ok = 1;
        for (a = 0; a < 2u; a++)
            for (b = 0; b < 3u; b++) {
                uint32_t np = NPS[b];
                up_rec_t o;
                memset(&o, 0, sizeof o);
                o.used = UP_USED; o.ver = VERS[a]; o.engine = 1; o.np = (uint8_t)np;
                memcpy(o.name, "OLD", 3);
                for (i = 0; i < np; i++)
                    up_set_value(&o, i, (int16_t)(i % 100u - 30));
                ok &= up_valid(&o);
                up_params(&o, v, def);
                for (i = 0; i < np - 8u; i++)
                    ok &= v[i] == (i == P_CHOR ? (int16_t)(64 + 6 + (7 << 3)) : (int16_t)(i % 100u - 30));
                for (i = np - 8u; i < P_IORD; i++)
                    ok &= v[i] == def[i];
                ok &= v[P_IORD] == (int16_t)IORD_DEF && v[P_IDMODE] == IDM_SOFT &&
                      v[P_IFTYPE] == IFT_LP && !v[P_FTYPE] && !v[P_ESYNC];
                for (i = 0; i < 8u; i++)
                    ok &= v[P_E0 + i] == (int16_t)((np - 8u + i) % 100u - 30);
            }
        bad += check("v4 / v5 records of 91, 89 and 69 parameters: E0..E7 at P_E0, insert chain migrated", ok);
    }
    r.ver = UP_VER;
    r.np = P_COUNT;
    for (i = 0; i < P_COUNT; i++)
        up_set_value(&r, i, (int16_t)i);
    up_params(&r, v, def);
    ok = 1;
    for (i = 0; i < P_COUNT; i++)
        ok &= v[i] == (int16_t)i;
    bad += check("np == P_COUNT: as stored", ok);
    {   /* Loading a stored sound and receiving one from the editor keep the same OTT DEPTH. */
        up_rec_t o;
        uint8_t fr[640];
        uint32_t m, at;
        memset(&o, 0, sizeof o);
        o.used = UP_USED; o.ver = UP_VER; o.engine = ENGI_ANALOG; o.np = P_COUNT;
        memcpy(o.name, "OTT", 3);
        memset(def, 0, sizeof def);
        up_set_value(&o, P_IDMODE, IDM_OTT);
        up_set_value(&o, P_DIST, 127);
        up_params(&o, v, def);
        ok = v[P_DIST] == 127;
        up_set_value(&o, P_DIST, 64);
        up_params(&o, v, def);
        bad += check("stored OTT presets retain DEPTH 127 and 64", ok && v[P_DIST] == 64);
        m = put_frame(fr, 3, ENGI_ANALOG, "EDGE", 0);
        at = 2u + 5u;
        fr[at + 2u * P_IDMODE] = (uint8_t)((IDM_OTT + 8192) & 127u);
        fr[at + 2u * P_IDMODE + 1u] = (uint8_t)(((IDM_OTT + 8192) >> 7) & 127u);
        fr[at + 2u * P_DIST] = (uint8_t)((127 + 8192) & 127u);
        fr[at + 2u * P_DIST + 1u] = (uint8_t)(((127 + 8192) >> 7) & 127u);
        ok = up_parse(fr, m, &got, &slot) == 0;
        up_params(&got, v, def);
        bad += check("UP_PUT retains OTT DEPTH", ok && v[P_IDMODE] == IDM_OTT && v[P_DIST] == 127);
    }
    {   /* DIST MODE is SQUASH first since 6.1: a record without UP_DSQ holds SOFT .. SQUASH at 0..5 */
        up_rec_t o;
        memset(&o, 0, sizeof o);
        o.used = UP_USED; o.ver = UP_VER; o.engine = ENGI_ANALOG; o.np = P_COUNT;
        memcpy(o.name, "DMODE", 5);
        memset(def, 0, sizeof def);
        up_set_value(&o, P_IDMODE, 4);                 /* FUZZ of before, OTT now */
        up_params(&o, v, def);
        ok = v[P_IDMODE] == IDM_OTT;
        up_set_value(&o, P_IDMODE, 5);                 /* SQUASH of before */
        up_params(&o, v, def);
        ok &= v[P_IDMODE] == IDM_SQUASH;
        up_mark_dsq(&o);
        up_set_value(&o, P_IDMODE, IDM_FUZZ);
        up_params(&o, v, def);
        bad += check("user presets: DIST MODE of before maps to SQUASH first; a marked record loads as stored",
                     ok && v[P_IDMODE] == IDM_FUZZ);
    }
    {   /* Felucca 1.5 user preset (np 111, ver 4): INSERT at 96..100 as one biased byte each.
         * Must not decode index 96 as today's 2-byte P_IORD (that lives only at np > 111). */
        up_rec_t o;
        memset(&o, 0, sizeof o);
        o.used = UP_USED; o.ver = UP_VER; o.engine = 0; o.np = 111;
        memcpy(o.name, "INS15", 5);
        for (i = 0; i < 111u; i++)
            o.packed[i] = 64;                          /* zeros as 1.5 wrote them */
        o.packed[P_DIST] = (uint8_t)(70 + 64);
        o.packed[96] = (uint8_t)(5 + 64);              /* IT_CRUSH */
        o.packed[97] = (uint8_t)(40 + 64);
        o.packed[98] = (uint8_t)(50 + 64);
        o.packed[99] = (uint8_t)(60 + 64);
        o.packed[100] = (uint8_t)(110 + 64);
        o.packed[101] = (uint8_t)(2 + 64);             /* HP */
        o.packed[102] = (uint8_t)(1 + 64);             /* ESYNC */
        for (i = 0; i < 8u; i++)
            o.packed[103 + i] = (uint8_t)(20 + i + 64);
        bad += check("1.5 preset (np 111): valid as packed INSERT bytes", up_valid(&o));
        bad += check("1.5 preset: index 96 is TYPE 5, not a 2-byte IORD", up_value(&o, 96) == 5);
        memset(def, 0, sizeof def);
        up_params(&o, v, def);
        bad += check("1.5 preset: CRUSH INSERT migrates into the chain",
                     v[P_ICBITS] == 40 && v[P_ICRATE] == 50 && v[P_ICLPF] == 60 && v[P_ICMIX] == 110 &&
                     v[P_DIST] == 70 && v[P_IDMIX] == 127 && v[P_FTYPE] == 2 && v[P_ESYNC] == 1 &&
                     v[P_E0] == 20 && v[P_E7] == 0 && v[P_WAVE2] == 0);
        o.packed[96] = (uint8_t)(0 + 64);              /* TYPE OFF */
        up_params(&o, v, def);
        bad += check("1.5 preset: INSERT TYPE OFF stays dry",
                     v[P_ICMIX] == 0 && v[P_IPMIX] == 0 && v[P_ILMIX] == 0 && v[P_IHMIX] == 0);
    }

    {   /* 1.2 (Discussion #90): the category, the record's last byte (UP_CAT_AT), outside its values; UP_PUT's optional
         * last byte; through a bank's flash round trip; a record of before reads its engine's; versions 2 / 3 converted */
        n = put_frame(a, 17, 0, "CAT", 0);
        a[n++] = 0;
        for (i = 0; i < 16u; i++) a[n++] = 0;
        a[n++] = CAT_KEYS;
        ok = !up_parse(a, n, &r, &slot) && up_cat_of(&r) == CAT_KEYS && UP_CAT_AT >= P_COUNT && r.np == P_COUNT;
        a[n - 1u] = CAT_N;
        ok &= up_parse(a, n, &got, &slot) == 1;
        n = put_frame(a, 17, ENGI_DRUM, "KIT", 0);
        ok &= !up_parse(a, n, &got, &slot) && up_cat_of(&got) == CAT_DRUM &&
              !(got.packed[UP_CAT_AT] & 0x7Fu) && (got.packed[UP_CAT_AT] & UP_OSC2);
        bad += check("category: UP_PUT's last byte, none = the engine's", ok);
        memset(&up_bank[1], 0, sizeof up_bank[1]);
        up_bank[1].magic = UP_BANK_MAGIC; up_bank[1].rsize = sizeof(up_rec_t); up_bank[1].nslot = UP_PER_BANK;
        up_bank[1].r[1] = r;
        st_save(OBJ_UPRESET0 + 1, &up_bank[1], sizeof up_bank[1]);
        memset(&up_bank[1], 0, sizeof up_bank[1]);
        up_bank_check(1, st_load(OBJ_UPRESET0 + 1, &up_bank[1], sizeof up_bank[1]));
        bad += check("category: kept through the bank on flash", up_used(17) && up_cat_of(up_rec(17)) == CAT_KEYS);
        memset(&r, 0, sizeof r);
        r.used = UP_USED; r.ver = 3; r.engine = ENGI_DRUM; r.np = 60;
        memcpy(r.name, "GRID", 4);
        for (i = 0; i < 60u; i++) r.p[i] = (int16_t)(i * 3u) - 64;
        r.note[0] = 0x81; r.flags[0] = 0x80;
        got = r;
        up_set_cat(&got, CAT_FX);
        ok = got.ver == UP_VER_GRID && up_cat_of(&got) == CAT_FX && got.note[0] == 0x81 && up_valid(&got);
        for (i = 0; i < 60u; i++) ok &= up_value(&got, i) == r.p[i];
        r.p[7] = 200;                                   /* a value a byte cannot hold: stays version 3, no category */
        got = r;
        up_set_cat(&got, CAT_FX);
        bad += check("category: a version 3 grid -> 5 with it, values kept; one that cannot be packed keeps none",
                     ok && got.ver == 3u && up_cat_of(&got) == CAT_DRUM && !memcmp(&got, &r, sizeof r));
    }
    {   /* SAMPLE / GRAIN records migrate to the target PHYS preset; SLICE / NOISE stay as stored */
        static const int16_t PIANO[8] = PHYS_E_PIANO, FLUTE[8] = PHYS_E_FLUTE, SAX[8] = PHYS_E_SAX;
        uint8_t a[512]; uint32_t n, slot, k, at, u; up_rec_t r;
        n = put_frame(a, 4, ENGI_GRAIN, "Old grain", 0);      /* SRC 0: PIANO */
        ok = up_parse(a, n, &r, &slot) == 0 && r.engine == ENGI_PHYS && up_valid(&r);
        for (k = 0; k < 8u; k++)
            ok &= up_value(&r, P_E0 + k) == PIANO[k];
        for (k = 0; k < P_E0; k++)
            ok &= up_value(&r, k) == (int16_t)k;
        bad += check("UP_PUT GRAIN PIANO -> PHYS PIANO", ok);
        n = put_frame(a, 2, ENGI_SAMPLE, "Old flute", 0);    /* SAMPLE SET 2: FLUTE */
        at = 4u + 9u + 2u * P_E0;
        u = 2u + 8192u;
        a[at - 1u] = u & 127u;
        a[at] = (u >> 7) & 127u;
        ok = up_parse(a, n, &r, &slot) == 0 && r.engine == ENGI_PHYS && up_valid(&r);
        for (k = 0; k < 8u; k++)
            ok &= up_value(&r, P_E0 + k) == FLUTE[k];
        for (k = 0; k < P_E0; k++)
            ok &= up_value(&r, k) == (int16_t)k;
        bad += check("UP_PUT SAMPLE FLUTE -> PHYS FLUTE", ok);
        n = put_frame(a, 3, ENGI_GRAIN, "Old sax", 0);       /* GRAIN SRC 3: SAX */
        at = 4u + 7u + 2u * P_E0;
        u = 3u + 8192u;
        a[at - 1u] = u & 127u;
        a[at] = (u >> 7) & 127u;
        ok = up_parse(a, n, &r, &slot) == 0 && r.engine == ENGI_PHYS && up_valid(&r);
        for (k = 0; k < 8u; k++)
            ok &= up_value(&r, P_E0 + k) == SAX[k];
        for (k = 0; k < P_E0; k++)
            ok &= up_value(&r, k) == (int16_t)k;
        bad += check("UP_PUT GRAIN SAX -> PHYS SAX", ok);
        n = put_frame(a, 5, ENGI_NOISE, "Old noise", 0);
        bad += check("UP_PUT NOISE: kept as stored", up_parse(a, n, &r, &slot) == 0 && r.engine == ENGI_NOISE);
        n = put_frame(a, 6, ENGI_SLICE, "Old slice", 0);
        bad += check("UP_PUT SLICE: kept as stored", up_parse(a, n, &r, &slot) == 0 && r.engine == ENGI_SLICE);
    }
    printf("%s\n", bad ? "USER PRESET TEST FAILED" : "user preset test passed");
    return bad != 0;
}
