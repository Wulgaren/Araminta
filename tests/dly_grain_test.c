/* SPDX-License-Identifier: GPL-3.0-only */
/* The delay's GRAIN mode (song.g[G_DGRAIN], fx.c dly_grain): the line is written as the echo path writes it, without
 * feedback, and a pool of grains reads it back at fixed distances behind the head. SIZE sets the grain's length, DENS
 * how often one starts, SPRD the spread of the read point around 300 ms. The tone is a fixed low-pass, so a lone
 * impulse comes back as a short filtered blip (its one-pole's tail included) and nothing else; the deepest read point
 * is 300 ms +- SPRD / 2, so an impulse is never heard later than 26460 samples after it; with no feedback the line
 * empties itself; a loud square stays in range; and leaving the mode hands the delay back to the echo path.
 * Run by tests/run_tests.sh. */
#define main hostsim_main
#include "hostsim.c"
#undef main

#include <stdio.h>
#include <string.h>

static int fails;
static int32_t in[CTL], out[CTL];

static uint32_t buf_nonzero(void)
{
    uint32_t i, nz = 0;
    for (i = 0; i < DLY_LEN; i++)
        nz += dly_buf[i] != 0;
    return nz;
}

/* a GRAIN run from a clean line (host_tracks_init, the line and the echo state, the grain pool) */
static void grain_start(int size, int dens, int sprd)
{
    host_tracks_init();
    memset(dly_buf, 0, sizeof dly_buf);
    memset(&fx, 0, sizeof fx);
    dly_free = 0;
    dly_grain_clear();
    dg_on = 0;
    dg_rng = 0;
    song.g[G_DGRAIN] = 1;
    song.g[G_DGSIZE] = (int16_t)size;
    song.g[G_DGDENS] = (int16_t)dens;
    song.g[G_DGSPRD] = (int16_t)sprd;
}

/* blocks of silence, from the current state */
static void silence(uint32_t nb)
{
    uint32_t b, i;
    for (b = 0; b < nb; b++) {
        for (i = 0; i < CTL; i++)
            in[i] = 0;
        AUDIO_FAR(dly_process_late)(in, out, CTL, 32768, 0);
    }
}

/* One impulse of 12000 in block 0's first sample, then a second of silence. Its grains all read at DG_CENTRE, so the
 * impulse comes back at exactly `at`: nothing before it, the blip and the one-pole's short tail at it (the line is
 * empty again after it, so the tail is all the fixed tone adds), exact zeros after. */
static void impulse_case(uint32_t late, uint32_t at)
{
    uint32_t b, i, nb = 1u * (uint32_t)FS / CTL, first = 0xFFFFFFFFu, last = 0;
    grain_start(64, 127, 0);
    for (b = 0; b < nb; b++) {
        for (i = 0; i < CTL; i++)
            in[i] = b == 0u && i == 0u ? 12000 : 0;
        AUDIO_FAR(dly_process_late)(in, out, CTL, 32768, late);
        for (i = 0; i < CTL; i++) {
            if (out[i]) {
                uint32_t t = b * CTL + i;
                if (first == 0xFFFFFFFFu)
                    first = t;
                last = t;
            }
        }
    }
    if (first == 0xFFFFFFFFu || first < at - 1u || first > at + 1u) {
        printf("FAIL GRAIN late %u: the impulse comes back at %d, not %u\n", (unsigned)late,
               first == 0xFFFFFFFFu ? -1 : (int)first, (unsigned)at);
        fails++;
    } else if (last > at + 64u) {
        printf("FAIL GRAIN late %u: output at %u, past the one-pole's tail at %u\n", (unsigned)late,
               (unsigned)last, (unsigned)(at + 64u));
        fails++;
    }
}

/* SPRD at its top: a 2 s train of impulses every 100 ms. A grain reads at most DG_CENTRE + 26460 / 2 behind the
 * head, so no output may follow the last impulse by more than 26461 samples, and the grains' random distances put
 * the blips at more than one offset from the train. */
#define TRAIN_IV 4410u                          /* 100 ms */
static void train_case(void)
{
    static uint32_t seen[512];
    uint32_t b, i, nb = (2u * (uint32_t)FS + 26461u + 4096u) / CTL, nseen = 0, last_imp = 0;
    grain_start(20, 127, 127);
    for (b = 0; b < nb; b++) {
        for (i = 0; i < CTL; i++) {
            uint32_t t = b * CTL + i;
            in[i] = t < 2u * (uint32_t)FS && t % TRAIN_IV == 0u ? 12000 : 0;
            if (in[i])
                last_imp = t;
        }
        AUDIO_FAR(dly_process_late)(in, out, CTL, 32768, 0);
        for (i = 0; i < CTL; i++) {
            uint32_t t = b * CTL + i, d, k, an;
            if (!out[i])
                continue;
            /* the last impulse an output at t can come from: the train's, or its last one once it stopped */
            d = t - (t < 2u * (uint32_t)FS ? (t / TRAIN_IV) * TRAIN_IV : last_imp);
            if (t >= 2u * (uint32_t)FS && d > 26461u) {
                printf("FAIL GRAIN SPRD: output at %u, %u samples after the last impulse\n", (unsigned)t, (unsigned)d);
                fails++;
            }
            an = i && out[i - 1u] ? 0u : 1u;    /* the blip's first sample */
            if (!an)
                continue;
            for (k = 0; k < nseen && seen[k] != d; k++) {}
            if (k == nseen && nseen < 512u)
                seen[nseen++] = d;
        }
    }
    if (nseen < 2u) {
        printf("FAIL GRAIN SPRD: the impulses come back at %u distinct delays\n", (unsigned)nseen);
        fails++;
    }
}

/* no feedback: the line empties itself and the output is exact zeros again */
static void empty_case(void)
{
    uint32_t b, i, nb = (DLY_LEN + 20000u) / CTL, nz = 0;
    grain_start(64, 127, 30);
    for (b = 0; b < nb; b++) {
        for (i = 0; i < CTL; i++)
            in[i] = b == 0u && i == 0u ? 12000 : 0;
        AUDIO_FAR(dly_process_late)(in, out, CTL, 32768, 0);
        for (i = 0; i < CTL; i++)
            if (out[i] && b * CTL + i >= DLY_LEN + 1024u)
                nz++;
    }
    if (buf_nonzero() || nz) {
        printf("FAIL GRAIN no feedback: %u line samples, %u output samples not zero\n",
               (unsigned)buf_nonzero(), (unsigned)nz);
        fails++;
    }
}

/* a full-scale square at the densest, longest grains comes back as sound */
static void loud_case(void)
{
    uint32_t b, i, nb = 2u * (uint32_t)FS / CTL, nz = 0;
    grain_start(127, 127, 64);
    for (b = 0; b < nb; b++) {
        for (i = 0; i < CTL; i++) {
            uint32_t t = b * CTL + i;
            in[i] = (t / 50u) & 1u ? 30000 : -30000;
        }
        AUDIO_FAR(dly_process_late)(in, out, CTL, 32768, 0);
        for (i = 0; i < CTL; i++) {
            if (out[i])
                nz++;
        }
    }
    if (!nz) {
        printf("FAIL GRAIN loud: a square comes back silent\n");
        fails++;
    }
}

/* G_DGRAIN back to 0: the echo path snaps its tap (GRAIN leaves dly_free 0) and the impulse comes back at the
 * line's TIME */
static void back_case(void)
{
    uint32_t b, i, nb, dl, first = 0xFFFFFFFFu;
    grain_start(64, 127, 30);
    silence(4u);
    song.g[G_DGRAIN] = 0;
    song.g[G_DTIME] = GP[G_DTIME].def;
    song.g[G_DFDBK] = GP[G_DFDBK].def;
    song.g[G_DCOLOR] = GP[G_DCOLOR].def;
    dl = AUDIO_FAR(delay_samples)();
    nb = (dl + (uint32_t)FS) / CTL;
    for (b = 0; b < nb; b++) {
        for (i = 0; i < CTL; i++)
            in[i] = b == 0u && i == 0u ? 12000 : 0;
        AUDIO_FAR(dly_process_late)(in, out, CTL, 32768, 0);
        for (i = 0; i < CTL; i++)
            if (out[i] && first == 0xFFFFFFFFu)
                first = b * CTL + i;
    }
    if (first == 0xFFFFFFFFu || first < dl - 1u || first > dl + 1u) {
        printf("FAIL GRAIN -> echo: the impulse comes back at %d, not %u (TIME %u)\n",
               first == 0xFFFFFFFFu ? -1 : (int)first, (unsigned)dl, (unsigned)dl);
        fails++;
    }
}

int main(void)
{
    impulse_case(0, 13230u);
    impulse_case(CTL, 13230u - CTL);
    train_case();
    empty_case();
    loud_case();
    back_case();
    if (fails) {
        printf("%d GRAIN mode cases failed\n", fails);
        return 1;
    }
    printf("GRAIN delay: SIZE / DENS / SPRD, no feedback, bounded, and the echo path returns\n");
    return 0;
}
