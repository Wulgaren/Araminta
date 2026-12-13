/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* The song (the SONG page): up to ARR_SEC sections, played top to bottom, then from section 1 again. A section holds per
 * track a list of up to ARR_ENT entries, played left to right: entry e < 8 is sequence e + 1 (it plays once, its
 * own steps), entry e >= 8 a pause of 1, 2, 3, 4, 5, 8, 16 or 32 steps. An empty list is a silent track.
 * There is always at least one section: new music has the default song (arr_default), one section where each track
 * plays its sequence. The store of a project or of the live music keeps it as its own object (patbank_store.c PB_SONG_O),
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

/* one section, track t playing sequence cur[t] */
static void arr_default(const uint8_t *cur)
{
    uint32_t t;
    memset(&arr, 0, sizeof arr);
    arr.nsec = 1;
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

/* w (n bytes) -> the song; 0 when it does not parse (the song is left as it was) */
static int arr_get(const uint8_t *w, uint32_t n)
{
    if (!arr_wire_ok(w, n))
        return 0;
    memset(&arr, 0, sizeof arr);
    arr.nsec = w[3];
    memcpy(arr.sec, w + ARR_HDR, n - ARR_HDR);
    return 1;
}
