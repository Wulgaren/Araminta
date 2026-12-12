/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments */
/* SLICE (13): retired like DIGITAL (engine 1). Indexes stay reserved (stores are append-only). Stubs are never
 * selectable (engines.c eng_ok). DIGITAL has no conversion since 3.6: its sounds do not load (see CHANGELOG).
 * Load policy: SLICE -> DRUM (10), default kit (project.c / upreset / ui). DRUMS (15, Felucca's drum engine, retired
 * after 3.10) -> DRUM (10) with its KIT's kit as a DRUM-X kit (eng_drum.c drums_kit, project.c proj_retire): its
 * TUNE TONE DECY SNAP (NOIS) DRV kept.
 * SAMPLE (4) and GRAIN (8) are retired (5.x): their SET / SRC maps to PHYS (9) PIANO, FLUTE or SAX, and SAMPLE's
 * CR78 kit to DRUM (10) with the CR78 kit (core.h snd_retired_e; project.c proj_retire). SAMPLE PERC (SET 4)
 * still maps to DRUM via core.h drum_from_perc (unchanged since 1.0.2). */

#define RETIRE_EDIT(l0, l1, l2, l3, l4, l5, l6, l7) { \
        {l0, F_INT, -64, 127, 0, 0, 0}, {l1, F_INT, -64, 127, 0, 0, 0}, {l2, F_INT, -64, 127, 0, 0, 0}, \
        {l3, F_INT, -64, 127, 0, 0, 0}, {l4, F_INT, -64, 127, 0, 0, 0}, {l5, F_INT, -64, 127, 0, 0, 0}, \
        {l6, F_INT, -64, 127, 0, 0, 0}, {l7, F_INT, -64, 127, 0, 0, 0}}

static void retire_gone_note_on(struct track *t, voice_t *v) { (void)t; (void)v; }
static void retire_gone_render(struct track *t, voice_t *v, int32_t *out, uint32_t n, const vmod_t *m)
{
    (void)t; (void)v; (void)out; (void)n; (void)m;
}
static const engine_t ENG_FM4_GONE = {                 /* DIGITAL (1): silent, its conversion is gone */
    .name = "-", .page_title = {"-", "-"},
    .edit = RETIRE_EDIT("-", "-", "-", "-", "-", "-", "-", "-"),
    .note_on = retire_gone_note_on, .render = retire_gone_render,
    .knob = {P_E4, P_E5, P_E6, P_REL},
};
static const engine_t ENG_SLICE_GONE = {             /* SLICE (13), DRUMS (15), SAMPLE (4), GRAIN (8): their
                                                      * sounds load as DRUM-X / PHYS (see the top) */
    .name = "-", .page_title = {"-", "-"},
    .edit = RETIRE_EDIT("-", "-", "-", "-", "-", "-", "-", "-"),
    .note_on = retire_gone_note_on, .render = retire_gone_render,
    .knob = {P_LEVEL, P_ATK, P_DEC, P_REL},
};

/* 1 = e is SAMPLE, GRAIN, SLICE or DRUMS (DIGITAL is reserved too, handled by eng_ok) */
static int eng_retired(uint32_t e)
{
    return e == ENGI_SAMPLE || e == ENGI_GRAIN || e == ENGI_SLICE || e == ENGI_DRUMS;
}

/* the engine a retired index plays as when listed / ranked (DIGITAL keeps its silent stub). SAMPLE's CR78 kit is
 * DRUM, but its engine alone cannot tell: retire_remap_params reads the SET and returns DRUM for it */
static uint32_t eng_play_as(uint32_t e)
{
    if (e == ENGI_SAMPLE || e == ENGI_GRAIN)
        return ENGI_PHYS;
    if (e == ENGI_SLICE || e == ENGI_DRUMS)
        return ENGI_DRUM;
    return e < NENGINES ? e : 0u;
}
