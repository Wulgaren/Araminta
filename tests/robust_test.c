/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* Robustness against damaged or crafted stored data and editor requests (the 1.0.4 audit's items 5-10): the real
 * C paths of the editor build (editor_test.c is the base: hostsim, stubs, RAM flash).
 *   user slots          a crafted wavetable header is bounded; an old FSMP sample slot reads as empty
 *   projects            an engine number past the last refused (every format, and a RAM restore); a retained
 *                       older-format RAM slot bounded as one from flash
 *   user presets        a bank from flash or a backup: each record's pattern inside its fields
 *   editor              a malformed SMP_END / BACKUP_PUT does not stop the transport */
#define EDITOR_TEST_NO_MAIN 1
#include "editor_test.c"

static int user_slots(void)
{
    int bad = 0;
    smp_wt_hdr_t *w;
    reset(); memset(host_samples, 0, sizeof host_samples);
    /* an old FSMP sample slot is not a wavetable: it reads as empty and the slot is free */
    memcpy(host_samples[0], "FSMP", 4);
    bad += check("a crafted FSMP slot reads as empty (no wavetable, slot free)",
                 !smp_wt_ok((const smp_wt_hdr_t *)host_samples[0]) && !smp_slot_used(0));
    /* a crafted FWT1 header with an impossible geometry is refused */
    w = (smp_wt_hdr_t *)host_samples[1];
    memset(w, 0, sizeof *w);
    w->magic = SMP_WT_MAGIC; w->version = SMP_WT_VERSION; w->frames = 16u;
    w->base_log2 = 10u; w->mip_last_log2 = 3u;
    w->data_len = 1u;                            /* not frames * stride * 2 */
    bad += check("a crafted FWT1 header with a bad length is refused", !smp_wt_ok(w));
    w->data_len = w->frames * smp_wt_stride(w) * 2u;
    bad += check("the same header with the right length is a wavetable", smp_wt_ok(w) && smp_slot_used(1));
    w->frames = 65u;
    bad += check("more than 64 frames is refused", !smp_wt_ok(w));
    return bad;
}

static int projects(void)
{
    static project_t p, q;
    static project_store_t st;
    int bad = 0;
    uint32_t pos, sum, e0;
    reset();
    project_capture(&p);
    bad += check("a captured project packs and imports", proj_pack(&st, &p) && proj_import(&q, &st, PROJ_STORE_SIZE));
    pos = 68u + st.raw[66] + (st.raw[66] > 111u ? 1u : 0u); /* track 1 engine (+1 when P_IORD is 2 bytes) */
    for (e0 = NENGINES; e0 < 256u; e0 += 37u) {
        st.raw[pos] = (uint8_t)e0;
        sum = proj_hash(st.raw, PROJ_STORE_SIZE - 4u);
        memcpy(st.raw + PROJ_STORE_SIZE - 4u, &sum, 4);
        if (proj_import(&q, &st, PROJ_STORE_SIZE)) break;
    }
    bad += check("FUN8 with an engine past the last (a valid hash) is not a project", e0 >= 256u);
    p.t[1].engine = 200; p.sum = proj_sum(&p);              /* a RAM project_t (valid magic, size and sum) */
    e0 = trk[1].eng_req;
    bad += check("restoring a project with an engine past the last is refused, nothing changes",
                 project_restore_runtime(&p) == 1 && trk[1].eng_req == e0);
    return bad;
}

static int user_presets(void)
{
    int bad = 0;
    up_bank_t *bk = &up_bank[0];
    up_rec_t *r;
    reset();
    memset(bk, 0, sizeof *bk);
    bk->magic = UP_BANK_MAGIC; bk->rsize = sizeof(up_rec_t); bk->nslot = UP_PER_BANK;
    r = &bk->r[0];                                          /* reserved pattern bytes holding anything */
    r->used = UP_USED; r->ver = 2; r->engine = 0; r->np = 8; r->name[0] = 'A';
    r->note[3] = 200; r->flags[3] = 0x43;
    r->note[4] = 0; r->flags[4] = 0x03;                     /* a rest with flags */
    r = &bk->r[1];                                          /* an old drum grid record */
    r->used = UP_USED; r->ver = UP_VER_GRID; r->engine = ENGI_DRUM; r->np = 8; r->name[0] = 'G';
    r->note[0] = 0x05; r->flags[0] = 0xFF;
    up_bank_check(0, sizeof *bk);
    bad += check("a bank from flash: a record's reserved pattern bytes come back zero, whatever it held",
                 up_used(0) && !bk->r[0].note[3] && !bk->r[0].flags[3] && !bk->r[0].note[4] && !bk->r[0].flags[4]);
    bad += check("a bank from flash: a drum grid record is used too, its bytes zero", up_used(1) && !bk->r[1].note[0] &&
                 !bk->r[1].flags[0]);
    return bad;
}

static int stop_after_checks(void)
{
    int bad = 0;
    uint8_t a[16] = {0};
    reset();
    song.playing = 1; host_progress = 1;                    /* the transport runs and could be stopped */
    a[0] = 0; a[1] = 1; a[2] = 2;
    request(ED_SMP_END, a, 3);                              /* a header far too short */
    bad += check("a malformed SMP_END is refused without stopping the transport", host_wire[6] == 1 && song.playing);
    a[0] = 0; a[1] = 2;
    request(ED_BACKUP_PUT, a, 2);                           /* BEGIN without its arguments */
    bad += check("a malformed BACKUP_PUT is refused without stopping the transport", host_wire[7] == 1 && song.playing);
    a[0] = 1; a[1] = 2;
    request(ED_BACKUP_PUT, a, 9);                           /* data with no session */
    bad += check("BACKUP_PUT data without a session: refused, the transport runs", host_wire[7] == 5 && song.playing);
    song.playing = 0;
    return bad;
}

int main(void)
{
    int bad = user_slots() + projects() + user_presets() + stop_after_checks();
    printf("%s\n", bad ? "ROBUSTNESS TEST FAILED" : "robustness test passed");
    return bad != 0;
}
