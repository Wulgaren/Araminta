/* SPDX-License-Identifier: GPL-3.0-only */
/* Render the solo-violin reference phrase through the PHYS engine (hostsim), for the VIOLA
 * comparison in docs/viola-solo/README.md:
 *   note 64 vel 100 at 0 s, note 65 vel 100 at 3.12 s, off 64 at 3.14 s, off 65 at 7.20 s,
 *   render 9 s. Events land on the CTL block that contains their time.
 *   build/host/viola_phrase PRESET OUT.wav [e0,e1,...,e7]
 * the third argument overrides the preset's E values (edit order). */
#define main hostsim_main
#include "hostsim.c"
#undef main

int main(int argc, char **argv)
{
    FILE *w;
    uint32_t f, pi = argc > 1 ? (uint32_t)atoi(argv[1]) : 10u, frames = FS * 9u, k;
    const char *path = argc > 2 ? argv[2] : "build/viola_phrase.wav";
    static const struct { double t; int on, note, vel; } EV[] = {
        {0.00, 1, 64, 100}, {3.12, 1, 65, 100}, {3.14, 0, 64, 0}, {7.20, 0, 65, 0},
    };
    const char *ov = argc > 3 ? argv[3] : 0;
    uint32_t ev = sizeof EV / sizeof EV[0];
    if (!(w = fopen(path, "wb"))) {
        fprintf(stderr, "viola_phrase: cannot write %s\n", path);
        return 1;
    }
    host_tracks_init();
    host_preset(&trk[0], ENGI_PHYS, pi);
    if (ov) {
        for (k = 0; k < 8u && *ov; k++) {
            char *end;
            long v = strtol(ov, &end, 10);
            if (end == ov)
                break;
            trk[0].p[P_E0 + k] = (int16_t)v;
            ov = *end == ',' ? end + 1 : end;
        }
    }
    wav_hdr(w, frames);
    for (f = 0; f < frames; f += CTL) {
        int32_t o[2 * CTL];
        for (k = 0; k < ev; k++) {
            uint32_t at = (uint32_t)(EV[k].t * FS + 0.5) / CTL * CTL;
            if (at == f) {
                if (EV[k].on)
                    trk_note_on(&trk[0], (uint32_t)EV[k].note, (uint32_t)EV[k].vel);
                else
                    trk_note_off(&trk[0], (uint32_t)EV[k].note);
            }
        }
        mix_block(o, CTL);
        for (k = 0; k < CTL; k++)
            wav_put(w, o[2 * k], o[2 * k + 1]);
    }
    fclose(w);
    printf("viola_phrase: preset %u -> %s\n", pi, path);
    return 0;
}
